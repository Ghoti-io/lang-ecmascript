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
 * The engine's allocation entry and the slot array: a heap object of a
 * registered type holding a length and that many value words, every one
 * traced with this engine's codec.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/charge.h>
#include <ghoti.io/runtime-heap/heap.h>

#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint64_t length;      ///< Plain data: the number of words.
  GLECMA_Value words[]; ///< Traced, every one.
} SlotArray;

static void slots_trace(GRHEAP_Tracer * tracer, void * payload) {
  SlotArray * array = payload;
  for (uint64_t i = 0; i < array->length; i++) {
    grheap_trace_word(tracer, &array->words[i]);
  }
}

// The payload holds a length and value words and no host pointer, so an image
// needs nothing named: the hooks write and read nothing.
static GRHEAP_Result slots_snapshot(GRCORE_Context * context, void * payload,
    GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result slots_restore(GRCORE_Context * context, void * payload,
    GRHEAP_ImageReader * reader, void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type slots_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript slots",
    sizeof(SlotArray), slots_trace, NULL, NULL, slots_snapshot, slots_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_slots_type(void) {
  return &slots_type;
}

GLECMA_Result glecma_alloc(GLECMA_Agent * agent, const GRHEAP_Type * type, size_t bytes,
    void ** out_cell, GLECMA_Failure * failure) {
  return glecma_alloc_with(agent, type, bytes, agent->alloc_lifetime, out_cell, failure);
}

// The refusal an armed fault stands for. The budget's is made as the heap's
// would be: a probe allocation of the context's own allocator asks for more
// than the whole budget and its reserve, which it refuses and counts, so that
// what the caller sees is the real accounting (the refusal count has risen)
// and the real mapping to a limit. A budget cannot be set while a run is
// running, so with no budget there the fault has nothing to refuse by: that is
// a mistake of the test's, and says so, or its sweep would test nothing.
GLECMA_Result glecma_alloc_fault_refuse(GLECMA_Agent * agent, GLECMA_FaultKind kind, GLECMA_Failure * failure) {
  if (kind == GLECMA_FAULT_OOM) {
    return glecma_agent_heap_result(agent, GRHEAP_ERR_OOM, failure);
  }
  GRCORE_Context * context = agent->context;
  uint64_t limit = grcore_context_memory_limit(context);
  if (limit == GRCORE_UNLIMITED &&
      grcore_context_set_memory_bytes(context, grcore_context_memory_in_use(context)) != GRCORE_OK) {
    glecma_failure_set(failure, GLECMA_ERR_INTERNAL,
        "A budget fault was armed for a run that has no memory budget", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INTERNAL;
  }
  uint64_t refusals = grcore_context_memory_refusals(context);
  uint64_t past = grcore_context_memory_limit(context) + grcore_context_memory_reserve(context) + 1u;
  uint64_t held = 0;
  if (past > SIZE_MAX) {
    // Where size_t is 32 bits no one request is larger than a budget of 4 GiB
    // or more, so the room left in the budget is taken first, as bytes held
    // elsewhere, and the probe asks for more than the reserve.
    uint64_t in_use = grcore_context_memory_in_use(context);
    uint64_t room = grcore_context_memory_limit(context);
    room = room > in_use ? room - in_use : 0;
    if (grcore_context_charge_external(context, room) == GRCORE_OK) {
      held = room;
    }
    past = grcore_context_memory_reserve(context) + 1u;
  }
  void * probe = gcu_allocator_malloc(agent->allocator, past < SIZE_MAX ? (size_t)past : SIZE_MAX);
  if (limit == GRCORE_UNLIMITED) {
    (void)grcore_context_set_memory_bytes(context, limit);
  }
  if (probe != NULL) {
    gcu_allocator_free(agent->allocator, probe);
  }
  if (held != 0) {
    (void)grcore_context_release_external(context, held);
  }
  return glecma_agent_alloc_failed(context, refusals, failure);
}

GLECMA_Result glecma_agent_set_alloc_fault(GLECMA_Agent * agent, GLECMA_FaultKind kind, uint64_t nth) {
  if (agent == NULL || (kind != GLECMA_FAULT_NONE && kind != GLECMA_FAULT_OOM && kind != GLECMA_FAULT_BUDGET)) {
    return GLECMA_ERR_INVALID;
  }
  agent->fault.kind = kind;
  agent->fault.countdown = kind == GLECMA_FAULT_NONE ? 0 : nth;
  if (kind != GLECMA_FAULT_NONE) {
    agent->fault.hit_block = false;
  }
  return GLECMA_OK;
}

bool glecma_agent_alloc_fault_hit_block(const GLECMA_Agent * agent) {
  return agent != NULL && agent->fault.hit_block;
}

GLECMA_FaultKind glecma_alloc_fault_take(GLECMA_Agent * agent) {
  if (agent->fault.countdown == 0 || --agent->fault.countdown != 0) {
    return GLECMA_FAULT_NONE;
  }
  return (GLECMA_FaultKind)agent->fault.kind;
}

GLECMA_Result glecma_alloc_with(GLECMA_Agent * agent, const GRHEAP_Type * type, size_t bytes,
    GRHEAP_Lifetime lifetime, void ** out_cell, GLECMA_Failure * failure) {
  GLECMA_FaultKind fault = glecma_alloc_fault_take(agent);
  if (fault != GLECMA_FAULT_NONE) {
    return glecma_alloc_fault_refuse(agent, fault, failure);
  }
  void * cell = NULL;
  GRHEAP_Result r = grheap_alloc_with(agent->heap, type, bytes, lifetime, &cell);
  GLECMA_Result result = glecma_agent_heap_result(agent, r, failure);
  if (result == GLECMA_OK) {
    *out_cell = cell;
  }
  return result;
}

// Takes back the handle just made at the top of the top scope, so that a
// refusal after it leaves the scope as it was.
static void drop_last_handle(GLECMA_Agent * agent) {
  GLECMA_Scope * scope = &agent->scopes[agent->depth - 1];
  scope->count--;
  agent->slot_top--;
}

static SlotArray * array_of(const GLECMA_Agent * agent, GLECMA_Handle handle) {
  GLECMA_Value v;
  if (glecma_handle_get(agent, handle, &v) != GLECMA_OK || !glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  if (glecma_type_of(agent, cell) != &slots_type) {
    return NULL;
  }
  return cell;
}

// Allocates an array of `length` words, every one undefined, and points the
// handle made for it at it. The handle is made first, so that once the array
// exists nothing can fail.
static GLECMA_Result new_array(GLECMA_Agent * agent, uint32_t length, GRHEAP_Lifetime lifetime,
    GLECMA_Handle * out_handle, SlotArray ** out_array, GLECMA_Failure * failure) {
  if (length > GLECMA_SLOTS_MAX) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A slot array longer than the most it holds", NULL,
        NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Handle handle;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc_with(agent, &slots_type, offsetof(SlotArray, words) + (size_t)length * sizeof(GLECMA_Value),
      lifetime, &cell, failure);
  if (r != GLECMA_OK) {
    drop_last_handle(agent);
    return r;
  }
  SlotArray * array = cell;
  array->length = length;
  for (uint32_t i = 0; i < length; i++) {
    glecma_store(agent, array, &array->words[i], GLECMA_UNDEFINED);
  }
  (void)glecma_handle_set(agent, handle, glecma_value_from_cell(GLECMA_TAG_OBJECT, array));
  *out_handle = handle;
  *out_array = array;
  return GLECMA_OK;
}

GLECMA_Result glecma_slots_new(GLECMA_Agent * agent, uint32_t length, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  return glecma_slots_new_with(agent, length, GRHEAP_LIFETIME_DEFAULT, out_handle, failure);
}

GLECMA_Result glecma_slots_new_with(GLECMA_Agent * agent, uint32_t length, GRHEAP_Lifetime lifetime,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A NULL agent or output", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  SlotArray * array = NULL;
  return new_array(agent, length, lifetime, out_handle, &array, failure);
}

GLECMA_Result glecma_slots_length(const GLECMA_Agent * agent, GLECMA_Handle handle,
    uint32_t * out_length) {
  SlotArray * array = array_of(agent, handle);
  if (array == NULL || out_length == NULL) {
    return GLECMA_ERR_INVALID;
  }
  *out_length = (uint32_t)array->length;
  return GLECMA_OK;
}

GLECMA_Result glecma_slots_get(const GLECMA_Agent * agent, GLECMA_Handle handle, uint32_t index,
    GLECMA_Value * out_value) {
  SlotArray * array = array_of(agent, handle);
  if (array == NULL || out_value == NULL || index >= array->length) {
    return GLECMA_ERR_INVALID;
  }
  *out_value = array->words[index];
  return GLECMA_OK;
}

GLECMA_Result glecma_slots_set(GLECMA_Agent * agent, GLECMA_Handle handle, uint32_t index,
    GLECMA_Value value) {
  SlotArray * array = array_of(agent, handle);
  if (array == NULL || index >= array->length) {
    return GLECMA_ERR_INVALID;
  }
  glecma_store(agent, array, &array->words[index], value);
  return GLECMA_OK;
}

GLECMA_Result glecma_slots_resize(GLECMA_Agent * agent, GLECMA_Handle handle, uint32_t length,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL || array_of(agent, handle) == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A NULL agent or output, or a handle that is not a slot array",
        NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  SlotArray * grown = NULL;
  GLECMA_Result r = new_array(agent, length, GRHEAP_LIFETIME_DEFAULT, out_handle, &grown, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  // The allocation was a GC point: the old array may have moved, so it is
  // found again through its handle, never through a pointer taken before.
  SlotArray * old = array_of(agent, handle);
  uint64_t n = old->length < length ? old->length : length;
  for (uint64_t i = 0; i < n; i++) {
    glecma_store(agent, grown, &grown->words[i], old->words[i]);
  }
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

void * glecma_slots_cell(const GLECMA_Agent * agent, GLECMA_Value value) {
  if (agent == NULL || !glecma_value_is_object(value)) {
    return NULL;
  }
  void * cell = glecma_value_cell(value);
  return glecma_type_of(agent, cell) == &slots_type ? cell : NULL;
}

GLECMA_Value * glecma_slots_value_words(GLECMA_Value value, uint32_t * out_length) {
  SlotArray * array = glecma_value_cell(value);
  if (out_length != NULL) {
    *out_length = (uint32_t)array->length;
  }
  return array->words;
}
