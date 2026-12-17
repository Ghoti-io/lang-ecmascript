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

// A host-defined type, defined here outside src/ as a host would define it:
// two strong value slots and raw bytes, the engine-neutral header followed
// by this engine's table, registered through the test-only registration,
// which fills the unset essential methods with the Ordinary ones. Its
// instances are ordinary objects to script; their slots keep what they hold
// alive and are rewritten when it moves; their raw bytes are never traced,
// and under the heap's torture a script value planted in them is found by
// the stray-word scan. Every suite here also runs under both torture modes.

#include "../driver.h"

#include "bigint/bigint.h"
#include "object/host.h"

#include <ghoti.io/runtime-heap/heap.h>

#include <cstring>
#include <vector>

using namespace glecma_test;

namespace {

struct Point {
  int32_t x;
  int32_t y;
  uint64_t spare[3];
};

// The type's one override: [[Get]] of "slot1" answers value slot 1.
GLECMA_Result point_get(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle r,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  GLECMA_Value key = get(agent, k);
  GLECMA_Handle slot1 = name_key(agent, "slot1");
  if (key == get(agent, slot1)) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    EXPECT_EQ(glecma_host_object_slot_get(agent, get(agent, o), 1, &v), GLECMA_OK);
    return glecma_done_value(agent, out, v, f);
  }
  return glecma_ordinary_get(agent, o, k, r, out, f);
}

GLECMA_HostType make_point_type(const char * name = "test_point") {
  GLECMA_HostType t{};
  t.header = GRCORE_HostType GRCORE_HOST_TYPE_INIT(name, 1);
  t.header.slot_count = 2;
  t.header.byte_count = sizeof(Point);
  t.table.table_size = sizeof(GLECMA_HostTable);
  t.table.methods.size = sizeof(GLECMA_ObjectMethods);
  t.table.methods.get = point_get;
  return t;
}

TEST(HostTypes, RegistrationFillsTheUnsetEssentialMethods) {
  World w;
  Scope scope(w.agent);
  static GLECMA_HostType point = make_point_type();
  uint32_t type = 0;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_host_type_register(w.agent, &point.header, &type, &f), GLECMA_OK) << (f.message ? f.message : "");
  const GLECMA_ObjectMethods * ordinary = glecma_ordinary_methods();
  EXPECT_EQ(point.table.methods.get, point_get) << "a set entry is kept";
  EXPECT_EQ(point.table.methods.get_own_property, ordinary->get_own_property);
  EXPECT_EQ(point.table.methods.own_property_keys, ordinary->own_property_keys);
  EXPECT_EQ(point.table.methods.call, nullptr) << "unset [[Call]]: not callable";
  uint32_t again = 0;
  ASSERT_EQ(glecma_host_type_register(w.agent, &point.header, &again, nullptr), GLECMA_OK);
  EXPECT_EQ(again, type);
  GLECMA_Handle o = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_host_object_new(w.agent, type, GLECMA_NO_HANDLE, &o, nullptr), GLECMA_OK);
  EXPECT_TRUE(glecma_value_is_host_object(w.agent, get(w.agent, o)));
  EXPECT_TRUE(glecma_value_is_ordinary_object(w.agent, get(w.agent, o)));
  EXPECT_EQ(glecma_host_object_type(w.agent, get(w.agent, o)), &point.header);
  EXPECT_EQ(glecma_methods_of(w.agent, get(w.agent, o)), &point.table.methods);
  EXPECT_FALSE(glecma_is_callable(w.agent, get(w.agent, o)));
  EXPECT_FALSE(glecma_value_is_host_object(w.agent, get(w.agent, new_object(w.agent))));
  EXPECT_EQ(glecma_host_object_new(w.agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &o, nullptr),
      GLECMA_ERR_INVALID);
}

