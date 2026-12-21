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
 * Proxy exotic objects (clause 10.5). The object holds its [[ProxyTarget]] and
 * [[ProxyHandler]] and nothing else; every internal method, [[Call]] and
 * [[Construct]] delegates, before anything observable, to the routine of the
 * built-in image that performs the clause (object/delegates.def, PROXY_*), so
 * that a chain of proxies of any depth costs guest frames and no C recursion.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_PROXY_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_PROXY_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/methods.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Registers the three proxy types (plain, callable, constructor). Idempotent. */
GLECMA_INTERNAL_API GLECMA_Result glecma_proxy_types_register(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief The heap type of a proxy object. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_proxy_heap_type(void);

/** @brief ProxyCreate (clause 10.5.14) after its type checks: `target` and `handler` are objects. The proxy has
 *  [[Call]] when the target has one, and [[Construct]] when the target has one. A handle in the top scope; a GC
 *  point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_proxy_create(GLECMA_Agent * agent, GLECMA_Handle target,
    GLECMA_Handle handler, GLECMA_Handle * out, GLECMA_Failure * failure);

/** @brief Whether the word is a proxy object, revoked or not. Plain C. */
GLECMA_INTERNAL_API bool glecma_value_is_proxy(const GLECMA_Agent * agent, GLECMA_Value v);

/** IsArray (clause 7.2.2): an Array exotic object, or a proxy of one, through any chain of proxies. `*revoked` is set,
 * and the answer is false, when a proxy of the chain has been revoked. Runs no script. */
GLECMA_INTERNAL_API bool glecma_is_array(const GLECMA_Agent * agent, GLECMA_Value v, bool * revoked);

/** @brief The proxy's [[ProxyTarget]] and [[ProxyHandler]] as words, both null once it is revoked. Plain C. */
GLECMA_INTERNAL_API GLECMA_Value glecma_proxy_target(const GLECMA_Agent * agent, GLECMA_Value proxy);
GLECMA_INTERNAL_API GLECMA_Value glecma_proxy_handler(const GLECMA_Agent * agent, GLECMA_Value proxy);

/** @brief Revokes the proxy: its target and handler become null (clause 28.2.2.1). Plain C. */
GLECMA_INTERNAL_API void glecma_proxy_revoke(GLECMA_Agent * agent, GLECMA_Value proxy);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_PROXY_H */
