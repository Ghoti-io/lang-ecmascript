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
 * Data blocks: their memory, references, payer, operation tables and the pressure they put on the collector. The rules
 * are in buffer/block.h.
 */

#include "buffer/block.h"
#include "buffer/element.h"

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/page.h>

#include <string.h>

/* Whether a host's table has a member: it is inside the size the host compiled, and set. */
#define OPS_HAVE(ops, member)                                                                                           \
  ((ops)->struct_size >= offsetof(GLECMA_DataBlockOps, member) + sizeof((ops)->member) && (ops)->member != NULL)

/* ---- External memory and the collector ------------------------------------------------------------------------------ */

// The bytes of the shared blocks the agent holds. Nobody's external charge has them: a region charges its cluster.
static uint64_t shared_bytes(const GLECMA_Agent * agent) {
  uint64_t bytes = 0;
  for (size_t i = 0; i < agent->shared.count; i++) {
    bytes += grcore_region_length(agent->shared.blocks[i]->region);
  }
  return bytes;
}

// The counter starts again when a collection ran. In a deterministic context only one that decides weak references
// counts: the others run when a budget or a torture mode asks, and the schedule must not follow them.
static void follow_collections(GLECMA_Agent * agent) {
  glecma_shared_blocks_sweep(agent);
  GRHEAP_Stats stats;
  if (grheap_stats(agent->heap, &stats) != GRHEAP_OK) {
    return;
  }
  uint64_t ran = grcore_context_deterministic(agent->context) ? stats.deciding_collections : stats.collections;
  if (ran != agent->external.collections) {
    agent->external.collections = ran;
    agent->external.since_gc = 0;
    agent->external.survived = grcore_context_memory_external(agent->context) + shared_bytes(agent);
  }
}

void glecma_external_pressure(GLECMA_Agent * agent, uint64_t bytes) {
  follow_collections(agent);
  uint64_t threshold = GLECMA_EXTERNAL_PRESSURE_BYTES;
  if (!grcore_context_deterministic(agent->context) && agent->external.survived > threshold) {
    threshold = agent->external.survived;
  }
  if (agent->external.since_gc <= threshold && bytes <= threshold - agent->external.since_gc) {
    return;
  }
  // It decides weak references: when it runs depends only on what the program allocated. A heap that is busy (an image
  // being restored) refuses it, and nothing is lost.
  if (grheap_collect(agent->heap) == GRHEAP_OK) {
    agent->external.pressed++;
    follow_collections(agent);
  }
}

void glecma_external_added(GLECMA_Agent * agent, uint64_t bytes) {
  follow_collections(agent);
  agent->external.since_gc += bytes;
}

GLECMA_ExternalStats glecma_external_stats(GLECMA_Agent * agent) {
  GLECMA_ExternalStats out = {0, 0, 0};
  if (agent != NULL) {
    follow_collections(agent);
    out.blocks_refused = agent->external.blocks_refused;
    out.since_gc = agent->external.since_gc;
    out.pressed = agent->external.pressed;
  }
  return out;
}

/* ---- The funnel ------------------------------------------------------------------------------------------------------ */

// What a block of `capacity` bytes costs its payer.
static size_t cost_of(size_t capacity) {
  return capacity + sizeof(GLECMA_DataBlock);
}

// Whether the budget has room for `bytes`, its reserve left out.
static bool budget_has(const GLECMA_Agent * agent, uint64_t bytes) {
  uint64_t limit = grcore_context_memory_limit(agent->context);
  uint64_t used = grcore_context_memory_in_use(agent->context);
  return limit == GRCORE_UNLIMITED || (used <= limit && bytes <= limit - used);
}

