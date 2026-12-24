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
 * The typed array and DataView brands (see the header; documentation/design.md, "Typed arrays and DataView").
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/view_object.h"

#include "agent/agent_internal.h"
#include "interp/convert.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/buffer_object.h"
#include "object/function.h"
#include "object/object_internal.h"
#include "string/str.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/image.h>

/** @brief The object's own words, of either brand. */
typedef struct {
  GLECMA_Value buffer;  ///< The buffer object.
  uint64_t byte_offset; ///< Where the view starts.
  uint64_t length;      ///< In elements (a DataView's in bytes), or ::GLECMA_VIEW_TRACKS.
  uint64_t kind;        ///< A GLECMA_ElementKind; a DataView's is ::GLECMA_KIND_COUNT.
} ViewTail;

static void view_trace(GRHEAP_Tracer * tracer, void * payload) {
  glecma_object_trace_common(tracer, payload);
  ViewTail * t = glecma_object_tail(payload);
  grheap_trace_word(tracer, &t->buffer);
}

// A view has no pointer of its own: an image holds it as it is.
static GRHEAP_Result view_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result view_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type typed_array_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript typed array",
    GLECMA_OBJECT_HEADER + sizeof(ViewTail), view_trace, NULL, NULL, view_snapshot, view_restore, &glecma_value_codec);
static const GRHEAP_Type data_view_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript data view",
    GLECMA_OBJECT_HEADER + sizeof(ViewTail), view_trace, NULL, NULL, view_snapshot, view_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_typed_array_heap_type(void) {
  return &typed_array_type;
}

const GRHEAP_Type * glecma_data_view_heap_type(void) {
  return &data_view_type;
}

/* ---- What a view is -------------------------------------------------------------------------------------------------- */

bool glecma_value_is_typed_array(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_object(v) && grheap_type_of(agent->heap, glecma_value_cell(v)) == &typed_array_type;
}

bool glecma_value_is_data_view(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_object(v) && grheap_type_of(agent->heap, glecma_value_cell(v)) == &data_view_type;
}

static const ViewTail * tail_of(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_typed_array(agent, v) || glecma_value_is_data_view(agent, v)
      ? glecma_object_tail(glecma_cell_of(v))
      : NULL;
}

GLECMA_ElementKind glecma_typed_array_kind(const GLECMA_Agent * agent, GLECMA_Value v) {
  const ViewTail * t = tail_of(agent, v);
  return t == NULL ? GLECMA_KIND_COUNT : (GLECMA_ElementKind)t->kind;
}

GLECMA_Intrinsic glecma_kind_constructor(GLECMA_ElementKind kind) {
  static const GLECMA_Intrinsic constructors[GLECMA_KIND_COUNT] = {
#define GLECMA_ELEMENT_KIND(id, name, constructor, bytes, big) GLECMA_INTRINSIC_##constructor,
#include "buffer/kinds.def"
#undef GLECMA_ELEMENT_KIND
  };
  return constructors[kind];
}

GLECMA_Intrinsic glecma_kind_prototype(GLECMA_ElementKind kind) {
  static const GLECMA_Intrinsic prototypes[GLECMA_KIND_COUNT] = {
#define GLECMA_ELEMENT_KIND(id, name, constructor, bytes, big) GLECMA_INTRINSIC_##constructor##_PROTOTYPE,
#include "buffer/kinds.def"
#undef GLECMA_ELEMENT_KIND
  };
  return prototypes[kind];
}

GLECMA_Value glecma_view_buffer(const GLECMA_Agent * agent, GLECMA_Value view) {
  const ViewTail * t = tail_of(agent, view);
  return t == NULL ? GLECMA_UNDEFINED : t->buffer;
}

uint64_t glecma_view_byte_offset(const GLECMA_Agent * agent, GLECMA_Value view) {
  const ViewTail * t = tail_of(agent, view);
  return t == NULL ? 0u : t->byte_offset;
}

bool glecma_view_tracks(const GLECMA_Agent * agent, GLECMA_Value view) {
  const ViewTail * t = tail_of(agent, view);
  return t != NULL && t->length == GLECMA_VIEW_TRACKS;
}

