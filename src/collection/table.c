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
 * The ordered table of Map and Set (collection/table.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "collection/table.h"

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "value/equal.h"

#include <string.h>

_Static_assert(sizeof(GLECMA_MapTable) == 56, "the entries are 8-aligned behind the header");

/** @brief The largest number an entry can have: a cursor in the heap keeps it as a Number. */
#define SEQUENCE_MAX (UINT64_C(1) << 53)

/* ---- The layout ---------------------------------------------------------------------------------------------------- */

/* The arrays of 32 bits behind the entries: 0 the hashes, 1 the next of each, 2 the heads of the chains, and the end. */
static unsigned char * behind(GLECMA_MapTable * t, uint32_t array) {
  return (unsigned char *)t + sizeof(*t) + (size_t)t->capacity * (t->stride * sizeof(GLECMA_Value) + array * sizeof(uint32_t));
}

static uint32_t * hashes(GLECMA_MapTable * t) {
  return (uint32_t *)(void *)behind(t, 0);
}

static uint32_t * nexts(GLECMA_MapTable * t) {
  return (uint32_t *)(void *)behind(t, 1);
}

static uint32_t * buckets(GLECMA_MapTable * t) {
  return (uint32_t *)(void *)behind(t, 2);
}

// Three arrays of 32 bits, each of an even number of them: 8-aligned.
static uint64_t * sequences(GLECMA_MapTable * t) {
  return (uint64_t *)(void *)behind(t, 3);
}

/* The bytes of a table, which 64 bits hold for every capacity. */
static uint64_t bytes_of(uint32_t capacity, uint32_t stride, uint32_t flags) {
  const uint64_t each = (uint64_t)stride * sizeof(GLECMA_Value) + 3u * sizeof(uint32_t) +
      ((flags & GLECMA_MAP_TABLE_SEQUENCES) != 0 ? sizeof(uint64_t) : 0u);
  return sizeof(GLECMA_MapTable) + capacity * each;
}

/* The number of an entry, or past the last one, of the next to be added. */
static uint64_t sequence_at(GLECMA_MapTable * t, uint32_t index) {
  if (index >= t->used) {
    return t->next_sequence;
  }
  return (t->flags & GLECMA_MAP_TABLE_SEQUENCES) != 0 ? sequences(t)[index] : t->first_sequence + index;
}

/* ---- The heap type ------------------------------------------------------------------------------------------------- */

static void table_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_MapTable * t = payload;
  GLECMA_Value * words = glecma_map_table_entry(t, 0);
  const size_t count = (size_t)t->used * t->stride;
  for (size_t i = 0; i < count; i++) {
    grheap_trace_word(tracer, &words[i]);
  }
}

static GRHEAP_Result table_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

// The header decides where everything behind it is, so a table whose header does not fit its size is refused. Its hashes are of
// another seed, and its chains are whatever the image says: neither is read before both are made again.
static GRHEAP_Result table_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)reader;
  (void)user;
  GLECMA_MapTable * t = payload;
  size_t size = 0;
  if (grheap_size_of(grheap_heap_get(context), payload, &size) != GRHEAP_OK || size < sizeof(*t) ||
      t->capacity < GLECMA_MAP_TABLE_LEAST || (t->capacity & (t->capacity - 1u)) != 0 || t->stride < 1 || t->stride > 2 ||
      (t->flags & ~(uint32_t)(GLECMA_MAP_TABLE_SEQUENCES | GLECMA_MAP_TABLE_STALE)) != 0 ||
      bytes_of(t->capacity, t->stride, t->flags) != size || t->used > t->capacity || t->live > t->used || t->first > t->used ||
      t->next_sequence > SEQUENCE_MAX || t->first_sequence > t->next_sequence) {
    return GRHEAP_ERR_INVALID;
  }
  t->flags |= GLECMA_MAP_TABLE_STALE;
  return GRHEAP_OK;
}

static const GRHEAP_Type table_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript map table", sizeof(GLECMA_MapTable),
    table_trace, NULL, NULL, table_snapshot, table_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_map_table_type(void) {
  return &table_type;
}