// The storage of a block, new (`old` NULL) or moved from `old`, with its cost charged to the context: one try. The bytes
// of a new one are zero; a moved one keeps its first `old_capacity`, and the rest is zero.
static uint8_t * try_storage(GLECMA_Agent * agent, const GRCORE_Allocator * memory, uint8_t * old, size_t old_capacity,
    size_t capacity, GLECMA_FaultKind fault) {
  uint64_t charge = old == NULL ? cost_of(capacity) : capacity - old_capacity;
  if (fault == GLECMA_FAULT_BUDGET || !budget_has(agent, charge) ||
      grcore_context_charge_external(agent->context, charge) != GRCORE_OK) {
    return NULL;
  }
  uint8_t * base = NULL;
  if (fault == GLECMA_FAULT_NONE) {
    base = old == NULL ? gcu_allocator_calloc(memory, 1, capacity) : gcu_allocator_realloc(memory, old, capacity);
  }
  if (base == NULL) {
    (void)grcore_context_release_external(agent->context, charge);
    return NULL;
  }
  if (old != NULL) {
    memset(base + old_capacity, 0, capacity - old_capacity);
  }
  glecma_external_added(agent, charge);
  return base;
}

// The one way to a block's bytes. `*io_capacity` is the capacity wanted and `least` the least that will do; it is given
// what was had. NULL is ::GLECMA_BLOCK_IMPOSSIBLE.
static uint8_t * storage(GLECMA_Agent * agent, const GRCORE_Allocator * memory, uint8_t * old, size_t old_capacity,
    size_t * io_capacity, size_t least) {
  // An armed fault refuses every try, or the second would hide it.
  GLECMA_FaultKind fault = glecma_alloc_fault_take(agent);
  if (fault != GLECMA_FAULT_NONE) {
    agent->fault.hit_block = true;
  }
  size_t wanted = *io_capacity;
  glecma_external_pressure(agent, old == NULL ? cost_of(wanted) : wanted - old_capacity);
  for (int pass = 0; pass < 2; pass++) {
    if (pass == 1) {
      // What was refused depends on the budget or the host, so this collection must not decide weak references.
      (void)grheap_reclaim(agent->heap);
    }
    uint8_t * base = try_storage(agent, memory, old, old_capacity, wanted, fault);
    if (base == NULL && least < wanted) {
      base = try_storage(agent, memory, old, old_capacity, least, fault);
      if (base != NULL) {
        *io_capacity = least;
      }
    }
    if (base != NULL) {
      return base;
    }
  }
  agent->external.blocks_refused++;
  return NULL;
}

static GLECMA_BlockAnswer check_length(const GLECMA_Agent * agent, uint64_t length, uint64_t max_length,
    GLECMA_Failure * failure) {
  uint64_t cap = agent->options[GLECMA_OPTION_BUFFER_BYTES];
  uint64_t most = max_length == GLECMA_BLOCK_FIXED || max_length < length ? length : max_length;
  if (most > cap) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The buffer is longer than the cap", NULL, "buffer_bytes", 0, NULL);
    return GLECMA_BLOCK_OVER_CAP;
  }
  return most >= GLECMA_BLOCK_IMPOSSIBLE_BYTES ? GLECMA_BLOCK_IMPOSSIBLE : GLECMA_BLOCK_DONE;
}

// The capacity a length needs: the pad after it, in whole granules when the block may be resized.
static size_t capacity_for(const GLECMA_Agent * agent, size_t length, uint64_t max_length) {
  size_t bytes = length + GLECMA_BLOCK_PAD;
  if (max_length == GLECMA_BLOCK_FIXED) {
    return bytes;
  }
  size_t granule = grcore_context_page_provider(agent->context)->page_size;
  return (bytes + granule - 1u) / granule * granule;
}

// A header with one reference and nothing in it: a small allocation, whose refusal is no block's.
static GLECMA_DataBlock * header_new(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  GRCORE_Group * group = grcore_context_group(agent->context);
  const GRCORE_Allocator * memory = grcore_group_base_allocator(group);
  // No budget is asked here (the block's charge has the header's bytes in it), so only the allocator's refusal exists.
  bool refused = agent->fault.kind == GLECMA_FAULT_OOM && glecma_alloc_fault_take(agent) != GLECMA_FAULT_NONE;
  GLECMA_DataBlock * block = refused ? NULL : gcu_allocator_calloc(memory, 1, sizeof(*block));
  if (block == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "The allocator returned NULL", NULL, NULL, 0, NULL);
    return NULL;
  }
  gcu_atomic_size_init(&block->refs, 1);
  block->memory = memory;
  block->group = group;
  return block;
}

