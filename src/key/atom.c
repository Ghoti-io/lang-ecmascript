/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Math.
 *
 * Ghoti.io Math is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Math is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * The agent record, the atom table and the rehash.
 *
 * The atom table is a weak array of the heap: its slots run from `slots` to
 * the end of its payload, a slot holds an atom's word, and the heap clears a
 * slot whose atom nothing else reaches. Every read of a slot is the heap's
 * weak-read entry (`grheap_weak_read_word`), never a plain load: with the
 * heap's poison arm on, a plain load reads a masked word, which is how a test
 * catches one. A weak read is not a GC point, so a pointer taken before it
 * stays valid after it.
 *
 * Slots are filled in order and never reused until the table is built again,
 * which happens when every slot has been filled: the live atoms are copied,
 * in their order, slot by slot through the weak read and the store entry
 * (never a block copy), into a table sized to twice them. The hash index is a
 * separate leaf (a weak array's slots must run to the end of its payload); a
 * bucket whose slot was cleared stays until the next build and is skipped by
 * a probe, which reads the slot only when the hashes agree.
 *
 * The table counts the atoms it holds (`live`): an insert raises the count,
 * and the array's `cleared` function, which the heap calls once after a
 * collection cleared any of its slots, lowers it by the slots the heap's
 * report lists (`grheap_weak_cleared_next`). So the count of atoms, and the
 * size of the next build, cost no scan. The count is exact after every
 * collection. A heap image writes a slot whose atom it does not hold cleared
 * without a report, so after a restore the count can be above the atoms
 * held, never below, until the next build counts them by weak read; nothing
 * the count decides is visible (a build sized a little large).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "key/key_internal.h"
#include "string/str.h"

#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/weak.h>

#include <stddef.h>
#include <string.h>

/** @brief The fewest free slots a build leaves. */
#define ATOM_TABLE_SLACK 16u
/** @brief The most slots a table is built with: the index's bucket count,
 *  twice the slots, must fit 32 bits. */
#define ATOM_TABLE_MAX (UINT32_C(1) << 30)

/* ---- The heap types --------------------------------------------------------- */

static void record_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_AgentRecord * record = payload;
  GLECMA_Value * words = record->well_known;
  for (unsigned i = 0; i < GLECMA_RECORD_WORDS; i++) {
    grheap_trace_word(tracer, &words[i]);
  }
}

_Static_assert(offsetof(GLECMA_AgentRecord, registries) ==
        (GLECMA_RECORD_WORDS - 1u) * sizeof(GLECMA_Value),
    "the record's traced words are its first GLECMA_RECORD_WORDS");

// The record, the table and the index hold no host pointer, so an image needs
// nothing named: the hooks write and read nothing. The weak array is written
// as weak by the heap itself: a slot whose atom the image does not hold is
// written cleared. The index's hashes are under the seed of the agent that
// wrote the image; a restore that draws a new seed rehashes (which builds
// every index again), and one that keeps the stored seed reads them as they
// are, a cleared slot's bucket being skipped like any other.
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

static const GRHEAP_Type record_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript agent record",
    sizeof(GLECMA_AgentRecord), record_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

_Static_assert(offsetof(GLECMA_AtomTable, slots) == GLECMA_ATOM_TABLE_SLOTS, "the slots' offset as published");

// The heap's report of the slots a collection cleared: each was an atom the
// count held. Plain C, with the heap busy: it reads the report and writes the
// table's plain header, nothing else.
static void atom_table_cleared(GRHEAP_Heap * heap, void * payload) {
  GLECMA_AtomTable * table = payload;
  size_t cursor = 0, index = 0;
  while (grheap_weak_cleared_next(heap, payload, &cursor, &index)) {
    table->live--;
  }
}

static const GRHEAP_WeakSpec atom_table_weak = {
    GRHEAP_WEAK_ARRAY, offsetof(GLECMA_AtomTable, slots), 0, 0, true, atom_table_cleared};