GLECMA_MapTable * glecma_map_table_of(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return grheap_type_of(agent->heap, cell) == &table_type ? cell : NULL;
}

/* The table in a handle, where it is now. */
static GLECMA_MapTable * at(const GLECMA_Agent * agent, GLECMA_Handle table) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, table, &v);
  return glecma_value_cell(v);
}

static GLECMA_Result unwinding(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
  return GLECMA_ERR_LIMIT;
}

/* ---- Making a table ------------------------------------------------------------------------------------------------ */

/* An empty table with room for `capacity` entries, and a handle to it. */
static GLECMA_Result make(GLECMA_Agent * agent, uint32_t capacity, uint32_t stride, uint32_t flags, GLECMA_Handle * out_table,
    GLECMA_Failure * failure) {
  const uint64_t bytes = bytes_of(capacity, stride, flags);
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
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_MapTable * t = cell; // the heap gives it zeroed: no entry, and every chain empty
  t->capacity = capacity;
  t->stride = stride;
  t->flags = flags;
  t->hash_epoch = agent->hash_epoch;
  (void)glecma_handle_set(agent, made, glecma_value_from_cell(GLECMA_TAG_OBJECT, t));
  *out_table = made;
  return GLECMA_OK;
}

GLECMA_Result glecma_map_table_new(GLECMA_Agent * agent, uint32_t stride, GLECMA_Handle * out_table, GLECMA_Failure * failure) {
  return make(agent, GLECMA_MAP_TABLE_LEAST, stride, 0, out_table, failure);
}

static void link(GLECMA_MapTable * t, uint32_t index, uint32_t hash) {
  uint32_t * head = &buckets(t)[hash & (t->capacity - 1u)];
  hashes(t)[index] = hash;
  nexts(t)[index] = *head;
  *head = index + 1u;
}

/* The smallest capacity that is at least twice `live`. */
static uint32_t capacity_for(uint32_t live) {
  uint32_t capacity = GLECMA_MAP_TABLE_LEAST;
  while (capacity < 2u * (uint64_t)live) {
    capacity *= 2u;
  }
  return capacity;
}

/*
 * Copies the live entries but `skip`, in their order, to a new table with room for twice as many. The hashes are copied, so
 * no key is read and nothing but the one allocation can be refused. The new table takes the old one's place among its cursors unless it
 * is `apart`. The old one is not touched: it is the collection's until the caller says otherwise.
 *
 * The entries keep their numbers while a cursor may ask for them: with nothing removed they are still consecutive, else they are
 * written down. With no cursor they are numbered anew from the next number.
 */
static GLECMA_Result rebuild(GLECMA_Agent * agent, GLECMA_Handle table, uint32_t skip, bool apart, GLECMA_Handle * out_table,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_MapTable * from = at(agent, table);
  const uint32_t live = from->live - (skip != GLECMA_MAP_TABLE_NONE ? 1u : 0u);
  const bool consecutive = (from->flags & GLECMA_MAP_TABLE_SEQUENCES) == 0 && live == from->used;
  const bool numbered = !apart && !consecutive && from->open_cursors != 0;
  GLECMA_Handle made;
  const GLECMA_Result r = make(agent, capacity_for(live), from->stride, numbered ? GLECMA_MAP_TABLE_SEQUENCES : 0u, &made, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  from = at(agent, table);
  GLECMA_MapTable * to = at(agent, made);
  if (!apart) {
    to->open_cursors = from->open_cursors;
    to->generation = from->generation + 1u;
    to->first_sequence = consecutive ? from->first_sequence : from->next_sequence;
    to->next_sequence = numbered ? from->next_sequence : to->first_sequence + live;
  } else {
    to->next_sequence = live;
  }
  const uint32_t used = from->used, stride = from->stride;
  for (uint32_t i = from->first; i < used;) {
    const uint32_t part = used - i < GLECMA_WORK_CHUNK ? used - i : GLECMA_WORK_CHUNK;
    for (uint32_t end = i + part; i < end; i++) {
      const GLECMA_Value * entry = glecma_map_table_entry(from, i);
      if (entry[0] == GLECMA_HOLE || i == skip) {
        continue;
      }
      GLECMA_Value * place = glecma_map_table_entry(to, to->used);
      for (uint32_t w = 0; w < stride; w++) {
        glecma_store(agent, to, &place[w], entry[w]);
      }
      if (numbered) {
        sequences(to)[to->used] = sequence_at(from, i);
      }
      link(to, to->used, hashes(from)[i]);
      to->used++;
      to->live++;
    }
    if (!glecma_work_report(poll, part)) {
      glecma_handle_drop_last(agent);
      return unwinding(failure);
    }
    from = at(agent, table);
    to = at(agent, made);
  }
  *out_table = made;
  return GLECMA_OK;
}

/* Puts the table a rebuild made in the place of the one it was made from. */
static void replace(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle made) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, made, &v);
  (void)glecma_handle_set(agent, table, v);
  glecma_handle_drop_last(agent);
}