static GLECMA_BlockAnswer make(GLECMA_Agent * agent, size_t length, size_t capacity, size_t least,
    GLECMA_DataBlock ** out_block, GLECMA_Failure * failure) {
  GLECMA_DataBlock * block = header_new(agent, failure);
  if (block == NULL) {
    return GLECMA_BLOCK_OOM;
  }
  block->base = storage(agent, block->memory, NULL, 0, &capacity, least);
  if (block->base == NULL) {
    gcu_allocator_free(block->memory, block);
    return GLECMA_BLOCK_IMPOSSIBLE;
  }
  block->length = length;
  block->capacity = capacity;
  block->payer = GLECMA_PAYER_CONTEXT;
  block->context = agent->context;
  block->charged = cost_of(capacity);
  *out_block = block;
  return GLECMA_BLOCK_DONE;
}

GLECMA_BlockAnswer glecma_block_new(GLECMA_Agent * agent, uint64_t length, uint64_t max_length,
    GLECMA_DataBlock ** out_block, GLECMA_Failure * failure) {
  GLECMA_BlockAnswer fits = check_length(agent, length, max_length, failure);
  if (fits != GLECMA_BLOCK_DONE) {
    return fits;
  }
  size_t capacity = capacity_for(agent, (size_t)length, max_length);
  return make(agent, (size_t)length, capacity, capacity, out_block, failure);
}

static bool host_storage_ok(const void * base, size_t length, size_t capacity) {
  return base != NULL && length <= capacity && capacity >= GLECMA_BLOCK_PAD;
}

GLECMA_BlockAnswer glecma_block_new_host(GLECMA_Agent * agent, const GLECMA_DataBlockOps * ops, void * user,
    void * base, size_t length, size_t capacity, GLECMA_DataBlock ** out_block, GLECMA_Failure * failure) {
  if (ops == NULL || ops->struct_size < sizeof(ops->struct_size) || !host_storage_ok(base, length, capacity)) {
    return GLECMA_BLOCK_REFUSED;
  }
  GLECMA_DataBlock * block = header_new(agent, failure);
  if (block == NULL) {
    return GLECMA_BLOCK_OOM;
  }
  block->ops = ops;
  block->user = user;
  block->base = base;
  block->length = length;
  block->capacity = capacity;
  block->payer = GLECMA_PAYER_HOST;
  *out_block = block;
  return GLECMA_BLOCK_DONE;
}

/* ---- Shared blocks ---------------------------------------------------------------------------------------------------- */

static GLECMA_BlockAnswer small_refusal(GLECMA_Result r) {
  return r == GLECMA_ERR_LIMIT ? GLECMA_BLOCK_LIMIT : GLECMA_BLOCK_OOM;
}

// Room in the table for one more block.
static GLECMA_BlockAnswer shared_room(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  if (agent->shared.count < agent->shared.capacity) {
    return GLECMA_BLOCK_DONE;
  }
  GLECMA_FaultKind fault = glecma_alloc_fault_take(agent);
  if (fault != GLECMA_FAULT_NONE) {
    return small_refusal(glecma_alloc_fault_refuse(agent, fault, failure));
  }
  size_t capacity = agent->shared.capacity == 0 ? 4u : agent->shared.capacity * 2u;
  uint64_t refusals = grcore_context_memory_refusals(agent->context);
  GLECMA_DataBlock ** grown =
      gcu_allocator_realloc(agent->allocator, agent->shared.blocks, capacity * sizeof(GLECMA_DataBlock *));
  if (grown == NULL) {
    return small_refusal(glecma_agent_alloc_failed(agent->context, refusals, failure));
  }
  agent->shared.blocks = grown;
  agent->shared.capacity = capacity;
  return GLECMA_BLOCK_DONE;
}

