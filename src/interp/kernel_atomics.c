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
 * The kernels of Atomics that wait for nothing (clause 25.4). Each acts at most once and answers what it read: all that can be
 * refused is had before the operation, so a call that is made again after a refusal has done nothing yet.
 */

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "buffer/convert.h"
#include "buffer/element.h"
#include "interp/kernel.h"
#include "object/view_object.h"
#include "value/value.h"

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
