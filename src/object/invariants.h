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
 * The invariant checker: the invariants of the essential internal methods
 * (clause 6.1.7.3) that can be seen by asking an object through its own
 * method table, checked against what earlier checks observed. Never
 * installed; built for the differentials and the exotic and host types'
 * tests, and for M4's Proxy.
 *
 * A check reads the object through its table without performing anything:
 * an answer that is not DONE (a throw, a delegate) leaves that fact
 * undetermined, and nothing is concluded from it. What it checks:
 *
 *   - [[IsExtensible]] once false stays false;
 *   - [[GetPrototypeOf]] of a non-extensible object answers the same;
 *   - a property once reported non-configurable is never reported absent,
 *     configurable, of the other kind, with another [[Enumerable]], or, when
 *     it was a non-writable data property, writable or with another value;
 *     an accessor keeps its getter and setter;
 *   - a non-extensible object gains no key;
 *   - [[OwnPropertyKeys]] has no duplicate, contains every key seen
 *     non-configurable, and of a non-extensible object names exactly the
 *     keys [[GetOwnProperty]] reports.
 *
 * **The record** is a slot array the caller holds (start from undefined):
 * rows of six words, (object, key or the hole, info, word, word, unused).
 * An object row (key the hole) keeps the object's extensibility and
 * prototype; a property row keeps a non-configurable property, or any
 * property of a non-extensible object.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_INVARIANTS_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_INVARIANTS_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/methods.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Checks the object in `object` against `record` (a handle holding a
 *   slot array or undefined), then writes the updated record through the
 *   same handle. `*out_violations` counts what was broken; `*out_message`
 *   (static text) names the first, or is NULL. A GC point.
 * @return ::GLECMA_OK whatever was found; a refusal (::GLECMA_ERR_LIMIT,
 *   ::GLECMA_ERR_OOM) or ::GLECMA_ERR_INVALID leaves the record as it was.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_invariants_check(GLECMA_Agent * agent, GLECMA_Handle record,
    GLECMA_Handle object, uint32_t * out_violations, const char ** out_message, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_INVARIANTS_H */