// Attaches a region the table lacks and gives it `block`, which has nothing in it yet and one reference, the table's; the
// caller gets another. The table has room. Refused, `block` is freed.
static GLECMA_BlockAnswer shared_enter(GLECMA_Agent * agent, GRCORE_Region * region, GLECMA_DataBlock * block,
    GLECMA_DataBlock ** out_block, GLECMA_Failure * failure) {
  uint64_t refusals = grcore_context_memory_refusals(agent->context);
  GRCORE_Result attached = grcore_context_region_attach(agent->context, region);
  if (attached != GRCORE_OK) {
    gcu_allocator_free(block->memory, block);
    return attached == GRCORE_ERR_INVALID
               ? GLECMA_BLOCK_REFUSED
               : small_refusal(glecma_agent_alloc_failed(agent->context, refusals, failure));
  }
  (void)grcore_region_retain(region);
  block->kind = GLECMA_BLOCK_SHARED;
  block->region = region;
  block->base = grcore_region_data(region);
  block->payer = GLECMA_PAYER_REGION;
  agent->shared.blocks[agent->shared.count++] = block;
  glecma_block_retain(block);
  *out_block = block;
  return GLECMA_BLOCK_DONE;
}

GLECMA_BlockAnswer glecma_shared_block_new(GLECMA_Agent * agent, uint64_t length, uint64_t max_length,
    GLECMA_DataBlock ** out_block, GLECMA_Failure * failure) {
  GLECMA_BlockAnswer answer = check_length(agent, length, max_length, failure);
  if (answer != GLECMA_BLOCK_DONE) {
    return answer;
  }
  uint64_t most = max_length == GLECMA_BLOCK_FIXED ? length : max_length;
  // The small allocations first: refused after the region, they would have it made twice.
  answer = shared_room(agent, failure);
  GLECMA_DataBlock * block = answer == GLECMA_BLOCK_DONE ? header_new(agent, failure) : NULL;
  if (block == NULL) {
    return answer == GLECMA_BLOCK_DONE ? GLECMA_BLOCK_OOM : answer;
  }
  // An armed fault refuses both tries, as in storage().
  GLECMA_FaultKind fault = glecma_alloc_fault_take(agent);
  agent->fault.hit_block |= fault != GLECMA_FAULT_NONE;
  glecma_external_pressure(agent, length);
  GRCORE_Region * region = NULL;
  for (int pass = 0; pass < 2 && region == NULL; pass++) {
    if (pass == 1) {
      (void)grheap_reclaim(agent->heap);
      glecma_shared_blocks_sweep(agent);
    }
    // Every refusal here is the pages': the region's own record is not told apart.
    if (fault == GLECMA_FAULT_NONE) {
      (void)grcore_region_create(block->group, (size_t)length, most == 0 ? 1u : (size_t)most, &region);
    }
  }
  if (region == NULL) {
    gcu_allocator_free(block->memory, block);
    agent->external.blocks_refused++;
    return GLECMA_BLOCK_IMPOSSIBLE;
  }
  answer = shared_enter(agent, region, block, out_block, failure);
  grcore_region_release(region); // the attachment and the block have theirs
  if (answer == GLECMA_BLOCK_DONE) {
    glecma_external_added(agent, length);
  }
  return answer;
}

