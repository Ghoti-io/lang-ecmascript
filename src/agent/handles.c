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
 * Handle scopes: the per-agent scope stack and the handles in it, the only
 * way engine C code keeps a value across a GC point.
 *
 * A handle is a scope serial and an index in that scope. The serial is checked
 * on every use, in every build, against the scopes that are open: a scope's
 * serial comes from one process-wide sequence that never repeats, so a handle
 * whose scope has closed, or that another agent made, names no open scope and
 * is refused without being read. Scopes open in serial order, so the open
 * ones are sorted by serial and a handle's scope is found by a binary search
 * (the top scope, the usual case, first).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "core/core_internal.h"

#include <ghoti.io/cutil/atomic.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-heap/store.h>

#include <string.h>

/** @brief Serials an agent takes from the process-wide sequence at a time. */
#define SERIAL_BLOCK UINT64_C(4096)

// The next block of the process-wide sequence. Block zero is never handed
// out, so serial zero (and with it handle zero) is never made.
static GCU_Atomic_Size next_block = {1};

// The last block that can be handed out: its serials must fit a handle, and
// the block number must fit the counter (on a 32-bit target, size_t is the
// narrower bound).
static size_t last_block(void) {
  uint64_t by_serial = (GLECMA_HANDLE_SERIAL_MAX + 1u) / SERIAL_BLOCK - 1u;
  return by_serial < (uint64_t)SIZE_MAX ? (size_t)by_serial : SIZE_MAX - 1u;
}

// Takes the next block, or reports the sequence spent; never wraps.
static bool draw_block(GLECMA_Agent * agent) {
  size_t block = gcu_atomic_size_load(&next_block);
  size_t last = last_block();
  for (;;) {
    if (block > last) {
      return false;
    }
    if (gcu_atomic_size_compare_exchange(&next_block, &block, block + 1u)) {
      break;
    }
  }
  agent->serial_next = (uint64_t)block * SERIAL_BLOCK;
  agent->serial_limit = agent->serial_next + SERIAL_BLOCK;
  return true;
}

static GLECMA_Handle make_handle(uint64_t serial, uint32_t index) {
  return (serial << GLECMA_HANDLE_INDEX_BITS) | (uint64_t)index;
}

static GLECMA_Result limit(GLECMA_Failure * failure, const char * name, const char * message) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT, message, NULL, name, 0, NULL);
  return GLECMA_ERR_LIMIT;
}

static GLECMA_Result invalid(GLECMA_Failure * failure, const char * message) {
  glecma_failure_set(failure, GLECMA_ERR_INVALID, message, NULL, NULL, 0, NULL);
  return GLECMA_ERR_INVALID;
}

GLECMA_THREAD_LOCAL const GLECMA_Agent * glecma_running_agent;

/* A cap of the handles, as the agent was given it: a handle fault puts zero in the option's place while it is armed. */
static uint64_t cap_of(const GLECMA_Agent * agent, GLECMA_Option option) {
  return agent->fault.handles == 0 ? agent->options[option]
      : option == GLECMA_OPTION_HANDLES ? agent->fault.handles_cap
                                        : agent->fault.scopes_cap;
}

void glecma_agent_set_handle_fault(GLECMA_Agent * agent, GLECMA_FaultKind kind, uint64_t nth) {
  if (agent->fault.handles != 0) {
    agent->options[GLECMA_OPTION_HANDLES] = agent->fault.handles_cap;
    agent->options[GLECMA_OPTION_HANDLE_SCOPE_DEPTH] = agent->fault.scopes_cap;
  }
  agent->fault.handles = kind == GLECMA_FAULT_NONE ? 0 : nth;
  agent->fault.handles_kind = kind;
  if (agent->fault.handles != 0) {
    // Every handle and scope then meets its cap, so an unarmed agent pays nothing for the instrument.
    agent->fault.handles_cap = agent->options[GLECMA_OPTION_HANDLES];
    agent->fault.scopes_cap = agent->options[GLECMA_OPTION_HANDLE_SCOPE_DEPTH];
    agent->options[GLECMA_OPTION_HANDLES] = 0;
    agent->options[GLECMA_OPTION_HANDLE_SCOPE_DEPTH] = 0;
  }
}

