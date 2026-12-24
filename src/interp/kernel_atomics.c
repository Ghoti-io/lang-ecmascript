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
 * The kernels of Atomics (clause 25.4). Each acts at most once and answers what it read: all that can be refused is had before
 * the operation, so a call that is made again after a refusal has done nothing yet.
 */

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "bigint/progress.h"
#include "buffer/block.h"
#include "buffer/convert.h"
#include "buffer/element.h"
#include "heap/heap.h"
#include "interp/async_waits.h"
#include "interp/jobs.h"
#include "interp/kernel.h"
#include "object/buffer_object.h"
#include "object/view_object.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/options.h>
#include <ghoti.io/runtime-core/b/wait.h>

#include <math.h>

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (i < call->argc) {
    (void)glecma_handle_get(call->agent, call->args[i], &v);
  }
  return v;
}

/* An index or a length the unit computed: an integer from 0 to 2^53 - 1. */
static bool whole(GLECMA_Value v, uint64_t * out) {
  if (!glecma_value_is_number(v)) {
    return false;
  }
  const double d = glecma_number_value(v);
  if (!(d >= 0.0 && d <= 9007199254740991.0) || d != (double)(uint64_t)d) {
    return false;
  }
  *out = (uint64_t)d;
  return true;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, GLECMA_Value v) {
  const GLECMA_Result r = glecma_handle_new(call->agent, v, &call->result, NULL);
  if (r != GLECMA_OK) {
    call->failure = r;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  return GLECMA_KSTATUS_DONE;
}

/* The element types an Atomics method takes (IsUnclampedIntegerElementType or IsBigIntElementType, clause 25.4.3.1). */
static bool atomic_kind(GLECMA_ElementKind kind) {
  switch (kind) {
    case GLECMA_KIND_INT8: case GLECMA_KIND_UINT8: case GLECMA_KIND_INT16: case GLECMA_KIND_UINT16:
    case GLECMA_KIND_INT32: case GLECMA_KIND_UINT32: case GLECMA_KIND_BIGINT64: case GLECMA_KIND_BIGUINT64: return true;
    default: return false;
  }
}

/* The element types an agent can wait on. */
static bool waitable(GLECMA_ElementKind kind) {
  return kind == GLECMA_KIND_INT32 || kind == GLECMA_KIND_BIGINT64;
}

/* atomics_length(value): ValidateIntegerTypedArray (clause 25.4.3.1), and the length it read. */
GLECMA_KernelStatus glecma_kernel_atomics_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  const GLECMA_ElementKind kind = glecma_typed_array_kind(call->agent, v);
  if (kind == GLECMA_KIND_COUNT) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_ATOMICS_ARRAY, NULL);
  }
  const GLECMA_Witness w = glecma_witness_of_view(call->agent, v, GLECMA_LENGTH_UNORDERED);
  if (w.out_of_bounds) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_VIEW_OUT_OF_BOUNDS, NULL);
  }
  if (!atomic_kind(kind)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_ATOMICS_ARRAY, NULL);
  }
  return done(call, glecma_number((double)w.length));
}

/* atomics_wait_length(value, shared): ValidateIntegerTypedArray for a waitable type (clause 25.4.3.1), and, when `shared`, that
 * the buffer is a SharedArrayBuffer (DoWait step 3). The length it read. */
GLECMA_KernelStatus glecma_kernel_atomics_wait_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  const GLECMA_ElementKind kind = glecma_typed_array_kind(call->agent, v);
  if (kind == GLECMA_KIND_COUNT) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_ATOMICS_WAIT_ARRAY, NULL);
  }
  const GLECMA_Witness w = glecma_witness_of_view(call->agent, v, GLECMA_LENGTH_UNORDERED);
  if (w.out_of_bounds) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_VIEW_OUT_OF_BOUNDS, NULL);
  }
  if (!waitable(kind)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_ATOMICS_WAIT_ARRAY, NULL);
  }
  if (operand(call, 1) == GLECMA_TRUE && !w.shared) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_ATOMICS_NOT_SHARED, NULL);
  }
  return done(call, glecma_number((double)w.length));
}

