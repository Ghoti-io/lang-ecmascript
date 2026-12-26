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
 * Array exotic objects (clause 10.4.2): ordinary objects whose `length` is an own data property that [[DefineOwnProperty]]
 * keeps equal to one past the largest array index, and that ArraySetLength (clause 10.4.2.4) truncates. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_ARRAY_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_ARRAY_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "object/methods.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Registers the array object type (the agent's attach calls it, after the other engine types). */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_type_register(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief ArrayCreate (clause 10.4.2.2): an array of `length` holes whose prototype is `proto` (no handle: null). */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_create(GLECMA_Agent * agent, uint32_t length, GLECMA_Handle proto,
    GLECMA_Handle * out, GLECMA_Failure * failure);

/** @brief Whether the value is an array exotic object. */
GLECMA_INTERNAL_API bool glecma_value_is_array(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief The `length` of an array (its own data property's value). */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_length(GLECMA_Agent * agent, GLECMA_Handle array, uint32_t * out,
    GLECMA_Failure * failure);

/** @brief ArraySetLength's lowering of a length (clause 10.4.2.4 from step 14): the elements at `new_length` and above
 *  go, from the highest down, stopping at one that is not configurable, then `length` is set, and made not writable with
 *  `freeze`. `out` is DONE with whether all of them went. The caller has seen that `length` is writable and above
 *  `new_length`. In parts that report their work to `poll`, which may be NULL. */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_truncate(GLECMA_Agent * agent, GLECMA_Handle array, double new_length,
    bool freeze, GLECMA_WorkPoll * poll, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief CreateDataPropertyOrThrow at index `length` and the length one more (an array literal's element), or one hole. */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_append(GLECMA_Agent * agent, GLECMA_Handle array, GLECMA_Handle value,
    bool hole, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief The fast path of Array.prototype.push of one value onto an array: when the array is extensible, writable in
 *  its length, and its chain has no indexed property, appends it and answers the new length (`*taken` true), and
 *  otherwise declines with nothing done (`*taken` false). */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_fast_push(GLECMA_Agent * agent, GLECMA_Handle array, GLECMA_Handle value,
    bool * taken, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief The fast path of Array.prototype.pop: when the last element is there and plain, removes it and answers it; and
 *  otherwise declines with nothing done, as ::glecma_array_fast_push does. */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_fast_pop(GLECMA_Agent * agent, GLECMA_Handle array, bool * taken,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief `array.length` and, below it, `array[index]` (a hole included) of a plain array, from storage; false for
 *  anything a read would do more for. `*out_past_end` says `index` is not below the length, and no value is read then. */
GLECMA_INTERNAL_API bool glecma_array_fast_at(const GLECMA_Agent * agent, GLECMA_Value array, uint32_t index,
    GLECMA_Value * out_value, bool * out_past_end);

/** @brief Whether `push` of one value onto `array` may be adding the element at `*out_length`: an array nothing watches
 *  whose `length` has room for one more. Whether the add is plain, a `length` that is not writable included, is
 *  ::glecma_object_fast_add's answer. */
GLECMA_INTERNAL_API bool glecma_array_pushes_plainly(const GLECMA_Agent * agent, GLECMA_Value array, uint32_t * out_length);

/** @brief The element of an array ::glecma_object_fast_dense accepted, from storage: `*out_has` false for a hole, which
 *  reads as `undefined`. False for an element a read would do more for (an accessor, a watched one). */
GLECMA_INTERNAL_API bool glecma_array_dense_element(const GLECMA_Agent * agent, GLECMA_Value array, uint32_t index,
    GLECMA_Value * out_value, bool * out_has);

/** @brief The elements a plain array's storage runs to: its `length`, for one built by appending. */
GLECMA_INTERNAL_API uint32_t glecma_array_length_now(const GLECMA_Agent * agent, GLECMA_Value array);

/** @brief Takes away again the elements a plain array was given past `length`, and sets `length` back: what undoes a run of
 *  appends to an array nothing else has seen. No allocation. */
GLECMA_INTERNAL_API void glecma_array_drop_appended(GLECMA_Agent * agent, GLECMA_Handle array, uint32_t length);

/** @brief Whether the value is an array nothing watches, of an agent that takes fast paths: an element its vector has is
 *  then read by [[Get]] and written by [[Set]] with nothing else asked. */
GLECMA_INTERNAL_API bool glecma_array_is_plain(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief ::glecma_elements_overwrite_run of plain arrays: what `target[to + i] = source[from + i]` does for the elements it
 *  answers for (`*out_done`; 0 when it does not apply). `source` may be no handle, for `value` each time. */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_overwrite_run(GLECMA_Agent * agent, GLECMA_Handle target, uint32_t to,
    GLECMA_Handle source, uint32_t from, GLECMA_Handle value, uint32_t count, bool backward, uint32_t * out_done);

/** @brief ::glecma_elements_append_run onto an array whose elements end just before index `to`, `length` following: what
 *  CreateDataProperty, and Set, do at each index from `to` on when no object on the chain has an indexed property. */
GLECMA_INTERNAL_API GLECMA_Result glecma_array_append_run(GLECMA_Agent * agent, GLECMA_Handle target, uint32_t to,
    GLECMA_Handle source, uint32_t from, GLECMA_Handle value, uint32_t count, uint32_t want, uint32_t * out_done,
    GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_ARRAY_H */
