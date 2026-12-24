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
 * A list that holds what is in it weakly and keeps its order: a heap type of its own for each use, over one layout.
 */

#ifndef GHOTI_IO_GLECMA_SRC_HEAP_WEAK_LIST_H
#define GHOTI_IO_GLECMA_SRC_HEAP_WEAK_LIST_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/type.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A weak list: a shape's transition table, a prototype's cell
 *  dependents and the agent's registries. A weak array of the heap from `slots` to the end of the
 *  payload; filled in order, not reused until it is built again. `live`
 *  counts the slots that hold a referent: an append raises it, and the
 *  heap's cleared report lowers it. */
typedef struct GLECMA_WeakList GLECMA_WeakList;
#ifndef __cplusplus
struct GLECMA_WeakList {
  uint32_t capacity;
  uint32_t used;
  uint32_t live;
  uint32_t reserved;
  uint64_t slots[];
};
#endif
#define GLECMA_WEAK_LIST_SLOTS 16u

/** @brief How the heap holds the slots of a weak list, for the heap type of each use. */
extern const GRHEAP_WeakSpec glecma_weak_list_spec;
/** @brief Allocates a weak list (transition table or dependents) of
 *  `capacity` slots and holds it in a new handle. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_weak_list_new(GLECMA_Agent * agent, const GRHEAP_Type * type,
    uint32_t capacity, GLECMA_Handle * out, GLECMA_Failure * failure);
/** @brief The live entries of a weak list: its count, which the heap's
 *  cleared report keeps exact after every collection. */
GLECMA_INTERNAL_API uint32_t glecma_weak_list_live(const GLECMA_Agent * agent, GLECMA_Value list);
/** @brief Copies a weak list's live entries, in order, into an empty one
 *  that has room (weak read, then the store entry). Not a GC point. */
GLECMA_INTERNAL_API void glecma_weak_list_copy(GLECMA_Agent * agent, GLECMA_Value from, GLECMA_Value to);
/** @brief Appends to a weak list with room. Not a GC point. */
GLECMA_INTERNAL_API void glecma_weak_list_append(GLECMA_Agent * agent, GLECMA_Value list, GLECMA_Value v);
/** @brief Entry i of a weak list, through the weak-read entry; 0 when cleared. */
GLECMA_INTERNAL_API GLECMA_Value glecma_weak_list_read(const GLECMA_Agent * agent, GLECMA_Value list, uint32_t i);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLECMA_SRC_HEAP_WEAK_LIST_H
