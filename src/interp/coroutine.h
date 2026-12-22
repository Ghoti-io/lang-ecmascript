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
 * The suspended frame: the heap cell a generator, an async function or an async generator keeps its frame in while it
 * is not on the guest stack (documentation/design.md, "Suspendable frames and jobs"). Never installed.
 *
 * The cell holds a counted reference to the frame's code unit, the frame's words (header and unit slots, in the
 * layout of unit/frame.h) and the state of the computation. Its words are traced by the header's fixed layout and the
 * unit's slot types, as the guest stack's are. It holds no code address: a resume finds the instruction by the
 * offset in the operation word.
 *
 * The object script sees (the generator), or the hidden object of an async function, is the cell's `owner`; it names
 * the cell in an internal slot.
 */

#ifndef GHOTI_IO_GLECMA_SRC_INTERP_COROUTINE_H
#define GHOTI_IO_GLECMA_SRC_INTERP_COROUTINE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "heap/heap.h"
#include "unit/unit.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The states of a suspendable computation (clause 27.5.2). */
///@{
#define GLECMA_COROUTINE_START 0u   ///< Created: the body has not run.
#define GLECMA_COROUTINE_YIELD 1u   ///< Suspended at a `yield`.
#define GLECMA_COROUTINE_RUNNING 2u ///< Its frame is on the guest stack.
#define GLECMA_COROUTINE_DONE 3u    ///< Completed: it holds no frame and no unit.
#define GLECMA_COROUTINE_AWAIT 4u   ///< Suspended at an `await`.
///@}

/** @brief A bit of GLECMA_Coroutine.flags: a generator of the built-in dialect, which an iterator helper is (clause
 *   27.1.2). Its [[GeneratorBrand]] is not a script generator's, so neither prototype's methods take the other's. */
#define GLECMA_COROUTINE_HELPER 0x80000000u

/** @brief The cell. */
typedef struct GLECMA_Coroutine {
  GLECMA_Unit * unit;  ///< Counted; NULL once completed (and in a cell not yet filled).
  uint32_t state;      ///< One of GLECMA_COROUTINE_*.
  uint32_t flags;      ///< The brand: the unit's GLECMA_UNIT_GENERATOR and GLECMA_UNIT_ASYNC bits, and
                       ///< GLECMA_COROUTINE_HELPER; kept after completion.
  uint32_t count;      ///< The frame's words.
  uint32_t reserved;
  GLECMA_Value owner;  ///< The object that names the cell.
} GLECMA_Coroutine;

/** @brief The frame as it was suspended: `count` words, which follow the cell's fields. */
static inline uint64_t * glecma_coroutine_words(GLECMA_Coroutine * cell) {
  return (uint64_t *)(void *)((unsigned char *)cell + sizeof(*cell));
}

/** @brief The cell's heap type. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_coroutine_heap_type(void);

/**
 * @brief A cell for a frame of `unit`, owned by the object in `owner`, in the running state with no words saved. It
 *   counts its own reference to the unit. A GC point. A handle in the top scope.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_coroutine_new(GLECMA_Agent * agent, GLECMA_Unit * unit, GLECMA_Handle owner,
    GLECMA_Handle * out_cell, GLECMA_Failure * failure);

/** @brief The cell a value refers to, or NULL. Not a GC point. */
GLECMA_INTERNAL_API GLECMA_Coroutine * glecma_coroutine_of(const GLECMA_Agent * agent, GLECMA_Value v);

/**
 * @brief Saves the frame whose slots are `slots` (of the cell's unit) into the cell and sets its state. Not a GC point
 *   and allocates nothing.
 */
GLECMA_INTERNAL_API void glecma_coroutine_save(GLECMA_Agent * agent, GLECMA_Coroutine * cell, const uint64_t * slots,
    uint32_t state);

/** @brief Ends the computation: the state is DONE, and the unit and every saved word are let go. */
GLECMA_INTERNAL_API void glecma_coroutine_finish(GRHEAP_Heap * heap, GLECMA_Coroutine * cell);

#ifdef __cplusplus
}
#endif

#endif