/* ---- The chains of a table out of an image ------------------------------------------------------------------------- */

/*
 * Takes every hash again and makes the chains, in place. STALE is set before the first of them is written and falls when
 * all are made, so what stops this half way leaves a table that says so. Nothing is allocated but a stable ID that a key
 * may lack.
 */
static GLECMA_Result settle(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_MapTable * t = at(agent, table);
  if ((t->flags & GLECMA_MAP_TABLE_STALE) == 0 && t->hash_epoch == agent->hash_epoch) {
    return GLECMA_OK;
  }
  GLECMA_Handle key;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  t = at(agent, table);
  t->flags |= GLECMA_MAP_TABLE_STALE;
  t->live = 0;
  for (uint32_t b = 0; b < t->capacity;) {
    const uint32_t part = t->capacity - b < GLECMA_WORK_CHUNK ? t->capacity - b : GLECMA_WORK_CHUNK;
    memset(buckets(t) + b, 0, part * sizeof(uint32_t));
    b += part;
    if (!glecma_work_report(poll, part)) {
      r = unwinding(failure);
      break;
    }
    t = at(agent, table);
  }
  for (uint32_t i = 0; r == GLECMA_OK && i < t->used; i++) {
    const GLECMA_Value word = glecma_map_table_entry(t, i)[0];
    if (word != GLECMA_HOLE) {
      uint32_t hash = 0;
      (void)glecma_handle_set(agent, key, word);
      r = glecma_value_hash_polled(agent, key, &hash, poll, failure);
      if (r != GLECMA_OK) {
        break;
      }
      t = at(agent, table);
      link(t, i, hash);
      t->live++;
    }
    if (!glecma_work_report(poll, 1)) {
      r = unwinding(failure);
      break;
    }
    t = at(agent, table);
  }
  if (r == GLECMA_OK) {
    t->hash_epoch = agent->hash_epoch;
    t->flags &= ~(uint32_t)GLECMA_MAP_TABLE_STALE;
  }
  glecma_handle_drop_last(agent);
  return r;
}

/* ---- Finding, adding, removing ------------------------------------------------------------------------------------- */

/* Whether two words can only be told apart, or found alike, by reading what they name. */
static bool must_read(GLECMA_Value x, GLECMA_Value y) {
  return x != y && ((glecma_value_is_string(x) && glecma_value_is_string(y)) ||
                       (glecma_value_is_bigint(x) && glecma_value_is_bigint(y)));
}