GLECMA_Witness glecma_witness_of_view(const GLECMA_Agent * agent, GLECMA_Value view, GLECMA_LengthOrder order) {
  const ViewTail * t = tail_of(agent, view);
  GLECMA_Witness w = glecma_witness_of_block(t == NULL ? NULL : glecma_buffer_block(agent, t->buffer), order);
  w.length = 0;
  if (t == NULL) {
    return w;
  }
  w.width = t->kind == GLECMA_KIND_COUNT ? 1u : glecma_kind_width((GLECMA_ElementKind)t->kind);
  if (w.out_of_bounds || t->byte_offset > w.buffer_length) {
    w.out_of_bounds = true;
    return w;
  }
  w.start = (size_t)t->byte_offset;
  // The division, and not a product, so that no length however large passes for a small one.
  const size_t fits = (w.buffer_length - w.start) / w.width;
  if (t->length == GLECMA_VIEW_TRACKS) {
    w.length = fits; // a last element that is there in part is not counted
  } else if (t->length <= fits) {
    w.length = (size_t)t->length;
  } else {
    w.out_of_bounds = true;
  }
  return w;
}

/* ---- Elements ---------------------------------------------------------------------------------------------------------- */

bool glecma_key_numeric(GLECMA_Value key, uint64_t * out_index) {
  *out_index = UINT64_MAX;
  if (glecma_key_is_index(key)) {
    *out_index = glecma_key_index(key);
    return true;
  }
  if (!glecma_key_is_atom(key)) {
    return false;
  }
  // The text of a Number begins so, and is no longer than the longest one's.
  const uint32_t length = glecma_string_value_length(key);
  if (length == 0 || length > GLECMA_NUMBER_TEXT_MAX) {
    return false;
  }
  const uint16_t first = glecma_string_value_unit_at(key, 0);
  if (!((first >= '0' && first <= '9') || first == '-' || first == 'I' || first == 'N')) {
    return false;
  }
  if (length == 2 && first == '-' && glecma_string_value_unit_at(key, 1) == '0') {
    return true;
  }
  double d;
  char text[GLECMA_NUMBER_TEXT_MAX];
  if (glecma_fast_to_number(key, &d) != GLECMA_CONV_DONE || glecma_number_text(d, text) != length) {
    return false;
  }
  for (uint32_t i = 0; i < length; i++) {
    if (glecma_string_value_unit_at(key, i) != (uint16_t)(unsigned char)text[i]) {
      return false;
    }
  }
  return true; // an integer that a view could have as an index is an index key, and is answered above
}

GLECMA_Result glecma_typed_array_get(GLECMA_Agent * agent, GLECMA_Value view, uint64_t index, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  const GLECMA_Witness w = glecma_witness_of_view(agent, view, GLECMA_LENGTH_UNORDERED);
  if (index >= w.length) {
    return glecma_handle_new(agent, GLECMA_UNDEFINED, out, failure);
  }
  return glecma_raw_to_value(agent, glecma_typed_array_kind(agent, view),
      glecma_raw_load(agent, &w, w.start + (size_t)index * w.width, w.width), out, failure);
}

void glecma_typed_array_set(GLECMA_Agent * agent, GLECMA_Value view, uint64_t index, GLECMA_Value value) {
  const GLECMA_Witness w = glecma_witness_of_view(agent, view, GLECMA_LENGTH_UNORDERED);
  if (index < w.length) {
    glecma_raw_store(agent, &w, w.start + (size_t)index * w.width, w.width,
        glecma_value_to_raw(glecma_typed_array_kind(agent, view), value));
  }
}

bool glecma_element_convert(GLECMA_ElementKind kind, GLECMA_Value value, GLECMA_Value * out) {
  if (glecma_kind_is_big(kind)) {
    *out = value;
    return glecma_value_is_bigint(value);
  }
  if (glecma_value_is_number(value)) {
    *out = value;
    return true;
  }
  double d;
  if (glecma_value_is_object(value) || glecma_fast_to_number(value, &d) != GLECMA_CONV_DONE) {
    return false;
  }
  *out = glecma_number(d);
  return true;
}

/* ---- The internal methods of a typed array (clause 10.4.5) ------------------------------------------------------------- */

// Whether an index is valid now (IsValidIntegerIndex, clause 10.4.5.15).
static bool is_valid(const GLECMA_Agent * agent, GLECMA_Handle view, uint64_t index) {
  return index < glecma_witness_of_view(agent, glecma_hv(agent, view), GLECMA_LENGTH_UNORDERED).length;
}

