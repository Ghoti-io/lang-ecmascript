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
 * The call seam: the one place a function value's code is called. [[Call]]
 * and [[Construct]] are dispatched here, a native function's entry is read
 * and called here, and Call (clause 7.3.13) checks IsCallable here. The
 * object model (`src/object/`) never calls into it (make check-calls). The
 * interpreter (M3 s2) performs delegates through it; before it, a test
 * driver does. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_CALL_CALL_H
#define GHOTI_IO_GLECMA_SRC_CALL_CALL_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/methods.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief [[Call]] of a native function (clause 10.3.1): its entry field is
 *   read now, and its steps called with the prepared outcome. The seam keeps
 *   no copy of the entry, so a swap between two calls is seen by the second.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_call_native(GLECMA_Agent * agent, GLECMA_Handle callee,
    GLECMA_Handle this_value, GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief F.[[Call]](thisArgument, argumentsList): the callee's own entry.
 *  ::GLECMA_ERR_INVALID for a callee with none (IsCallable is the caller's). */
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief F.[[Construct]](argumentsList, newTarget). ::GLECMA_ERR_INVALID
 *  for a callee or new target that is not a constructor. */
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_construct(GLECMA_Agent * agent, GLECMA_Handle callee,
    GLECMA_Handle arguments, GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * failure);

/**
 * @brief Call (clause 7.3.13): a TypeError for a value that is not
 *   callable; otherwise F.[[Call]](V, argumentsList). `arguments` holds a
 *   slot array or undefined.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_call(GLECMA_Agent * agent, GLECMA_Handle callee,
    GLECMA_Handle this_value, GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_CALL_CALL_H */