GLECMA_Result glecma_map_table_find(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle key, GLECMA_MapPlace * out_place,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_MapPlace place = {0, GLECMA_MAP_TABLE_NONE, GLECMA_MAP_TABLE_NONE};
  GLECMA_Result r = glecma_value_hash_polled(agent, key, &place.hash, poll, failure);
  if (r == GLECMA_OK) {
    r = settle(agent, table, poll, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle other = GLECMA_NO_HANDLE;
  GLECMA_MapTable * t = at(agent, table);
  uint32_t link_of = buckets(t)[place.hash & (t->capacity - 1u)];
  for (uint32_t before = GLECMA_MAP_TABLE_NONE; link_of != 0;) {
    const uint32_t index = link_of - 1u;
    if (hashes(t)[index] == place.hash) {
      GLECMA_Value wanted = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, key, &wanted);
      const GLECMA_Value held = glecma_map_table_entry(t, index)[0];
      bool same = false;
      if (!must_read(wanted, held)) {
        same = glecma_same_value_zero(wanted, held);
      } else {
        if (other == GLECMA_NO_HANDLE) {
          r = glecma_handle_new(agent, held, &other, failure);
          if (r != GLECMA_OK) {
            return r;
          }
        } else {
          (void)glecma_handle_set(agent, other, held);
        }
        r = glecma_same_value_zero_polled(agent, key, other, &same, poll, failure);
        if (r != GLECMA_OK) {
          break;
        }
        t = at(agent, table); // the comparison reported its work
      }
      if (same) {
        place.index = index;
        place.previous = before;
        break;
      }
    }
    before = index;
    link_of = nexts(t)[index];
    if (!glecma_work_report(poll, 1)) {
      r = unwinding(failure);
      break;
    }
    t = at(agent, table);
  }
  if (other != GLECMA_NO_HANDLE) {
    glecma_handle_drop_last(agent);
  }
  if (r == GLECMA_OK) {
    *out_place = place;
  }
  return r;
}

GLECMA_Result glecma_map_table_reserve(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  const GLECMA_MapTable * t = at(agent, table);
  if (t->live >= agent->options[GLECMA_OPTION_COLLECTION_ENTRIES]) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The collection has as many entries as it may", NULL, "collection_entries", 0,
        NULL);
    return GLECMA_ERR_LIMIT;
  }
  if (t->used < t->capacity) {
    return GLECMA_OK;
  }
  GLECMA_Handle made;
  const GLECMA_Result r = rebuild(agent, table, GLECMA_MAP_TABLE_NONE, false, &made, poll, failure);
  if (r == GLECMA_OK) {
    replace(agent, table, made);
  }
  return r;
}

void glecma_map_table_append(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle key, GLECMA_Handle value, uint32_t hash) {
  GLECMA_MapTable * t = at(agent, table);
  const uint32_t index = t->used;
  GLECMA_Value * entry = glecma_map_table_entry(t, index);
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, key, &v);
  if (glecma_value_is_number(v) && glecma_number_value(v) == 0.0) {
    v = glecma_number_from_int32(0); // CanonicalizeKeyedCollectionKey (clause 24.5.1)
  }
  glecma_store(agent, t, &entry[0], v);
  if (t->stride == 2) {
    (void)glecma_handle_get(agent, value, &v);
    glecma_store(agent, t, &entry[1], v);
  }
  if ((t->flags & GLECMA_MAP_TABLE_SEQUENCES) != 0) {
    sequences(t)[index] = t->next_sequence;
  }
  t->next_sequence++;
  link(t, index, hash);
  t->used++;
  t->live++;
}

void glecma_map_table_set_value(GLECMA_Agent * agent, GLECMA_Handle table, uint32_t index, GLECMA_Handle value) {
  GLECMA_MapTable * t = at(agent, table);
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, value, &v);
  glecma_store(agent, t, &glecma_map_table_entry(t, index)[1], v);
}

/* Whether a table that would keep `live` entries is to be made smaller. Only at a power of two, so that a program whose memory is
 * refused asks for it again a few times, not at every removal. */
static bool too_large(uint32_t capacity, uint32_t live) {
  return capacity > 64u && live <= capacity / 16u && (live & (live - 1u)) == 0;
}