GLECMA_BlockAnswer glecma_shared_block_of(GLECMA_Agent * agent, GRCORE_Region * region, GLECMA_DataBlock ** out_block,
    GLECMA_Failure * failure) {
  if (region == NULL) {
    return GLECMA_BLOCK_REFUSED;
  }
  for (size_t i = 0; i < agent->shared.count; i++) {
    if (agent->shared.blocks[i]->region == region) {
      glecma_block_retain(agent->shared.blocks[i]);
      *out_block = agent->shared.blocks[i];
      return GLECMA_BLOCK_DONE;
    }
  }
  GLECMA_BlockAnswer answer = shared_room(agent, failure);
  if (answer != GLECMA_BLOCK_DONE) {
    return answer;
  }
  GLECMA_DataBlock * block = header_new(agent, failure);
  if (block == NULL) {
    return GLECMA_BLOCK_OOM;
  }
  const uint64_t bytes = grcore_region_length(region);
  glecma_external_pressure(agent, bytes);
  answer = shared_enter(agent, region, block, out_block, failure);
  if (answer == GLECMA_BLOCK_DONE) {
    glecma_external_added(agent, bytes);
  }
  return answer;
}

void glecma_shared_blocks_sweep(GLECMA_Agent * agent) {
  GRHEAP_Stats stats;
  // Without a collection no buffer object has died.
  if (agent->shared.count == 0 || grheap_stats(agent->heap, &stats) != GRHEAP_OK ||
      stats.collections == agent->shared.swept) {
    return;
  }
  agent->shared.swept = stats.collections;
  size_t kept = 0;
  for (size_t i = 0; i < agent->shared.count; i++) {
    GLECMA_DataBlock * block = agent->shared.blocks[i];
    // One reference is stable: another is made only from the table, on this thread, or from one that exists.
    if (gcu_atomic_size_load(&block->refs) == 1 &&
        grcore_context_region_detach(agent->context, block->region) == GRCORE_OK) {
      glecma_block_release(block);
    } else {
      agent->shared.blocks[kept++] = block;
    }
  }
  agent->shared.count = kept;
}

void glecma_shared_blocks_release(GLECMA_Agent * agent) {
  for (size_t i = 0; i < agent->shared.count; i++) {
    glecma_block_release(agent->shared.blocks[i]);
  }
  gcu_allocator_free(agent->allocator, agent->shared.blocks);
  agent->shared.blocks = NULL;
  agent->shared.count = 0;
  agent->shared.capacity = 0;
}

/* ---- References and the payer ------------------------------------------------------------------------------------------ */

void glecma_block_retain(GLECMA_DataBlock * block) {
  (void)gcu_atomic_size_fetch_add(&block->refs, 1);
}

void glecma_block_release(GLECMA_DataBlock * block) {
  // The decrement is sequentially consistent, so the payer an owner thread wrote before its own drop is what the thread
  // that frees reads.
  if (block == NULL || gcu_atomic_size_fetch_sub(&block->refs, 1) != 1) {
    return;
  }
  const GRCORE_Allocator * memory = block->memory;
  GRCORE_Group * group = block->group;
  bool held = block->payer == GLECMA_PAYER_IN_FLIGHT;
  if (block->region != NULL) {
    grcore_region_release(block->region);
  } else if (block->ops != NULL) {
    if (OPS_HAVE(block->ops, release)) {
      block->ops->release(block->user, block->base, block->capacity);
    }
  } else {
    gcu_allocator_free(memory, block->base);
  }
  if (held) {
    (void)grcore_charge_drop(&block->flight);
  } else if (block->payer == GLECMA_PAYER_CONTEXT) {
    (void)grcore_context_release_external(block->context, block->charged);
  }
  gcu_allocator_free(memory, block);
  if (held) {
    // Last: the group may be destroyed the moment its hold is gone.
    (void)grcore_group_unhold(group, GRCORE_GROUP_HOLD_DATA);
  }
}

void glecma_block_to_flight(GLECMA_DataBlock * block) {
  if (block->payer != GLECMA_PAYER_CONTEXT) {
    return;
  }
  (void)grcore_group_hold(block->group, GRCORE_GROUP_HOLD_DATA);
  (void)grcore_charge_detach(block->context, block->charged, &block->flight);
  block->context = NULL;
  block->payer = GLECMA_PAYER_IN_FLIGHT;
}

