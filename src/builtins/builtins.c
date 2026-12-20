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
 * The function properties of the minimal intrinsics (builtins.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "builtins/builtins.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "interp/interp.h"
#include "key/key.h"
#include "object/array.h"
#include "object/function.h"
#include "object/islots.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "object/string_object.h"
#include "realm/realm.h"
#include "string/str.h"
#include "value/equal.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The tokens of builtins.def that name no intrinsic. */
#define GLECMA_INTRINSIC_NONE GLECMA_INTRINSIC_COUNT
#define GLECMA_INTRINSIC_GLOBAL GLECMA_INTRINSIC_COUNT
#define GLECMA_INTRINSIC_HIDDEN (GLECMA_INTRINSIC_COUNT + 1)

enum { BK_UNIT = 0, BK_CTOR = 1, BK_NATIVE = 2 };
#define BKIND_UNIT BK_UNIT
#define BKIND_CTOR BK_CTOR
#define BKIND_NATIVE BK_NATIVE

/* The steps of a row that is a C routine: declared first, defined below. */
#define DECL_UNIT(r)
#define DECL_CTOR(r)
#define DECL_NATIVE(r)                                                                                         \
  static GLECMA_Result r(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value, GLECMA_Handle arguments, \
      GLECMA_Outcome * out, GLECMA_Failure * failure);
#define GLECMA_BUILTIN(id, kind, owner, key, name, length, routine, proto, parent, data) DECL_##kind(routine)
#include "builtins/builtins.def"
#undef GLECMA_BUILTIN

static GLECMA_Result trampoline(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure);

#define FN_UNIT(r) trampoline
#define FN_CTOR(r) trampoline
#define FN_NATIVE(r) r
static const GLECMA_Native entries[] = {
#define GLECMA_BUILTIN(id, kind, owner, key, name, length, routine, proto, parent, data) \
  {sizeof(GLECMA_Native), length, name, FN_##kind(routine)},
#include "builtins/builtins.def"
#undef GLECMA_BUILTIN
};

#define NAME_UNIT(r) #r
#define NAME_CTOR(r) #r
#define NAME_NATIVE(r) NULL
typedef struct {
  uint8_t kind;
  uint16_t owner, proto, parent;
  const char * key;
  const char * unit;
  uint32_t data;
} Row;

static const Row rows[] = {
#define GLECMA_BUILTIN(id, kind, owner, key, name, length, routine, proto, parent, data)                       \
  {BKIND_##kind, GLECMA_INTRINSIC_##owner, GLECMA_INTRINSIC_##proto, GLECMA_INTRINSIC_##parent, key,        \
      NAME_##kind(routine), data},
#include "builtins/builtins.def"
#undef GLECMA_BUILTIN
};

#define ROW_COUNT (sizeof(rows) / sizeof(rows[0]))
#define NATIVE_ID_BASE 16u

uint32_t glecma_builtin_count(void) {
  return (uint32_t)ROW_COUNT;
}

const char * glecma_builtin_unit_name(uint32_t index) {
  return index < ROW_COUNT ? rows[index].unit : NULL;
}

static GLECMA_Result bound_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure);

// The entry of every bound function (clause 10.4.1): one entry, the target and the bound values in the object's slots.
static const GLECMA_Native bound_entry = {sizeof(GLECMA_Native), 0, "", bound_call};

GLECMA_Result glecma_builtins_natives_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  for (uint32_t i = 0; i < ROW_COUNT; i++) {
    GLECMA_Result r = glecma_native_register_engine(agent, NATIVE_ID_BASE + i, &entries[i], failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  return glecma_native_register_engine(agent, NATIVE_ID_BASE + (uint32_t)ROW_COUNT, &bound_entry, failure);
}

/* ---- Entering a built-in unit ------------------------------------------------------------------------------ */

// The routine form of a delegate: the unit of row `index` runs with (this, new.target, callee, data, the argument
// list, the first three arguments). The list is allocated first and every word is read after it, so no word is held
// across the one GC point.
static GLECMA_Result enter_unit(GLECMA_Agent * agent, uint32_t index, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle new_target, GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Handle list;
  GLECMA_Result r = glecma_slots_new(agent, 8, &list, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, this_value, &v);
  (void)glecma_slots_set(agent, list, 0, v);
  v = GLECMA_UNDEFINED;
  if (new_target != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, new_target, &v);
  }
  (void)glecma_slots_set(agent, list, 1, v);
  (void)glecma_handle_get(agent, callee, &v);
  (void)glecma_slots_set(agent, list, 2, v);
  (void)glecma_slots_set(agent, list, 3, glecma_number_from_int32((int32_t)rows[index].data));
  v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, arguments, &v);
  (void)glecma_slots_set(agent, list, 4, v);
  if (glecma_value_is_object(v)) {
    uint32_t n = 0;
    const GLECMA_Value * words = glecma_slots_value_words(v, &n);
    for (uint32_t i = 0; i < n && i < 3u; i++) {
      (void)glecma_slots_set(agent, list, 5u + i, words[i]);
    }
  }
  (void)glecma_handle_set(agent, out->arguments, glecma_hv(agent, list));
  (void)glecma_handle_set(agent, out->value, GLECMA_UNDEFINED);
  (void)glecma_handle_set(agent, out->receiver, GLECMA_UNDEFINED);
  out->completion = GLECMA_DELEGATE;
  out->routine = GLECMA_BUILTIN_ROUTINE_BASE + index;
  return GLECMA_OK;
}

static GLECMA_Result trampoline(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Value f = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, callee, &f);
  const GLECMA_Native * entry = glecma_native_entry(agent, f);
  if (entry < entries || entry >= entries + ROW_COUNT) {
    return glecma_object_invalid(failure, "Not a built-in function");
  }
  return enter_unit(agent, (uint32_t)(entry - entries), callee, this_value, GLECMA_NO_HANDLE, arguments, out, failure);
}

