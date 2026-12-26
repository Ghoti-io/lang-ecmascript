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
#include "object/elements.h"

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

// Compares the text, with no handle and no atom: there is nothing to refuse.
static bool key_is_length(GLECMA_Agent * agent, GLECMA_Handle key) {
  static const char name[] = "length";
  GLECMA_Value k = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, key, &k);
  if (!glecma_value_is_string(k) || glecma_string_value_length(k) != 6u) {
    return false;
  }
  for (uint32_t i = 0; i < 6u; i++) {
    if (glecma_string_value_unit_at(k, i) != (uint16_t)name[i]) {
      return false;
    }
  }
  return true;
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
  const bool freeze = has_writable && !desc->writable;
  uint32_t few = 0;
  if (glecma_elements_truncate_few(agent, glecma_hv(agent, array), (uint32_t)old_length, (uint32_t)new_length, &few)) {
    r = define_length(agent, array, (double)few, true, freeze, false, out, failure);
    return r == GLECMA_OK ? glecma_done_boolean(out, (double)few == new_length, failure) : r;
  }
  if (glecma_elements_truncate_work(glecma_hv(agent, array), (uint64_t)new_length) > GLECMA_WORK_CHUNK) {
    // More than one interval's work: the routine's kernel does it, reporting as it goes.
    const GLECMA_Handle args[3] = {array, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    const GLECMA_Value words[3] = {GLECMA_UNDEFINED, glecma_number(new_length), glecma_value_from_bool(!freeze)};
    return glecma_delegate_routine(agent, out, GLECMA_ROUTINE_ARRAY_TRUNCATE, 3, args, words, failure);
  }
  return glecma_array_truncate(agent, array, new_length, freeze, NULL, out, failure);
}

