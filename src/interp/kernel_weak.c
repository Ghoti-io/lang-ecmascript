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
 * The kernels of WeakRef and FinalizationRegistry (clauses 26.1 and 26.2; documentation/design.md, "Weak references"). A registry's kernel that
 * changes its table stores the table in the slot last, and nothing after that can be refused.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "collection/registry.h"
#include "collection/weak_ref.h"
#include "key/key.h"
#include "object/function.h"
#include "object/islots.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "value/equal.h"
#include "value/value.h"

static GLECMA_Value word_of(const GLECMA_KernelCall * call, GLECMA_Handle handle) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, handle, &v);
  return v;
}

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  return i < call->argc ? word_of(call, call->args[i]) : GLECMA_UNDEFINED;
}

static GLECMA_KernelStatus refused(GLECMA_KernelCall * call, GLECMA_Result r) {
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

/* What an internal slot of the receiver holds, or undefined when it has none (RequireInternalSlot). */
static GLECMA_Value slot_word(const GLECMA_KernelCall * call, uint32_t slot) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  return glecma_islot_get(call->agent, operand(call, 0), slot, &v) ? v : GLECMA_UNDEFINED;
}

/* ---- WeakRef (clause 26.1) ----------------------------------------------------------------------------------------- */

/* weakref_create(prototype, target): the target is among the kept objects at once (clause 26.1.1.1, step 5). */
GLECMA_KernelStatus glecma_kernel_weakref_create(GLECMA_KernelCall * call) {
  if (!glecma_value_is_object(operand(call, 0)) || !glecma_value_can_be_held_weakly(operand(call, 1))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle ref, target;
  GLECMA_Result r = glecma_weak_ref_new(call->agent, call->args[1], &ref, NULL);
  if (r == GLECMA_OK) {
    r = glecma_object_new(call->agent, GLECMA_OBJECT_TYPE_ORDINARY, call->args[0], &call->result, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(call->agent, call->result, GLECMA_ISLOT_WEAK_REF_DATA, ref, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(call->agent, GLECMA_UNDEFINED, &target, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_weak_ref_read(call->agent, ref, target, NULL);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* WeakRef.prototype.deref (clause 26.1.3.2). */
GLECMA_KernelStatus glecma_kernel_weakref_deref(GLECMA_KernelCall * call) {
  const GLECMA_Value word = slot_word(call, GLECMA_ISLOT_WEAK_REF_DATA);
  if (glecma_value_is_undefined(word)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  GLECMA_Handle ref;
  GLECMA_Result r = glecma_handle_new(call->agent, word, &ref, NULL);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(call->agent, GLECMA_UNDEFINED, &call->result, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_weak_ref_read(call->agent, ref, call->result, NULL);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

static bool weak_work(void * context, uint64_t units) {
  return glecma_kernel_work(context, units);
}

/* ---- FinalizationRegistry (clause 26.2) ---------------------------------------------------------------------------- */

/* finreg_create(prototype, job, realm): a registry whose cleanup job is a call of `job` for the realm. */
GLECMA_KernelStatus glecma_kernel_finreg_create(GLECMA_KernelCall * call) {
  if (!glecma_value_is_object(operand(call, 0)) || !glecma_value_is_object(operand(call, 1))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle table;
  GLECMA_Result r = glecma_registry_new(call->agent, call->args[1], call->args[2], &table, NULL);
  if (r == GLECMA_OK) {
    r = glecma_object_new(call->agent, GLECMA_OBJECT_TYPE_ORDINARY, call->args[0], &call->result, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(call->agent, call->result, GLECMA_ISLOT_FINALIZATION_DATA, table, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_registry_enlist(call->agent, call->result, NULL);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

typedef enum { REGISTER, UNREGISTER, TAKE } Operation;

/* One operation on a registry's table. The answer's handle is made first. */
static GLECMA_KernelStatus on_registry(GLECMA_KernelCall * call, Operation operation) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Value word = slot_word(call, GLECMA_ISLOT_FINALIZATION_DATA);
  if (glecma_value_is_undefined(word)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  if (operation == REGISTER) {
    if (!glecma_value_can_be_held_weakly(operand(call, 1))) {
      return glecma_kernel_throw(call, GLECMA_ERROR_CODE_NOT_HELD_WEAKLY, NULL);
    }
    if (glecma_same_value(operand(call, 1), operand(call, 2))) {
      return glecma_kernel_throw(call, GLECMA_ERROR_CODE_REGISTRY_HOLDS_TARGET, NULL);
    }
  }
  if (operation != TAKE) {
    const GLECMA_Value token = operand(call, operation == REGISTER ? 3 : 1);
    if (!glecma_value_can_be_held_weakly(token) && !(operation == REGISTER && glecma_value_is_undefined(token))) {
      return glecma_kernel_throw(call, GLECMA_ERROR_CODE_NOT_HELD_WEAKLY, NULL);
    }
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_WorkPoll poll = {weak_work, call, false};
  GLECMA_Handle table;
  GLECMA_Result r = glecma_handle_new(agent, word, &table, &f);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, operation == TAKE ? operand(call, 1) : GLECMA_UNDEFINED, &call->result, &f);
  }
  bool did = false;
  if (r == GLECMA_OK) {
    switch (operation) {
    case REGISTER:
      r = glecma_registry_add(agent, table, call->args[1], call->args[2], call->args[3], &poll, &f);
      break;
    case UNREGISTER:
      r = glecma_registry_remove(agent, table, call->args[1], &did, &poll, &f);
      break;
    case TAKE:
      r = glecma_registry_take(agent, table, call->result, &did, &poll, &f);
      break;
    }
  }
  if (r != GLECMA_OK) {
    if (poll.aborted) {
      return GLECMA_KSTATUS_UNWIND;
    }
    return glecma_kernel_cap(r, &f) ? glecma_kernel_throw(call, GLECMA_ERROR_CODE_COLLECTION_SIZE, NULL) : refused(call, r);
  }
  if (operation == UNREGISTER) {
    (void)glecma_handle_set(agent, call->result, glecma_value_from_bool(did));
  }
  if (word_of(call, table) != slot_word(call, GLECMA_ISLOT_FINALIZATION_DATA)) {
    glecma_islot_replace(agent, operand(call, 0), GLECMA_ISLOT_FINALIZATION_DATA, word_of(call, table));
  }
  return GLECMA_KSTATUS_DONE;
}

/* FinalizationRegistry.prototype.register (clause 26.2.3.2). */
GLECMA_KernelStatus glecma_kernel_finreg_register(GLECMA_KernelCall * call) {
  return on_registry(call, REGISTER);
}

/* FinalizationRegistry.prototype.unregister (clause 26.2.3.3). */
GLECMA_KernelStatus glecma_kernel_finreg_unregister(GLECMA_KernelCall * call) {
  return on_registry(call, UNREGISTER);
}

/* finreg_take(registry, none): the held value of the oldest record whose target has died, which it removes, or `none`. */
GLECMA_KernelStatus glecma_kernel_finreg_take(GLECMA_KernelCall * call) {
  return on_registry(call, TAKE);
}