GLECMA_Result glecma_builtin_construct(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle arguments,
    GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Value f = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, callee, &f);
  const GLECMA_Native * entry = glecma_native_entry(agent, f);
  if (entry < entries || entry >= entries + ROW_COUNT || rows[entry - entries].kind != BK_CTOR) {
    return glecma_object_invalid(failure, "Not a built-in constructor");
  }
  GLECMA_Handle undef;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = enter_unit(agent, (uint32_t)(entry - entries), callee, undef, new_target, arguments, out, failure);
  return r;
}

/* ---- The routines that are C ------------------------------------------------------------------------------- */

static GLECMA_Value argument_word(const GLECMA_Agent * agent, GLECMA_Handle arguments, uint32_t i) {
  GLECMA_Value a = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, arguments, &a);
  uint32_t n = 0;
  if (!glecma_value_is_object(a)) {
    return GLECMA_UNDEFINED;
  }
  const GLECMA_Value * words = glecma_slots_value_words(a, &n);
  return i < n ? words[i] : GLECMA_UNDEFINED;
}

static GLECMA_Result unsupported_here(GLECMA_Agent * agent, const char * what) {
  glecma_interp_note_unsupported(agent, what);
  return GLECMA_ERR_UNSUPPORTED;
}

// The call form: fn.[[Call]](receiver, the words of `list`), `list` a slot array or no handle.
static GLECMA_Result call_form(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Handle fn, GLECMA_Handle receiver,
    GLECMA_Handle list) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, fn, &v);
  (void)glecma_handle_set(agent, out->value, v);
  (void)glecma_handle_get(agent, receiver, &v);
  (void)glecma_handle_set(agent, out->receiver, v);
  v = GLECMA_UNDEFINED;
  if (list != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, list, &v);
  }
  (void)glecma_handle_set(agent, out->arguments, v);
  out->completion = GLECMA_DELEGATE;
  out->routine = GLECMA_ROUTINE_NONE;
  return GLECMA_OK;
}

