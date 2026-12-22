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

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_ARRAY_H */
