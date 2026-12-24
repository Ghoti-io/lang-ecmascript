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

/**
 * @file
 *
 * The table of WeakMap and WeakSet (collection/weak_table.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "collection/weak_table.h"

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "value/equal.h"

#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/weak.h>

#include <string.h>

_Static_assert(sizeof(GLECMA_WeakTable) == 24 && sizeof(GLECMA_WeakIndex) == 16, "what follows a header is 8-aligned");

#define NONE GLECMA_MAP_TABLE_NONE

/* ---- The layout ---------------------------------------------------------------------------------------------------- */

/* The slots of a pair: its key and its value. Never read but by the heap's weak read. */
static GLECMA_Value * pair_at(GLECMA_WeakTable * t, uint32_t place) {
  unsigned char * tail = (unsigned char *)t + sizeof(*t);
  return (GLECMA_Value *)(void *)tail + (size_t)place * 2u;
}

static uint32_t * index_array(GLECMA_WeakIndex * x, uint32_t array) {
  unsigned char * tail = (unsigned char *)x + sizeof(*x);
  return (uint32_t *)(void *)tail + (size_t)array * x->capacity;
}

static uint32_t * hashes(GLECMA_WeakIndex * x) {
  return index_array(x, 0);
}

static uint32_t * nexts(GLECMA_WeakIndex * x) {
  return index_array(x, 1);
}

static uint32_t * buckets(GLECMA_WeakIndex * x) {
  return index_array(x, 2);
}

static uint64_t table_bytes(uint32_t capacity) {
  return sizeof(GLECMA_WeakTable) + (uint64_t)capacity * 2u * sizeof(GLECMA_Value);
}

static uint64_t index_bytes(uint32_t capacity) {
  return sizeof(GLECMA_WeakIndex) + (uint64_t)capacity * 3u * sizeof(uint32_t);
}

/* ---- The heap types ------------------------------------------------------------------------------------------------ */

static void table_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_WeakTable * t = payload;
  grheap_trace_word(tracer, &t->index);
}

/* The heap writes the pairs, one whose key the image has not as 0 and 0; the rest is plain data. */
static GRHEAP_Result no_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static bool capacity_fits(GRCORE_Context * context, const void * payload, uint32_t capacity, uint64_t bytes) {
  size_t size = 0;
  return capacity >= GLECMA_WEAK_TABLE_LEAST && (capacity & (capacity - 1u)) == 0 &&
      grheap_size_of(grheap_heap_get(context), payload, &size) == GRHEAP_OK && bytes == size;
}

/* A table whose capacity is not its size's is refused. The index is of another seed, and may be anything: settle() takes no more
 * of it than its room. */
static GRHEAP_Result table_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)reader;
  (void)user;
  GLECMA_WeakTable * t = payload;
  if (!capacity_fits(context, t, t->capacity, table_bytes(t->capacity))) {
    return GRHEAP_ERR_INVALID;
  }
  t->flags = GLECMA_WEAK_TABLE_STALE;
  return GRHEAP_OK;
}

static GRHEAP_Result index_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)reader;
  (void)user;
  const GLECMA_WeakIndex * x = payload;
  return capacity_fits(context, x, x->capacity, index_bytes(x->capacity)) ? GRHEAP_OK : GRHEAP_ERR_INVALID;
}

/* No `cleared`: a dead pair keeps its link, and nobody has to be told. */
static const GRHEAP_WeakSpec table_weak = {GRHEAP_EPHEMERON_TABLE, sizeof(GLECMA_WeakTable), 0, 0, true, NULL};

static const GRHEAP_Type table_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript weak table", sizeof(GLECMA_WeakTable),
    table_trace, NULL, &table_weak, no_snapshot, table_restore, &glecma_value_codec);

static const GRHEAP_Type index_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript weak index", sizeof(GLECMA_WeakIndex),
    NULL, NULL, NULL, no_snapshot, index_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_weak_table_type(void) {
  return &table_type;
}

const GRHEAP_Type * glecma_weak_index_type(void) {
  return &index_type;
}

static void * cell_of(const GLECMA_Agent * agent, GLECMA_Value v, const GRHEAP_Type * type) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return grheap_type_of(agent->heap, cell) == type ? cell : NULL;
}

GLECMA_WeakTable * glecma_weak_table_of(const GLECMA_Agent * agent, GLECMA_Value v) {
  return cell_of(agent, v, &table_type);
}