void glecma_block_let_go(GLECMA_DataBlock * block) {
  if (block == NULL) {
    return;
  }
  if (gcu_atomic_size_load(&block->refs) > 1) {
    glecma_block_to_flight(block);
  }
  glecma_block_release(block);
}

GLECMA_BlockAnswer glecma_block_adopt(GLECMA_Agent * agent, GLECMA_DataBlock * block) {
  if (block->payer == GLECMA_PAYER_REGION || block->payer == GLECMA_PAYER_HOST) {
    return GLECMA_BLOCK_DONE;
  }
  if (block->payer != GLECMA_PAYER_IN_FLIGHT || block->group != grcore_context_group(agent->context)) {
    return GLECMA_BLOCK_REFUSED;
  }
  glecma_external_pressure(agent, block->charged);
  if (!budget_has(agent, block->charged)) {
    (void)grheap_reclaim(agent->heap);
  }
  if (!budget_has(agent, block->charged) || grcore_charge_adopt(agent->context, &block->flight) != GRCORE_OK) {
    agent->external.blocks_refused++;
    return GLECMA_BLOCK_IMPOSSIBLE;
  }
  block->context = agent->context;
  block->payer = GLECMA_PAYER_CONTEXT;
  (void)grcore_group_unhold(block->group, GRCORE_GROUP_HOLD_DATA);
  glecma_external_added(agent, block->charged);
  return GLECMA_BLOCK_DONE;
}

/* ---- The length --------------------------------------------------------------------------------------------------------- */

size_t glecma_block_length(const GLECMA_DataBlock * block, GLECMA_LengthOrder order) {
  if (block->kind != GLECMA_BLOCK_SHARED) {
    return block->length;
  }
  const size_t length = order == GLECMA_LENGTH_SEQ_CST ? grcore_region_length_seq_cst(block->region)
                                                       : grcore_region_length(block->region);
  if (block->length_watch != NULL) {
    block->length_watch(block->length_watch_context, order);
  }
  return length;
}

bool glecma_block_set_storage(GLECMA_DataBlock * block, void * base, size_t length, size_t capacity) {
  if (block->ops == NULL || !host_storage_ok(base, length, capacity)) {
    return false;
  }
  block->base = base;
  block->length = length;
  block->capacity = capacity;
  return true;
}

// The capacity a growing block asks for: an eighth more than it has, so that growing a byte at a time copies each byte a
// bounded number of times, and never more than its maximum needs.
static size_t grown_capacity(const GLECMA_Agent * agent, const GLECMA_DataBlock * block, size_t least,
    uint64_t max_length) {
  if (max_length == GLECMA_BLOCK_FIXED) {
    return least;
  }
  size_t eighth = block->capacity + block->capacity / 8u;
  size_t most = capacity_for(agent, (size_t)max_length, max_length);
  if (eighth <= least) {
    return least;
  }
  size_t wanted = capacity_for(agent, eighth - GLECMA_BLOCK_PAD, max_length);
  return wanted < most ? wanted : most;
}

// The same bytes in a block of their own, for one that others hold. The old block comes back with one more reference.
static GLECMA_BlockAnswer replace(GLECMA_Agent * agent, GLECMA_DataBlock * old, size_t length, size_t capacity,
    size_t least, GLECMA_WorkPoll * poll, GLECMA_DataBlock ** out_fresh, GLECMA_Failure * failure) {
  GLECMA_DataBlock * fresh = NULL;
  size_t kept = old->length < length ? old->length : length;
  // A poll may run a host's handler that detaches the buffer, so what is copied is held here.
  glecma_block_retain(old);
  GLECMA_BlockAnswer answer = make(agent, length, capacity, least, &fresh, failure);
  for (size_t at = 0; answer == GLECMA_BLOCK_DONE && at < kept;) {
    size_t part = kept - at < GLECMA_WORK_CHUNK ? kept - at : GLECMA_WORK_CHUNK;
    memcpy(fresh->base + at, old->base + at, part);
    at += part;
    if (!glecma_work_report(poll, part)) {
      answer = GLECMA_BLOCK_STOPPED;
    }
  }
  if (answer == GLECMA_BLOCK_DONE) {
    *out_fresh = fresh;
    return answer;
  }
  glecma_block_release(old);
  glecma_block_release(fresh);
  return answer;
}

