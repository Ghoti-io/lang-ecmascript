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
 * The dictionary form: an insertion-ordered hash table owned by one object.
 *
 * Entries are appended in order; a delete marks the entry deleted and clears
 * its two words through the heap's range-clear entry, so the reference it
 * held leaves the traced set through a store; deleting the last entry clears
 * it and then lowers `used`, which is what the type's trace reads, so the
 * slot falls out of the traced set only after it was cleared. A compaction
 * moves the live entries down in order through the store entry and clears
 * the vacated tail before lowering `used`. Deleting leaves the order of the
 * rest alone.
 *
 * The buckets are under the agent's hash epoch, and an index taken under
 * another is rebuilt in place at the next lookup (plain data), so a rehash
 * reaches every dictionary without a list of them.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "key/key.h"
#include "key/key_internal.h"
#include "object/object_internal.h"

#include <ghoti.io/runtime-heap/store.h>

#include <stddef.h>
#include <string.h>

/** @brief The most entries one dictionary holds: its buckets, twice as many,
 *  must fit 32 bits. */
#define DICT_MAX (UINT32_C(1) << 30)

static void dict_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Dictionary * d = payload;
  for (uint32_t i = 0; i < 2u * d->used; i++) {
    grheap_trace_word(tracer, &d->entries[i]);
  }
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

static const GRHEAP_Type dictionary_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript dictionary",
    sizeof(GLECMA_Dictionary), dict_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_dictionary_type(void) {
  return &dictionary_type;
}

GLECMA_Result glecma_dict_new(GLECMA_Agent * agent, uint32_t capacity, GLECMA_Handle * out, GLECMA_Failure * failure) {
  if (capacity > DICT_MAX) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "A dictionary cannot hold more entries", NULL, NULL, 0, NULL);
    return GLECMA_ERR_OOM;
  }
  capacity = capacity < 4u ? 4u : capacity;
  GLECMA_Handle h;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &h, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  uint32_t buckets = 2u * capacity;
  size_t bytes = offsetof(GLECMA_Dictionary, entries) + (size_t)capacity * 2u * sizeof(GLECMA_Value) +
                 (size_t)capacity * sizeof(uint32_t) + (size_t)buckets * sizeof(uint32_t);
  void * cell = NULL;
  r = glecma_alloc(agent, &dictionary_type, bytes, &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Dictionary * d = cell;
  d->capacity = capacity;
  d->used = 0;
  d->live = 0;
  d->epoch = agent->hash_epoch;
  d->buckets = buckets;
  d->filled = 0;
  (void)glecma_handle_set(agent, h, glecma_value_from_cell(GLECMA_TAG_OBJECT, d));
  *out = h;
  return GLECMA_OK;
}

static void put(GLECMA_Dictionary * d, uint32_t entry, uint32_t hash) {
  uint32_t * bucket = glecma_dict_bucket(d);
  uint32_t i = glecma_hash_index_first(d->buckets, hash);
  while (bucket[i] != 0) {
    i = glecma_hash_index_next(d->buckets, i);
  }
  bucket[i] = entry + 1u;
  d->filled++;
}

static void rebuild(const GLECMA_Agent * agent, GLECMA_Dictionary * d) {
  memset(glecma_dict_bucket(d), 0, (size_t)d->buckets * sizeof(uint32_t));
  d->filled = 0;
  const uint32_t * info = glecma_dict_info(d);
  for (uint32_t e = 0; e < d->used; e++) {
    if ((info[e] & GLECMA_INFO_DELETED) == 0) {
      put(d, e, glecma_key_hash(agent, d->entries[2u * e]));
    }
  }
  d->epoch = agent->hash_epoch;
}

int64_t glecma_dict_find(const GLECMA_Agent * agent, GLECMA_Value dict, GLECMA_Value key) {
  GLECMA_Dictionary * d = glecma_cell_of(dict);
  if (d->epoch != agent->hash_epoch) {
    rebuild(agent, d);
  }
  const uint32_t * bucket = glecma_dict_bucket(d);
  const uint32_t * info = glecma_dict_info(d);
  for (uint32_t i = glecma_hash_index_first(d->buckets, glecma_key_hash(agent, key)); bucket[i] != 0;
       i = glecma_hash_index_next(d->buckets, i)) {
    uint32_t e = bucket[i] - 1u;
    if (e < d->used && (info[e] & GLECMA_INFO_DELETED) == 0 && d->entries[2u * e] == key) {
      return e;
    }
  }
  return -1;
}