// [[Call]] of a bound function (clause 10.4.1.1): the call of the target with the bound this and the bound arguments
// ahead of the call's own, which the interpreter performs as the delegate; no frame of ours is left.
static GLECMA_Result bound_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)this_value;
  GLECMA_Value cv = GLECMA_UNDEFINED, target = GLECMA_UNDEFINED, bthis = GLECMA_UNDEFINED, bargs = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, callee, &cv);
  if (!glecma_islot_get(agent, cv, GLECMA_ISLOT_BOUND_TARGET, &target)) {
    return glecma_object_invalid(failure, "Not a bound function");
  }
  (void)glecma_islot_get(agent, cv, GLECMA_ISLOT_BOUND_THIS, &bthis);
  (void)glecma_islot_get(agent, cv, GLECMA_ISLOT_BOUND_ARGUMENTS, &bargs);
  uint32_t nb = 0, na = 0;
  if (glecma_value_is_object(bargs)) {
    (void)glecma_slots_value_words(bargs, &nb);
  }
  GLECMA_Value av = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, arguments, &av);
  if (glecma_value_is_object(av)) {
    (void)glecma_slots_value_words(av, &na);
  }
  GLECMA_Handle ht, hb, list;
  GLECMA_Result r = glecma_handle_new(agent, target, &ht, failure);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, bthis, &hb, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, nb + na, &list, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  // The allocation may have moved or collected nothing the handles do not hold: read the words again.
  (void)glecma_handle_get(agent, callee, &cv);
  (void)glecma_islot_get(agent, cv, GLECMA_ISLOT_BOUND_ARGUMENTS, &bargs);
  (void)glecma_handle_get(agent, arguments, &av);
  for (uint32_t i = 0; i < nb; i++) {
    (void)glecma_slots_set(agent, list, i, glecma_slots_value_words(bargs, &nb)[i]);
  }
  for (uint32_t i = 0; i < na; i++) {
    (void)glecma_slots_set(agent, list, nb + i, glecma_slots_value_words(av, &na)[i]);
  }
  return call_form(agent, out, ht, hb, list);
}

GLECMA_Result glecma_bound_function_create(GLECMA_Agent * agent, GLECMA_Handle target, GLECMA_Handle bound_this,
    GLECMA_Handle list, uint32_t skip, GLECMA_Handle proto, GLECMA_Handle * out_function, GLECMA_Failure * failure) {
  GLECMA_Value lv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, list, &lv);
  uint32_t n = 0;
  if (glecma_value_is_object(lv)) {
    (void)glecma_slots_value_words(lv, &n);
  }
  uint32_t count = n > skip ? n - skip : 0u;
  GLECMA_Handle bound;
  GLECMA_Result r = glecma_slots_new(agent, count, &bound, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  (void)glecma_handle_get(agent, list, &lv);
  if (count > 0) {
    const GLECMA_Value * words = glecma_slots_value_words(lv, &n);
    for (uint32_t i = 0; i < count; i++) {
      (void)glecma_slots_set(agent, bound, i, words[skip + i]);
    }
  }
  GLECMA_Handle fn;
  r = glecma_native_function_new(agent, &bound_entry, proto, &fn, failure);
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, fn, GLECMA_ISLOT_BOUND_TARGET, target, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, fn, GLECMA_ISLOT_BOUND_THIS, bound_this, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, fn, GLECMA_ISLOT_BOUND_ARGUMENTS, bound, failure);
  }
  *out_function = fn;
  return r;
}

// Object.is (clause 20.1.2.14): SameValue, which runs no script.
static GLECMA_Result builtin_native_object_is(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  return glecma_done_value(agent, out,
      glecma_value_from_bool(glecma_same_value(argument_word(agent, arguments, 0), argument_word(agent, arguments, 1))),
      failure);
}

// Array.isArray (clause 23.1.2.2): an Array exotic object. (A Proxy of an array is the Proxy story's.)
static GLECMA_Result builtin_native_array_is_array(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  return glecma_done_value(agent, out, glecma_value_from_bool(glecma_value_is_array(agent, argument_word(agent, arguments, 0))),
      failure);
}

