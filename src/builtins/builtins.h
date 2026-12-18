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
 * The function properties of the minimal intrinsics (src/builtins/builtins.def): each is a native function object whose
 * steps are either a C routine of builtins.c, which completes, throws or delegates the whole remainder before any effect,
 * or the entry of a built-in unit of the dialect (src/builtins/routines.js), which is reached as a delegate in the routine
 * form with the arguments (this, new.target, the callee, the row's data word, the argument list and the first three
 * arguments). Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_BUILTINS_BUILTINS_H
#define GHOTI_IO_GLECMA_SRC_BUILTINS_BUILTINS_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "object/methods.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The routine id of the built-in unit of row `index` is this plus `index`: above every delegate's id. */
#define GLECMA_BUILTIN_ROUTINE_BASE UINT32_C(0x10000)

/** @brief The rows of builtins.def. */
GLECMA_INTERNAL_API uint32_t glecma_builtin_count(void);

/** @brief The name of the public function of the image that row `index` is, or NULL for a row that is a C routine. */
GLECMA_INTERNAL_API const char * glecma_builtin_unit_name(uint32_t index);

/** @brief Registers the rows' native entries under the engine's own ids, so that a heap image holding a built-in names
 *  it. The agent's attach does it; idempotent. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtins_natives_register(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief Makes the functions of the rows and defines them on the realm's intrinsics and global object, with the
 *  global value properties (`globalThis`, `undefined`, `NaN`, `Infinity`) and the Error prototypes' `name` and `message`.
 *  Realm creation calls it once the realm's ordinary intrinsics exist. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtins_install(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Failure * failure);

/** @brief [[Construct]] of a built-in constructor (clause 10.3.2): the delegate that runs its unit with the new target. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtin_construct(GLECMA_Agent * agent, GLECMA_Handle callee,
    GLECMA_Handle arguments, GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief BoundFunctionCreate (clause 10.4.1.3): a function that calls `target` with `bound_this` and the words of
 *  `list` from index `skip` on ahead of its own arguments, whose prototype is `proto` (a handle holding an object or
 *  null). It has no "length" or "name" yet: the caller defines them. A handle in the top scope; a GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_bound_function_create(GLECMA_Agent * agent, GLECMA_Handle target,
    GLECMA_Handle bound_this, GLECMA_Handle list, uint32_t skip, GLECMA_Handle proto, GLECMA_Handle * out_function,
    GLECMA_Failure * failure);

/** @brief A new function over the built-in whose routine is named `routine` in builtins.def (one a row of owner HIDDEN
 *  holds, which is installed nowhere): a job, a resolving function. The function's own values are set by the caller
 *  (internal slots). A handle in the top scope; a GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtin_function_new(GLECMA_Agent * agent, const char * routine,
    GLECMA_Handle proto, GLECMA_Handle * out_function, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_BUILTINS_BUILTINS_H */