/* The room for an answer, had before the operation: a refusal after it would do it twice. */
static GLECMA_KernelStatus answer_room(GLECMA_KernelCall * call, GLECMA_ElementKind kind) {
  const GLECMA_Result r = glecma_kind_is_big(kind) ? glecma_bigint_new_space(call->agent, 2, &call->result, NULL)
                                                   : glecma_handle_new(call->agent, GLECMA_UNDEFINED, &call->result, NULL);
  if (r != GLECMA_OK) {
    call->failure = r;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  return GLECMA_KSTATUS_DONE;
}

static GLECMA_Value word_of_result(const GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, call->result, &v);
  return v;
}

/* Puts the bits an element held into that room. Allocates nothing. */
static void answer(GLECMA_KernelCall * call, GLECMA_ElementKind kind, uint64_t bits) {
  if (!glecma_kind_is_big(kind)) {
    (void)glecma_handle_set(call->agent, call->result, glecma_raw_to_number(kind, bits));
    return;
  }
  const bool negative = kind == GLECMA_KIND_BIGINT64 && (int64_t)bits < 0;
  const uint64_t magnitude = negative ? 0u - bits : bits;
  const GLECMA_Value big = word_of_result(call);
  GLECMA_BigIntLimb * limbs = glecma_bigint_space(big);
  limbs[0] = (GLECMA_BigIntLimb)magnitude;
  limbs[1] = (GLECMA_BigIntLimb)(magnitude >> 32);
  glecma_bigint_finish(big, 2, negative);
}

/* RevalidateAtomicAccess (clause 25.4.3.4), after every conversion and allocation, and right before the access. The text refuses
 * a position past the buffer; an element that is there in part is refused as well, with the same RangeError. */
static GLECMA_KernelStatus place(GLECMA_KernelCall * call, uint64_t index, GLECMA_Witness * w, size_t * position) {
  *w = glecma_witness_of_view(call->agent, operand(call, 0), GLECMA_LENGTH_UNORDERED);
  if (w->out_of_bounds) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_VIEW_OUT_OF_BOUNDS, NULL);
  }
  if (index >= w->length) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INDEX_OUT_OF_RANGE, NULL);
  }
  *position = w->start + (size_t)index * w->width;
  return GLECMA_KSTATUS_DONE;
}

/* What the operations have in common: an element type and an index the unit has checked. */
static bool target(const GLECMA_KernelCall * call, GLECMA_ElementKind * kind, uint64_t * index) {
  *kind = glecma_typed_array_kind(call->agent, operand(call, 0));
  return *kind != GLECMA_KIND_COUNT && atomic_kind(*kind) && whole(operand(call, 1), index);
}

/* Whether a value is one the unit has converted for the element type. */
static bool converted(GLECMA_ElementKind kind, GLECMA_Value v) {
  return glecma_kind_is_big(kind) ? glecma_value_is_bigint(v) : glecma_value_is_number(v);
}

