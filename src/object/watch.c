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
 * Watches (object/object.h, "Watches"): set and clear for each kind, the
 * agent's table of them, and the watch hook's one call site helper.
 *
 * The table is a slot array in the agent record, three words a row: the
 * object, the key and the kind (a Number). It holds the object by a traced
 * reference, so the collector moves the row's word with the object; nothing
 * names a watch by an address. A row is there only while its property
 * carries the bit, so a set of a watch not set appends without looking; a
 * clear, and the deletion of a watched property, find the row by a scan of
 * at most the `watches` option's rows (bench/watches.c measures it). The
 * bits on the property's shape are what an access reads, so the table costs
 * an access nothing.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "key/key_internal.h"
#include "object/object_internal.h"

#include <ghoti.io/runtime-heap/heap.h>

#include <stdint.h>

#define ROW 3u
#define FIRST_ROWS 4u

static GLECMA_Value * rows_of(const GLECMA_AgentRecord * record, uint32_t * out_capacity) {
  uint32_t words = 0;
  GLECMA_Value * w = glecma_slots_value_words(record->watches, &words);
  *out_capacity = words / ROW;
  return w;
}

// The row of (object, key, access), or -1.
static int64_t row_find(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, uint32_t access) {
  const GLECMA_AgentRecord * record = glecma_agent_record(agent);
  if (record == NULL || record->watches_used == 0) {
    return -1;
  }
  uint32_t capacity = 0;
  const GLECMA_Value * w = rows_of(record, &capacity);
  GLECMA_Value kind = glecma_number_from_int32((int32_t)access);
  for (uint64_t i = 0; i < record->watches_used; i++) {
    if (w[i * ROW] == object && w[i * ROW + 1u] == key && w[i * ROW + 2u] == kind) {
      return (int64_t)i;
    }
  }
  return -1;
}

// The last row moves into row `i`, and the last row is cleared.
static void row_remove(GLECMA_Agent * agent, uint64_t i) {
  GLECMA_AgentRecord * record = glecma_agent_record(agent);
  uint32_t capacity = 0;
  GLECMA_Value * w = rows_of(record, &capacity);
  void * holder = glecma_cell_of(record->watches);
  uint64_t last = record->watches_used - 1u;
  for (unsigned j = 0; j < ROW; j++) {
    glecma_store(agent, holder, &w[i * ROW + j], w[last * ROW + j]);
  }
  for (unsigned j = 0; j < ROW; j++) {
    glecma_store(agent, holder, &w[last * ROW + j], GLECMA_UNDEFINED);
  }
  record->watches_used = last;
}

// Room for one more row. A GC point.
static GLECMA_Result row_room(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  GLECMA_AgentRecord * record = glecma_agent_record(agent);
  uint32_t capacity = 0;
  if (glecma_value_is_object(record->watches)) {
    (void)rows_of(record, &capacity);
  }
  if (record->watches_used < capacity) {
    return GLECMA_OK;
  }
  uint64_t want = capacity == 0 ? FIRST_ROWS : (uint64_t)capacity * 2u;
  uint64_t cap = agent->options[GLECMA_OPTION_WATCHES];
  if (want > cap) {
    want = cap;
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle old, table = GLECMA_NO_HANDLE;
  r = glecma_handle_new(agent, record->watches, &old, failure);
  if (r == GLECMA_OK) {
    r = capacity == 0 ? glecma_slots_new_with(agent, (uint32_t)(want * ROW), GRHEAP_LIFETIME_LONG, &table, failure)
                      : glecma_slots_resize(agent, old, (uint32_t)(want * ROW), &table, failure);
  }
  if (r == GLECMA_OK) {
    record = glecma_agent_record(agent); // found again after the GC point
    glecma_store(agent, record, &record->watches, glecma_hv(agent, table));
  }
  (void)glecma_scope_close(agent);
  return r;
}

static GLECMA_Result begin(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, uint32_t access,
    const bool * out, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out == NULL || (access != GLECMA_WATCH_WRITE && access != GLECMA_WATCH_READ)) {
    return glecma_object_invalid(failure, "A NULL agent or output, or a kind that is not one watch bit");
  }
  GLECMA_Value o = GLECMA_UNDEFINED, k = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, object, &o) != GLECMA_OK || !glecma_value_is_ordinary_object(agent, o)) {
    return glecma_object_invalid(failure, "The handle does not hold an ordinary object");
  }
  if (glecma_handle_get(agent, key, &k) != GLECMA_OK || !glecma_object_is_key(agent, k)) {
    return glecma_object_invalid(failure, "The handle does not hold a property key");
  }
  return glecma_agent_record_ensure(agent, failure);
}

