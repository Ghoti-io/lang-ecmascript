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
 * The module namespace exotic object (clauses 10.4.6 and 28.3): the object type
 * and its internal methods, over a binding resolver. The object holds its export
 * names, a module record and the number of a registered resolver; the resolver
 * alone knows where a binding lives, so a binding of a module environment and
 * one of a host-defined module record are read alike. The internal methods run
 * no script.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_NAMESPACE_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_NAMESPACE_H

#include <stdbool.h>
#include <stdint.h>

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/methods.h"

#include <ghoti.io/runtime-heap/type.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What a resolver found: a binding's value, or a binding still in its temporal dead zone. */
typedef enum GLECMA_BindingState {
  GLECMA_BINDING_VALUE = 0,
  GLECMA_BINDING_UNINITIALIZED = 1
} GLECMA_BindingState;

/**
 * @brief How the bindings of one kind of module record are read.
 *
 * `read` answers for the export whose name is the key `name` (the `index`th of
 * the namespace's sorted names) of the record `record`: ResolveExport and the
 * binding read of clause 10.4.6.8. With ::GLECMA_BINDING_VALUE it sets `*value`
 * to a handle of the top scope (a namespace object for an export that is one).
 * It runs no script, and it is asked at every [[Get]], so a binding that changes
 * is read as it then is. A result other than ::GLECMA_OK ends the operation with
 * that result.
 */
typedef struct GLECMA_BindingResolver {
  uint32_t size; ///< sizeof(GLECMA_BindingResolver) as the resolver's author knew it.
  GLECMA_Result (*read)(GLECMA_Agent * agent, void * context, GLECMA_Handle record, GLECMA_Handle name, uint32_t index,
      GLECMA_BindingState * state, GLECMA_Handle * value, GLECMA_Failure * failure);
} GLECMA_BindingResolver;

/** @brief The most resolvers an agent registers: one for each kind of module record. */
#define GLECMA_BINDING_RESOLVERS_MAX 8u

/** @brief The namespace object's heap type: the ordinary object's layout under its own name. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_namespace_heap_type(void);

/** @brief Registers the namespace object's type, once. */
GLECMA_INTERNAL_API GLECMA_Result glecma_namespace_type_register(GLECMA_Agent * agent, GLECMA_Failure * failure);

/**
 * @brief Registers a resolver with the C pointer it is called with; `*out_id` is
 *   what ::glecma_namespace_create takes. The table must outlive the agent. An
 *   image holds the number, so an agent an image is restored into registers its
 *   resolvers in the same order.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for an incomplete table;
 *   ::GLECMA_ERR_LIMIT past ::GLECMA_BINDING_RESOLVERS_MAX.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_binding_resolver_register(GLECMA_Agent * agent,
    const GLECMA_BindingResolver * resolver, void * context, uint32_t * out_id, GLECMA_Failure * failure);

/**
 * @brief ModuleNamespaceCreate (clause 10.4.6.12): the namespace object of
 *   `record` whose exports are the `count` String values `names`, in any order
 *   and without a duplicate; the object holds them sorted by code unit.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_namespace_create(GLECMA_Agent * agent, uint32_t resolver,
    GLECMA_Handle record, const GLECMA_Handle * names, uint32_t count, GLECMA_Handle * out, GLECMA_Failure * failure);

/** @brief Whether `v` is a module namespace object. */
GLECMA_INTERNAL_API bool glecma_value_is_namespace(const GLECMA_Agent * agent, GLECMA_Value v);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLECMA_SRC_OBJECT_NAMESPACE_H
