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

#include "interp/coroutine.h"

#include "agent/agent_internal.h"
#include "unit/frame.h"
#include "value/value.h"

#include <string.h>

/* Whether word `i` of a saved frame of `unit` holds a value: the header's layout (unit/frame.h), then the unit's slot
 * types, as the guest stack's frames are read (engine/engine.c). */
static bool word_is_value(const GLECMA_Unit * unit, uint32_t i) {
  if (i < GLECMA_FRAME_OPERATION) {
    return true;
  }
  if (i < GLECMA_FRAME_HEADER_SLOTS) {
    return false;
  }
  uint32_t slot = i - GLECMA_FRAME_HEADER_SLOTS;
  return slot < unit->slot_count && unit->slot_types[slot] == GLECMA_SLOT_VALUE;
}

static void coroutine_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Coroutine * c = payload;
  grheap_trace_word(tracer, &c->owner);
  if (c->unit == NULL) {
    return;
  }
  for (uint32_t i = 0; i < c->count; i++) {
    if (word_is_value(c->unit, i)) {
      grheap_trace_word(tracer, &glecma_coroutine_words(c)[i]);
    }
  }
}

static void coroutine_destroy(void * payload) {
  GLECMA_Coroutine * c = payload;
  glecma_unit_release(c->unit);
  c->unit = NULL;
}

/* A heap image holds no code, and a suspended frame is a place in one: an image of a heap that holds an unfinished
 * computation is refused, naming this type. A finished one holds no unit and is in the image as it is. */
static GRHEAP_Result coroutine_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)writer;
  const GLECMA_Coroutine * c = payload;
  return c->unit == NULL ? GRHEAP_OK : GRHEAP_ERR_INVALID;
}

static GRHEAP_Result coroutine_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)reader;
  (void)user;
  GLECMA_Coroutine * c = payload;
  return c->unit == NULL ? GRHEAP_OK : GRHEAP_ERR_INVALID;
}

static const GRHEAP_Type coroutine_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript suspended frame",
    sizeof(GLECMA_Coroutine), coroutine_trace, coroutine_destroy, NULL, coroutine_snapshot, coroutine_restore,
    &glecma_value_codec);

const GRHEAP_Type * glecma_coroutine_heap_type(void) {
  return &coroutine_type;
}

GLECMA_Result glecma_coroutine_new(GLECMA_Agent * agent, GLECMA_Unit * unit, GLECMA_Handle owner,
    GLECMA_Handle * out_cell, GLECMA_Failure * failure) {
  GLECMA_Handle handle;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  uint32_t count = (uint32_t)GLECMA_FRAME_HEADER_SLOTS + unit->slot_count;
  void * cell = NULL;
  r = glecma_alloc(agent, &coroutine_type, sizeof(GLECMA_Coroutine) + (size_t)count * sizeof(uint64_t), &cell,
      failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Coroutine * c = cell;
  c->state = GLECMA_COROUTINE_RUNNING;
  c->flags = (unit->flags & (GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC)) |
      (unit->privileged != 0 ? GLECMA_COROUTINE_HELPER : 0u);
  c->count = count;
  c->reserved = 0;
  GLECMA_Value o = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, owner, &o);
  glecma_store(agent, c, &c->owner, o);
  c->unit = glecma_unit_retain(unit);
  // The raw words are zero as allocated; a value word is stored, as every value of a heap object is.
  for (uint32_t i = 0; i < count; i++) {
    if (word_is_value(unit, i)) {
      glecma_store(agent, c, &glecma_coroutine_words(c)[i], GLECMA_UNDEFINED);
    }
  }
  (void)glecma_handle_set(agent, handle, glecma_value_from_cell(GLECMA_TAG_OBJECT, c));
  *out_cell = handle;
  return GLECMA_OK;
}

GLECMA_Coroutine * glecma_coroutine_of(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return grheap_type_of(agent->heap, cell) == &coroutine_type ? cell : NULL;
}

void glecma_coroutine_save(GLECMA_Agent * agent, GLECMA_Coroutine * cell, const uint64_t * slots, uint32_t state) {
  for (uint32_t i = 0; i < cell->count; i++) {
    if (i == GLECMA_FRAME_UNIT) {
      continue; // the cell counts its own reference
    }
    if (word_is_value(cell->unit, i)) {
      glecma_store(agent, cell, &glecma_coroutine_words(cell)[i], (GLECMA_Value)slots[i]);
    } else {
      glecma_coroutine_words(cell)[i] = slots[i];
    }
  }
  cell->state = state;
}

void glecma_coroutine_finish(GRHEAP_Heap * heap, GLECMA_Coroutine * cell) {
  cell->state = GLECMA_COROUTINE_DONE;
  // The saved words are dead, and nothing traces them: none is left to be read, or carried into an image. A value word
  // is cleared through the store first, since it leaves the traced set here.
  if (cell->unit != NULL) {
    for (uint32_t i = 0; i < cell->count; i++) {
      if (word_is_value(cell->unit, i)) {
        (void)grheap_store_word(heap, cell, &glecma_coroutine_words(cell)[i], 0);
      }
    }
  }
  memset(glecma_coroutine_words(cell), 0, (size_t)cell->count * sizeof(glecma_coroutine_words(cell)[0]));
  glecma_unit_release(cell->unit);
  cell->unit = NULL;
}