/* The table in a handle, and its index, where they are now. */
static GLECMA_WeakTable * at(const GLECMA_Agent * agent, GLECMA_Handle table) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, table, &v);
  return glecma_value_cell(v);
}

static GLECMA_WeakIndex * index_at(const GLECMA_Agent * agent, GLECMA_Handle table) {
  return glecma_value_cell(at(agent, table)->index);
}

static GLECMA_Result unwinding(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
  return GLECMA_ERR_LIMIT;
}

/* ---- Making a table ------------------------------------------------------------------------------------------------ */

/* An index for the table in the handle, in place of the one it has. */
static GLECMA_Result make_index(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Failure * failure) {
  const uint32_t capacity = at(agent, table)->capacity;
  void * cell = NULL;
  const GLECMA_Result r = glecma_alloc(agent, &index_type, (size_t)index_bytes(capacity), &cell, failure);
  if (r == GLECMA_OK) {
    ((GLECMA_WeakIndex *)cell)->capacity = capacity; // the rest is 0: every pair free, every chain empty
    GLECMA_WeakTable * t = at(agent, table);
    glecma_store(agent, t, &t->index, glecma_value_from_cell(GLECMA_TAG_OBJECT, cell));
  }
  return r;
}

/* An empty table with room for `capacity` pairs, and a handle to it. */
static GLECMA_Result make(GLECMA_Agent * agent, uint32_t capacity, GLECMA_Handle * out_table, GLECMA_Failure * failure) {
  const uint64_t bytes = table_bytes(capacity);
  if (bytes > SIZE_MAX / 2u) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "The table needs more memory than the target addresses", NULL, NULL, 0, NULL);
    return GLECMA_ERR_OOM;
  }
  GLECMA_Handle made;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &made, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, &table_type, (size_t)bytes, &cell, failure);
  if (r == GLECMA_OK) {
    GLECMA_WeakTable * t = cell;
    t->capacity = capacity;
    t->hash_epoch = agent->hash_epoch;
    glecma_store(agent, t, &t->index, GLECMA_UNDEFINED);
    (void)glecma_handle_set(agent, made, glecma_value_from_cell(GLECMA_TAG_OBJECT, t));
    r = make_index(agent, made, failure);
  }
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  *out_table = made;
  return GLECMA_OK;
}

GLECMA_Result glecma_weak_table_new(GLECMA_Agent * agent, GLECMA_Handle * out_table, GLECMA_Failure * failure) {
  return make(agent, GLECMA_WEAK_TABLE_LEAST, out_table, failure);
}

static void link(GLECMA_WeakIndex * x, uint32_t place, uint32_t hash) {
  uint32_t * head = &buckets(x)[hash & (x->capacity - 1u)];
  hashes(x)[place] = hash;
  nexts(x)[place] = *head;
  *head = place + 1u;
  x->linked++;
}

static void set_free(GLECMA_WeakIndex * x, uint32_t place) {
  nexts(x)[place] = x->first_free;
  x->first_free = place + 1u;
}

/* The key of a pair, or 0 when it has none or it died. */
static GLECMA_Value key_at(const GLECMA_Agent * agent, GLECMA_WeakTable * t, uint32_t place) {
  return grheap_weak_read_word(agent->heap, t, &pair_at(t, place)[0]);
}

/* The smallest capacity that is at least twice `live`. */
static uint32_t capacity_for(uint32_t live) {
  uint32_t capacity = GLECMA_WEAK_TABLE_LEAST;
  while (capacity < 2u * (uint64_t)live) {
    capacity *= 2u;
  }
  return capacity;
}

/*
 * Copies the live pairs but `skip` to a new table of `capacity`, and leaves that in the handle. Until then the old one is the
 * collection's and is not touched. A key that dies meanwhile is cleared in both; one already linked in the new is then a dead pair of it.
 */
