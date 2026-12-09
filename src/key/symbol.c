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
 * Symbols, the registered-symbol table and the well-known symbols.
 *
 * The registry is a slot array of the registered symbols, in the order they
 * were registered, held strongly (a registered symbol can be made again from
 * its key at any time, so it can never be collected), with a hash index of
 * its keys' hashes beside it. Both are allocated with the heap's
 * long-lifetime hint and reached from the agent record.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "key/key_internal.h"
#include "string/str.h"
#include "value/hash.h"

#include <ghoti.io/runtime-heap/heap.h>

#include <stddef.h>

/** The flag bits of a symbol. */
#define SYMBOL_REGISTERED 0x1u
#define SYMBOL_WELL_KNOWN 0x2u

/** @brief The fewest symbols the registry is built for. */
#define REGISTRY_MIN 8u

typedef struct {
  GLECMA_Value description; ///< Traced: a string, or undefined.
  uint64_t serial;          ///< The agent's, never reused: the hash is made from it.
  uint32_t flags;           ///< SYMBOL_REGISTERED, SYMBOL_WELL_KNOWN.
  uint32_t reserved;        ///< Zero.
} SymbolCell;

static void symbol_trace(GRHEAP_Tracer * tracer, void * payload) {
  grheap_trace_word(tracer, &((SymbolCell *)payload)->description);
}

// A description and plain data: no host pointer, so the hooks write and read
// nothing. The serial is kept, so a restored symbol hashes as it did under
// the same seed.
static GRHEAP_Result symbol_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result symbol_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type symbol_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript symbol", sizeof(SymbolCell),
    symbol_trace, NULL, NULL, symbol_snapshot, symbol_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_symbol_type(void) {
  return &symbol_type;
}

static const char * const well_known_descriptions[GLECMA_WELL_KNOWN_COUNT] = {
#define GLECMA_WELL_KNOWN(id, description) [GLECMA_WELL_KNOWN_##id] = description,
#include "key/wellknown.def"
#undef GLECMA_WELL_KNOWN
};

const char * glecma_well_known_description(GLECMA_WellKnown which) {
  return (unsigned)which < GLECMA_WELL_KNOWN_COUNT ? well_known_descriptions[which] : NULL;
}

void * glecma_symbol_cell(const GLECMA_Agent * agent, GLECMA_Value value) {
  if (agent == NULL || !glecma_value_is_symbol(value)) {
    return NULL;
  }
  void * cell = glecma_value_cell(value);
  return grheap_type_of(agent->heap, cell) == &symbol_type ? cell : NULL;
}

static SymbolCell * cell_of(GLECMA_Value v) {
  return glecma_value_cell(v);
}

GLECMA_Value glecma_symbol_value_description(GLECMA_Value symbol) {
  return cell_of(symbol)->description;
}

bool glecma_symbol_value_is_registered(GLECMA_Value symbol) {
  return (cell_of(symbol)->flags & SYMBOL_REGISTERED) != 0;
}

bool glecma_symbol_value_is_well_known(GLECMA_Value symbol) {
  return (cell_of(symbol)->flags & SYMBOL_WELL_KNOWN) != 0;
}

uint32_t glecma_symbol_value_hash(const GLECMA_Agent * agent, GLECMA_Value symbol) {
  return glecma_hash_word(agent->hash_seed, cell_of(symbol)->serial);
}

bool glecma_value_can_be_held_weakly(GLECMA_Value v) {
  if (glecma_value_is_object(v)) {
    return true;
  }
  return glecma_value_is_symbol(v) && !glecma_symbol_value_is_registered(v);
}

uint64_t glecma_agent_symbol_serial(const GLECMA_Agent * agent) {
  return agent == NULL ? 0 : agent->symbol_serial;
}

void glecma_agent_set_symbol_serial(GLECMA_Agent * agent, uint64_t serial) {
  agent->symbol_serial = serial;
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

/* ---- Making a symbol --------------------------------------------------------- */

// Makes a symbol cell describing the value `description` holds (read after
// the allocation, which is a GC point) and returns its word, with no handle:
// the caller stores it before its next GC point. The serial is taken only
// when the cell exists.
static GLECMA_Result make_cell(GLECMA_Agent * agent, GLECMA_Handle description, uint32_t flags,
    GLECMA_Value * out_word, GLECMA_Failure * failure) {
  if (agent->symbol_serial == UINT64_MAX) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The agent has made as many symbols as a serial counts", NULL,
        "symbol_serials", 0, NULL);
    return GLECMA_ERR_LIMIT;
  }
  void * cell = NULL;
  GLECMA_Result r = glecma_alloc(agent, &symbol_type, sizeof(SymbolCell), &cell, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  SymbolCell * s = cell;
  GLECMA_Value desc = GLECMA_UNDEFINED;
  if (description != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, description, &desc);
  }
  glecma_store(agent, s, &s->description, desc);
  s->serial = agent->symbol_serial++;
  s->flags = flags;
  s->reserved = 0;
  *out_word = glecma_value_from_cell(GLECMA_TAG_SYMBOL, s);
  return GLECMA_OK;
}

