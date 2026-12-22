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
 * String exotic objects (string_object.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/string_object.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/islots.h"
#include "object/methods.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "string/str.h"
#include "value/equal.h"
#include "value/value.h"

/* The string the object holds, as a word (read now, used before the next collection point). */
static bool data_of(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value * out) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (!glecma_islot_get(agent, object, GLECMA_ISLOT_STRING_DATA, &v) || !glecma_value_is_string(v)) {
    return false;
  }
  *out = v;
  return true;
}

/* The code unit index `key` names when it is one of the object's own indices (clause 10.4.3.5 steps 2 to 8). */
static bool string_index(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, uint32_t * out) {
  GLECMA_Value ov = GLECMA_UNDEFINED, kv = GLECMA_UNDEFINED, s = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, object, &ov) != GLECMA_OK || glecma_handle_get(agent, key, &kv) != GLECMA_OK ||
      !glecma_key_is_index(kv) || !data_of(agent, ov, &s)) {
    return false;
  }
  uint64_t index = glecma_key_index(kv);
  if (index >= (uint64_t)glecma_string_value_length(s)) {
    return false;
  }
  *out = (uint32_t)index;
  return true;
}

// StringGetOwnProperty (clause 10.4.3.5) after the ordinary lookup found nothing.
static GLECMA_Result string_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_ordinary_get_own_property(agent, object, key, out_desc, out, failure);
  uint32_t index;
  if (r != GLECMA_OK || out->completion != GLECMA_DONE || out->boolean || !string_index(agent, object, key, &index)) {
    return r;
  }
  GLECMA_Value ov = GLECMA_UNDEFINED, s = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, object, &ov);
  (void)data_of(agent, ov, &s);
  uint16_t unit = glecma_string_value_unit_at(s, index);
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle ch;
  r = glecma_string_from_utf16(agent, &unit, 1, &ch, failure);
  if (r == GLECMA_OK) {
    GLECMA_Value cv = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, ch, &cv);
    (void)glecma_handle_set(agent, out_desc->value, cv);
    out_desc->fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    out_desc->writable = false;
    out_desc->enumerable = true;
    out_desc->configurable = false;
    r = glecma_done_boolean(out, true, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

// The [[DefineOwnProperty]] of clause 10.4.3.2: an index of the string is read-only, so a descriptor is accepted only
// when it changes nothing (IsCompatiblePropertyDescriptor against the non-writable, enumerable, non-configurable
// data property of the code unit).
static GLECMA_Result string_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  uint32_t index;
  if (!string_index(agent, object, key, &index)) {
    return glecma_ordinary_define_own_property(agent, object, key, desc, out, failure);
  }
  bool compatible = true;
  if (glecma_desc_is_accessor(desc)) {
    compatible = false;
  }
  if ((desc->fields & GLECMA_DESC_CONFIGURABLE) != 0 && desc->configurable) {
    compatible = false;
  }
  if ((desc->fields & GLECMA_DESC_ENUMERABLE) != 0 && !desc->enumerable) {
    compatible = false;
  }
  if ((desc->fields & GLECMA_DESC_WRITABLE) != 0 && desc->writable) {
    compatible = false;
  }
  if (compatible && (desc->fields & GLECMA_DESC_VALUE) != 0) {
    GLECMA_Value ov = GLECMA_UNDEFINED, s = GLECMA_UNDEFINED, v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, object, &ov);
    (void)data_of(agent, ov, &s);
    (void)glecma_handle_get(agent, desc->value, &v);
    compatible = glecma_value_is_string(v) && glecma_string_value_length(v) == 1u &&
        glecma_string_value_unit_at(v, 0) == glecma_string_value_unit_at(s, index);
  }
  return glecma_done_boolean(out, compatible, failure);
}

