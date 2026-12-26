/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 *
 * Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License version 3
 * as published by the Free Software Foundation.
 *
 * Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
 * General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Heap images (CAP-13): the engine's whole heap, taken as an image and
// restored into a fresh heap of a fresh agent.
//
//   - A heap built by generated sequences of the object model (the
//     differential's, under several shape and element thresholds) is imaged
//     and restored, once with the hash seed kept and once with it drawn
//     again and every index rebuilt under it; the restored heap agrees with
//     the reference model on every property, every lookup and every key
//     order, and goes on agreeing as the sequence continues.
//   - A heap that holds every type the engine has (a type that is in no
//     image is a type the gate below would have to wait for) is imaged; the
//     image names each of them, and a restore finds every one again. A weak
//     target nothing else reaches comes back cleared.
//   - The naming functions: a native entry registered under an id is found
//     by id and by pointer, and an id nothing was registered under is
//     refused, by the function and by a restore.

#include "bigint/progress.h"
#include "collection/table.h"
#include "collection/registry.h"
#include "collection/weak_ref.h"
#include "collection/weak_table.h"
#include "interp/async_waits.h"
#include "interp/jobs.h"
#include "json/reader.h"
#include "object/islots.h"
#include "object/namespace.h"
#include "object/proxy.h"
#include "../objdiff.h"
#include "../date_zones.h"
#include "../unit_assembler.h"
#include "interp/coroutine.h"
#include "unit/records.h"

#include "key/key.h"
#include "object/function.h"
#include "object/buffer_object.h"
#include "object/view_object.h"
#include "object/host.h"
#include "realm/realm.h"
#include "regexp/program.h"
#include "env/env.h"
#include "object/private.h"
#include "string/str.h"
#include "bigint/bigint.h"

#include <array>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/image.h>

#include <cstring>
#include <memory>

using namespace glecma_test;
using namespace glecma_objdiff;

