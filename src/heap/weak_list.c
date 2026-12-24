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
 * Lists that hold what is in them weakly (heap/weak_list.h).
 */

#include "heap/weak_list.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"

#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/weak.h>

#include <stddef.h>

_Static_assert(offsetof(GLECMA_WeakList, slots) == GLECMA_WEAK_LIST_SLOTS, "the slots' offset as published");

// The heap's report of the slots a collection cleared: each held a referent
// the count held. Plain C, with the heap busy: it reads the report and writes
// the list's plain header, nothing else.
static void weak_list_cleared(GRHEAP_Heap * heap, void * payload) {
  GLECMA_WeakList * list = payload;
  size_t cursor = 0, index = 0;
  while (grheap_weak_cleared_next(heap, payload, &cursor, &index)) {
    list->live--;
  }
}

const GRHEAP_WeakSpec glecma_weak_list_spec = {
    GRHEAP_WEAK_ARRAY, offsetof(GLECMA_WeakList, slots), 0, 0, true, weak_list_cleared};

GLECMA_Result glecma_weak_list_new(GLECMA_Agent * agent, const GRHEAP_Type * type, uint32_t capacity,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Handle h;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &h, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc_with(agent, type, offsetof(GLECMA_WeakList, slots) + (size_t)capacity * sizeof(uint64_t),
      GRHEAP_LIFETIME_LONG, &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_WeakList * list = cell;
  list->capacity = capacity;
  list->used = 0;
  list->live = 0;
  list->reserved = 0;
  (void)glecma_handle_set(agent, h, glecma_value_from_cell(GLECMA_TAG_OBJECT, list));
  *out = h;
  return GLECMA_OK;
}

GLECMA_Value glecma_weak_list_read(const GLECMA_Agent * agent, GLECMA_Value list, uint32_t i) {
  const GLECMA_WeakList * l = glecma_value_cell(list);
  return grheap_weak_read_word(agent->heap, l, &l->slots[i]);
}

uint32_t glecma_weak_list_live(const GLECMA_Agent * agent, GLECMA_Value list) {
  (void)agent;
  if (!glecma_value_is_object(list)) {
    return 0;
  }
  return ((const GLECMA_WeakList *)glecma_value_cell(list))->live;
}

void glecma_weak_list_append(GLECMA_Agent * agent, GLECMA_Value list, GLECMA_Value v) {
  GLECMA_WeakList * l = glecma_value_cell(list);
  (void)grheap_store_word(agent->heap, l, &l->slots[l->used], v);
  l->used++;
  l->live++;
}

void glecma_weak_list_copy(GLECMA_Agent * agent, GLECMA_Value from, GLECMA_Value to) {
  if (!glecma_value_is_object(from)) {
    return;
  }
  const GLECMA_WeakList * f = glecma_value_cell(from);
  for (uint32_t i = 0; i < f->used; i++) {
    GLECMA_Value v = glecma_weak_list_read(agent, from, i);
    if (v != 0) {
      glecma_weak_list_append(agent, to, v);
    }
  }
}