TEST(HostTypes, RegistrationRefusesWhatThisBuildCannotRead) {
  World w;
  Scope scope(w.agent);
  uint32_t type = 0;
  static GLECMA_HostType sized = make_point_type("test_sized");
  sized.table.table_size = sizeof(GLECMA_HostTable) + 8u;
  EXPECT_EQ(glecma_host_type_register(w.agent, &sized.header, &type, nullptr), GLECMA_ERR_INVALID);
  static GLECMA_HostType flagged = make_point_type("test_flagged");
  flagged.table.flags = 0x80u;
  EXPECT_EQ(glecma_host_type_register(w.agent, &flagged.header, &type, nullptr), GLECMA_ERR_INVALID);
  static const uint32_t weak[] = {1};
  static GLECMA_HostType weakly = make_point_type("test_weak");
  weakly.header.weak_slots = weak;
  weakly.header.weak_slot_count = 1;
  EXPECT_EQ(glecma_host_type_register(w.agent, &weakly.header, &type, nullptr), GLECMA_ERR_INVALID);
  static GLECMA_HostType badname = make_point_type("9point");
  EXPECT_EQ(glecma_host_type_register(w.agent, &badname.header, &type, nullptr), GLECMA_ERR_INVALID);
  static GLECMA_HostType first = make_point_type("test_twice");
  static GLECMA_HostType second = make_point_type("test_twice");
  ASSERT_EQ(glecma_host_type_register(w.agent, &first.header, &type, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_host_type_register(w.agent, &second.header, &type, nullptr), GLECMA_ERR_INVALID)
      << "a name and version registered with another descriptor";
  EXPECT_EQ(glecma_host_type_fill(nullptr), GLECMA_ERR_INVALID);
}

// The slots are strong and traced by the engine's heap type: what only a slot
// holds survives every collection and is found where it moved to. The raw
// bytes are kept as written. The type's [[Get]] override reads slot 1; every
// other method is the Ordinary one.
TEST(HostTypes, SlotsKeepWhatTheyHoldAndRawBytesAreKept) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  static GLECMA_HostType point = make_point_type("test_point_slots");
  uint32_t type = 0;
  ASSERT_EQ(glecma_host_type_register(a, &point.header, &type, nullptr), GLECMA_OK);
  GLECMA_Handle proto = new_object(a);
  ASSERT_TRUE(put(a, proto, name_key(a, "inherited"), 9));
  GLECMA_Handle o = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_host_object_new(a, type, proto, &o, nullptr), GLECMA_OK);
  for (uint32_t i = 0; i < 2; i++) {
    GLECMA_Value v = GLECMA_NULL;
    ASSERT_EQ(glecma_host_object_slot_get(a, get(a, o), i, &v), GLECMA_OK);
    EXPECT_EQ(v, GLECMA_UNDEFINED);
  }
  GLECMA_Value unused = GLECMA_UNDEFINED;
  EXPECT_EQ(glecma_host_object_slot_get(a, get(a, o), 2, &unused), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_host_object_slot_set(a, o, 2, GLECMA_UNDEFINED), GLECMA_ERR_INVALID);
  size_t count = 0;
  auto * bytes = static_cast<Point *>(glecma_host_object_bytes(a, get(a, o), &count));
  ASSERT_NE(bytes, nullptr);
  ASSERT_EQ(count, sizeof(Point));
  EXPECT_EQ(bytes->x, 0);
  bytes->x = 3;
  bytes->y = -4;
  bytes->spare[0] = 0x0123456789abcdefull;
  {
    Scope inner(a);
    GLECMA_Handle held = new_object(a);
    EXPECT_TRUE(put(a, held, name_key(a, "mark"), 77));
    ASSERT_EQ(glecma_host_object_slot_set(a, o, 0, get(a, held)), GLECMA_OK);
    ASSERT_EQ(glecma_host_object_slot_set(a, o, 1, glecma_number_from_int32(42)), GLECMA_OK);
  }
  for (int round = 0; round < 3; round++) {
    collect(w);
    // Enough allocation between rounds that a moving collection moves.
    for (int i = 0; i < 50; i++) {
      Scope churn(a);
      (void)new_object(a);
    }
  }
  GLECMA_Value held = GLECMA_UNDEFINED;
  ASSERT_EQ(glecma_host_object_slot_get(a, get(a, o), 0, &held), GLECMA_OK);
  ASSERT_TRUE(glecma_value_is_ordinary_object(a, held)) << "what only a slot held was collected";
  EXPECT_EQ(get_value(a, hold(a, held), name_key(a, "mark")), glecma_number_from_int32(77));
  bytes = static_cast<Point *>(glecma_host_object_bytes(a, get(a, o), &count));
  EXPECT_EQ(bytes->x, 3);
  EXPECT_EQ(bytes->y, -4);
  EXPECT_EQ(bytes->spare[0], 0x0123456789abcdefull);
  // To script it is an ordinary object with the type's [[Get]].
  EXPECT_EQ(get(a, d.getp(o, name_key(a, "slot1"), o).v), glecma_number_from_int32(42));
  EXPECT_EQ(get(a, d.getp(o, name_key(a, "inherited"), o).v), glecma_number_from_int32(9));
  EXPECT_TRUE(d.setp(o, name_key(a, "own"), num(a, 5), o).b);
  EXPECT_EQ(list_length(a, d.keys(o).v), 1u);
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_op_set_integrity_level(a, o, GLECMA_INTEGRITY_FROZEN, &out, nullptr), GLECMA_OK);
  EXPECT_TRUE(d.finish(out, Kind::Bool).b);
  EXPECT_FALSE(d.setp(o, name_key(a, "own"), num(a, 6), o).b);
}