void glecma_dict_append(GLECMA_Agent * agent, GLECMA_Value dict, GLECMA_Value key, GLECMA_Value value, uint32_t info) {
  GLECMA_Dictionary * d = glecma_cell_of(dict);
  uint32_t e = d->used;
  glecma_store(agent, d, &d->entries[2u * e], key);
  glecma_store(agent, d, &d->entries[2u * e + 1u], value);
  glecma_dict_info(d)[e] = info & ~(uint32_t)GLECMA_INFO_DELETED;
  d->used = e + 1u;
  d->live++;
  if (d->epoch != agent->hash_epoch) {
    return; // the next lookup builds the index, this entry included
  }
  // Stale buckets (of entries deleted from the end) count as filled; at three
  // quarters the index is built again from the live entries alone.
  if ((uint64_t)d->filled + 1u > (uint64_t)d->buckets * 3u / 4u) {
    rebuild(agent, d);
  } else {
    put(d, e, glecma_key_hash(agent, key));
  }
}

bool glecma_dict_make_room(GLECMA_Agent * agent, GLECMA_Value dict) {
  GLECMA_Dictionary * d = glecma_cell_of(dict);
  if (d->used < d->capacity) {
    return true;
  }
  if (d->live == d->used) {
    return false;
  }
  // Compact in place: the live entries move down in order through the store
  // entry, and the vacated tail is cleared before `used` falls.
  uint32_t * info = glecma_dict_info(d);
  uint32_t j = 0;
  for (uint32_t i = 0; i < d->used; i++) {
    if (info[i] & GLECMA_INFO_DELETED) {
      continue;
    }
    if (i != j) {
      glecma_store(agent, d, &d->entries[2u * j], d->entries[2u * i]);
      glecma_store(agent, d, &d->entries[2u * j + 1u], d->entries[2u * i + 1u]);
      info[j] = info[i];
    }
    j++;
  }
  (void)grheap_clear_range(agent->heap, d, &d->entries[2u * j], (size_t)(d->used - j) * 2u * sizeof(GLECMA_Value));
  memset(&info[j], 0, (size_t)(d->used - j) * sizeof(uint32_t));
  d->used = j;
  rebuild(agent, d);
  return true;
}

void glecma_dict_delete(GLECMA_Agent * agent, GLECMA_Value dict, uint32_t e) {
  GLECMA_Dictionary * d = glecma_cell_of(dict);
  uint32_t * info = glecma_dict_info(d);
  // The entry's words leave the traced set through a store: cleared first.
  (void)grheap_clear_range(agent->heap, d, &d->entries[2u * e], 2u * sizeof(GLECMA_Value));
  info[e] |= GLECMA_INFO_DELETED;
  d->live--;
  // Entries deleted from the end are given back: their words are already
  // cleared, so lowering the count drops nothing from the traced set.
  while (d->used > 0 && (info[d->used - 1u] & GLECMA_INFO_DELETED) != 0) {
    info[d->used - 1u] = 0;
    d->used--;
  }
}

GLECMA_Result glecma_dict_grow(GLECMA_Agent * agent, GLECMA_Handle dict, GLECMA_Handle * out, GLECMA_Failure * failure) {
  const GLECMA_Dictionary * old = glecma_cell_of(glecma_hv(agent, dict));
  uint64_t want = (uint64_t)old->live * 2u;
  want = want < 8u ? 8u : want;
  if (want > DICT_MAX) {
    want = DICT_MAX;
  }
  if (want <= old->live) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "A dictionary cannot hold more entries", NULL, NULL, 0, NULL);
    return GLECMA_ERR_OOM;
  }
  GLECMA_Result r = glecma_dict_new(agent, (uint32_t)want, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value from = glecma_hv(agent, dict);
  GLECMA_Value to = glecma_hv(agent, *out);
  GLECMA_Dictionary * f = glecma_cell_of(from);
  const uint32_t * info = glecma_dict_info(f);
  for (uint32_t e = 0; e < f->used; e++) {
    if ((info[e] & GLECMA_INFO_DELETED) == 0) {
      glecma_dict_append(agent, to, f->entries[2u * e], f->entries[2u * e + 1u], info[e]);
    }
  }
  return GLECMA_OK;
}
