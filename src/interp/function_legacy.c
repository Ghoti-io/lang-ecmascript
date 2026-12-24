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
 * The values of a sloppy plain function's own `caller` and `arguments` (documentation/design.md, "`caller` and
 * `arguments`"). Both are answered from the guest stack at the read, so a function nobody asks about costs its calls
 * nothing but the argument list kept when a call gives more arguments than there are parameters.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "builtins/builtins.h"
#include "heap/heap.h"
#include "interp/interp.h"
#include "key/key.h"
#include "object/islots.h"
#include "object/function.h"
#include "object/methods.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "realm/realm.h"
#include "string/str.h"
#include "unit/frame.h"
#include "unit/unit.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/a/stack.h>

#include <string.h>

/* The topmost script frame that runs `function`, which is a frame at offset 0 when there is none. */
static GRCORE_FrameRef frame_of_function(const GRCORE_Stack * stack, GLECMA_Value function) {
  GRCORE_FrameRef frame = {0};
  if (stack == NULL || grcore_stack_frame_count(stack) == 0) {
    return frame;
  }
  for (frame = grcore_stack_top(stack); frame.offset != 0; frame = grcore_stack_caller(stack, frame)) {
    GLECMA_FrameDescription d;
    if (glecma_frame_describe(stack, frame, &d) && (GLECMA_Value)d.function == function) {
      break;
    }
  }
  return frame;
}

/* The public built-ins V8 does not show: the ones that only forward a call, and the ones it writes in C++, which have
 * no JavaScript frame. The frame below one of these is the caller; below any other built-in there is none to name. A
 * later built-in that V8 writes in C++ is added here (tools/check-node-builtins.py compares). */
static bool forwards(const GLECMA_Agent * agent, GLECMA_Value function) {
  static const char * const names[] = {"Function.apply", "Function.call", "Reflect.apply", "Reflect.construct", "eval",
      "JSON.parse", "JSON.stringify", "JSON.rawJSON", "Object.defineProperty", "Object.defineProperties", "Array.push",
      "String.fromCodePoint", "String.raw", "String.lastIndexOf", "String.localeCompare", "String.normalize",
      "String.toUpperCase", "String.toLocaleUpperCase", "Symbol",
      "Error", "EvalError", "RangeError", "ReferenceError", "SyntaxError", "TypeError", "URIError", "AggregateError",
      "ArrayBuffer", "ArrayBuffer.slice", "ArrayBuffer.resize", "ArrayBuffer.transfer", "ArrayBuffer.transferToFixedLength",
      "TypedArray.copyWithin", "TypedArray.fill", "TypedArray.includes", "TypedArray.indexOf", "TypedArray.lastIndexOf", "DataView",
      "Uint8Array.fromBase64", "Uint8Array.setFromBase64", "Uint8Array.toBase64"};
  char name[128];
  if (!glecma_builtin_qualified_name(agent, function, name, sizeof(name))) {
    return false;
  }
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (strcmp(name, names[i]) == 0) {
      return true;
    }
  }
  return false;
}

/* The caller of the frame `at`: a word read from the stack, used before any collection point. */
static GLECMA_Value caller_of(const GLECMA_Agent * agent, const GRCORE_Stack * stack, GRCORE_FrameRef at) {
  for (;;) {
    uint64_t arguments = 0;
    // A frame that a strict function's tail call put here has no caller to name (clause 10.2.4: no strict function).
    if (grcore_stack_slot_get(stack, at, GLECMA_FRAME_ARGUMENTS, &arguments) != GRCORE_OK ||
        (arguments & GLECMA_FRAME_TAILED_BY_STRICT) != 0) {
      return GLECMA_NULL;
    }
    at = grcore_stack_caller(stack, at);
    uint64_t unit_word = 0, function = 0;
    if (at.offset == 0 || grcore_stack_slot_get(stack, at, GLECMA_FRAME_ARGUMENTS, &arguments) != GRCORE_OK ||
        glecma_frame_kind(arguments) != GLECMA_FRAME_SCRIPT ||
        grcore_stack_slot_get(stack, at, GLECMA_FRAME_UNIT, &unit_word) != GRCORE_OK ||
        grcore_stack_slot_get(stack, at, GLECMA_FRAME_FUNCTION, &function) != GRCORE_OK) {
      return GLECMA_NULL; // nothing below, or a record of a host's or a native's
    }
    const GLECMA_Unit * unit = (const GLECMA_Unit *)(uintptr_t)unit_word;
    if (unit->privileged != 0) {
      // A private helper is the engine at work for the code below it; a public built-in is where the call came from.
      if (unit->visibility == GLECMA_VISIBILITY_PUBLIC_BUILTIN && !forwards(agent, (GLECMA_Value)function)) {
        return GLECMA_NULL;
      }
    } else if (unit->kind != GLECMA_UNITKIND_SCRIPT && unit->kind != GLECMA_UNITKIND_MODULE &&
               unit->kind != GLECMA_UNITKIND_EVAL) {
      if ((unit->flags & GLECMA_UNIT_STRICT) != 0 || !glecma_value_is_object((GLECMA_Value)function)) {
        return GLECMA_NULL;
      }
      return (GLECMA_Value)function;
    }
  }
}

GLECMA_Result glecma_interp_function_caller(GLECMA_Agent * agent, GLECMA_Value function, GLECMA_Handle out) {
  const GRCORE_Stack * stack = grcore_context_stack(agent->context);
  const GRCORE_FrameRef frame = frame_of_function(stack, function);
  const GLECMA_Value caller = frame.offset == 0 ? GLECMA_NULL : caller_of(agent, stack, frame);
  return glecma_handle_set(agent, out, caller);
}

