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
 * The kernels bound directly as built-ins of the fundamental objects (documentation/builtins-catalog.tsv): the
 * Boolean and Symbol prototype methods, Symbol.keyFor, Error.isError and %ThrowTypeError%, the registry lookup of
 * Symbol.for, and the two halves of an error's `stack` (object/error_stack.h). The operand is the `this` value (or the argument) of the built-in; every one is total over operands and
 * throws the TypeError its clause says for one of the wrong brand.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "key/key.h"
#include "object/error_stack.h"
#include "object/function.h"
#include "object/islots.h"
#include "object/methods.h"
#include "string/str.h"
#include "value/value.h"

/* The one operand, or false. */
static bool operand(GLECMA_KernelCall * call, GLECMA_Value * v) {
  return call->argc == 1 && glecma_handle_get(call->agent, call->args[0], v) == GLECMA_OK;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, GLECMA_Value v) {
  call->failure = glecma_handle_new(call->agent, v, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus throw_code(GLECMA_KernelCall * call, uint32_t code) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (glecma_outcome_prepare(call->agent, &o, NULL) == GLECMA_OK &&
      glecma_throw_code(call->agent, &o, code, NULL, NULL) == GLECMA_OK) {
    return GLECMA_KSTATUS_THREW;
  }
  call->failure = GLECMA_ERR_OOM;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

/* ThisBooleanValue (clause 20.3.3.3.1): the value itself or the [[BooleanData]] of a Boolean object. */
static bool this_boolean(GLECMA_KernelCall * call, GLECMA_Value v, bool * out) {
  GLECMA_Value slot = GLECMA_UNDEFINED;
  if (v != GLECMA_TRUE && v != GLECMA_FALSE) {
    if (!glecma_value_is_object(v) || !glecma_islot_get(call->agent, v, GLECMA_ISLOT_BOOLEAN_DATA, &slot) ||
        glecma_value_is_undefined(slot)) {
      return false;
    }
    v = slot;
  }
  *out = v == GLECMA_TRUE;
  return true;
}

/* boolean_value_of(this): Boolean.prototype.valueOf (clause 20.3.3.3). */
GLECMA_KernelStatus glecma_kernel_boolean_value_of(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  bool b = false;
  if (!operand(call, &v)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return this_boolean(call, v, &b) ? done(call, glecma_value_from_bool(b))
                                   : throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
}

/* boolean_to_string(this): Boolean.prototype.toString (clause 20.3.3.2). */
GLECMA_KernelStatus glecma_kernel_boolean_to_string(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  bool b = false;
  if (!operand(call, &v)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!this_boolean(call, v, &b)) {
    return throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  call->failure = glecma_string_from_latin1(call->agent, (const uint8_t *)(b ? "true" : "false"), b ? 4u : 5u,
      &call->result, &f);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* ThisSymbolValue (clause 20.4.3.4.1): the symbol itself or the [[SymbolData]] of a Symbol object. */
static bool this_symbol(GLECMA_KernelCall * call, GLECMA_Value v, GLECMA_Value * out) {
  GLECMA_Value slot = GLECMA_UNDEFINED;
  if (!glecma_value_is_symbol(v)) {
    if (!glecma_value_is_object(v) || !glecma_islot_get(call->agent, v, GLECMA_ISLOT_SYMBOL_DATA, &slot) ||
        !glecma_value_is_symbol(slot)) {
      return false;
    }
    v = slot;
  }
  *out = v;
  return true;
}

/* symbol_value_of(this): Symbol.prototype.valueOf (clause 20.4.3.4). */
GLECMA_KernelStatus glecma_kernel_symbol_value_of(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED, symbol = GLECMA_UNDEFINED;
  if (!operand(call, &v)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return this_symbol(call, v, &symbol) ? done(call, symbol)
                                       : throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
}

/* symbol_to_primitive(this): Symbol.prototype[@@toPrimitive] (clause 20.4.3.5), which reads no hint. */
GLECMA_KernelStatus glecma_kernel_symbol_to_primitive(GLECMA_KernelCall * call) {
  return glecma_kernel_symbol_value_of(call);
}

/* symbol_to_string(this): Symbol.prototype.toString (clause 20.4.3.3). */
GLECMA_KernelStatus glecma_kernel_symbol_to_string(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED, symbol = GLECMA_UNDEFINED;
  if (!operand(call, &v)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!this_symbol(call, v, &symbol)) {
    return throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
  }
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  call->failure = glecma_handle_new(call->agent, symbol, &h, NULL);
  if (call->failure != GLECMA_OK) {
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  GLECMA_KernelCall inner = *call;
  inner.args = &h;
  GLECMA_KernelStatus status = glecma_kernel_symbol_descriptive_string(&inner);
  call->result = inner.result;
  call->failure = inner.failure;
  return status;
}

/* symbol_get_description(this): get Symbol.prototype.description (clause 20.4.3.2). */
GLECMA_KernelStatus glecma_kernel_symbol_get_description(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED, symbol = GLECMA_UNDEFINED;
  if (!operand(call, &v)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return this_symbol(call, v, &symbol) ? done(call, glecma_symbol_value_description(symbol))
                                       : throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
}

/* symbol_key_for(symbol): Symbol.keyFor (clause 20.4.2.6). */
GLECMA_KernelStatus glecma_kernel_symbol_key_for(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (!operand(call, &v)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_symbol(v)) {
    return throw_code(call, GLECMA_ERROR_CODE_NOT_A_SYMBOL);
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  call->failure = glecma_symbol_key_for(call->agent, call->args[0], &call->result, &f);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

static bool string_work(void * context, uint64_t units) {
  return glecma_kernel_work(context, units);
}

/* symbol_for(key): the registered symbol of a string (Symbol.for, clause 20.4.2.2). Anything but a string answers
 * undefined. */
GLECMA_KernelStatus glecma_kernel_symbol_for(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (!operand(call, &v)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_string(v)) {
    return done(call, GLECMA_UNDEFINED);
  }
  // The registry is asked with the key's atom, and a registered symbol's description is its key's atom, so two equal
  // keys are one string and the lookup reads no text.
  GLECMA_WorkPoll poll = {string_work, call, false};
  GLECMA_Handle key = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  call->failure = glecma_atom_from_string_polled(call->agent, call->args[0], &key, &poll, &f);
  if (poll.aborted) {
    return GLECMA_KSTATUS_UNWIND;
  }
  if (call->failure == GLECMA_OK) {
    call->failure = glecma_symbol_for(call->agent, key, &call->result, &f);
  }
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* error_is_error(value): Error.isError (clause 20.5.2.2), whether it is an object with [[ErrorData]]. */
GLECMA_KernelStatus glecma_kernel_error_is_error(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (!operand(call, &v)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return done(call, glecma_value_from_bool(glecma_error_kind(call->agent, v, NULL)));
}

/* function_throw_type_error(): %ThrowTypeError% (clause 10.2.4.1). */
GLECMA_KernelStatus glecma_kernel_function_throw_type_error(GLECMA_KernelCall * call) {
  return throw_code(call, GLECMA_ERROR_CODE_RESTRICTED_PROPERTY);
}

/* error_capture(skip): the structured stack trace of the running frames, leaving out those through the one running
 * `skip` when it is a function; undefined when the realm's stack extension is off. Its work is one pass over the frames,
 * whose number the stack's own limit bounds. */
GLECMA_KernelStatus glecma_kernel_error_capture(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (!operand(call, &v)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle trace = GLECMA_NO_HANDLE;
  call->failure = glecma_stack_capture(call->agent, glecma_value_is_object(v) ? call->args[0] : GLECMA_NO_HANDLE,
      &trace, NULL);
  if (call->failure != GLECMA_OK) {
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  if (trace == GLECMA_NO_HANDLE) {
    return done(call, GLECMA_UNDEFINED);
  }
  call->result = trace;
  return GLECMA_KSTATUS_DONE;
}

/* error_stack(target, trace): the `stack` value of the target for a trace of error_capture, made by the agent's stack
 * formatter; an error object keeps the trace. Undefined for anything else. */
GLECMA_KernelStatus glecma_kernel_error_stack(GLECMA_KernelCall * call) {
  GLECMA_Value target = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(call->agent, call->args[0], &target) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_object(target)) {
    return done(call, GLECMA_UNDEFINED);
  }
  call->failure = glecma_stack_format(call->agent, call->args[0], call->args[1], &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}