GLECMA_BlockAnswer glecma_block_resize(GLECMA_Agent * agent, GLECMA_DataBlock * block, uint64_t length,
    uint64_t max_length, GLECMA_WorkPoll * poll, GLECMA_DataBlock ** out_fresh, GLECMA_Failure * failure) {
  *out_fresh = NULL;
  if (length > max_length || block->kind == GLECMA_BLOCK_SHARED) {
    return GLECMA_BLOCK_REFUSED;
  }
  GLECMA_BlockAnswer fits = check_length(agent, length, GLECMA_BLOCK_FIXED, failure);
  if (fits != GLECMA_BLOCK_DONE) {
    return fits;
  }
  size_t bytes = (size_t)length;
  if (block->ops != NULL) {
    if (!OPS_HAVE(block->ops, resize)) {
      return GLECMA_BLOCK_REFUSED;
    }
    glecma_block_retain(block); // the host may let the buffer go
    GLECMA_BlockAnswer answer = block->ops->resize(block->user, block, bytes);
    glecma_block_release(block);
    return answer;
  }
  size_t least = capacity_for(agent, bytes, max_length);
  // One reference is stable: a new one is made only from one that exists, and the caller has it. The load pairs with the
  // last other holder's decrement, so that holder's reads of the bytes are over before anything here moves them.
  bool shared_out = gcu_atomic_size_load(&block->refs) > 1;
  if (bytes >= block->length) {
    if (bytes + GLECMA_BLOCK_PAD <= block->capacity) {
      block->length = bytes; // the slack is zero
      return GLECMA_BLOCK_DONE;
    }
    size_t wanted = grown_capacity(agent, block, least, max_length);
    if (shared_out) {
      return replace(agent, block, bytes, wanted, least, poll, out_fresh, failure);
    }
    uint8_t * base = storage(agent, block->memory, block->base, block->capacity, &wanted, least);
    if (base == NULL) {
      return GLECMA_BLOCK_IMPOSSIBLE;
    }
    block->base = base;
    block->length = bytes;
    block->capacity = wanted;
    block->charged = cost_of(wanted);
    return GLECMA_BLOCK_DONE;
  }
  if (shared_out) {
    return replace(agent, block, bytes, least, least, poll, out_fresh, failure);
  }
  // What is given up is zeroed: the part the block keeps first, the rest only if it has to keep that too.
  size_t was = block->length;
  size_t stays = was < least ? was : least;
  memset(block->base + bytes, 0, stays - bytes);
  block->length = bytes;
  if (least < block->capacity) {
    uint8_t * base = gcu_allocator_realloc(block->memory, block->base, least);
    if (base == NULL) {
      memset(block->base + stays, 0, was - stays);
    } else {
      (void)grcore_context_release_external(block->context, block->capacity - least);
      block->base = base;
      block->capacity = least;
      block->charged = cost_of(least);
    }
  }
  return GLECMA_BLOCK_DONE;
}

