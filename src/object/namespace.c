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
 * The module namespace exotic object (object/namespace.h).
 */

#include <stdlib.h>

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/namespace.h"

#include <ghoti.io/runtime-heap/type.h>

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/function.h"
#include "object/islots.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "string/str.h"
#include "value/equal.h"
#include "value/value.h"

static void namespace_trace(GRHEAP_Tracer * tracer, void * payload) {
  glecma_object_trace_common(tracer, payload); // the internal slots are properties of the object
}

// Every word is a traced reference, which an image carries itself.
static GRHEAP_Result namespace_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result namespace_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type namespace_heap_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript module namespace",
    GLECMA_OBJECT_HEADER, namespace_trace, NULL, NULL, namespace_snapshot, namespace_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_namespace_heap_type(void) {
  return &namespace_heap_type;
}

/* The exports' key words and their number; false for an object without them (one of another type). */
static const GLECMA_Value * exports_of(const GLECMA_Agent * agent, GLECMA_Value object, uint32_t * count) {
  GLECMA_Value list = GLECMA_UNDEFINED;
  *count = 0;
  if (!glecma_islot_get(agent, object, GLECMA_ISLOT_NAMESPACE_EXPORTS, &list) || !glecma_value_is_object(list)) {
    return NULL;
  }
  return glecma_slots_value_words(list, count);
}

/* The place of `key` among the exports; false when it is no export. A key word is an interned atom or an index, so
 * equal keys are equal words. */
static bool export_index(const GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, uint32_t * out) {
  GLECMA_Value ov = GLECMA_UNDEFINED, kv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, object, &ov);
  (void)glecma_handle_get(agent, key, &kv);
  uint32_t count = 0;
  const GLECMA_Value * words = exports_of(agent, ov, &count);
  // The names are sorted by code unit; a scan is what a lookup costs until a measurement asks for more.
  for (uint32_t i = 0; i < count; i++) {
    if (words[i] == kv) {
      *out = i;
      return true;
    }
  }
  return false;
}

static bool is_symbol_key(const GLECMA_Agent * agent, GLECMA_Handle key) {
  GLECMA_Value kv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, key, &kv);
  return glecma_key_is_symbol(kv);
}

/* The binding of export `index` (clause 10.4.6.8 steps 4 to 12), in a handle of the top scope; a binding in its
 * temporal dead zone throws the ReferenceError. */
static GLECMA_Result read_binding(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, uint32_t index,
    GLECMA_Handle * out_value, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Value ov = GLECMA_UNDEFINED, record = GLECMA_UNDEFINED, id = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, object, &ov);
  (void)glecma_islot_get(agent, ov, GLECMA_ISLOT_NAMESPACE_RECORD, &record);
  (void)glecma_islot_get(agent, ov, GLECMA_ISLOT_NAMESPACE_RESOLVER, &id);
  const uint32_t resolver = glecma_value_is_number(id) ? (uint32_t)glecma_number_value(id) : UINT32_MAX;
  if (resolver >= agent->binding_resolver_count) {
    return glecma_object_invalid(failure, "The namespace object's binding resolver is not registered");
  }
  GLECMA_Handle held;
  GLECMA_Result r = glecma_handle_new(agent, record, &held, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_BindingState state = GLECMA_BINDING_VALUE;
  *out_value = GLECMA_NO_HANDLE;
  r = agent->binding_resolvers[resolver].resolver->read(agent, agent->binding_resolvers[resolver].context, held, key,
      index, &state, out_value, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (state == GLECMA_BINDING_UNINITIALIZED) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_BINDING_NOT_INITIALIZED, NULL, failure);
  }
  return glecma_done_boolean(out, true, failure);
}

static GLECMA_Result namespace_get_prototype_of(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  (void)object;
  return glecma_done_value(agent, out, GLECMA_NULL, failure);
}