/* The argument `index` of the frame, a word to be used before the next collection point. A parameter is what the
 * frame's slot holds now; an argument past the parameters is what the list kept at the call holds. */
static GLECMA_Value argument_at(const GRCORE_Stack * stack, GRCORE_FrameRef frame, const GLECMA_Unit * unit,
    uint32_t index) {
  uint64_t word = GLECMA_UNDEFINED;
  if (index < unit->param_count) {
    (void)grcore_stack_slot_get(stack, frame, GLECMA_FRAME_HEADER_SLOTS + index, &word);
    return (GLECMA_Value)word;
  }
  if (grcore_stack_slot_get(stack, frame, GLECMA_FRAME_HEADER_SLOTS + unit->param_count, &word) != GRCORE_OK ||
      !glecma_value_is_object((GLECMA_Value)word)) {
    return GLECMA_UNDEFINED;
  }
  uint32_t have = 0;
  const GLECMA_Value * words = glecma_slots_value_words((GLECMA_Value)word, &have);
  return index < have ? words[index] : GLECMA_UNDEFINED;
}

static GLECMA_Result define(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle value,
    bool enumerable) {
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      true, enumerable, true, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  bool ok = false;
  GLECMA_Result r = glecma_object_define_own_property(agent, object, key, &d, &ok, NULL);
  return r == GLECMA_OK && !ok ? GLECMA_ERR_INTERNAL : r;
}

static GLECMA_Result define_named(GLECMA_Agent * agent, GLECMA_Handle object, const char * name, GLECMA_Handle value) {
  GLECMA_Handle key;
  GLECMA_Result r = glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &key, NULL);
  return r == GLECMA_OK ? define(agent, object, key, value, false) : r;
}

GLECMA_Result glecma_interp_define_arguments_iterator(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle object) {
  GLECMA_Handle key, values;
  bool populated = false;
  GLECMA_Result r = glecma_symbol_well_known(agent, GLECMA_WELL_KNOWN_ITERATOR, &key, NULL);
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE_VALUES, &values, &populated, NULL);
  }
  if (r == GLECMA_OK && !populated) {
    r = GLECMA_ERR_INTERNAL;
  }
  return r == GLECMA_OK ? define(agent, object, key, values, false) : r;
}

/* The arguments object of the frame: the elements, `length`, @@iterator and `callee`, with no tie to the parameters. */
static GLECMA_Result arguments_of(GLECMA_Agent * agent, GLECMA_Handle function, GRCORE_FrameRef frame,
    GLECMA_Handle * out) {
  GRCORE_Stack * stack = grcore_context_stack(agent->context);
  uint64_t arguments = 0, unit_word = 0;
  if (grcore_stack_slot_get(stack, frame, GLECMA_FRAME_ARGUMENTS, &arguments) != GRCORE_OK ||
      grcore_stack_slot_get(stack, frame, GLECMA_FRAME_UNIT, &unit_word) != GRCORE_OK) {
    return GLECMA_ERR_INTERNAL;
  }
  const GLECMA_Unit * unit = (const GLECMA_Unit *)(uintptr_t)unit_word;
  const uint32_t count = glecma_frame_argument_count(arguments);
  GLECMA_Handle realm, proto, mark, number, callee_value;
  bool populated = false;
  GLECMA_Value f = GLECMA_UNDEFINED;
  GLECMA_Result s = glecma_handle_get(agent, function, &f);
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, glecma_function_realm_word(agent, f), &realm, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &proto, &populated, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, out, NULL);
  }
  for (uint32_t i = 0; s == GLECMA_OK && i < count; i++) {
    s = glecma_scope_open(agent, NULL);
    if (s != GLECMA_OK) {
      break;
    }
    GLECMA_Handle key, element;
    s = glecma_key_from_uint64(agent, i, &key, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, argument_at(stack, frame, unit, i), &element, NULL);
    }
    if (s == GLECMA_OK) {
      s = define(agent, *out, key, element, true);
    }
    (void)glecma_scope_close(agent);
  }
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, glecma_number((double)count), &number, NULL);
  }
  if (s == GLECMA_OK) {
    s = define_named(agent, *out, "length", number);
  }
  if (s == GLECMA_OK) {
    s = glecma_interp_define_arguments_iterator(agent, realm, *out);
  }
  if (s == GLECMA_OK) {
    (void)glecma_handle_get(agent, function, &f);
    s = glecma_handle_new(agent, f, &callee_value, NULL);
  }
  if (s == GLECMA_OK) {
    s = define_named(agent, *out, "callee", callee_value);
  }
  // The mark Object.prototype.toString knows an arguments object by (clause 20.1.3.6 step 7).
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, GLECMA_TRUE, &mark, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_islot_set(agent, *out, GLECMA_ISLOT_PARAMETER_MAP, mark, NULL);
  }
  return s;
}

GLECMA_Result glecma_interp_function_arguments(GLECMA_Agent * agent, GLECMA_Value function, GLECMA_Handle out) {
  const GRCORE_Stack * stack = grcore_context_stack(agent->context);
  const GRCORE_FrameRef frame = frame_of_function(stack, function);
  if (frame.offset == 0) {
    return glecma_handle_set(agent, out, GLECMA_NULL);
  }
  GLECMA_Handle f, object;
  GLECMA_Result s = glecma_handle_new(agent, function, &f, NULL);
  if (s == GLECMA_OK) {
    s = arguments_of(agent, f, frame, &object);
  }
  if (s == GLECMA_OK) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, object, &v);
    s = glecma_handle_set(agent, out, v);
  }
  return s;
}