// TypedArraySetElement as the end of a method that then answers true. What may run script is the routine's, from the
// conversion on.
static GLECMA_Result set_element(GLECMA_Agent * agent, GLECMA_Handle view, uint64_t index, GLECMA_Handle value,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_Value o = glecma_hv(agent, view);
  GLECMA_Value converted;
  if (glecma_element_convert(glecma_typed_array_kind(agent, o), glecma_hv(agent, value), &converted)) {
    glecma_typed_array_set(agent, o, index, converted);
    return glecma_done_boolean(out, true, failure);
  }
  const GLECMA_Handle args[3] = {view, GLECMA_NO_HANDLE, value};
  const GLECMA_Value words[3] = {GLECMA_UNDEFINED,
      index == UINT64_MAX ? glecma_number_from_int32(-1) : glecma_number((double)index), GLECMA_UNDEFINED};
  return glecma_delegate_routine(agent, out, GLECMA_ROUTINE_TYPED_ARRAY_SET_ELEMENT, 3, args, words, failure);
}

static GLECMA_Result typed_prevent_extensions(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  // Not when its elements may come and go (clause 10.4.5.1, IsTypedArrayFixedLength). Those of a fixed length over a shared
  // buffer stay: it never shrinks.
  const GLECMA_Value o = glecma_hv(agent, object), buffer = glecma_view_buffer(agent, o);
  if (glecma_view_tracks(agent, o) ||
      (glecma_value_is_array_buffer(agent, buffer) && glecma_buffer_max_length(agent, buffer) != GLECMA_BLOCK_FIXED)) {
    return glecma_done_boolean(out, false, failure);
  }
  return glecma_ordinary_prevent_extensions(agent, object, out, failure);
}

static GLECMA_Result typed_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  uint64_t index;
  if (!glecma_key_numeric(glecma_hv(agent, key), &index)) {
    return glecma_ordinary_get_own_property(agent, object, key, out_desc, out, failure);
  }
  if (!is_valid(agent, object, index)) {
    return glecma_done_boolean(out, false, failure);
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle value;
  r = glecma_typed_array_get(agent, glecma_hv(agent, object), index, &value, failure);
  if (r == GLECMA_OK) {
    (void)glecma_handle_set(agent, out_desc->value, glecma_hv(agent, value));
    out_desc->fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    out_desc->writable = out_desc->enumerable = out_desc->configurable = true;
    r = glecma_done_boolean(out, true, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

static GLECMA_Result typed_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  uint64_t index;
  if (!glecma_key_numeric(glecma_hv(agent, key), &index)) {
    return glecma_ordinary_define_own_property(agent, object, key, desc, out, failure);
  }
  if (!is_valid(agent, object, index) || ((desc->fields & GLECMA_DESC_CONFIGURABLE) != 0 && !desc->configurable) ||
      ((desc->fields & GLECMA_DESC_ENUMERABLE) != 0 && !desc->enumerable) || glecma_desc_is_accessor(desc) ||
      ((desc->fields & GLECMA_DESC_WRITABLE) != 0 && !desc->writable)) {
    return glecma_done_boolean(out, false, failure);
  }
  if ((desc->fields & GLECMA_DESC_VALUE) == 0) {
    return glecma_done_boolean(out, true, failure);
  }
  return set_element(agent, object, index, desc->value, out, failure);
}

static GLECMA_Result typed_has_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  uint64_t index;
  return glecma_key_numeric(glecma_hv(agent, key), &index)
      ? glecma_done_boolean(out, is_valid(agent, object, index), failure)
      : glecma_ordinary_has_property(agent, object, key, out, failure);
}

static GLECMA_Result typed_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle receiver,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  uint64_t index;
  if (!glecma_key_numeric(glecma_hv(agent, key), &index)) {
    return glecma_ordinary_get(agent, object, key, receiver, out, failure);
  }
  GLECMA_Handle value;
  GLECMA_Result r = glecma_typed_array_get(agent, glecma_hv(agent, object), index, &value, failure);
  if (r == GLECMA_OK) {
    r = glecma_done_value(agent, out, glecma_hv(agent, value), failure);
    glecma_handle_drop_last(agent);
  }
  return r;
}