// No trace function: the header is plain data and the slots are the heap's.
static const GRHEAP_Type atom_table_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript atom table",
    sizeof(GLECMA_AtomTable), NULL, NULL, &atom_table_weak, no_snapshot, no_restore, &glecma_value_codec);

static const GRHEAP_Type hash_index_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript hash index",
    sizeof(GLECMA_HashIndex), NULL, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_record_type(void) {
  return &record_type;
}

const GRHEAP_Type * glecma_atom_table_type(void) {
  return &atom_table_type;
}

const GRHEAP_Type * glecma_hash_index_type(void) {
  return &hash_index_type;
}

/* ---- Refusals ---------------------------------------------------------------- */

static bool header_ok(GLECMA_Failure * failure) {
  return failure == NULL || failure->size >= GLECMA_FAILURE_HEADER_SIZE;
}

static GLECMA_Result invalid(GLECMA_Failure * failure, const char * message) {
  glecma_failure_set(failure, GLECMA_ERR_INVALID, message, NULL, NULL, 0, NULL);
  return GLECMA_ERR_INVALID;
}

static GLECMA_Result ok(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

/* ---- The record ------------------------------------------------------------- */

GLECMA_AgentRecord * glecma_agent_record(const GLECMA_Agent * agent) {
  GLECMA_Value v = agent->roots[GLECMA_ROOT_WELL_KNOWN_SYMBOLS];
  return glecma_value_is_object(v) ? glecma_value_cell(v) : NULL;
}

static GLECMA_AtomTable * table_of(const GLECMA_AgentRecord * record) {
  return record != NULL && glecma_value_is_object(record->atoms) ? glecma_value_cell(record->atoms) : NULL;
}

static GLECMA_HashIndex * index_of(GLECMA_Value v) {
  return glecma_value_is_object(v) ? glecma_value_cell(v) : NULL;
}

static GLECMA_Result intern_checked(GLECMA_Agent * agent, const void * units, size_t n, bool wide,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

GLECMA_Result glecma_agent_record_ensure(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  if (agent->record_ready) {
    return GLECMA_OK;
  }
  GLECMA_AgentRecord * record = glecma_agent_record(agent);
  if (record == NULL) {
    void * cell = NULL;
    GLECMA_Result r = glecma_alloc_with(agent, &record_type, sizeof(GLECMA_AgentRecord), GRHEAP_LIFETIME_LONG,
        &cell, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    record = cell;
    GLECMA_Value * words = record->well_known;
    for (unsigned i = 0; i < GLECMA_RECORD_WORDS; i++) {
      glecma_store(agent, record, &words[i], GLECMA_UNDEFINED);
    }
    record->registry_used = 0;
    record->watches_used = 0;
    (void)glecma_agent_set_root(agent, GLECMA_ROOT_WELL_KNOWN_SYMBOLS,
        glecma_value_from_cell(GLECMA_TAG_OBJECT, record));
  }
  // The well-known symbols, each with its description's atom. A refusal
  // part way leaves the ones made, and the next call makes the rest.
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  for (unsigned i = 0; i < GLECMA_WELL_KNOWN_COUNT && r == GLECMA_OK; i++) {
    if (glecma_value_is_symbol(glecma_agent_record(agent)->well_known[i])) {
      continue;
    }
    const char * text = glecma_well_known_description((GLECMA_WellKnown)i);
    GLECMA_Handle desc;
    r = intern_checked(agent, text, strlen(text), false, &desc, failure);
    if (r == GLECMA_OK) {
      r = glecma_symbol_make_well_known(agent, (GLECMA_WellKnown)i, desc, failure);
    }
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    return r;
  }
  agent->record_ready = true;
  return ok(failure);
}

/* ---- The hash index --------------------------------------------------------- */

GLECMA_Result glecma_hash_index_new(GLECMA_Agent * agent, uint32_t buckets, GLECMA_HashIndex ** out_index,
    GLECMA_Failure * failure) {
  void * cell = NULL;
  GLECMA_Result r = glecma_alloc_with(agent, &hash_index_type,
      offsetof(GLECMA_HashIndex, bucket) + (size_t)buckets * sizeof(GLECMA_Bucket), GRHEAP_LIFETIME_LONG, &cell,
      failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_HashIndex * index = cell;
  index->buckets = buckets;
  index->reserved = 0;
  // The payload is zero-filled: every bucket is empty.
  *out_index = index;
  return GLECMA_OK;
}

void glecma_hash_index_put(GLECMA_HashIndex * index, uint32_t entry, uint32_t hash) {
  uint32_t i = glecma_hash_index_first(index->buckets, hash);
  while (index->bucket[i].entry != 0) {
    i = glecma_hash_index_next(index->buckets, i);
  }
  index->bucket[i].entry = entry + 1u;
  index->bucket[i].hash = hash;
}

/* ---- Looking up ------------------------------------------------------------- */

// An atom's word, read through the weak-read entry: 0 when the slot was never
// filled or a collection cleared it.
static GLECMA_Value read_slot(const GLECMA_Agent * agent, const GLECMA_AtomTable * table, uint32_t i) {
  return grheap_weak_read_word(agent->heap, table, &table->slots[i]);
}

typedef struct {
  const void * units; ///< Bytes or UTF-16, or NULL for `string`.
  size_t n;
  bool wide;
  GLECMA_Value string; ///< A string word to compare with, when `units` is NULL.
} Name;

static bool name_matches(GLECMA_Value atom, const Name * name) {
  if (name->units == NULL) {
    return glecma_string_value_equal(atom, name->string);
  }
  return glecma_string_value_equals_units(atom, name->units, name->n, name->wide);
}

// The atom of a name, or 0. Reads a slot only when its bucket's hash agrees.
static GLECMA_Value lookup(const GLECMA_Agent * agent, const Name * name, uint32_t hash) {
  const GLECMA_AgentRecord * record = glecma_agent_record(agent);
  const GLECMA_AtomTable * table = table_of(record);
  if (table == NULL) {
    return 0;
  }
  const GLECMA_HashIndex * index = index_of(record->atom_index);
  for (uint32_t i = glecma_hash_index_first(index->buckets, hash); index->bucket[i].entry != 0;
       i = glecma_hash_index_next(index->buckets, i)) {
    if (index->bucket[i].hash != hash) {
      continue;
    }
    GLECMA_Value atom = read_slot(agent, table, index->bucket[i].entry - 1u);
    if (atom != 0 && name_matches(atom, name)) {
      return atom;
    }
  }
  return 0;
}

/* ---- Building the table ----------------------------------------------------- */

// The atoms the table holds: its count, which the cleared report keeps.
static uint32_t live_atoms(const GLECMA_AtomTable * table) {
  return table == NULL ? 0 : table->live;
}

// Builds the table again with room for more atoms: the live atoms copied in
// their order, slot by slot through the weak read and the store entry, into
// half as many slots again (sixteen at least) and a new index of twice as
// many buckets as slots, so that the index is at most half full when every
// slot is. Growing by half, not by doubling, keeps a table just built two
// thirds full (the bytes per atom are measured in documentation/design.md).
// Two allocations, both GC points; nothing changes until both have
// succeeded.
static GLECMA_Result rebuild(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  uint32_t live = live_atoms(table_of(glecma_agent_record(agent)));
  uint64_t want = (uint64_t)live + (live / 2u > ATOM_TABLE_SLACK ? live / 2u : ATOM_TABLE_SLACK);
  if (want > ATOM_TABLE_MAX) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "The atom table cannot hold more atoms", NULL, NULL, 0, NULL);
    return GLECMA_ERR_OOM;
  }
  uint32_t capacity = (uint32_t)want;
  uint32_t buckets = 2u * capacity;
  GLECMA_Handle grown;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &grown, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc_with(agent, &atom_table_type,
      offsetof(GLECMA_AtomTable, slots) + (size_t)capacity * sizeof(uint64_t), GRHEAP_LIFETIME_LONG, &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  (void)glecma_handle_set(agent, grown, glecma_value_from_cell(GLECMA_TAG_OBJECT, cell));
  GLECMA_HashIndex * index = NULL;
  r = glecma_hash_index_new(agent, buckets, &index, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  // Both allocations were GC points: the record, the old table and the new
  // one may have moved, so each is found again.
  GLECMA_Value word = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, grown, &word);
  GLECMA_AtomTable * table = glecma_value_cell(word);
  GLECMA_AgentRecord * record = glecma_agent_record(agent);
  const GLECMA_AtomTable * old = table_of(record);
  table->capacity = capacity;
  table->used = 0;
  table->live = 0;
  table->reserved = 0;
  // The atoms are counted again, by weak read, as they are copied.
  for (uint32_t i = 0; old != NULL && i < old->used; i++) {
    GLECMA_Value atom = read_slot(agent, old, i);
    if (atom == 0) {
      continue;
    }
    (void)grheap_store_word(agent->heap, table, &table->slots[table->used], atom);
    glecma_hash_index_put(index, table->used, glecma_string_value_hash(agent, atom));
    table->used++;
    table->live++;
  }
  glecma_store(agent, record, &record->atoms, word);
  glecma_store(agent, record, &record->atom_index, glecma_value_from_cell(GLECMA_TAG_OBJECT, index));
  glecma_handle_drop_last(agent);
  return GLECMA_OK;
}

static bool has_room(const GLECMA_Agent * agent) {
  const GLECMA_AtomTable * table = table_of(glecma_agent_record(agent));
  return table != NULL && table->used < table->capacity;
}

// Puts an atom into a slot of a table that has room. Not a GC point.
//
// A slot a collection cleared keeps its entry in the hash index until the table is built again. A name that is made
// again takes such an entry of its own hash, pointed at its new slot: a name whose atom dies and is made over and over
// would otherwise leave one more dead entry on its bucket's walk each time. The slots stay in the order the atoms were
// made.
static void insert(GLECMA_Agent * agent, GLECMA_Value atom, uint32_t hash) {
  GLECMA_AgentRecord * record = glecma_agent_record(agent);
  GLECMA_AtomTable * table = table_of(record);
  uint32_t slot = table->used++;
  table->live++;
  (void)grheap_store_word(agent->heap, table, &table->slots[slot], atom);
  GLECMA_HashIndex * index = index_of(record->atom_index);
  for (uint32_t i = glecma_hash_index_first(index->buckets, hash); index->bucket[i].entry != 0;
       i = glecma_hash_index_next(index->buckets, i)) {
    if (index->bucket[i].hash == hash && read_slot(agent, table, index->bucket[i].entry - 1u) == 0) {
      index->bucket[i].entry = slot + 1u;
      return;
    }
  }
  glecma_hash_index_put(index, slot, hash);
}

/* ---- Interning -------------------------------------------------------------- */

static GLECMA_Result intern_units(GLECMA_Agent * agent, const void * units, size_t n, bool wide,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL || (units == NULL && n > 0)) {
    return invalid(failure, "A NULL agent, input or output");
  }
  if (n > agent->options[GLECMA_OPTION_STRING_UNITS]) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The string would be longer than the string_units cap", NULL,
        "string_units", 0, NULL);
    return GLECMA_ERR_LIMIT;
  }
  if (agent->depth == 0) {
    return invalid(failure, "No handle scope is open");
  }
  GLECMA_Result r = glecma_agent_record_ensure(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  return intern_checked(agent, units != NULL ? units : (const void *)"", n, wide, out_handle, failure);
}

// Interning once the arguments are checked, a scope is open and the record
// exists (the record's own descriptions are interned through here, past the
// string_units cap, which bounds the strings a program makes and not the
// engine's own names).
static GLECMA_Result intern_checked(GLECMA_Agent * agent, const void * units, size_t n, bool wide,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  GLECMA_Result r;
  uint32_t hash = wide ? glecma_string_hash_units(agent->hash_seed, units, n)
                       : glecma_string_hash_latin1(agent->hash_seed, units, n);
  Name name = {units, n, wide, 0};
  GLECMA_Value atom = lookup(agent, &name, hash);
  if (atom != 0) {
    r = glecma_handle_new(agent, atom, out_handle, failure);
    return r == GLECMA_OK ? ok(failure) : r;
  }
  // The result's handle first, written to the caller only on success: a
  // refusal leaves the output as it was.
  GLECMA_Handle result;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &result, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!has_room(agent)) {
    r = rebuild(agent, failure);
    if (r != GLECMA_OK) {
      glecma_handle_drop_last(agent);
      return r;
    }
  }
  // The string is the last allocation: once it exists nothing can fail, and
  // nothing is a GC point until it is in the table.
  r = glecma_string_make_word(agent, name.units, n, wide, GRHEAP_LIFETIME_LONG, &atom, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  glecma_string_value_mark_atom(atom);
  insert(agent, atom, hash);
  (void)glecma_handle_set(agent, result, atom);
  *out_handle = result;
  return ok(failure);
}

GLECMA_Value glecma_atom_peek_latin1(const GLECMA_Agent * agent, const uint8_t * units, size_t n) {
  if (glecma_agent_record(agent) == NULL) {
    return GLECMA_UNDEFINED;
  }
  const Name name = {units, n, false, 0};
  const GLECMA_Value atom = lookup(agent, &name, glecma_string_hash_latin1(agent->hash_seed, units, n));
  return atom != 0 ? atom : GLECMA_UNDEFINED;
}

GLECMA_Result glecma_atom_from_latin1(GLECMA_Agent * agent, const uint8_t * units, size_t n,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  return intern_units(agent, units, n, false, out_handle, failure);
}

GLECMA_Result glecma_atom_from_utf16(GLECMA_Agent * agent, const uint16_t * units, size_t n,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  return intern_units(agent, units, n, true, out_handle, failure);
}

// Makes a string with no atom the atom of its units: it is immutable, so
// nothing can tell it from a copy. It is found again after the GC points.
static GLECMA_Result adopt(GLECMA_Agent * agent, GLECMA_Handle s, GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  GLECMA_Handle result;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &result, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!has_room(agent)) {
    r = rebuild(agent, failure);
    if (r != GLECMA_OK) {
      glecma_handle_drop_last(agent);
      return r;
    }
  }
  GLECMA_Value word = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, s, &word);
  glecma_string_value_mark_atom(word);
  insert(agent, word, glecma_string_value_hash(agent, word));
  (void)glecma_handle_set(agent, result, word);
  *out_handle = result;
  return ok(failure);
}