// Function.prototype.call (clause 20.2.3.3): the whole remainder is the call of `this` with the other arguments,
// which the interpreter performs as a tail call; no frame of ours is left.
static GLECMA_Result builtin_native_function_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  GLECMA_Value f = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, this_value, &f);
  if (!glecma_is_callable(agent, f)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_NOT_CALLABLE, "Function.prototype.call", failure); // step 1
  }
  GLECMA_Handle receiver, rest;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &receiver, failure);
  uint32_t n = 0;
  if (r == GLECMA_OK) {
    GLECMA_Value a = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, arguments, &a);
    if (glecma_value_is_object(a)) {
      (void)glecma_slots_value_words(a, &n);
    }
    r = glecma_slots_new(agent, n > 1u ? n - 1u : 0u, &rest, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  (void)glecma_handle_set(agent, receiver, argument_word(agent, arguments, 0));
  for (uint32_t i = 1; i < n; i++) {
    (void)glecma_slots_set(agent, rest, i - 1u, argument_word(agent, arguments, i));
  }
  return call_form(agent, out, this_value, receiver, rest);
}

// The most arguments Function.prototype.apply spreads (an array-like longer than this is a RangeError, as the
// engines' own argument limits are).
#define APPLY_LIMIT 65536.0

// Function.prototype.apply (clause 20.2.3.1). It completes, throws, or delegates the whole call before any effect when
// the array-like is read without running script; an array-like with an accessor (or a length that is no Number) ends the
// run with the unsupported reason, named: the list needs a variadic call from the dialect, which waits for the rest
// parameter and spread stories.
static GLECMA_Result builtin_native_function_apply(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  GLECMA_Value f = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, this_value, &f);
  if (!glecma_is_callable(agent, f)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_NOT_CALLABLE, "Function.prototype.apply", failure); // step 1
  }
  GLECMA_Handle receiver, array;
  GLECMA_Result r = glecma_handle_new(agent, argument_word(agent, arguments, 0), &receiver, failure);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, argument_word(agent, arguments, 1), &array, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value av = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, array, &av);
  if (glecma_value_is_undefined(av) || glecma_value_is_null(av)) {
    return call_form(agent, out, this_value, receiver, GLECMA_NO_HANDLE); // step 2
  }
  if (!glecma_value_is_object(av)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_NOT_AN_OBJECT, NULL, failure); // CreateListFromArrayLike step 1
  }
  GLECMA_Handle key, list;
  GLECMA_Outcome got = GLECMA_OUTCOME_INIT;
  r = glecma_key_from_latin1(agent, (const uint8_t *)"length", 6, &key, failure);
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &got, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_op_get(agent, array, key, &got, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value lv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, got.value, &lv);
  if (got.completion != GLECMA_DONE || !glecma_value_is_number(lv)) {
    return unsupported_here(agent, "Function.prototype.apply of an array-like with an accessor or a length that is not a Number");
  }
  double d = glecma_number_value(lv);
  d = (d != d || d <= 0.0) ? 0.0 : floor(d);
  if (d > APPLY_LIMIT) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_STACK_BYTES, NULL, failure);
  }
  uint32_t n = (uint32_t)d;
  r = glecma_slots_new(agent, n, &list, failure);
  for (uint32_t i = 0; r == GLECMA_OK && i < n; i++) {
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    GLECMA_Handle ik;
    GLECMA_Outcome g = GLECMA_OUTCOME_INIT;
    r = glecma_key_from_uint64(agent, i, &ik, failure);
    if (r == GLECMA_OK) {
      r = glecma_outcome_prepare(agent, &g, failure);
    }
    if (r == GLECMA_OK) {
      r = glecma_op_get(agent, array, ik, &g, failure);
    }
    if (r == GLECMA_OK && g.completion != GLECMA_DONE) {
      (void)glecma_scope_close(agent);
      return unsupported_here(agent, "Function.prototype.apply of an array-like with an accessor");
    }
    if (r == GLECMA_OK) {
      GLECMA_Value ev = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, g.value, &ev);
      (void)glecma_slots_set(agent, list, i, ev);
    }
    (void)glecma_scope_close(agent);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  return call_form(agent, out, this_value, receiver, list);
}

GLECMA_Result glecma_builtin_function_new(GLECMA_Agent * agent, const char * routine, GLECMA_Handle proto,
    GLECMA_Handle * out_function, GLECMA_Failure * failure) {
  for (uint32_t i = 0; i < ROW_COUNT; i++) {
    if (rows[i].unit != NULL && strcmp(rows[i].unit, routine) == 0) {
      return glecma_native_function_new(agent, &entries[i], proto, out_function, failure);
    }
  }
  return glecma_object_invalid(failure, "No built-in of that name");
}