/* atomics_load(view, index): clause 25.4.9. */
GLECMA_KernelStatus glecma_kernel_atomics_load(GLECMA_KernelCall * call) {
  GLECMA_ElementKind kind;
  uint64_t index = 0;
  if (!target(call, &kind, &index)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Witness w;
  size_t position = 0;
  GLECMA_KernelStatus status = answer_room(call, kind);
  if (status == GLECMA_KSTATUS_DONE) {
    status = place(call, index, &w, &position);
  }
  if (status == GLECMA_KSTATUS_DONE) {
    answer(call, kind, glecma_raw_atomic_load(call->agent, &w, position, w.width));
  }
  return status;
}

/* atomics_store(view, index, value): clause 25.4.11. The answer is the value, not what the element can hold of it. */
GLECMA_KernelStatus glecma_kernel_atomics_store(GLECMA_KernelCall * call) {
  GLECMA_ElementKind kind;
  uint64_t index = 0;
  if (!target(call, &kind, &index) || !converted(kind, operand(call, 2))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Witness w;
  size_t position = 0;
  GLECMA_KernelStatus status = done(call, operand(call, 2));
  if (status == GLECMA_KSTATUS_DONE) {
    status = place(call, index, &w, &position);
  }
  if (status == GLECMA_KSTATUS_DONE) {
    glecma_raw_atomic_store(call->agent, &w, position, w.width, glecma_value_to_raw(kind, operand(call, 2)));
  }
  return status;
}

/* atomics_modify(view, index, value, op): AtomicReadModifyWrite (clause 25.4.3.14); `op` is a GLECMA_AtomicOp. */
GLECMA_KernelStatus glecma_kernel_atomics_modify(GLECMA_KernelCall * call) {
  GLECMA_ElementKind kind;
  uint64_t index = 0, op = 0;
  if (!target(call, &kind, &index) || !converted(kind, operand(call, 2)) || !whole(operand(call, 3), &op) ||
      op >= GLECMA_ATOMIC_OP_COUNT) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Witness w;
  size_t position = 0;
  GLECMA_KernelStatus status = answer_room(call, kind);
  if (status == GLECMA_KSTATUS_DONE) {
    status = place(call, index, &w, &position);
  }
  if (status == GLECMA_KSTATUS_DONE) {
    const uint64_t bits = glecma_value_to_raw(kind, operand(call, 2));
    answer(call, kind, glecma_raw_atomic_modify(call->agent, &w, position, w.width, (GLECMA_AtomicOp)op, bits));
  }
  return status;
}

/* atomics_compare_exchange(view, index, expected, replacement): clause 25.4.6. The expected value is compared as an element
 * of the type would hold it. */
GLECMA_KernelStatus glecma_kernel_atomics_compare_exchange(GLECMA_KernelCall * call) {
  GLECMA_ElementKind kind;
  uint64_t index = 0;
  if (!target(call, &kind, &index) || !converted(kind, operand(call, 2)) || !converted(kind, operand(call, 3))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Witness w;
  size_t position = 0;
  GLECMA_KernelStatus status = answer_room(call, kind);
  if (status == GLECMA_KSTATUS_DONE) {
    status = place(call, index, &w, &position);
  }
  if (status == GLECMA_KSTATUS_DONE) {
    const uint64_t expected = glecma_value_to_raw(kind, operand(call, 2));
    const uint64_t replacement = glecma_value_to_raw(kind, operand(call, 3));
    answer(call, kind, glecma_raw_atomic_compare_exchange(call->agent, &w, position, w.width, expected, replacement));
  }
  return status;
}

/* atomics_is_lock_free(size): clause 25.4.8, of an integral Number or an infinity. */
GLECMA_KernelStatus glecma_kernel_atomics_is_lock_free(GLECMA_KernelCall * call) {
  uint64_t size = 0;
  if (!glecma_value_is_number(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return done(call, glecma_value_from_bool(whole(operand(call, 0), &size) && size <= 8u && glecma_raw_is_lock_free((size_t)size)));
}

/* ---- Waiting and notifying ------------------------------------------------------------------------------------------- */

enum { PROGRESS_WAIT = 32 };

/* The body of an incremental entry: one step, then its work to the poll. */
static GLECMA_KernelStatus incremental(GLECMA_KernelCall * call, GLECMA_KernelStatus (*step)(GLECMA_KernelCall * call)) {
  const GLECMA_KernelStatus status = step(call);
  if ((status == GLECMA_KSTATUS_DONE || status == GLECMA_KSTATUS_MORE) && !glecma_kernel_work(call, 1)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return status;
}

/* The region under a typed array of shared memory, which the agent's context has attached. */
static GRCORE_Region * region_of(const GLECMA_KernelCall * call) {
  const GLECMA_Value buffer = glecma_view_buffer(call->agent, operand(call, 0));
  return glecma_buffer_block(call->agent, buffer)->region;
}

/* `ms` milliseconds from now, on the agent's clock; INT64_MAX for never. A part of a nanosecond counts as a whole one, so
 * that no wait is shorter than it was asked to be. */
static int64_t deadline_after(const GLECMA_Agent * agent, double ms) {
  const int64_t now = glecma_agent_now(agent);
  const double ns = ceil(ms * 1e6);
  return ns < (double)(INT64_MAX - now) ? now + (int64_t)ns : INT64_MAX;
}

static uint64_t time_left(const GLECMA_Agent * agent, int64_t deadline) {
  if (deadline == INT64_MAX) {
    return GRCORE_UNLIMITED;
  }
  const int64_t now = glecma_agent_now(agent);
  return deadline > now ? (uint64_t)(deadline - now) : 0u;
}

/* One stretch of a wait: until a notify, the timeout or a request. A request leaves the agent in the queue, so the loop that
 * drives this polls, may pause there, and comes back; a notify that came meanwhile is found then. All that can be refused
 * is had before the agent enters the queue. */
static GLECMA_KernelStatus wait_step(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_ElementKind kind;
  uint64_t index = 0;
  const GLECMA_Value timeout = operand(call, 3);
  if (!target(call, &kind, &index) || !waitable(kind) || !converted(kind, operand(call, 2)) || !glecma_value_is_number(timeout)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GRCORE_WaitOutcome outcome = GRCORE_WAIT_OK;
  GRCORE_Result r;
  GLECMA_Handle progress = call->args[4];
  const GLECMA_Progress * p = glecma_progress_of(agent, operand(call, 4));
  const bool begun = p != NULL;
  int64_t deadline = begun ? (int64_t)p->end : INT64_MAX;
  if (!begun) {
    if ((grcore_context_capabilities(agent->context) & GRCORE_CAPABILITY_BLOCK) == 0) {
      return glecma_kernel_throw(call, GLECMA_ERROR_CODE_ATOMICS_MAY_NOT_BLOCK, NULL);
    }
    if (agent->waiting) {
      return glecma_kernel_throw(call, GLECMA_ERROR_CODE_ATOMICS_WAIT_NESTED, NULL);
    }
    const GLECMA_Result made = glecma_progress_new(agent, false, 0, 0, &progress, NULL);
    if (made != GLECMA_OK) {
      call->failure = made;
      return GLECMA_KSTATUS_RETRY_MEMORY;
    }
  } else if (p->kernel != PROGRESS_WAIT || !agent->waiting) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_KernelStatus status = done(call, GLECMA_UNDEFINED);
  if (status != GLECMA_KSTATUS_DONE) {
    return status; // a wait that is queued stays so, and the next call goes on with it
  }
  if (!begun) {
    GLECMA_Witness w;
    size_t position = 0;
    status = place(call, index, &w, &position);
    if (status != GLECMA_KSTATUS_DONE) {
      return status;
    }
    deadline = deadline_after(agent, glecma_number_value(timeout));
    GLECMA_Value word = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, progress, &word);
    GLECMA_Progress * fresh = glecma_progress_of(agent, word);
    fresh->kernel = PROGRESS_WAIT;
    fresh->end = (uint64_t)deadline;
    agent->waiting = true;
    r = grcore_wait(agent->context, region_of(call), position, w.width, glecma_value_to_raw(kind, operand(call, 2)),
        time_left(agent, deadline), &outcome);
  } else {
    r = grcore_wait_continue(agent->context, time_left(agent, deadline), &outcome);
  }
  if (r == GRCORE_OK && outcome == GRCORE_WAIT_REQUEST) {
    call->result = progress;
    return GLECMA_KSTATUS_MORE;
  }
  agent->waiting = false;
  if (r != GRCORE_OK) {
    call->failure = r == GRCORE_ERR_OOM ? GLECMA_ERR_OOM : GLECMA_ERR_INTERNAL;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  (void)glecma_handle_set(agent, call->result, glecma_number((double)outcome));
  return GLECMA_KSTATUS_DONE;
}

/* atomics_wait(view, index, value, timeout, progress): DoWait from step 11, blocking (clause 25.4.3.15). `timeout` is in
 * milliseconds, not below 0, and may be infinite. Answers 0 for "ok", 1 for "not-equal" and 2 for "timed-out". */
GLECMA_KernelStatus glecma_kernel_atomics_wait(GLECMA_KernelCall * call) {
  return incremental(call, wait_step);
}

/* atomics_wait_async(view, index, value, timeout, callback, promise): DoWait from step 14, not blocking. Answers as atomics_wait
 * does, 0 being that the wait is queued; `callback` is then called by a job that settles `promise`, unless the agent's own
 * notify settles it. A wait of no time is never queued, so no notify counts it. */
GLECMA_KernelStatus glecma_kernel_atomics_wait_async(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_ElementKind kind;
  uint64_t index = 0;
  const GLECMA_Value timeout = operand(call, 3);
  if (!target(call, &kind, &index) || !waitable(kind) || !converted(kind, operand(call, 2)) || !glecma_value_is_number(timeout)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle arguments = GLECMA_NO_HANDLE, realm = GLECMA_NO_HANDLE, job = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_async_waits_reserve(agent);
  r = r == GLECMA_OK ? glecma_slots_new(agent, 1, &arguments, NULL) : r;
  r = r == GLECMA_OK ? glecma_handle_new(agent, GLECMA_UNDEFINED, &realm, NULL) : r;
  r = r == GLECMA_OK ? glecma_job_new(agent, call->args[4], arguments, realm, &job) : r;
  if (r != GLECMA_OK) {
    call->failure = r;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  GLECMA_KernelStatus status = done(call, GLECMA_UNDEFINED);
  GLECMA_Witness w;
  size_t position = 0;
  status = status == GLECMA_KSTATUS_DONE ? place(call, index, &w, &position) : status;
  if (status != GLECMA_KSTATUS_DONE) {
    return status;
  }
  const uint64_t expected = glecma_value_to_raw(kind, operand(call, 2));
  GRCORE_WaitOutcome outcome = GRCORE_WAIT_OK;
  if (glecma_number_value(timeout) == 0) {
    outcome = glecma_raw_atomic_load(agent, &w, position, w.width) == expected ? GRCORE_WAIT_TIMED_OUT : GRCORE_WAIT_NOT_EQUAL;
  } else {
    const int64_t deadline = deadline_after(agent, glecma_number_value(timeout));
    uint64_t token = 0;
    const GRCORE_Result c = grcore_wait_async(agent->context, region_of(call), position, w.width, expected, agent->async.kind, &outcome, &token);
    if (c != GRCORE_OK) {
      call->failure = c == GRCORE_ERR_OOM ? GLECMA_ERR_OOM : GLECMA_ERR_INTERNAL;
      return GLECMA_KSTATUS_RETRY_MEMORY;
    }
    if (outcome == GRCORE_WAIT_OK) {
      GLECMA_Value made = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, job, &made);
      glecma_async_waits_add(agent, token, deadline, made, operand(call, 5), glecma_view_buffer(agent, operand(call, 0)));
    }
  }
  (void)glecma_handle_set(agent, call->result, glecma_number((double)outcome));
  return GLECMA_KSTATUS_DONE;
}

/* atomics_take_own(): straight after a notify, sets aside the waits of the agent's own that it ended. */
GLECMA_KernelStatus glecma_kernel_atomics_take_own(GLECMA_KernelCall * call) {
  const GLECMA_KernelStatus status = done(call, GLECMA_UNDEFINED);
  if (status == GLECMA_KSTATUS_DONE) {
    glecma_async_waits_take_own(call->agent);
  }
  return status;
}

/* atomics_next_own(resolved): the promise of the oldest wait set aside, or undefined; when `resolved`, of the one after it, for
 * the oldest has been resolved. */
GLECMA_KernelStatus glecma_kernel_atomics_next_own(GLECMA_KernelCall * call) {
  const GLECMA_KernelStatus status = done(call, GLECMA_UNDEFINED);
  if (status == GLECMA_KSTATUS_DONE) {
    if (operand(call, 0) == GLECMA_TRUE) {
      glecma_async_waits_drop_own(call->agent);
    }
    (void)glecma_handle_set(call->agent, call->result, glecma_async_waits_own(call->agent));
  }
  return status;
}

/* atomics_notify(view, index, count): clause 25.4.15 from step 4; how many were woken. */
GLECMA_KernelStatus glecma_kernel_atomics_notify(GLECMA_KernelCall * call) {
  GLECMA_ElementKind kind;
  uint64_t index = 0;
  const GLECMA_Value count = operand(call, 2);
  if (!target(call, &kind, &index) || !waitable(kind) || !glecma_value_is_number(count) || !(glecma_number_value(count) >= 0)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Witness w = glecma_witness_of_view(call->agent, operand(call, 0), GLECMA_LENGTH_UNORDERED);
  GLECMA_KernelStatus status = done(call, glecma_number(0.0));
  if (status != GLECMA_KSTATUS_DONE || !w.shared) {
    return status; // nobody waits on a buffer of one agent, whatever has become of it
  }
  size_t position = 0, woken = 0;
  status = place(call, index, &w, &position);
  if (status != GLECMA_KSTATUS_DONE) {
    return status;
  }
  const double n = glecma_number_value(count);
  if (grcore_wait_notify(call->agent->context, region_of(call), position, n < 0x1p53 && n < (double)SIZE_MAX ? (size_t)n : GRCORE_NOTIFY_ALL,
          &woken) != GRCORE_OK) {
    call->failure = GLECMA_ERR_INTERNAL;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  (void)glecma_handle_set(call->agent, call->result, glecma_number((double)woken));
  return GLECMA_KSTATUS_DONE;
}