static GLECMA_Result typed_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle value,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  uint64_t index;
  if (glecma_key_numeric(glecma_hv(agent, key), &index)) {
    if (glecma_hv(agent, receiver) == glecma_hv(agent, object)) {
      return set_element(agent, object, index, value, out, failure); // the conversion runs for an invalid index too
    }
    if (!is_valid(agent, object, index)) {
      return glecma_done_boolean(out, true, failure);
    }
  }
  return glecma_ordinary_set(agent, object, key, value, receiver, out, failure);
}

static GLECMA_Result typed_delete_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  uint64_t index;
  return glecma_key_numeric(glecma_hv(agent, key), &index)
      ? glecma_done_boolean(out, !is_valid(agent, object, index), failure)
      : glecma_ordinary_delete_property(agent, object, key, out, failure);
}

static const GLECMA_ObjectMethods typed_array_methods = {
    (uint32_t)sizeof(GLECMA_ObjectMethods),
    0u,
    glecma_ordinary_get_prototype_of,
    glecma_ordinary_set_prototype_of,
    glecma_ordinary_is_extensible,
    typed_prevent_extensions,
    typed_get_own_property,
    typed_define_own_property,
    typed_has_property,
    typed_get,
    typed_set,
    typed_delete_property,
    glecma_indexed_own_property_keys,
    NULL,
    NULL,
};
static const GLECMA_ObjectMethods data_view_methods = {
    (uint32_t)sizeof(GLECMA_ObjectMethods),
    0u,
    glecma_ordinary_get_prototype_of,
    glecma_ordinary_set_prototype_of,
    glecma_ordinary_is_extensible,
    glecma_ordinary_prevent_extensions,
    glecma_ordinary_get_own_property,
    glecma_ordinary_define_own_property,
    glecma_ordinary_has_property,
    glecma_ordinary_get,
    glecma_ordinary_set,
    glecma_ordinary_delete_property,
    glecma_ordinary_own_property_keys,
    NULL,
    NULL,
};
static const GLECMA_ObjectTypeIdentity typed_array_identity = {0, 0, "lang-ecmascript typed array", 1};
static const GLECMA_ObjectTypeIdentity data_view_identity = {0, 0, "lang-ecmascript data view", 1};

GLECMA_Result glecma_view_types_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  GLECMA_Result r = GLECMA_OK;
  if (agent->typed_array_type == 0) {
    r = glecma_object_type_register_entry(agent, &typed_array_identity, &typed_array_methods, NULL,
        &agent->typed_array_type, failure);
  }
  if (r == GLECMA_OK && agent->data_view_type == 0) {
    r = glecma_object_type_register_entry(agent, &data_view_identity, &data_view_methods, NULL, &agent->data_view_type,
        failure);
  }
  return r;
}

/* ---- Making one -------------------------------------------------------------------------------------------------------- */

static GLECMA_Result create(GLECMA_Agent * agent, uint32_t type, const GRHEAP_Type * heap_type, GLECMA_Handle proto,
    ViewTail tail, GLECMA_Handle buffer, GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Handle object = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_object_alloc(agent, type, heap_type, sizeof(ViewTail), proto, &object, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = glecma_cell_of(glecma_hv(agent, object));
  ViewTail * t = glecma_object_tail(cell);
  t->byte_offset = tail.byte_offset;
  t->length = tail.length;
  t->kind = tail.kind;
  glecma_store(agent, cell, &t->buffer, glecma_hv(agent, buffer)); // read after the allocation, which may have moved it
  *out = object;
  return GLECMA_OK;
}

GLECMA_Result glecma_typed_array_create(GLECMA_Agent * agent, GLECMA_Handle proto, GLECMA_ElementKind kind,
    GLECMA_Handle buffer, uint64_t byte_offset, uint64_t length, GLECMA_Handle * out, GLECMA_Failure * failure) {
  const ViewTail tail = {GLECMA_UNDEFINED, byte_offset, length, (uint64_t)kind};
  return create(agent, agent->typed_array_type, &typed_array_type, proto, tail, buffer, out, failure);
}

GLECMA_Result glecma_data_view_create(GLECMA_Agent * agent, GLECMA_Handle proto, GLECMA_Handle buffer,
    uint64_t byte_offset, uint64_t length, GLECMA_Handle * out, GLECMA_Failure * failure) {
  const ViewTail tail = {GLECMA_UNDEFINED, byte_offset, length, (uint64_t)GLECMA_KIND_COUNT};
  return create(agent, agent->data_view_type, &data_view_type, proto, tail, buffer, out, failure);
}