GLECMA_Result glecma_atom_from_string(GLECMA_Agent * agent, GLECMA_Handle s, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value word = GLECMA_UNDEFINED;
  if (agent == NULL || out_handle == NULL || glecma_handle_get(agent, s, &word) != GLECMA_OK ||
      glecma_string_cell(agent, word) == NULL) {
    return invalid(failure, "A handle that does not hold a string, or a NULL output");
  }
  if (agent->depth == 0) {
    return invalid(failure, "No handle scope is open");
  }
  GLECMA_Result r;
  if (!glecma_string_value_is_atom(word)) {
    r = glecma_agent_record_ensure(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    (void)glecma_handle_get(agent, s, &word); // found again after the GC points
    Name name = {NULL, 0, false, word};
    GLECMA_Value atom = lookup(agent, &name, glecma_string_value_hash(agent, word));
    if (atom == 0) {
      return adopt(agent, s, out_handle, failure);
    }
    word = atom;
  }
  r = glecma_handle_new(agent, word, out_handle, failure);
  return r == GLECMA_OK ? ok(failure) : r;
}

// The atom numbered `skip` of those with this hash and this many units, or 0.
static GLECMA_Value candidate(const GLECMA_Agent * agent, uint32_t hash, uint32_t length, uint32_t skip) {
  const GLECMA_AgentRecord * record = glecma_agent_record(agent);
  const GLECMA_AtomTable * table = table_of(record);
  if (table == NULL) {
    return 0;
  }
  const GLECMA_HashIndex * index = index_of(record->atom_index);
  for (uint32_t i = glecma_hash_index_first(index->buckets, hash); index->bucket[i].entry != 0;
       i = glecma_hash_index_next(index->buckets, i)) {
    if (index->bucket[i].hash != hash) {
      continue;
    }
    GLECMA_Value atom = read_slot(agent, table, index->bucket[i].entry - 1u);
    if (atom != 0 && glecma_string_value_length(atom) == length && skip-- == 0) {
      return atom;
    }
  }
  return 0;
}

GLECMA_Result glecma_atom_from_string_polled(GLECMA_Agent * agent, GLECMA_Handle s, GLECMA_Handle * out_handle,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value word = GLECMA_UNDEFINED;
  if (agent == NULL || out_handle == NULL || glecma_handle_get(agent, s, &word) != GLECMA_OK ||
      glecma_string_cell(agent, word) == NULL) {
    return invalid(failure, "A handle that does not hold a string, or a NULL output");
  }
  if (agent->depth == 0 || glecma_string_value_is_atom(word)) {
    return glecma_atom_from_string(agent, s, out_handle, failure);
  }
  GLECMA_Result r = glecma_string_hash_polled(agent, s, poll, failure);
  if (r == GLECMA_OK) {
    r = glecma_agent_record_ensure(agent, failure);
  }
  // Each atom of the hash and the length is held while it is compared. When none is left no report has been made since
  // the table was read, so the string is still in no atom's place.
  for (uint32_t skip = 0; r == GLECMA_OK; skip++) {
    (void)glecma_handle_get(agent, s, &word);
    GLECMA_Value atom = candidate(agent, glecma_string_value_hash(agent, word), glecma_string_value_length(word), skip);
    if (atom == 0) {
      return adopt(agent, s, out_handle, failure);
    }
    GLECMA_Handle held;
    bool equal = false;
    r = glecma_handle_new(agent, atom, &held, failure);
    if (r == GLECMA_OK) {
      r = glecma_string_equal_polled(agent, s, held, &equal, poll, failure);
      if (r == GLECMA_OK && equal) {
        *out_handle = held;
        return ok(failure);
      }
      glecma_handle_drop_last(agent);
    }
  }
  return r;
}

bool glecma_value_is_atom(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_string_cell(agent, v) != NULL && glecma_string_value_is_atom(v);
}

uint64_t glecma_atom_count(const GLECMA_Agent * agent) {
  return agent == NULL ? 0 : live_atoms(table_of(glecma_agent_record(agent)));
}

void glecma_atom_list(const GLECMA_Agent * agent, GLECMA_Value * out, size_t capacity, size_t * out_count) {
  size_t count = 0;
  const GLECMA_AtomTable * table = agent == NULL ? NULL : table_of(glecma_agent_record(agent));
  for (uint32_t i = 0; table != NULL && i < table->used; i++) {
    GLECMA_Value atom = read_slot(agent, table, i);
    if (atom == 0) {
      continue;
    }
    if (count < capacity) {
      out[count] = atom;
    }
    count++;
  }
  if (out_count != NULL) {
    *out_count = count;
  }
}

void glecma_atom_table_stats(const GLECMA_Agent * agent, GLECMA_AtomTableStats * out) {
  memset(out, 0, sizeof(*out));
  const GLECMA_AgentRecord * record = agent == NULL ? NULL : glecma_agent_record(agent);
  const GLECMA_AtomTable * table = table_of(record);
  if (table == NULL) {
    return;
  }
  const GLECMA_HashIndex * index = index_of(record->atom_index);
  out->capacity = table->capacity;
  out->used = table->used;
  out->buckets = index->buckets;
  for (uint32_t i = 0; i < index->buckets; i++) {
    out->indexed += index->bucket[i].entry != 0 ? 1u : 0u;
  }
  out->table_bytes = offsetof(GLECMA_AtomTable, slots) + (uint64_t)table->capacity * sizeof(uint64_t);
  out->index_bytes = offsetof(GLECMA_HashIndex, bucket) + (uint64_t)index->buckets * sizeof(GLECMA_Bucket);
}

/* ---- The rehash ------------------------------------------------------------- */

uint32_t glecma_agent_hash_epoch(const GLECMA_Agent * agent) {
  return agent == NULL ? 0 : agent->hash_epoch;
}

void glecma_agent_set_hash_epoch(GLECMA_Agent * agent, uint32_t epoch) {
  agent->hash_epoch = epoch;
}

GLECMA_Result glecma_agent_rehash(GLECMA_Agent * agent, uint64_t seed, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL) {
    return invalid(failure, "A NULL agent");
  }
  // The epoch says which seed a string's cached hash was taken under; it is
  // never reused, so a hash cached under an earlier seed is never read as
  // current.
  if (agent->hash_epoch == UINT32_MAX) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The agent has rehashed as often as its hash epoch counts",
        NULL, "hash_epochs", 0, NULL);
    return GLECMA_ERR_LIMIT;
  }
  GLECMA_AgentRecord * record = glecma_agent_record(agent);
  if (record == NULL) {
    agent->hash_seed = seed;
    agent->hash_epoch++;
    return ok(failure);
  }
  // Every allocation first: a new index for each table that has one, held in
  // handles across the other's allocation.
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle atoms_index = GLECMA_NO_HANDLE, registry_index = GLECMA_NO_HANDLE;
  GLECMA_Handle * held[2] = {&atoms_index, &registry_index};
  for (int k = 0; k < 2 && r == GLECMA_OK; k++) {
    // The record is found again each time: the allocation before was a GC
    // point that may have moved it and both indexes.
    record = glecma_agent_record(agent);
    GLECMA_Value current = k == 0 ? record->atom_index : record->registry_index;
    if (!glecma_value_is_object(current)) {
      continue;
    }
    uint32_t buckets = index_of(current)->buckets;
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, held[k], failure);
    GLECMA_HashIndex * index = NULL;
    if (r == GLECMA_OK) {
      r = glecma_hash_index_new(agent, buckets, &index, failure);
    }
    if (r == GLECMA_OK) {
      (void)glecma_handle_set(agent, *held[k], glecma_value_from_cell(GLECMA_TAG_OBJECT, index));
    }
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  // Nothing below allocates: commit the seed, and fill each index under it.
  agent->hash_seed = seed;
  agent->hash_epoch++;
  record = glecma_agent_record(agent);
  GLECMA_Value word;
  if (atoms_index != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, atoms_index, &word);
    GLECMA_HashIndex * index = glecma_value_cell(word);
    const GLECMA_AtomTable * table = table_of(record);
    for (uint32_t i = 0; i < table->used; i++) {
      GLECMA_Value atom = read_slot(agent, table, i);
      if (atom != 0) {
        glecma_hash_index_put(index, i, glecma_string_value_hash(agent, atom));
      }
    }
    glecma_store(agent, record, &record->atom_index, word);
  }
  if (registry_index != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, registry_index, &word);
    glecma_registry_fill(agent, record, glecma_value_cell(word));
    glecma_store(agent, record, &record->registry_index, word);
  }
  (void)glecma_scope_close(agent);
  return ok(failure);
}