// SetImmutablePrototype (clause 10.4.7.2): only the prototype the object has, null, is accepted.
static GLECMA_Result namespace_set_prototype_of(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle proto,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)object;
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, proto, &v);
  return glecma_done_boolean(out, v == GLECMA_NULL, failure);
}

static GLECMA_Result namespace_is_extensible(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  (void)agent;
  (void)object;
  return glecma_done_boolean(out, false, failure);
}

static GLECMA_Result namespace_prevent_extensions(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  (void)agent;
  (void)object;
  return glecma_done_boolean(out, true, failure);
}

static GLECMA_Result namespace_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (is_symbol_key(agent, key)) {
    return glecma_ordinary_get_own_property(agent, object, key, out_desc, out, failure);
  }
  uint32_t index;
  if (!export_index(agent, object, key, &index)) {
    return glecma_done_boolean(out, false, failure);
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle value;
  r = read_binding(agent, object, key, index, &value, out, failure);
  if (r == GLECMA_OK && out->completion == GLECMA_DONE) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, value, &v);
    (void)glecma_handle_set(agent, out_desc->value, v);
    out_desc->fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    out_desc->writable = true;
    out_desc->enumerable = true;
    out_desc->configurable = false;
  }
  (void)glecma_scope_close(agent);
  return r;
}

// [[DefineOwnProperty]] (clause 10.4.6.6): accepted only when it changes nothing.
static GLECMA_Result namespace_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (is_symbol_key(agent, key)) {
    return glecma_ordinary_define_own_property(agent, object, key, desc, out, failure);
  }
  uint32_t index;
  if (!export_index(agent, object, key, &index)) {
    return glecma_done_boolean(out, false, failure);
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle value;
  r = read_binding(agent, object, key, index, &value, out, failure); // step 2: current, which the binding can refuse
  if (r == GLECMA_OK && out->completion == GLECMA_DONE) {
    bool accepted = !((desc->fields & GLECMA_DESC_CONFIGURABLE) != 0 && desc->configurable) &&
        !((desc->fields & GLECMA_DESC_ENUMERABLE) != 0 && !desc->enumerable) && !glecma_desc_is_accessor(desc) &&
        !((desc->fields & GLECMA_DESC_WRITABLE) != 0 && !desc->writable);
    if (accepted && (desc->fields & GLECMA_DESC_VALUE) != 0) {
      accepted = glecma_same_value(glecma_hv(agent, value), glecma_hv(agent, desc->value));
    }
    r = glecma_done_boolean(out, accepted, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

static GLECMA_Result namespace_has_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (is_symbol_key(agent, key)) {
    return glecma_ordinary_has_property(agent, object, key, out, failure);
  }
  uint32_t index;
  return glecma_done_boolean(out, export_index(agent, object, key, &index), failure);
}

static GLECMA_Result namespace_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (is_symbol_key(agent, key)) {
    return glecma_ordinary_get(agent, object, key, receiver, out, failure);
  }
  uint32_t index;
  if (!export_index(agent, object, key, &index)) {
    return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle value;
  r = read_binding(agent, object, key, index, &value, out, failure);
  if (r == GLECMA_OK && out->completion == GLECMA_DONE) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, value, &v);
    r = glecma_done_value(agent, out, v, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

static GLECMA_Result namespace_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle value,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)agent;
  (void)object;
  (void)key;
  (void)value;
  (void)receiver;
  return glecma_done_boolean(out, false, failure);
}

static GLECMA_Result namespace_delete_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (is_symbol_key(agent, key)) {
    return glecma_ordinary_delete_property(agent, object, key, out, failure);
  }
  uint32_t index;
  return glecma_done_boolean(out, !export_index(agent, object, key, &index), failure);
}

