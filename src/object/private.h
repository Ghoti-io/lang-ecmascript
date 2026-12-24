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
 * Private names and private elements (clauses 6.2.12 and 7.3.26 to 7.3.31).
 * Never installed.
 *
 * **A private name** is a heap object of its own, holding its description:
 * not a property key, never a value script can hold, and compared by
 * identity.
 *
 * **An object's private elements** are a list in its side record
 * (`GLECMA_ProtoInfo::privates`): rows of four words, the name, the kind
 * (::GLECMA_PrivateKind as a Number), the value or the getter, and the
 * setter; a row whose name is undefined is free. They are not properties:
 * no internal method sees them, so neither [[OwnPropertyKeys]] nor the
 * integrity levels do.
 *
 * **The seam** is HostEnsureCanAddPrivateElement, run by PrivateFieldAdd and
 * PrivateMethodOrAccessorAdd before anything else, for every host (the
 * clauses run it for a web browser; a host that is not one has nothing to
 * refuse with, so the result is the same). The clause lets it refuse only a
 * host-defined exotic object, so it never refuses an object that is not a
 * host object. For a host object it refuses when the descriptor has
 * ::GLECMA_HOST_REFUSES_PRIVATE, then when the agent's
 * `can_add_private_element` row answers false for the realm and the object.
 * A refusal is a TypeError, the object unchanged. Neither runs script.
 *
 * Each operation answers with an outcome (object/methods.h): PrivateGet of
 * an accessor is the call form (the getter, the object, no arguments), and
 * PrivateSet of one the call form with the value; the caller discards the
 * setter's result.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_PRIVATE_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_PRIVATE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/methods.h"

#include <ghoti.io/runtime-heap/type.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A private element's [[Kind]]. */
typedef enum {
  GLECMA_PRIVATE_FIELD = 0,
  GLECMA_PRIVATE_METHOD = 1,
  GLECMA_PRIVATE_ACCESSOR = 2,
} GLECMA_PrivateKind;

/**
 * @brief Makes a private name with `description` (a string, or no handle for
 *   undefined). A GC point.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a description that is not a
 *   string; as ::glecma_alloc.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_private_name_new(GLECMA_Agent * agent, GLECMA_Handle description,
    GLECMA_Handle * out_name, GLECMA_Failure * failure);

/** @brief Whether a value is a private name. */
GLECMA_INTERNAL_API bool glecma_value_is_private_name(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief A private name's description; undefined for any other value. */
GLECMA_INTERNAL_API GLECMA_Value glecma_private_name_description(const GLECMA_Agent * agent, GLECMA_Value name);

/** @brief A private element as PrivateElementFind found it; its words are
 *  valid until the next GC point. */
typedef struct {
  GLECMA_PrivateKind kind;
  GLECMA_Value value; ///< A field's or a method's value; an accessor's getter.
  GLECMA_Value set;   ///< An accessor's setter; undefined otherwise.
} GLECMA_PrivateElement;

/** @brief PrivateElementFind (clause 7.3.26): true with the element, false
 *  for empty. Never allocates. */
GLECMA_INTERNAL_API bool glecma_private_element_find(const GLECMA_Agent * agent, GLECMA_Value object,
    GLECMA_Value name, GLECMA_PrivateElement * out_element);

/** @brief The number of private elements an object has. */
GLECMA_INTERNAL_API uint32_t glecma_private_element_count(const GLECMA_Agent * agent, GLECMA_Value object);

/**
 * @brief PrivateFieldAdd (clause 7.3.27): DONE (undefined), or THREW a
 *   TypeError when the seam refuses or the element exists. `realm` is the
 *   running code's realm (no handle until realms exist).
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for an object that is not an
 *   object or a name that is not a private name; as ::glecma_alloc.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_private_field_add(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle object, GLECMA_Handle name, GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure);

/**
 * @brief PrivateMethodOrAccessorAdd (clause 7.3.28), for a method (`kind`
 *   ::GLECMA_PRIVATE_METHOD, `value` its function, `set` unused) or an
 *   accessor (`value` the getter and `set` the setter, either no handle for
 *   undefined). As ::glecma_private_field_add.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_private_method_or_accessor_add(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle object, GLECMA_Handle name, GLECMA_PrivateKind kind, GLECMA_Handle value, GLECMA_Handle set,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief PrivateGet (clause 7.3.30): DONE with a field's or method's value,
 *  the call form for an accessor's getter, or THREW a TypeError. Never
 *  allocates but for the TypeError. */
GLECMA_INTERNAL_API GLECMA_Result glecma_private_get(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle name, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief PrivateSet (clause 7.3.31): DONE (undefined) for a field, the call
 *  form for an accessor's setter, or THREW a TypeError. */
GLECMA_INTERNAL_API GLECMA_Result glecma_private_set(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle name, GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief Writes the value of a private field the object has: ::glecma_private_set with nothing that can be refused, for the
 *  engine's own slots. No GC point. False, nothing written, for an object without the field. */
GLECMA_INTERNAL_API bool glecma_private_field_replace(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value name,
    GLECMA_Value value);

/** @brief The heap type of private names. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_private_name_heap_type(void);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_PRIVATE_H */