/* ---- Installing the rows ---------------------------------------------------------------------------------- */

static GLECMA_Result make_key(GLECMA_Agent * agent, const char * key, GLECMA_Handle * out, GLECMA_Failure * failure) {
  if (key[0] == '@' && key[1] == '@') {
    static const struct {
      const char * name;
      GLECMA_WellKnown which;
    } symbols[] = {
#define GLECMA_WELL_KNOWN(id, name) {name, GLECMA_WELL_KNOWN_##id},
#include "key/wellknown.def"
#undef GLECMA_WELL_KNOWN
    };
    for (size_t i = 0; i < sizeof(symbols) / sizeof(symbols[0]); i++) {
      if (strcmp(symbols[i].name + strlen("Symbol."), key + 2) == 0) {
        GLECMA_Handle sym;
        GLECMA_Result r = glecma_symbol_well_known(agent, symbols[i].which, &sym, failure);
        return r == GLECMA_OK ? glecma_key_from_symbol(agent, sym, out, failure) : r;
      }
    }
    return GLECMA_ERR_INVALID;
  }
  return glecma_key_from_latin1(agent, (const uint8_t *)key, strlen(key), out, failure);
}

static GLECMA_Result define_value(GLECMA_Agent * agent, GLECMA_Handle holder, GLECMA_Handle key, GLECMA_Handle value,
    bool writable, bool enumerable, bool configurable, GLECMA_Failure * failure) {
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      writable, enumerable, configurable, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  bool ok = false;
  GLECMA_Result r = glecma_object_define_own_property(agent, holder, key, &d, &ok, failure);
  return r == GLECMA_OK && !ok ? GLECMA_ERR_INTERNAL : r;
}

static GLECMA_Result define_named(GLECMA_Agent * agent, GLECMA_Handle holder, const char * name, GLECMA_Handle value,
    bool writable, bool enumerable, bool configurable, GLECMA_Failure * failure) {
  GLECMA_Handle key;
  GLECMA_Result r = make_key(agent, name, &key, failure);
  return r == GLECMA_OK ? define_value(agent, holder, key, value, writable, enumerable, configurable, failure) : r;
}

