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

#include "realm/realm.h"
#include "unit/records.h"

#include "agent/agent_internal.h"
#include "builtins/builtins.h"
#include "env/env.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/islots.h"
#include "object/object_internal.h"

#include <ghoti.io/runtime-core/b/seeds.h>
#include <ghoti.io/chron/ecmascript.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/image.h>
#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/weak.h>

#include <stddef.h>
#include <math.h>
#include <string.h>

/* ---- The list -------------------------------------------------------------------------- */

typedef struct {
  const char * name;
  const char * feature;
  const char * filled_by;
} IntrinsicRow;

static const IntrinsicRow rows[GLECMA_INTRINSIC_COUNT] = {
#define GLECMA_INTRINSIC(id, name, feature, filled_by) [GLECMA_INTRINSIC_##id] = {name, feature, filled_by},
#include "realm/intrinsics.def"
#undef GLECMA_INTRINSIC
};

const char * glecma_intrinsic_name(GLECMA_Intrinsic which) {
  return (unsigned)which < GLECMA_INTRINSIC_COUNT ? rows[which].name : NULL;
}

const char * glecma_intrinsic_feature(GLECMA_Intrinsic which) {
  return (unsigned)which < GLECMA_INTRINSIC_COUNT ? rows[which].feature : NULL;
}

const char * glecma_intrinsic_filled_by(GLECMA_Intrinsic which) {
  return (unsigned)which < GLECMA_INTRINSIC_COUNT ? rows[which].filled_by : NULL;
}

const char * glecma_extension_name(GLECMA_Extension which) {
  static const char * const names[] = {
#define GLECMA_EXTENSION(id, name, filled_by) name,
#include "realm/extensions.def"
#undef GLECMA_EXTENSION
  };
  return (unsigned)which < GLECMA_EXTENSION_COUNT ? names[which] : NULL;
}

/* ---- The heap types ---------------------------------------------------------------------- */

typedef struct {
  uint64_t ordinal;
  uint32_t kind;
  uint32_t extensions_off; // bit i: extension i is off (GLECMA_RealmOptions)
  GLECMA_FeatureSet features;
  uint64_t random[4]; // the state of Math.random's generator, all zero until the realm's first call
  const GCHRON_Zone * zone;   // borrowed from the host's database; NULL is UTC, or a restored realm not yet settled
  const GCHRON_Clock * clock; // borrowed; NULL: the realm does not know the time
  GLECMA_ZoneCache zone_cache; // the interval of the zone's last offset; all zero in an image
  uint32_t had_clock;         // in an image: the realm had a clock, which the host gives again
  char zone_id[GCHRON_ZONE_ID_MAX + 1u]; // gchron_zone_restore_id of the zone, empty for none and for one with no name
  GLECMA_Value global_object;
  GLECMA_Value global_env;
  GLECMA_Value intrinsics;
  GLECMA_Value units;
  GLECMA_Value no_indexed_cell;
  GLECMA_Value iterator_cell;
  GLECMA_Value promise_prototype_cell;
  GLECMA_Value promise_species_cell;
  GLECMA_Value string_prototype_cell;
  GLECMA_Value string_iterator_cell;
  GLECMA_Value array_prototype_cell;
  GLECMA_Value array_species_cell;
  GLECMA_Value array_iterator_cell;
  GLECMA_Value typedarray_prototype_cell;
  GLECMA_Value typedarray_species_cell;
  GLECMA_Value typedarray_iterator_cell;
  GLECMA_Value map_iterator_cell;
  GLECMA_Value set_iterator_cell;
  GLECMA_Value regexp_prototype_cell;
  GLECMA_Value regexp_species_cell;
  GLECMA_Value regexp_string_iterator_cell;
  GLECMA_Value regexp_last_match; // the match cell the legacy statics read, or undefined before the first match
  GLECMA_Value regexp_last_input; // what was assigned to `RegExp.input` since that match, or undefined
  GLECMA_Value host_defined;
} RealmCell;

#define REALM_WORDS 24u

static void realm_trace(GRHEAP_Tracer * tracer, void * payload) {
  RealmCell * c = payload;
  GLECMA_Value * words = &c->global_object;
  for (unsigned i = 0; i < REALM_WORDS; i++) {
    grheap_trace_word(tracer, &words[i]);
  }
}

_Static_assert(offsetof(RealmCell, host_defined) == offsetof(RealmCell, global_object) + (REALM_WORDS - 1u) * sizeof(GLECMA_Value),
    "the realm's traced words are contiguous");

typedef struct {
  uint32_t held_used;
  uint32_t weak_capacity;
  uint32_t weak_used;
  uint32_t weak_live;
  GLECMA_Value held;    ///< A slot array of the host-held realms, strong; undefined when none yet.
  GLECMA_Value current; ///< The current realm, or undefined; strong.
  GLECMA_Value slot_names; ///< The private names that key the internal slots (object/islots.h), strong; undefined until used.
  uint64_t slots[];     ///< Weak: the realms that are collectable.
} RealmTable;

static void table_trace(GRHEAP_Tracer * tracer, void * payload) {
  RealmTable * t = payload;
  grheap_trace_word(tracer, &t->held);
  grheap_trace_word(tracer, &t->current);
  grheap_trace_word(tracer, &t->slot_names);
}

// The heap's report of the slots a collection cleared: each held a realm the
// count included.
static void table_cleared(GRHEAP_Heap * heap, void * payload) {
  RealmTable * t = payload;
  size_t cursor = 0, index = 0;
  while (grheap_weak_cleared_next(heap, payload, &cursor, &index)) {
    t->weak_live--;
  }
}

static const GRHEAP_WeakSpec table_weak = {GRHEAP_WEAK_ARRAY, offsetof(RealmTable, slots), 0, 0, true, table_cleared};

// A realm's zone and clock are the host's, so an image holds the zone's name and never an address or a rule, and no form of
// the clock. A zone that has no name cannot be named, and the take is refused rather than made UTC.
static GRHEAP_Result realm_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)writer;
  RealmCell * c = payload;
  if (c->zone != NULL && c->zone_id[0] == '\0') {
    return GRHEAP_ERR_INVALID;
  }
  c->had_clock = c->clock != NULL || c->had_clock != 0;
  c->zone = NULL;
  c->clock = NULL;
  memset(&c->zone_cache, 0, sizeof(c->zone_cache));
  return GRHEAP_OK;
}

static GRHEAP_Result realm_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)reader;
  (void)user;
  RealmCell * c = payload;
  c->zone = NULL; // whatever the bytes said
  c->clock = NULL;
  memset(&c->zone_cache, 0, sizeof(c->zone_cache));
  return memchr(c->zone_id, '\0', sizeof(c->zone_id)) != NULL ? GRHEAP_OK : GRHEAP_ERR_INVALID;
}

static const GRHEAP_Type realm_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript realm", sizeof(RealmCell), realm_trace, NULL,
    NULL, realm_snapshot, realm_restore, &glecma_value_codec);