/* A handle or a scope that met its cap, `have` being how many there are: the cap's refusal, an armed fault's, or none. */
static GLECMA_Result at_cap(GLECMA_Agent * agent, GLECMA_Option option, uint64_t have, GLECMA_Failure * failure) {
  if (have >= cap_of(agent, option)) {
    return option == GLECMA_OPTION_HANDLES
        ? limit(failure, "handles", "The handle scope holds as many handles as the cap")
        : limit(failure, "handle_scope_depth", "The handle scopes are nested as deep as the cap");
  }
  if (agent->fault.handles > 1) {
    agent->fault.handles--;
    return GLECMA_OK;
  }
  const GLECMA_FaultKind kind = (GLECMA_FaultKind)agent->fault.handles_kind;
  glecma_agent_set_handle_fault(agent, GLECMA_FAULT_NONE, 0);
  return glecma_alloc_fault_refuse(agent, kind, failure);
}

GLECMA_Result glecma_scope_open(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (!glecma_owner_ok(agent)) {
    return invalid(failure, "A NULL agent, or a thread that does not own it");
  }
  if ((uint64_t)agent->depth >= agent->options[GLECMA_OPTION_HANDLE_SCOPE_DEPTH]) {
    const GLECMA_Result r = at_cap(agent, GLECMA_OPTION_HANDLE_SCOPE_DEPTH, agent->depth, failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  if (agent->depth == agent->scope_capacity) {
    GLECMA_FaultKind fault = glecma_alloc_fault_take(agent);
    if (fault != GLECMA_FAULT_NONE) {
      return glecma_alloc_fault_refuse(agent, fault, failure);
    }
    uint32_t grown = agent->scope_capacity == 0 ? 16u : agent->scope_capacity * 2u;
    uint64_t refusals = grcore_context_memory_refusals(agent->context);
    GLECMA_Scope * scopes =
        gcu_allocator_realloc(agent->allocator, agent->scopes, (size_t)grown * sizeof(*scopes));
    if (scopes == NULL) {
      return glecma_agent_alloc_failed(agent->context, refusals, failure);
    }
    agent->scopes = scopes;
    agent->scope_capacity = grown;
  }
  if (agent->serial_next == agent->serial_limit && !draw_block(agent)) {
    return limit(failure, "handle_serials", "The process has opened every handle scope a serial can name");
  }
  GLECMA_Scope * scope = &agent->scopes[agent->depth];
  scope->serial = agent->serial_next++;
  scope->base = (uint32_t)agent->slot_top;
  scope->count = 0;
  agent->depth++;
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

GLECMA_Result glecma_scope_close(GLECMA_Agent * agent) {
  if (agent == NULL || agent->depth == 0) {
    return GLECMA_ERR_INVALID;
  }
  agent->depth--;
  agent->slot_top = agent->scopes[agent->depth].base;
  return GLECMA_OK;
}

uint32_t glecma_scope_depth(const GLECMA_Agent * agent) {
  return agent == NULL ? 0 : agent->depth;
}

// The open scope a handle names, or NULL, when it is not the top one: the open
// scopes' serials rise from the bottom of the stack to the top, so a search of
// the others finds it.
static const GLECMA_Scope * scope_below(const GLECMA_Agent * agent, uint64_t serial) {
  uint32_t lo = 0;
  uint32_t hi = agent->depth - 1;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2u;
    if (agent->scopes[mid].serial < serial) {
      lo = mid + 1u;
    } else {
      hi = mid;
    }
  }
  return agent->scopes[lo].serial == serial ? &agent->scopes[lo] : NULL;
}

// The open scope a handle names, or NULL. Every use of a handle comes here, and
// nearly all of them name the top scope, so that case is read in place.
static inline const GLECMA_Scope * scope_of(const GLECMA_Agent * agent, GLECMA_Handle handle) {
  if (agent == NULL || handle == GLECMA_NO_HANDLE || agent->depth == 0) {
    return NULL;
  }
  const uint64_t serial = handle >> GLECMA_HANDLE_INDEX_BITS;
  const uint32_t index = (uint32_t)(handle & ((UINT64_C(1) << GLECMA_HANDLE_INDEX_BITS) - 1u));
  const GLECMA_Scope * found = &agent->scopes[agent->depth - 1];
  if (__builtin_expect(found->serial != serial, 0)) {
    found = scope_below(agent, serial);
  }
  return found != NULL && index < found->count ? found : NULL;
}

static size_t slot_of(const GLECMA_Scope * scope, GLECMA_Handle handle) {
  return (size_t)scope->base + (size_t)(handle & ((UINT64_C(1) << GLECMA_HANDLE_INDEX_BITS) - 1u));
}

GLECMA_Result glecma_handle_new(GLECMA_Agent * agent, GLECMA_Value value,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (!glecma_owner_ok(agent) || out_handle == NULL) {
    return invalid(failure, "A NULL agent or output, or a thread that does not own the agent");
  }
  if (agent->depth == 0) {
    return invalid(failure, "No handle scope is open");
  }
  GLECMA_Scope * scope = &agent->scopes[agent->depth - 1];
  if ((uint64_t)scope->count >= agent->options[GLECMA_OPTION_HANDLES]) {
    const GLECMA_Result r = at_cap(agent, GLECMA_OPTION_HANDLES, scope->count, failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  if (agent->slot_top == agent->slot_capacity) {
    GLECMA_FaultKind fault = glecma_alloc_fault_take(agent);
    if (fault != GLECMA_FAULT_NONE) {
      return glecma_alloc_fault_refuse(agent, fault, failure);
    }
    size_t grown = agent->slot_capacity == 0 ? 64u : agent->slot_capacity * 2u;
    uint64_t refusals = grcore_context_memory_refusals(agent->context);
    GLECMA_Value * slots = gcu_allocator_realloc(agent->allocator, agent->slots, grown * sizeof(*slots));
    if (slots == NULL) {
      return glecma_agent_alloc_failed(agent->context, refusals, failure);
    }
    agent->slots = slots;
    agent->slot_capacity = grown;
  }
  // A handle slot is a root, not a slot of a heap object: the store names no
  // holder.
  agent->slots[agent->slot_top] = GLECMA_UNDEFINED;
  grheap_store_root_word(agent->heap, &agent->slots[agent->slot_top], value);
  agent->slot_top++;
  *out_handle = make_handle(scope->serial, scope->count);
  scope->count++;
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

GLECMA_Result glecma_handle_get(const GLECMA_Agent * agent, GLECMA_Handle handle,
    GLECMA_Value * out_value) {
  if (out_value == NULL) {
    return GLECMA_ERR_INVALID;
  }
  const GLECMA_Scope * scope = scope_of(agent, handle);
  if (scope == NULL) {
    return GLECMA_ERR_INVALID;
  }
  *out_value = agent->slots[slot_of(scope, handle)];
  return GLECMA_OK;
}

GLECMA_Result glecma_handle_set(GLECMA_Agent * agent, GLECMA_Handle handle, GLECMA_Value value) {
  const GLECMA_Scope * scope = scope_of(agent, handle);
  if (scope == NULL || !glecma_owner_ok(agent)) {
    return GLECMA_ERR_INVALID;
  }
  grheap_store_root_word(agent->heap, &agent->slots[slot_of(scope, handle)], value);
  return GLECMA_OK;
}

GLECMA_Result glecma_scope_close_escape(GLECMA_Agent * agent, GLECMA_Handle handle,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL) {
    return invalid(failure, "A NULL agent or output");
  }
  if (agent->depth < 2) {
    return invalid(failure, "The top scope has no parent to return a value to");
  }
  const GLECMA_Scope * scope = scope_of(agent, handle);
  GLECMA_Scope * top = &agent->scopes[agent->depth - 1];
  if (scope != top) {
    return invalid(failure, "The handle is not one of the top scope's");
  }
  GLECMA_Scope * parent = &agent->scopes[agent->depth - 2];
  if ((uint64_t)parent->count >= cap_of(agent, GLECMA_OPTION_HANDLES)) {
    return limit(failure, "handles", "The parent scope holds as many handles as the cap");
  }
  GLECMA_Value value = agent->slots[slot_of(top, handle)];
  // The parent's handles end where the top scope's begin, so the escaped one
  // takes the top scope's first slot, which needs no allocation.
  agent->slot_top = top->base;
  agent->depth--;
  (void)grheap_store_word(agent->heap, NULL, &agent->slots[agent->slot_top], value);
  agent->slot_top++;
  *out_handle = make_handle(parent->serial, parent->count);
  parent->count++;
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

void glecma_agent_handles_release(GLECMA_Agent * agent) {
  gcu_allocator_free(agent->allocator, agent->scopes);
  gcu_allocator_free(agent->allocator, agent->slots);
  agent->scopes = NULL;
  agent->slots = NULL;
  agent->depth = 0;
  agent->slot_top = 0;
}

void glecma_handle_drop_last(GLECMA_Agent * agent) {
  GLECMA_Scope * scope = &agent->scopes[agent->depth - 1];
  scope->count--;
  agent->slot_top--;
}
