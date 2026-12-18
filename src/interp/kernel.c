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
#include "interp/interp.h"
#include "key/key.h"
#include "object/function.h"
#include "string/str.h"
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

/* ---- The work callback of a string operation ------------------------------------------------------------ */

static bool string_work(void * context, uint64_t units) {
  return glecma_kernel_work(context, units);
}

/* A failure of a string operation, as the kernel's status: the cap is a RangeError, anything else a refusal. */
static GLECMA_KernelStatus string_failure(GLECMA_KernelCall * call, GLECMA_Result r, const GLECMA_Failure * f,
    const GLECMA_StringPoll * poll) {
  if (poll->aborted) {
    return GLECMA_KSTATUS_UNWIND;
  }
  if (r == GLECMA_ERR_LIMIT && f->limit != NULL) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    if (glecma_outcome_prepare(call->agent, &o, NULL) == GLECMA_OK &&
        glecma_throw_code(call->agent, &o, GLECMA_ERROR_CODE_STRING_LENGTH, NULL, NULL) == GLECMA_OK) {
      return GLECMA_KSTATUS_THREW;
    }
  }
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

GLECMA_KernelStatus glecma_kernel_string_concat(GLECMA_KernelCall * call) {
  GLECMA_StringPoll poll = {string_work, call, false};
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Result r = glecma_string_concat_polled(call->agent, call->args[0], call->args[1], &call->result, &poll, &f);
  if (r != GLECMA_OK) {
    return string_failure(call, r, &f, &poll);
  }
  return GLECMA_KSTATUS_DONE;
}

/* The order of two strings as a Number: -1, 0 or 1. */
GLECMA_KernelStatus glecma_kernel_string_compare(GLECMA_KernelCall * call) {
  GLECMA_StringPoll poll = {string_work, call, false};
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
  GLECMA_StringPoll poll = {string_work, call, false};
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  bool equal = false;
  GLECMA_Result r = glecma_string_equal_polled(call->agent, call->args[0], call->args[1], &equal, &poll, &f);
  if (r != GLECMA_OK) {
    return string_failure(call, r, &f, &poll);
  }
  call->failure = glecma_handle_new(call->agent, glecma_value_from_bool(equal), &call->result, NULL);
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