GLECMA_Result glecma_map_table_remove(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapPlace place, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure) {
  GLECMA_MapTable * t = at(agent, table);
  if (too_large(t->capacity, t->live - 1u)) {
    GLECMA_Handle made;
    const GLECMA_Result r = rebuild(agent, table, place.index, false, &made, poll, failure);
    if (r == GLECMA_OK) {
      replace(agent, table, made); // the entry is not in the new table
      return GLECMA_OK;
    }
    if (poll != NULL && poll->aborted) {
      return r;
    }
    t = at(agent, table); // the program did not ask for a smaller table, so it does without
  }
  const uint32_t after = nexts(t)[place.index];
  if (place.previous == GLECMA_MAP_TABLE_NONE) {
    buckets(t)[place.hash & (t->capacity - 1u)] = after;
  } else {
    nexts(t)[place.previous] = after;
  }
  GLECMA_Value * entry = glecma_map_table_entry(t, place.index);
  (void)grheap_clear_range(agent->heap, t, entry, t->stride * sizeof(GLECMA_Value));
  glecma_store(agent, t, &entry[0], GLECMA_HOLE);
  t->live--;
  if (place.index == t->first) {
    t->first++; // the next cursor finds the first that is left, and says so
  }
  return GLECMA_OK;
}

GLECMA_Result glecma_map_table_clear(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Failure * failure) {
  if (at(agent, table)->used == 0) {
    return GLECMA_OK;
  }
  GLECMA_Handle made;
  const GLECMA_Result r = make(agent, GLECMA_MAP_TABLE_LEAST, at(agent, table)->stride, 0, &made, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_MapTable * from = at(agent, table);
  GLECMA_MapTable * to = at(agent, made);
  to->open_cursors = from->open_cursors;
  to->generation = from->generation + 1u;
  to->first_sequence = to->next_sequence = from->next_sequence;
  replace(agent, table, made);
  return GLECMA_OK;
}

GLECMA_Result glecma_map_table_copy(GLECMA_Agent * agent, GLECMA_Handle source, GLECMA_Handle * out_table, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure) {
  const GLECMA_Result r = settle(agent, source, poll, failure);
  return r == GLECMA_OK ? rebuild(agent, source, GLECMA_MAP_TABLE_NONE, true, out_table, poll, failure) : r;
}

/* ---- The cursor ---------------------------------------------------------------------------------------------------- */

void glecma_map_table_open(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapCursor * out_cursor) {
  GLECMA_MapTable * t = at(agent, table);
  if (t->open_cursors != UINT32_MAX) {
    t->open_cursors++;
  }
  *out_cursor = (GLECMA_MapCursor){sequence_at(t, t->first), t->generation, t->first};
}

/* The index of the first entry whose number is not below the cursor's, or `used`. */
static uint32_t locate(GLECMA_MapTable * t, const GLECMA_MapCursor * c) {
  if (c->generation == t->generation) {
    return c->index < t->used ? c->index : t->used;
  }
  if ((t->flags & GLECMA_MAP_TABLE_SEQUENCES) == 0) {
    const uint64_t ahead = c->sequence > t->first_sequence ? c->sequence - t->first_sequence : 0u;
    return ahead < t->used ? (uint32_t)ahead : t->used;
  }
  uint32_t low = 0, high = t->used;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2u;
    if (sequences(t)[middle] < c->sequence) {
      low = middle + 1u;
    } else {
      high = middle;
    }
  }
  return low;
}

GLECMA_Result glecma_map_table_next(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapCursor * cursor, uint32_t * out_index,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_MapTable * t = at(agent, table);
  const uint32_t from = locate(t, cursor);
  const uint32_t start = from > t->first ? from : t->first;
  uint32_t i = start;
  while (i < t->used && glecma_map_table_entry(t, i)[0] == GLECMA_HOLE) {
    i++;
    if ((i - start) % GLECMA_WORK_CHUNK == 0) {
      if (!glecma_work_report(poll, GLECMA_WORK_CHUNK)) {
        return unwinding(failure);
      }
      t = at(agent, table);
    }
  }
  if (!glecma_work_report(poll, (i - start) % GLECMA_WORK_CHUNK + 1u)) {
    return unwinding(failure);
  }
  t = at(agent, table);
  if (start == t->first) {
    t->first = i;
  }
  if (i == t->used) {
    if (t->open_cursors != 0 && t->open_cursors != UINT32_MAX) {
      t->open_cursors--;
    }
    *out_index = GLECMA_MAP_TABLE_NONE;
    return GLECMA_OK;
  }
  *cursor = (GLECMA_MapCursor){sequence_at(t, i + 1u), t->generation, i + 1u};
  *out_index = i;
  return GLECMA_OK;
}
