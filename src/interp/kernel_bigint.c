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
 * The BigInt kernels (documentation/design.md, "Kernels" and "Incremental kernels"): the conversions of a Number, a
 * string and a radix, and the operators. All the arithmetic is `math`'s. An operand is read where it lies: a BigInt's
 * limbs are the arithmetic's own form, and no kernel allocates between finding them and the call that reads them.
 *
 * The linear operations are polled. Multiply, divide, remainder, power and the two text conversions are incremental:
 * a call does at most GLECMA_KERNEL_INCREMENT_BITS of work and one quantum of `math`, answers MORE with a progress
 * object (bigint/progress.h), and is called again by a loop of bytecode, whose back edge can pause. Their last operand
 * is that progress, or anything else to begin.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "bigint/progress.h"
#include "interp/convert.h"
#include "object/function.h"
#include "string/str.h"

#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/bigint.h>

#include <string.h>

_Static_assert(GLECMA_KERNEL_INCREMENT_BITS + GMATH_INT_QUANTUM_BITS == GLECMA_KERNEL_INCREMENT_BOUND,
    "the bound the design document states is the increment and one quantum of the arithmetic");

/* What a character or a limb read, written or moved costs, as `math` counts it. */
#define ELEMENT_BITS GMATH_LIMB_BITS
#define INCREMENT_ELEMENTS (GLECMA_KERNEL_INCREMENT_BITS / ELEMENT_BITS)

static uint64_t bit_cap(const GLECMA_Agent * agent) {
  uint64_t cap = agent->options[GLECMA_OPTION_BIGINT_BITS];
  return cap > GMATH_INT_BITS_MAX ? GMATH_INT_BITS_MAX : cap;
}