static GLECMA_Result install_row(GLECMA_Agent * agent, GLECMA_Handle realm, uint32_t i, GLECMA_Handle global,
    GLECMA_Failure * failure) {
  const Row * row = &rows[i];
  if (row->owner == GLECMA_INTRINSIC_HIDDEN) {
    return GLECMA_OK; // a function the engine makes by name when it needs one (a job, a resolving function)
  }
  GLECMA_Handle fn, parent, holder = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_realm_intrinsic(agent, realm,
      row->parent == GLECMA_INTRINSIC_NONE ? GLECMA_INTRINSIC_FUNCTION_PROTOTYPE : (GLECMA_Intrinsic)row->parent, &parent,
      NULL, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (row->kind == BK_CTOR) {
    r = glecma_native_constructor_new(agent, &entries[i], parent, &fn, failure);
  } else {
    r = glecma_native_function_new(agent, &entries[i], parent, &fn, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  if (row->kind == BK_CTOR) {
    r = glecma_realm_set_intrinsic(agent, realm, (GLECMA_Intrinsic)row->owner, fn);
    if (r == GLECMA_OK) {
      r = glecma_realm_intrinsic(agent, realm, (GLECMA_Intrinsic)row->proto, &proto, NULL, failure);
    }
    if (r == GLECMA_OK) {
      r = define_named(agent, fn, "prototype", proto, false, false, false, failure);
    }
    if (r == GLECMA_OK) {
      r = define_named(agent, proto, "constructor", fn, true, false, true, failure);
    }
    if (r == GLECMA_OK) {
      r = define_named(agent, global, row->key, fn, true, false, true, failure);
    }
    return r;
  }
  if (row->owner == GLECMA_INTRINSIC_GLOBAL) {
    holder = global;
  } else {
    r = glecma_realm_intrinsic(agent, realm, (GLECMA_Intrinsic)row->owner, &holder, NULL, failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  r = define_named(agent, holder, row->key, fn, true, false, true, failure);
  if (r == GLECMA_OK && row->proto != GLECMA_INTRINSIC_NONE) {
    // A function that is an intrinsic of its own (%eval%): the row names which.
    r = glecma_realm_set_intrinsic(agent, realm, (GLECMA_Intrinsic)row->proto, fn);
  }
  return r;
}

typedef struct {
  GLECMA_Intrinsic proto;
  const char * name;
} NamedProto;

static const NamedProto error_names[] = {
    {GLECMA_INTRINSIC_ERROR_PROTOTYPE, "Error"},
    {GLECMA_INTRINSIC_EVAL_ERROR_PROTOTYPE, "EvalError"},
    {GLECMA_INTRINSIC_RANGE_ERROR_PROTOTYPE, "RangeError"},
    {GLECMA_INTRINSIC_REFERENCE_ERROR_PROTOTYPE, "ReferenceError"},
    {GLECMA_INTRINSIC_SYNTAX_ERROR_PROTOTYPE, "SyntaxError"},
    {GLECMA_INTRINSIC_TYPE_ERROR_PROTOTYPE, "TypeError"},
    {GLECMA_INTRINSIC_URI_ERROR_PROTOTYPE, "URIError"},
};

typedef struct {
  GLECMA_Intrinsic which;
  GLECMA_Intrinsic parent;
} PlainPrototype;

// A generator function's prototype object and its generators' prototype name each other (clauses 27.3.3 and 27.4.3):
// neither property is writable or enumerable.
static const PlainPrototype generator_pairs[] = {
    {GLECMA_INTRINSIC_GENERATOR_FUNCTION_PROTOTYPE, GLECMA_INTRINSIC_GENERATOR_PROTOTYPE},
    {GLECMA_INTRINSIC_ASYNC_GENERATOR_FUNCTION_PROTOTYPE, GLECMA_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE},
};

static GLECMA_Result install_values(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Handle global,
    GLECMA_Failure * failure) {
  GLECMA_Handle v;
  GLECMA_Result r = glecma_handle_new(agent, glecma_hv(agent, global), &v, failure);
  if (r == GLECMA_OK) {
    r = define_named(agent, global, "globalThis", v, true, false, true, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &v, failure);
  }
  if (r == GLECMA_OK) {
    r = define_named(agent, global, "undefined", v, false, false, false, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, glecma_number((double)NAN), &v, failure);
  }
  if (r == GLECMA_OK) {
    r = define_named(agent, global, "NaN", v, false, false, false, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, glecma_number((double)INFINITY), &v, failure);
  }
  if (r == GLECMA_OK) {
    r = define_named(agent, global, "Infinity", v, false, false, false, failure);
  }
  for (size_t i = 0; r == GLECMA_OK && i < sizeof(error_names) / sizeof(error_names[0]); i++) {
    GLECMA_Handle proto, text;
    r = glecma_realm_intrinsic(agent, realm, error_names[i].proto, &proto, NULL, failure);
    if (r == GLECMA_OK) {
      r = glecma_string_from_latin1(agent, (const uint8_t *)error_names[i].name, strlen(error_names[i].name), &text,
          failure);
    }
    if (r == GLECMA_OK) {
      r = define_named(agent, proto, "name", text, true, false, true, failure);
    }
    if (r == GLECMA_OK) {
      r = glecma_string_from_latin1(agent, (const uint8_t *)"", 0, &text, failure);
    }
    if (r == GLECMA_OK) {
      r = define_named(agent, proto, "message", text, true, false, true, failure);
    }
  }
  // The @@toStringTag of the iterator prototypes (clauses 23.1.5.2.2 and 22.1.5.1.2).
  static const NamedProto tags[] = {
      {GLECMA_INTRINSIC_ARRAY_ITERATOR_PROTOTYPE, "Array Iterator"},
      {GLECMA_INTRINSIC_STRING_ITERATOR_PROTOTYPE, "String Iterator"},
      {GLECMA_INTRINSIC_GENERATOR_PROTOTYPE, "Generator"},
      {GLECMA_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE, "AsyncGenerator"},
      {GLECMA_INTRINSIC_BIG_INT_PROTOTYPE, "BigInt"},
      {GLECMA_INTRINSIC_PROMISE_PROTOTYPE, "Promise"},
      {GLECMA_INTRINSIC_GENERATOR_FUNCTION_PROTOTYPE, "GeneratorFunction"},
      {GLECMA_INTRINSIC_ASYNC_FUNCTION_PROTOTYPE, "AsyncFunction"},
      {GLECMA_INTRINSIC_ASYNC_GENERATOR_FUNCTION_PROTOTYPE, "AsyncGeneratorFunction"},
  };
  for (size_t i = 0; r == GLECMA_OK && i < sizeof(tags) / sizeof(tags[0]); i++) {
    GLECMA_Handle proto, text;
    r = glecma_realm_intrinsic(agent, realm, tags[i].proto, &proto, NULL, failure);
    if (r == GLECMA_OK) {
      r = glecma_string_from_latin1(agent, (const uint8_t *)tags[i].name, strlen(tags[i].name), &text, failure);
    }
    if (r == GLECMA_OK) {
      r = define_named(agent, proto, "@@toStringTag", text, false, false, true, failure);
    }
  }
  for (size_t i = 0; r == GLECMA_OK && i < sizeof(generator_pairs) / sizeof(generator_pairs[0]); i++) {
    GLECMA_Handle outer, inner;
    r = glecma_realm_intrinsic(agent, realm, generator_pairs[i].which, &outer, NULL, failure);
    if (r == GLECMA_OK) {
      r = glecma_realm_intrinsic(agent, realm, generator_pairs[i].parent, &inner, NULL, failure);
    }
    if (r == GLECMA_OK) {
      r = define_named(agent, outer, "prototype", inner, false, false, true, failure);
    }
    if (r == GLECMA_OK) {
      r = define_named(agent, inner, "constructor", outer, false, false, true, failure);
    }
  }
  return r;
}

// The prototype objects the wrappers, the iterators and the constructors above need, each an ordinary object whose
// prototype is the intrinsic named beside it. (%String.prototype% and %Array.prototype% are exotic objects: made with
// their types, below.)

static const PlainPrototype plain_prototypes[] = {
    {GLECMA_INTRINSIC_BOOLEAN_PROTOTYPE, GLECMA_INTRINSIC_OBJECT_PROTOTYPE},
    {GLECMA_INTRINSIC_NUMBER_PROTOTYPE, GLECMA_INTRINSIC_OBJECT_PROTOTYPE},
    {GLECMA_INTRINSIC_SYMBOL_PROTOTYPE, GLECMA_INTRINSIC_OBJECT_PROTOTYPE},
    {GLECMA_INTRINSIC_BIG_INT_PROTOTYPE, GLECMA_INTRINSIC_OBJECT_PROTOTYPE},
    {GLECMA_INTRINSIC_PROMISE_PROTOTYPE, GLECMA_INTRINSIC_OBJECT_PROTOTYPE},
    {GLECMA_INTRINSIC_ITERATOR_PROTOTYPE, GLECMA_INTRINSIC_OBJECT_PROTOTYPE},
    {GLECMA_INTRINSIC_ASYNC_ITERATOR_PROTOTYPE, GLECMA_INTRINSIC_OBJECT_PROTOTYPE},
    {GLECMA_INTRINSIC_ARRAY_ITERATOR_PROTOTYPE, GLECMA_INTRINSIC_ITERATOR_PROTOTYPE},
    {GLECMA_INTRINSIC_STRING_ITERATOR_PROTOTYPE, GLECMA_INTRINSIC_ITERATOR_PROTOTYPE},
    {GLECMA_INTRINSIC_GENERATOR_PROTOTYPE, GLECMA_INTRINSIC_ITERATOR_PROTOTYPE},
    {GLECMA_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE, GLECMA_INTRINSIC_ASYNC_ITERATOR_PROTOTYPE},
    {GLECMA_INTRINSIC_ASYNC_FROM_SYNC_ITERATOR_PROTOTYPE, GLECMA_INTRINSIC_ASYNC_ITERATOR_PROTOTYPE},
    {GLECMA_INTRINSIC_GENERATOR_FUNCTION_PROTOTYPE, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE},
    {GLECMA_INTRINSIC_ASYNC_FUNCTION_PROTOTYPE, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE},
    {GLECMA_INTRINSIC_ASYNC_GENERATOR_FUNCTION_PROTOTYPE, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE},
};

static GLECMA_Result install_prototypes(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure) {
  GLECMA_Handle parent;
  GLECMA_Result r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &parent, NULL, failure);
  if (r == GLECMA_OK) {
    // %Array.prototype% is itself an Array exotic object (clause 23.1.3).
    GLECMA_Handle a;
    r = glecma_array_create(agent, 0, parent, &a, failure);
    if (r == GLECMA_OK) {
      r = glecma_realm_set_intrinsic(agent, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, a);
    }
  }
  if (r == GLECMA_OK) {
    // %String.prototype% is a String exotic object whose [[StringData]] is the empty string (clause 22.1.3).
    GLECMA_Handle empty, o;
    r = glecma_string_from_latin1(agent, (const uint8_t *)"", 0, &empty, failure);
    if (r == GLECMA_OK) {
      r = glecma_string_object_create(agent, empty, parent, &o, failure);
    }
    if (r == GLECMA_OK) {
      r = glecma_realm_set_intrinsic(agent, realm, GLECMA_INTRINSIC_STRING_PROTOTYPE, o);
    }
  }
  for (size_t i = 0; r == GLECMA_OK && i < sizeof(plain_prototypes) / sizeof(plain_prototypes[0]); i++) {
    GLECMA_Handle o, up;
    r = glecma_realm_intrinsic(agent, realm, plain_prototypes[i].parent, &up, NULL, failure);
    if (r == GLECMA_OK) {
      r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, up, &o, failure);
    }
    if (r == GLECMA_OK) {
      r = glecma_realm_set_intrinsic(agent, realm, plain_prototypes[i].which, o);
    }
  }
  return r;
}

// The well-known symbols the table lists, as non-writable, non-enumerable, non-configurable properties of Symbol.
static const char * const well_known_names[] = {"iterator", "asyncIterator", "hasInstance", "toPrimitive",
    "unscopables", "toStringTag", "species"};

static GLECMA_Result install_symbols(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure) {
  GLECMA_Handle symbol;
  GLECMA_Result r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_SYMBOL, &symbol, NULL, failure);
  for (size_t i = 0; r == GLECMA_OK && i < sizeof(well_known_names) / sizeof(well_known_names[0]); i++) {
    char description[40];
    snprintf(description, sizeof(description), "Symbol.%s", well_known_names[i]);
    GLECMA_Handle value = GLECMA_NO_HANDLE;
    for (uint32_t w = 0; w < (uint32_t)GLECMA_WELL_KNOWN_COUNT && value == GLECMA_NO_HANDLE; w++) {
      if (strcmp(glecma_well_known_description((GLECMA_WellKnown)w), description) == 0) {
        r = glecma_symbol_well_known(agent, (GLECMA_WellKnown)w, &value, failure);
      }
    }
    if (r == GLECMA_OK && value == GLECMA_NO_HANDLE) {
      return GLECMA_ERR_INTERNAL;
    }
    if (r == GLECMA_OK) {
      r = define_named(agent, symbol, well_known_names[i], value, false, false, false, failure);
    }
  }
  return r;
}

GLECMA_Result glecma_builtins_install(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = install_prototypes(agent, realm, failure);
  GLECMA_Handle global;
  if (r == GLECMA_OK) {
    r = glecma_realm_global_object(agent, realm, &global, failure);
  }
  for (uint32_t i = 0; r == GLECMA_OK && i < ROW_COUNT; i++) {
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    r = install_row(agent, realm, i, global, failure);
    (void)glecma_scope_close(agent);
  }
  if (r == GLECMA_OK) {
    r = install_values(agent, realm, global, failure);
  }
  if (r == GLECMA_OK) {
    r = install_symbols(agent, realm, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}
