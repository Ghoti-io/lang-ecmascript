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

#include "unit/records.h"

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "object/object_internal.h"
#include "realm/realm.h"
#include "string/str.h"

#include <ghoti.io/runtime-heap/weak.h>

#include <string.h>

/* ---- The heap types ---------------------------------------------------------------------- */

/** @brief A realm's records, by number of arrival, and a hash index over them. */
typedef struct {
  uint32_t count;
  uint32_t reserved;
  GLECMA_Value records; ///< A slot array of records, or undefined when none yet.
  GLECMA_Value index;   ///< A slot array of int32 record positions; its length a power of two.
} UnitTable;

typedef struct {
  uint32_t number;
  uint32_t ordinal;
  uint32_t call_count;
  uint32_t backedge_count;
  uint8_t identity[GLECMA_IDENTITY_SIZE];
  GLECMA_Unit * unit; ///< Counted, or NULL.
  GRCORE_Code * entry;
  const uint8_t * instructions;
  GLECMA_Value constants; ///< A slot array, a slot per constant, or undefined.
  GLECMA_Value names;     ///< A slot array, a slot per name of the unit, undefined until the name is first used; or undefined.
  GLECMA_Value feedback;  ///< A feedback object, or undefined.
  GLECMA_Value coverage;  ///< Reserved: undefined.
  /** A slot array, a slot per feedback slot, with the program the RegExp literal of that site made; or undefined until one
   *  did. Held strongly: a collection that dropped a program would make the fuel of a loop depend on when collections run. */
  GLECMA_Value programs;
} UnitRecord;

/** @brief The feedback slots: `count` weak words, then a failed byte for each. */
typedef struct {
  uint32_t count;
  uint32_t reserved;
  uint64_t slots[];
} Feedback;

typedef struct {
  GLECMA_Value realm;
  GLECMA_Value units; ///< A slot array by ordinal of slot arrays by site, or undefined.
  uint8_t identity[GLECMA_IDENTITY_SIZE];
} Evaluation;

static void table_trace(GRHEAP_Tracer * tracer, void * payload) {
  UnitTable * t = payload;
  grheap_trace_word(tracer, &t->records);
  grheap_trace_word(tracer, &t->index);
}

static void record_trace(GRHEAP_Tracer * tracer, void * payload) {
  UnitRecord * r = payload;
  grheap_trace_word(tracer, &r->constants);
  grheap_trace_word(tracer, &r->names);
  grheap_trace_word(tracer, &r->feedback);
  grheap_trace_word(tracer, &r->coverage);
  grheap_trace_word(tracer, &r->programs);
}

static void record_destroy(void * payload) {
  UnitRecord * r = payload;
  glecma_unit_release(r->unit);
  if (r->entry != NULL) {
    grcore_code_release(r->entry);
  }
  r->unit = NULL;
  r->entry = NULL;
}

static void evaluation_trace(GRHEAP_Tracer * tracer, void * payload) {
  Evaluation * e = payload;
  grheap_trace_word(tracer, &e->realm);
  grheap_trace_word(tracer, &e->units);
}

static void feedback_range(const void * payload, size_t bytes, size_t * out_first_offset, size_t * out_count) {
  (void)bytes;
  *out_first_offset = offsetof(Feedback, slots);
  *out_count = ((const Feedback *)payload)->count;
}

static GRHEAP_Result no_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result no_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

// An image holds no code: a record restored from one has no unit, which is a
// state a record can be in, and keeps its number.
static GRHEAP_Result record_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)writer;
  UnitRecord * r = payload;
  r->unit = NULL;
  r->entry = NULL;
  r->instructions = NULL;
  r->call_count = 0;
  r->backedge_count = 0;
  return GRHEAP_OK;
}

static const GRHEAP_WeakSpec feedback_weak = {GRHEAP_WEAK_RANGE, 0, 0, 0, true, NULL};

static const GRHEAP_Type table_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript unit-record table", sizeof(UnitTable),
    table_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);
static const GRHEAP_Type record_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript unit record", sizeof(UnitRecord),
    record_trace, record_destroy, NULL, record_snapshot, no_restore, &glecma_value_codec);
static const GRHEAP_Type feedback_type = GRHEAP_TYPE_INIT_ALL("lang-ecmascript feedback slots", sizeof(Feedback),
    NULL, NULL, &feedback_weak, no_snapshot, no_restore, &glecma_value_codec, NULL, feedback_range, NULL);