// The realm table is the one heap object every agent has (attach makes it), so
// it carries the agent's own counters through an image: the hash seed and
// epoch the indexes of the heap were taken under, the unit records numbered,
// the symbol serial (a symbol's
// hash is made from it, and it is never reused) and the realm ordinals drawn
// (an ordinal is never reused). The restore hook only reads them into the
// agent, which applies them when it is settled (glecma_agent_settle_restored):
// a restore that fails part way leaves the agent as it was.
static GRHEAP_Result table_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)payload;
  const GLECMA_Agent * agent = glecma_agent_of(context);
  if (agent == NULL) {
    return GRHEAP_ERR_INVALID;
  }
  GRHEAP_Result r = grheap_image_writer_u64(writer, agent->hash_seed);
  if (r == GRHEAP_OK) {
    r = grheap_image_writer_u32(writer, agent->hash_epoch);
  }
  if (r == GRHEAP_OK) {
    r = grheap_image_writer_u64(writer, agent->symbol_serial);
  }
  if (r == GRHEAP_OK) {
    r = grheap_image_writer_u64(writer, agent->realm_ordinals_drawn);
  }
  if (r == GRHEAP_OK) {
    r = grheap_image_writer_u64(writer, agent->unit_records_drawn);
  }
  return r;
}

static GRHEAP_Result table_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)payload;
  (void)user;
  GLECMA_Agent * agent = glecma_agent_of(context);
  GLECMA_RestoredCounters c = {false, 0, 0, 0, 0, 0};
  if (agent == NULL || grheap_image_reader_u64(reader, &c.hash_seed) != GRHEAP_OK ||
      grheap_image_reader_u32(reader, &c.hash_epoch) != GRHEAP_OK ||
      grheap_image_reader_u64(reader, &c.symbol_serial) != GRHEAP_OK ||
      grheap_image_reader_u64(reader, &c.realm_ordinals_drawn) != GRHEAP_OK ||
      grheap_image_reader_u64(reader, &c.unit_records_drawn) != GRHEAP_OK) {
    return GRHEAP_ERR_INVALID;
  }
  c.valid = true;
  agent->restored = c;
  return GRHEAP_OK;
}

static const GRHEAP_Type table_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript realm table", sizeof(RealmTable),
    table_trace, NULL, &table_weak, table_snapshot, table_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_realm_type(void) {
  return &realm_type;
}

const GRHEAP_Type * glecma_realm_table_type(void) {
  return &table_type;
}

/* ---- Finding ------------------------------------------------------------------------------- */

static RealmTable * table_of(const GLECMA_Agent * agent) {
  GLECMA_Value v = agent->roots[GLECMA_ROOT_REALM_TABLE];
  return glecma_value_is_object(v) ? glecma_value_cell(v) : NULL;
}

static RealmCell * realm_ptr(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return glecma_type_of(agent, cell) == &realm_type ? cell : NULL;
}

static RealmCell * realm_h(const GLECMA_Agent * agent, GLECMA_Handle h) {
  GLECMA_Value v;
  if (glecma_handle_get(agent, h, &v) != GLECMA_OK) {
    return NULL;
  }
  return realm_ptr(agent, v);
}

bool glecma_value_is_realm(const GLECMA_Agent * agent, GLECMA_Value v) {
  return realm_ptr(agent, v) != NULL;
}

static GLECMA_Result invalid(GLECMA_Failure * failure, const char * message) {
  return glecma_object_invalid(failure, message);
}

/* ---- The table --------------------------------------------------------------------------- */

GLECMA_Result glecma_realm_table_init(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  void * cell = NULL;
  GLECMA_Result r = glecma_alloc_with(agent, &table_type, offsetof(RealmTable, slots), GRHEAP_LIFETIME_LONG, &cell,
      failure);
  if (r != GLECMA_OK) {
    return r;
  }
  RealmTable * t = cell;
  t->held_used = 0;
  t->weak_capacity = 0;
  t->weak_used = 0;
  t->weak_live = 0;
  glecma_store(agent, t, &t->held, GLECMA_UNDEFINED);
  glecma_store(agent, t, &t->current, GLECMA_UNDEFINED);
  glecma_store(agent, t, &t->slot_names, GLECMA_UNDEFINED);
  return glecma_agent_set_root(agent, GLECMA_ROOT_REALM_TABLE, glecma_value_from_cell(GLECMA_TAG_OBJECT, t)) == GLECMA_OK
             ? GLECMA_OK
             : GLECMA_ERR_INTERNAL;
}

static uint32_t held_capacity(const RealmTable * t) {
  uint32_t n = 0;
  if (glecma_value_is_object(t->held)) {
    glecma_slots_value_words(t->held, &n);
  }
  return n;
}

