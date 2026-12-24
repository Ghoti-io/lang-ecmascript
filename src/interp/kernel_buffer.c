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
#include "realm/realm.h"
#include "string/str.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/options.h>

#include <string.h>

static bool buffer_work(void * context, uint64_t units) {
  return glecma_kernel_work(context, units);
}

static GLECMA_Value word_of(const GLECMA_KernelCall * call, GLECMA_Handle handle) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, handle, &v);
  return v;
}

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  return i < call->argc ? word_of(call, call->args[i]) : GLECMA_UNDEFINED;
}

/* Whether an operand is an ArrayBuffer or a SharedArrayBuffer. */
static bool is_buffer(const GLECMA_KernelCall * call, uint32_t i) {
  const GLECMA_Value v = operand(call, i);
  return glecma_value_is_array_buffer(call->agent, v) || glecma_value_is_shared_buffer(call->agent, v);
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

/* What a block's answer other than DONE comes to: a RangeError, a refusal of a small allocation, or the run's end. */
static GLECMA_KernelStatus not_had(GLECMA_KernelCall * call, GLECMA_BlockAnswer answer) {
  switch (answer) {
    case GLECMA_BLOCK_STOPPED: return GLECMA_KSTATUS_UNWIND;
    case GLECMA_BLOCK_OOM: return refused(call, GLECMA_ERR_OOM);
    case GLECMA_BLOCK_LIMIT: return refused(call, GLECMA_ERR_LIMIT);
    default: return glecma_kernel_throw(call, (uint32_t)glecma_block_error_code(answer), NULL);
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
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  const GLECMA_Witness w = glecma_witness_of_block(glecma_buffer_block(call->agent, v), GLECMA_LENGTH_SEQ_CST);
  return done(call, glecma_number((double)w.length));
}

GLECMA_KernelStatus glecma_kernel_arraybuffer_get_max_byte_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_array_buffer(call->agent, v)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  const GLECMA_Witness w = glecma_witness_of_block(glecma_buffer_block(call->agent, v), GLECMA_LENGTH_SEQ_CST);
  const uint64_t max = glecma_buffer_max_length(call->agent, v);
  return done(call, glecma_number(w.out_of_bounds ? 0.0 : (double)(max == GLECMA_BLOCK_FIXED ? w.length : max)));
}

GLECMA_KernelStatus glecma_kernel_arraybuffer_get_resizable(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_array_buffer(call->agent, v)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  return done(call, glecma_value_from_bool(glecma_buffer_max_length(call->agent, v) != GLECMA_BLOCK_FIXED));
}

GLECMA_KernelStatus glecma_kernel_arraybuffer_get_detached(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_array_buffer(call->agent, v)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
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

/* arraybuffer_max_length(value): the maximum of a resizable ArrayBuffer, detached or not; undefined for any other value. */
GLECMA_KernelStatus glecma_kernel_arraybuffer_max_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  const uint64_t max =
      glecma_value_is_array_buffer(call->agent, v) ? glecma_buffer_max_length(call->agent, v) : GLECMA_BLOCK_FIXED;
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

/* ---- SharedArrayBuffer (clause 25.2) --------------------------------------------------------------------------- */

/* sharedarraybuffer_permitted(): undefined, or a TypeError when the host did not grant the context shared memory. */
GLECMA_KernelStatus glecma_kernel_sharedarraybuffer_permitted(GLECMA_KernelCall * call) {
  if ((grcore_context_capabilities(call->agent->context) & GRCORE_CAPABILITY_SHARED_MEMORY) == 0) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_SHARED_MEMORY, NULL);
  }
  return done(call, GLECMA_UNDEFINED);
}

GLECMA_KernelStatus glecma_kernel_sharedarraybuffer_get_byte_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_shared_buffer(call->agent, v)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  return done(call, glecma_number((double)glecma_block_length(glecma_buffer_block(call->agent, v), GLECMA_LENGTH_SEQ_CST)));
}

