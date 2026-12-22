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
 * Array exotic objects (array.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/array.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "interp/convert.h"
#include "key/key.h"
#include "object/function.h"
#include "object/methods.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "value/value.h"

#include <math.h>

/* The key `length`, a handle in the open scope. */
static GLECMA_Result length_key(GLECMA_Agent * agent, GLECMA_Handle * out, GLECMA_Failure * failure) {
  return glecma_key_from_latin1(agent, (const uint8_t *)"length", 6, out, failure);
}

static bool key_is_length(GLECMA_Agent * agent, GLECMA_Handle key) {
  GLECMA_Handle length;
  if (glecma_scope_open(agent, NULL) != GLECMA_OK) {
    return false;
  }
  bool same = false;
  if (length_key(agent, &length, NULL) == GLECMA_OK) {
    GLECMA_Value a = GLECMA_UNDEFINED, b = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, key, &a);
    (void)glecma_handle_get(agent, length, &b);
    same = a == b;
  }
  (void)glecma_scope_close(agent);
  return same;
}

/* The length and whether it is writable, read from the own property. */
static GLECMA_Result read_length(GLECMA_Agent * agent, GLECMA_Handle array, double * length, bool * writable,
    GLECMA_Failure * failure) {
  GLECMA_Handle key;
  GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result r = length_key(agent, &key, failure);
  if (r == GLECMA_OK) {
    r = glecma_desc_prepare(agent, &d, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &o, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_ordinary_get_own_property(agent, array, key, &d, &o, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, d.value, &v);
  *length = glecma_value_is_number(v) ? glecma_number_value(v) : 0.0;
  *writable = d.writable;
  return GLECMA_OK;
}

/* Defines the length as an ordinary data property: `value` (a Number) when `with_value`, and writable when `set_writable`. */
static GLECMA_Result define_length(GLECMA_Agent * agent, GLECMA_Handle array, double value, bool with_value,
    bool set_writable, bool writable, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Handle key, v = GLECMA_NO_HANDLE;
  GLECMA_Result r = length_key(agent, &key, failure);
  if (r == GLECMA_OK && with_value) {
    r = glecma_handle_new(agent, glecma_number(value), &v, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_PropertyDescriptor d = {(with_value ? GLECMA_DESC_VALUE : 0u) | (set_writable ? GLECMA_DESC_WRITABLE : 0u), writable,
      false, false, v, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  return glecma_ordinary_define_own_property(agent, array, key, &d, out, failure);
}

/* ArraySetLength (clause 10.4.2.4) for a descriptor whose value was converted: `new_length` is its ToUint32. */
static GLECMA_Result array_set_length(GLECMA_Agent * agent, GLECMA_Handle array, const GLECMA_PropertyDescriptor * desc,
    double new_length, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  double old_length;
  bool old_writable;
  GLECMA_Result r = read_length(agent, array, &old_length, &old_writable, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  bool has_writable = (desc->fields & GLECMA_DESC_WRITABLE) != 0;
  if ((desc->fields & (GLECMA_DESC_GET | GLECMA_DESC_SET | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE)) != 0 &&
      ((desc->fields & (GLECMA_DESC_GET | GLECMA_DESC_SET)) != 0 || desc->enumerable || desc->configurable)) {
    return glecma_done_boolean(out, false, failure); // `length` is not configurable, not enumerable, not an accessor
  }
  if (new_length >= old_length) {
    return define_length(agent, array, new_length, true, has_writable, desc->writable, out, failure);
  }
  if (!old_writable) {
    return glecma_done_boolean(out, false, failure);
  }
  bool new_writable = !has_writable || desc->writable;
  // Step 15: the length first, still writable, so that the deletions below can stop it part way.
  r = define_length(agent, array, new_length, true, true, true, out, failure);
  if (r != GLECMA_OK || !out->boolean) {
    return r;
  }
  GLECMA_Outcome keys = GLECMA_OUTCOME_INIT;
  r = glecma_outcome_prepare(agent, &keys, failure);
  if (r == GLECMA_OK) {
    r = glecma_ordinary_own_property_keys(agent, array, &keys, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value list = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, keys.value, &list);
  uint32_t n = 0;
  (void)glecma_slots_value_words(list, &n);
  for (uint32_t i = n; i > 0; i--) {
    GLECMA_Result s = glecma_scope_open(agent, failure);
    if (s != GLECMA_OK) {
      return s;
    }
    (void)glecma_handle_get(agent, keys.value, &list);
    const GLECMA_Value * words = glecma_slots_value_words(list, &n);
    GLECMA_Value kw = words[i - 1u];
    if (!glecma_key_is_array_index(kw) || (double)glecma_key_index(kw) < new_length) {
      (void)glecma_scope_close(agent);
      if (glecma_key_is_array_index(kw)) {
        break;
      }
      continue;
    }
    GLECMA_Handle kh;
    GLECMA_Outcome del = GLECMA_OUTCOME_INIT;
    s = glecma_handle_new(agent, kw, &kh, failure);
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &del, failure);
    }
    if (s == GLECMA_OK) {
      s = glecma_ordinary_delete_property(agent, array, kh, &del, failure);
    }
    if (s != GLECMA_OK) {
      (void)glecma_scope_close(agent);
      return s;
    }
    bool deleted = del.completion == GLECMA_DONE && del.boolean;
    uint64_t index = glecma_key_index(kw);
    (void)glecma_scope_close(agent);
    if (!deleted) {
      // A property that cannot be deleted stops the truncation just above it (step 17.d.i).
      r = define_length(agent, array, (double)index + 1.0, true, !new_writable, false, out, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      return glecma_done_boolean(out, false, failure);
    }
  }
  if (!new_writable) {
    r = define_length(agent, array, 0.0, false, true, false, out, failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  return glecma_done_boolean(out, true, failure);
}

static GLECMA_Result array_define_own_property(GLECMA_Agent * agent, GLECMA_Handle array, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Value kw = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, key, &kw);
  if (key_is_length(agent, key)) {
    if ((desc->fields & GLECMA_DESC_VALUE) == 0) {
      return glecma_ordinary_define_own_property(agent, array, key, desc, out, failure); // step 1
    }
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, desc->value, &v);
    double number;
    if (glecma_value_is_object(v) || glecma_fast_to_number(v, &number) != GLECMA_CONV_DONE) {
      // ToNumber of an object (or a Symbol or BigInt, which throw) runs script or throws: the routine does it.
      GLECMA_Handle descriptor;
      GLECMA_Result r = glecma_from_property_descriptor(agent, desc, GLECMA_NO_HANDLE, &descriptor, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      const GLECMA_Handle args[2] = {array, descriptor};
      return glecma_delegate_routine(agent, out, GLECMA_ROUTINE_ARRAY_SET_LENGTH, 2, args, NULL, failure);
    }
    double clamped = (number != number || isinf(number)) ? 0.0 : trunc(number);
    double modulo = fmod(clamped, 4294967296.0) + 0.0; // ToUint32 has no -0
    if (modulo < 0.0) {
      modulo += 4294967296.0;
    }
    if (modulo != number) {
      return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_INVALID_ARRAY_LENGTH, NULL, failure);
    }
    return array_set_length(agent, array, desc, modulo, out, failure);
  }
  if (glecma_key_is_array_index(kw)) {
    double old_length;
    bool writable;
    GLECMA_Result r = read_length(agent, array, &old_length, &writable, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    double index = (double)glecma_key_index(kw);
    if (index >= old_length && !writable) {
      return glecma_done_boolean(out, false, failure);
    }
    r = glecma_ordinary_define_own_property(agent, array, key, desc, out, failure);
    if (r != GLECMA_OK || out->completion != GLECMA_DONE || !out->boolean || index < old_length) {
      return r;
    }
    return define_length(agent, array, index + 1.0, true, false, false, out, failure);
  }
  return glecma_ordinary_define_own_property(agent, array, key, desc, out, failure);
}

static const GLECMA_ObjectMethods array_methods = {
    (uint32_t)sizeof(GLECMA_ObjectMethods),
    0u,
    glecma_ordinary_get_prototype_of,
    glecma_ordinary_set_prototype_of,
    glecma_ordinary_is_extensible,
    glecma_ordinary_prevent_extensions,
    glecma_ordinary_get_own_property,
    array_define_own_property,
    glecma_ordinary_has_property,
    glecma_ordinary_get,
    glecma_ordinary_set,
    glecma_ordinary_delete_property,
    glecma_ordinary_own_property_keys,
    NULL,
    NULL,
};
static const GLECMA_ObjectTypeIdentity array_identity = {0, 0, "lang-ecmascript array", 1};

GLECMA_Result glecma_array_type_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  if (agent->array_type != 0) {
    return GLECMA_OK;
  }
  return glecma_object_type_register_entry(agent, &array_identity, &array_methods, NULL, &agent->array_type, failure);
}

bool glecma_value_is_array(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_object(v) && glecma_methods_of(agent, v) == &array_methods;
}

GLECMA_Result glecma_array_create(GLECMA_Agent * agent, uint32_t length, GLECMA_Handle proto, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_object_new(agent, agent->array_type, proto, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle key, v;
  r = length_key(agent, &key, failure);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, glecma_number((double)length), &v, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      true, false, false, v, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  r = glecma_outcome_prepare(agent, &o, failure);
  if (r == GLECMA_OK) {
    r = glecma_ordinary_define_own_property(agent, *out, key, &d, &o, failure);
  }
  return r;
}

GLECMA_Result glecma_array_length(GLECMA_Agent * agent, GLECMA_Handle array, uint32_t * out, GLECMA_Failure * failure) {
  double length;
  bool writable;
  GLECMA_Result r = read_length(agent, array, &length, &writable, failure);
  *out = (uint32_t)length;
  return r;
}

GLECMA_Result glecma_array_append(GLECMA_Agent * agent, GLECMA_Handle array, GLECMA_Handle value, bool hole,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  double length;
  bool writable;
  GLECMA_Result r = read_length(agent, array, &length, &writable, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (length >= 4294967295.0) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_INVALID_ARRAY_LENGTH, NULL, failure);
  }
  if (hole) {
    return define_length(agent, array, length + 1.0, true, false, false, out, failure);
  }
  GLECMA_Handle key;
  r = glecma_key_from_uint64(agent, (uint64_t)length, &key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  return glecma_op_create_data_property_or_throw(agent, array, key, value, out, failure);
}

/* The fast path of Array.prototype.push for one value (builtins.def): every condition is read before the one write. */
GLECMA_Result glecma_array_fast_push(GLECMA_Agent * agent, GLECMA_Handle array, GLECMA_Handle value, bool * taken,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  *taken = false;
  GLECMA_Value a = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, array, &a);
  if (!glecma_value_is_array(agent, a) || !glecma_object_fast_append_ok(agent, a)) {
    return GLECMA_OK;
  }
  double length;
  bool writable;
  GLECMA_Result r = read_length(agent, array, &length, &writable, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!writable || length >= 4294967295.0) {
    return GLECMA_OK; // the general path throws, with its own message
  }
  *taken = true;
  r = glecma_array_append(agent, array, value, false, out, failure);
  if (r == GLECMA_OK && out->completion == GLECMA_DONE) {
    r = glecma_done_value(agent, out, glecma_number(length + 1.0), failure);
  }
  return r;
}
