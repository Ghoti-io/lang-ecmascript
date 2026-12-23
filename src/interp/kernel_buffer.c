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
 * The kernels of ArrayBuffer (clause 25.1; documentation/design.md, "ArrayBuffer objects and their bytes"): what the
 * getters read, a buffer made, resized and moved, and runs of bytes copied. Validation in the edition's order, and
 * everything that may run script, is the unit's. A copy is given a range the unit has just measured and takes a witness of
 * its own: a range outside it is not clamped, it is declined, so that a measurement the unit forgot is an engine failure
 * that shows and never a wrong address.
 *
 * Every kernel here with an effect makes its result's handle before the effect. The handle's allocation may be refused,
 * and the instruction then runs again from its start.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "buffer/block.h"
#include "buffer/element.h"
#include "object/buffer_object.h"
#include "object/function.h"
#include "object/methods.h"
#include "object/view_object.h"
#include "value/value.h"

static bool buffer_work(void * context, uint64_t units) {
  return glecma_kernel_work(context, units);
}

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (i < call->argc) {
    (void)glecma_handle_get(call->agent, call->args[i], &v);
  }
  return v;
}

static GLECMA_Value result_of(const GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, call->result, &v);
  return v;
}

/* A length or a position the unit computed: an integer from 0 to 2^53 - 1. */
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

static GLECMA_KernelStatus refused(GLECMA_KernelCall * call, GLECMA_Result r) {
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, GLECMA_Value v) {
  const GLECMA_Result r = glecma_handle_new(call->agent, v, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

static GLECMA_KernelStatus throw_code(GLECMA_KernelCall * call, uint32_t code) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result r = glecma_outcome_prepare(call->agent, &o, NULL);
  if (r == GLECMA_OK) {
    r = glecma_throw_code(call->agent, &o, code, NULL, NULL);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_THREW : refused(call, r);
}

/* What a block's answer other than DONE comes to: a RangeError, a refusal of a small allocation, or the run's end. */
static GLECMA_KernelStatus not_had(GLECMA_KernelCall * call, GLECMA_BlockAnswer answer) {
  switch (answer) {
    case GLECMA_BLOCK_STOPPED: return GLECMA_KSTATUS_UNWIND;
    case GLECMA_BLOCK_OOM: return refused(call, GLECMA_ERR_OOM);
    case GLECMA_BLOCK_LIMIT: return refused(call, GLECMA_ERR_LIMIT);
    default: return throw_code(call, (uint32_t)glecma_block_error_code(answer));
  }
}

/* ---- What the getters read (clauses 25.1.6.1 and 25.1.6.3 to 25.1.6.5) ------------------------------------------- */

GLECMA_KernelStatus glecma_kernel_arraybuffer_is_view(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  return done(call,
      glecma_value_from_bool(glecma_value_is_typed_array(call->agent, v) || glecma_value_is_data_view(call->agent, v)));
}

GLECMA_KernelStatus glecma_kernel_arraybuffer_get_byte_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_array_buffer(call->agent, v)) {
    return throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
  }
  const GLECMA_Witness w = glecma_witness_of_block(glecma_buffer_block(call->agent, v), GLECMA_LENGTH_SEQ_CST);
  return done(call, glecma_number((double)w.length));
}

GLECMA_KernelStatus glecma_kernel_arraybuffer_get_max_byte_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_array_buffer(call->agent, v)) {
    return throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
  }
  const GLECMA_Witness w = glecma_witness_of_block(glecma_buffer_block(call->agent, v), GLECMA_LENGTH_SEQ_CST);
  const uint64_t max = glecma_buffer_max_length(call->agent, v);
  return done(call, glecma_number(w.out_of_bounds ? 0.0 : (double)(max == GLECMA_BLOCK_FIXED ? w.length : max)));
}

GLECMA_KernelStatus glecma_kernel_arraybuffer_get_resizable(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_array_buffer(call->agent, v)) {
    return throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
  }
  return done(call, glecma_value_from_bool(glecma_buffer_max_length(call->agent, v) != GLECMA_BLOCK_FIXED));
}