static const GRHEAP_Type evaluation_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript evaluation record",
    sizeof(Evaluation), evaluation_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_unit_table_type(void) {
  return &table_type;
}

const GRHEAP_Type * glecma_unit_record_type(void) {
  return &record_type;
}

const GRHEAP_Type * glecma_feedback_type(void) {
  return &feedback_type;
}

const GRHEAP_Type * glecma_evaluation_type(void) {
  return &evaluation_type;
}

/* ---- Reaching the objects ------------------------------------------------------------------ */

static void * cell_of_type(const GLECMA_Agent * agent, GLECMA_Handle handle, const GRHEAP_Type * type) {
  GLECMA_Value v;
  if (agent == NULL || glecma_handle_get(agent, handle, &v) != GLECMA_OK || !glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return glecma_type_of(agent, cell) == type ? cell : NULL;
}

static GLECMA_Result invalid(GLECMA_Failure * failure, const char * message) {
  glecma_failure_set(failure, GLECMA_ERR_INVALID, message, NULL, NULL, 0, NULL);
  return GLECMA_ERR_INVALID;
}

static GLECMA_Result done(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

// An object of `type` with `bytes` of payload, in a new handle of the top
// scope. Its words are zero, which the caller overwrites before the next GC
// point.
static GLECMA_Result new_cell(GLECMA_Agent * agent, const GRHEAP_Type * type, size_t bytes, void ** out_cell,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Handle handle;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, type, bytes, &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  (void)glecma_handle_set(agent, handle, glecma_value_from_cell(GLECMA_TAG_OBJECT, cell));
  *out_cell = cell;
  *out = handle;
  return GLECMA_OK;
}

/* ---- The table ----------------------------------------------------------------------------- */

GLECMA_Result glecma_unit_table_new(GLECMA_Agent * agent, GLECMA_Handle * out, GLECMA_Failure * failure) {
  void * cell = NULL;
  GLECMA_Result r = new_cell(agent, &table_type, sizeof(UnitTable), &cell, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  UnitTable * t = cell;
  t->count = 0;
  t->reserved = 0;
  glecma_store(agent, t, &t->records, GLECMA_UNDEFINED);
  glecma_store(agent, t, &t->index, GLECMA_UNDEFINED);
  return done(failure);
}

uint32_t glecma_unit_table_count(const GLECMA_Agent * agent, GLECMA_Handle table) {
  const UnitTable * t = cell_of_type(agent, table, &table_type);
  return t == NULL ? 0u : t->count;
}

// The identity is a SHA-256, so its first bytes are already spread; the
// ordinal is mixed in for the units of one source.
static uint32_t key_hash(const uint8_t * identity, uint32_t ordinal) {
  uint64_t h = 0;
  for (unsigned i = 0; i < 8; i++) {
    h |= (uint64_t)identity[i] << (8u * i);
  }
  h ^= (uint64_t)ordinal * UINT64_C(0x9E3779B97F4A7C15);
  return (uint32_t)(h ^ (h >> 32));
}

// The record of the key, or NULL. Plain C: no GC point.
static UnitRecord * table_find(const UnitTable * t, const uint8_t * identity, uint32_t ordinal, uint32_t * out_position) {
  if (t->count == 0) {
    return NULL;
  }
  uint32_t capacity = 0;
  const GLECMA_Value * index = glecma_slots_value_words(t->index, &capacity);
  const GLECMA_Value * records = glecma_slots_value_words(t->records, NULL);
  uint32_t at = key_hash(identity, ordinal) & (capacity - 1u);
  while (!glecma_value_is_undefined(index[at])) {
    uint32_t position = (uint32_t)glecma_value_int32(index[at]);
    UnitRecord * record = glecma_value_cell(records[position]);
    if (record->ordinal == ordinal && memcmp(record->identity, identity, GLECMA_IDENTITY_SIZE) == 0) {
      if (out_position != NULL) {
        *out_position = position;
      }
      return record;
    }
    at = (at + 1u) & (capacity - 1u);
  }
  return NULL;
}

static void index_insert(GLECMA_Agent * agent, GLECMA_Value index_array, const UnitRecord * record,
    uint32_t position) {
  uint32_t capacity = 0;
  GLECMA_Value * index = glecma_slots_value_words(index_array, &capacity);
  uint32_t at = key_hash(record->identity, record->ordinal) & (capacity - 1u);
  while (!glecma_value_is_undefined(index[at])) {
    at = (at + 1u) & (capacity - 1u);
  }
  glecma_store(agent, glecma_value_cell(index_array), &index[at], glecma_number_from_int32((int32_t)position));
}

// Room for one more record: the arrays double, and the index is rebuilt while
// it is at most half full.
static GLECMA_Result table_reserve(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Failure * failure) {
  UnitTable * t = cell_of_type(agent, table, &table_type);
  uint32_t capacity = 0;
  if (t->count != 0) {
    (void)glecma_slots_value_words(t->records, &capacity);
  }
  if (t->count < capacity) {
    return GLECMA_OK;
  }
  if (capacity > GLECMA_SLOTS_MAX / 4u) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "A realm has as many unit records as its table holds", NULL,
        "memory", GLECMA_SLOTS_MAX / 4u, NULL);
    return GLECMA_ERR_LIMIT;
  }
  uint32_t grown = capacity == 0 ? 8u : capacity * 2u;
  GLECMA_Handle records, index;
  GLECMA_Result r = glecma_slots_new(agent, grown, &records, failure);
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, grown * 2u, &index, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  t = cell_of_type(agent, table, &table_type);
  uint32_t count = t->count;
  GLECMA_Value new_records = glecma_hv(agent, records);
  GLECMA_Value new_index = glecma_hv(agent, index);
  if (count != 0) {
    const GLECMA_Value * from = glecma_slots_value_words(t->records, NULL);
    GLECMA_Value * to = glecma_slots_value_words(new_records, NULL);
    for (uint32_t i = 0; i < count; i++) {
      glecma_store(agent, glecma_value_cell(new_records), &to[i], from[i]);
      index_insert(agent, new_index, glecma_value_cell(from[i]), i);
    }
  }
  glecma_store(agent, t, &t->records, new_records);
  glecma_store(agent, t, &t->index, new_index);
  return GLECMA_OK;
}

/* ---- The unit record ------------------------------------------------------------------------- */

static GLECMA_Result find_in_realm(GLECMA_Agent * agent, GLECMA_Handle realm,
    const uint8_t * identity, uint32_t ordinal, GLECMA_Handle * out_table, GLECMA_Handle * out_record,
    bool * out_found, GLECMA_Failure * failure) {
  GLECMA_Handle table;
  GLECMA_Result r = glecma_realm_units(agent, realm, &table, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const UnitTable * t = cell_of_type(agent, table, &table_type);
  if (t == NULL) {
    return invalid(failure, "A realm with no unit-record table");
  }
  UnitRecord * record = table_find(t, identity, ordinal, NULL);
  *out_found = record != NULL;
  if (out_table != NULL) {
    *out_table = table;
  }
  if (record == NULL) {
    return GLECMA_OK;
  }
  return glecma_handle_new(agent, glecma_value_from_cell(GLECMA_TAG_OBJECT, record), out_record, failure);
}

// Runs `body` in a scope of its own and hands the one handle it makes to the
// caller's scope.
static GLECMA_Result escape(GLECMA_Agent * agent, GLECMA_Result r, GLECMA_Handle inner, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  r = glecma_scope_close_escape(agent, inner, out, failure);
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  return done(failure);
}

GLECMA_Result glecma_unit_record_find(GLECMA_Agent * agent, GLECMA_Handle realm,
    const uint8_t identity[GLECMA_IDENTITY_SIZE], uint32_t ordinal, GLECMA_Handle * out_record,
    bool * out_found, GLECMA_Failure * failure) {
  if (agent == NULL || identity == NULL || out_record == NULL || out_found == NULL) {
    return invalid(failure, "A NULL agent, identity or output");
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle record = GLECMA_NO_HANDLE;
  bool found = false;
  r = find_in_realm(agent, realm, identity, ordinal, NULL, &record, &found, failure);
  if (r != GLECMA_OK || !found) {
    (void)glecma_scope_close(agent);
    if (r == GLECMA_OK) {
      *out_found = false;
      return done(failure);
    }
    return r;
  }
  r = escape(agent, r, record, out_record, failure);
  if (r == GLECMA_OK) {
    *out_found = true;
  }
  return r;
}

static GLECMA_Result bind_in_scope(GLECMA_Agent * agent, GLECMA_Handle realm, const uint8_t * identity,
    uint32_t ordinal, GLECMA_Handle * out_record, GLECMA_Failure * failure) {
  GLECMA_Handle table;
  bool found = false;
  GLECMA_Result r = find_in_realm(agent, realm, identity, ordinal, &table, out_record, &found, failure);
  if (r != GLECMA_OK || found) {
    return r;
  }
  if (agent->unit_records_drawn >= UINT32_MAX) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The context has made as many unit records as it numbers", NULL,
        "memory", UINT32_MAX, NULL);
    return GLECMA_ERR_LIMIT;
  }
  r = table_reserve(agent, table, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = new_cell(agent, &record_type, sizeof(UnitRecord), &cell, out_record, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  UnitRecord * record = cell;
  record->ordinal = ordinal;
  memcpy(record->identity, identity, GLECMA_IDENTITY_SIZE);
  glecma_store(agent, record, &record->constants, GLECMA_UNDEFINED);
  glecma_store(agent, record, &record->names, GLECMA_UNDEFINED);
  glecma_store(agent, record, &record->feedback, GLECMA_UNDEFINED);
  glecma_store(agent, record, &record->coverage, GLECMA_UNDEFINED);
  glecma_store(agent, record, &record->programs, GLECMA_UNDEFINED);
  // Numbered last: nothing above that can fail has used a number.
  record->number = (uint32_t)++agent->unit_records_drawn;
  UnitTable * t = cell_of_type(agent, table, &table_type);
  GLECMA_Value * records = glecma_slots_value_words(t->records, NULL);
  glecma_store(agent, glecma_value_cell(t->records), &records[t->count], glecma_hv(agent, *out_record));
  index_insert(agent, t->index, record, t->count);
  t->count++;
  return GLECMA_OK;
}

GLECMA_Result glecma_unit_record_bind(GLECMA_Agent * agent, GLECMA_Handle realm,
    const uint8_t identity[GLECMA_IDENTITY_SIZE], uint32_t ordinal, GLECMA_Handle * out_record,
    GLECMA_Failure * failure) {
  if (agent == NULL || identity == NULL || out_record == NULL) {
    return invalid(failure, "A NULL agent, identity or output");
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle record = GLECMA_NO_HANDLE;
  r = bind_in_scope(agent, realm, identity, ordinal, &record, failure);
  return escape(agent, r, record, out_record, failure);
}

static GLECMA_Result install_in_scope(GLECMA_Agent * agent, GLECMA_Handle handle, GLECMA_Unit * unit,
    GLECMA_Failure * failure) {
  GLECMA_Handle constants, names, feedback;
  GLECMA_Result r = glecma_slots_new(agent, unit->constant_count, &constants, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_slots_new(agent, unit->name_count, &names, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  uint32_t slots = unit->feedback_count;
  void * cell = NULL;
  size_t bytes = offsetof(Feedback, slots) + (size_t)slots * sizeof(uint64_t) + ((size_t)slots + 7u) / 8u * 8u;
  r = new_cell(agent, &feedback_type, bytes, &cell, &feedback, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  ((Feedback *)cell)->count = slots;
  UnitRecord * record = cell_of_type(agent, handle, &record_type);
  glecma_store(agent, record, &record->constants, glecma_hv(agent, constants));
  glecma_store(agent, record, &record->names, glecma_hv(agent, names));
  glecma_store(agent, record, &record->feedback, glecma_hv(agent, feedback));
  glecma_store(agent, record, &record->programs, GLECMA_UNDEFINED);
  GLECMA_Unit * old = record->unit;
  record->unit = glecma_unit_retain(unit);
  record->instructions = unit->bytes;
  glecma_unit_release(old);
  return GLECMA_OK;
}

GLECMA_Result glecma_unit_record_install(GLECMA_Agent * agent, GLECMA_Handle handle, GLECMA_Unit * unit,
    GLECMA_Failure * failure) {
  const UnitRecord * record = cell_of_type(agent, handle, &record_type);
  if (record == NULL || unit == NULL || unit->code == NULL) {
    return invalid(failure, "Not a unit record, or a unit that is not sealed");
  }
  if (record->ordinal != unit->ordinal ||
      memcmp(record->identity, unit->identity, GLECMA_IDENTITY_SIZE) != 0) {
    return invalid(failure, "The unit is not the one the record was made for");
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = install_in_scope(agent, handle, unit, failure);
  (void)glecma_scope_close(agent);
  return r == GLECMA_OK ? done(failure) : r;
}

GLECMA_Result glecma_unit_record_flush(GLECMA_Agent * agent, GLECMA_Handle handle, GLECMA_Failure * failure) {
  UnitRecord * record = cell_of_type(agent, handle, &record_type);
  if (record == NULL) {
    return invalid(failure, "Not a unit record");
  }
  glecma_store(agent, record, &record->constants, GLECMA_UNDEFINED);
  glecma_store(agent, record, &record->names, GLECMA_UNDEFINED);
  glecma_store(agent, record, &record->feedback, GLECMA_UNDEFINED);
  glecma_store(agent, record, &record->programs, GLECMA_UNDEFINED);
  glecma_unit_release(record->unit);
  record->unit = NULL;
  record->instructions = NULL;
  return done(failure);
}

GLECMA_Result glecma_unit_record_view(const GLECMA_Agent * agent, GLECMA_Handle handle,
    GLECMA_UnitRecordView * out) {
  const UnitRecord * record = cell_of_type(agent, handle, &record_type);
  if (record == NULL || out == NULL) {
    return GLECMA_ERR_INVALID;
  }
  out->number = record->number;
  out->ordinal = record->ordinal;
  out->unit = record->unit;
  out->instructions = record->instructions;
  out->entry = record->entry;
  out->call_count = record->call_count;
  out->backedge_count = record->backedge_count;
  out->has_coverage = !glecma_value_is_undefined(record->coverage);
  return GLECMA_OK;
}

const GLECMA_Unit * glecma_unit_record_unit(const GLECMA_Agent * agent, GLECMA_Value record) {
  if (!glecma_value_is_object(record) || glecma_type_of(agent, glecma_value_cell(record)) != &record_type) {
    return NULL;
  }
  return ((const UnitRecord *)glecma_value_cell(record))->unit;
}

// The record's slot for name `index` of `unit`, or NULL: a record that is none,
// one whose unit has been replaced or flushed, and one restored from an image
// have no slot, and the caller interns the name each time.
static GLECMA_Value * name_slot(const GLECMA_Agent * agent, GLECMA_Value record, const GLECMA_Unit * unit,
    uint32_t index, void ** out_array) {
  if (!glecma_value_is_object(record)) {
    return NULL;
  }
  const UnitRecord * r = glecma_value_cell(record);
  if (glecma_type_of(agent, r) != &record_type || r->unit != unit || glecma_value_is_undefined(r->names)) {
    return NULL;
  }
  uint32_t length = 0;
  GLECMA_Value * words = glecma_slots_value_words(r->names, &length);
  if (index >= length) {
    return NULL;
  }
  *out_array = glecma_value_cell(r->names);
  return &words[index];
}

GLECMA_Value glecma_unit_record_name(const GLECMA_Agent * agent, GLECMA_Value record, const GLECMA_Unit * unit,
    uint32_t index) {
  void * array = NULL;
  const GLECMA_Value * slot = name_slot(agent, record, unit, index, &array);
  return slot != NULL ? *slot : GLECMA_UNDEFINED;
}

void glecma_unit_record_keep_name(GLECMA_Agent * agent, GLECMA_Value record, const GLECMA_Unit * unit,
    uint32_t index, GLECMA_Value key) {
  void * array = NULL;
  GLECMA_Value * slot = name_slot(agent, record, unit, index, &array);
  if (slot != NULL) {
    glecma_store(agent, array, slot, key);
  }
}

const uint8_t * glecma_unit_record_stream(const GLECMA_Agent * agent, GLECMA_Value record, const GLECMA_Unit * unit) {
  if (glecma_value_is_object(record)) {
    const UnitRecord * r = glecma_value_cell(record);
    // A frame of a unit the record has since replaced reads that unit's own bytes, never the new one's.
    if (glecma_type_of(agent, r) == &record_type && r->instructions != NULL && r->unit == unit) {
      return r->instructions;
    }
  }
  return unit->bytes;
}

GLECMA_Result glecma_unit_record_string(GLECMA_Agent * agent, GLECMA_Handle handle, uint32_t constant,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  const UnitRecord * record = cell_of_type(agent, handle, &record_type);
  if (record == NULL || out == NULL || record->unit == NULL || constant >= record->unit->constant_count ||
      record->unit->constants[constant].type != GLECMA_CONSTANT_STRING) {
    return invalid(failure, "Not a record with a unit, or not a string constant of it");
  }
  const GLECMA_Value * words = glecma_slots_value_words(record->constants, NULL);
  if (!glecma_value_is_undefined(words[constant])) {
    GLECMA_Result r = glecma_handle_new(agent, words[constant], out, failure);
    return r == GLECMA_OK ? done(failure) : r;
  }
  const GLECMA_UString * s = &record->unit->constants[constant].u.string;
  static const uint16_t none = 0;
  GLECMA_Result r = glecma_string_from_utf16(agent, s->length == 0 ? &none : s->units, s->length, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  record = cell_of_type(agent, handle, &record_type);
  GLECMA_Value * slots = glecma_slots_value_words(record->constants, NULL);
  glecma_store(agent, glecma_value_cell(record->constants), &slots[constant], glecma_hv(agent, *out));
  return done(failure);
}

static Feedback * feedback_of(const GLECMA_Agent * agent, GLECMA_Handle handle, uint32_t slot) {
  const UnitRecord * record = cell_of_type(agent, handle, &record_type);
  if (record == NULL || glecma_value_is_undefined(record->feedback)) {
    return NULL;
  }
  Feedback * f = glecma_value_cell(record->feedback);
  return slot < f->count ? f : NULL;
}

static uint8_t * failed_of(Feedback * f) {
  return (uint8_t *)(f->slots + f->count);
}

GLECMA_Result glecma_unit_record_feedback(GLECMA_Agent * agent, GLECMA_Handle handle, uint32_t slot,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  Feedback * f = feedback_of(agent, handle, slot);
  if (f == NULL || out == NULL) {
    return invalid(failure, "No such feedback slot");
  }
  uint64_t word = grheap_weak_read_word(agent->heap, f, &f->slots[slot]);
  GLECMA_Result r = glecma_handle_new(agent, word == 0 ? GLECMA_UNDEFINED : (GLECMA_Value)word, out, failure);
  return r == GLECMA_OK ? done(failure) : r;
}

GLECMA_Result glecma_unit_record_set_feedback(GLECMA_Agent * agent, GLECMA_Handle handle, uint32_t slot,
    GLECMA_Handle value, GLECMA_Failure * failure) {
  Feedback * f = feedback_of(agent, handle, slot);
  GLECMA_Value v;
  if (f == NULL || glecma_handle_get(agent, value, &v) != GLECMA_OK) {
    return invalid(failure, "No such feedback slot, or not a handle");
  }
  glecma_store(agent, f, (GLECMA_Value *)&f->slots[slot], v);
  return done(failure);
}

GLECMA_Value glecma_unit_record_program(const GLECMA_Agent * agent, GLECMA_Value record, uint32_t slot) {
  const UnitRecord * r = glecma_value_is_object(record) &&
          grheap_type_of(agent->heap, glecma_value_cell(record)) == &record_type
      ? glecma_value_cell(record) : NULL;
  uint32_t length = 0;
  const GLECMA_Value * words = r != NULL && !glecma_value_is_undefined(r->programs)
      ? glecma_slots_value_words(r->programs, &length) : NULL;
  return words != NULL && slot < length ? words[slot] : GLECMA_UNDEFINED;
}

GLECMA_Result glecma_unit_record_keep_program(GLECMA_Agent * agent, GLECMA_Handle handle, uint32_t slot, GLECMA_Handle program,
    GLECMA_Failure * failure) {
  const UnitRecord * record = cell_of_type(agent, handle, &record_type);
  if (record == NULL || record->unit == NULL || slot >= record->unit->feedback_count) {
    return done(failure); // a record with no unit, or flushed since the instruction began: nothing to keep it for
  }
  if (glecma_value_is_undefined(record->programs)) {
    GLECMA_Handle programs;
    const GLECMA_Result r = glecma_slots_new(agent, record->unit->feedback_count, &programs, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    UnitRecord * now = cell_of_type(agent, handle, &record_type); // the allocation may have moved it
    glecma_store(agent, now, &now->programs, glecma_hv(agent, programs));
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  const UnitRecord * now = cell_of_type(agent, handle, &record_type);
  if (glecma_handle_get(agent, program, &v) == GLECMA_OK) {
    uint32_t length = 0;
    GLECMA_Value * words = glecma_slots_value_words(now->programs, &length);
    if (words != NULL && slot < length) {
      glecma_store(agent, glecma_value_cell(now->programs), &words[slot], v);
    }
  }
  return done(failure);
}

bool glecma_unit_record_speculation_failed(const GLECMA_Agent * agent, GLECMA_Handle handle, uint32_t slot) {
  Feedback * f = feedback_of(agent, handle, slot);
  return f != NULL && failed_of(f)[slot] != 0;
}

GLECMA_Result glecma_unit_record_fail_speculation(GLECMA_Agent * agent, GLECMA_Handle handle, uint32_t slot,
    GLECMA_Failure * failure) {
  Feedback * f = feedback_of(agent, handle, slot);
  if (f == NULL) {
    return invalid(failure, "No such feedback slot");
  }
  failed_of(f)[slot] = 1;
  return done(failure);
}

/* ---- The evaluation record ----------------------------------------------------------------- */

GLECMA_Result glecma_evaluation_new(GLECMA_Agent * agent, GLECMA_Handle realm,
    const uint8_t identity[GLECMA_IDENTITY_SIZE], GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Value realm_value;
  if (agent == NULL || identity == NULL || out == NULL ||
      glecma_handle_get(agent, realm, &realm_value) != GLECMA_OK || !glecma_value_is_object(realm_value) ||
      glecma_type_of(agent, glecma_value_cell(realm_value)) != glecma_realm_type()) {
    return invalid(failure, "Not a realm, or a NULL argument");
  }
  void * cell = NULL;
  GLECMA_Result r = new_cell(agent, &evaluation_type, sizeof(Evaluation), &cell, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  Evaluation * e = cell;
  memcpy(e->identity, identity, GLECMA_IDENTITY_SIZE);
  glecma_store(agent, e, &e->realm, glecma_hv(agent, realm));
  glecma_store(agent, e, &e->units, GLECMA_UNDEFINED);
  return done(failure);
}

GLECMA_Value glecma_unit_record_peek(const GLECMA_Agent * agent, GLECMA_Value evaluation, uint32_t ordinal,
    const GLECMA_Unit ** out_unit, uint32_t * out_number) {
  *out_unit = NULL;
  *out_number = 0;
  if (!glecma_value_is_object(evaluation) ||
      glecma_type_of(agent, glecma_value_cell(evaluation)) != &evaluation_type) {
    return GLECMA_UNDEFINED;
  }
  const Evaluation * e = glecma_cell_of(evaluation);
  const GLECMA_Value units = glecma_realm_units_word(agent, e->realm);
  if (!glecma_value_is_object(units) || glecma_type_of(agent, glecma_value_cell(units)) != &table_type) {
    return GLECMA_UNDEFINED;
  }
  UnitRecord * record = table_find(glecma_cell_of(units), e->identity, ordinal, NULL);
  if (record == NULL) {
    return GLECMA_UNDEFINED;
  }
  *out_unit = record->unit;
  *out_number = record->number;
  return glecma_value_from_cell(GLECMA_TAG_OBJECT, record);
}

GLECMA_Value glecma_evaluation_realm_word(const GLECMA_Agent * agent, GLECMA_Value evaluation) {
  if (!glecma_value_is_object(evaluation) ||
      glecma_type_of(agent, glecma_value_cell(evaluation)) != &evaluation_type) {
    return GLECMA_UNDEFINED;
  }
  return ((const Evaluation *)glecma_cell_of(evaluation))->realm;
}

GLECMA_Result glecma_evaluation_info(GLECMA_Agent * agent, GLECMA_Handle evaluation, GLECMA_Handle * out_realm,
    uint8_t out_identity[GLECMA_IDENTITY_SIZE], GLECMA_Failure * failure) {
  const Evaluation * e = cell_of_type(agent, evaluation, &evaluation_type);
  if (e == NULL || out_realm == NULL || out_identity == NULL) {
    return invalid(failure, "Not an evaluation record, or a NULL output");
  }
  memcpy(out_identity, e->identity, GLECMA_IDENTITY_SIZE);
  GLECMA_Result r = glecma_handle_new(agent, e->realm, out_realm, failure);
  return r == GLECMA_OK ? done(failure) : r;
}

// The site's object, or undefined. Plain C.
static GLECMA_Value site_value(const Evaluation * e, uint32_t ordinal, uint32_t site) {
  if (glecma_value_is_undefined(e->units)) {
    return GLECMA_UNDEFINED;
  }
  uint32_t n = 0;
  const GLECMA_Value * units = glecma_slots_value_words(e->units, &n);
  if (ordinal >= n || glecma_value_is_undefined(units[ordinal])) {
    return GLECMA_UNDEFINED;
  }
  const GLECMA_Value * sites = glecma_slots_value_words(units[ordinal], &n);
  return site < n ? sites[site] : GLECMA_UNDEFINED;
}

GLECMA_Result glecma_evaluation_template(GLECMA_Agent * agent, GLECMA_Handle evaluation, uint32_t ordinal,
    uint32_t site, GLECMA_Handle * out, bool * out_found, GLECMA_Failure * failure) {
  const Evaluation * e = cell_of_type(agent, evaluation, &evaluation_type);
  if (e == NULL || out == NULL || out_found == NULL) {
    return invalid(failure, "Not an evaluation record, or a NULL output");
  }
  GLECMA_Value v = site_value(e, ordinal, site);
  *out_found = !glecma_value_is_undefined(v);
  if (!*out_found) {
    return done(failure);
  }
  GLECMA_Result r = glecma_handle_new(agent, v, out, failure);
  return r == GLECMA_OK ? done(failure) : r;
}

static GLECMA_Result set_in_scope(GLECMA_Agent * agent, GLECMA_Handle evaluation, uint32_t ordinal, uint32_t site,
    uint32_t site_count, GLECMA_Handle object, GLECMA_Failure * failure) {
  Evaluation * e = cell_of_type(agent, evaluation, &evaluation_type);
  uint32_t length = 0;
  if (!glecma_value_is_undefined(e->units)) {
    (void)glecma_slots_value_words(e->units, &length);
  }
  if (ordinal >= length) {
    uint32_t grown = length < 4u ? 4u : length * 2u;
    if (grown <= ordinal) {
      grown = ordinal + 1u;
    }
    GLECMA_Handle units;
    GLECMA_Result r = glecma_slots_new(agent, grown, &units, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    e = cell_of_type(agent, evaluation, &evaluation_type);
    GLECMA_Value * to = glecma_slots_value_words(glecma_hv(agent, units), NULL);
    if (length != 0) {
      const GLECMA_Value * from = glecma_slots_value_words(e->units, NULL);
      for (uint32_t i = 0; i < length; i++) {
        glecma_store(agent, glecma_value_cell(glecma_hv(agent, units)), &to[i], from[i]);
      }
    }
    glecma_store(agent, e, &e->units, glecma_hv(agent, units));
  }
  if (glecma_value_is_undefined(glecma_slots_value_words(e->units, NULL)[ordinal])) {
    GLECMA_Handle sites;
    GLECMA_Result r = glecma_slots_new(agent, site_count, &sites, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    e = cell_of_type(agent, evaluation, &evaluation_type);
    GLECMA_Value * units = glecma_slots_value_words(e->units, NULL);
    glecma_store(agent, glecma_value_cell(e->units), &units[ordinal], glecma_hv(agent, sites));
  }
  GLECMA_Value array = glecma_slots_value_words(e->units, NULL)[ordinal];
  uint32_t n = 0;
  GLECMA_Value * sites = glecma_slots_value_words(array, &n);
  if (site >= n || !glecma_value_is_undefined(sites[site])) {
    return invalid(failure, "No such template site, or one that has its object");
  }
  glecma_store(agent, glecma_value_cell(array), &sites[site], glecma_hv(agent, object));
  return GLECMA_OK;
}

GLECMA_Result glecma_evaluation_set_template(GLECMA_Agent * agent, GLECMA_Handle evaluation, uint32_t ordinal,
    uint32_t site, uint32_t site_count, GLECMA_Handle object, GLECMA_Failure * failure) {
  GLECMA_Value v;
  if (cell_of_type(agent, evaluation, &evaluation_type) == NULL || site >= site_count ||
      ordinal >= GLECMA_SLOTS_MAX / 2u || glecma_handle_get(agent, object, &v) != GLECMA_OK ||
      !glecma_value_is_object(v)) {
    return invalid(failure, "Not an evaluation record, a site of it, or an object");
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = set_in_scope(agent, evaluation, ordinal, site, site_count, object, failure);
  (void)glecma_scope_close(agent);
  return r == GLECMA_OK ? done(failure) : r;
}