static GLECMA_Result rebuild(GLECMA_Agent * agent, GLECMA_Handle table, uint32_t capacity, uint32_t skip, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure) {
  GLECMA_Handle made;
  const GLECMA_Result r = make(agent, capacity, &made, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const uint32_t used = index_at(agent, table)->used;
  for (uint32_t i = 0; i < used;) {
    const uint32_t part = used - i < GLECMA_WORK_CHUNK ? used - i : GLECMA_WORK_CHUNK;
    GLECMA_WeakTable * from = at(agent, table);
    GLECMA_WeakTable * to = at(agent, made);
    GLECMA_WeakIndex * x = index_at(agent, made);
    const uint32_t * hash = hashes(index_at(agent, table));
    for (uint32_t end = i + part; i < end; i++) {
      const GLECMA_Value key = i == skip ? 0 : key_at(agent, from, i);
      if (key != 0) {
        const GLECMA_Value value = grheap_weak_read_word(agent->heap, from, &pair_at(from, i)[1]);
        glecma_store(agent, to, &pair_at(to, x->used)[0], key); // before its value, which lives by it
        glecma_store(agent, to, &pair_at(to, x->used)[1], value);
        link(x, x->used, hash[i]);
        x->used++;
      }
    }
    if (!glecma_work_report(poll, part)) {
      glecma_handle_drop_last(agent);
      return unwinding(failure);
    }
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, made, &v);
  (void)glecma_handle_set(agent, table, v);
  glecma_handle_drop_last(agent);
  return GLECMA_OK;
}

/*
 * Makes the chains again in place, and frees every pair that is dead. STALE is set before the first of them is written and falls when all
 * are made, so what stops this half way leaves a table that says so. The hashes are taken again unless they can be trusted. Nothing is
 * allocated but a stable ID that a key may lack.
 */
static GLECMA_Result relink(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_WeakTable * t = at(agent, table);
  const bool hashed = (t->flags & GLECMA_WEAK_TABLE_STALE) == 0 && t->hash_epoch == agent->hash_epoch;
  const uint32_t capacity = t->capacity;
  GLECMA_Handle held;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &held, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  t = at(agent, table);
  t->flags |= GLECMA_WEAK_TABLE_STALE;
  GLECMA_WeakIndex * x = index_at(agent, table);
  x->linked = x->first_free = 0;
  x->used = capacity;
  for (uint32_t b = 0; b < capacity;) {
    const uint32_t part = capacity - b < GLECMA_WORK_CHUNK ? capacity - b : GLECMA_WORK_CHUNK;
    memset(buckets(index_at(agent, table)) + b, 0, part * sizeof(uint32_t));
    b += part;
    if (!glecma_work_report(poll, part)) {
      r = unwinding(failure);
      break;
    }
  }
  for (uint32_t i = 0; r == GLECMA_OK && i < capacity;) {
    const uint32_t part = capacity - i < GLECMA_WORK_CHUNK ? capacity - i : GLECMA_WORK_CHUNK;
    for (uint32_t end = i + part; r == GLECMA_OK && i < end; i++) {
      x = index_at(agent, table);
      const GLECMA_Value key = key_at(agent, at(agent, table), i);
      if (key == 0) {
        set_free(x, i);
        continue;
      }
      uint32_t hash = hashes(x)[i];
      if (!hashed) {
        (void)glecma_handle_set(agent, held, key); // nothing else may hold it while its ID is made
        r = glecma_value_hash(agent, key, &hash, failure);
      }
      if (r == GLECMA_OK) {
        link(index_at(agent, table), i, hash);
      }
    }
    if (r == GLECMA_OK) {
      (void)glecma_handle_set(agent, held, GLECMA_UNDEFINED);
      r = glecma_work_report(poll, part) ? r : unwinding(failure);
    }
  }
  glecma_handle_drop_last(agent);
  if (r == GLECMA_OK) {
    t = at(agent, table);
    t->hash_epoch = agent->hash_epoch;
    t->flags = 0;
  }
  return r;
}

/* Gives a table out of an image chains that can be read, and first an index of its size when the image has none. */
static GLECMA_Result settle(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  const GLECMA_WeakTable * t = at(agent, table);
  if ((t->flags & GLECMA_WEAK_TABLE_STALE) == 0 && t->hash_epoch == agent->hash_epoch) {
    return GLECMA_OK;
  }
  const GLECMA_WeakIndex * x = cell_of(agent, t->index, &index_type);
  if (x == NULL || x->capacity != t->capacity) {
    const GLECMA_Result r = make_index(agent, table, failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  return relink(agent, table, poll, failure);
}

/* ---- Finding, adding, removing ------------------------------------------------------------------------------------- */

GLECMA_Result glecma_weak_table_find(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle key, GLECMA_MapPlace * out_place,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_MapPlace place = {0, NONE, NONE};
  GLECMA_Value word = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, key, &word);
  GLECMA_Result r = glecma_value_hash(agent, word, &place.hash, failure);
  if (r == GLECMA_OK) {
    r = settle(agent, table, poll, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_WeakIndex * x = index_at(agent, table);
  uint32_t before = NONE;
  for (uint32_t next = buckets(x)[place.hash & (x->capacity - 1u)]; next != 0;) {
    const uint32_t i = next - 1u;
    if (hashes(x)[i] == place.hash) {
      (void)glecma_handle_get(agent, key, &word);
      if (key_at(agent, at(agent, table), i) == word) { // a dead pair's is 0, which is no key
        place.index = i;
        place.previous = before;
        break;
      }
    }
    before = i;
    next = nexts(x)[i];
    if (!glecma_work_report(poll, 1)) {
      return unwinding(failure);
    }
    x = index_at(agent, table);
  }
  *out_place = place;
  return GLECMA_OK;
}

GLECMA_Value glecma_weak_table_value(const GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapPlace place) {
  GLECMA_WeakTable * t = at(agent, table);
  return grheap_weak_read_word(agent->heap, t, &pair_at(t, place.index)[1]);
}

GLECMA_Result glecma_weak_table_reserve(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  const GLECMA_WeakIndex * x = index_at(agent, table);
  const uint64_t most = agent->options[GLECMA_OPTION_COLLECTION_ENTRIES];
  if (x->linked < most && (x->first_free != 0 || x->used < x->capacity)) {
    return GLECMA_OK;
  }
  // The dead are counted among the linked: the live are looked for.
  const uint32_t capacity = x->capacity, used = x->used;
  uint32_t live = 0;
  for (uint32_t i = 0; i < used;) {
    const uint32_t part = used - i < GLECMA_WORK_CHUNK ? used - i : GLECMA_WORK_CHUNK;
    GLECMA_WeakTable * t = at(agent, table);
    for (uint32_t end = i + part; i < end; i++) {
      live += key_at(agent, t, i) != 0;
    }
    if (!glecma_work_report(poll, part)) {
      return unwinding(failure);
    }
  }
  if (live >= most) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The collection has as many entries as it may", NULL, "collection_entries", 0,
        NULL);
    return GLECMA_ERR_LIMIT;
  }
  const uint32_t wanted = capacity_for(live);
  // As many as fill the table are alive in none of twice their number.
  return wanted == capacity ? relink(agent, table, poll, failure) : rebuild(agent, table, wanted, NONE, poll, failure);
}

void glecma_weak_table_add(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle key, GLECMA_Handle value, uint32_t hash) {
  GLECMA_WeakTable * t = at(agent, table);
  GLECMA_WeakIndex * x = index_at(agent, table);
  uint32_t place = x->first_free;
  if (place != 0) {
    place--;
    x->first_free = nexts(x)[place];
  } else {
    place = x->used++;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, key, &v);
  glecma_store(agent, t, &pair_at(t, place)[0], v); // before its value, which lives by it
  (void)glecma_handle_get(agent, value, &v);
  glecma_store(agent, t, &pair_at(t, place)[1], v);
  link(x, place, hash);
}

void glecma_weak_table_set_value(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapPlace place, GLECMA_Handle value) {
  GLECMA_WeakTable * t = at(agent, table);
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, value, &v);
  glecma_store(agent, t, &pair_at(t, place.index)[1], v);
}

GLECMA_Result glecma_weak_table_remove(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapPlace place, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure) {
  GLECMA_WeakIndex * x = index_at(agent, table);
  const uint32_t left = x->linked - 1u;
  // Smaller only at a power of two, for the reason collection/table.c gives.
  if (x->capacity > 64u && left <= x->capacity / 16u && (left & (left - 1u)) == 0) {
    const GLECMA_Result r = rebuild(agent, table, capacity_for(left), place.index, poll, failure);
    if (r == GLECMA_OK || (poll != NULL && poll->aborted)) {
      return r;
    }
    x = index_at(agent, table); // the program did not ask for a smaller table, so it does without
  }
  const uint32_t after = nexts(x)[place.index];
  if (place.previous == NONE) {
    buckets(x)[place.hash & (x->capacity - 1u)] = after;
  } else {
    nexts(x)[place.previous] = after;
  }
  x->linked--;
  set_free(x, place.index);
  GLECMA_WeakTable * t = at(agent, table);
  (void)grheap_clear_range(agent->heap, t, pair_at(t, place.index), 2u * sizeof(GLECMA_Value));
  return GLECMA_OK;
}