// Makes room for one more realm of the kind: a held list or weak array that
// has a free place. A new table is built when the weak array is full (its
// size is part of the object), with the live realms copied in order; the held
// list is grown in place by a bigger slot array. GC points; a refusal leaves
// the table as it was.
static GLECMA_Result ensure_room(GLECMA_Agent * agent, GLECMA_RealmKind kind, GLECMA_Failure * failure) {
  RealmTable * t = table_of(agent);
  if (kind == GLECMA_REALM_HOST_HELD) {
    uint32_t cap = held_capacity(t);
    if (t->held_used < cap) {
      return GLECMA_OK;
    }
    GLECMA_Result r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Handle grown, old;
    uint32_t want = cap == 0 ? 8u : cap * 2u;
    if (cap == 0) {
      r = glecma_slots_new_with(agent, want, GRHEAP_LIFETIME_LONG, &grown, failure);
    } else {
      r = glecma_handle_new(agent, t->held, &old, failure);
      if (r == GLECMA_OK) {
        r = glecma_slots_resize(agent, old, want, &grown, failure);
      }
    }
    if (r == GLECMA_OK) {
      t = table_of(agent);
      glecma_store(agent, t, &t->held, glecma_hv(agent, grown));
    }
    (void)glecma_scope_close(agent);
    return r;
  }
  if (t->weak_used < t->weak_capacity) {
    return GLECMA_OK;
  }
  uint32_t live = t->weak_live;
  uint64_t want = live < 8u ? 16u : (uint64_t)live * 2u;
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle placeholder;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &placeholder, failure);
  void * cell = NULL;
  if (r == GLECMA_OK) {
    r = glecma_alloc_with(agent, &table_type, offsetof(RealmTable, slots) + (size_t)want * sizeof(uint64_t),
        GRHEAP_LIFETIME_LONG, &cell, failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  RealmTable * n = cell;
  t = table_of(agent); // after the GC point
  n->held_used = t->held_used;
  n->weak_capacity = (uint32_t)want;
  n->weak_used = 0;
  n->weak_live = 0;
  glecma_store(agent, n, &n->held, t->held);
  glecma_store(agent, n, &n->current, t->current);
  glecma_store(agent, n, &n->slot_names, t->slot_names);
  for (uint32_t i = 0; i < t->weak_used; i++) {
    uint64_t word = grheap_weak_read_word(agent->heap, t, &t->slots[i]);
    if (word != 0) {
      (void)grheap_store_word(agent->heap, n, &n->slots[n->weak_used], word);
      n->weak_used++;
      n->weak_live++;
    }
  }
  (void)glecma_agent_set_root(agent, GLECMA_ROOT_REALM_TABLE, glecma_value_from_cell(GLECMA_TAG_OBJECT, n));
  (void)glecma_scope_close(agent);
  return GLECMA_OK;
}

static void table_add_weak(GLECMA_Agent * agent, GLECMA_Value realm) {
  RealmTable * t = table_of(agent);
  (void)grheap_store_word(agent->heap, t, &t->slots[t->weak_used], realm);
  t->weak_used++;
  t->weak_live++;
}

static void table_add_held(GLECMA_Agent * agent, GLECMA_Value realm) {
  RealmTable * t = table_of(agent);
  uint32_t n = 0;
  GLECMA_Value * words = glecma_slots_value_words(t->held, &n);
  glecma_store(agent, glecma_value_cell(t->held), &words[t->held_used], realm);
  t->held_used++;
}

// After a heap image is restored: the slots the image wrote cleared (a
// collectable realm nothing reached) were never reported to the table's
// `cleared` hook, which reports a collection's clearing, so the count of live
// collectable realms the table carried is recounted from the slots.
void glecma_realm_recount(GLECMA_Agent * agent) {
  RealmTable * t = table_of(agent);
  if (t == NULL) {
    return;
  }
  uint32_t live = 0;
  for (uint32_t i = 0; i < t->weak_used; i++) {
    if (grheap_weak_read_word(agent->heap, t, &t->slots[i]) != 0) {
      live++;
    }
  }
  t->weak_live = live;
}

/* ---- The zone and the clock ------------------------------------------------------------------- */

#define TIME_VALUE_MAX_MS GCHRON_ECMASCRIPT_TIME_MAX_MS

const GCHRON_Zone * glecma_realm_zone(const GLECMA_Agent * agent, GLECMA_Handle realm) {
  const RealmCell * rc = agent == NULL ? NULL : realm_h(agent, realm);
  return rc == NULL ? NULL : rc->zone;
}

static GLECMA_LocalZone local_zone(RealmCell * rc) {
  GLECMA_LocalZone local = {NULL, NULL};
  if (rc != NULL) {
    local.zone = rc->zone;
    local.cache = &rc->zone_cache;
  }
  return local;
}

GLECMA_LocalZone glecma_realm_local_zone(const GLECMA_Agent * agent, GLECMA_Handle realm) {
  return local_zone(agent == NULL ? NULL : realm_h(agent, realm));
}

GLECMA_LocalZone glecma_realm_current_local_zone(const GLECMA_Agent * agent) {
  return local_zone(realm_ptr(agent, glecma_realm_current_word(agent)));
}

double glecma_realm_now(GLECMA_Agent * agent, GLECMA_Handle realm) {
  const RealmCell * rc = agent == NULL ? NULL : realm_h(agent, realm);
  GCHRON_Instant now;
  if (rc == NULL || rc->clock == NULL || gchron_clock_now(rc->clock, &now) != GCHRON_OK ||
      now.sec > TIME_VALUE_MAX_MS / 1000 || now.sec < -(TIME_VALUE_MAX_MS / 1000)) {
    return (double)NAN;
  }
  const int64_t ms = now.sec * 1000 + now.nsec / 1000000; // nsec is never negative, so this rounds down
  return ms > TIME_VALUE_MAX_MS ? (double)NAN : (double)ms;
}

static GLECMA_Result settle_zone(GLECMA_Agent * agent, RealmCell * rc, GLECMA_Failure * failure) {
  if (rc->zone_id[0] != '\0' && rc->zone == NULL) {
    if (agent->zone_db == NULL) {
      memcpy(agent->unrestored_zone, rc->zone_id, sizeof(rc->zone_id));
      glecma_failure_set(failure, GLECMA_ERR_INVALID,
          "A realm of the image has a time zone and the agent has no zone database to find it in", NULL, NULL, 0, NULL);
      return GLECMA_ERR_INVALID;
    }
    const GCHRON_Zone * zone = NULL;
    const GCHRON_Result r = gchron_zonedb_restore(agent->zone_db, rc->zone_id, &zone);
    if (r != GCHRON_OK) {
      memcpy(agent->unrestored_zone, rc->zone_id, sizeof(rc->zone_id));
      const GLECMA_Result result = r == GCHRON_ERR_OOM ? GLECMA_ERR_OOM : GLECMA_ERR_UNSUPPORTED;
      glecma_failure_set(failure, result, "The zone database does not have the time zone of a realm of the image", NULL,
          NULL, 0, NULL);
      return result;
    }
    rc->zone = zone;
  }
  if (rc->had_clock != 0) {
    rc->clock = agent->restore_clock;
  }
  return GLECMA_OK;
}

GLECMA_Result glecma_realm_settle_zones(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  RealmTable * t = agent == NULL ? NULL : table_of(agent);
  if (t == NULL) {
    return invalid(failure, "A NULL agent");
  }
  agent->unrestored_zone[0] = '\0';
  uint32_t n = 0;
  const GLECMA_Value * held = t->held_used == 0 ? NULL : glecma_slots_value_words(t->held, &n);
  for (uint32_t i = 0; i < t->held_used + t->weak_used; i++) {
    const GLECMA_Value word = i < t->held_used
        ? held[i]
        : grheap_weak_read_word(agent->heap, t, &t->slots[i - t->held_used]);
    RealmCell * rc = word == 0 ? NULL : realm_ptr(agent, word);
    if (rc != NULL) {
      const GLECMA_Result r = settle_zone(agent, rc, failure);
      if (r != GLECMA_OK) {
        return r;
      }
    }
  }
  return GLECMA_OK;
}

uint32_t glecma_realm_live_count(const GLECMA_Agent * agent) {
  const RealmTable * t = table_of(agent);
  return t == NULL ? 0u : t->held_used + t->weak_live;
}

uint32_t glecma_realm_held_count(const GLECMA_Agent * agent) {
  const RealmTable * t = table_of(agent);
  return t == NULL ? 0u : t->held_used;
}

uint64_t glecma_realm_ordinals_drawn(const GLECMA_Agent * agent) {
  return agent == NULL ? 0u : agent->realm_ordinals_drawn;
}

GLECMA_Result glecma_realm_ordinals_set(GLECMA_Agent * agent, uint64_t drawn) {
  if (agent == NULL || drawn < agent->realm_ordinals_drawn || drawn > GLECMA_REALM_ORDINAL_LAST) {
    return GLECMA_ERR_INVALID;
  }
  agent->realm_ordinals_drawn = drawn;
  return GLECMA_OK;
}

GLECMA_Value glecma_realm_slot_names(const GLECMA_Agent * agent) {
  const RealmTable * t = table_of(agent);
  return t == NULL ? GLECMA_UNDEFINED : t->slot_names;
}

GLECMA_Result glecma_realm_set_slot_names(GLECMA_Agent * agent, GLECMA_Handle names) {
  RealmTable * t = table_of(agent);
  if (t == NULL) {
    return GLECMA_ERR_INVALID;
  }
  glecma_store(agent, t, &t->slot_names, glecma_hv(agent, names));
  return GLECMA_OK;
}

/* ---- Making a realm -------------------------------------------------------------------------- */

static GLECMA_Result return_undefined(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  (void)arguments;
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

// %Function.prototype% is itself a function that accepts any arguments and
// returns undefined (clause 20.2.3).
static const GLECMA_Native function_prototype_entry = {sizeof(GLECMA_Native), 0, "", return_undefined};

// The engine's own natives, registered under ids of its own when an agent
// attaches, so that a heap image holding one (each realm's %Function.prototype%)
// names it and a restore finds it again. Rows are only appended.
GLECMA_Result glecma_realm_natives_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_native_register_engine(agent, 1u, &function_prototype_entry, failure);
  return r == GLECMA_OK ? glecma_builtins_natives_register(agent, failure) : r;
}

typedef struct {
  GLECMA_Intrinsic which;
  GLECMA_Intrinsic proto; ///< The row whose object is its prototype, or the count for %Object.prototype%'s.
} ProtoRow;

// The ordinary objects realm creation makes besides %Object.prototype% and
// %Function.prototype%: each a plain object whose prototype is the one named.
static const ProtoRow ordinary_rows[] = {
    {GLECMA_INTRINSIC_ERROR_PROTOTYPE, GLECMA_INTRINSIC_OBJECT_PROTOTYPE},
    {GLECMA_INTRINSIC_EVAL_ERROR_PROTOTYPE, GLECMA_INTRINSIC_ERROR_PROTOTYPE},
    {GLECMA_INTRINSIC_RANGE_ERROR_PROTOTYPE, GLECMA_INTRINSIC_ERROR_PROTOTYPE},
    {GLECMA_INTRINSIC_REFERENCE_ERROR_PROTOTYPE, GLECMA_INTRINSIC_ERROR_PROTOTYPE},
    {GLECMA_INTRINSIC_SYNTAX_ERROR_PROTOTYPE, GLECMA_INTRINSIC_ERROR_PROTOTYPE},
    {GLECMA_INTRINSIC_TYPE_ERROR_PROTOTYPE, GLECMA_INTRINSIC_ERROR_PROTOTYPE},
    {GLECMA_INTRINSIC_URI_ERROR_PROTOTYPE, GLECMA_INTRINSIC_ERROR_PROTOTYPE},
    {GLECMA_INTRINSIC_AGGREGATE_ERROR_PROTOTYPE, GLECMA_INTRINSIC_ERROR_PROTOTYPE},
    {GLECMA_INTRINSIC_INTRINSICS_TEST_ONLY, GLECMA_INTRINSIC_OBJECT_PROTOTYPE},
};

static GLECMA_Result set_intrinsic(GLECMA_Agent * agent, GLECMA_Handle array, GLECMA_Intrinsic which, GLECMA_Handle value) {
  return glecma_slots_set(agent, array, (uint32_t)which, glecma_hv(agent, value));
}

GLECMA_Result glecma_realm_set_intrinsic(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Intrinsic which,
    GLECMA_Handle value) {
  RealmCell * rc = realm_h(agent, realm);
  if (rc == NULL || (unsigned)which >= GLECMA_INTRINSIC_COUNT || !glecma_value_is_object(rc->intrinsics)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Handle array;
  GLECMA_Result r = glecma_handle_new(agent, rc->intrinsics, &array, NULL);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_slots_set(agent, array, (uint32_t)which, glecma_hv(agent, value));
  glecma_handle_drop_last(agent);
  return r;
}

static GLECMA_Result get_intrinsic(GLECMA_Agent * agent, GLECMA_Handle array, GLECMA_Intrinsic which, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_slots_get(agent, array, (uint32_t)which, &v);
  return glecma_handle_new(agent, v, out, failure);
}

/* The cells that name properties of the realm's own objects (object/cells.def), made once the tables have filled the
 * objects: each row is one object with the property names and the well-known symbols its cell names on it. A row with no
 * name names every property the tables gave the object that can change. */
typedef struct {
  GLECMA_CellKind kind;
  GLECMA_Intrinsic object;
  const char * names[4];        // NULL past the last
  GLECMA_WellKnown symbols[2];  // GLECMA_WELL_KNOWN_COUNT past the last
} NamedRow;

#define ITERATION(object)                                                                                              \
  {GLECMA_CELL_ITERATOR_PROTOTYPE_INITIAL, GLECMA_INTRINSIC_##object, {"next", "return", "throw", NULL},               \
    {GLECMA_WELL_KNOWN_ITERATOR, GLECMA_WELL_KNOWN_ASYNC_ITERATOR}}

static const NamedRow named_rows[] = {
  ITERATION(ITERATOR_PROTOTYPE),
  ITERATION(ASYNC_ITERATOR_PROTOTYPE),
  ITERATION(ITERATOR_HELPER_PROTOTYPE),
  ITERATION(WRAP_FOR_VALID_ITERATOR_PROTOTYPE),
  ITERATION(GENERATOR_PROTOTYPE),
  ITERATION(ASYNC_GENERATOR_PROTOTYPE),
  {GLECMA_CELL_PROMISE_PROTOTYPE_INITIAL, GLECMA_INTRINSIC_PROMISE_PROTOTYPE, {"then", "catch", "finally", "constructor"},
    {GLECMA_WELL_KNOWN_TO_STRING_TAG, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_PROMISE_SPECIES, GLECMA_INTRINSIC_PROMISE, {"resolve", NULL}, {GLECMA_WELL_KNOWN_SPECIES, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_PROMISE_SPECIES, GLECMA_INTRINSIC_PROMISE_PROTOTYPE, {"constructor", NULL},
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_STRING_PROTOTYPE_INITIAL, GLECMA_INTRINSIC_STRING_PROTOTYPE, {NULL}, {GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_STRING_ITERATOR_INITIAL, GLECMA_INTRINSIC_STRING_PROTOTYPE, {NULL},
    {GLECMA_WELL_KNOWN_ITERATOR, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_STRING_ITERATOR_INITIAL, GLECMA_INTRINSIC_STRING_ITERATOR_PROTOTYPE, {"next", NULL},
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_ARRAY_PROTOTYPE_INITIAL, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, {NULL}, {GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_ARRAY_SPECIES, GLECMA_INTRINSIC_ARRAY, {NULL}, {GLECMA_WELL_KNOWN_SPECIES, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_ARRAY_SPECIES, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, {"constructor", NULL},
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_ARRAY_ITERATOR_INITIAL, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, {"values", "keys", "entries", NULL},
    {GLECMA_WELL_KNOWN_ITERATOR, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_ARRAY_ITERATOR_INITIAL, GLECMA_INTRINSIC_ARRAY_ITERATOR_PROTOTYPE, {"next", NULL},
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_TYPEDARRAY_PROTOTYPE_INITIAL, GLECMA_INTRINSIC_TYPED_ARRAY_PROTOTYPE, {NULL}, {GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_TYPEDARRAY_ITERATOR_INITIAL, GLECMA_INTRINSIC_TYPED_ARRAY_PROTOTYPE, {"values", "keys", "entries", NULL},
    {GLECMA_WELL_KNOWN_ITERATOR, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_TYPEDARRAY_SPECIES, GLECMA_INTRINSIC_TYPED_ARRAY, {NULL}, {GLECMA_WELL_KNOWN_SPECIES, GLECMA_WELL_KNOWN_COUNT}},
#define GLECMA_ELEMENT_KIND(id, name, constructor, bytes, big)                                                         \
  {GLECMA_CELL_TYPEDARRAY_PROTOTYPE_INITIAL, GLECMA_INTRINSIC_##constructor##_PROTOTYPE, {NULL}, {GLECMA_WELL_KNOWN_COUNT}}, \
  {GLECMA_CELL_TYPEDARRAY_PROTOTYPE_INITIAL, GLECMA_INTRINSIC_##constructor##_PROTOTYPE, {"length", NULL},             \
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},                                                               \
  {GLECMA_CELL_TYPEDARRAY_SPECIES, GLECMA_INTRINSIC_##constructor, {NULL}, {GLECMA_WELL_KNOWN_SPECIES, GLECMA_WELL_KNOWN_COUNT}}, \
  {GLECMA_CELL_TYPEDARRAY_SPECIES, GLECMA_INTRINSIC_##constructor##_PROTOTYPE, {"constructor", NULL},                  \
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},
#include "buffer/kinds.def"
#undef GLECMA_ELEMENT_KIND
  {GLECMA_CELL_TYPEDARRAY_SPECIES, GLECMA_INTRINSIC_ARRAY_BUFFER, {NULL}, {GLECMA_WELL_KNOWN_SPECIES, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_TYPEDARRAY_SPECIES, GLECMA_INTRINSIC_ARRAY_BUFFER_PROTOTYPE, {"constructor", NULL},
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_MAP_ITERATOR_INITIAL, GLECMA_INTRINSIC_MAP_PROTOTYPE, {NULL},
    {GLECMA_WELL_KNOWN_ITERATOR, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_MAP_ITERATOR_INITIAL, GLECMA_INTRINSIC_MAP_ITERATOR_PROTOTYPE, {"next", NULL},
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_SET_ITERATOR_INITIAL, GLECMA_INTRINSIC_SET_PROTOTYPE, {NULL},
    {GLECMA_WELL_KNOWN_ITERATOR, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_SET_ITERATOR_INITIAL, GLECMA_INTRINSIC_SET_ITERATOR_PROTOTYPE, {"next", NULL},
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_REGEXP_PROTOTYPE_INITIAL, GLECMA_INTRINSIC_REG_EXP_PROTOTYPE, {NULL}, {GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_REGEXP_SPECIES, GLECMA_INTRINSIC_REG_EXP, {NULL}, {GLECMA_WELL_KNOWN_SPECIES, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_REGEXP_SPECIES, GLECMA_INTRINSIC_REG_EXP_PROTOTYPE, {"constructor", NULL},
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},
  {GLECMA_CELL_REGEXP_STRING_ITERATOR_INITIAL, GLECMA_INTRINSIC_REG_EXP_STRING_ITERATOR_PROTOTYPE, {"next", NULL},
    {GLECMA_WELL_KNOWN_COUNT, GLECMA_WELL_KNOWN_COUNT}},
};
#undef ITERATION

static GLECMA_Result bind_named_cell(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_CellKind kind, size_t word_offset,
    GLECMA_Failure * failure) {
  GLECMA_Handle cell = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_cell_new(agent, kind, &cell, failure);
  for (size_t i = 0; r == GLECMA_OK && i < sizeof(named_rows) / sizeof(named_rows[0]); i++) {
    const NamedRow * row = &named_rows[i];
    if (row->kind != kind) {
      continue;
    }
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Handle object = GLECMA_NO_HANDLE, symbol = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE;
    r = glecma_realm_intrinsic(agent, realm, row->object, &object, NULL, failure);
    for (size_t k = 0; r == GLECMA_OK && k < 4 && row->names[k] != NULL; k++) {
      r = glecma_key_from_latin1(agent, (const uint8_t *)row->names[k], strlen(row->names[k]), &key, failure);
      if (r == GLECMA_OK) {
        r = glecma_object_name_cell(agent, object, key, cell, failure);
      }
    }
    for (size_t k = 0; r == GLECMA_OK && k < 2 && row->symbols[k] != GLECMA_WELL_KNOWN_COUNT; k++) {
      r = glecma_symbol_well_known(agent, row->symbols[k], &symbol, failure);
      if (r == GLECMA_OK) {
        r = glecma_key_from_symbol(agent, symbol, &key, failure);
      }
      if (r == GLECMA_OK) {
        r = glecma_object_name_cell(agent, object, key, cell, failure);
      }
    }
    const bool every = row->names[0] == NULL && row->symbols[0] == GLECMA_WELL_KNOWN_COUNT;
    for (size_t k = 0; r == GLECMA_OK && every && k < glecma_builtin_row_count; k++) {
      const GLECMA_PropertyRow * property = &glecma_builtin_rows[k];
      if (property->type == GLECMA_ROW_OBJECT || property->owner != row->object || property->attrs == 0) {
        continue;
      }
      r = glecma_builtin_key(agent, property->key, &key, failure);
      if (r == GLECMA_OK) {
        r = glecma_object_name_cell(agent, object, key, cell, failure);
      }
    }
    (void)glecma_scope_close(agent);
  }
  if (r == GLECMA_OK) {
    RealmCell * rc = realm_h(agent, realm);
    glecma_store(agent, rc, (GLECMA_Value *)(void *)((char *)rc + word_offset), glecma_hv(agent, cell));
  }
  return r;
}

static GLECMA_Result bind_named_cells(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure) {
  GLECMA_Result r = bind_named_cell(agent, realm, GLECMA_CELL_ITERATOR_PROTOTYPE_INITIAL, offsetof(RealmCell, iterator_cell),
      failure);
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_PROMISE_PROTOTYPE_INITIAL, offsetof(RealmCell, promise_prototype_cell),
        failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_PROMISE_SPECIES, offsetof(RealmCell, promise_species_cell), failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_STRING_PROTOTYPE_INITIAL, offsetof(RealmCell, string_prototype_cell),
        failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_STRING_ITERATOR_INITIAL, offsetof(RealmCell, string_iterator_cell), failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_ARRAY_PROTOTYPE_INITIAL, offsetof(RealmCell, array_prototype_cell), failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_ARRAY_SPECIES, offsetof(RealmCell, array_species_cell), failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_ARRAY_ITERATOR_INITIAL, offsetof(RealmCell, array_iterator_cell), failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_TYPEDARRAY_PROTOTYPE_INITIAL, offsetof(RealmCell, typedarray_prototype_cell),
        failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_TYPEDARRAY_SPECIES, offsetof(RealmCell, typedarray_species_cell), failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_TYPEDARRAY_ITERATOR_INITIAL, offsetof(RealmCell, typedarray_iterator_cell),
        failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_MAP_ITERATOR_INITIAL, offsetof(RealmCell, map_iterator_cell), failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_SET_ITERATOR_INITIAL, offsetof(RealmCell, set_iterator_cell), failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_REGEXP_PROTOTYPE_INITIAL, offsetof(RealmCell, regexp_prototype_cell), failure);
  }
  if (r == GLECMA_OK) {
    r = bind_named_cell(agent, realm, GLECMA_CELL_REGEXP_SPECIES, offsetof(RealmCell, regexp_species_cell), failure);
  }
  return r == GLECMA_OK ? bind_named_cell(agent, realm, GLECMA_CELL_REGEXP_STRING_ITERATOR_INITIAL,
                              offsetof(RealmCell, regexp_string_iterator_cell), failure)
                        : r;
}

static GLECMA_Result build(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure) {
  GLECMA_Result r;
  GLECMA_Handle array, units, object_proto, function_proto, global, genv, cell;
  r = glecma_slots_new_with(agent, GLECMA_INTRINSIC_COUNT, GRHEAP_LIFETIME_LONG, &array, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  RealmCell * rc = realm_h(agent, realm);
  glecma_store(agent, rc, &rc->intrinsics, glecma_hv(agent, array));

  r = glecma_unit_table_new(agent, &units, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  rc = realm_h(agent, realm);
  glecma_store(agent, rc, &rc->units, glecma_hv(agent, units));

  // %Object.prototype%, with a null prototype (clause 20.1.3), and
  // %Function.prototype%, a function whose prototype is it.
  r = glecma_object_new(agent, 0, GLECMA_NO_HANDLE, &object_proto, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = set_intrinsic(agent, array, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, object_proto);
  if (r != GLECMA_OK) {
    return invalid(failure, "The intrinsics array refused a store");
  }
  // Its prototype stays null (clause 20.1.3: an immutable prototype exotic object).
  GLECMA_Handle yes = GLECMA_NO_HANDLE;
  r = glecma_handle_new(agent, glecma_value_from_bool(true), &yes, failure);
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, object_proto, GLECMA_ISLOT_IMMUTABLE_PROTOTYPE, yes, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_native_function_new(agent, &function_prototype_entry, object_proto, &function_proto, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  (void)set_intrinsic(agent, array, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, function_proto);

  for (size_t i = 0; i < sizeof(ordinary_rows) / sizeof(ordinary_rows[0]); i++) {
    const char * feature = rows[ordinary_rows[i].which].feature;
    rc = realm_h(agent, realm);
    if (feature != NULL && !glecma_feature_set_has(&rc->features, feature)) {
      continue;
    }
    GLECMA_Handle proto, object;
    r = get_intrinsic(agent, array, ordinary_rows[i].proto, &proto, failure);
    if (r == GLECMA_OK) {
      r = glecma_object_new(agent, 0, proto, &object, failure);
    }
    if (r != GLECMA_OK) {
      return r;
    }
    (void)set_intrinsic(agent, array, ordinary_rows[i].which, object);
  }

  // The global object, whose prototype is %Object.prototype%, and the global
  // environment on it (clause 9.3.1 steps 3 to 5).
  r = glecma_object_new(agent, 0, object_proto, &global, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  rc = realm_h(agent, realm);
  glecma_store(agent, rc, &rc->global_object, glecma_hv(agent, global));
  r = glecma_env_new_global(agent, global, global, &genv, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  rc = realm_h(agent, realm);
  glecma_store(agent, rc, &rc->global_env, glecma_hv(agent, genv));

  // The minimal intrinsics: the constructors, the function properties and the global values of builtins.def.
  r = glecma_builtins_install(agent, realm, failure);
  if (r != GLECMA_OK) {
    return r;
  }

  // The no-indexed-property fact names %Object.prototype% and %Array.prototype%.
  GLECMA_Handle named[2] = {object_proto, GLECMA_NO_HANDLE};
  r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &named[1], NULL, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_object_no_indexed_cell(agent, named, 2, &cell, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (cell != GLECMA_NO_HANDLE) {
    rc = realm_h(agent, realm);
    glecma_store(agent, rc, &rc->no_indexed_cell, glecma_hv(agent, cell));
  }
  return bind_named_cells(agent, realm, failure);
}

GLECMA_Result glecma_realm_create(GLECMA_Agent * agent, GLECMA_RealmKind kind, const GLECMA_FeatureSet * features,
    GLECMA_Handle * out_realm, GLECMA_Failure * failure) {
  return glecma_realm_create_with(agent, kind, features, NULL, out_realm, failure);
}

bool glecma_realm_extension_enabled(const GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Extension which) {
  const RealmCell * rc = agent == NULL ? NULL : realm_h(agent, realm);
  return rc != NULL && (unsigned)which < GLECMA_EXTENSION_COUNT && (rc->extensions_off & (1u << (unsigned)which)) == 0;
}

// The caller's record as far as its size reaches, the rest zero; false for a size that is not one, for a byte past this
// record that is not zero, and for an extension the build lacks.
static bool read_options(const GLECMA_RealmOptions * options, GLECMA_RealmOptions * out) {
  const size_t size = options->size;
  if (size < offsetof(GLECMA_RealmOptions, zone)) {
    return false;
  }
  if (size > sizeof(*out)) {
    const unsigned char * bytes = (const unsigned char *)options;
    for (size_t i = sizeof(*out); i < size; i++) {
      if (bytes[i] != 0) {
        return false;
      }
    }
  }
  out->extensions_off = options->extensions_off;
  if (size >= offsetof(GLECMA_RealmOptions, zone) + sizeof(out->zone)) {
    out->zone = options->zone;
  }
  if (size >= offsetof(GLECMA_RealmOptions, clock) + sizeof(out->clock)) {
    out->clock = options->clock;
  }
  return (out->extensions_off >> GLECMA_EXTENSION_COUNT) == 0u;
}

GLECMA_Result glecma_realm_create_with(GLECMA_Agent * agent, GLECMA_RealmKind kind, const GLECMA_FeatureSet * features,
    const GLECMA_RealmOptions * options, GLECMA_Handle * out_realm, GLECMA_Failure * failure) {
  GLECMA_RealmOptions taken = GLECMA_REALM_OPTIONS_INIT;
  if (options != NULL) {
    if (!read_options(options, &taken)) {
      return invalid(failure,
          "A realm options record shorter than the first version's, one with a member the build lacks, or one that names an "
          "extension the build lacks");
    }
  }
  if (agent == NULL || out_realm == NULL || (unsigned)kind > GLECMA_REALM_COLLECTABLE || agent->depth == 0 ||
      table_of(agent) == NULL) {
    return invalid(failure, "A NULL agent or output, a kind outside the list, or no open scope");
  }
  if ((uint64_t)glecma_realm_live_count(agent) >= agent->options[GLECMA_OPTION_REALMS]) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The agent would have more live realms than the realms cap", NULL,
        "realms", 0, NULL);
    return GLECMA_ERR_LIMIT;
  }
  if (agent->realm_ordinals_drawn >= GLECMA_REALM_ORDINAL_LAST) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The realm ordinals are spent", NULL, "realm_ordinals", 0, NULL);
    return GLECMA_ERR_LIMIT;
  }
  GLECMA_Result r = ensure_room(agent, kind, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GRHEAP_Lifetime saved = agent->alloc_lifetime;
  agent->alloc_lifetime = GRHEAP_LIFETIME_LONG;
  GLECMA_Handle handle;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &handle, failure);
  void * raw = NULL;
  if (r == GLECMA_OK) {
    r = glecma_alloc(agent, &realm_type, sizeof(RealmCell), &raw, failure);
  }
  if (r == GLECMA_OK) {
    RealmCell * rc = raw;
    rc->ordinal = 0;
    rc->kind = (uint32_t)kind;
    rc->extensions_off = taken.extensions_off;
    rc->zone = taken.zone;
    rc->clock = taken.clock;
    rc->had_clock = 0;
    memset(&rc->zone_cache, 0, sizeof(rc->zone_cache));
    memset(rc->zone_id, 0, sizeof(rc->zone_id));
    const char * restore_id = taken.zone == NULL ? NULL : gchron_zone_restore_id(taken.zone);
    if (restore_id != NULL && strlen(restore_id) < sizeof(rc->zone_id)) {
      memcpy(rc->zone_id, restore_id, strlen(restore_id));
    }
    memset(&rc->features, 0, sizeof(rc->features));
    rc->features.size = (uint32_t)sizeof(rc->features);
    if (features != NULL) {
      uint32_t n = features->count < 16u ? features->count : 16u;
      memcpy(rc->features.names, features->names, (size_t)n * sizeof(features->names[0]));
      rc->features.count = n;
    }
    GLECMA_Value * words = &rc->global_object;
    for (unsigned i = 0; i < REALM_WORDS; i++) {
      glecma_store(agent, rc, &words[i], GLECMA_UNDEFINED);
    }
    (void)glecma_handle_set(agent, handle, glecma_value_from_cell(GLECMA_TAG_OBJECT, rc));
    // The realm is current while it is built, so that a function made for it records it as its own.
    GLECMA_Handle previous;
    r = glecma_handle_new(agent, glecma_realm_current_word(agent), &previous, failure);
    if (r == GLECMA_OK) {
      RealmTable * t = table_of(agent);
      glecma_store(agent, t, &t->current, glecma_hv(agent, handle));
      r = build(agent, handle, failure);
      t = table_of(agent);
      glecma_store(agent, t, &t->current, glecma_hv(agent, previous));
    }
  }
  agent->alloc_lifetime = saved;
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  // The commit: nothing after this can fail. The ordinal is drawn, the realm
  // counted.
  RealmCell * rc = realm_h(agent, handle);
  rc->ordinal = ++agent->realm_ordinals_drawn;
  if (kind == GLECMA_REALM_HOST_HELD) {
    table_add_held(agent, glecma_hv(agent, handle));
  } else {
    table_add_weak(agent, glecma_hv(agent, handle));
  }
  return glecma_scope_close_escape(agent, handle, out_realm, failure);
}

GLECMA_Result glecma_realm_drop(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure) {
  RealmCell * rc = agent == NULL ? NULL : realm_h(agent, realm);
  if (rc == NULL || rc->kind != GLECMA_REALM_HOST_HELD) {
    return invalid(failure, "Not a host-held realm");
  }
  // The weak array needs a place first: a refusal leaves the realm held.
  GLECMA_Result r = ensure_room(agent, GLECMA_REALM_COLLECTABLE, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  RealmTable * t = table_of(agent);
  GLECMA_Value word = glecma_hv(agent, realm);
  uint32_t n = 0;
  GLECMA_Value * held = glecma_slots_value_words(t->held, &n);
  for (uint32_t i = 0; i < t->held_used; i++) {
    if (held[i] == word) {
      void * holder = glecma_value_cell(t->held);
      glecma_store(agent, holder, &held[i], held[t->held_used - 1u]);
      glecma_store(agent, holder, &held[t->held_used - 1u], GLECMA_UNDEFINED);
      t->held_used--;
      break;
    }
  }
  rc = realm_h(agent, realm);
  rc->kind = GLECMA_REALM_COLLECTABLE;
  table_add_weak(agent, word);
  return GLECMA_OK;
}

/* ---- Reading a realm -------------------------------------------------------------------------- */

uint64_t glecma_realm_ordinal(const GLECMA_Agent * agent, GLECMA_Handle realm) {
  const RealmCell * rc = realm_h(agent, realm);
  return rc == NULL ? 0u : rc->ordinal;
}

// A step of SplitMix64, which makes the four words of a xoshiro256++ state of one seed: no two are equal, so they are not
// all zero.
static uint64_t split_mix(uint64_t * state) {
  uint64_t z = (*state += UINT64_C(0x9E3779B97F4A7C15));
  z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
  z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
  return z ^ (z >> 31);
}

static uint64_t rotate_left(uint64_t x, unsigned k) {
  return (x << k) | (x >> (64u - k));
}

GLECMA_Result glecma_realm_regexp_matched(GLECMA_Agent * agent, GLECMA_Value match) {
  RealmCell * rc = realm_ptr(agent, glecma_realm_current_word(agent));
  if (rc == NULL) {
    return GLECMA_ERR_INVALID;
  }
  glecma_store(agent, rc, &rc->regexp_last_match, match);
  glecma_store(agent, rc, &rc->regexp_last_input, GLECMA_UNDEFINED);
  return GLECMA_OK;
}

GLECMA_Result glecma_realm_regexp_set_input(GLECMA_Agent * agent, GLECMA_Value input) {
  RealmCell * rc = realm_ptr(agent, glecma_realm_current_word(agent));
  if (rc == NULL) {
    return GLECMA_ERR_INVALID;
  }
  glecma_store(agent, rc, &rc->regexp_last_input, input);
  return GLECMA_OK;
}

void glecma_realm_regexp_last(const GLECMA_Agent * agent, GLECMA_Value * match, GLECMA_Value * input) {
  const RealmCell * rc = realm_ptr(agent, glecma_realm_current_word(agent));
  *match = rc != NULL ? rc->regexp_last_match : GLECMA_UNDEFINED;
  *input = rc != NULL ? rc->regexp_last_input : GLECMA_UNDEFINED;
}

GLECMA_Result glecma_realm_random(GLECMA_Agent * agent, double * out) {
  RealmCell * rc = realm_ptr(agent, glecma_realm_current_word(agent));
  if (rc == NULL) {
    return GLECMA_ERR_INVALID;
  }
  uint64_t * s = rc->random;
  if ((s[0] | s[1] | s[2] | s[3]) == 0) {
    uint64_t seed = grcore_context_seed_draw(agent->context, 1u + rc->ordinal);
    for (unsigned i = 0; i < 4u; i++) {
      s[i] = split_mix(&seed);
    }
  }
  const uint64_t draw = rotate_left(s[0] + s[3], 23) + s[0];
  const uint64_t t = s[1] << 17;
  s[2] ^= s[0];
  s[3] ^= s[1];
  s[1] ^= s[2];
  s[0] ^= s[3];
  s[2] ^= t;
  s[3] = rotate_left(s[3], 45);
  *out = (double)(draw >> 11) * 0x1p-53;
  return GLECMA_OK;
}

GLECMA_RealmKind glecma_realm_kind(const GLECMA_Agent * agent, GLECMA_Handle realm) {
  const RealmCell * rc = realm_h(agent, realm);
  return rc == NULL ? GLECMA_REALM_HOST_HELD : (GLECMA_RealmKind)rc->kind;
}

void glecma_realm_features(const GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_FeatureSet * out) {
  const RealmCell * rc = realm_h(agent, realm);
  if (rc != NULL) {
    *out = rc->features;
  } else {
    *out = (GLECMA_FeatureSet)GLECMA_FEATURE_SET_INIT;
  }
}

bool glecma_realm_has_feature(const GLECMA_Agent * agent, GLECMA_Handle realm, const char * name) {
  const RealmCell * rc = realm_h(agent, realm);
  return rc != NULL && glecma_feature_set_has(&rc->features, name);
}

GLECMA_Result glecma_realm_intrinsic(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Intrinsic which,
    GLECMA_Handle * out_handle, bool * out_populated, GLECMA_Failure * failure) {
  RealmCell * rc = agent == NULL ? NULL : realm_h(agent, realm);
  if (rc == NULL || out_handle == NULL || (unsigned)which >= GLECMA_INTRINSIC_COUNT) {
    return invalid(failure, "Not a realm, a NULL output, or an intrinsic outside the list");
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  uint32_t n = 0;
  if (glecma_value_is_object(rc->intrinsics)) {
    v = glecma_slots_value_words(rc->intrinsics, &n)[which];
  }
  if (out_populated != NULL) {
    *out_populated = v != GLECMA_UNDEFINED;
  }
  return glecma_handle_new(agent, v, out_handle, failure);
}

GLECMA_Value glecma_realm_counterpart(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value realm) {
  const RealmCell * from = realm_ptr(agent, glecma_realm_current_word(agent));
  const RealmCell * to = realm_ptr(agent, realm);
  if (from == NULL || to == NULL || from == to || !glecma_value_is_object(from->intrinsics) ||
      !glecma_value_is_object(to->intrinsics)) {
    return object;
  }
  uint32_t n = 0, m = 0;
  const GLECMA_Value * mine = glecma_slots_value_words(from->intrinsics, &n);
  const GLECMA_Value * theirs = glecma_slots_value_words(to->intrinsics, &m);
  for (uint32_t i = 0; i < n && i < m; i++) {
    if (mine[i] == object) {
      return theirs[i];
    }
  }
  return object;
}

GLECMA_Value glecma_realm_global_env_word(const GLECMA_Agent * agent, GLECMA_Value realm) {
  const RealmCell * rc = realm_ptr(agent, realm);
  return rc == NULL ? GLECMA_UNDEFINED : rc->global_env;
}

GLECMA_Value glecma_realm_units_word(const GLECMA_Agent * agent, GLECMA_Value realm) {
  const RealmCell * rc = realm_ptr(agent, realm);
  return rc == NULL ? GLECMA_UNDEFINED : rc->units;
}

GLECMA_Value glecma_realm_intrinsic_word(const GLECMA_Agent * agent, GLECMA_Value realm, GLECMA_Intrinsic which) {
  const RealmCell * rc = realm_ptr(agent, realm);
  if (rc == NULL || !glecma_value_is_object(rc->intrinsics) || (unsigned)which >= GLECMA_INTRINSIC_COUNT) {
    return GLECMA_UNDEFINED;
  }
  uint32_t n = 0;
  return glecma_slots_value_words(rc->intrinsics, &n)[which];
}

#define REALM_WORD_ACCESSOR(name, field)                                                                         \
  GLECMA_Result glecma_realm_##name(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Handle * out,             \
      GLECMA_Failure * failure) {                                                                               \
    RealmCell * rc = agent == NULL ? NULL : realm_h(agent, realm);                                              \
    if (rc == NULL || out == NULL) {                                                                            \
      return invalid(failure, "Not a realm, or a NULL output");                                                 \
    }                                                                                                           \
    return glecma_handle_new(agent, rc->field, out, failure);                                                   \
  }

REALM_WORD_ACCESSOR(global_object, global_object)
REALM_WORD_ACCESSOR(global_env, global_env)
REALM_WORD_ACCESSOR(units, units)
REALM_WORD_ACCESSOR(no_indexed_cell, no_indexed_cell)
REALM_WORD_ACCESSOR(iterator_cell, iterator_cell)
REALM_WORD_ACCESSOR(promise_prototype_cell, promise_prototype_cell)
REALM_WORD_ACCESSOR(promise_species_cell, promise_species_cell)
REALM_WORD_ACCESSOR(string_prototype_cell, string_prototype_cell)
REALM_WORD_ACCESSOR(string_iterator_cell, string_iterator_cell)
REALM_WORD_ACCESSOR(array_prototype_cell, array_prototype_cell)
REALM_WORD_ACCESSOR(array_species_cell, array_species_cell)
REALM_WORD_ACCESSOR(array_iterator_cell, array_iterator_cell)
REALM_WORD_ACCESSOR(typedarray_prototype_cell, typedarray_prototype_cell)
REALM_WORD_ACCESSOR(typedarray_species_cell, typedarray_species_cell)
REALM_WORD_ACCESSOR(typedarray_iterator_cell, typedarray_iterator_cell)
REALM_WORD_ACCESSOR(map_iterator_cell, map_iterator_cell)
REALM_WORD_ACCESSOR(set_iterator_cell, set_iterator_cell)
REALM_WORD_ACCESSOR(regexp_prototype_cell, regexp_prototype_cell)
REALM_WORD_ACCESSOR(regexp_species_cell, regexp_species_cell)
REALM_WORD_ACCESSOR(regexp_string_iterator_cell, regexp_string_iterator_cell)
REALM_WORD_ACCESSOR(host_defined, host_defined)

GLECMA_Result glecma_realm_set_host_defined(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Handle value,
    GLECMA_Failure * failure) {
  RealmCell * rc = agent == NULL ? NULL : realm_h(agent, realm);
  if (rc == NULL) {
    return invalid(failure, "Not a realm");
  }
  glecma_store(agent, rc, &rc->host_defined, glecma_hv(agent, value));
  return GLECMA_OK;
}

/* ---- The current realm -------------------------------------------------------------------------- */

GLECMA_Result glecma_realm_set_current(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure) {
  RealmTable * t = agent == NULL ? NULL : table_of(agent);
  if (t == NULL) {
    return invalid(failure, "No realm table");
  }
  if (realm == GLECMA_NO_HANDLE) {
    glecma_store(agent, t, &t->current, GLECMA_UNDEFINED);
    return GLECMA_OK;
  }
  if (realm_h(agent, realm) == NULL) {
    return invalid(failure, "Not a realm");
  }
  glecma_store(agent, t, &t->current, glecma_hv(agent, realm));
  return GLECMA_OK;
}

bool glecma_realm_several(const GLECMA_Agent * agent) {
  return agent->realm_ordinals_drawn > 1u;
}

GLECMA_Value glecma_realm_current_word(const GLECMA_Agent * agent) {
  const RealmTable * t = table_of(agent);
  return t == NULL ? GLECMA_UNDEFINED : t->current;
}

void glecma_realm_switch(GLECMA_Agent * agent, GLECMA_Value realm) {
  RealmTable * t = table_of(agent);
  if (t != NULL && !glecma_value_is_undefined(realm) && t->current != realm) {
    glecma_store(agent, t, &t->current, realm);
  }
}

GLECMA_Result glecma_realm_current(GLECMA_Agent * agent, GLECMA_Handle * out_realm, GLECMA_Failure * failure) {
  RealmTable * t = agent == NULL ? NULL : table_of(agent);
  if (t == NULL || out_realm == NULL) {
    return invalid(failure, "No realm table, or a NULL output");
  }
  if (t->current == GLECMA_UNDEFINED) {
    *out_realm = GLECMA_NO_HANDLE;
    return GLECMA_OK;
  }
  return glecma_handle_new(agent, t->current, out_realm, failure);
}

static const GLECMA_Intrinsic error_rows[GLECMA_ERROR_KIND_COUNT] = {
    [GLECMA_ERROR_PLAIN] = GLECMA_INTRINSIC_ERROR_PROTOTYPE,
    [GLECMA_ERROR_EVAL] = GLECMA_INTRINSIC_EVAL_ERROR_PROTOTYPE,
    [GLECMA_ERROR_RANGE] = GLECMA_INTRINSIC_RANGE_ERROR_PROTOTYPE,
    [GLECMA_ERROR_REFERENCE] = GLECMA_INTRINSIC_REFERENCE_ERROR_PROTOTYPE,
    [GLECMA_ERROR_SYNTAX] = GLECMA_INTRINSIC_SYNTAX_ERROR_PROTOTYPE,
    [GLECMA_ERROR_TYPE] = GLECMA_INTRINSIC_TYPE_ERROR_PROTOTYPE,
    [GLECMA_ERROR_URI] = GLECMA_INTRINSIC_URI_ERROR_PROTOTYPE,
};

GLECMA_Result glecma_realm_error_prototype(GLECMA_Agent * agent, GLECMA_ErrorKind kind, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  *out = GLECMA_NO_HANDLE;
  const RealmTable * t = table_of(agent);
  if (t == NULL || (unsigned)kind >= GLECMA_ERROR_KIND_COUNT) {
    return GLECMA_OK;
  }
  const RealmCell * rc = realm_ptr(agent, t->current);
  if (rc == NULL || !glecma_value_is_object(rc->intrinsics)) {
    return GLECMA_OK;
  }
  uint32_t n = 0;
  GLECMA_Value v = glecma_slots_value_words(rc->intrinsics, &n)[error_rows[kind]];
  if (v == GLECMA_UNDEFINED) {
    return GLECMA_OK;
  }
  return glecma_handle_new(agent, v, out, failure);
}
