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
 * @stability free
 *
 * The engine's use of the heap: its one allocation entry, its one store
 * entry, and the slot array, the out-of-line store every growing table of the
 * object model is built from. Never installed.
 *
 * The rules this code is written to, from the first line, so that none of it
 * is rewritten when the collector becomes generational and incremental:
 *
 * - A value is kept across a GC point only in a handle or a root slot. An
 *   allocation is a GC point (the heap's own: its slow path); the engine
 *   declares any other point through `grheap_gc_point` and never collects
 *   under a switch of its own. So far it has no point but the allocation.
 * - Every reference store goes through ::glecma_store, which is the heap's
 *   store entry and names the holder, an initializing store included. Nothing
 *   is elided. A store is not a GC point.
 * - Every heap type names this engine's codec (`glecma_value_codec`).
 */

#ifndef GHOTI_IO_GLECMA_SRC_HEAP_HEAP_H
#define GHOTI_IO_GLECMA_SRC_HEAP_HEAP_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"

#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/type.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The engine's store entry: writes `value` into `slot` of the heap
 *   object `holder` through the heap's store entry, so the barrier of every
 *   heap mode sees it. `holder` is NULL only for a slot outside the heap.
 */
static inline void glecma_store(GLECMA_Agent * agent, void * holder, GLECMA_Value * slot,
    GLECMA_Value value) {
  (void)grheap_store_word(glecma_agent_heap(agent), holder, slot, value);
}

/**
 * @brief The engine's allocation entry: `bytes` of payload of `type`.
 *
 * A GC point. Outside a run, the budget's refusal is ::GLECMA_ERR_LIMIT with
 * the limit name `memory` (the context's refusal count has risen), the
 * allocator's NULL is ::GLECMA_ERR_OOM; either leaves the heap as it was,
 * apart from a collection that may have run.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_alloc(GLECMA_Agent * agent, const GRHEAP_Type * type,
    size_t bytes, void ** out_cell, GLECMA_Failure * failure);

/**
 * @brief As ::glecma_alloc, with the heap's lifetime hint: ::GRHEAP_LIFETIME_LONG
 *   for what is expected to live as long as the agent (its tables, the atoms).
 *   A hint changes what an allocation costs, never what it means.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_alloc_with(GLECMA_Agent * agent, const GRHEAP_Type * type,
    size_t bytes, GRHEAP_Lifetime lifetime, void ** out_cell, GLECMA_Failure * failure);

/* ---- The slot array ----------------------------------------------------- */

/** @brief The most words one slot array holds. */
#define GLECMA_SLOTS_MAX UINT32_C(0x0FFFFFFF)

/** @brief The slot array's heap type. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_slots_type(void);

/**
 * @brief Makes a slot array of `length` words, each undefined, and a handle
 *   to it in the top scope.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for no open scope or a length
 *   above ::GLECMA_SLOTS_MAX; ::GLECMA_ERR_LIMIT naming `handles` or `memory`;
 *   ::GLECMA_ERR_OOM. A refusal leaves the heap and the scope as they were.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_slots_new(GLECMA_Agent * agent, uint32_t length,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief As ::glecma_slots_new, with the heap's lifetime hint. */
GLECMA_INTERNAL_API GLECMA_Result glecma_slots_new_with(GLECMA_Agent * agent, uint32_t length,
    GRHEAP_Lifetime lifetime, GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The words a slot array holds. */
GLECMA_INTERNAL_API GLECMA_Result glecma_slots_length(const GLECMA_Agent * agent,
    GLECMA_Handle array, uint32_t * out_length);

/** @brief Reads word `index`. */
GLECMA_INTERNAL_API GLECMA_Result glecma_slots_get(const GLECMA_Agent * agent,
    GLECMA_Handle array, uint32_t index, GLECMA_Value * out_value);

/** @brief Writes word `index` through the store entry, naming the array. */
GLECMA_INTERNAL_API GLECMA_Result glecma_slots_set(GLECMA_Agent * agent, GLECMA_Handle array,
    uint32_t index, GLECMA_Value value);

/**
 * @brief Makes a slot array of `length` words holding the first words of
 *   `array` (undefined past its end), and a handle to it: how a table grows.
 * @return As ::glecma_slots_new; `array` is unchanged.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_slots_resize(GLECMA_Agent * agent, GLECMA_Handle array,
    uint32_t length, GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The words of a slot array, from its word (no handle, no check):
 *  for the tables built on it, which hold the word in a traced slot. Valid
 *  until the next GC point. */
GLECMA_INTERNAL_API GLECMA_Value * glecma_slots_value_words(GLECMA_Value array, uint32_t * out_length);

/** @brief The cell a slot-array word names, for a test; NULL when `value` is
 *  not a reference to a live slot array. */
GLECMA_INTERNAL_API void * glecma_slots_cell(const GLECMA_Agent * agent, GLECMA_Value value);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_HEAP_HEAP_H */