GLECMA_Result glecma_symbol_new(GLECMA_Agent * agent, GLECMA_Handle description, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL) {
    return invalid(failure, "A NULL agent or output");
  }
  GLECMA_Value desc;
  if (description != GLECMA_NO_HANDLE &&
      (glecma_handle_get(agent, description, &desc) != GLECMA_OK || glecma_string_cell(agent, desc) == NULL)) {
    return invalid(failure, "A description that is not a string");
  }
  if (agent->depth == 0) {
    return invalid(failure, "No handle scope is open");
  }
  // The result's handle first, written to the caller only on success.
  GLECMA_Handle result;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &result, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value word;
  r = make_cell(agent, description, 0, &word, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  (void)glecma_handle_set(agent, result, word);
  *out_handle = result;
  return ok(failure);
}

GLECMA_Result glecma_symbol_make_well_known(GLECMA_Agent * agent, GLECMA_WellKnown which, GLECMA_Handle desc,
    GLECMA_Failure * failure) {
  GLECMA_Value word;
  GLECMA_Result r = make_cell(agent, desc, SYMBOL_WELL_KNOWN, &word, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_AgentRecord * record = glecma_agent_record(agent);
  glecma_store(agent, record, &record->well_known[which], word);
  return GLECMA_OK;
}

GLECMA_Result glecma_symbol_well_known(GLECMA_Agent * agent, GLECMA_WellKnown which, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL || (unsigned)which >= GLECMA_WELL_KNOWN_COUNT) {
    return invalid(failure, "A NULL agent or output, or a symbol outside the list");
  }
  if (agent->depth == 0) {
    return invalid(failure, "No handle scope is open");
  }
  GLECMA_Result r = glecma_agent_record_ensure(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_handle_new(agent, glecma_agent_record(agent)->well_known[which], out_handle, failure);
  return r == GLECMA_OK ? ok(failure) : r;
}

/* ---- The registry ------------------------------------------------------------ */

static GLECMA_HashIndex * registry_index(const GLECMA_AgentRecord * record) {
  return glecma_value_is_object(record->registry_index) ? glecma_value_cell(record->registry_index) : NULL;
}

void glecma_registry_fill(GLECMA_Agent * agent, GLECMA_AgentRecord * record, GLECMA_HashIndex * index) {
  GLECMA_Value * words = glecma_slots_value_words(record->registry, NULL);
  for (uint64_t e = 0; e < record->registry_used; e++) {
    glecma_hash_index_put(index, (uint32_t)e, glecma_string_value_hash(agent, cell_of(words[e])->description));
  }
}

// The registered symbol whose key has the units of `key`, or 0.
static GLECMA_Value registry_lookup(const GLECMA_Agent * agent, GLECMA_Value key, uint32_t hash) {
  const GLECMA_AgentRecord * record = glecma_agent_record(agent);
  const GLECMA_HashIndex * index = registry_index(record);
  if (index == NULL) {
    return 0;
  }
  GLECMA_Value * words = glecma_slots_value_words(record->registry, NULL);
  for (uint32_t i = glecma_hash_index_first(index->buckets, hash); index->bucket[i].entry != 0;
       i = glecma_hash_index_next(index->buckets, i)) {
    if (index->bucket[i].hash == hash) {
      GLECMA_Value symbol = words[index->bucket[i].entry - 1u];
      if (glecma_string_value_equal(cell_of(symbol)->description, key)) {
        return symbol;
      }
    }
  }
  return 0;
}

// Builds the registry again with room for at least one more symbol: a new
// slot array and a new index, both GC points, the symbols copied through the
// store entry in their order. Nothing changes until both exist.
static GLECMA_Result registry_grow(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  uint64_t used = glecma_agent_record(agent)->registry_used;
  uint64_t capacity = REGISTRY_MIN;
  while (capacity < used + 1u) {
    capacity *= 2u;
  }
  if (capacity > GLECMA_SLOTS_MAX) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "The symbol registry cannot hold more symbols", NULL, NULL, 0,
        NULL);
    return GLECMA_ERR_OOM;
  }
  GLECMA_Handle grown;
  GLECMA_Result r = glecma_slots_new_with(agent, (uint32_t)capacity, GRHEAP_LIFETIME_LONG, &grown, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_HashIndex * index = NULL;
  r = glecma_hash_index_new(agent, (uint32_t)capacity * 2u, &index, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Value word;
  (void)glecma_handle_get(agent, grown, &word);
  GLECMA_AgentRecord * record = glecma_agent_record(agent);
  void * holder = glecma_value_cell(word);
  GLECMA_Value * to = glecma_slots_value_words(word, NULL);
  if (glecma_value_is_object(record->registry)) {
    GLECMA_Value * from = glecma_slots_value_words(record->registry, NULL);
    for (uint64_t e = 0; e < record->registry_used; e++) {
      glecma_store(agent, holder, &to[e], from[e]);
    }
  }
  glecma_store(agent, record, &record->registry, word);
  glecma_registry_fill(agent, record, index);
  glecma_store(agent, record, &record->registry_index, glecma_value_from_cell(GLECMA_TAG_OBJECT, index));
  glecma_handle_drop_last(agent);
  return GLECMA_OK;
}

GLECMA_Result glecma_symbol_for(GLECMA_Agent * agent, GLECMA_Handle key, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value word;
  if (agent == NULL || out_handle == NULL || glecma_handle_get(agent, key, &word) != GLECMA_OK ||
      glecma_string_cell(agent, word) == NULL) {
    return invalid(failure, "A key that is not a string, or a NULL output");
  }
  if (agent->depth == 0) {
    return invalid(failure, "No handle scope is open");
  }
  GLECMA_Result r = glecma_agent_record_ensure(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  (void)glecma_handle_get(agent, key, &word); // found again after the GC points
  uint32_t hash = glecma_string_value_hash(agent, word);
  GLECMA_Value symbol = registry_lookup(agent, word, hash);
  if (symbol != 0) {
    r = glecma_handle_new(agent, symbol, out_handle, failure);
    return r == GLECMA_OK ? ok(failure) : r;
  }
  GLECMA_Handle result;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &result, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_AgentRecord * record = glecma_agent_record(agent);
  uint32_t capacity = 0;
  if (glecma_value_is_object(record->registry)) {
    (void)glecma_slots_value_words(record->registry, &capacity);
  }
  if (record->registry_used == capacity) {
    r = registry_grow(agent, failure);
    if (r != GLECMA_OK) {
      glecma_handle_drop_last(agent);
      return r;
    }
  }
  // The symbol is the last allocation: once it exists nothing can fail, and
  // nothing is a GC point until it is in the registry.
  r = make_cell(agent, key, SYMBOL_REGISTERED, &symbol, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  record = glecma_agent_record(agent);
  GLECMA_Value * words = glecma_slots_value_words(record->registry, NULL);
  uint32_t entry = (uint32_t)record->registry_used;
  glecma_store(agent, glecma_value_cell(record->registry), &words[entry], symbol);
  glecma_hash_index_put(registry_index(record), entry, hash);
  record->registry_used++;
  (void)glecma_handle_set(agent, result, symbol);
  *out_handle = result;
  return ok(failure);
}

GLECMA_Result glecma_symbol_key_for(GLECMA_Agent * agent, GLECMA_Handle symbol, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value word;
  if (agent == NULL || out_handle == NULL || glecma_handle_get(agent, symbol, &word) != GLECMA_OK ||
      glecma_symbol_cell(agent, word) == NULL) {
    return invalid(failure, "A handle that does not hold a symbol, or a NULL output");
  }
  GLECMA_Value key = glecma_symbol_value_is_registered(word) ? cell_of(word)->description : GLECMA_UNDEFINED;
  GLECMA_Result r = glecma_handle_new(agent, key, out_handle, failure);
  return r == GLECMA_OK ? ok(failure) : r;
}

uint64_t glecma_symbol_registry_count(const GLECMA_Agent * agent) {
  const GLECMA_AgentRecord * record = agent == NULL ? NULL : glecma_agent_record(agent);
  return record == NULL ? 0 : record->registry_used;
}