GLECMA_KernelStatus glecma_kernel_arraybuffer_get_detached(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_array_buffer(call->agent, v)) {
    return throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
  }
  return done(call, glecma_value_from_bool(glecma_buffer_block(call->agent, v) == NULL));
}

/* arraybuffer_length(value): the length now, -1 for a detached buffer, and undefined for what is no ArrayBuffer. */
GLECMA_KernelStatus glecma_kernel_arraybuffer_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_array_buffer(call->agent, v)) {
    return done(call, GLECMA_UNDEFINED);
  }
  const GLECMA_Witness w = glecma_witness_of_block(glecma_buffer_block(call->agent, v), GLECMA_LENGTH_SEQ_CST);
  return done(call, w.out_of_bounds ? glecma_number_from_int32(-1) : glecma_number((double)w.length));
}

/* arraybuffer_max_length(value): the maximum of a resizable buffer, detached or not; undefined for any other value. */
GLECMA_KernelStatus glecma_kernel_arraybuffer_max_length(GLECMA_KernelCall * call) {
  const uint64_t max = glecma_buffer_max_length(call->agent, operand(call, 0));
  return done(call, max == GLECMA_BLOCK_FIXED ? GLECMA_UNDEFINED : glecma_number((double)max));
}

/* ---- Making, resizing and moving ------------------------------------------------------------------------------- */

/* The operand that is a maximum length, or undefined for a buffer of a fixed one. */
static bool maximum(GLECMA_Value v, uint64_t * out) {
  *out = GLECMA_BLOCK_FIXED;
  return v == GLECMA_UNDEFINED || whole(v, out);
}

/* arraybuffer_allocate(length, max, proto): AllocateArrayBuffer (clause 25.1.3.1) once the lengths and the prototype are
 * known. The bytes are work once they are had: a length that cannot be had costs nothing. */
