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
 * The two brands that view a buffer (clauses 10.4.5, 23.2 and 25.3): the typed arrays, whose twelve kinds are one brand, and
 * DataView. Never installed.
 *
 * A view holds its buffer object, where it starts and how long it is, or that it tracks the buffer's length. Nothing derived
 * from the buffer is kept: whoever needs an address or a length asks ::glecma_witness_of_view, which is the one place where
 * the edition's questions about a view (is it out of bounds, how long is it) are answered.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_VIEW_OBJECT_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_VIEW_OBJECT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "buffer/convert.h"
#include "buffer/element.h"
#include "object/methods.h"
#include "object/object.h"
#include "realm/realm.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The length of a view that tracks its buffer's. */
#define GLECMA_VIEW_TRACKS UINT64_MAX

/** @brief Registers both object types. Idempotent. */
GLECMA_INTERNAL_API GLECMA_Result glecma_view_types_register(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief The heap type of a typed array. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_typed_array_heap_type(void);

/** @brief The heap type of a DataView. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_data_view_heap_type(void);

/**
 * @brief A typed array over a buffer object, the caller having checked what clause 23.2.5.1 does: `byte_offset` is a multiple
 *   of the element's width, and the product of `length` and the width does not pass 2^53. `length` is in elements, or
 *   ::GLECMA_VIEW_TRACKS. `proto` is the prototype, or null. A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_typed_array_create(GLECMA_Agent * agent, GLECMA_Handle proto,
    GLECMA_ElementKind kind, GLECMA_Handle buffer, uint64_t byte_offset, uint64_t length, GLECMA_Handle * out,
    GLECMA_Failure * failure);

/** @brief As ::glecma_typed_array_create, a DataView: `length` is in bytes. */
GLECMA_INTERNAL_API GLECMA_Result glecma_data_view_create(GLECMA_Agent * agent, GLECMA_Handle proto, GLECMA_Handle buffer,
    uint64_t byte_offset, uint64_t length, GLECMA_Handle * out, GLECMA_Failure * failure);

/** @brief Whether the word is a typed array, whatever its buffer has become. Plain C. */
GLECMA_INTERNAL_API bool glecma_value_is_typed_array(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief Whether the word is a DataView. Plain C. */
GLECMA_INTERNAL_API bool glecma_value_is_data_view(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief The element type of a typed array; ::GLECMA_KIND_COUNT for any other word. */
GLECMA_INTERNAL_API GLECMA_ElementKind glecma_typed_array_kind(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief The intrinsic constructor of an element type, and its prototype. */
GLECMA_INTERNAL_API GLECMA_Intrinsic glecma_kind_constructor(GLECMA_ElementKind kind);
GLECMA_INTERNAL_API GLECMA_Intrinsic glecma_kind_prototype(GLECMA_ElementKind kind);

/** @brief The buffer object of a view of either brand; undefined for any other word. */
GLECMA_INTERNAL_API GLECMA_Value glecma_view_buffer(const GLECMA_Agent * agent, GLECMA_Value view);

/** @brief The byte offset a view was made with, whether or not it is in bounds now. */
GLECMA_INTERNAL_API uint64_t glecma_view_byte_offset(const GLECMA_Agent * agent, GLECMA_Value view);

/** @brief Whether a view follows its buffer's length. */
GLECMA_INTERNAL_API bool glecma_view_tracks(const GLECMA_Agent * agent, GLECMA_Value view);

/**
 * @brief One read of a view: IsTypedArrayOutOfBounds and TypedArrayLength (clauses 10.4.5.14 and 10.4.5.13), IsViewOutOfBounds
 *   and GetViewByteLength (clauses 25.3.1.3 and 25.3.1.2). `order` is that of the read of the buffer's length. A word that
 *   is no view is out of bounds. What it answers lives as buffer/element.h says. Plain C.
 */
GLECMA_INTERNAL_API GLECMA_Witness glecma_witness_of_view(const GLECMA_Agent * agent, GLECMA_Value view,
    GLECMA_LengthOrder order);

/**
 * @brief CanonicalNumericIndexString (clause 7.1.21) of a property key: whether it names an element of a typed array, there
 *   or not. `*out_index` is the integer index, or UINT64_MAX for a number that no element can have ("-0", "1.5", "NaN").
 *   Plain C.
 */
GLECMA_INTERNAL_API bool glecma_key_numeric(GLECMA_Value key, uint64_t * out_index);

/** @brief TypedArrayGetElement (clause 10.4.5.16) in a new handle: undefined for an index not valid now. An allocation for a
 *  BigInt kind. */
GLECMA_INTERNAL_API GLECMA_Result glecma_typed_array_get(GLECMA_Agent * agent, GLECMA_Value view, uint64_t index,
    GLECMA_Handle * out, GLECMA_Failure * failure);

/** @brief TypedArraySetElement (clause 10.4.5.17) from its second step, with a value converted before: an index not valid now
 *  is passed over. Plain C. */
GLECMA_INTERNAL_API void glecma_typed_array_set(GLECMA_Agent * agent, GLECMA_Value view, uint64_t index,
    GLECMA_Value value);

/** @brief Whether `value` becomes an element of `kind` with no script run and no error, and as what: the Number, or the
 *  BigInt. False for an object, a value of the other content type, a Symbol and a String that is long. */
GLECMA_INTERNAL_API bool glecma_element_convert(GLECMA_ElementKind kind, GLECMA_Value value, GLECMA_Value * out);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_VIEW_OBJECT_H */