// [[OwnPropertyKeys]] (clause 10.4.6.11): the exports in their sorted order, then the object's own keys (the symbols).
static GLECMA_Result namespace_own_property_keys(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Outcome ordinary = GLECMA_OUTCOME_INIT;
  GLECMA_Handle list = GLECMA_NO_HANDLE;
  r = glecma_outcome_prepare(agent, &ordinary, failure);
  if (r == GLECMA_OK) {
    r = glecma_ordinary_own_property_keys(agent, object, &ordinary, failure);
  }
  uint32_t length = 0, extra = 0;
  if (r == GLECMA_OK) {
    GLECMA_Value ov = GLECMA_UNDEFINED, l = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, object, &ov);
    (void)exports_of(agent, ov, &length);
    (void)glecma_handle_get(agent, ordinary.value, &l);
    (void)glecma_slots_value_words(l, &extra);
    r = glecma_slots_new(agent, length + extra, &list, failure);
  }
  for (uint32_t i = 0; r == GLECMA_OK && i < length + extra; i++) {
    GLECMA_Value from = GLECMA_UNDEFINED;
    uint32_t n = 0;
    const GLECMA_Value * words;
    if (i < length) {
      (void)glecma_handle_get(agent, object, &from);
      words = exports_of(agent, from, &n);
    }
    else {
      (void)glecma_handle_get(agent, ordinary.value, &from);
      words = glecma_slots_value_words(from, &n);
    }
    r = glecma_slots_set(agent, list, i, words[i < length ? i : i - length]);
  }
  if (r == GLECMA_OK) {
    r = glecma_done_value(agent, out, glecma_hv(agent, list), failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

static const GLECMA_ObjectMethods namespace_methods = {
    (uint32_t)sizeof(GLECMA_ObjectMethods),
    0u,
    namespace_get_prototype_of,
    namespace_set_prototype_of,
    namespace_is_extensible,
    namespace_prevent_extensions,
    namespace_get_own_property,
    namespace_define_own_property,
    namespace_has_property,
    namespace_get,
    namespace_set,
    namespace_delete_property,
    namespace_own_property_keys,
    NULL,
    NULL,
};
static const GLECMA_ObjectTypeIdentity namespace_identity = {0, 0, "lang-ecmascript module namespace", 1};

GLECMA_Result glecma_namespace_type_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  if (agent->namespace_type != 0) {
    return GLECMA_OK;
  }
  return glecma_object_type_register_entry(agent, &namespace_identity, &namespace_methods, NULL, &agent->namespace_type,
      failure);
}

bool glecma_value_is_namespace(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_object(v) && glecma_methods_of(agent, v) == &namespace_methods;
}

GLECMA_Result glecma_binding_resolver_register(GLECMA_Agent * agent, const GLECMA_BindingResolver * resolver,
    void * context, uint32_t * out_id, GLECMA_Failure * failure) {
  if (agent == NULL || resolver == NULL || out_id == NULL || resolver->size != sizeof(GLECMA_BindingResolver) ||
      resolver->read == NULL) {
    return glecma_object_invalid(failure, "An incomplete binding resolver");
  }
  if (agent->binding_resolver_count >= GLECMA_BINDING_RESOLVERS_MAX) {
    return GLECMA_ERR_LIMIT;
  }
  agent->binding_resolvers[agent->binding_resolver_count].resolver = resolver;
  agent->binding_resolvers[agent->binding_resolver_count].context = context;
  *out_id = agent->binding_resolver_count++;
  return GLECMA_OK;
}

/* Whether the string `a` comes before `b` in the order of their code units (the order of %Array.prototype.sort% with
 * the default comparison). */
static bool units_before(GLECMA_Value a, GLECMA_Value b) {
  const uint32_t n = (uint32_t)glecma_string_value_length(a), m = (uint32_t)glecma_string_value_length(b);
  for (uint32_t i = 0; i < n && i < m; i++) {
    const uint16_t x = glecma_string_value_unit_at(a, i), y = glecma_string_value_unit_at(b, i);
    if (x != y) {
      return x < y;
    }
  }
  return n < m;
}

GLECMA_Result glecma_namespace_create(GLECMA_Agent * agent, uint32_t resolver, GLECMA_Handle record,
    const GLECMA_Handle * names, uint32_t count, GLECMA_Handle * out, GLECMA_Failure * failure) {
  if (agent == NULL || out == NULL || (names == NULL && count != 0) || resolver >= agent->binding_resolver_count) {
    return glecma_object_invalid(failure, "A namespace object needs its names and a registered resolver");
  }
  GLECMA_Result r = glecma_namespace_type_register(agent, failure);
  uint32_t * order = count != 0 ? malloc((size_t)count * sizeof *order) : NULL;
  if (r == GLECMA_OK && count != 0 && order == NULL) {
    r = GLECMA_ERR_OOM;
  }
  // The sorted order (clause 10.4.6.12 step 6): an insertion sort, the words read anew for each comparison.
  for (uint32_t i = 0; r == GLECMA_OK && i < count; i++) {
    GLECMA_Value name = GLECMA_UNDEFINED;
    if (glecma_handle_get(agent, names[i], &name) != GLECMA_OK || !glecma_value_is_string(name)) {
      r = glecma_object_invalid(failure, "An export name is a String");
      break;
    }
    uint32_t j = i;
    for (; j > 0; j--) {
      GLECMA_Value other = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, names[order[j - 1]], &other);
      if (!units_before(name, other)) {
        break;
      }
      order[j] = order[j - 1];
    }
    order[j] = i;
  }
  GLECMA_Handle list = GLECMA_NO_HANDLE, id = GLECMA_NO_HANDLE, tag = GLECMA_NO_HANDLE, tag_value = GLECMA_NO_HANDLE,
      object = GLECMA_NO_HANDLE, held = GLECMA_NO_HANDLE;
  if (r == GLECMA_OK) {
    r = glecma_object_alloc(agent, agent->namespace_type, &namespace_heap_type, 0, GLECMA_NO_HANDLE, &object, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, count, &list, failure);
  }
  for (uint32_t i = 0; r == GLECMA_OK && i < count; i++) {
    // A scope for each: a module may export more names than one scope holds handles.
    GLECMA_Handle key;
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    r = glecma_key_from_string(agent, names[order[i]], &key, failure);
    if (r == GLECMA_OK) {
      GLECMA_Value k = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, key, &k);
      r = glecma_slots_set(agent, list, i, k);
    }
    (void)glecma_scope_close(agent);
  }
  free(order);
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, object, GLECMA_ISLOT_NAMESPACE_EXPORTS, list, failure);
  }
  if (r == GLECMA_OK) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, record, &v);
    r = glecma_handle_new(agent, v, &held, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, object, GLECMA_ISLOT_NAMESPACE_RECORD, held, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, glecma_number((double)resolver), &id, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, object, GLECMA_ISLOT_NAMESPACE_RESOLVER, id, failure);
  }
  // %Symbol.toStringTag% (clause 28.3.1): "Module", not writable, enumerable or configurable.
  if (r == GLECMA_OK) {
    r = glecma_symbol_well_known(agent, GLECMA_WELL_KNOWN_TO_STRING_TAG, &tag, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_string_from_latin1(agent, (const uint8_t *)"Module", 6, &tag_value, failure);
  }
  if (r == GLECMA_OK) {
    const GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                             GLECMA_DESC_CONFIGURABLE,
        false, false, false, tag_value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    r = glecma_outcome_prepare(agent, &o, failure);
    if (r == GLECMA_OK) {
      // Applied as to an extensible object: the namespace object itself answers that it is not one, which is what
      // keeps a later define of a new symbol out.
      r = glecma_validate_and_apply(agent, object, tag, true, &d, NULL, &o, failure);
    }
    if (r == GLECMA_OK && (o.completion != GLECMA_DONE || !o.boolean)) {
      r = GLECMA_ERR_INTERNAL;
    }
  }
  if (r == GLECMA_OK) {
    *out = object;
  }
  return r;
}