GLECMA_KernelStatus glecma_kernel_sharedarraybuffer_get_growable(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_shared_buffer(call->agent, v)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  return done(call, glecma_value_from_bool(glecma_buffer_max_length(call->agent, v) != GLECMA_BLOCK_FIXED));
}

GLECMA_KernelStatus glecma_kernel_sharedarraybuffer_get_max_byte_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_shared_buffer(call->agent, v)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  const uint64_t max = glecma_buffer_max_length(call->agent, v);
  return done(call,
      glecma_number((double)(max != GLECMA_BLOCK_FIXED
              ? max
              : glecma_block_length(glecma_buffer_block(call->agent, v), GLECMA_LENGTH_UNORDERED))));
}

/* sharedarraybuffer_allocate(length, max, proto): AllocateSharedArrayBuffer (clause 25.2.2.1), as arraybuffer_allocate. */
GLECMA_KernelStatus glecma_kernel_sharedarraybuffer_allocate(GLECMA_KernelCall * call) {
  uint64_t length = 0, max = 0;
  if (!whole(operand(call, 0), &length) || !maximum(operand(call, 1), &max) || length > max) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_BlockAnswer answer = GLECMA_BLOCK_DONE;
  const GLECMA_Result r = glecma_shared_buffer_create(call->agent,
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

/* sharedarraybuffer_grow(buffer, length): SharedArrayBuffer.prototype.grow (clause 25.2.5.3) from HostGrowSharedArrayBuffer
 * on. The region puts racing grows in an order, so the length may have passed this one by the time it is asked. */
GLECMA_KernelStatus glecma_kernel_sharedarraybuffer_grow(GLECMA_KernelCall * call) {
  uint64_t length = 0;
  const GLECMA_Value v = operand(call, 0);
  const uint64_t max = glecma_buffer_max_length(call->agent, v);
  if (!glecma_value_is_shared_buffer(call->agent, v) || max == GLECMA_BLOCK_FIXED || !whole(operand(call, 1), &length)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (length > max) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_BUFFER_PAST_MAXIMUM, NULL);
  }
  const GLECMA_KernelStatus handle = done(call, GLECMA_UNDEFINED);
  if (handle != GLECMA_KSTATUS_DONE) {
    return handle;
  }
  GLECMA_DataBlock * block = glecma_buffer_block(call->agent, operand(call, 0));
  const uint64_t was = glecma_block_length(block, GLECMA_LENGTH_SEQ_CST);
  const GLECMA_BlockAnswer answer =
      length < was ? GLECMA_BLOCK_REFUSED : glecma_block_grow(call->agent, block, length, NULL);
  if (answer == GLECMA_BLOCK_REFUSED && length < glecma_block_length(block, GLECMA_LENGTH_SEQ_CST)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_SHARED_BUFFER_SHRINK, NULL);
  }
  if (answer != GLECMA_BLOCK_DONE) {
    return not_had(call, answer);
  }
  return glecma_kernel_work(call, length - was) ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_UNWIND;
}

/* buffer_length(value) and buffer_max_length(value): of a buffer of either type, for a view that is made over it. The length is
 * -1 for a detached one and undefined for any other value; the maximum is undefined for a fixed length as well. */
GLECMA_KernelStatus glecma_kernel_buffer_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!is_buffer(call, 0)) {
    return done(call, GLECMA_UNDEFINED);
  }
  const GLECMA_Witness w = glecma_witness_of_block(glecma_buffer_block(call->agent, v), GLECMA_LENGTH_SEQ_CST);
  return done(call, w.out_of_bounds ? glecma_number_from_int32(-1) : glecma_number((double)w.length));
}

GLECMA_KernelStatus glecma_kernel_buffer_max_length(GLECMA_KernelCall * call) {
  const uint64_t max = glecma_buffer_max_length(call->agent, operand(call, 0));
  return done(call, max == GLECMA_BLOCK_FIXED ? GLECMA_UNDEFINED : glecma_number((double)max));
}

