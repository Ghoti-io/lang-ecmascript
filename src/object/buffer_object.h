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
 * The ArrayBuffer brand (clause 25.1): an ordinary object with a reference to a data block. Never installed.
 *
 * A buffer object is the only thing in the heap that refers to a block, and an ordinary block has at most one. Its views
 * hold the object, and never the block, its base or its length. A detached buffer has no block; it keeps its maximum.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_BUFFER_OBJECT_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_BUFFER_OBJECT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "buffer/block.h"
#include "object/methods.h"
#include "object/object.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Registers the object type. Idempotent. */
GLECMA_INTERNAL_API GLECMA_Result glecma_buffer_type_register(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief The heap type of an ArrayBuffer object. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_array_buffer_heap_type(void);

/**
 * @brief AllocateArrayBuffer (clause 25.1.3.1) after its prototype is known: the object, then its block.
 *
 * `proto` is the prototype, or null. `max_length` is ::GLECMA_BLOCK_FIXED for a buffer of a fixed length. A GC point.
 *
 * @return ::GLECMA_OK with `*out_answer` ::GLECMA_BLOCK_DONE and the object in `*out`, or `*out_answer` one of the answers
 *   script sees as a RangeError; otherwise the refusal of a small allocation.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_buffer_create(GLECMA_Agent * agent, GLECMA_Handle proto, uint64_t length,
    uint64_t max_length, GLECMA_Handle * out, GLECMA_BlockAnswer * out_answer, GLECMA_Failure * failure);

/** @brief An ArrayBuffer object over a block the caller holds, whose reference it takes on success; or, with a NULL block, one
 *  that is detached until it is given one. The block's payer is the agent's context, or nobody. */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_buffer_of_block(GLECMA_Agent * agent, GLECMA_Handle proto,
    GLECMA_DataBlock * block, uint64_t max_length, GLECMA_Handle * out, GLECMA_Failure * failure);

/** @brief Whether the word is an ArrayBuffer object, detached or not. Plain C. */
GLECMA_INTERNAL_API bool glecma_value_is_array_buffer(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief The buffer's block: NULL once it is detached, and for a word that is no buffer. No reference is given. */
GLECMA_INTERNAL_API GLECMA_DataBlock * glecma_buffer_block(const GLECMA_Agent * agent, GLECMA_Value buffer);

/** @brief The buffer's maximum length: ::GLECMA_BLOCK_FIXED for a fixed one and for a word that is no buffer. A detached
 *  buffer keeps it. */
GLECMA_INTERNAL_API uint64_t glecma_buffer_max_length(const GLECMA_Agent * agent, GLECMA_Value buffer);

/** @brief DetachArrayBuffer (clause 25.1.3.5): DONE, also for a buffer detached already; or THREW, changing nothing, when
 *  `key` is not the block's detach key. NULL is undefined. */
GLECMA_INTERNAL_API GLECMA_Result glecma_buffer_detach(GLECMA_Agent * agent, GLECMA_Handle buffer, const void * key,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief As ::glecma_buffer_detach, and the buffer's own reference is the caller's, the block in flight whoever else holds
 *  it. NULL in `*out_block` for a buffer detached already, and on THREW. */
GLECMA_INTERNAL_API GLECMA_Result glecma_buffer_take(GLECMA_Agent * agent, GLECMA_Handle buffer, const void * key,
    GLECMA_DataBlock ** out_block, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief Moves the buffer's block to the caller, its payer unchanged, and leaves the buffer detached: no key is asked.
 *  Plain C. */
GLECMA_INTERNAL_API GLECMA_DataBlock * glecma_buffer_move_out(GLECMA_Agent * agent, GLECMA_Value buffer);

/** @brief Gives a buffer that has no block one, with the reference the caller holds. The block's payer is as for
 *  ::glecma_array_buffer_of_block. Plain C. */
GLECMA_INTERNAL_API void glecma_buffer_put_block(GLECMA_Agent * agent, GLECMA_Value buffer, GLECMA_DataBlock * block);

/** @brief Resizes the buffer's block (::glecma_block_resize) to at most the buffer's maximum. A GC point; `poll` hears of
 *  the bytes copied when others hold the block. ::GLECMA_BLOCK_REFUSED for a detached buffer. */
GLECMA_INTERNAL_API GLECMA_BlockAnswer glecma_buffer_resize(GLECMA_Agent * agent, GLECMA_Handle buffer, uint64_t length,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_BUFFER_OBJECT_H */