GLECMA_Result glecma_array_truncate(GLECMA_Agent * agent, GLECMA_Handle array, double new_length, bool freeze,
    GLECMA_WorkPoll * poll, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  // The elements go before `length` is lowered, so that no element is ever past it, a run that ends in between included;
  // nothing runs between the two that could tell. Done again after a refusal, this answers the same.
  uint64_t reached = 0;
  if (!glecma_elements_truncate(agent, array, (uint64_t)new_length, &reached, poll)) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
    return GLECMA_ERR_LIMIT;
  }
  // An element that cannot be deleted stops the truncation just above it (step 17.d.i), and the answer is false.
  GLECMA_Result r = define_length(agent, array, (double)reached, true, freeze, false, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  return glecma_done_boolean(out, (double)reached == new_length, failure);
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
    if (index < old_length) {
      return glecma_ordinary_define_own_property(agent, array, key, desc, out, failure);
    }
    // Step 3.h after step 3.f with nothing between them that could be refused: a run that ended there would leave an
    // element past `length`.
    GLECMA_Handle length;
    r = length_key(agent, &length, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    r = glecma_ordinary_define_own_property(agent, array, key, desc, out, failure);
    if (r == GLECMA_OK && out->completion == GLECMA_DONE && out->boolean) {
      glecma_object_redefine_own_data(agent, glecma_hv(agent, array), glecma_hv(agent, length), glecma_number(index + 1.0));
    }
    return r;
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

bool glecma_array_fast_at(const GLECMA_Agent * agent, GLECMA_Value array, uint32_t index, GLECMA_Value * out_value,
    bool * out_past_end) {
  if (!glecma_array_is_plain(agent, array)) {
    return false;
  }
  GLECMA_Value length = GLECMA_UNDEFINED;
  bool writable = false;
  if (!glecma_object_own_data(agent, array, glecma_atom_peek_latin1(agent, (const uint8_t *)"length", 6), &length,
          &writable) || !glecma_value_is_number(length)) {
    return false;
  }
  *out_past_end = (double)index >= glecma_number_value(length);
  return *out_past_end || glecma_object_fast_get(agent, array, glecma_key_of_index(index), out_value);
}

bool glecma_array_is_plain(const GLECMA_Agent * agent, GLECMA_Value v) {
  return !agent->slow_paths_only && glecma_value_is_array(agent, v) &&
      (glecma_shape_of_object(v)->flags & GLECMA_SHAPE_WATCH_MASK) == 0;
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

/* ---- Runs of elements ---------------------------------------------------------------------------------------------- */

/* The array's `length` as its own data property, with no handle but the key's. False when it is not writable. */
static bool plain_length(GLECMA_Agent * agent, GLECMA_Value array, GLECMA_Value key, uint32_t * out) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  bool writable = false;
  if (!glecma_object_own_data(agent, array, key, &v, &writable) || !writable || !glecma_value_is_number(v)) {
    return false;
  }
  *out = (uint32_t)glecma_number_value(v);
  return true;
}

GLECMA_Result glecma_array_overwrite_run(GLECMA_Agent * agent, GLECMA_Handle target, uint32_t to, GLECMA_Handle source,
    uint32_t from, GLECMA_Handle value, uint32_t count, bool backward, uint32_t * out_done) {
  const GLECMA_Value t = glecma_hv(agent, target), s = source == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED : glecma_hv(agent, source);
  *out_done = 0;
  if (glecma_array_is_plain(agent, t) && (source == GLECMA_NO_HANDLE || glecma_array_is_plain(agent, s))) {
    *out_done = glecma_elements_overwrite_run(agent, t, to, s, from,
        value == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED : glecma_hv(agent, value), count, backward);
  }
  return GLECMA_OK;
}

GLECMA_Result glecma_array_append_run(GLECMA_Agent * agent, GLECMA_Handle target, uint32_t to, GLECMA_Handle source,
    uint32_t from, GLECMA_Handle value, uint32_t count, uint32_t want, uint32_t * out_done, GLECMA_Failure * failure) {
  *out_done = 0;
  const GLECMA_Value t = glecma_hv(agent, target);
  if (to == 0 || !glecma_value_is_array(agent, t) || !glecma_object_fast_append_ok(agent, t) ||
      glecma_elements_stats(t).length != to || (source != GLECMA_NO_HANDLE && !glecma_array_is_plain(agent, glecma_hv(agent, source)))) {
    return GLECMA_OK;
  }
  GLECMA_Handle key;
  uint32_t length = 0;
  GLECMA_Result r = length_key(agent, &key, failure);
  if (r != GLECMA_OK || !plain_length(agent, glecma_hv(agent, target), glecma_hv(agent, key), &length)) {
    return r;
  }
  r = glecma_elements_append_run(agent, target, source, from, value, count, want, out_done, failure);
  // No cell has to hear of a `length` stored by its slot, here or in the fast pop: the one that names a `length`
  // (array_prototype_initial) ended when the array's first element was added, which changed the length by a definition.
  if (r == GLECMA_OK && to + *out_done > length) {
    glecma_object_store_own_data(agent, glecma_hv(agent, target), glecma_hv(agent, key), glecma_number((double)(to + *out_done)));
  }
  return r;
}

/* The fast path of Array.prototype.pop: the last element is there and plain, so Get, DeletePropertyOrThrow and Set of the
 * length run nothing and cannot fail. */
GLECMA_Result glecma_array_fast_pop(GLECMA_Agent * agent, GLECMA_Handle array, bool * taken, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  *taken = false;
  GLECMA_Handle key;
  GLECMA_Result r = length_key(agent, &key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_Value a = glecma_hv(agent, array), k = glecma_hv(agent, key);
  uint32_t length = 0;
  if (!glecma_array_is_plain(agent, a) || !plain_length(agent, a, k, &length) || length == 0) {
    return GLECMA_OK;
  }
  const GLECMA_ElementFound f = glecma_elements_find(agent, a, length - 1u);
  if (!f.found || f.sparse) {
    return GLECMA_OK;
  }
  r = glecma_done_value(agent, out, glecma_elements_value(a, &f), failure);
  if (r == GLECMA_OK) {
    *taken = true;
    glecma_elements_remove(agent, a, &f);
    glecma_object_store_own_data(agent, a, k, glecma_number((double)(length - 1u)));
  }
  return r;
}

uint32_t glecma_array_length_now(const GLECMA_Agent * agent, GLECMA_Value array) {
  (void)agent;
  return glecma_elements_stats(array).length;
}

void glecma_array_drop_appended(GLECMA_Agent * agent, GLECMA_Handle array, uint32_t length) {
  const GLECMA_Value a = glecma_hv(agent, array);
  for (uint32_t i = glecma_elements_stats(a).length; i > length; i--) {
    const GLECMA_ElementFound f = glecma_elements_find(agent, a, i - 1u);
    if (f.found) {
      glecma_elements_remove(agent, a, &f);
    }
  }
  glecma_object_store_own_data(agent, a, glecma_atom_peek_latin1(agent, (const uint8_t *)"length", 6),
      glecma_number((double)length));
}

bool glecma_array_dense_element(const GLECMA_Agent * agent, GLECMA_Value array, uint32_t index, GLECMA_Value * out_value,
    bool * out_has) {
  const GLECMA_ElementFound f = glecma_elements_find(agent, array, index);
  if (f.found && (glecma_info_kind(f.info) != GLECMA_PROP_DATA || glecma_info_watch(f.info) != 0)) {
    return false;
  }
  *out_has = f.found;
  *out_value = f.found ? glecma_elements_value(array, &f) : GLECMA_UNDEFINED;
  return true;
}

bool glecma_array_pushes_plainly(const GLECMA_Agent * agent, GLECMA_Value array, uint32_t * out_length) {
  GLECMA_Value length = GLECMA_UNDEFINED;
  bool writable = false;
  if (!glecma_array_is_plain(agent, array) ||
      !glecma_object_own_data(agent, array, glecma_atom_peek_latin1(agent, (const uint8_t *)"length", 6), &length,
          &writable) || !writable || !glecma_value_is_number(length) || glecma_number_value(length) >= 4294967295.0) {
    return false;
  }
  *out_length = (uint32_t)glecma_number_value(length);
  return true;
}
