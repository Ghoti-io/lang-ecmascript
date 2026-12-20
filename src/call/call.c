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
 * The call seam. See call.h.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "call/call.h"
#include "heap/heap.h"
#include "object/function.h"
#include "object/object_internal.h"

static bool failure_ok(const GLECMA_Failure * failure) {
  return failure == NULL || failure->size >= GLECMA_FAILURE_HEADER_SIZE;
}

// `arguments` holds a slot array or undefined.
static bool arguments_ok(const GLECMA_Agent * agent, GLECMA_Handle arguments) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, arguments, &v) != GLECMA_OK) {
    return false;
  }
  uint32_t n = 0;
  return v == GLECMA_UNDEFINED || glecma_slots_length(agent, arguments, &n) == GLECMA_OK;
}

static GLECMA_Result seam_begin(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle arguments,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or outcome");
  }
  GLECMA_Value f = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, callee, &f) != GLECMA_OK || !arguments_ok(agent, arguments)) {
    return glecma_object_invalid(failure, "A callee or arguments handle that is not valid");
  }
  return glecma_outcome_prepare(agent, out, failure);
}

GLECMA_Result glecma_call_native(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = seam_begin(agent, callee, arguments, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_Native * entry = glecma_native_entry(agent, glecma_hv(agent, callee));
  if (entry == NULL) {
    return glecma_object_invalid(failure, "The callee is not a native function");
  }
  return entry->fn(agent, callee, this_value, arguments, out, failure);
}

GLECMA_Result glecma_obj_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = seam_begin(agent, callee, arguments, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_ObjectMethods * m = glecma_methods_of(agent, glecma_hv(agent, callee));
  GLECMA_Value cv = GLECMA_UNDEFINED;
  if ((m == NULL || m->call == NULL) && glecma_handle_get(agent, callee, &cv) == GLECMA_OK &&
      glecma_value_is_script_function(agent, cv)) {
    // A function of bytecode is called by the interpreter: its [[Call]] answers the call form of a delegate.
    out->completion = GLECMA_DELEGATE;
    out->routine = GLECMA_ROUTINE_NONE;
    out->value = callee;
    out->receiver = this_value;
    out->arguments = arguments;
    return GLECMA_OK;
  }
  if (m == NULL || m->call == NULL) {
    return glecma_object_invalid(failure, "The callee has no [[Call]] (IsCallable is the caller's)");
  }
  return m->call(agent, callee, this_value, arguments, out, failure);
}

GLECMA_Result glecma_obj_construct(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle arguments,
    GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = seam_begin(agent, callee, arguments, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_ObjectMethods * m = glecma_methods_of(agent, glecma_hv(agent, callee));
  GLECMA_Value nt = GLECMA_UNDEFINED;
  if (m == NULL || m->construct == NULL || glecma_handle_get(agent, new_target, &nt) != GLECMA_OK ||
      !glecma_value_is_constructor(agent, nt)) {
    return glecma_object_invalid(failure, "The callee or the new target is not a constructor");
  }
  return m->construct(agent, callee, arguments, new_target, out, failure);
}

GLECMA_Result glecma_op_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = seam_begin(agent, callee, arguments, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!glecma_is_callable(agent, glecma_hv(agent, callee))) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_NOT_CALLABLE, NULL, failure); // step 2
  }
  return glecma_obj_call(agent, callee, this_value, arguments, out, failure);
}