/* buffer_same(a, b): whether two buffers have the same data block. Two SharedArrayBuffer objects may: one of them came back
 * from another agent. */
GLECMA_KernelStatus glecma_kernel_buffer_same(GLECMA_KernelCall * call) {
  const GLECMA_DataBlock * a = glecma_buffer_block(call->agent, operand(call, 0));
  return done(call, glecma_value_from_bool(a != NULL && a == glecma_buffer_block(call->agent, operand(call, 1))));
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
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_BUFFER_DETACH_KEY, NULL);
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

/* The buffer an operand is, or is a view of. */
static GLECMA_Value buffer_operand(const GLECMA_KernelCall * call, uint32_t i) {
  const GLECMA_Value v = operand(call, i);
  const GLECMA_Value viewed = glecma_view_buffer(call->agent, v);
  return glecma_value_is_undefined(viewed) ? v : viewed;
}

/* Copies `bytes` bytes from position `s` of the buffer of operand 2 to position `d` of that of operand 0, in parts. The
 * call's result is made already. A buffer that a poll left without the range ends the copy there. */
static GLECMA_KernelStatus copy_bytes(GLECMA_KernelCall * call, uint64_t d, uint64_t s, uint64_t bytes, GLECMA_CopyMode mode) {
  GLECMA_Agent * agent = call->agent;
  for (uint64_t copied = 0;;) {
    const GLECMA_Witness to =
        glecma_witness_of_block(glecma_buffer_block(agent, buffer_operand(call, 0)), GLECMA_LENGTH_UNORDERED);
    const GLECMA_Witness from =
        glecma_witness_of_block(glecma_buffer_block(agent, buffer_operand(call, 2)), GLECMA_LENGTH_UNORDERED);
    if (to.out_of_bounds || from.out_of_bounds || bytes > to.length || d > to.length - bytes || bytes > from.length ||
        s > from.length - bytes) {
      return copied == 0 ? GLECMA_KSTATUS_NOT_APPLICABLE : GLECMA_KSTATUS_DONE;
    }
    if (copied == bytes) {
      return GLECMA_KSTATUS_DONE;
    }
    const bool down = mode == GLECMA_COPY_MOVE && d > s && glecma_witness_same(&to, &from); // the last part first
    // Forward within one buffer too: the distance is a multiple of the element, so whole elements in ascending order give
    // the bytes that single ones do, and no other agent sees part of one.
    const size_t element = common_element(d, s, bytes);
    const uint64_t rest = bytes - copied;
    const size_t part = (size_t)(rest < GLECMA_KERNEL_POLL_INTERVAL ? rest : GLECMA_KERNEL_POLL_INTERVAL);
    const uint64_t at = down ? rest - part : copied;
    glecma_raw_copy(agent, &to, (size_t)(d + at), &from, (size_t)(s + at), part, element, mode);
    copied += part;
    if (!glecma_kernel_work(call, part)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
}

/* arraybuffer_copy(to, toByte, from, fromByte, bytes, mode): bytes from one buffer to another or within one; `mode` is a
 * GLECMA_CopyMode. */
GLECMA_KernelStatus glecma_kernel_arraybuffer_copy(GLECMA_KernelCall * call) {
  uint64_t d = 0, s = 0, bytes = 0, mode = 0;
  if (!whole(operand(call, 1), &d) || !whole(operand(call, 3), &s) || !whole(operand(call, 4), &bytes) ||
      !whole(operand(call, 5), &mode) || mode > GLECMA_COPY_FORWARD) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_KernelStatus handle = done(call, GLECMA_UNDEFINED);
  return handle != GLECMA_KSTATUS_DONE ? handle : copy_bytes(call, d, s, bytes, (GLECMA_CopyMode)mode);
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

/* The five getters (clauses 23.2.3.2 to 23.2.3.4, 23.2.3.21 and 23.2.3.38). Out of bounds is 0, and no error. */
GLECMA_KernelStatus glecma_kernel_typedarray_get_buffer(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  return glecma_value_is_typed_array(call->agent, v) ? done(call, glecma_view_buffer(call->agent, v))
                                                     : glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
}

GLECMA_KernelStatus glecma_kernel_typedarray_get_byte_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_typed_array(call->agent, v)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  const GLECMA_Witness w = glecma_witness_of_view(call->agent, v, GLECMA_LENGTH_SEQ_CST);
  return done(call, glecma_number((double)w.length * w.width));
}

GLECMA_KernelStatus glecma_kernel_typedarray_get_byte_offset(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_typed_array(call->agent, v)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  const GLECMA_Witness w = glecma_witness_of_view(call->agent, v, GLECMA_LENGTH_SEQ_CST);
  return done(call, glecma_number(w.out_of_bounds ? 0.0 : (double)w.start));
}

GLECMA_KernelStatus glecma_kernel_typedarray_get_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  return glecma_value_is_typed_array(call->agent, v)
      ? done(call, glecma_number((double)glecma_witness_of_view(call->agent, v, GLECMA_LENGTH_SEQ_CST).length))
      : glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
}

GLECMA_KernelStatus glecma_kernel_typedarray_get_to_string_tag(GLECMA_KernelCall * call) {
  static const char * const names[GLECMA_KIND_COUNT] = {
#define GLECMA_ELEMENT_KIND(id, name, constructor, bytes, big) name,
#include "buffer/kinds.def"
#undef GLECMA_ELEMENT_KIND
  };
  const GLECMA_ElementKind kind = glecma_typed_array_kind(call->agent, operand(call, 0));
  if (kind == GLECMA_KIND_COUNT) {
    return done(call, GLECMA_UNDEFINED);
  }
  const GLECMA_Result r = glecma_string_from_latin1(call->agent, (const uint8_t *)names[kind], strlen(names[kind]),
      &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* An element type as a routine names it. */
static bool kind_operand(const GLECMA_KernelCall * call, uint32_t i, GLECMA_ElementKind * out) {
  uint64_t kind;
  if (!whole(operand(call, i), &kind) || kind >= GLECMA_KIND_COUNT) {
    return false;
  }
  *out = (GLECMA_ElementKind)kind;
  return true;
}

/* typedarray_width(kind): the bytes of an element. */
GLECMA_KernelStatus glecma_kernel_typedarray_width(GLECMA_KernelCall * call) {
  GLECMA_ElementKind kind;
  return kind_operand(call, 0, &kind) ? done(call, glecma_number_from_int32(glecma_kind_width(kind)))
                                      : GLECMA_KSTATUS_NOT_APPLICABLE;
}

/* typedarray_intrinsic(kind, prototype): the running realm's constructor of the element type, or its prototype. */
GLECMA_KernelStatus glecma_kernel_typedarray_intrinsic(GLECMA_KernelCall * call) {
  GLECMA_ElementKind kind;
  if (!kind_operand(call, 0, &kind)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  bool populated = false;
  GLECMA_Result r = glecma_realm_current(call->agent, &realm, NULL);
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(call->agent, realm,
        operand(call, 1) == GLECMA_TRUE ? glecma_kind_prototype(kind) : glecma_kind_constructor(kind), &call->result,
        &populated, NULL);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* typedarray_kind(value): the element type of a typed array; undefined for any other value. */
GLECMA_KernelStatus glecma_kernel_typedarray_kind(GLECMA_KernelCall * call) {
  const GLECMA_ElementKind kind = glecma_typed_array_kind(call->agent, operand(call, 0));
  return done(call, kind == GLECMA_KIND_COUNT ? GLECMA_UNDEFINED : glecma_number_from_int32((int32_t)kind));
}

/* typedarray_offset(view) and typedarray_tracks(view): the byte the view was made to start at, in bounds or not, and whether
 * its length follows the buffer's. */
GLECMA_KernelStatus glecma_kernel_typedarray_offset(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  return glecma_value_is_typed_array(call->agent, v) ? done(call, glecma_number((double)glecma_view_byte_offset(call->agent, v)))
                                                     : GLECMA_KSTATUS_NOT_APPLICABLE;
}

GLECMA_KernelStatus glecma_kernel_typedarray_tracks(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  return glecma_value_is_typed_array(call->agent, v) ? done(call, glecma_value_from_bool(glecma_view_tracks(call->agent, v)))
                                                     : GLECMA_KSTATUS_NOT_APPLICABLE;
}

/* typedarray_create(kind, buffer, byteOffset, length, proto): the view, of a buffer and a range the unit has checked.
 * `length` undefined: it follows the buffer's. */
GLECMA_KernelStatus glecma_kernel_typedarray_create(GLECMA_KernelCall * call) {
  GLECMA_ElementKind kind;
  uint64_t offset = 0, length = GLECMA_VIEW_TRACKS;
  if (!kind_operand(call, 0, &kind) || !is_buffer(call, 1) ||
      !whole(operand(call, 2), &offset) || offset % glecma_kind_width(kind) != 0 ||
      (!glecma_value_is_undefined(operand(call, 3)) && !whole(operand(call, 3), &length)) ||
      !glecma_value_is_object(operand(call, 4))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_Result r =
      glecma_typed_array_create(call->agent, call->args[4], kind, call->args[1], offset, length, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* typedarray_length(value): the length now; -1 for a typed array out of bounds; undefined for any other value. What the
 * units validate with (clause 23.2.4.4). */
GLECMA_KernelStatus glecma_kernel_typedarray_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_typed_array(call->agent, v)) {
    return done(call, GLECMA_UNDEFINED);
  }
  const GLECMA_Witness w = glecma_witness_of_view(call->agent, v, GLECMA_LENGTH_SEQ_CST);
  return done(call, w.out_of_bounds ? glecma_number_from_int32(-1) : glecma_number((double)w.length));
}

/* buffer_species(value): the constructor that SpeciesConstructor (clause 7.3.22) answers for a typed array or an
 * ArrayBuffer, when nothing it reads has changed: the cell stands, the object's prototype is the running realm's own of its
 * type, and the object has no property of its own that could be a `constructor`. Undefined otherwise, for the unit to read
 * them. */
GLECMA_KernelStatus glecma_kernel_buffer_species(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_ElementKind kind = glecma_typed_array_kind(agent, operand(call, 0));
  if ((kind == GLECMA_KIND_COUNT && !glecma_value_is_array_buffer(agent, operand(call, 0))) || agent->slow_paths_only ||
      glecma_object_own_key_count(operand(call, 0)) != 0) {
    return done(call, GLECMA_UNDEFINED);
  }
  GLECMA_Handle realm = GLECMA_NO_HANDLE, cell = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE, constructor = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_realm_current(agent, &realm, NULL);
  if (r == GLECMA_OK) {
    r = glecma_realm_typedarray_species_cell(agent, realm, &cell, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm,
        kind == GLECMA_KIND_COUNT ? GLECMA_INTRINSIC_ARRAY_BUFFER_PROTOTYPE : glecma_kind_prototype(kind), &proto, NULL, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm,
        kind == GLECMA_KIND_COUNT ? GLECMA_INTRINSIC_ARRAY_BUFFER : glecma_kind_constructor(kind), &constructor, NULL, NULL);
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  const bool intact = glecma_cell_value_valid(agent, word_of(call, cell)) &&
      glecma_object_prototype_word(operand(call, 0)) == word_of(call, proto);
  return done(call, intact ? word_of(call, constructor) : GLECMA_UNDEFINED);
}

/* ---- Elements from one typed array to another ----------------------------------------------------------------- */

/* A conversion in progress: `count` elements from element `s` of operand 2 to element `d` of operand 0. */
typedef struct {
  GLECMA_KernelCall * call;
  GLECMA_ElementKind to_kind, from_kind;
  uint64_t d, s, count;
} Conversion;

/* One look at both views; false when a poll left either without its range. */
static bool conversion_look(const Conversion * c, GLECMA_Witness * to, GLECMA_Witness * from) {
  *to = glecma_witness_of_view(c->call->agent, operand(c->call, 0), GLECMA_LENGTH_UNORDERED);
  *from = glecma_witness_of_view(c->call->agent, operand(c->call, 2), GLECMA_LENGTH_UNORDERED);
  return c->count <= to->length && c->d <= to->length - c->count && c->count <= from->length &&
      c->s <= from->length - c->count;
}

static uint64_t converted_load(const Conversion * c, const GLECMA_Witness * from, uint64_t i) {
  const uint64_t bits =
      glecma_raw_load(c->call->agent, from, from->start + (size_t)(c->s + i) * from->width, from->width);
  // The two BigInt types have the same bits; any other pair goes by way of the Number.
  return glecma_kind_is_big(c->to_kind) ? bits
                                        : glecma_value_to_raw(c->to_kind, glecma_raw_to_number(c->from_kind, bits));
}

static void converted_store(const Conversion * c, const GLECMA_Witness * to, uint64_t i, uint64_t bits) {
  glecma_raw_store(c->call->agent, to, to->start + (size_t)(c->d + i) * to->width, to->width, bits);
}

/* Converts elements `low` to `high`, from the last to the first with `down`. False when the run is ending; a range that is
 * gone ends the conversion, with `*gone`. */
static bool conversion_run(const Conversion * c, uint64_t low, uint64_t high, bool down, bool * gone) {
  while (low < high && !*gone) {
    GLECMA_Witness to, from;
    if (!conversion_look(c, &to, &from)) {
      *gone = true;
      return true;
    }
    const uint64_t part = high - low < GLECMA_KERNEL_POLL_INTERVAL ? high - low : GLECMA_KERNEL_POLL_INTERVAL;
    for (uint64_t k = 0; k < part; k++) {
      const uint64_t i = down ? high - 1u - k : low + k;
      converted_store(c, &to, i, converted_load(c, &from, i));
    }
    if (down) {
      high -= part;
    } else {
      low += part;
    }
    if (!glecma_kernel_work(c->call, part)) {
      return false;
    }
  }
  return true;
}

/*
 * As if through a copy of the source, in place, for two ranges of one buffer whose elements may differ in width. Let g(i) be
 * where element i of the target starts less where element i of the source does. Going up is right at i when the target's
 * element ends no later than the source's next one starts, g(i + 1) <= 0; going down, when it starts no earlier than the
 * source's own, g(i) >= 0. g is linear, so each holds on one side of a point.
 *
 * Wider targets: going up is right below the point and down above it, with at most one element between them for which
 * neither is. That one is read first and written last; the upper side goes first, for it writes past every source below.
 * Narrower targets: down below the point, then up above it, which writes over sources below. Equal widths: g is constant.
 */
static bool conversion_in_place(const Conversion * c, int64_t g0, int64_t slope, bool * gone) {
  if (slope == 0) {
    return conversion_run(c, 0, c->count, g0 >= 0, gone);
  }
  const uint64_t step = (uint64_t)(slope > 0 ? slope : -slope);
  if (slope < 0) {
    // g(i) >= 0 for i up to g0 / step.
    const uint64_t below = g0 < 0 ? 0u : (uint64_t)g0 / step + 1u;
    const uint64_t point = below < c->count ? below : c->count;
    return conversion_run(c, 0, point, true, gone) && conversion_run(c, point, c->count, false, gone);
  }
  if (g0 >= 0) {
    return conversion_run(c, 0, c->count, true, gone);
  }
  const uint64_t up = (uint64_t)-g0 / step;                                 // g(i + 1) <= 0 for i below this
  const uint64_t down = ((uint64_t)-g0 + step - 1u) / step;                 // g(i) >= 0 from here on
  const uint64_t low = up < c->count ? up : c->count, high = down < c->count ? down : c->count;
  uint64_t held = 0;
  if (low < high) {
    GLECMA_Witness to, from;
    if (!conversion_look(c, &to, &from)) {
      *gone = true;
      return true;
    }
    held = converted_load(c, &from, low);
  }
  if (!conversion_run(c, high, c->count, true, gone) || !conversion_run(c, 0, low, false, gone)) {
    return false;
  }
  if (low < high && !*gone) {
    GLECMA_Witness to, from;
    if (conversion_look(c, &to, &from)) {
      converted_store(c, &to, low, held);
    }
  }
  return true;
}

/* typedarray_convert(target, targetIndex, source, sourceIndex, count, mode): elements of one content type, each converted to
 * the target's type; of one type, the bytes. MOVE is as if through a copy of the source, FORWARD in ascending order with
 * each read seeing the writes before it. */
GLECMA_KernelStatus glecma_kernel_typedarray_convert(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  Conversion c = {call, glecma_typed_array_kind(agent, operand(call, 0)), glecma_typed_array_kind(agent, operand(call, 2)), 0, 0, 0};
  uint64_t mode = 0;
  GLECMA_Witness to, from;
  if (c.to_kind == GLECMA_KIND_COUNT || c.from_kind == GLECMA_KIND_COUNT ||
      glecma_kind_is_big(c.to_kind) != glecma_kind_is_big(c.from_kind) || !whole(operand(call, 1), &c.d) ||
      !whole(operand(call, 3), &c.s) || !whole(operand(call, 4), &c.count) || !whole(operand(call, 5), &mode) ||
      mode > GLECMA_COPY_FORWARD || !conversion_look(&c, &to, &from)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_KernelStatus handle = done(call, GLECMA_UNDEFINED);
  if (handle != GLECMA_KSTATUS_DONE || c.count == 0) {
    return handle;
  }
  const uint64_t d = to.start + c.d * to.width, s = from.start + c.s * from.width;
  if (c.to_kind == c.from_kind) {
    return copy_bytes(call, d, s, c.count * to.width, (GLECMA_CopyMode)mode);
  }
  bool gone = false;
  const bool finished = mode == GLECMA_COPY_MOVE && glecma_witness_same(&to, &from)
      ? conversion_in_place(&c, (int64_t)d - (int64_t)s, (int64_t)to.width - (int64_t)from.width, &gone)
      : conversion_run(&c, 0, c.count, false, &gone);
  return finished ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_UNWIND;
}

/* ---- DataView (clause 25.3) -------------------------------------------------------------------------------------- */

/* dataview_length(value): the bytes of a DataView, -1 for one out of bounds, undefined for any other value. */
GLECMA_KernelStatus glecma_kernel_dataview_length(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_data_view(call->agent, v)) {
    return done(call, GLECMA_UNDEFINED);
  }
  const GLECMA_Witness w = glecma_witness_of_view(call->agent, v, GLECMA_LENGTH_UNORDERED);
  return done(call, w.out_of_bounds ? glecma_number_from_int32(-1) : glecma_number((double)w.length));
}

/* dataview_create(buffer, offset, length, prototype): `length` in bytes, or undefined to follow the buffer's. */
GLECMA_KernelStatus glecma_kernel_dataview_create(GLECMA_KernelCall * call) {
  uint64_t offset = 0, length = GLECMA_VIEW_TRACKS;
  if (!is_buffer(call, 0) || !whole(operand(call, 1), &offset) ||
      (!glecma_value_is_undefined(operand(call, 2)) && !whole(operand(call, 2), &length)) ||
      !glecma_value_is_object(operand(call, 3))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_Result r = glecma_data_view_create(call->agent, call->args[3], call->args[0], offset, length, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* The getters: unlike a typed array's, the last two throw for a view out of bounds. */
GLECMA_KernelStatus glecma_kernel_dataview_get_buffer(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  return glecma_value_is_data_view(call->agent, v) ? done(call, glecma_view_buffer(call->agent, v))
                                                   : glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
}

static GLECMA_KernelStatus dataview_extent(GLECMA_KernelCall * call, bool offset) {
  const GLECMA_Value v = operand(call, 0);
  if (!glecma_value_is_data_view(call->agent, v)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  const GLECMA_Witness w = glecma_witness_of_view(call->agent, v, GLECMA_LENGTH_SEQ_CST);
  return w.out_of_bounds ? glecma_kernel_throw(call, GLECMA_ERROR_CODE_VIEW_OUT_OF_BOUNDS, NULL)
                         : done(call, glecma_number(offset ? (double)w.start : (double)w.length));
}

GLECMA_KernelStatus glecma_kernel_dataview_get_byte_length(GLECMA_KernelCall * call) {
  return dataview_extent(call, false);
}

GLECMA_KernelStatus glecma_kernel_dataview_get_byte_offset(GLECMA_KernelCall * call) {
  return dataview_extent(call, true);
}

/* What both accessors are given: the view, the index, the order at `at`, the type after it. False when anything has still to
 * be converted, or the element is not in the view. */
static bool dataview_place(const GLECMA_KernelCall * call, uint32_t at, GLECMA_ElementKind * kind, GLECMA_Witness * w,
    size_t * position, bool * swap) {
  uint64_t index = 0;
  const GLECMA_Value order = operand(call, at);
  const bool little = order == GLECMA_TRUE;
  if (!kind_operand(call, at + 1u, kind) || !glecma_value_is_data_view(call->agent, operand(call, 0)) ||
      !whole(operand(call, 1), &index) || !(little || order == GLECMA_FALSE || glecma_value_is_undefined(order))) {
    return false;
  }
  *w = glecma_witness_of_view(call->agent, operand(call, 0), GLECMA_LENGTH_UNORDERED);
  const size_t width = glecma_kind_width(*kind);
  if (w->out_of_bounds || width > w->length || index > w->length - width) {
    return false;
  }
  *position = w->start + (size_t)index;
  *swap = little != glecma_host_is_little();
  return true;
}

/* dataview_get(view, index, little, kind) */
GLECMA_KernelStatus glecma_kernel_dataview_get(GLECMA_KernelCall * call) {
  GLECMA_ElementKind kind;
  GLECMA_Witness w;
  size_t position = 0;
  bool swap = false;
  if (!dataview_place(call, 2, &kind, &w, &position, &swap)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint8_t width = glecma_kind_width(kind);
  const uint64_t bits = glecma_raw_load(call->agent, &w, position, width);
  const GLECMA_Result r = glecma_raw_to_value(call->agent, kind, swap ? glecma_raw_swapped(bits, width) : bits, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* dataview_set(view, index, value, little, kind): the value has been converted. */
GLECMA_KernelStatus glecma_kernel_dataview_set(GLECMA_KernelCall * call) {
  GLECMA_ElementKind kind;
  GLECMA_Witness w;
  size_t position = 0;
  bool swap = false;
  const GLECMA_Value value = operand(call, 2);
  if (!dataview_place(call, 3, &kind, &w, &position, &swap) ||
      !(glecma_kind_is_big(kind) ? glecma_value_is_bigint(value) : glecma_value_is_number(value))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint8_t width = glecma_kind_width(kind);
  const uint64_t bits = glecma_value_to_raw(kind, value);
  const GLECMA_KernelStatus handle = done(call, GLECMA_UNDEFINED); // before the store, which a refusal would repeat
  if (handle != GLECMA_KSTATUS_DONE) {
    return handle;
  }
  glecma_raw_store(call->agent, &w, position, width, swap ? glecma_raw_swapped(bits, width) : bits);
  return handle;
}
