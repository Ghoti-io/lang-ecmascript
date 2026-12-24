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
 * The kernels that walk an object's elements or its keys: the operations of the object layer that take one step for a
 * small object, done in parts that report their work for a large one.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "key/key.h"
#include "object/array.h"
#include "object/function.h"
#include "object/methods.h"
#include "object/object.h"
#include "realm/realm.h"
#include "value/value.h"

#include <string.h>

static bool element_work(void * context, uint64_t units) {
  return glecma_kernel_work(context, units);
}

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (i < call->argc) {
    (void)glecma_handle_get(call->agent, call->args[i], &v);
  }
  return v;
}

static GLECMA_KernelStatus ended(GLECMA_KernelCall * call, GLECMA_Result r, const GLECMA_WorkPoll * poll) {
  call->failure = r;
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : poll->aborted ? GLECMA_KSTATUS_UNWIND : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* array_truncate(array, length, writable): ArraySetLength from step 14 (clause 10.4.2.4), for a length below the
 * array's that ToUint32 answered. Whether every element at `length` and above went. */
GLECMA_KernelStatus glecma_kernel_array_truncate(GLECMA_KernelCall * call) {
  const GLECMA_Value length = operand(call, 1);
  if (call->argc != 3 || !glecma_value_is_array(call->agent, operand(call, 0)) || !glecma_value_is_number(length)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_WorkPoll poll = {element_work, call, false};
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result r = glecma_outcome_prepare(call->agent, &o, NULL);
  if (r == GLECMA_OK) {
    r = glecma_array_truncate(call->agent, call->args[0], glecma_number_value(length), operand(call, 2) == GLECMA_FALSE,
        &poll, &o, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(call->agent, glecma_value_from_bool(o.boolean), &call->result, NULL);
  }
  return ended(call, r, &poll);
}

/* own_property_keys(object): [[OwnPropertyKeys]] of an ordinary object, an array, a String object or a typed array, as an
 * engine's list. A typed array with more elements than a list holds is a RangeError. */
GLECMA_KernelStatus glecma_kernel_own_property_keys(GLECMA_KernelCall * call) {
  if (call->argc != 1 || !glecma_value_is_object(operand(call, 0)) ||
      !glecma_value_lists_own_keys(call->agent, operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_WorkPoll poll = {element_work, call, false};
  bool listed;
  GLECMA_Result r = glecma_value_own_keys_polled(call->agent, call->args[0], &listed, &call->result, &poll, NULL);
  if (r == GLECMA_OK && !listed) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    r = glecma_outcome_prepare(call->agent, &o, NULL);
    if (r == GLECMA_OK) {
      r = glecma_throw_code(call->agent, &o, GLECMA_ERROR_CODE_INVALID_ARRAY_LENGTH, NULL, NULL);
    }
    if (r == GLECMA_OK) {
      return GLECMA_KSTATUS_THREW;
    }
  }
  return ended(call, r, &poll);
}

/* ---- Iterator results (clause 7.4.14) ---------------------------------------------------------------------------- */

GLECMA_Result glecma_kernel_iterator_result(GLECMA_Agent * agent, GLECMA_Handle value, bool ended, GLECMA_Handle * out) {
  GLECMA_Handle realm = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE, flag;
  GLECMA_Result r = glecma_realm_current(agent, &realm, NULL);
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &proto, NULL, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, out, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, glecma_value_from_bool(ended), &flag, NULL);
  }
  static const char * const names[2] = {"value", "done"};
  for (uint32_t i = 0; r == GLECMA_OK && i < 2; i++) {
    GLECMA_Handle key;
    r = glecma_key_from_latin1(agent, (const uint8_t *)names[i], strlen(names[i]), &key, NULL);
    if (r == GLECMA_OK) {
      const GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                               GLECMA_DESC_CONFIGURABLE,
          true, true, true, i == 0 ? value : flag, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
      bool ok = false;
      r = glecma_object_define_own_property(agent, *out, key, &d, &ok, NULL);
    }
  }
  return r;
}