GLECMA_KernelStatus glecma_kernel_arraybuffer_allocate(GLECMA_KernelCall * call) {
  uint64_t length = 0, max = 0;
  if (!whole(operand(call, 0), &length) || !maximum(operand(call, 1), &max) || length > max) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_BlockAnswer answer = GLECMA_BLOCK_DONE;
  const GLECMA_Result r = glecma_array_buffer_create(call->agent,
      glecma_value_is_object(operand(call, 2)) ? call->args[2] : GLECMA_NO_HANDLE, length, max, &call->result, &answer,
      NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  if (answer != GLECMA_BLOCK_DONE) {
    return not_had(call, answer);
  }
  return glecma_kernel_work(call, length) ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_UNWIND;
}

/* arraybuffer_resize(buffer, length): the step of clause 25.1.6.6 that changes the length, which the unit checked against
 * the maximum. */
GLECMA_KernelStatus glecma_kernel_arraybuffer_resize(GLECMA_KernelCall * call) {
  uint64_t length = 0;
  const GLECMA_Witness was = glecma_witness_of_block(glecma_buffer_block(call->agent, operand(call, 0)),
      GLECMA_LENGTH_UNORDERED);
  if (was.out_of_bounds || !whole(operand(call, 1), &length)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_KernelStatus handle = done(call, GLECMA_UNDEFINED);
  if (handle != GLECMA_KSTATUS_DONE) {
    return handle;
  }
  GLECMA_WorkPoll poll = {buffer_work, call, false};
  const GLECMA_BlockAnswer answer = glecma_buffer_resize(call->agent, call->args[0], length, &poll, NULL);
  if (answer != GLECMA_BLOCK_DONE) {
    return not_had(call, answer);
  }
  const uint64_t changed = length > was.length ? length - was.length : was.length - length;
  return glecma_kernel_work(call, changed) ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_UNWIND;
}

/* A new engine block with what fits of the buffer's bytes, for a buffer over a host's storage, which stays the host's. */
static GLECMA_BlockAnswer copy_out(GLECMA_KernelCall * call, uint64_t length, uint64_t max, GLECMA_DataBlock ** out) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_DataBlock * fresh = NULL;
  const GLECMA_BlockAnswer answer = glecma_block_new(agent, length, max, &fresh, NULL);
  if (answer != GLECMA_BLOCK_DONE) {
    return answer;
  }
  GLECMA_WorkPoll poll = {buffer_work, call, false};
  const GLECMA_Witness to = glecma_witness_of_block(fresh, GLECMA_LENGTH_UNORDERED);
  for (size_t at = 0; at < to.length; at += GLECMA_KERNEL_POLL_INTERVAL) {
    const GLECMA_Witness from = glecma_witness_of_block(glecma_buffer_block(agent, operand(call, 0)),
        GLECMA_LENGTH_UNORDERED);
    if (at >= from.length) {
      break; // the rest is zero, and so is all of it if a host took the storage back meanwhile
    }
    const size_t room = (from.length < to.length ? from.length : to.length) - at;
    const size_t bytes = room < GLECMA_KERNEL_POLL_INTERVAL ? room : GLECMA_KERNEL_POLL_INTERVAL;
    glecma_raw_copy(agent, &to, at, &from, at, bytes, 1, GLECMA_COPY_MOVE);
    if (!poll.work(poll.context, bytes)) {
      glecma_block_let_go(fresh);
      return GLECMA_BLOCK_STOPPED;
    }
  }
  *out = fresh;
  return GLECMA_BLOCK_DONE;
}

/* arraybuffer_transfer(buffer, length, max, proto): ArrayBufferCopyAndDetach (clause 25.1.3.3) from the comparison of the
 * detach key. An engine block moves to the new object, resized if the length is another; a host's is copied. Whatever
 * refuses does so while the source still has its block as it was. */
GLECMA_KernelStatus glecma_kernel_arraybuffer_transfer(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  uint64_t length = 0, max = 0;
  GLECMA_DataBlock * block = glecma_buffer_block(agent, operand(call, 0));
  if (block == NULL || !whole(operand(call, 1), &length) || !maximum(operand(call, 2), &max) || length > max) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (glecma_block_detach_key(block) != NULL) {
    return throw_code(call, GLECMA_ERROR_CODE_BUFFER_DETACH_KEY);
  }
  const GLECMA_Result r = glecma_array_buffer_of_block(agent,
      glecma_value_is_object(operand(call, 3)) ? call->args[3] : GLECMA_NO_HANDLE, NULL, max, &call->result, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  const bool hosts = block->ops != NULL; // the copy of a host's may poll, and a host's handler may free it
  GLECMA_DataBlock * moved = NULL;
  GLECMA_BlockAnswer answer = GLECMA_BLOCK_DONE;
  uint64_t zeroed = 0;
  if (hosts) {
    answer = copy_out(call, length, max, &moved);
  } else if (length != glecma_block_length(block, GLECMA_LENGTH_UNORDERED)) {
    const uint64_t was = glecma_block_length(block, GLECMA_LENGTH_UNORDERED);
    zeroed = length > was ? length - was : was - length;
    GLECMA_WorkPoll poll = {buffer_work, call, false};
    answer = glecma_block_resize(agent, block, length, max, &poll, &moved, NULL);
  }
  if (answer != GLECMA_BLOCK_DONE) {
    return not_had(call, answer);
  }
  GLECMA_DataBlock * left = glecma_buffer_move_out(agent, operand(call, 0));
  if (moved == NULL) {
    moved = left; // the block itself, as it is or resized in place
  } else {
    zeroed = 0; // the copy has reported its bytes
    glecma_block_let_go(left);
    if (!hosts) {
      glecma_block_release(block); // the reference the resize gave
    }
  }
  glecma_buffer_put_block(agent, result_of(call), moved);
  return glecma_kernel_work(call, zeroed) ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_UNWIND;
}

/* ---- Copying ----------------------------------------------------------------------------------------------------- */

/* The widest element, up to eight bytes, that both positions and the count are multiples of. */
static size_t common_element(uint64_t a, uint64_t b, uint64_t c) {
  const uint64_t bits = a | b | c | 8u;
  return (size_t)(bits & (~bits + 1u));
}

/* arraybuffer_copy(to, toByte, from, fromByte, bytes, mode): bytes from one buffer to another or within one; `mode` is a
 * GLECMA_CopyMode. A buffer that a poll left without the range ends the copy there. */
GLECMA_KernelStatus glecma_kernel_arraybuffer_copy(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  uint64_t d = 0, s = 0, bytes = 0, mode = 0;
  if (!whole(operand(call, 1), &d) || !whole(operand(call, 3), &s) || !whole(operand(call, 4), &bytes) ||
      !whole(operand(call, 5), &mode) || mode > GLECMA_COPY_FORWARD) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_KernelStatus handle = done(call, GLECMA_UNDEFINED);
  if (handle != GLECMA_KSTATUS_DONE) {
    return handle;
  }
  const bool same = operand(call, 0) == operand(call, 2);
  const bool down = mode == GLECMA_COPY_MOVE && same && d > s; // the parts go from the last to the first
  const size_t element = mode == GLECMA_COPY_FORWARD && same ? 1u : common_element(d, s, bytes);
  for (uint64_t copied = 0;;) {
    const GLECMA_Witness to = glecma_witness_of_block(glecma_buffer_block(agent, operand(call, 0)), GLECMA_LENGTH_UNORDERED);
    const GLECMA_Witness from = glecma_witness_of_block(glecma_buffer_block(agent, operand(call, 2)), GLECMA_LENGTH_UNORDERED);
    if (to.out_of_bounds || from.out_of_bounds || bytes > to.length || d > to.length - bytes || bytes > from.length ||
        s > from.length - bytes) {
      return copied == 0 ? GLECMA_KSTATUS_NOT_APPLICABLE : GLECMA_KSTATUS_DONE;
    }
    if (copied == bytes) {
      return GLECMA_KSTATUS_DONE;
    }
    const uint64_t rest = bytes - copied;
    const size_t part = (size_t)(rest < GLECMA_KERNEL_POLL_INTERVAL ? rest : GLECMA_KERNEL_POLL_INTERVAL);
    const uint64_t at = down ? rest - part : copied;
    glecma_raw_copy(agent, &to, (size_t)(d + at), &from, (size_t)(s + at), part, element, (GLECMA_CopyMode)mode);
    copied += part;
    if (!glecma_kernel_work(call, part)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
}

/* ---- Typed arrays (clause 23.2) ------------------------------------------------------------------------------- */

/* typedarray_is_big(value): whether the elements of a typed array are BigInts; undefined for any other value. */
GLECMA_KernelStatus glecma_kernel_typedarray_is_big(GLECMA_KernelCall * call) {
  const GLECMA_ElementKind kind = glecma_typed_array_kind(call->agent, operand(call, 0));
  return done(call, kind == GLECMA_KIND_COUNT ? GLECMA_UNDEFINED : glecma_value_from_bool(glecma_kind_is_big(kind)));
}

/* typedarray_set(view, index, value): TypedArraySetElement (clause 10.4.5.17) of a Number or a BigInt, as the view's
 * elements are. An index that is not valid now is passed over: the conversion, which is before this, may have run
 * script. */
GLECMA_KernelStatus glecma_kernel_typedarray_set(GLECMA_KernelCall * call) {
  const GLECMA_ElementKind kind = glecma_typed_array_kind(call->agent, operand(call, 0));
  const GLECMA_Value v = operand(call, 2);
  if (kind == GLECMA_KIND_COUNT ||
      !(glecma_kind_is_big(kind) ? glecma_value_is_bigint(v) : glecma_value_is_number(v))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_KernelStatus status = done(call, GLECMA_UNDEFINED);
  uint64_t index;
  if (status == GLECMA_KSTATUS_DONE && whole(operand(call, 1), &index)) {
    glecma_typed_array_set(call->agent, operand(call, 0), index, v);
  }
  return status;
}