GLECMA_BlockAnswer glecma_block_grow(GLECMA_Agent * agent, GLECMA_DataBlock * block, uint64_t length,
    GLECMA_Failure * failure) {
  if (block->kind != GLECMA_BLOCK_SHARED) {
    return GLECMA_BLOCK_REFUSED;
  }
  GLECMA_BlockAnswer fits = check_length(agent, length, GLECMA_BLOCK_FIXED, failure);
  if (fits != GLECMA_BLOCK_DONE) {
    return fits;
  }
  if (block->ops != NULL) {
    return OPS_HAVE(block->ops, grow) ? block->ops->grow(block->user, block, (size_t)length) : GLECMA_BLOCK_REFUSED;
  }
  const size_t was = grcore_region_length_seq_cst(block->region);
  if (length < was || length > grcore_region_max_length(block->region)) {
    return GLECMA_BLOCK_REFUSED;
  }
  if (length == was) {
    return GLECMA_BLOCK_DONE;
  }
  GLECMA_FaultKind fault = glecma_alloc_fault_take(agent);
  agent->fault.hit_block |= fault != GLECMA_FAULT_NONE;
  glecma_external_pressure(agent, length - was);
  for (int pass = 0; pass < 2; pass++) {
    if (pass == 1) {
      (void)grheap_reclaim(agent->heap);
      glecma_shared_blocks_sweep(agent);
    }
    GRCORE_Result grown =
        fault == GLECMA_FAULT_NONE ? grcore_region_grow(block->region, (size_t)length) : GRCORE_ERR_OOM;
    if (grown == GRCORE_OK) {
      glecma_external_added(agent, length - was);
      return GLECMA_BLOCK_DONE;
    }
    if (grown == GRCORE_ERR_INVALID) {
      return GLECMA_BLOCK_REFUSED; // another agent grew it past this length meanwhile
    }
  }
  agent->external.blocks_refused++;
  return GLECMA_BLOCK_IMPOSSIBLE;
}

GLECMA_ErrorCode glecma_block_error_code(GLECMA_BlockAnswer answer) {
  switch (answer) {
    case GLECMA_BLOCK_OVER_CAP: return GLECMA_ERROR_CODE_BUFFER_BYTES;
    case GLECMA_BLOCK_IMPOSSIBLE: return GLECMA_ERROR_CODE_BUFFER_IMPOSSIBLE;
    default: return GLECMA_ERROR_CODE_BUFFER_RESIZE_REFUSED;
  }
}

const void * glecma_block_detach_key(const GLECMA_DataBlock * block) {
  return block->ops != NULL && OPS_HAVE(block->ops, detach_key) ? block->ops->detach_key : NULL;
}

size_t glecma_buffer_probe(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position, size_t width) {
  const uint8_t * at = glecma_buffer_at(agent, w, position, width);
  return at == (const uint8_t *)&agent->buffer_pad ? SIZE_MAX : (size_t)((uintptr_t)at - (uintptr_t)w->base);
}

/* ---- Heap images --------------------------------------------------------------------------------------------------- */

GRHEAP_Result glecma_block_to_image(const GLECMA_DataBlock * block, GRHEAP_ImageWriter * writer) {
  if (block->ops != NULL || block->kind == GLECMA_BLOCK_SHARED) {
    return GRHEAP_ERR_INVALID;
  }
  GRHEAP_Result r = grheap_image_writer_u64(writer, block->length);
  return r == GRHEAP_OK ? grheap_image_writer_write(writer, block->base, block->length) : r;
}

GRHEAP_Result glecma_block_from_image(GLECMA_Agent * agent, uint64_t max_length, GRHEAP_ImageReader * reader,
    GLECMA_DataBlock ** out_block) {
  uint64_t length = 0;
  GRHEAP_Result r = grheap_image_reader_u64(reader, &length);
  if (r != GRHEAP_OK) {
    return r;
  }
  if (length > max_length) {
    return GRHEAP_ERR_CORRUPT;
  }
  GLECMA_DataBlock * block = NULL;
  switch (glecma_block_new(agent, length, max_length, &block, NULL)) {
    case GLECMA_BLOCK_DONE: break;
    case GLECMA_BLOCK_OVER_CAP: return GRHEAP_ERR_LIMIT;
    default: return GRHEAP_ERR_OOM;
  }
  r = grheap_image_reader_read(reader, block->base, block->length);
  if (r != GRHEAP_OK) {
    glecma_block_let_go(block);
    return r;
  }
  *out_block = block;
  return GRHEAP_OK;
}