// [[OwnPropertyKeys]] (clause 10.4.3.3): the indices of the string, then the object's own keys in the ordinary order
// (its integer indices past the string, ascending, then its strings, then its symbols).
GLECMA_Result glecma_string_object_own_keys_polled(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle * out_keys,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_Value s = GLECMA_UNDEFINED;
  if (!data_of(agent, glecma_hv(agent, object), &s)) {
    return glecma_object_own_keys_polled(agent, object, out_keys, poll, failure);
  }
  const uint32_t length = glecma_string_value_length(s);
  GLECMA_Handle list = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &list, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Handle ordinary = GLECMA_NO_HANDLE, made = GLECMA_NO_HANDLE;
  r = glecma_object_own_keys_polled(agent, object, &ordinary, poll, failure);
  uint32_t extra = 0;
  if (r == GLECMA_OK) {
    (void)glecma_slots_value_words(glecma_hv(agent, ordinary), &extra);
    r = glecma_slots_new(agent, length + extra, &made, failure);
  }
  bool going = true;
  for (uint32_t i = 0; r == GLECMA_OK && going && i < length + extra;) {
    const uint32_t from = i, end = length + extra - i > GLECMA_WORK_CHUNK ? i + GLECMA_WORK_CHUNK : length + extra;
    for (; i < end; i++) {
      GLECMA_Value k = i < length ? glecma_key_of_index(i)
                                  : glecma_slots_value_words(glecma_hv(agent, ordinary), &extra)[i - length];
      (void)glecma_slots_set(agent, made, i, k);
    }
    going = glecma_work_report(poll, end - from);
  }
  if (r == GLECMA_OK && !going) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
    r = GLECMA_ERR_LIMIT;
  }
  if (r == GLECMA_OK) {
    (void)glecma_handle_set(agent, list, glecma_hv(agent, made));
    *out_keys = list;
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
  }
  return r;
}

uint32_t glecma_string_object_own_key_count(const GLECMA_Agent * agent, GLECMA_Value object) {
  GLECMA_Value s = GLECMA_UNDEFINED;
  return glecma_object_own_key_count(object) + (data_of(agent, object, &s) ? glecma_string_value_length(s) : 0u);
}

static GLECMA_Result string_own_property_keys(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Handle keys = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_string_object_own_keys_polled(agent, object, &keys, NULL, failure);
  if (r == GLECMA_OK) {
    r = glecma_done_value(agent, out, glecma_hv(agent, keys), failure);
    glecma_handle_drop_last(agent);
  }
  return r;
}

static const GLECMA_ObjectMethods string_methods = {
    (uint32_t)sizeof(GLECMA_ObjectMethods),
    0u,
    glecma_ordinary_get_prototype_of,
    glecma_ordinary_set_prototype_of,
    glecma_ordinary_is_extensible,
    glecma_ordinary_prevent_extensions,
    string_get_own_property,
    string_define_own_property,
    glecma_ordinary_has_property,
    glecma_ordinary_get,
    glecma_ordinary_set,
    glecma_ordinary_delete_property,
    string_own_property_keys,
    NULL,
    NULL,
};
static const GLECMA_ObjectTypeIdentity string_identity = {0, 0, "lang-ecmascript string object", 1};

GLECMA_Result glecma_string_object_type_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  if (agent->string_object_type != 0) {
    return GLECMA_OK;
  }
  return glecma_object_type_register_entry(agent, &string_identity, &string_methods, NULL, &agent->string_object_type,
      failure);
}

bool glecma_value_is_string_object(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_object(v) && glecma_methods_of(agent, v) == &string_methods;
}

GLECMA_Result glecma_string_object_create(GLECMA_Agent * agent, GLECMA_Handle value, GLECMA_Handle proto,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_object_new(agent, agent->string_object_type, proto, out, failure);
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, *out, GLECMA_ISLOT_STRING_DATA, value, failure);
  }
  GLECMA_Handle key, v;
  GLECMA_Value sv = GLECMA_UNDEFINED;
  if (r == GLECMA_OK) {
    r = glecma_key_from_latin1(agent, (const uint8_t *)"length", 6, &key, failure);
  }
  if (r == GLECMA_OK) {
    (void)glecma_handle_get(agent, value, &sv);
    r = glecma_handle_new(agent, glecma_number((double)glecma_string_value_length(sv)), &v, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      false, false, false, v, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  r = glecma_outcome_prepare(agent, &o, failure);
  if (r == GLECMA_OK) {
    r = glecma_ordinary_define_own_property(agent, *out, key, &d, &o, failure);
  }
  return r;
}