// One heap value of each reference tag, and a string large enough to have a
// mapping of its own.
struct Kind4 {
  const char * name;
  GLECMA_Handle value;
};

std::vector<Kind4> heap_values(GLECMA_Agent * a) {
  GLECMA_Handle big = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_bigint_from_int64(a, INT64_C(1) << 62, &big, nullptr), GLECMA_OK);
  return {{"object", new_object(a)}, {"string", name_key(a, "a string value")},
      {"large string", name_key(a, std::string(100000, 's'))}, {"symbol", symbol_key(a, "hidden")}, {"bigint", big}};
}

WorldConfig scanning() {
  WorldConfig c;
  c.torture = 1;
  c.verify = 1; // count, do not abort
  c.relocate = 0; // a planted word keeps naming its referent
  c.mark_torture = 0;
  return c;
}

// The stray-word scan: an instance made while the heap's torture is on is
// scanned at every marking trace, and a script value written into its raw
// bytes is found, whatever its kind. The controls, plain data in the same
// bytes and the same value in a slot, find nothing.
TEST(HostTypes, AScriptValueInRawBytesFailsTheStrayWordScan) {
  World w(scanning());
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  static GLECMA_HostType point = make_point_type("test_point_scan");
  uint32_t type = 0;
  ASSERT_EQ(glecma_host_type_register(a, &point.header, &type, nullptr), GLECMA_OK);
  GLECMA_Handle o = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_host_object_new(a, type, GLECMA_NO_HANDLE, &o, nullptr), GLECMA_OK);
  // Collects with `word` in the raw bytes and answers how many stray words
  // the scan counted; the bytes are cleared again.
  auto scan = [&](uint64_t word) {
    uint64_t before = w.stats().host_stray_words;
    static_cast<Point *>(glecma_host_object_bytes(a, get(a, o), nullptr))->spare[1] = word;
    collect(w);
    uint64_t found = w.stats().host_stray_words - before;
    static_cast<Point *>(glecma_host_object_bytes(a, get(a, o), nullptr))->spare[1] = 0;
    return found;
  };
  EXPECT_EQ(scan(0x0001000200030004ull), 0u) << "plain data";
  for (const Kind4 & k : heap_values(a)) {
    SCOPED_TRACE(k.name);
    ASSERT_EQ(glecma_host_object_slot_set(a, o, 0, get(a, k.value)), GLECMA_OK);
    EXPECT_EQ(scan(0), 0u) << "the value in a slot is not a stray";
    EXPECT_GT(scan(get(a, k.value)), 0u) << "a script value in raw bytes was not found";
  }
  EXPECT_EQ(w.stats().host_canary_violations, 0u);
}

// The engine writes no script value into raw bytes of its own accord: after
// values of every kind went through the slots and the object was used, the
// scan has found nothing. Planted defect 260 keeps a copy of a stored slot
// value in the raw bytes, which only the scan can see.
TEST(HostTypes, TheEngineLeavesNoScriptValueInRawBytes) {
  World w(scanning());
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  static GLECMA_HostType point = make_point_type("test_point_clean");
  uint32_t type = 0;
  ASSERT_EQ(glecma_host_type_register(a, &point.header, &type, nullptr), GLECMA_OK);
  GLECMA_Handle o = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_host_object_new(a, type, GLECMA_NO_HANDLE, &o, nullptr), GLECMA_OK);
  uint64_t before = w.stats().host_stray_words;
  for (const Kind4 & k : heap_values(a)) {
    SCOPED_TRACE(k.name);
    for (uint32_t i = 0; i < 2; i++) {
      ASSERT_EQ(glecma_host_object_slot_set(a, o, i, get(a, k.value)), GLECMA_OK);
    }
    EXPECT_TRUE(d.setp(o, name_key(a, "own"), k.value, o).b);
    collect(w);
    EXPECT_EQ(w.stats().host_stray_words - before, 0u);
  }
}

}  // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