namespace {

using glecma_test::Asm;
using Identity = std::array<uint8_t, GLECMA_IDENTITY_SIZE>;

GLECMA_Result native_steps(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}
GLECMA_Result native_other(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  return glecma_done_value(agent, out, GLECMA_TRUE, failure);
}

const GLECMA_Native kNative = {sizeof(GLECMA_Native), 2, "image_native", native_steps};
const GLECMA_Native kNativeOther = {sizeof(GLECMA_Native), 0, "image_other", native_other};

struct Slot {
  uint64_t a;
  uint32_t b;
};

// The raw bytes' snapshot form: the bytes themselves (they hold no address).
GRCORE_Result bytes_encode(const GRCORE_HostType * type, const void * bytes, uint8_t * out, size_t capacity,
    size_t * out_length) {
  *out_length = type->byte_count;
  if (capacity < type->byte_count) {
    return GRCORE_ERR_LIMIT;
  }
  std::memcpy(out, bytes, type->byte_count);
  return GRCORE_OK;
}

GRCORE_Result bytes_decode(const GRCORE_HostType * type, const uint8_t * in, size_t length, void * bytes) {
  if (length != type->byte_count) {
    return GRCORE_ERR_INVALID;
  }
  std::memcpy(bytes, in, length);
  return GRCORE_OK;
}

GLECMA_HostType make_type(const char * name) {
  GLECMA_HostType t{};
  t.header = GRCORE_HostType GRCORE_HOST_TYPE_INIT(name, 1);
  t.header.slot_count = 2;
  t.header.byte_count = sizeof(Slot);
  t.header.encode = bytes_encode;
  t.header.decode = bytes_decode;
  t.table.table_size = sizeof(GLECMA_HostTable);
  t.table.methods.size = sizeof(GLECMA_ObjectMethods);
  return t;
}

GLECMA_HostType kHostPlain = make_type("image_plain");
GLECMA_HostType kHostFinal = make_type("image_final");
void host_finalize(const GRCORE_HostType *, void *, size_t) {}

// What a destination registers before a restore, in the order a source did.
struct Registered {
  uint32_t plain = 0, fin = 0;
};

void register_everything(World & w, Registered * r) {
  kHostFinal.header.finalizer = host_finalize;
  ASSERT_EQ(glecma_host_type_register(w.agent, &kHostPlain.header, &r->plain, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_host_type_register(w.agent, &kHostFinal.header, &r->fin, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_native_register(w.agent, 7, &kNative, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_native_register(w.agent, 9, &kNativeOther, nullptr), GLECMA_OK);
}

const GRHEAP_Type * resolve(void *, const char * name) {
  return glecma_heap_type_by_name(name);
}

struct Image {
  GRHEAP_Image * p = nullptr;
  ~Image() {
    if (p != nullptr) {
      grheap_image_release(p);
    }
  }
};

// Restores `image` into a new world of a new agent made for it.
struct Restored {
  std::unique_ptr<World> w;
  Registered reg;
  GRHEAP_Result restore_result = GRHEAP_ERR_INTERNAL;
  std::string why;
  GLECMA_Result settle_result = GLECMA_ERR_INTERNAL;
};

void restore_into(Restored * out, const GRHEAP_Image * image, GLECMA_RestoreSeed seed, bool register_types = true) {
  WorldConfig c = steady();
  c.attach = false;
  out->w = std::make_unique<World>(c);
  World & w = *out->w;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_agent_attach_for_restore(w.ctx, &f, &w.agent), GLECMA_OK);
  if (register_types) {
    register_everything(w, &out->reg);
  }
  GRHEAP_RestoreEnv env = GRHEAP_RESTORE_ENV_INIT(resolve, nullptr);
  out->restore_result = grheap_image_instantiate(w.heap, image, &env);
  if (out->restore_result != GRHEAP_OK) {
    GRHEAP_ImageFailure why{};
    grheap_image_failure(w.heap, &why);
    out->why = std::string("type ") + (why.type ? why.type : "(none)") + ", " + (why.reason ? why.reason : "(no reason)");
    return;
  }
  out->settle_result = glecma_agent_settle_restored(w.agent, seed, &f);
}

// The state the object-model differential runs on, anchored in a root so
// that a restore finds it again.
void anchor(World & w, Engine & e) {
  Scope scope(w.agent);
  GLECMA_Handle both;
  ASSERT_EQ(glecma_slots_new(w.agent, 2, &both, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_slots_set(w.agent, both, 0, get(w.agent, e.keys)), GLECMA_OK);
  ASSERT_EQ(glecma_slots_set(w.agent, both, 1, get(w.agent, e.pool)), GLECMA_OK);
  ASSERT_EQ(glecma_agent_set_root(w.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(w.agent, both)), GLECMA_OK);
}

void adopt(World & w, Engine & e, const Engine & from) {
  GLECMA_Value both = glecma_agent_root(w.agent, GLECMA_ROOT_PERSISTENT_TABLE);
  GLECMA_Value v;
  GLECMA_Handle h = hold(w.agent, both);
  ASSERT_EQ(glecma_slots_get(w.agent, h, 0, &v), GLECMA_OK);
  e.keys = hold(w.agent, v);
  ASSERT_EQ(glecma_slots_get(w.agent, h, 1, &v), GLECMA_OK);
  e.pool = hold(w.agent, v);
  e.kind_of_key = from.kind_of_key;
}

// Takes an image of the world's heap; on a refusal says why.
GRHEAP_Result take(World & w, Image * out) {
  GRHEAP_Result r = grheap_image_take(w.heap, nullptr, &out->p);
  if (r != GRHEAP_OK) {
    GRHEAP_ImageFailure f{};
    grheap_image_failure(w.heap, &f);
    ADD_FAILURE() << "the take was refused (" << r << "): type " << (f.type ? f.type : "(none)") << ", "
                  << (f.reason ? f.reason : "(no reason)");
  }
  return r;
}

struct Taken {
  Image image;
  Model model;
  std::mt19937 rng;
  std::vector<int> kinds;
  uint64_t seed = 0;
  uint32_t epoch = 0;
};

void build_and_take(const Setting & s, uint32_t seed, int steps, Taken * t) {
  World a(steady());
  {
    Scope scope(a.agent);
    Engine e(a);
    const int objects = 6;
    setup_world(a, s, e, objects, nullptr, 0);
    Run run(e, seed, objects);
    make_pool(a, e, run, objects);
    for (int i = 0; i < steps; i++) {
      run.step();
    }
    run.compare_all();
    ASSERT_FALSE(::testing::Test::HasFailure()) << s.name << ": the source, " << run.trace.str();
    t->model = run.m;
    t->rng = run.rng;
    t->kinds = e.kind_of_key;
    anchor(a, e);
  }
  collect(a);  // what is taken is what is reachable, and the handles are gone
  t->seed = glecma_agent_hash_seed(a.agent);
  t->epoch = glecma_agent_hash_epoch(a.agent);
  ASSERT_EQ(take(a, &t->image), GRHEAP_OK);
}

void round_trip_sequences(GLECMA_RestoreSeed seed) {
  const size_t picked[] = {0, 1, 3, 6};
  for (size_t si : picked) {
    const Setting & s = settings[si];
    Taken t;
    build_and_take(s, 20261216u + static_cast<uint32_t>(si), tortured() ? 40 : 300, &t);
    ASSERT_FALSE(::testing::Test::HasFailure());
    Restored r;
    restore_into(&r, t.image.p, seed);
    ASSERT_EQ(r.restore_result, GRHEAP_OK) << s.name << "; " << r.why;
    ASSERT_EQ(r.settle_result, GLECMA_OK) << s.name;
    World & b = *r.w;
    if (seed == GLECMA_SEED_KEEP) {
      EXPECT_EQ(glecma_agent_hash_seed(b.agent), t.seed) << "the seed the indexes were taken under";
    } else {
      EXPECT_GT(glecma_agent_hash_epoch(b.agent), t.epoch) << "an index rebuilt carries a later epoch";
    }
    Scope scope(b.agent);
    GLECMA_ShapeThresholds th{s.dictionary, s.fanout, s.inline_slots};
    ASSERT_EQ(glecma_agent_set_shape_thresholds(b.agent, &th), GLECMA_OK);
    GLECMA_ElementThresholds et{s.dense_min, s.sparse_ratio};
    ASSERT_EQ(glecma_agent_set_element_thresholds(b.agent, &et), GLECMA_OK);
    Engine eb(b);
    Engine ea_stub(b);
    ea_stub.kind_of_key = t.kinds;
    adopt(b, eb, ea_stub);
    Run run(eb, 1, 6);
    run.m = t.model;
    run.rng = t.rng;
    run.compare_all();
    ASSERT_FALSE(::testing::Test::HasFailure()) << s.name << ": the restored heap disagrees with the model";
    // The model's key order, object by object (compare_all has checked
    // each; the order after a rebuild under a new seed is the model's).
    for (int o = 0; o < 6; o++) {
      run.compare_keys(o);
    }
    for (int i = 0; i < (tortured() ? 20 : 200); i++) {
      run.step();
      run.compare_all();
      if (::testing::Test::HasFailure()) {
        FAIL() << s.name << ": after the restore, step " << i << ": " << run.trace.str();
      }
    }
  }
}

}  // namespace

TEST(HeapImage, AnObjectModelHeapRestoredWithTheSeedKeptAgreesWithTheModelAndGoesOn) {
  round_trip_sequences(GLECMA_SEED_KEEP);
}

TEST(HeapImage, AnObjectModelHeapRestoredUnderANewSeedAgreesWithTheModelAndGoesOn) {
  round_trip_sequences(GLECMA_SEED_REDRAW);
}

/* ---- Every type --------------------------------------------------------------------------- */

namespace {

bool image_names(const GRHEAP_Image * image, const char * name) {
  size_t n = 0;
  const char * bytes = static_cast<const char *>(grheap_image_bytes(image, &n));
  size_t len = std::strlen(name);
  for (size_t i = 0; i + len <= n; i++) {
    if (std::memcmp(bytes + i, name, len) == 0) {
      return true;
    }
  }
  return false;
}

// Every anchor the all-types heap keeps, by index.
// The binding resolver of the namespace object the image holds, which is never read.
static GLECMA_Result no_binding(GLECMA_Agent *, void *, GLECMA_Handle, GLECMA_Handle, uint32_t, GLECMA_BindingState *,
    GLECMA_Handle *, GLECMA_Failure *) {
  return GLECMA_ERR_INTERNAL;
}

enum Anchor : uint32_t {
  A_LATIN1, A_UTF16, A_SYMBOL, A_REGISTERED, A_BIGINT, A_ATOM, A_PRIVATE_NAME, A_ENV_DECL, A_ENV_FUNCTION,
  A_ENV_MODULE, A_ENV_OBJECT, A_ENV_GLOBAL, A_PRIVATE_ENV, A_ERROR, A_NATIVE, A_HOST_PLAIN, A_HOST_FINAL, A_REALM_HELD,
  A_OBJECT, A_CHILD, A_ACCESSORS, A_ELEMENTS, A_DICT, A_STORE, A_MAP, A_UNIT_RECORD, A_EVALUATION, A_SCRIPT_FUNCTION, A_ARGUMENTS, A_COROUTINE, A_PROXY, A_NAMESPACE, A_PROGRESS, A_VIEW, A_PART,
  A_BUFFER, A_BUFFER_EMPTY, A_BUFFER_RESIZABLE, A_BUFFER_DETACHED, A_BUFFER_LARGE, A_VIEW_FIXED, A_VIEW_TRACKING, A_DATA_VIEW,
  A_MAP_TABLE, A_WEAK_KEYS, A_WEAK_TABLE, A_WEAK_REF, A_WEAK_REF_DEAD, A_REGISTRY, A_JSON_READER,
  A_REGEXP_PROGRAM, A_REGEXP_MATCH, A_COUNT
};

// A Map's table with a key of every kind that is hashed in its own way, the second of them removed; each value is the
// key's number.
std::vector<GLECMA_Handle> map_keys(GLECMA_Agent * a, GLECMA_Handle object) {
  GLECMA_Handle bigint;
  EXPECT_EQ(glecma_bigint_from_int64(a, 99, &bigint, nullptr), GLECMA_OK);
  return {hold(a, glecma_number_from_int32(0)), hold(a, glecma_number(1.5)), name_key(a, "in a map"), bigint, object,
      hold(a, GLECMA_NULL)};
}

void new_map_table(GLECMA_Agent * a, GLECMA_Handle object, GLECMA_Handle * out) {
  ASSERT_EQ(glecma_map_table_new(a, 2, out, nullptr), GLECMA_OK);
  int i = 0;
  GLECMA_MapPlace place{};
  const std::vector<GLECMA_Handle> keys = map_keys(a, object);
  for (GLECMA_Handle key : keys) {
    ASSERT_EQ(glecma_map_table_find(a, *out, key, &place, nullptr, nullptr), GLECMA_OK);
    ASSERT_EQ(place.index, GLECMA_MAP_TABLE_NONE);
    ASSERT_EQ(glecma_map_table_reserve(a, *out, nullptr, nullptr), GLECMA_OK);
    glecma_map_table_append(a, *out, key, hold(a, glecma_number_from_int32(i++)), place.hash);
  }
  ASSERT_EQ(glecma_map_table_find(a, *out, keys[1], &place, nullptr, nullptr), GLECMA_OK);
  ASSERT_EQ(place.index, 1u);
  ASSERT_EQ(glecma_map_table_remove(a, *out, place, nullptr, nullptr), GLECMA_OK);
}

// The table finds what it held, in its order, whatever the image said its chains were.
void check_map_table(GLECMA_Agent * a, GLECMA_Handle table, GLECMA_Handle object) {
  EXPECT_NE(glecma_map_table_of(a, get(a, table))->flags & GLECMA_MAP_TABLE_STALE, 0u);
  uint32_t i = 0;
  for (GLECMA_Handle key : map_keys(a, object)) {
    GLECMA_MapPlace place{};
    ASSERT_EQ(glecma_map_table_find(a, table, key, &place, nullptr, nullptr), GLECMA_OK);
    ASSERT_EQ(place.index, i == 1 ? GLECMA_MAP_TABLE_NONE : i) << "key " << i;
    if (i != 1) {
      EXPECT_EQ(glecma_map_table_entry(glecma_map_table_of(a, get(a, table)), i)[1], glecma_number(i));
    }
    i++;
  }
  EXPECT_EQ(glecma_map_table_of(a, get(a, table))->flags & GLECMA_MAP_TABLE_STALE, 0u);
  EXPECT_EQ(glecma_map_table_of(a, get(a, table))->live, 5u);
}

GLECMA_Handle slot_at(GLECMA_Agent * a, GLECMA_Handle table, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  EXPECT_EQ(glecma_slots_get(a, table, i, &v), GLECMA_OK);
  return hold(a, v);
}

// A weak collection's table with three keys the image has and one it has not, whose pair is written as none.
void new_weak_table(GLECMA_Agent * a, GLECMA_Handle keys, GLECMA_Handle * out) {
  ASSERT_EQ(glecma_weak_table_new(a, out, nullptr), GLECMA_OK);
  for (uint32_t i = 0; i < 4; i++) {
    Scope inner(a);
    const GLECMA_Handle key = i < 3 ? slot_at(a, keys, i) : new_object(a);
    GLECMA_MapPlace place{};
    ASSERT_EQ(glecma_weak_table_find(a, *out, key, &place, nullptr, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_weak_table_reserve(a, *out, nullptr, nullptr), GLECMA_OK);
    glecma_weak_table_add(a, *out, key, hold(a, glecma_number_from_int32(static_cast<int>(i) + 70)), place.hash);
  }
}

// The table finds the three, and takes others, whatever the image said its chains were.
void check_weak_table(GLECMA_Agent * a, GLECMA_Handle table, GLECMA_Handle keys) {
  ASSERT_NE(glecma_weak_table_of(a, get(a, table))->flags & GLECMA_WEAK_TABLE_STALE, 0u);
  GLECMA_MapPlace place{};
  for (uint32_t i = 0; i < 3; i++) {
    ASSERT_EQ(glecma_weak_table_find(a, table, slot_at(a, keys, i), &place, nullptr, nullptr), GLECMA_OK);
    ASSERT_NE(place.index, GLECMA_MAP_TABLE_NONE) << i;
    EXPECT_EQ(glecma_weak_table_value(a, table, place), glecma_number_from_int32(static_cast<int>(i) + 70));
  }
  const auto * index = static_cast<const GLECMA_WeakIndex *>(glecma_value_cell(glecma_weak_table_of(a, get(a, table))->index));
  EXPECT_EQ(index->capacity, 4u);
  EXPECT_EQ(index->linked, 3u) << "the pair whose key the image had not is free";
  for (uint32_t i = 0; i < 9; i++) {
    const GLECMA_Handle key = new_object(a);
    ASSERT_EQ(glecma_weak_table_find(a, table, key, &place, nullptr, nullptr), GLECMA_OK);
    ASSERT_EQ(place.index, GLECMA_MAP_TABLE_NONE);
    ASSERT_EQ(glecma_weak_table_reserve(a, table, nullptr, nullptr), GLECMA_OK);
    glecma_weak_table_add(a, table, key, key, place.hash);
    ASSERT_EQ(glecma_weak_table_find(a, table, key, &place, nullptr, nullptr), GLECMA_OK);
    ASSERT_NE(place.index, GLECMA_MAP_TABLE_NONE);
  }
}

GLECMA_Handle weak_keys(GLECMA_Agent * a) {
  GLECMA_Handle keys = GLECMA_NO_HANDLE, symbol = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_slots_new(a, 3, &keys, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_symbol_new(a, GLECMA_NO_HANDLE, &symbol, nullptr), GLECMA_OK);
  const GLECMA_Handle each[] = {new_object(a), symbol, new_object(a)};
  for (uint32_t i = 0; i < 3; i++) {
    EXPECT_EQ(glecma_slots_set(a, keys, i, get(a, each[i])), GLECMA_OK);
  }
  return keys;
}

// A registry in the agent's list, with three targets of which the image has the first alone; the first and the last share a token.
void new_registry(GLECMA_Agent * a, GLECMA_Handle keys, GLECMA_Handle * out) {
  GLECMA_Handle table;
  const GLECMA_Handle job = new_object(a), none = hold(a, GLECMA_UNDEFINED);
  ASSERT_EQ(glecma_registry_new(a, job, none, &table, nullptr), GLECMA_OK);
  for (int i = 0; i < 3; i++) {
    Scope inner(a);
    ASSERT_EQ(glecma_registry_add(a, table, i == 0 ? slot_at(a, keys, 0) : new_object(a), hold(a, glecma_number_from_int32(i + 40)),
                  i == 1 ? none : slot_at(a, keys, 1), nullptr, nullptr), GLECMA_OK);
  }
  *out = new_object(a);
  ASSERT_EQ(glecma_islot_set(a, *out, GLECMA_ISLOT_FINALIZATION_DATA, table, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_registry_enlist(a, *out, nullptr), GLECMA_OK);
}

// The two whose targets the image had not are found dead, with a cleanup job for them; and the token still names the first and the last.
void check_registry(GLECMA_Agent * a, GLECMA_Handle registry, GLECMA_Handle keys) {
  GLECMA_Value word = GLECMA_UNDEFINED;
  ASSERT_TRUE(glecma_islot_get(a, get(a, registry), GLECMA_ISLOT_FINALIZATION_DATA, &word));
  const GLECMA_Handle table = hold(a, word), held = hold(a, GLECMA_UNDEFINED);
  ASSERT_NE(glecma_registry_of(a, word)->flags & GLECMA_REGISTRY_STALE, 0u);
  ASSERT_TRUE(glecma_job_queue_empty(a));
  ASSERT_EQ(glecma_registry_scan(a), GLECMA_OK);
  EXPECT_FALSE(glecma_job_queue_empty(a)) << "nothing reported the deaths, so the restore itself has to";
  (void)glecma_job_queue_take(a);
  bool did = false;
  ASSERT_EQ(glecma_registry_take(a, table, held, &did, nullptr, nullptr), GLECMA_OK);
  EXPECT_TRUE(did);
  EXPECT_EQ(get(a, held), glecma_number(41));
  ASSERT_EQ(glecma_registry_remove(a, table, slot_at(a, keys, 1), &did, nullptr, nullptr), GLECMA_OK);
  EXPECT_TRUE(did);
  EXPECT_EQ(glecma_registry_of(a, get(a, table))->count, 0u);
  ASSERT_EQ(glecma_registry_take(a, table, held, &did, nullptr, nullptr), GLECMA_OK);
  EXPECT_FALSE(did);
}

// A suspended frame's cell over a unit installed for the purpose, which is what gives the cell a reference it can
// count; the record holds the other.
void new_coroutine(GLECMA_Agent * a, GLECMA_Handle realm, GLECMA_Handle * out) {
  Asm code;
  code.emit(GLECMA_OP_Entry);
  code.emit(GLECMA_OP_LoadUndefined, {0});
  code.emit(GLECMA_OP_Return, {0});
  Identity id{};
  std::memcpy(id.data(), code.u->identity, id.size());
  id[0] = 0xC0; // a unit of its own
  std::memcpy(code.u->identity, id.data(), id.size());
  ASSERT_EQ(code.seal(), GLECMA_OK);
  GLECMA_Handle record, owner = new_object(a);
  ASSERT_EQ(glecma_unit_record_bind(a, realm, id.data(), 0, &record, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_unit_record_install(a, record, code.u, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_coroutine_new(a, code.u, owner, out, nullptr), GLECMA_OK);
}

// Reads a part of a text.
GLECMA_Result read_json(GLECMA_Agent * a, GLECMA_Handle reader) {
  static const char text[] = "[1, {\"a\": [\"b\", 2]}, 3]";
  GLECMA_Handle string = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>(text), sizeof text - 1, &string, nullptr), GLECMA_OK);
  GLECMA_JsonStep step = GLECMA_JSON_MORE;
  uint32_t at = 0;
  uint64_t spent = 0;
  const GLECMA_Result r = glecma_json_read(a, reader, string, 16, hold(a, GLECMA_UNDEFINED), &step, &at, &spent, nullptr, nullptr);
  EXPECT_EQ(step, GLECMA_JSON_MORE);
  EXPECT_TRUE(r != GLECMA_OK || (at > 8 && at < sizeof text - 1)) << at;
  return r;
}

void build_everything(World & w, Registered * reg, GLECMA_Handle * out_anchor) {
  GLECMA_Agent * a = w.agent;
  register_everything(w, reg);
  GLECMA_Handle table;
  ASSERT_EQ(glecma_slots_new(a, A_COUNT, &table, nullptr), GLECMA_OK);
  auto put_at = [&](uint32_t i, GLECMA_Handle h) {
    ASSERT_EQ(glecma_slots_set(a, table, i, get(a, h)), GLECMA_OK);
  };
  GLECMA_Handle h;
  const uint8_t latin[] = {'a', 0xE9, 'z'};
  ASSERT_EQ(glecma_string_from_latin1(a, latin, 3, &h, nullptr), GLECMA_OK);
  put_at(A_LATIN1, h);
  const uint16_t wide[] = {0x4E2D, 'b', 0xD83D, 0xDE00};
  ASSERT_EQ(glecma_string_from_utf16(a, wide, 4, &h, nullptr), GLECMA_OK);
  put_at(A_UTF16, h);
  // A string made by two additions is a view of a buffer, and a long part of it is another view of the same one.
  GLECMA_Handle sum, x;
  ASSERT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>(std::string(300, 's').c_str()), 300, &sum, nullptr),
      GLECMA_OK);
  ASSERT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>("tu"), 2, &x, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_string_concat(a, sum, x, &sum, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_string_concat(a, sum, x, &sum, nullptr), GLECMA_OK);
  put_at(A_VIEW, sum);
  ASSERT_EQ(glecma_string_substring(a, sum, 3, 303, &h, nullptr), GLECMA_OK);
  put_at(A_PART, h);
  GLECMA_Handle desc;
  ASSERT_EQ(glecma_atom_from_latin1(a, reinterpret_cast<const uint8_t *>("described"), 9, &desc, nullptr), GLECMA_OK);
  put_at(A_ATOM, desc);
  ASSERT_EQ(glecma_symbol_new(a, desc, &h, nullptr), GLECMA_OK);
  put_at(A_SYMBOL, h);
  GLECMA_Handle regkey = name_key(a, "registered_key");
  ASSERT_EQ(glecma_symbol_for(a, regkey, &h, nullptr), GLECMA_OK);
  put_at(A_REGISTERED, h);
  ASSERT_EQ(glecma_bigint_from_int64(a, -(INT64_C(1) << 62), &h, nullptr), GLECMA_OK);
  put_at(A_BIGINT, h);
  ASSERT_EQ(glecma_private_name_new(a, desc, &h, nullptr), GLECMA_OK);
  put_at(A_PRIVATE_NAME, h);
  GLECMA_Handle none = GLECMA_NO_HANDLE;
  GLECMA_Handle obj = new_object(a);
  put_at(A_OBJECT, obj);
  GLECMA_Handle child = new_object(a, obj);
  put_at(A_CHILD, child);
  EXPECT_TRUE(put(a, obj, name_key(a, "x"), 5));
  EXPECT_TRUE(put(a, child, name_key(a, "y"), 6));
  for (uint32_t i = 0; i < 4; i++) {
    EXPECT_TRUE(put(a, child, index_key(a, i), 100 + static_cast<int>(i)));
  }
  put_at(A_ELEMENTS, child);
  GLECMA_Handle env;
  ASSERT_EQ(glecma_env_new_declarative(a, none, &env, nullptr), GLECMA_OK);
  put_at(A_ENV_DECL, env);
  ASSERT_EQ(glecma_env_new_module(a, env, &h, nullptr), GLECMA_OK);
  put_at(A_ENV_MODULE, h);
  ASSERT_EQ(glecma_env_new_object(a, obj, false, env, &h, nullptr), GLECMA_OK);
  put_at(A_ENV_OBJECT, h);
  ASSERT_EQ(glecma_env_new_global(a, obj, obj, &h, nullptr), GLECMA_OK);
  put_at(A_ENV_GLOBAL, h);
  GLECMA_Handle fn;
  ASSERT_EQ(glecma_native_function_new(a, &kNative, none, &fn, nullptr), GLECMA_OK);
  put_at(A_NATIVE, fn);
  ASSERT_EQ(glecma_env_new_function(a, fn, none, false, none, env, &h, nullptr), GLECMA_OK);
  put_at(A_ENV_FUNCTION, h);
  ASSERT_EQ(glecma_private_env_new(a, none, &h, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_private_env_add(a, h, slot_at(a, table, A_PRIVATE_NAME), nullptr), GLECMA_OK);
  put_at(A_PRIVATE_ENV, h);
  ASSERT_EQ(glecma_error_new(a, GLECMA_ERROR_RANGE, "range message", &h, nullptr), GLECMA_OK);
  put_at(A_ERROR, h);
  ASSERT_EQ(glecma_host_object_new(a, reg->plain, none, &h, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_host_object_slot_set(a, h, 0, glecma_number_from_int32(41)), GLECMA_OK);
  ASSERT_EQ(glecma_host_object_slot_set(a, h, 1, get(a, obj)), GLECMA_OK);
  put_at(A_HOST_PLAIN, h);
  ASSERT_EQ(glecma_host_object_new(a, reg->fin, none, &h, nullptr), GLECMA_OK);
  put_at(A_HOST_FINAL, h);
  ASSERT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &h, nullptr), GLECMA_OK);
  put_at(A_REALM_HELD, h);
  // An accessor pair and a lazy slot, so that the object has both.
  GLECMA_Handle getter = child;
  GLECMA_PropertyDescriptor ad{};
  ad.fields = GLECMA_DESC_GET | GLECMA_DESC_SET | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
  ad.enumerable = true;
  ad.configurable = true;
  ad.get = getter;
  ad.set = getter;
  bool ok = false;
  ASSERT_EQ(glecma_object_define_own_property(a, obj, name_key(a, "acc"), &ad, &ok, nullptr), GLECMA_OK);
  put_at(A_ACCESSORS, obj);
  // The other storage forms, each made by a setting that reaches it: a dictionary (every
  // object one), a named store (no inline slots), and an element map (every element in one).
  GLECMA_ShapeThresholds dict{0, GLECMA_SHAPE_TRANSITION_FANOUT, GLECMA_OBJECT_INLINE_SLOTS};
  ASSERT_EQ(glecma_agent_set_shape_thresholds(a, &dict), GLECMA_OK);
  GLECMA_Handle in_dict = new_object(a);
  EXPECT_TRUE(put(a, in_dict, name_key(a, "d1"), 11));
  EXPECT_TRUE(put(a, in_dict, name_key(a, "d2"), 12));
  put_at(A_DICT, in_dict);
  GLECMA_ShapeThresholds no_inline{GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT, 0};
  ASSERT_EQ(glecma_agent_set_shape_thresholds(a, &no_inline), GLECMA_OK);
  GLECMA_Handle in_store = new_object(a);
  EXPECT_TRUE(put(a, in_store, name_key(a, "s1"), 21));
  EXPECT_TRUE(put(a, in_store, name_key(a, "s2"), 22));
  put_at(A_STORE, in_store);
  GLECMA_ElementThresholds sparse{0, 0};
  ASSERT_EQ(glecma_agent_set_element_thresholds(a, &sparse), GLECMA_OK);
  GLECMA_Handle in_map = new_object(a);
  EXPECT_TRUE(put(a, in_map, index_key(a, 5), 55));
  EXPECT_TRUE(put(a, in_map, index_key(a, 90000), 56));
  put_at(A_MAP, in_map);
  // A unit record with a unit and its feedback, an evaluation record with a
  // template object, and a function object of that evaluation.
  GLECMA_Handle realm = slot_at(a, table, A_REALM_HELD);
  Asm assembled;
  assembled.u->privileged = 0;
  ASSERT_EQ(glecma_unit_add_feedback(assembled.u, GLECMA_SITE_CALL), GLECMA_OK);
  assembled.emit(GLECMA_OP_Entry);
  assembled.emit(GLECMA_OP_LoadUndefined, {0});
  assembled.emit(GLECMA_OP_Return, {0});
  ASSERT_EQ(assembled.seal(), GLECMA_OK);
  ASSERT_EQ(glecma_unit_record_bind(a, realm, assembled.u->identity, 0, &h, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_unit_record_install(a, h, assembled.u, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_unit_record_set_feedback(a, h, 0, obj, nullptr), GLECMA_OK);
  put_at(A_UNIT_RECORD, h);
  GLECMA_Handle eval;
  ASSERT_EQ(glecma_evaluation_new(a, realm, assembled.u->identity, &eval, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_evaluation_set_template(a, eval, 0, 0, 1, obj, nullptr), GLECMA_OK);
  put_at(A_EVALUATION, eval);
  ASSERT_EQ(glecma_script_function_new(a, eval, 0, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_OK);
  put_at(A_SCRIPT_FUNCTION, h);
  ASSERT_EQ(glecma_mapped_arguments_new(a, env, 0, nullptr, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_OK);
  put_at(A_ARGUMENTS, h);
  // A completed suspended frame: it holds no unit, so an image can hold it (an unfinished one is refused, below).
  new_coroutine(a, realm, &h);
  glecma_coroutine_finish(glecma_agent_heap(a), glecma_coroutine_of(a, get(a, h)));
  put_at(A_COROUTINE, h);
  // A proxy, and a module namespace object over a resolver of this test's.
  ASSERT_EQ(glecma_proxy_create(a, obj, obj, &h, nullptr), GLECMA_OK);
  put_at(A_PROXY, h);
  static const GLECMA_BindingResolver resolver = {sizeof(GLECMA_BindingResolver), no_binding};
  uint32_t id = 0;
  ASSERT_EQ(glecma_binding_resolver_register(a, &resolver, nullptr, &id, nullptr), GLECMA_OK);
  GLECMA_Handle export_name;
  ASSERT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>("x"), 1, &export_name, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_namespace_create(a, id, obj, &export_name, 1, &h, nullptr), GLECMA_OK);
  put_at(A_NAMESPACE, h);
  // An incremental kernel's progress, in the middle of an operation.
  ASSERT_EQ(glecma_progress_new(a, true, 4, 9, &h, nullptr), GLECMA_OK);
  GLECMA_Progress * progress = glecma_progress_of(a, get(a, h));
  progress->phase = 2;
  progress->at = 77;
  std::memcpy(glecma_progress_bytes(progress), "nine byte", 9);
  glecma_progress_set_out(a, progress, get(a, obj));
  put_at(A_PROGRESS, h);
  // Buffers: a fixed one, an empty one, one that can grow, a detached one and one of a mebibyte.
  const struct {
    uint32_t at;
    uint64_t length, max;
  } buffers[] = {{A_BUFFER, 13, GLECMA_BLOCK_FIXED}, {A_BUFFER_EMPTY, 0, GLECMA_BLOCK_FIXED},
      {A_BUFFER_RESIZABLE, 100, 1u << 20}, {A_BUFFER_DETACHED, 50, 70}, {A_BUFFER_LARGE, 1u << 20, GLECMA_BLOCK_FIXED}};
  for (const auto & row : buffers) {
    GLECMA_BlockAnswer answer = GLECMA_BLOCK_OOM;
    ASSERT_EQ(glecma_array_buffer_create(a, none, row.length, row.max, &h, &answer, nullptr), GLECMA_OK);
    ASSERT_EQ(answer, GLECMA_BLOCK_DONE);
    GLECMA_DataBlock * block = glecma_buffer_block(a, get(a, h));
    for (uint64_t i = 0; i < row.length; i++) {
      block->base[i] = static_cast<uint8_t>(i * 7 + (i >> 8) + 1);
    }
    put_at(row.at, h);
  }
  // Three views, two of them of one buffer.
  GLECMA_Handle viewed = slot_at(a, table, A_BUFFER_RESIZABLE);
  ASSERT_EQ(glecma_typed_array_create(a, none, GLECMA_KIND_UINT16, viewed, 10, 6, &h, nullptr), GLECMA_OK);
  put_at(A_VIEW_FIXED, h);
  ASSERT_EQ(glecma_typed_array_create(a, none, GLECMA_KIND_UINT8, viewed, 3, GLECMA_VIEW_TRACKS, &h, nullptr), GLECMA_OK);
  put_at(A_VIEW_TRACKING, h);
  ASSERT_EQ(glecma_data_view_create(a, none, slot_at(a, table, A_BUFFER), 1, 12, &h, nullptr), GLECMA_OK);
  put_at(A_DATA_VIEW, h);
  new_map_table(a, slot_at(a, table, A_OBJECT), &h);
  put_at(A_MAP_TABLE, h);
  const GLECMA_Handle keys = weak_keys(a);
  put_at(A_WEAK_KEYS, keys);
  new_weak_table(a, keys, &h);
  put_at(A_WEAK_TABLE, h);
  // A WeakRef used in the job that takes the image, and one whose target the image has not.
  ASSERT_EQ(glecma_weak_ref_new(a, slot_at(a, keys, 0), &h, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_weak_ref_read(a, h, hold(a, GLECMA_UNDEFINED), nullptr), GLECMA_OK);
  put_at(A_WEAK_REF, h);
  ASSERT_EQ(glecma_weak_ref_new(a, new_object(a), &h, nullptr), GLECMA_OK);
  put_at(A_WEAK_REF_DEAD, h);
  new_registry(a, keys, &h);
  put_at(A_REGISTRY, h);
  ASSERT_EQ(glecma_realm_set_current(a, slot_at(a, table, A_REALM_HELD), nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_json_reader_new(a, true, 100, &h, nullptr), GLECMA_OK);
  put_at(A_JSON_READER, h);
  EXPECT_EQ(read_json(a, h), GLECMA_OK) << "a reader part of the way through its text";
  // A program nothing has compiled and a match of it: the two cells a RegExp makes beside its object.
  void * cell = nullptr;
  ASSERT_EQ(glecma_alloc(a, glecma_regexp_program_type(), sizeof(GLECMA_RegexpProgram), &cell, nullptr), GLECMA_OK);
  auto * program = static_cast<GLECMA_RegexpProgram *>(cell);
  ASSERT_EQ(glecma_handle_new(a, glecma_value_from_cell(GLECMA_TAG_OBJECT, program), &h, nullptr), GLECMA_OK);
  glecma_store(a, program, &program->source, get(a, slot_at(a, table, A_LATIN1)));
  glecma_store(a, program, &program->names, GLECMA_UNDEFINED);
  put_at(A_REGEXP_PROGRAM, h);
  ASSERT_EQ(glecma_alloc(a, glecma_regexp_match_type(), glecma_regexp_match_size(1), &cell, nullptr), GLECMA_OK);
  auto * match = static_cast<GLECMA_RegexpMatch *>(cell);
  GLECMA_Handle made;
  ASSERT_EQ(glecma_handle_new(a, glecma_value_from_cell(GLECMA_TAG_OBJECT, match), &made, nullptr), GLECMA_OK);
  match->begin = 2;
  match->groups = 1;
  glecma_regexp_match_span(match)[3] = 7;
  glecma_store(a, match, &match->program, get(a, h));
  glecma_store(a, match, &match->subject, get(a, slot_at(a, table, A_LATIN1)));
  put_at(A_REGEXP_MATCH, made);
  GLECMA_Outcome detached = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_buffer_detach(a, slot_at(a, table, A_BUFFER_DETACHED), nullptr, &detached, nullptr), GLECMA_OK);
  *out_anchor = table;
}

}  // namespace

TEST(HeapImage, AHeapHoldingEveryTypeNamesEachInItsImageAndRestoresWithItsContents) {
  Image image;
  uint64_t atoms_before = 0;
  uint32_t live_before = 0;
  uint64_t seed = 0;
  {
    World a(steady());
    {
      Scope scope(a.agent);
      Registered reg;
      GLECMA_Handle table;
      build_everything(a, &reg, &table);
      ASSERT_FALSE(::testing::Test::HasFailure());
      // Two weak targets nothing else reaches: an atom and a collectable realm.
      GLECMA_Handle h;
      ASSERT_EQ(glecma_atom_from_latin1(a.agent, reinterpret_cast<const uint8_t *>("unreached"), 9, &h, nullptr),
          GLECMA_OK);
      ASSERT_EQ(glecma_realm_create(a.agent, GLECMA_REALM_COLLECTABLE, nullptr, &h, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_agent_set_root(a.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(a.agent, table)), GLECMA_OK);
    }
    atoms_before = glecma_atom_count(a.agent);
    live_before = glecma_realm_live_count(a.agent);
    seed = glecma_agent_hash_seed(a.agent);
    EXPECT_EQ(live_before, 2u) << "the held realm and the collectable one";
    ASSERT_EQ(take(a, &image), GRHEAP_OK);
  }
  // Every type the engine has is in the image, and the check can fail.
  size_t missing = 0;
  for (size_t i = 0; i < glecma_heap_type_count(); i++) {
    const GRHEAP_Type * t = glecma_heap_type_at(i);
    bool named = image_names(image.p, t->name);
    if (t == glecma_shared_buffer_heap_type()) {
      EXPECT_FALSE(named) << "no image holds one";
      continue;
    }
    if (!named) {
      ADD_FAILURE() << "the image of a heap holding every type does not name " << t->name;
      missing++;
    }
  }
  EXPECT_EQ(missing, 0u);
  EXPECT_FALSE(image_names(image.p, "lang-ecmascript no such type")) << "the control: an absent name is not found";

  Restored r;
  restore_into(&r, image.p, GLECMA_SEED_KEEP);
  ASSERT_EQ(r.restore_result, GRHEAP_OK) << r.why;
  ASSERT_EQ(r.settle_result, GLECMA_OK);
  World & b = *r.w;
  GLECMA_Agent * a = b.agent;
  EXPECT_EQ(glecma_agent_hash_seed(a), seed);
  Scope scope(a);
  GLECMA_Handle table = hold(a, glecma_agent_root(a, GLECMA_ROOT_PERSISTENT_TABLE));
  auto at = [&](uint32_t i) { return slot_at(a, table, i); };

  EXPECT_EQ(string_of(get(a, at(A_LATIN1))), std::string("a\xE9z")) << "the Latin-1 form's bytes";
  GLECMA_Progress * progress = glecma_progress_of(a, get(a, at(A_PROGRESS)));
  ASSERT_NE(progress, nullptr);
  EXPECT_EQ(progress->phase, 2u);
  EXPECT_EQ(progress->at, 77u);
  EXPECT_EQ(std::memcmp(glecma_progress_bytes(progress), "nine byte", 9), 0);
  EXPECT_EQ(progress->out, get(a, at(A_OBJECT))) << "the traced slot names the restored object";
  EXPECT_TRUE(glecma_value_is_string(get(a, at(A_UTF16))));
  uint32_t units = 0;
  ASSERT_EQ(glecma_string_length(a, at(A_UTF16), &units), GLECMA_OK);
  EXPECT_EQ(units, 4u);
  // The two views read as they did, and the buffer's free units can still be written without either seeing it.
  const std::string sum = std::string(300, 's') + "tutu";
  EXPECT_EQ(string_of(get(a, at(A_VIEW))), sum);
  EXPECT_EQ(string_of(get(a, at(A_PART))), sum.substr(3, 300));
  GLECMA_Handle longer;
  ASSERT_EQ(glecma_string_concat(a, at(A_VIEW), at(A_LATIN1), &longer, nullptr), GLECMA_OK);
  EXPECT_EQ(string_of(get(a, longer)), sum + "a\xE9z");
  EXPECT_EQ(string_of(get(a, at(A_VIEW))), sum);
  EXPECT_EQ(string_of(get(a, at(A_PART))), sum.substr(3, 300));
  EXPECT_TRUE(glecma_value_is_symbol(get(a, at(A_SYMBOL))));
  // The registered symbol is found again by its key: one registry entry, the same symbol.
  GLECMA_Handle again;
  ASSERT_EQ(glecma_symbol_for(a, name_key(a, "registered_key"), &again, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, again), get(a, at(A_REGISTERED)));
  EXPECT_EQ(glecma_symbol_registry_count(a), 1u);
  // The atom survived (it is held), and interning its text finds it.
  GLECMA_Handle atom;
  ASSERT_EQ(glecma_atom_from_latin1(a, reinterpret_cast<const uint8_t *>("described"), 9, &atom, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, atom), get(a, at(A_ATOM)));
  // The weak targets nothing reached are gone: the atom's text is interned anew, and the
  // collectable realm is not live.
  // The atoms are listed: the table's own count may be above them after a restore (string/atom.c).
  size_t atoms_now = 0, atoms_then = 0;
  glecma_atom_list(a, nullptr, 0, &atoms_now);
  GLECMA_Handle fresh;
  ASSERT_EQ(glecma_atom_from_latin1(a, reinterpret_cast<const uint8_t *>("unreached"), 9, &fresh, nullptr), GLECMA_OK);
  glecma_atom_list(a, nullptr, 0, &atoms_then);
  EXPECT_EQ(atoms_then, atoms_now + 1) << "the unreached atom came back cleared, so it is made again";
  EXPECT_LT(atoms_now, atoms_before + 1);
  EXPECT_EQ(glecma_realm_live_count(a), 1u) << "the collectable realm nothing reached came back cleared";
  EXPECT_EQ(glecma_realm_held_count(a), 1u);

  EXPECT_TRUE(glecma_value_is_bigint(get(a, at(A_BIGINT))));
  EXPECT_EQ(glecma_native_entry(a, get(a, at(A_NATIVE))), &kNative) << "the entry is found again by its id";
  // The unit record keeps its number and holds no unit; what names the
  // evaluation still does.
  GLECMA_UnitRecordView record{};
  ASSERT_EQ(glecma_unit_record_view(a, at(A_UNIT_RECORD), &record), GLECMA_OK);
  EXPECT_EQ(record.number, 1u);
  EXPECT_EQ(record.unit, nullptr) << "an image holds no code";
  EXPECT_EQ(record.instructions, nullptr);
  GLECMA_Handle got;
  bool found = false;
  ASSERT_EQ(glecma_evaluation_template(a, at(A_EVALUATION), 0, 0, &got, &found, nullptr), GLECMA_OK);
  ASSERT_TRUE(found);
  EXPECT_EQ(get(a, got), get(a, at(A_OBJECT)));
  uint32_t ordinal = 7;
  ASSERT_EQ(glecma_script_function_info(a, at(A_SCRIPT_FUNCTION), &got, &ordinal, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, got), get(a, at(A_EVALUATION)));
  EXPECT_EQ(ordinal, 0u);
  // The numbers go on from what was drawn.
  Identity other{};
  other[0] = 200;
  GLECMA_Handle next;
  ASSERT_EQ(glecma_unit_record_bind(a, slot_at(a, table, A_REALM_HELD), other.data(), 0, &next, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_unit_record_view(a, next, &record), GLECMA_OK);
  EXPECT_EQ(record.number, 3u) << "after the two the image's records drew";
  GLECMA_ErrorKind kind;
  ASSERT_TRUE(glecma_error_kind(a, get(a, at(A_ERROR)), &kind));
  EXPECT_EQ(kind, GLECMA_ERROR_RANGE);
  EXPECT_EQ(glecma_private_env_count(a, at(A_PRIVATE_ENV)), 1u);
  EXPECT_TRUE(glecma_value_is_host_object(a, get(a, at(A_HOST_PLAIN))));
  const GRCORE_HostType * ht = glecma_host_object_type(a, get(a, at(A_HOST_PLAIN)));
  ASSERT_NE(ht, nullptr);
  EXPECT_STREQ(ht->name, "image_plain");
  GLECMA_Value slot = GLECMA_UNDEFINED;
  ASSERT_EQ(glecma_host_object_slot_get(a, get(a, at(A_HOST_PLAIN)), 0, &slot), GLECMA_OK);
  EXPECT_EQ(slot, glecma_number_from_int32(41));
  ASSERT_EQ(glecma_host_object_slot_get(a, get(a, at(A_HOST_PLAIN)), 1, &slot), GLECMA_OK);
  EXPECT_EQ(slot, get(a, at(A_OBJECT)));
  EXPECT_STREQ(glecma_host_object_type(a, get(a, at(A_HOST_FINAL)))->name, "image_final");
  EXPECT_EQ(get_value(a, at(A_OBJECT), name_key(a, "x")), glecma_number_from_int32(5));
  EXPECT_EQ(get_value(a, at(A_CHILD), name_key(a, "y")), glecma_number_from_int32(6));
  EXPECT_EQ(get_value(a, at(A_CHILD), name_key(a, "x")), glecma_number_from_int32(5)) << "through the prototype";
  EXPECT_EQ(get_value(a, at(A_CHILD), index_key(a, 2)), glecma_number_from_int32(102));
  EXPECT_EQ(get_value(a, at(A_DICT), name_key(a, "d2")), glecma_number_from_int32(12)) << "a dictionary";
  EXPECT_EQ(get_value(a, at(A_STORE), name_key(a, "s2")), glecma_number_from_int32(22)) << "a named store";
  EXPECT_EQ(get_value(a, at(A_MAP), index_key(a, 90000)), glecma_number_from_int32(56)) << "an element map";
  // The buffers hold their bytes, and this context pays for them.
  uint64_t paid = 0;
  const struct {
    uint32_t at;
    uint64_t length, max;
  } buffers[] = {{A_BUFFER, 13, GLECMA_BLOCK_FIXED}, {A_BUFFER_EMPTY, 0, GLECMA_BLOCK_FIXED},
      {A_BUFFER_RESIZABLE, 100, 1u << 20}, {A_BUFFER_LARGE, 1u << 20, GLECMA_BLOCK_FIXED}};
  for (const auto & row : buffers) {
    ASSERT_TRUE(glecma_value_is_array_buffer(a, get(a, at(row.at))));
    const GLECMA_DataBlock * block = glecma_buffer_block(a, get(a, at(row.at)));
    ASSERT_NE(block, nullptr);
    ASSERT_EQ(block->length, row.length);
    EXPECT_EQ(glecma_buffer_max_length(a, get(a, at(row.at))), row.max);
    uint64_t wrong = 0;
    for (uint64_t i = 0; i < row.length; i++) {
      wrong += block->base[i] != static_cast<uint8_t>(i * 7 + (i >> 8) + 1);
    }
    EXPECT_EQ(wrong, 0u);
    paid += block->charged;
  }
  EXPECT_EQ(grcore_context_memory_external(b.ctx), paid);
  ASSERT_TRUE(glecma_value_is_array_buffer(a, get(a, at(A_BUFFER_DETACHED))));
  EXPECT_EQ(glecma_buffer_block(a, get(a, at(A_BUFFER_DETACHED))), nullptr) << "a detached buffer came back alive";
  EXPECT_EQ(glecma_buffer_max_length(a, get(a, at(A_BUFFER_DETACHED))), 70u);
  // The views are of the buffers they were of, and go on following them.
  EXPECT_EQ(glecma_view_buffer(a, get(a, at(A_VIEW_FIXED))), get(a, at(A_BUFFER_RESIZABLE)));
  EXPECT_EQ(glecma_view_buffer(a, get(a, at(A_VIEW_TRACKING))), get(a, at(A_BUFFER_RESIZABLE)));
  EXPECT_EQ(glecma_view_buffer(a, get(a, at(A_DATA_VIEW))), get(a, at(A_BUFFER)));
  EXPECT_EQ(glecma_typed_array_kind(a, get(a, at(A_VIEW_FIXED))), GLECMA_KIND_UINT16);
  EXPECT_EQ(glecma_witness_of_view(a, get(a, at(A_VIEW_FIXED)), GLECMA_LENGTH_SEQ_CST).length, 6u);
  EXPECT_EQ(glecma_witness_of_view(a, get(a, at(A_VIEW_TRACKING)), GLECMA_LENGTH_SEQ_CST).length, 97u);
  EXPECT_EQ(glecma_witness_of_view(a, get(a, at(A_DATA_VIEW)), GLECMA_LENGTH_SEQ_CST).length, 12u);
  EXPECT_EQ(glecma_buffer_resize(a, at(A_BUFFER_RESIZABLE), 5000, nullptr, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_EQ(glecma_witness_of_view(a, get(a, at(A_VIEW_TRACKING)), GLECMA_LENGTH_SEQ_CST).length, 4997u);
  check_map_table(a, at(A_MAP_TABLE), at(A_OBJECT));
  check_weak_table(a, at(A_WEAK_TABLE), at(A_WEAK_KEYS));
  // The turn of the agent that took the image is not this one's: the target is not among the kept objects yet, and then it is.
  const GLECMA_Handle target = hold(a, GLECMA_TRUE);
  ASSERT_EQ(glecma_agent_set_root(a, GLECMA_ROOT_KEPT_ALIVE, GLECMA_UNDEFINED), GLECMA_OK);
  ASSERT_EQ(glecma_weak_ref_read(a, at(A_WEAK_REF), target, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, target), get(a, slot_at(a, at(A_WEAK_KEYS), 0)));
  EXPECT_FALSE(glecma_value_is_undefined(glecma_agent_root(a, GLECMA_ROOT_KEPT_ALIVE)));
  ASSERT_EQ(glecma_weak_ref_read(a, at(A_WEAK_REF_DEAD), target, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, target), GLECMA_UNDEFINED);
  check_registry(a, at(A_REGISTRY), at(A_WEAK_KEYS));
  ASSERT_TRUE(glecma_value_is_json_reader(a, get(a, at(A_JSON_READER))));
  ASSERT_EQ(glecma_realm_set_current(a, at(A_REALM_HELD), nullptr), GLECMA_OK);
  EXPECT_EQ(read_json(a, at(A_JSON_READER)), GLECMA_ERR_INVALID) << "a reader out of an image reads no more";
  const GLECMA_RegexpProgram * program = glecma_regexp_program_of(a, get(a, at(A_REGEXP_PROGRAM)));
  ASSERT_NE(program, nullptr);
  EXPECT_EQ(program->regex, nullptr);
  EXPECT_EQ(program->idle, nullptr);
  EXPECT_EQ(program->source, get(a, at(A_LATIN1)));
  const GLECMA_RegexpMatch * match = glecma_regexp_match_of(a, get(a, at(A_REGEXP_MATCH)));
  ASSERT_NE(match, nullptr);
  EXPECT_EQ(match->run, nullptr);
  EXPECT_EQ(match->begin, 2u);
  EXPECT_EQ(match->program, get(a, at(A_REGEXP_PROGRAM)));
  EXPECT_EQ(glecma_regexp_match_span(match)[3], 7u);
  // The restored heap goes on: it allocates, collects and keeps what it holds.
  GLECMA_Handle more = new_object(a, at(A_CHILD));
  EXPECT_TRUE(put(a, more, name_key(a, "z"), 9));
  collect(b);
  EXPECT_EQ(get_value(a, at(A_CHILD), index_key(a, 3)), glecma_number_from_int32(103));
}

// A table's hashes and chains are never read out of an image: a chain that loops or leaves the table, and a new seed, make no
// difference. A header that puts the arrays elsewhere than where the cell has room for them refuses the image.
TEST(HeapImage, ACollectionTableIsNotTrusted) {
  struct Case {
    const char * name;
    void (*spoil)(GLECMA_MapTable * t, uint32_t * arrays);
    bool taken;
  };
  const Case cases[] = {
      {"nothing", [](GLECMA_MapTable *, uint32_t *) {}, true},
      {"chains that loop", [](GLECMA_MapTable * t, uint32_t * x) {
         for (uint32_t i = 0; i < 2 * t->capacity; i++) {
           x[t->capacity + i] = 1;
         }
       }, true},
      {"links past the end", [](GLECMA_MapTable * t, uint32_t * x) {
         for (uint32_t i = 0; i < 3 * t->capacity; i++) {
           x[i] = 0xFFFFFFF0u;
         }
       }, true},
      {"a capacity of twice", [](GLECMA_MapTable * t, uint32_t *) { t->capacity *= 2; }, false},
      {"a capacity of none", [](GLECMA_MapTable * t, uint32_t *) { t->capacity = 0; }, false},
      {"one word an entry", [](GLECMA_MapTable * t, uint32_t *) { t->stride = 1; }, false},
      {"numbers there is no room for", [](GLECMA_MapTable * t, uint32_t *) { t->flags |= GLECMA_MAP_TABLE_SEQUENCES; }, false},
      {"more live than there are", [](GLECMA_MapTable * t, uint32_t *) { t->live = t->used + 1; }, false},
      {"a first entry past the last", [](GLECMA_MapTable * t, uint32_t *) { t->first = t->used + 1; }, false},
      {"a number no cursor can hold", [](GLECMA_MapTable * t, uint32_t *) { t->next_sequence = UINT64_MAX; }, false},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.name);
    Image image;
    {
      World a(steady());
      {
        Scope scope(a.agent);
        GLECMA_Handle object = new_object(a.agent, hold(a.agent, GLECMA_NULL)), t, both;
        new_map_table(a.agent, object, &t);
        ASSERT_EQ(glecma_slots_new(a.agent, 2, &both, nullptr), GLECMA_OK);
        ASSERT_EQ(glecma_slots_set(a.agent, both, 0, get(a.agent, t)), GLECMA_OK);
        ASSERT_EQ(glecma_slots_set(a.agent, both, 1, get(a.agent, object)), GLECMA_OK);
        ASSERT_EQ(glecma_agent_set_root(a.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(a.agent, both)), GLECMA_OK);
        GLECMA_MapTable * table = glecma_map_table_of(a.agent, get(a.agent, t));
        c.spoil(table, reinterpret_cast<uint32_t *>(glecma_map_table_entry(table, 8)));
      }
      ASSERT_EQ(take(a, &image), GRHEAP_OK);
    }
    for (GLECMA_RestoreSeed seed : {GLECMA_SEED_KEEP, GLECMA_SEED_REDRAW}) {
      Restored r;
      restore_into(&r, image.p, seed);
      EXPECT_EQ(r.restore_result, c.taken ? GRHEAP_OK : GRHEAP_ERR_INVALID) << r.why;
      if (r.restore_result == GRHEAP_OK) {
        Scope scope(r.w->agent);
        const GLECMA_Handle both = hold(r.w->agent, glecma_agent_root(r.w->agent, GLECMA_ROOT_PERSISTENT_TABLE));
        check_map_table(r.w->agent, slot_at(r.w->agent, both, 0), slot_at(r.w->agent, both, 1));
      }
    }
  }
}

// The index of a weak table is not read out of an image either: it may say anything, or be missing.
TEST(HeapImage, AWeakTableIsNotTrusted) {
  struct Case {
    const char * name;
    void (*spoil)(GLECMA_Agent * a, GLECMA_WeakTable * t, GLECMA_WeakIndex * x);
    bool taken;
  };
  const Case cases[] = {
      {"nothing", [](GLECMA_Agent *, GLECMA_WeakTable *, GLECMA_WeakIndex *) {}, true},
      {"chains that loop", [](GLECMA_Agent *, GLECMA_WeakTable *, GLECMA_WeakIndex * x) {
         for (uint32_t i = 0; i < 12; i++) {
           reinterpret_cast<uint32_t *>(x + 1)[i] = 1;
         }
         x->first_free = 1;
       }, true},
      {"links and counts past the end", [](GLECMA_Agent *, GLECMA_WeakTable *, GLECMA_WeakIndex * x) {
         for (uint32_t i = 0; i < 12; i++) {
           reinterpret_cast<uint32_t *>(x + 1)[i] = 0xFFFFFFF0u;
         }
         x->used = x->first_free = x->linked = 0xFFFFFFF0u;
       }, true},
      {"no index", [](GLECMA_Agent * a, GLECMA_WeakTable * t, GLECMA_WeakIndex *) {
         glecma_store(a, t, &t->index, GLECMA_UNDEFINED);
       }, true},
      {"another cell for an index", [](GLECMA_Agent * a, GLECMA_WeakTable * t, GLECMA_WeakIndex *) {
         glecma_store(a, t, &t->index, glecma_value_from_cell(GLECMA_TAG_OBJECT, t));
       }, true},
      {"a capacity of twice", [](GLECMA_Agent *, GLECMA_WeakTable * t, GLECMA_WeakIndex *) { t->capacity *= 2; }, false},
      {"a capacity of none", [](GLECMA_Agent *, GLECMA_WeakTable * t, GLECMA_WeakIndex *) { t->capacity = 0; }, false},
      {"an index of twice", [](GLECMA_Agent *, GLECMA_WeakTable *, GLECMA_WeakIndex * x) { x->capacity *= 2; }, false},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.name);
    Image image;
    {
      World a(steady());
      {
        Scope scope(a.agent);
        const GLECMA_Handle keys = weak_keys(a.agent);
        GLECMA_Handle t, both;
        new_weak_table(a.agent, keys, &t);
        ASSERT_EQ(glecma_slots_new(a.agent, 2, &both, nullptr), GLECMA_OK);
        ASSERT_EQ(glecma_slots_set(a.agent, both, 0, get(a.agent, t)), GLECMA_OK);
        ASSERT_EQ(glecma_slots_set(a.agent, both, 1, get(a.agent, keys)), GLECMA_OK);
        ASSERT_EQ(glecma_agent_set_root(a.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(a.agent, both)), GLECMA_OK);
        GLECMA_WeakTable * table = glecma_weak_table_of(a.agent, get(a.agent, t));
        c.spoil(a.agent, table, static_cast<GLECMA_WeakIndex *>(glecma_value_cell(table->index)));
      }
      ASSERT_EQ(take(a, &image), GRHEAP_OK);
    }
    for (GLECMA_RestoreSeed seed : {GLECMA_SEED_KEEP, GLECMA_SEED_REDRAW}) {
      Restored r;
      restore_into(&r, image.p, seed);
      EXPECT_EQ(r.restore_result, c.taken ? GRHEAP_OK : GRHEAP_ERR_INVALID) << r.why;
      if (r.restore_result == GRHEAP_OK) {
        Scope scope(r.w->agent);
        const GLECMA_Handle both = hold(r.w->agent, glecma_agent_root(r.w->agent, GLECMA_ROOT_PERSISTENT_TABLE));
        check_weak_table(r.w->agent, slot_at(r.w->agent, both, 0), slot_at(r.w->agent, both, 1));
      }
    }
  }
}

// Nor are the chains of a registry's records: used, or collected before anything has used them.
TEST(HeapImage, ARegistryIsNotTrusted) {
  struct Case {
    const char * name;
    void (*spoil)(GLECMA_Registry * t, uint32_t * arrays); // the states, hashes, nexts, befores and heads of four records
    bool taken;
  };
  const Case cases[] = {
      {"nothing", [](GLECMA_Registry *, uint32_t *) {}, true},
      {"chains that loop", [](GLECMA_Registry * t, uint32_t * x) {
         for (uint32_t i = 8; i < 20; i++) {
           x[i] = 1;
         }
         t->first = t->scan = 3;
       }, true},
      {"links and counts past the end", [](GLECMA_Registry * t, uint32_t * x) {
         for (uint32_t i = 4; i < 20; i++) {
           x[i] = 0xFFFFFFF0u;
         }
         t->count = t->dead = t->scan = t->first = 0xFFFFFFF0u;
       }, true},
      {"none said to be dead", [](GLECMA_Registry * t, uint32_t *) { t->dead = 0; }, true},
      {"a capacity of twice", [](GLECMA_Registry * t, uint32_t *) { t->capacity *= 2; }, false},
      {"a capacity of none", [](GLECMA_Registry * t, uint32_t *) { t->capacity = 0; }, false},
      {"more records than room", [](GLECMA_Registry * t, uint32_t *) { t->used = 5; }, false},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.name);
    Image image;
    {
      World a(steady());
      {
        Scope scope(a.agent);
        const GLECMA_Handle keys = weak_keys(a.agent);
        GLECMA_Handle registry, both;
        new_registry(a.agent, keys, &registry);
        ASSERT_EQ(glecma_slots_new(a.agent, 2, &both, nullptr), GLECMA_OK);
        ASSERT_EQ(glecma_slots_set(a.agent, both, 0, get(a.agent, registry)), GLECMA_OK);
        ASSERT_EQ(glecma_slots_set(a.agent, both, 1, get(a.agent, keys)), GLECMA_OK);
        ASSERT_EQ(glecma_agent_set_root(a.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(a.agent, both)), GLECMA_OK);
        GLECMA_Value word = GLECMA_UNDEFINED;
        ASSERT_TRUE(glecma_islot_get(a.agent, get(a.agent, registry), GLECMA_ISLOT_FINALIZATION_DATA, &word));
        GLECMA_Registry * table = glecma_registry_of(a.agent, word);
        ASSERT_EQ(table->capacity, 4u);
        c.spoil(table, reinterpret_cast<uint32_t *>(reinterpret_cast<uint64_t *>(table + 1) + 4));
      }
      ASSERT_EQ(take(a, &image), GRHEAP_OK);
    }
    for (const bool first : {false, true}) {
      Restored r;
      restore_into(&r, image.p, GLECMA_SEED_REDRAW);
      EXPECT_EQ(r.restore_result, c.taken ? GRHEAP_OK : GRHEAP_ERR_INVALID) << r.why;
      if (r.restore_result != GRHEAP_OK) {
        continue;
      }
      Scope scope(r.w->agent);
      const GLECMA_Handle both = hold(r.w->agent, glecma_agent_root(r.w->agent, GLECMA_ROOT_PERSISTENT_TABLE));
      if (first) { // the first target and the token die before anything has looked at the chains
        const GLECMA_Handle keys = slot_at(r.w->agent, both, 1);
        ASSERT_EQ(glecma_slots_set(r.w->agent, keys, 0, GLECMA_UNDEFINED), GLECMA_OK);
        ASSERT_EQ(glecma_slots_set(r.w->agent, keys, 1, GLECMA_UNDEFINED), GLECMA_OK);
        collect(*r.w);
        GLECMA_Value word = GLECMA_UNDEFINED;
        ASSERT_TRUE(glecma_islot_get(r.w->agent, get(r.w->agent, slot_at(r.w->agent, both, 0)), GLECMA_ISLOT_FINALIZATION_DATA, &word));
        const GLECMA_Handle table = hold(r.w->agent, word), held = hold(r.w->agent, GLECMA_UNDEFINED);
        for (int i = 0; i < 4; i++) {
          bool did = false;
          ASSERT_EQ(glecma_registry_take(r.w->agent, table, held, &did, nullptr, nullptr), GLECMA_OK);
          ASSERT_EQ(did, i < 3);
          EXPECT_EQ(get(r.w->agent, held), glecma_number(std::min(i, 2) + 40));
        }
      } else {
        check_registry(r.w->agent, slot_at(r.w->agent, both, 0), slot_at(r.w->agent, both, 1));
      }
    }
  }
}

/* ---- A realm's zone and clock ------------------------------------------------------------------ */

// An image of one realm with the zone and the clock given, the realm kept in the persistent root.
GRHEAP_Result take_zoned_realm(const GCHRON_Zone * zone, const GCHRON_Clock * clock, Image * out) {
  World a(steady());
  {
    Scope scope(a.agent);
    GLECMA_RealmOptions o = GLECMA_REALM_OPTIONS_INIT;
    o.zone = zone;
    o.clock = clock;
    GLECMA_Handle realm = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_create_with(a.agent, GLECMA_REALM_HOST_HELD, nullptr, &o, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_agent_set_root(a.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(a.agent, realm)), GLECMA_OK);
  }
  collect(a);
  return grheap_image_take(a.heap, nullptr, &out->p);
}

// A restore of such an image, settled with the database and the clock given.
struct Zoned {
  Restored r;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Result settled = GLECMA_ERR_INTERNAL;
  GLECMA_Agent * agent() { return r.w->agent; }
  Zoned(const GRHEAP_Image * image, GCHRON_ZoneDb * db, const GCHRON_Clock * clock) {
    WorldConfig c = steady();
    c.attach = false;
    r.w = std::make_unique<World>(c);
    World & w = *r.w;
    EXPECT_EQ(glecma_agent_attach_for_restore(w.ctx, &failure, &w.agent), GLECMA_OK);
    register_everything(w, &r.reg);
    GRHEAP_RestoreEnv env = GRHEAP_RESTORE_ENV_INIT(resolve, nullptr);
    EXPECT_EQ(grheap_image_instantiate(w.heap, image, &env), GRHEAP_OK);
    glecma_agent_set_zone_db(w.agent, db);
    glecma_agent_set_restore_clock(w.agent, clock);
    settled = glecma_agent_settle_restored(w.agent, GLECMA_SEED_KEEP, &failure);
  }
  GLECMA_Handle realm() { return hold(agent(), glecma_agent_root(agent(), GLECMA_ROOT_PERSISTENT_TABLE)); }
};

// The offset of a zone at the epoch.
int32_t offset_of(const GCHRON_Zone * zone) {
  GCHRON_ZoneInfo info{};
  EXPECT_EQ(gchron_zone_offset_at(zone, GCHRON_Instant{0, 0}, &info), GCHRON_OK);
  return info.offset_sec;
}

TEST(HeapImage, ARealmsZoneIsHeldByNameAndItsClockIsGivenAgain) {
  ZoneDb first, second;
  FixedClock then(1000), now(2000);
  const GCHRON_Zone * fixed = nullptr;
  const GCHRON_Zone * rule = nullptr;
  ASSERT_EQ(gchron_zonedb_fixed(first.db, -12600, &fixed), GCHRON_OK);
  ASSERT_EQ(gchron_zonedb_posix(first.db, "CET-1CEST,M3.5.0,M10.5.0/3", &rule), GCHRON_OK);
  for (const GCHRON_Zone * zone : {first.zone("Asia/Tokyo"), fixed, rule}) {
    Image image;
    ASSERT_EQ(take_zoned_realm(zone, then.get(), &image), GRHEAP_OK) << gchron_zone_restore_id(zone);
    Zoned z(image.p, second.db, now.get());
    ASSERT_EQ(z.settled, GLECMA_OK) << z.failure.message;
    Scope scope(z.agent());
    const GCHRON_Zone * found = glecma_realm_zone(z.agent(), z.realm());
    ASSERT_NE(found, nullptr);
    EXPECT_NE(found, zone) << "the other database's";
    EXPECT_STREQ(gchron_zone_restore_id(found), gchron_zone_restore_id(zone));
    EXPECT_EQ(offset_of(found), offset_of(zone));
    EXPECT_EQ(glecma_realm_now(z.agent(), z.realm()), 2000000.0) << "the clock given to the restore, not the source's";
  }
  // A realm that had no clock is given none, and one with no zone needs no database.
  Image image;
  ASSERT_EQ(take_zoned_realm(nullptr, nullptr, &image), GRHEAP_OK);
  Zoned z(image.p, nullptr, now.get());
  ASSERT_EQ(z.settled, GLECMA_OK);
  Scope scope(z.agent());
  EXPECT_EQ(glecma_realm_zone(z.agent(), z.realm()), nullptr);
  EXPECT_TRUE(std::isnan(glecma_realm_now(z.agent(), z.realm())));
}

// The image names the zone; the rules are those of the database it is restored under, with the same engine.
TEST(HeapImage, ARestoredZoneHasTheRulesOfTheDatabaseItIsRestoredUnder) {
  OneZoneDb before("Test/Zone", 3600), after("Test/Zone", 7200), other("Test/Other", 0);
  ASSERT_NE(before.zone, nullptr);
  ASSERT_NE(after.zone, nullptr);
  Image image;
  ASSERT_EQ(take_zoned_realm(before.zone, nullptr, &image), GRHEAP_OK);
  {
    Zoned z(image.p, after.db, nullptr);
    ASSERT_EQ(z.settled, GLECMA_OK) << z.failure.message;
    Scope scope(z.agent());
    EXPECT_EQ(offset_of(glecma_realm_zone(z.agent(), z.realm())), 7200);
  }
  // A database without the name, and none at all: the settle fails and says which zone, and may be done again.
  Zoned z(image.p, other.db, nullptr);
  EXPECT_EQ(z.settled, GLECMA_ERR_UNSUPPORTED);
  EXPECT_STREQ(glecma_agent_unrestored_zone(z.agent()), "Test/Zone");
  glecma_agent_set_zone_db(z.agent(), nullptr);
  EXPECT_EQ(glecma_agent_settle_restored(z.agent(), GLECMA_SEED_KEEP, &z.failure), GLECMA_ERR_INVALID);
  glecma_agent_set_zone_db(z.agent(), after.db);
  ASSERT_EQ(glecma_agent_settle_restored(z.agent(), GLECMA_SEED_KEEP, &z.failure), GLECMA_OK);
  EXPECT_STREQ(glecma_agent_unrestored_zone(z.agent()), "");
}

// A zone whose name is longer than a zone identifier may be has no form in an image, which must not be read back as UTC.
TEST(HeapImage, AZoneWithNoNameAnImageCanHoldRefusesTheImage) {
  const std::string name = "Test/" + std::string(150, 'A');
  OneZoneDb db(name.c_str(), 3600);
  ASSERT_NE(db.zone, nullptr);
  ASSERT_GT(std::strlen(gchron_zone_restore_id(db.zone)), GCHRON_ZONE_ID_MAX);
  Image image;
  EXPECT_EQ(take_zoned_realm(db.zone, nullptr, &image), GRHEAP_ERR_INVALID);
}

TEST(HeapImage, AnUnfinishedSuspendedFrameRefusesTheImageAndAFinishedOneDoesNot) {
  World a(steady());
  Scope scope(a.agent);
  GLECMA_Handle realm, cell;
  ASSERT_EQ(glecma_realm_create(a.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
  new_coroutine(a.agent, realm, &cell);
  ASSERT_EQ(glecma_agent_set_root(a.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(a.agent, cell)), GLECMA_OK);
  Image refused;
  EXPECT_EQ(grheap_image_take(a.heap, nullptr, &refused.p), GRHEAP_ERR_INVALID);
  glecma_coroutine_finish(a.heap, glecma_coroutine_of(a.agent, get(a.agent, cell)));
  Image taken;
  EXPECT_EQ(take(a, &taken), GRHEAP_OK);
}

// Its memory belongs to a live cluster, whose other agents may be writing it.
TEST(HeapImage, ASharedArrayBufferRefusesTheImage) {
  World a(steady());
  Scope scope(a.agent);
  {
    Scope inner(a.agent);
    GLECMA_Handle buffer = GLECMA_NO_HANDLE;
    GLECMA_BlockAnswer answer = GLECMA_BLOCK_OOM;
    ASSERT_EQ(glecma_shared_buffer_create(a.agent, GLECMA_NO_HANDLE, 8, GLECMA_BLOCK_FIXED, &buffer, &answer, nullptr), GLECMA_OK);
    ASSERT_EQ(answer, GLECMA_BLOCK_DONE);
    ASSERT_EQ(glecma_agent_set_root(a.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(a.agent, buffer)), GLECMA_OK);
  }
  Image refused;
  EXPECT_EQ(grheap_image_take(a.heap, nullptr, &refused.p), GRHEAP_ERR_INVALID);
  ASSERT_EQ(glecma_agent_set_root(a.agent, GLECMA_ROOT_PERSISTENT_TABLE, GLECMA_UNDEFINED), GLECMA_OK);
  EXPECT_EQ(grheap_collect(a.heap), GRHEAP_OK);
  Image taken;
  EXPECT_EQ(take(a, &taken), GRHEAP_OK) << "and once it is gone, no more";
}

// A pending asynchronous wait is in a queue of the cluster's, and its promise would never be settled by an agent that was restored.
TEST(HeapImage, APendingAsynchronousWaitRefusesTheImage) {
  WorldConfig config = steady();
  config.capabilities = GRCORE_CAPABILITY_SHARED_MEMORY;
  World a(config);
  Scope scope(a.agent);
  {
    Scope inner(a.agent);
    GLECMA_Handle buffer = GLECMA_NO_HANDLE, arguments = GLECMA_NO_HANDLE, job = GLECMA_NO_HANDLE;
    const GLECMA_Handle none = hold(a.agent, GLECMA_UNDEFINED);
    GLECMA_BlockAnswer answer = GLECMA_BLOCK_OOM;
    ASSERT_EQ(glecma_shared_buffer_create(a.agent, GLECMA_NO_HANDLE, 8, GLECMA_BLOCK_FIXED, &buffer, &answer, nullptr), GLECMA_OK);
    ASSERT_EQ(answer, GLECMA_BLOCK_DONE);
    ASSERT_EQ(glecma_slots_new(a.agent, 1, &arguments, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_async_waits_reserve(a.agent), GLECMA_OK);
    ASSERT_EQ(glecma_job_new(a.agent, none, arguments, none, &job), GLECMA_OK);
    // Its time is up already, and no program holds the buffer.
    glecma_async_waits_add(a.agent, 1, 0, get(a.agent, job), GLECMA_UNDEFINED, get(a.agent, buffer));
  }
  EXPECT_EQ(grheap_collect(a.heap), GRHEAP_OK);
  Image refused;
  EXPECT_EQ(grheap_image_take(a.heap, nullptr, &refused.p), GRHEAP_ERR_INVALID);
  glecma_async_waits_settle(a.agent);
  EXPECT_FALSE(glecma_job_queue_empty(a.agent));
  EXPECT_EQ(grheap_collect(a.heap), GRHEAP_OK);
  Image taken;
  EXPECT_EQ(take(a, &taken), GRHEAP_OK) << "what is left is a job like any other";
}

/* ---- The naming functions ----------------------------------------------------------------- */

TEST(HeapImage, ANativeIsFoundByItsIdAndByItsPointerAndAnUnknownIdIsRefused) {
  World w(steady());
  GLECMA_Agent * a = w.agent;
  EXPECT_EQ(glecma_native_by_id(a, 7), nullptr);
  EXPECT_EQ(glecma_native_id_of(a, &kNative), 0u);
  ASSERT_EQ(glecma_native_register(a, 7, &kNative, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_native_by_id(a, 7), &kNative);
  EXPECT_EQ(glecma_native_id_of(a, &kNative), 7u);
  EXPECT_EQ(glecma_native_by_id(a, 8), nullptr) << "an id nothing was registered under";
  EXPECT_EQ(glecma_native_by_id(a, 0), nullptr);
  EXPECT_EQ(glecma_native_id_of(a, nullptr), 0u);
  EXPECT_EQ(glecma_native_id_of(a, &kNativeOther), 0u);
  EXPECT_EQ(glecma_native_register(a, 7, &kNative, nullptr), GLECMA_OK) << "the same pair again is a no-op";
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_native_register(a, 7, &kNativeOther, &f), GLECMA_ERR_INVALID) << "one id, one entry";
  EXPECT_EQ(glecma_native_register(a, 8, &kNative, &f), GLECMA_ERR_INVALID) << "one entry, one id";
  EXPECT_EQ(glecma_native_register(a, 0, &kNativeOther, &f), GLECMA_ERR_INVALID) << "zero is no id";
  EXPECT_EQ(glecma_native_register(a, 9, nullptr, &f), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_native_register(a, GLECMA_NATIVE_ID_ENGINE | 5u, &kNativeOther, &f), GLECMA_ERR_INVALID)
      << "the ids with the top bit are the engine's";
  // The engine's own entry (each realm's %Function.prototype%) has an id from the attach.
  const GLECMA_Native * own = glecma_native_by_id(a, GLECMA_NATIVE_ID_ENGINE | 1u);
  ASSERT_NE(own, nullptr);
  EXPECT_EQ(glecma_native_id_of(a, own), GLECMA_NATIVE_ID_ENGINE | 1u);
  ASSERT_EQ(glecma_native_register(a, 9, &kNativeOther, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_native_by_id(a, 9), &kNativeOther);
  EXPECT_EQ(glecma_native_by_id(a, 7), &kNative) << "a second registration moved nothing";
}

namespace {

// An image of a heap holding one native function (id 7), one host object and
// an object under a shape: what a destination that does not match refuses.
void take_small(Image * image) {
  World a(steady());
  {
    Scope scope(a.agent);
    Registered reg;
    register_everything(a, &reg);
    GLECMA_Handle table;
    ASSERT_EQ(glecma_slots_new(a.agent, 3, &table, nullptr), GLECMA_OK);
    GLECMA_Handle fn;
    ASSERT_EQ(glecma_native_function_new(a.agent, &kNative, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_slots_set(a.agent, table, 0, get(a.agent, fn)), GLECMA_OK);
    GLECMA_Handle host;
    ASSERT_EQ(glecma_host_object_new(a.agent, reg.plain, GLECMA_NO_HANDLE, &host, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_slots_set(a.agent, table, 1, get(a.agent, host)), GLECMA_OK);
    ASSERT_EQ(glecma_agent_set_root(a.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(a.agent, table)), GLECMA_OK);
  }
  ASSERT_EQ(take(a, image), GRHEAP_OK);
}

}  // namespace

TEST(HeapImage, ADestinationThatDoesNotMatchTheSourceRefusesTheRestore) {
  Image image;
  take_small(&image);
  ASSERT_FALSE(::testing::Test::HasFailure());
  {
    Restored r;
    restore_into(&r, image.p, GLECMA_SEED_KEEP);
    EXPECT_EQ(r.restore_result, GRHEAP_OK) << "the control: a destination that matches restores; " << r.why;
  }
  {
    // No host type registered: the object's descriptor is not found.
    WorldConfig c = steady();
    c.attach = false;
    World w(c);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_agent_attach_for_restore(w.ctx, &f, &w.agent), GLECMA_OK);
    ASSERT_EQ(glecma_native_register(w.agent, 7, &kNative, nullptr), GLECMA_OK);
    GRHEAP_RestoreEnv env = GRHEAP_RESTORE_ENV_INIT(resolve, nullptr);
    EXPECT_NE(grheap_image_instantiate(w.heap, image.p, &env), GRHEAP_OK) << "no host type registered";
  }
  {
    // No native registered under id 7: the entry is not found.
    WorldConfig c = steady();
    c.attach = false;
    World w(c);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_agent_attach_for_restore(w.ctx, &f, &w.agent), GLECMA_OK);
    uint32_t t1, t2;
    kHostFinal.header.finalizer = host_finalize;
    ASSERT_EQ(glecma_host_type_register(w.agent, &kHostPlain.header, &t1, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_host_type_register(w.agent, &kHostFinal.header, &t2, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_native_register(w.agent, 9, &kNativeOther, nullptr), GLECMA_OK);
    GRHEAP_RestoreEnv env = GRHEAP_RESTORE_ENV_INIT(resolve, nullptr);
    EXPECT_NE(grheap_image_instantiate(w.heap, image.p, &env), GRHEAP_OK) << "an id nothing was registered under";
  }
  {
    // The host types in the other order: the shapes' type identities differ.
    WorldConfig c = steady();
    c.attach = false;
    World w(c);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_agent_attach_for_restore(w.ctx, &f, &w.agent), GLECMA_OK);
    uint32_t t1, t2;
    kHostFinal.header.finalizer = host_finalize;
    ASSERT_EQ(glecma_host_type_register(w.agent, &kHostFinal.header, &t2, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_host_type_register(w.agent, &kHostPlain.header, &t1, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_native_register(w.agent, 7, &kNative, nullptr), GLECMA_OK);
    GRHEAP_RestoreEnv env = GRHEAP_RESTORE_ENV_INIT(resolve, nullptr);
    EXPECT_NE(grheap_image_instantiate(w.heap, image.p, &env), GRHEAP_OK) << "types registered in another order";
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