GLECMA_Result glecma_watch_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, uint32_t access,
    bool * out_found, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, object, key, access, out_found, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value scratch = GLECMA_UNDEFINED;
  GLECMA_OwnPeek p = glecma_object_peek(agent, glecma_hv(agent, object), glecma_hv(agent, key), &scratch);
  *out_found = p.found;
  if (!p.found) {
    return glecma_object_ok(failure);
  }
  // A row is there only while the property carries the bit (clear and a
  // delete remove both), so an unset bit needs no scan.
  bool listed = (p.watch & access) != 0 &&
                row_find(agent, glecma_hv(agent, object), glecma_hv(agent, key), access) >= 0;
  if (!listed) {
    if (glecma_agent_record(agent)->watches_used + 1u > agent->options[GLECMA_OPTION_WATCHES]) {
      glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The agent would have more watches than the watches cap", NULL,
          "watches", 0, NULL);
      return GLECMA_ERR_LIMIT;
    }
    r = row_room(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  if ((p.watch & access) == 0) {
    bool found = false;
    r = glecma_object_set_watch_bits(agent, object, key, p.watch | access, &found, failure);
    if (r != GLECMA_OK) {
      return r; // the room made stays, unused: nothing that can be seen
    }
  }
  if (!listed) {
    GLECMA_AgentRecord * record = glecma_agent_record(agent);
    uint32_t capacity = 0;
    GLECMA_Value * w = rows_of(record, &capacity);
    void * holder = glecma_cell_of(record->watches);
    uint64_t i = record->watches_used;
    glecma_store(agent, holder, &w[i * ROW], glecma_hv(agent, object));
    glecma_store(agent, holder, &w[i * ROW + 1u], glecma_hv(agent, key));
    glecma_store(agent, holder, &w[i * ROW + 2u], glecma_number_from_int32((int32_t)access));
    record->watches_used = i + 1u;
  }
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_watch_clear(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, uint32_t access,
    bool * out_cleared, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, object, key, access, out_cleared, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  *out_cleared = false;
  if (row_find(agent, glecma_hv(agent, object), glecma_hv(agent, key), access) < 0) {
    return glecma_object_ok(failure);
  }
  GLECMA_Value scratch = GLECMA_UNDEFINED;
  GLECMA_OwnPeek p = glecma_object_peek(agent, glecma_hv(agent, object), glecma_hv(agent, key), &scratch);
  if (p.found && (p.watch & access) != 0) {
    bool found = false;
    r = glecma_object_set_watch_bits(agent, object, key, p.watch & ~access, &found, failure);
    if (r != GLECMA_OK) {
      return r; // the watch stays set
    }
  }
  // Found again: the collector may have run, and moves words, not rows.
  int64_t i = row_find(agent, glecma_hv(agent, object), glecma_hv(agent, key), access);
  row_remove(agent, (uint64_t)i);
  *out_cleared = true;
  return glecma_object_ok(failure);
}

uint64_t glecma_watch_count(const GLECMA_Agent * agent) {
  const GLECMA_AgentRecord * record = agent == NULL ? NULL : glecma_agent_record(agent);
  return record == NULL ? 0u : record->watches_used;
}

void glecma_watch_forget(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key) {
  static const uint32_t kinds[2] = {GLECMA_WATCH_WRITE, GLECMA_WATCH_READ};
  for (unsigned j = 0; j < 2u; j++) {
    int64_t i = row_find(agent, object, key, kinds[j]);
    if (i >= 0) {
      row_remove(agent, (uint64_t)i);
    }
  }
}

void glecma_watch_notify(GLECMA_Agent * agent, uint32_t access, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value before, GLECMA_Value after) {
  if (agent->hooks.watch == NULL) {
    return;
  }
  GLECMA_WatchAccess a = {access, 0u, object, key, before, after};
  agent->hooks.watch(agent->hooks.watch_user, agent, &a);
}
