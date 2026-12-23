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
 * The kernel list and the kernels (documentation/design.md, "Kernels"): script-free C work that reports what it
 * does to the runtime poll. The work is counted in code units, so the fuel is the same on every target.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "interp/interp.h"
#include "key/key.h"
#include "realm/realm.h"
#include "object/array.h"
#include "object/elements.h"
#include "object/function.h"
#include "object/string_object.h"
#include "string/str.h"
#include "value/equal.h"
#include "unit/catalog.h"

#include <string.h>

/* The effect and state columns are expressions of bare words, as the catalog's. */
enum {
  NONE = 0,
  THROW = GLECMA_EFFECT_THROW,
  ALLOC = GLECMA_EFFECT_ALLOC,
  ENV = GLECMA_STATE_ENV,
  OBJECT = GLECMA_STATE_OBJECT,
  GLOBAL = GLECMA_STATE_GLOBAL,
  REALM = GLECMA_STATE_REALM,
  FRAME = GLECMA_STATE_FRAME,
  AGENT = GLECMA_STATE_AGENT,
  ALL = GLECMA_STATE_ALL,
};

static const GLECMA_KernelInfo kernels[] = {
#define GLECMA_KERNEL(id, entry, class, unit, arity, effects, reads, writes) \
  {#id, entry, #entry, GLECMA_KCLASS_##class, GLECMA_KUNIT_##unit, arity, effects, reads, writes},
#include "interp/kernels.def"
#undef GLECMA_KERNEL
};

#define KERNEL_COUNT (sizeof(kernels) / sizeof(kernels[0]))

const GLECMA_KernelInfo * glecma_kernel_info(uint32_t number) {
  return number < KERNEL_COUNT ? &kernels[number] : NULL;
}

uint32_t glecma_kernel_count(void) {
  return (uint32_t)KERNEL_COUNT;
}

uint32_t glecma_kernel_find(const char * id) {
  for (uint32_t i = 0; i < KERNEL_COUNT; i++) {
    if (strcmp(kernels[i].id, id) == 0) {
      return i;
    }
  }
  return UINT32_MAX;
}

/* ---- The poll ----------------------------------------------------------------------------------------- */

uint64_t glecma_kernel_fuel_for(uint64_t units) {
  return (units / GLECMA_KERNEL_POLL_INTERVAL) * GLECMA_KERNEL_FUEL_PER_POLL;
}

bool glecma_kernel_work(GLECMA_KernelCall * call, uint64_t units) {
  call->work_total += units;
  call->work_pending += units;
  while (call->work_pending >= GLECMA_KERNEL_POLL_INTERVAL) {
    call->work_pending -= GLECMA_KERNEL_POLL_INTERVAL;
    if (glecma_charge_and_poll(call->agent, GLECMA_KERNEL_FUEL_PER_POLL) != GLECMA_OK) {
      return false;
    }
  }
  return true;
}

/* ---- Test kernels ------------------------------------------------------------------------------------- */

GLECMA_Result glecma_kernel_register_test(GLECMA_Agent * agent, uint32_t number, const GLECMA_KernelInfo * info,
    GLECMA_Failure * failure) {
  if (number < GLECMA_KERNEL_TEST_BASE || info == NULL || info->fn == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A test kernel has a number from the test range and a function",
        NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  return glecma_interp_register_test_kernel(agent, number, info, failure);
}

const GLECMA_KernelInfo * glecma_kernel_lookup(const GLECMA_Agent * agent, uint32_t number) {
  if (number < GLECMA_KERNEL_TEST_BASE) {
    return glecma_kernel_info(number);
  }
  return glecma_interp_test_kernel(agent, number);
}

GLECMA_Result glecma_kernel_raise(GLECMA_Agent * agent, uint32_t code, const char * detail) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  const GLECMA_Result r = glecma_outcome_prepare(agent, &o, NULL);
  return r == GLECMA_OK ? glecma_throw_code(agent, &o, code, detail, NULL) : r;
}

/* ---- The work callback of a string operation ------------------------------------------------------------ */

static bool string_work(void * context, uint64_t units) {
  return glecma_kernel_work(context, units);
}

/* A failure of a string operation, as the kernel's status: the cap is a RangeError, anything else a refusal. */
static GLECMA_KernelStatus string_failure(GLECMA_KernelCall * call, GLECMA_Result r, const GLECMA_Failure * f,
    const GLECMA_WorkPoll * poll) {
  if (poll->aborted) {
    return GLECMA_KSTATUS_UNWIND;
  }
  if (glecma_kernel_cap(r, f)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_STRING_LENGTH, NULL);
  }
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

GLECMA_KernelStatus glecma_kernel_string_concat(GLECMA_KernelCall * call) {
  GLECMA_WorkPoll poll = {string_work, call, false};
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Result r = glecma_string_concat_polled(call->agent, call->args[0], call->args[1], &call->result, &poll, &f);
  if (r != GLECMA_OK) {
    return string_failure(call, r, &f, &poll);
  }
  return GLECMA_KSTATUS_DONE;
}

/* The order of two strings as a Number: -1, 0 or 1. */
GLECMA_KernelStatus glecma_kernel_string_compare(GLECMA_KernelCall * call) {
  GLECMA_WorkPoll poll = {string_work, call, false};
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  int order = 0;
  GLECMA_Result r = glecma_string_compare_polled(call->agent, call->args[0], call->args[1], &order, &poll, &f);
  if (r != GLECMA_OK) {
    return string_failure(call, r, &f, &poll);
  }
  call->failure = glecma_handle_new(call->agent, glecma_number((double)order), &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* Whether two strings are equal, as a Boolean. */
GLECMA_KernelStatus glecma_kernel_string_equal(GLECMA_KernelCall * call) {
  GLECMA_WorkPoll poll = {string_work, call, false};
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  bool equal = false;
  GLECMA_Result r = glecma_string_equal_polled(call->agent, call->args[0], call->args[1], &equal, &poll, &f);
  if (r != GLECMA_OK) {
    return string_failure(call, r, &f, &poll);
  }
  call->failure = glecma_handle_new(call->agent, glecma_value_from_bool(equal), &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* object_is(x, y): SameValue (clause 7.2.10), which for two strings reads them. */
GLECMA_KernelStatus glecma_kernel_object_is(GLECMA_KernelCall * call) {
  GLECMA_Value x = GLECMA_UNDEFINED, y = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(call->agent, call->args[0], &x) != GLECMA_OK ||
      glecma_handle_get(call->agent, call->args[1], &y) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  bool same = false;
  if (glecma_value_is_string(x) && glecma_value_is_string(y)) {
    GLECMA_WorkPoll poll = {string_work, call, false};
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    GLECMA_Result r = glecma_string_equal_polled(call->agent, call->args[0], call->args[1], &same, &poll, &f);
    if (r != GLECMA_OK) {
      return string_failure(call, r, &f, &poll);
    }
  } else {
    same = glecma_same_value(x, y);
  }
  call->failure = glecma_handle_new(call->agent, glecma_value_from_bool(same), &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* error_create(proto, kind): an error object of the kind (a number of GLECMA_ErrorKind, else the plain kind) whose
 * prototype is `proto` (else none), with no property of its own: what an Error constructor makes after it has read
 * the prototype from its new target. The dialect passes an object and a number; the kernel is total over anything else,
 * as every kernel is, so that its gate row may feed it any operand. */
GLECMA_KernelStatus glecma_kernel_error_create(GLECMA_KernelCall * call) {
  GLECMA_Value proto = GLECMA_UNDEFINED, kind = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(call->agent, call->args[0], &proto) != GLECMA_OK ||
      glecma_handle_get(call->agent, call->args[1], &kind) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  int which = 0;
  if (glecma_value_is_number(kind) && glecma_number_value(kind) >= 0.0 &&
      glecma_number_value(kind) < (double)GLECMA_ERROR_KIND_COUNT) {
    which = (int)glecma_number_value(kind);
  }
  call->failure = glecma_error_create(call->agent, (GLECMA_ErrorKind)which,
      glecma_value_is_object(proto) ? call->args[0] : GLECMA_NO_HANDLE, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* symbol_new(description): a new symbol (clause 20.4.1.1 step 4 and 5), described by a string, or by nothing for any
 * other operand (the dialect passes undefined, or the string the description was converted to). A refusal (the agent's symbol
 * limit or memory) is the allocation poll's, which ends the run as any refusal does. */
GLECMA_KernelStatus glecma_kernel_symbol_new(GLECMA_KernelCall * call) {
  GLECMA_Value d = GLECMA_UNDEFINED;
  if (call->argc != 1 || glecma_handle_get(call->agent, call->args[0], &d) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  call->failure = glecma_symbol_new(call->agent, glecma_value_is_string(d) ? call->args[0] : GLECMA_NO_HANDLE,
      &call->result, &f);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* string_create(value, proto): StringCreate (clause 10.4.3.4), the object a String constructor makes once it has the
 * string and the prototype it read from its new target. Total over its operands: anything that is no string makes the
 * empty string, and a prototype that is no object makes a null one. */
GLECMA_KernelStatus glecma_kernel_string_create(GLECMA_KernelCall * call) {
  GLECMA_Value s = GLECMA_UNDEFINED, proto = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(call->agent, call->args[0], &s) != GLECMA_OK ||
      glecma_handle_get(call->agent, call->args[1], &proto) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle value = call->args[0];
  GLECMA_Handle empty = GLECMA_NO_HANDLE;
  if (!glecma_value_is_string(s)) {
    call->failure = glecma_string_from_latin1(call->agent, (const uint8_t *)"", 0, &empty, NULL);
    if (call->failure != GLECMA_OK) {
      return GLECMA_KSTATUS_RETRY_MEMORY;
    }
    value = empty;
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  call->failure = glecma_string_object_create(call->agent, value,
      glecma_value_is_object(proto) ? call->args[1] : GLECMA_NO_HANDLE, &call->result, &f);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* string_code_point_at(string, index): the code point of the string at the index (clause 11.1.4), as the string of its
 * one or two code units: the lone surrogate itself when it has no pair. Total: an operand that is no string, or an
 * index outside it, answers the empty string. */
GLECMA_KernelStatus glecma_kernel_string_code_point_at(GLECMA_KernelCall * call) {
  GLECMA_Value s = GLECMA_UNDEFINED, i = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(call->agent, call->args[0], &s) != GLECMA_OK ||
      glecma_handle_get(call->agent, call->args[1], &i) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  uint32_t start = 0, end = 0;
  if (glecma_value_is_string(s) && glecma_value_is_number(i) && glecma_number_value(i) >= 0.0 &&
      glecma_number_value(i) < (double)glecma_string_value_length(s)) {
    uint32_t length = glecma_string_value_length(s);
    start = (uint32_t)glecma_number_value(i);
    end = start + 1u;
    uint16_t first = glecma_string_value_unit_at(s, start);
    if (first >= 0xD800u && first <= 0xDBFFu && end < length) {
      uint16_t second = glecma_string_value_unit_at(s, end);
      if (second >= 0xDC00u && second <= 0xDFFFu) {
        end++;
      }
    }
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  if (start == end) {
    call->failure = glecma_string_from_latin1(call->agent, (const uint8_t *)"", 0, &call->result, &f);
  } else {
    call->failure = glecma_string_substring(call->agent, call->args[0], start, end, &call->result, &f);
  }
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* symbol_descriptive_string(symbol): SymbolDescriptiveString (clause 20.4.3.3.1), "Symbol(" description ")". Total:
 * anything that is no symbol answers "Symbol()". */
GLECMA_KernelStatus glecma_kernel_symbol_descriptive_string(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (call->argc != 1 || glecma_handle_get(call->agent, call->args[0], &v) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Agent * agent = call->agent;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Handle head, tail, desc, joined;
  GLECMA_Result r = glecma_string_from_latin1(agent, (const uint8_t *)"Symbol(", 7, &head, &f);
  if (r == GLECMA_OK) {
    r = glecma_string_from_latin1(agent, (const uint8_t *)")", 1, &tail, &f);
  }
  // The symbol is read again: the two strings above may have moved it.
  (void)glecma_handle_get(agent, call->args[0], &v);
  GLECMA_Value d = glecma_value_is_symbol(v) ? glecma_symbol_value_description(v) : GLECMA_UNDEFINED;
  if (r == GLECMA_OK && glecma_value_is_string(d)) {
    r = glecma_handle_new(agent, d, &desc, &f);
    if (r == GLECMA_OK) {
      r = glecma_string_concat(agent, head, desc, &joined, &f);
      head = joined;
    }
  }
  if (r == GLECMA_OK) {
    r = glecma_string_concat(agent, head, tail, &call->result, &f);
  }
  if (glecma_kernel_cap(r, &f)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_STRING_LENGTH, NULL);
  }
  call->failure = r;
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* args_from_array(array): the argument list of a spread call (clause 13.3.8.1): the elements of the array the call's
 * arguments were collected in, as a slot array. The array is the compiler's own temporary, made by ArrayPush and
 * ArraySpread, so every element is a data element of the array's own store and nothing here can run script; an
 * element that is absent (which the compiler never makes) reads as undefined. Total: an operand that is no array
 * answers an empty list. */
GLECMA_KernelStatus glecma_kernel_args_from_array(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (call->argc != 1 || glecma_handle_get(call->agent, call->args[0], &v) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Agent * agent = call->agent;
  uint32_t length = 0;
  GLECMA_Handle list = GLECMA_NO_HANDLE;
  GLECMA_Result r =
      glecma_value_is_array(agent, v) ? glecma_array_length(agent, call->args[0], &length, NULL) : GLECMA_OK;
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, length, &list, NULL);
  }
  if (r != GLECMA_OK) {
    call->failure = r;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  for (uint32_t i = 0; i < length; i++) {
    if (!glecma_kernel_work(call, 1)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    (void)glecma_handle_get(agent, call->args[0], &v);
    GLECMA_ElementFound found = glecma_elements_find(agent, v, i);
    GLECMA_Value element = found.found ? glecma_elements_value(v, &found) : GLECMA_UNDEFINED;
    r = glecma_slots_set(agent, list, i, element);
    if (r != GLECMA_OK) {
      call->failure = r;
      return GLECMA_KSTATUS_RETRY_MEMORY;
    }
  }
  call->result = list;
  return GLECMA_KSTATUS_DONE;
}

/* rest_array(arguments, start): the array of the arguments from index `start`, in the realm's %Array.prototype%
 * (clause 10.2.11 step 24 and CreateArrayFromList). `arguments` is the slot array the call kept (a function that
 * has a rest parameter keeps it, as one that names `arguments` does); an undefined list is no arguments. */
GLECMA_KernelStatus glecma_kernel_rest_array(GLECMA_KernelCall * call) {
  GLECMA_Value list = GLECMA_UNDEFINED, sv = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(call->agent, call->args[0], &list) != GLECMA_OK ||
      glecma_handle_get(call->agent, call->args[1], &sv) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Agent * agent = call->agent;
  uint32_t start = glecma_value_is_number(sv) ? (uint32_t)glecma_number_value(sv) : 0u; /* any other operand: from the first */
  uint32_t count = 0;
  if (!glecma_value_is_undefined(list)) {
    (void)glecma_slots_value_words(list, &count);
  }
  GLECMA_Handle proto = GLECMA_NO_HANDLE, realm, arr;
  bool populated = false;
  GLECMA_Result r = glecma_realm_current(agent, &realm, NULL);
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &proto, &populated, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_array_create(agent, 0, populated ? proto : GLECMA_NO_HANDLE, &arr, NULL);
  }
  for (uint32_t i = start; r == GLECMA_OK && i < count; i++) {
    if (!glecma_kernel_work(call, 1)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    r = glecma_scope_open(agent, NULL);
    if (r != GLECMA_OK) {
      break;
    }
    GLECMA_Value fresh = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, call->args[0], &fresh);
    const GLECMA_Value * words = glecma_slots_value_words(fresh, NULL);
    GLECMA_Handle h;
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    r = glecma_handle_new(agent, words[i], &h, NULL);
    if (r == GLECMA_OK) {
      r = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (r == GLECMA_OK) {
      r = glecma_array_append(agent, arr, h, false, &o, NULL);
    }
    (void)glecma_scope_close(agent);
  }
  if (r != GLECMA_OK) {
    call->failure = r;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  call->result = arr;
  return GLECMA_KSTATUS_DONE;
}