static GLECMA_KernelStatus refused(GLECMA_KernelCall * call, GLECMA_Result r) {
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

/* A result of `undefined`: the operands are no BigInt of the kind asked for, which the caller tells from a BigInt. */
static GLECMA_KernelStatus answer_undefined(GLECMA_KernelCall * call) {
  call->failure = glecma_handle_new(call->agent, GLECMA_UNDEFINED, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* The error of a code, raised; a refusal to raise it is the kernel's refusal. */
static GLECMA_KernelStatus raise(GLECMA_KernelCall * call, uint32_t code) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (glecma_outcome_prepare(call->agent, &o, NULL) == GLECMA_OK &&
      glecma_throw_code(call->agent, &o, code, NULL, NULL) == GLECMA_OK) {
    return GLECMA_KSTATUS_THREW;
  }
  return refused(call, GLECMA_ERR_OOM);
}

/* A failure of the arithmetic: past the cap is the RangeError, and anything else is a defect of this file. */
static GLECMA_KernelStatus arithmetic_failed(GLECMA_KernelCall * call, GMATH_Result m) {
  return m == GMATH_ERR_LIMIT ? raise(call, GLECMA_ERROR_CODE_BIGINT_TOO_LARGE) : refused(call, GLECMA_ERR_INTERNAL);
}

/* The BigInt of limbs outside the heap, as the result. */
static GLECMA_KernelStatus answer_bigint(GLECMA_KernelCall * call, bool negative, const GMATH_Limb * limbs,
    size_t count) {
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Result r = glecma_bigint_from_limbs(call->agent, negative, limbs, count, &call->result, &f);
  if (r == GLECMA_ERR_LIMIT && f.limit != NULL) {
    return raise(call, GLECMA_ERROR_CODE_BIGINT_TOO_LARGE);
  }
  call->failure = r;
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus answer_text(GLECMA_KernelCall * call, const char * text, size_t length) {
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Result r = glecma_string_from_latin1(call->agent, (const uint8_t *)text, length, &call->result, &f);
  if (r == GLECMA_ERR_LIMIT) {
    return raise(call, GLECMA_ERROR_CODE_STRING_LENGTH);
  }
  call->failure = r;
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* A value the kernel found in the heap, as the result. */
static GLECMA_KernelStatus answer_value(GLECMA_KernelCall * call, GLECMA_Value v) {
  call->failure = glecma_handle_new(call->agent, v, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (i < call->argc) {
    (void)glecma_handle_get(call->agent, call->args[i], &v);
  }
  return v;
}

/* A BigInt as an operand of the arithmetic: its limbs where they lie, until the next allocation or poll. */
static GMATH_Int integer_of(GLECMA_Value v) {
  GMATH_Int a = {glecma_bigint_value_limbs(v), glecma_bigint_value_limb_count(v), glecma_bigint_value_sign(v) < 0};
  return a;
}

/* ---- The bounded and the polled kernels ------------------------------------------------------------------------ */

/* bigint_from_number(n): NumberToBigInt (clause 21.2.1.1.1): the integer a Number is, or `undefined` for one that is
 * not an integral Number (the caller throws the RangeError). Total: any other operand answers `undefined`. */
GLECMA_KernelStatus glecma_kernel_bigint_from_number(GLECMA_KernelCall * call) {
  GLECMA_Value v = operand(call, 0);
  if (call->argc != 1) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_number(v)) {
    return answer_undefined(call);
  }
  const double d = glecma_number_value(v);
  if (d - d != 0.0 || d != gmath_trunc(d)) { // d - d is a NaN for an infinity and for a NaN
    return answer_undefined(call);
  }
  GMATH_Limb limbs[40]; // a double has at most 1024 bits: 32 limbs
  GMATH_IntBuf buf = {limbs, 40, 0, false};
  const uint64_t cap = bit_cap(call->agent);
  GMATH_Result m = gmath_int_from_double(d, cap < 1100 ? cap : 1100, &buf);
  if (m != GMATH_OK) {
    return arithmetic_failed(call, m);
  }
  return answer_bigint(call, buf.negative, limbs, buf.count);
}

/* The operators, by their place in the image's numbering. */
enum { BOP_ADD, BOP_SUB, BOP_MUL, BOP_DIV, BOP_MOD, BOP_EXP, BOP_SHL, BOP_SHR, BOP_USHR, BOP_AND, BOP_OR, BOP_XOR };

/* bigint_to_number(b): the Number nearest a BigInt, ties to even (clause 21.1.1.1 step 1.b.i). */
GLECMA_KernelStatus glecma_kernel_bigint_to_number(GLECMA_KernelCall * call) {
  if (call->argc != 1 || !glecma_value_is_bigint(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_kernel_work(call, ((uint64_t)glecma_bigint_value_limb_count(operand(call, 0)) + 1u) * GMATH_LIMB_BITS)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  double d = 0.0;
  const GMATH_Result m = gmath_int_to_double(integer_of(operand(call, 0)), &d, NULL);
  return m == GMATH_OK ? answer_value(call, glecma_number(d)) : arithmetic_failed(call, m);
}

/* The operator of a kernel's first operand, or UINT32_MAX. */
static uint32_t operator_of(GLECMA_Value v) {
  return glecma_value_is_number(v) && glecma_number_value(v) >= 0.0 && glecma_number_value(v) <= (double)BOP_XOR
      ? (uint32_t)glecma_number_value(v)
      : UINT32_MAX;
}

/* Where a linear operation writes: results of at most SMALL_LIMBS limbs are computed outside the heap and copied into a
 * cell of their exact size; a larger one is written where it will stay, in a cell of the size `math` measured. */
#define SMALL_LIMBS 64u

typedef struct Room {
  size_t limbs;
  GMATH_Limb small[SMALL_LIMBS];
} Room;

/* Allocates the cell of a large result, before any work: a refusal has changed nothing. */
static GLECMA_Result room_make(GLECMA_KernelCall * call, Room * room, size_t limbs) {
  room->limbs = limbs;
  return limbs <= SMALL_LIMBS ? GLECMA_OK : glecma_bigint_new_space(call->agent, limbs, &call->result, NULL);
}

static GLECMA_Value room_cell(const GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, call->result, &v);
  return v;
}

static GMATH_IntBuf room_buffer(const GLECMA_KernelCall * call, Room * room) {
  GMATH_IntBuf out = {room->small, SMALL_LIMBS, 0, false};
  if (room->limbs > SMALL_LIMBS) {
    out.limbs = glecma_bigint_space(room_cell(call));
    out.capacity = room->limbs;
  }
  return out;
}

/* The result in the room, as the kernel's: a cell the result fills less than half of is given up for an exact one. */
static GLECMA_KernelStatus room_answer(GLECMA_KernelCall * call, Room * room, const GMATH_IntBuf * out) {
  if (room->limbs <= SMALL_LIMBS) {
    return answer_bigint(call, out->negative, room->small, out->count);
  }
  glecma_bigint_finish(room_cell(call), out->count, out->negative);
  if (out->count < room->limbs / 2u) {
    call->failure = glecma_bigint_compact(call->agent, call->result, &call->result, NULL);
    return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
  }
  return GLECMA_KSTATUS_DONE;
}

/* bigint_linear(op, a, b): + - << >> & | ^ of two BigInts (`op` is the operator's place in the list + - * / % ** << >>
 * >>> & | ^, the image's own numbering). A result wider than the cap is the cap's RangeError. Total: an operand that
 * is no BigInt, or an operator that is not one of these, is not applicable. */
GLECMA_KernelStatus glecma_kernel_bigint_linear(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  const uint32_t op = operator_of(operand(call, 0));
  if (call->argc != 3 || !glecma_value_is_bigint(operand(call, 1)) || !glecma_value_is_bigint(operand(call, 2)) ||
      !(op <= BOP_SUB || op == BOP_SHL || op == BOP_SHR || (op >= BOP_AND && op <= BOP_XOR))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint64_t max_bits = bit_cap(agent);
  GMATH_Int a = integer_of(operand(call, 1)), b = integer_of(operand(call, 2));
  if (op == BOP_SHR && b.count != 0) {
    b.negative = !b.negative; // a right shift is a left shift by the negation
  }
  size_t limbs = 0;
  GMATH_Result m = op <= BOP_SUB ? gmath_int_add_size(a, b, &limbs)
      : op >= BOP_AND            ? gmath_int_bitwise_size(a, b, &limbs)
                                 : gmath_int_shift_left_size(a, b, max_bits, &limbs);
  if (m != GMATH_OK) {
    return arithmetic_failed(call, m);
  }
  Room room;
  GLECMA_Result r = room_make(call, &room, limbs);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  if (!glecma_kernel_work(call, ((uint64_t)a.count + b.count + limbs + 1u) * GMATH_LIMB_BITS)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  a.limbs = glecma_bigint_value_limbs(operand(call, 1)); // the allocation and the poll may have moved them
  b.limbs = glecma_bigint_value_limbs(operand(call, 2));
  GMATH_IntBuf out = room_buffer(call, &room);
  switch (op) {
  case BOP_ADD: m = gmath_int_add(a, b, max_bits, &out); break;
  case BOP_SUB: m = gmath_int_sub(a, b, max_bits, &out); break;
  case BOP_AND: m = gmath_int_and(a, b, max_bits, &out); break;
  case BOP_OR: m = gmath_int_or(a, b, max_bits, &out); break;
  case BOP_XOR: m = gmath_int_xor(a, b, max_bits, &out); break;
  default: m = gmath_int_shift_left(a, b, max_bits, &out); break;
  }
  return m == GMATH_OK ? room_answer(call, &room, &out) : arithmetic_failed(call, m);
}

/* bigint_unary(op, a): unary minus (0), bitwise not (1), increment (2) and decrement (3) of a BigInt. */
GLECMA_KernelStatus glecma_kernel_bigint_unary(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  const uint32_t op = operator_of(operand(call, 0));
  if (call->argc != 2 || op > 3u || !glecma_value_is_bigint(operand(call, 1))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint64_t max_bits = bit_cap(agent);
  GMATH_Int a = integer_of(operand(call, 1));
  const GMATH_Limb one_limb = 1;
  const GMATH_Int one = {&one_limb, 1, false}, zero = {NULL, 0, false};
  size_t limbs = 0;
  GMATH_Result m = op == 1 ? gmath_int_bitwise_size(a, zero, &limbs) : gmath_int_add_size(a, one, &limbs);
  if (m != GMATH_OK) {
    return arithmetic_failed(call, m);
  }
  Room room;
  GLECMA_Result r = room_make(call, &room, limbs);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  if (!glecma_kernel_work(call, ((uint64_t)a.count + limbs + 1u) * GMATH_LIMB_BITS)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  a.limbs = glecma_bigint_value_limbs(operand(call, 1));
  GMATH_IntBuf out = room_buffer(call, &room);
  switch (op) {
  case 0: m = gmath_int_neg(a, &out); break;
  case 1: m = gmath_int_not(a, max_bits, &out); break;
  case 2: m = gmath_int_add(a, one, max_bits, &out); break;
  default: m = gmath_int_sub(a, one, max_bits, &out); break;
  }
  return m == GMATH_OK ? room_answer(call, &room, &out) : arithmetic_failed(call, m);
}

/* What BigInt.asIntN and BigInt.asUintN share but their arithmetic: the operands are ToIndex's Number and a BigInt. */
static bool width_and_integer(const GLECMA_KernelCall * call, uint64_t * width) {
  const GLECMA_Value n = operand(call, 0);
  if (call->argc != 2 || !glecma_value_is_number(n) || !glecma_value_is_bigint(operand(call, 1)) ||
      !(glecma_number_value(n) >= 0.0 && glecma_number_value(n) <= 9007199254740991.0)) {
    return false;
  }
  *width = (uint64_t)glecma_number_value(n);
  return true;
}

/* bigint_as_int_n(bits, bigint): the BigInt modulo 2^bits as a signed integer of that width (clause 21.2.2.1). */
GLECMA_KernelStatus glecma_kernel_bigint_as_int_n(GLECMA_KernelCall * call) {
  uint64_t width = 0;
  if (!width_and_integer(call, &width)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GMATH_Int a = integer_of(operand(call, 1));
  size_t limbs = 0;
  GMATH_Result m = gmath_int_as_int_n_size(a, width, &limbs);
  if (m != GMATH_OK) {
    return arithmetic_failed(call, m);
  }
  Room room;
  GLECMA_Result r = room_make(call, &room, limbs);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  if (!glecma_kernel_work(call, ((uint64_t)a.count + limbs + 1u) * GMATH_LIMB_BITS)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  a.limbs = glecma_bigint_value_limbs(operand(call, 1));
  GMATH_IntBuf out = room_buffer(call, &room);
  m = gmath_int_as_int_n(a, width, bit_cap(call->agent), &out);
  return m == GMATH_OK ? room_answer(call, &room, &out) : arithmetic_failed(call, m);
}

/* bigint_as_uint_n(bits, bigint): the BigInt modulo 2^bits (clause 21.2.2.2). A negative one is as wide as `bits`, so
 * past the cap it is the cap's RangeError, before anything is allocated. */
GLECMA_KernelStatus glecma_kernel_bigint_as_uint_n(GLECMA_KernelCall * call) {
  uint64_t width = 0;
  if (!width_and_integer(call, &width)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint64_t max_bits = bit_cap(call->agent);
  GMATH_Int a = integer_of(operand(call, 1));
  size_t limbs = 0;
  GMATH_Result m = gmath_int_as_uint_n_size(a, width, max_bits, &limbs);
  if (m != GMATH_OK) {
    return arithmetic_failed(call, m);
  }
  Room room;
  GLECMA_Result r = room_make(call, &room, limbs);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  if (!glecma_kernel_work(call, ((uint64_t)a.count + limbs + 1u) * GMATH_LIMB_BITS)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  a.limbs = glecma_bigint_value_limbs(operand(call, 1));
  GMATH_IntBuf out = room_buffer(call, &room);
  m = gmath_int_as_uint_n(a, width, max_bits, &out);
  return m == GMATH_OK ? room_answer(call, &room, &out) : arithmetic_failed(call, m);
}

/* bigint_compare(a, b): -1, 0 or 1 as the BigInt `a` is below, equal to or above `b`, a BigInt or a Number (exactly,
 * clauses 6.1.6.2.12 and 7.2.14); `undefined` when `b` is a NaN, which no order holds for. Any other operand is not
 * applicable. */
GLECMA_KernelStatus glecma_kernel_bigint_compare(GLECMA_KernelCall * call) {
  const GLECMA_Value bv = operand(call, 1);
  const bool big = glecma_value_is_bigint(bv);
  if (call->argc != 2 || !glecma_value_is_bigint(operand(call, 0)) || !(big || glecma_value_is_number(bv))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint64_t limbs = (uint64_t)glecma_bigint_value_limb_count(operand(call, 0)) +
      (big ? glecma_bigint_value_limb_count(bv) : 0u) + 1u;
  if (!glecma_kernel_work(call, limbs * GMATH_LIMB_BITS)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  const GMATH_Int a = integer_of(operand(call, 0));
  int order = 0;
  GMATH_Result m = big ? gmath_int_compare(a, integer_of(operand(call, 1)), &order)
                       : gmath_int_compare_double(a, glecma_number_value(bv), &order);
  if (m != GMATH_OK) {
    return arithmetic_failed(call, m);
  }
  return order == GMATH_INT_UNORDERED ? answer_undefined(call) : answer_value(call, glecma_number((double)order));
}

/* ---- The incremental kernels ----------------------------------------------------------------------------------- */

/* One call of an incremental kernel, without the poll: it finds where the operation stands in the progress its last
 * operand is, does one increment, adds the work to `*spent`, and answers DONE, MORE, THREW or RETRY_MEMORY. */
typedef GLECMA_KernelStatus (*Increment)(GLECMA_KernelCall * call, uint64_t * spent);

/* The body of the incremental entries: one increment, then its work to the poll. A refusal and a throw report none. */
static GLECMA_KernelStatus incremental(GLECMA_KernelCall * call, Increment increment) {
  uint64_t spent = 0;
  const GLECMA_KernelStatus status = increment(call, &spent);
  if ((status == GLECMA_KSTATUS_DONE || status == GLECMA_KSTATUS_MORE) && !glecma_kernel_work(call, spent)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return status;
}

enum { PROGRESS_ARITH = 1, PROGRESS_TO_STRING, PROGRESS_FROM_STRING };

/* The stretches of the operations. */
enum { STAGE_JOB = 0, STAGE_COPY, STAGE_HEAD, STAGE_TAIL, STAGE_DIGITS };

/* The progress the kernel's result handle holds: an incremental call puts it there first, so that MORE is that handle
 * as it is and DONE is the handle set to the value. Its address holds until the next allocation. */
static GLECMA_Progress * progress_result(const GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, call->result, &v);
  return glecma_progress_of(call->agent, v);
}

/* Whether operand `i` is a progress of this kernel, which is then the kernel's result: `*out` is it, or NULL to begin.
 * False when no handle can be made. */
static bool progress_resume(GLECMA_KernelCall * call, uint32_t i, uint32_t kernel, GLECMA_Progress ** out) {
  GLECMA_Progress * p = glecma_progress_of(call->agent, operand(call, i));
  *out = p != NULL && p->kernel == kernel ? p : NULL;
  if (*out == NULL) {
    return true;
  }
  call->failure = glecma_handle_new(call->agent, operand(call, i), &call->result, NULL);
  return call->failure == GLECMA_OK;
}

/* The operation has ended: the cell it wrote is the result. */
static GLECMA_KernelStatus progress_done(GLECMA_KernelCall * call, const GLECMA_Progress * p) {
  (void)glecma_handle_set(call->agent, call->result, p->out);
  return GLECMA_KSTATUS_DONE;
}

/* A new progress as the kernel's result. A refusal has changed nothing. */
static GLECMA_Result progress_begin(GLECMA_KernelCall * call, uint32_t kernel, uint32_t stage, size_t scratch,
    size_t bytes, GLECMA_Progress ** out) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Value v = GLECMA_UNDEFINED;
  GLECMA_Result r = glecma_progress_new(call->agent, stage == STAGE_JOB, scratch, bytes, &h, NULL);
  if (r == GLECMA_OK) {
    call->result = h;
    (void)glecma_handle_get(call->agent, h, &v);
    *out = glecma_progress_of(call->agent, v);
    (*out)->kernel = kernel;
    (*out)->phase = stage;
  }
  return r;
}

/* As progress_begin, for an operation of `math` that writes a BigInt of at most `limbs` limbs: with the cell. */
static GLECMA_Result progress_begin_integer(GLECMA_KernelCall * call, uint32_t kernel, const GMATH_IntJob * job,
    size_t limbs, size_t scratch, GLECMA_Progress ** out) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Value v = GLECMA_UNDEFINED;
  GLECMA_Result r = glecma_bigint_new_space(call->agent, limbs, &h, NULL);
  if (r == GLECMA_OK) {
    r = progress_begin(call, kernel, STAGE_JOB, scratch, 0, out);
  }
  if (r == GLECMA_OK) {
    (void)glecma_handle_get(call->agent, h, &v);
    glecma_progress_set_out(call->agent, *out, v);
    (*out)->end = limbs;
    *glecma_progress_job(*out) = *job;
  }
  return r;
}

/* How many elements this call copies of those left. */
static size_t stretch(const GLECMA_Progress * p) {
  const uint64_t left = p->end - p->at;
  return (size_t)(left < INCREMENT_ELEMENTS ? left : INCREMENT_ELEMENTS);
}

/* The arithmetic has ended with its result in the progress's cell, of `p->end` limbs. A result that fills less than half
 * of it is copied into a cell of its own size, which is the work of further calls. */
static GLECMA_KernelStatus integer_done(GLECMA_KernelCall * call, GLECMA_Progress * p, const GMATH_IntBuf * out) {
  glecma_bigint_finish(p->out, out->count, out->negative);
  if (out->count >= p->end / 2u) {
    return progress_done(call, p);
  }
  p->phase = STAGE_COPY;
  p->negative = out->negative;
  p->at = 0;
  p->end = out->count;
  glecma_progress_set_source(call->agent, p, p->out);
  glecma_progress_set_out(call->agent, p, GLECMA_UNDEFINED);
  return GLECMA_KSTATUS_MORE;
}

/* A stretch of that copy. The first makes the cell; a refusal of it leaves the progress as it was. */
static GLECMA_KernelStatus integer_copy(GLECMA_KernelCall * call, uint64_t * spent) {
  GLECMA_Progress * p = progress_result(call);
  if (!glecma_value_is_bigint(p->out)) {
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    GLECMA_Value v = GLECMA_UNDEFINED;
    GLECMA_Result r = glecma_bigint_new_space(call->agent, (size_t)p->end, &h, NULL);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    (void)glecma_handle_get(call->agent, h, &v);
    p = progress_result(call);
    glecma_progress_set_out(call->agent, p, v);
  }
  const size_t n = stretch(p);
  if (n != 0) {
    memcpy(glecma_bigint_space(p->out) + (size_t)p->at, glecma_bigint_value_limbs(p->source) + (size_t)p->at,
        n * sizeof(GMATH_Limb));
  }
  p->at += n;
  *spent += (uint64_t)n * ELEMENT_BITS;
  if (p->at < p->end) {
    return GLECMA_KSTATUS_MORE;
  }
  glecma_bigint_finish(p->out, (size_t)p->end, p->negative != 0);
  return progress_done(call, p);
}

static GMATH_Result arith_step(uint32_t op, GMATH_IntJob * job, GMATH_Int a, GMATH_Int b, GMATH_IntBuf * out,
    GMATH_Limb * scratch, size_t scratch_limbs, uint64_t * spent, bool * finished) {
  uint64_t bits = 0;
  GMATH_Result m = op == BOP_MUL
      ? gmath_int_mul_step(job, a, b, out, scratch, scratch_limbs, GLECMA_KERNEL_INCREMENT_BITS, &bits, finished)
      : op == BOP_EXP
      ? gmath_int_pow_step(job, a, out, scratch, scratch_limbs, GLECMA_KERNEL_INCREMENT_BITS, &bits, finished)
      : gmath_int_divrem_step(job, a, b, op == BOP_DIV ? out : NULL, op == BOP_MOD ? out : NULL, scratch, scratch_limbs,
            GLECMA_KERNEL_INCREMENT_BITS, &bits, finished);
  *spent += bits;
  return m;
}

static GLECMA_KernelStatus arith_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  const uint32_t op = operator_of(operand(call, 0));
  GLECMA_Progress * p = NULL;
  if (call->argc != 4 || !glecma_value_is_bigint(operand(call, 1)) || !glecma_value_is_bigint(operand(call, 2)) ||
      op < BOP_MUL || op > BOP_EXP) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!progress_resume(call, 3, PROGRESS_ARITH, &p)) {
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  if (p != NULL && p->phase == STAGE_COPY) {
    return integer_copy(call, spent);
  }
  GMATH_Int a = integer_of(operand(call, 1)), b = integer_of(operand(call, 2));
  GMATH_Result m;
  bool finished = false;
  if (p == NULL) {
    if (b.count == 0 && (op == BOP_DIV || op == BOP_MOD)) {
      return raise(call, GLECMA_ERROR_CODE_BIGINT_DIVISION_BY_ZERO);
    }
    if (b.negative && op == BOP_EXP) {
      return raise(call, GLECMA_ERROR_CODE_BIGINT_NEGATIVE_EXPONENT);
    }
    const uint64_t max_bits = bit_cap(call->agent);
    size_t limbs = 0, other = 0, scratch = 0;
    GMATH_IntJob job;
    m = op == BOP_MUL   ? gmath_int_mul_begin(&job, a, b, max_bits, &limbs, &scratch)
        : op == BOP_EXP ? gmath_int_pow_begin(&job, a, b, max_bits, &limbs, &scratch)
                        : gmath_int_divrem_begin(&job, a, b, op == BOP_DIV, op == BOP_MOD,
                              op == BOP_DIV ? &limbs : &other, op == BOP_DIV ? &other : &limbs, &scratch);
    if (m != GMATH_OK) {
      return arithmetic_failed(call, m);
    }
    if (limbs <= SMALL_LIMBS && scratch <= SMALL_LIMBS) {
      // A small operation: its first increment is all of it, outside the heap.
      GMATH_Limb small[SMALL_LIMBS], small_scratch[SMALL_LIMBS];
      GMATH_IntBuf out = {small, SMALL_LIMBS, 0, false};
      GMATH_IntJob copy = job;
      m = arith_step(op, &copy, a, b, &out, small_scratch, SMALL_LIMBS, spent, &finished);
      if (m != GMATH_OK) {
        return arithmetic_failed(call, m);
      }
      if (finished) {
        return answer_bigint(call, out.negative, small, out.count);
      }
      *spent = 0; // it was not all: the increment is done again below, where what it leaves is kept
    }
    GLECMA_Result r = progress_begin_integer(call, PROGRESS_ARITH, &job, limbs, scratch, &p);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    a.limbs = glecma_bigint_value_limbs(operand(call, 1));
    b.limbs = glecma_bigint_value_limbs(operand(call, 2));
  }
  GMATH_IntBuf out = {glecma_bigint_space(p->out), (size_t)p->end, 0, false};
  m = arith_step(op, glecma_progress_job(p), a, b, &out, glecma_progress_scratch(p), (size_t)p->scratch, spent, &finished);
  if (m != GMATH_OK) {
    return arithmetic_failed(call, m);
  }
  return finished ? integer_done(call, p, &out) : GLECMA_KSTATUS_MORE;
}

/* bigint_arith(op, a, b, progress): * / % ** of two BigInts (`op` numbered as for bigint_linear). Division by zero and
 * a negative exponent are RangeErrors, and a result wider than the cap is the cap's. Total: an operand that is no
 * BigInt, or an operator that is not one of these, is not applicable. */
GLECMA_KernelStatus glecma_kernel_bigint_arith(GLECMA_KernelCall * call) {
  return incremental(call, arith_increment);
}

/* The digits of `radix` a limb always gives: the largest k with radix^k at most 2^32. */
static uint32_t digits_per_limb(uint32_t radix) {
  uint32_t k = 0;
  for (uint64_t x = radix; x <= UINT64_C(0x100000000); x *= radix) {
    k++;
  }
  return k;
}

static GLECMA_KernelStatus to_string_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Value rv = operand(call, 1);
  GLECMA_Progress * p = NULL;
  if (call->argc != 3) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_bigint(operand(call, 0))) {
    return answer_text(call, "", 0);
  }
  if (!progress_resume(call, 2, PROGRESS_TO_STRING, &p)) {
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  if (p != NULL && p->phase == STAGE_COPY) {
    // The text, whose length is known now, in stretches: the first makes the string.
    if (!glecma_value_is_string(p->out)) {
      GLECMA_Handle h = GLECMA_NO_HANDLE;
      GLECMA_Value v = GLECMA_UNDEFINED;
      GLECMA_Result r = glecma_string_new_space(agent, (size_t)p->end, false, &h, NULL);
      if (r != GLECMA_OK) {
        return r == GLECMA_ERR_LIMIT ? raise(call, GLECMA_ERROR_CODE_STRING_LENGTH) : refused(call, r);
      }
      (void)glecma_handle_get(agent, h, &v);
      p = progress_result(call);
      glecma_progress_set_out(agent, p, v);
    }
    const size_t n = stretch(p);
    glecma_string_write_latin1(p->out, (uint32_t)p->at, (const uint8_t *)glecma_progress_bytes(p) + (size_t)p->at, n);
    p->at += n;
    *spent += (uint64_t)n * ELEMENT_BITS;
    return p->at < p->end ? GLECMA_KSTATUS_MORE : progress_done(call, p);
  }
  GMATH_Int a = integer_of(operand(call, 0));
  GMATH_Result m;
  uint64_t bits = 0;
  size_t length = 0;
  bool finished = false;
  if (p == NULL) {
    uint32_t radix = 10;
    if (glecma_value_is_number(rv) && glecma_number_value(rv) >= 2.0 && glecma_number_value(rv) <= 36.0) {
      radix = (uint32_t)glecma_number_value(rv);
    }
    size_t chars = 0, scratch = 0;
    GMATH_IntJob job;
    m = gmath_int_to_digits_begin(&job, a, radix, &chars, &scratch);
    if (m != GMATH_OK) {
      return arithmetic_failed(call, m);
    }
    // The measure is an upper bound. A text that is past the cap by the least it can be long is refused before the work.
    const uint64_t least = a.count == 0 ? 1u : (uint64_t)(a.count - 1u) * digits_per_limb(radix) + 1u;
    if (least > agent->options[GLECMA_OPTION_STRING_UNITS]) {
      return raise(call, GLECMA_ERROR_CODE_STRING_LENGTH);
    }
    if (a.count <= 16u && scratch <= SMALL_LIMBS) {
      char text[16u * GMATH_LIMB_BITS + 1u];
      GMATH_Limb small_scratch[SMALL_LIMBS];
      GMATH_IntJob copy = job;
      m = gmath_int_to_digits_step(&copy, a, text, sizeof(text), &length, small_scratch, SMALL_LIMBS,
          GLECMA_KERNEL_INCREMENT_BITS, &bits, &finished);
      if (m != GMATH_OK) {
        return arithmetic_failed(call, m);
      }
      if (finished) {
        *spent += bits;
        return answer_text(call, text, length);
      }
    }
    GLECMA_Result r = progress_begin(call, PROGRESS_TO_STRING, STAGE_JOB, scratch, chars, &p);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    *glecma_progress_job(p) = job;
    a.limbs = glecma_bigint_value_limbs(operand(call, 0));
  }
  m = gmath_int_to_digits_step(glecma_progress_job(p), a, glecma_progress_bytes(p), (size_t)p->bytes, &length,
      glecma_progress_scratch(p), (size_t)p->scratch, GLECMA_KERNEL_INCREMENT_BITS, &bits, &finished);
  if (m != GMATH_OK) {
    return arithmetic_failed(call, m);
  }
  *spent += bits;
  if (finished) {
    p->phase = STAGE_COPY;
    p->at = 0;
    p->end = length;
  }
  return GLECMA_KSTATUS_MORE;
}

/* bigint_to_string(bigint, radix, progress): BigInt::toString (clause 6.1.6.2.21): the digits of the value in the
 * radix, a number from 2 to 36 (any other radix reads as 10). A text past the string cap is a RangeError. Total: an
 * operand that is no BigInt answers the empty string. */
GLECMA_KernelStatus glecma_kernel_bigint_to_string(GLECMA_KernelCall * call) {
  return incremental(call, to_string_increment);
}

/* The reading of StringIntegerLiteral up to its digits: where the scan of the string stands. */
typedef struct Scan {
  uint32_t stage;    /* STAGE_HEAD, STAGE_TAIL or STAGE_DIGITS */
  uint32_t radix;
  uint32_t negative;
  uint32_t at, end;  /* the code units not yet read */
  uint32_t count;    /* the digits kept: all but the leading zeros */
} Scan;

typedef enum ScanEnd { SCAN_MORE, SCAN_DIGITS, SCAN_INVALID } ScanEnd;

/* Reads up to `budget` code units of the string into the scan: white space off both ends, then the sign or the prefix,
 * then the digits, which go to `digits`. */
static ScanEnd scan(Scan * s, GLECMA_Value string, char * digits, uint32_t budget, uint64_t * spent) {
  uint32_t left = budget;
  while (s->stage == STAGE_HEAD && left != 0) {
    if (s->at < s->end && glecma_unit_is_space(glecma_string_value_unit_at(string, s->at))) {
      s->at++;
    } else {
      s->stage = STAGE_TAIL;
    }
    left--;
  }
  while (s->stage == STAGE_TAIL && left != 0) {
    left--;
    if (s->end > s->at && glecma_unit_is_space(glecma_string_value_unit_at(string, s->end - 1u))) {
      s->end--;
      continue;
    }
    s->stage = STAGE_DIGITS;
    s->radix = 10;
    if (s->at == s->end) {
      break; // an empty text is 0n
    }
    const uint16_t c = glecma_string_value_unit_at(string, s->at);
    const uint16_t next = s->end - s->at >= 2u ? glecma_string_value_unit_at(string, s->at + 1u) : 0;
    const uint32_t radix = c != '0'       ? 0u
        : (next == 'x' || next == 'X') ? 16u
        : (next == 'o' || next == 'O') ? 8u
        : (next == 'b' || next == 'B') ? 2u
                                       : 0u;
    if (radix != 0) {
      s->radix = radix;
      s->at += 2u;
    } else if (c == '+' || c == '-') {
      s->negative = c == '-';
      s->at++;
    }
    if (s->at == s->end) {
      return SCAN_INVALID; // a sign or a prefix with nothing after it
    }
  }
  if (s->stage == STAGE_DIGITS) {
    const uint32_t stop = s->end - s->at < left ? s->end : s->at + left;
    left -= stop - s->at;
    for (; s->at < stop; s->at++) {
      const uint16_t c = glecma_string_value_unit_at(string, s->at);
      const uint32_t digit = c >= '0' && c <= '9' ? (uint32_t)(c - '0')
          : c >= 'a' && c <= 'z'                  ? (uint32_t)(c - 'a') + 10u
          : c >= 'A' && c <= 'Z'                  ? (uint32_t)(c - 'A') + 10u
                                                  : 99u;
      if (digit >= s->radix) {
        return SCAN_INVALID;
      }
      if (digit != 0 || s->count != 0) {
        digits[s->count++] = (char)c;
      }
    }
  }
  *spent += (uint64_t)(budget - left) * ELEMENT_BITS;
  return s->stage == STAGE_DIGITS && s->at == s->end ? SCAN_DIGITS : SCAN_MORE;
}

/* Strings of at most this many code units are read outside the heap, in one increment. */
#define SMALL_TEXT 128u

static GLECMA_KernelStatus from_string_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Value v = operand(call, 0);
  const uint64_t max_bits = bit_cap(agent);
  GLECMA_Progress * p = NULL;
  GMATH_IntJob job;
  GMATH_Result m;
  size_t limbs = 0, scratch = 0;
  uint64_t bits = 0;
  bool finished = false;
  if (call->argc != 2) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_string(v)) {
    return answer_undefined(call);
  }
  if (!progress_resume(call, 1, PROGRESS_FROM_STRING, &p)) {
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  const uint32_t length = glecma_string_value_length(v);
  if (p == NULL && length <= SMALL_TEXT) {
    char digits[SMALL_TEXT];
    Scan s = {STAGE_HEAD, 10, 0, 0, length, 0};
    const ScanEnd end = scan(&s, v, digits, INCREMENT_ELEMENTS, spent);
    if (end != SCAN_DIGITS) {
      return answer_undefined(call); // INCREMENT_ELEMENTS is more than the string has, so nothing is left to read
    }
    if (s.count == 0) {
      return answer_bigint(call, false, NULL, 0);
    }
    m = gmath_int_from_digits_begin(&job, digits, s.count, s.radix, s.negative != 0, max_bits, &limbs, &scratch);
    if (m == GMATH_OK && limbs <= SMALL_LIMBS && scratch <= SMALL_LIMBS) {
      GMATH_Limb small[SMALL_LIMBS], small_scratch[SMALL_LIMBS];
      GMATH_IntBuf out = {small, SMALL_LIMBS, 0, false};
      m = gmath_int_from_digits_step(&job, digits, s.count, &out, small_scratch, SMALL_LIMBS,
          GLECMA_KERNEL_INCREMENT_BITS, &bits, &finished);
      if (m == GMATH_OK && finished) {
        *spent += bits;
        return answer_bigint(call, out.negative, small, out.count);
      }
    }
    if (m != GMATH_OK) {
      return arithmetic_failed(call, m);
    }
    *spent = 0; // more than one increment after all: read again below, where the digits are kept
  }
  if (p == NULL) {
    GLECMA_Result r = progress_begin(call, PROGRESS_FROM_STRING, STAGE_HEAD, 0, length, &p);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    p->end = length;
  }
  if (p->phase == STAGE_COPY) {
    return integer_copy(call, spent);
  }
  if (p->phase != STAGE_JOB) {
    Scan s = {p->phase, p->radix, p->negative, (uint32_t)p->at, (uint32_t)p->end, (uint32_t)p->count};
    const ScanEnd end = scan(&s, operand(call, 0), glecma_progress_bytes(p), INCREMENT_ELEMENTS, spent);
    p->phase = s.stage;
    p->radix = s.radix;
    p->negative = s.negative;
    p->at = s.at;
    p->end = s.end;
    p->count = s.count;
    if (end == SCAN_MORE) {
      return GLECMA_KSTATUS_MORE;
    }
    if (end == SCAN_INVALID) {
      return answer_undefined(call);
    }
    if (s.count == 0) {
      return answer_bigint(call, false, NULL, 0);
    }
    m = gmath_int_from_digits_begin(&job, glecma_progress_bytes(p), s.count, s.radix, s.negative != 0, max_bits, &limbs,
        &scratch);
    if (m != GMATH_OK) {
      return arithmetic_failed(call, m);
    }
    // The reading has a progress of its own, which keeps this one for its digits. A refusal leaves this one as it is,
    // with nothing left to scan, and the call that retries begins the reading again.
    const GLECMA_Handle text = call->result;
    GLECMA_Result r = progress_begin_integer(call, PROGRESS_FROM_STRING, &job, limbs, scratch, &p);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    GLECMA_Value source = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, text, &source);
    glecma_progress_set_source(agent, p, source);
    return GLECMA_KSTATUS_MORE;
  }
  GLECMA_Progress * text = glecma_progress_of(agent, p->source);
  GMATH_IntBuf out = {glecma_bigint_space(p->out), (size_t)p->end, 0, false};
  m = gmath_int_from_digits_step(glecma_progress_job(p), glecma_progress_bytes(text), (size_t)text->count, &out,
      glecma_progress_scratch(p), (size_t)p->scratch, GLECMA_KERNEL_INCREMENT_BITS, &bits, &finished);
  if (m != GMATH_OK) {
    return arithmetic_failed(call, m);
  }
  *spent += bits;
  return finished ? integer_done(call, p, &out) : GLECMA_KSTATUS_MORE;
}

/* bigint_from_string(string, progress): StringToBigInt (clause 7.1.14): the BigInt a string is, or `undefined` for a
 * string that is none (the caller throws the SyntaxError). White space and line terminators are taken off both ends;
 * empty is 0n; a 0x, 0o or 0b prefix reads that radix with no sign, and otherwise an optional sign and decimal digits.
 * A value past the cap is the cap's RangeError. Total: any other operand answers `undefined`. */
GLECMA_KernelStatus glecma_kernel_bigint_from_string(GLECMA_KernelCall * call) {
  return incremental(call, from_string_increment);
}
