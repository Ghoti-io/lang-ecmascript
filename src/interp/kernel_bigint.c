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
 * The BigInt conversion kernels (documentation/design.md, "Kernels"): a Number, a string or a radix to and from a
 * BigInt, through the bounded-work entry points of `math`'s integer arithmetic, which are driven in slices of one poll
 * interval of work so that the run can pause or unwind inside a long conversion.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "interp/convert.h"
#include "object/function.h"
#include "string/str.h"

#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/math/bigint.h>

#include <math.h>
#include <string.h>

static uint64_t bit_cap(const GLECMA_Agent * agent) {
  uint64_t cap = agent->options[GLECMA_OPTION_BIGINT_BITS];
  return cap > GMATH_INT_BITS_MAX ? GMATH_INT_BITS_MAX : cap;
}

/* A result of `undefined`: the operands are no BigInt of the kind asked for, which the caller tells from a BigInt. */
static GLECMA_KernelStatus answer_undefined(GLECMA_KernelCall * call) {
  call->failure = glecma_handle_new(call->agent, GLECMA_UNDEFINED, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* A BigInt made from a conversion's limbs: a cap met is the RangeError of the cap, anything else a refusal. */
static GLECMA_KernelStatus answer_bigint(GLECMA_KernelCall * call, bool negative, const GMATH_Limb * limbs,
    size_t count) {
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Result r = glecma_bigint_from_limbs(call->agent, negative, limbs, count, &call->result, &f);
  if (r == GLECMA_ERR_LIMIT && f.limit != NULL) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    if (glecma_outcome_prepare(call->agent, &o, NULL) == GLECMA_OK &&
        glecma_throw_code(call->agent, &o, GLECMA_ERROR_CODE_BIGINT_TOO_LARGE, NULL, NULL) == GLECMA_OK) {
      return GLECMA_KSTATUS_THREW;
    }
  }
  call->failure = r;
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* bigint_from_number(n): NumberToBigInt (clause 21.2.1.1.1): the integer a Number is, or `undefined` for one that is
 * not an integral Number (the caller throws the RangeError). Total: any other operand answers `undefined`. */
GLECMA_KernelStatus glecma_kernel_bigint_from_number(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (call->argc != 1 || glecma_handle_get(call->agent, call->args[0], &v) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_number(v) || glecma_number_value(v) != trunc(glecma_number_value(v)) ||
      isinf(glecma_number_value(v))) {
    return answer_undefined(call);
  }
  GMATH_Limb limbs[40]; // a double has at most 1024 bits: 32 limbs
  GMATH_IntBuf buf = {limbs, 40, 0, false};
  if (gmath_int_from_double(glecma_number_value(v), 1100, &buf) != GMATH_OK) {
    return answer_undefined(call);
  }
  return answer_bigint(call, buf.negative, limbs, buf.count);
}

/* bigint_to_string(bigint, radix): BigInt::toString (clause 6.1.6.2.21): the digits of the value in the radix, a
 * number from 2 to 36 (any other radix reads as 10). Total: an operand that is no BigInt answers the empty string. */
GLECMA_KernelStatus glecma_kernel_bigint_to_string(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED, rv = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(call->agent, call->args[0], &v) != GLECMA_OK ||
      glecma_handle_get(call->agent, call->args[1], &rv) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Agent * agent = call->agent;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  if (!glecma_value_is_bigint(v)) {
    call->failure = glecma_string_from_latin1(agent, (const uint8_t *)"", 0, &call->result, &f);
    return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
  }
  unsigned radix = 10;
  if (glecma_value_is_number(rv) && glecma_number_value(rv) >= 2.0 && glecma_number_value(rv) <= 36.0) {
    radix = (unsigned)glecma_number_value(rv);
  }
  size_t count = glecma_bigint_value_limb_count(v);
  size_t chars = 0, scratch_limbs = 0;
  GMATH_Limb * limbs = gcu_allocator_malloc(agent->allocator, (count != 0 ? count : 1u) * sizeof(GMATH_Limb));
  if (limbs == NULL) {
    call->failure = GLECMA_ERR_OOM;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  size_t got = 0;
  (void)glecma_bigint_read_limbs(agent, call->args[0], limbs, count, &got);
  GMATH_Int a = {limbs, count, glecma_bigint_value_sign(v) < 0};
  GLECMA_KernelStatus status = GLECMA_KSTATUS_RETRY_MEMORY;
  GMATH_IntJob job;
  GMATH_Limb * scratch = NULL;
  char * text = NULL;
  if (gmath_int_to_digits_begin(&job, a, radix, &chars, &scratch_limbs) != GMATH_OK) {
    call->failure = GLECMA_ERR_INTERNAL;
    goto done;
  }
  text = gcu_allocator_malloc(agent->allocator, chars != 0 ? chars : 1u);
  scratch = gcu_allocator_malloc(agent->allocator, (scratch_limbs != 0 ? scratch_limbs : 1u) * sizeof(GMATH_Limb));
  if (text == NULL || scratch == NULL) {
    call->failure = GLECMA_ERR_OOM;
    goto done;
  }
  size_t length = 0;
  bool finished = false;
  while (!finished) {
    uint64_t spent = 0;
    if (gmath_int_to_digits_step(&job, a, text, chars, &length, scratch, scratch_limbs, GLECMA_KERNEL_POLL_INTERVAL,
            &spent, &finished) != GMATH_OK) {
      call->failure = GLECMA_ERR_INTERNAL;
      goto done;
    }
    if (!glecma_kernel_work(call, spent != 0 ? spent : 1u)) {
      status = GLECMA_KSTATUS_UNWIND;
      goto done;
    }
  }
  call->failure = glecma_string_from_latin1(agent, (const uint8_t *)text, length, &call->result, &f);
  status = call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
done:
  gcu_allocator_free(agent->allocator, scratch);
  gcu_allocator_free(agent->allocator, text);
  gcu_allocator_free(agent->allocator, limbs);
  return status;
}

/* bigint_from_string(string): StringToBigInt (clause 7.1.14): the BigInt a string is, or `undefined` for a string that
 * is none (the caller throws the SyntaxError). The text is trimmed of white space and line terminators; empty is 0n; a
 * 0x, 0o or 0b prefix reads that radix with no sign, and otherwise an optional sign and decimal digits. Total: any
 * other operand answers `undefined`. */
GLECMA_KernelStatus glecma_kernel_bigint_from_string(GLECMA_KernelCall * call) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (call->argc != 1 || glecma_handle_get(call->agent, call->args[0], &v) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_string(v)) {
    return answer_undefined(call);
  }
  GLECMA_Agent * agent = call->agent;
  uint32_t a = 0, b = glecma_string_value_length(v);
  while (a < b && glecma_unit_is_space(glecma_string_value_unit_at(v, a))) {
    a++;
  }
  while (b > a && glecma_unit_is_space(glecma_string_value_unit_at(v, b - 1u))) {
    b--;
  }
  if (a == b) {
    return answer_bigint(call, false, NULL, 0);
  }
  unsigned radix = 10;
  bool negative = false;
  uint16_t c0 = glecma_string_value_unit_at(v, a);
  if (b - a >= 2u && c0 == '0') {
    uint16_t c1 = glecma_string_value_unit_at(v, a + 1u);
    unsigned r = (c1 == 'x' || c1 == 'X') ? 16u : (c1 == 'o' || c1 == 'O') ? 8u : (c1 == 'b' || c1 == 'B') ? 2u : 0u;
    if (r != 0) {
      radix = r;
      a += 2u;
    }
  } else if (c0 == '+' || c0 == '-') {
    negative = c0 == '-';
    a++;
  }
  if (a == b) {
    return answer_undefined(call);
  }
  size_t n = (size_t)(b - a);
  char * digits = gcu_allocator_malloc(agent->allocator, n);
  if (digits == NULL) {
    call->failure = GLECMA_ERR_OOM;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  if (!glecma_kernel_work(call, (uint64_t)n)) {
    gcu_allocator_free(agent->allocator, digits);
    return GLECMA_KSTATUS_UNWIND;
  }
  bool valid = true;
  for (size_t i = 0; i < n && valid; i++) {
    uint16_t c = glecma_string_value_unit_at(v, a + (uint32_t)i);
    unsigned digit = c >= '0' && c <= '9' ? (unsigned)(c - '0') : c >= 'a' && c <= 'z' ? (unsigned)(c - 'a') + 10u
                   : c >= 'A' && c <= 'Z' ? (unsigned)(c - 'A') + 10u : 99u;
    valid = digit < radix;
    digits[i] = (char)c;
  }
  GLECMA_KernelStatus status = GLECMA_KSTATUS_RETRY_MEMORY;
  GMATH_Limb * limbs = NULL;
  GMATH_Limb * scratch = NULL;
  if (!valid) {
    status = answer_undefined(call);
    goto done;
  }
  GMATH_IntJob job;
  size_t limb_count = 0, scratch_limbs = 0;
  uint64_t max_bits = bit_cap(agent);
  GMATH_Result m = gmath_int_from_digits_begin(&job, digits, n, radix, negative, max_bits, &limb_count, &scratch_limbs);
  if (m == GMATH_ERR_LIMIT) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    if (glecma_outcome_prepare(agent, &o, NULL) == GLECMA_OK &&
        glecma_throw_code(agent, &o, GLECMA_ERROR_CODE_BIGINT_TOO_LARGE, NULL, NULL) == GLECMA_OK) {
      status = GLECMA_KSTATUS_THREW;
    }
    goto done;
  }
  if (m != GMATH_OK) {
    call->failure = GLECMA_ERR_INTERNAL;
    goto done;
  }
  limbs = gcu_allocator_malloc(agent->allocator, (limb_count != 0 ? limb_count : 1u) * sizeof(GMATH_Limb));
  scratch = gcu_allocator_malloc(agent->allocator, (scratch_limbs != 0 ? scratch_limbs : 1u) * sizeof(GMATH_Limb));
  if (limbs == NULL || scratch == NULL) {
    call->failure = GLECMA_ERR_OOM;
    goto done;
  }
  GMATH_IntBuf buf = {limbs, limb_count, 0, false};
  bool finished = false;
  while (!finished) {
    uint64_t spent = 0;
    m = gmath_int_from_digits_step(&job, digits, n, &buf, scratch, scratch_limbs, GLECMA_KERNEL_POLL_INTERVAL, &spent,
        &finished);
    if (m == GMATH_ERR_LIMIT) {
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      if (glecma_outcome_prepare(agent, &o, NULL) == GLECMA_OK &&
          glecma_throw_code(agent, &o, GLECMA_ERROR_CODE_BIGINT_TOO_LARGE, NULL, NULL) == GLECMA_OK) {
        status = GLECMA_KSTATUS_THREW;
      }
      goto done;
    }
    if (m != GMATH_OK) {
      call->failure = GLECMA_ERR_INTERNAL;
      goto done;
    }
    if (!glecma_kernel_work(call, spent != 0 ? spent : 1u)) {
      status = GLECMA_KSTATUS_UNWIND;
      goto done;
    }
  }
  status = answer_bigint(call, buf.negative, limbs, buf.count);
done:
  gcu_allocator_free(agent->allocator, scratch);
  gcu_allocator_free(agent->allocator, limbs);
  gcu_allocator_free(agent->allocator, digits);
  return status;
}

/* ---- The operators (clause 6.1.6.2) ---------------------------------------------------------------------------- */

/* A BigInt operand copied out of the heap as limbs the arithmetic can read, held by the kernel until it ends. */
typedef struct BigOperand {
  GMATH_Limb * limbs;
  GMATH_Int value;
} BigOperand;

static GLECMA_Result operand_read(GLECMA_Agent * agent, GLECMA_Handle h, BigOperand * out) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  memset(out, 0, sizeof(*out));
  if (glecma_handle_get(agent, h, &v) != GLECMA_OK || !glecma_value_is_bigint(v)) {
    return GLECMA_ERR_INVALID;
  }
  size_t count = glecma_bigint_value_limb_count(v), got = 0;
  out->limbs = gcu_allocator_malloc(agent->allocator, (count != 0 ? count : 1u) * sizeof(GMATH_Limb));
  if (out->limbs == NULL) {
    return GLECMA_ERR_OOM;
  }
  (void)glecma_bigint_read_limbs(agent, h, out->limbs, count, &got);
  out->value.limbs = out->limbs;
  out->value.count = count;
  out->value.negative = glecma_bigint_value_sign(v) < 0;
  return GLECMA_OK;
}

/* The error of a code, raised; a refusal to raise it is the kernel's refusal. */
static GLECMA_KernelStatus raise(GLECMA_KernelCall * call, uint32_t code) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (glecma_outcome_prepare(call->agent, &o, NULL) == GLECMA_OK &&
      glecma_throw_code(call->agent, &o, code, NULL, NULL) == GLECMA_OK) {
    return GLECMA_KSTATUS_THREW;
  }
  call->failure = GLECMA_ERR_OOM;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

enum { BOP_ADD, BOP_SUB, BOP_MUL, BOP_DIV, BOP_MOD, BOP_EXP, BOP_SHL, BOP_SHR, BOP_USHR, BOP_AND, BOP_OR, BOP_XOR };

/* bigint_arith(op, a, b): the BigInt result of a binary operator on two BigInts (`op` is the operator's place in
 * the list + - * / % ** << >> >>> & | ^, the image's own numbering). Division by zero and a negative exponent are
 * RangeErrors, a result wider than the cap is the cap's. The work is counted in bits, as `math` counts it, and a
 * multiply, a division and a power are driven in slices so the run can pause or unwind inside them. Total: an operand
 * that is no BigInt, or an operator with no BigInt form, is not applicable. */
GLECMA_KernelStatus glecma_kernel_bigint_arith(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value ov = GLECMA_UNDEFINED;
  if (call->argc != 3 || glecma_handle_get(agent, call->args[0], &ov) != GLECMA_OK || !glecma_value_is_number(ov)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  uint32_t op = (uint32_t)glecma_number_value(ov);
  if (op > BOP_XOR || op == BOP_USHR) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  BigOperand x, y;
  GLECMA_Result s = operand_read(agent, call->args[1], &x);
  if (s == GLECMA_OK) {
    s = operand_read(agent, call->args[2], &y);
  } else {
    memset(&y, 0, sizeof(y));
  }
  GLECMA_KernelStatus status = GLECMA_KSTATUS_RETRY_MEMORY;
  GMATH_Limb * out = NULL;
  GMATH_Limb * scratch = NULL;
  if (s != GLECMA_OK) {
    call->failure = s == GLECMA_ERR_OOM ? s : GLECMA_ERR_INVALID;
    status = s == GLECMA_ERR_OOM ? GLECMA_KSTATUS_RETRY_MEMORY : GLECMA_KSTATUS_NOT_APPLICABLE;
    goto done;
  }
  const uint64_t max_bits = bit_cap(agent);
  GMATH_Int a = x.value, b = y.value;
  size_t out_limbs = 0, scratch_limbs = 0, rem_limbs = 0;
  GMATH_Result m = GMATH_OK;
  GMATH_IntJob job;
  bool job_op = op == BOP_MUL || op == BOP_DIV || op == BOP_MOD || op == BOP_EXP;
  GMATH_Int shift = b;
  if (op == BOP_SHR && b.count != 0) {
    shift.negative = !b.negative; /* a right shift is a left shift by the negation */
  }
  if (op == BOP_DIV || op == BOP_MOD) {
    if (b.count == 0) {
      status = raise(call, GLECMA_ERROR_CODE_BIGINT_DIVISION_BY_ZERO);
      goto done;
    }
  }
  if (op == BOP_EXP && b.negative) {
    status = raise(call, GLECMA_ERROR_CODE_BIGINT_NEGATIVE_EXPONENT);
    goto done;
  }
  switch (op) {
  case BOP_ADD:
  case BOP_SUB: m = gmath_int_add_size(a, b, &out_limbs); break;
  case BOP_AND:
  case BOP_OR:
  case BOP_XOR: m = gmath_int_bitwise_size(a, b, &out_limbs); break;
  case BOP_SHL:
  case BOP_SHR: m = gmath_int_shift_left_size(a, shift, max_bits, &out_limbs); break;
  case BOP_MUL: m = gmath_int_mul_begin(&job, a, b, max_bits, &out_limbs, &scratch_limbs); break;
  case BOP_DIV:
  case BOP_MOD:
    m = gmath_int_divrem_begin(&job, a, b, op == BOP_DIV, op == BOP_MOD, &out_limbs, &rem_limbs, &scratch_limbs);
    if (op == BOP_MOD) {
      out_limbs = rem_limbs;
    }
    break;
  default: m = gmath_int_pow_begin(&job, a, b, max_bits, &out_limbs, &scratch_limbs); break;
  }
  if (m == GMATH_ERR_LIMIT) {
    status = raise(call, GLECMA_ERROR_CODE_BIGINT_TOO_LARGE);
    goto done;
  }
  if (m != GMATH_OK) {
    call->failure = GLECMA_ERR_INTERNAL;
    goto done;
  }
  if (!glecma_kernel_work(call, ((uint64_t)a.count + b.count + out_limbs + 1u) * GMATH_LIMB_BITS)) {
    status = GLECMA_KSTATUS_UNWIND;
    goto done;
  }
  out = gcu_allocator_malloc(agent->allocator, (out_limbs != 0 ? out_limbs : 1u) * sizeof(GMATH_Limb));
  scratch = gcu_allocator_malloc(agent->allocator, (scratch_limbs != 0 ? scratch_limbs : 1u) * sizeof(GMATH_Limb));
  if (out == NULL || scratch == NULL) {
    call->failure = GLECMA_ERR_OOM;
    goto done;
  }
  GMATH_IntBuf buf = {out, out_limbs, 0, false};
  if (job_op) {
    bool finished = false;
    while (!finished) {
      uint64_t spent = 0;
      if (op == BOP_MUL) {
        m = gmath_int_mul_step(&job, a, b, &buf, scratch, scratch_limbs, GLECMA_KERNEL_POLL_INTERVAL, &spent,
            &finished);
      } else if (op == BOP_EXP) {
        m = gmath_int_pow_step(&job, a, &buf, scratch, scratch_limbs, GLECMA_KERNEL_POLL_INTERVAL, &spent, &finished);
      } else {
        m = gmath_int_divrem_step(&job, a, b, op == BOP_DIV ? &buf : NULL, op == BOP_MOD ? &buf : NULL, scratch,
            scratch_limbs, GLECMA_KERNEL_POLL_INTERVAL, &spent, &finished);
      }
      if (m == GMATH_ERR_LIMIT) {
        status = raise(call, GLECMA_ERROR_CODE_BIGINT_TOO_LARGE);
        goto done;
      }
      if (m != GMATH_OK) {
        call->failure = GLECMA_ERR_INTERNAL;
        goto done;
      }
      if (!glecma_kernel_work(call, spent != 0 ? spent : 1u)) {
        status = GLECMA_KSTATUS_UNWIND;
        goto done;
      }
    }
  } else {
    switch (op) {
    case BOP_ADD: m = gmath_int_add(a, b, max_bits, &buf); break;
    case BOP_SUB: m = gmath_int_sub(a, b, max_bits, &buf); break;
    case BOP_AND: m = gmath_int_and(a, b, max_bits, &buf); break;
    case BOP_OR: m = gmath_int_or(a, b, max_bits, &buf); break;
    case BOP_XOR: m = gmath_int_xor(a, b, max_bits, &buf); break;
    default: m = gmath_int_shift_left(a, shift, max_bits, &buf); break;
    }
    if (m == GMATH_ERR_LIMIT) {
      status = raise(call, GLECMA_ERROR_CODE_BIGINT_TOO_LARGE);
      goto done;
    }
    if (m != GMATH_OK) {
      call->failure = GLECMA_ERR_INTERNAL;
      goto done;
    }
  }
  status = answer_bigint(call, buf.negative, out, buf.count);
done:
  gcu_allocator_free(agent->allocator, scratch);
  gcu_allocator_free(agent->allocator, out);
  gcu_allocator_free(agent->allocator, y.limbs);
  gcu_allocator_free(agent->allocator, x.limbs);
  return status;
}

/* bigint_unary(op, a): unary minus (0), bitwise not (1), increment (2) and decrement (3) of a BigInt. */
GLECMA_KernelStatus glecma_kernel_bigint_unary(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value ov = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(agent, call->args[0], &ov) != GLECMA_OK || !glecma_value_is_number(ov)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  uint32_t op = (uint32_t)glecma_number_value(ov);
  BigOperand x;
  GLECMA_Result s = operand_read(agent, call->args[1], &x);
  if (s != GLECMA_OK || op > 3u) {
    gcu_allocator_free(agent->allocator, x.limbs);
    call->failure = s == GLECMA_ERR_OOM ? s : GLECMA_ERR_INVALID;
    return s == GLECMA_ERR_OOM ? GLECMA_KSTATUS_RETRY_MEMORY : GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint64_t max_bits = bit_cap(agent);
  GMATH_Int a = x.value;
  GMATH_Limb one_limb = 1;
  GMATH_Int one = {&one_limb, 1, false}, zero = {NULL, 0, false};
  size_t out_limbs = 0;
  GMATH_Result m = op == 1 ? gmath_int_bitwise_size(a, zero, &out_limbs) : gmath_int_add_size(a, one, &out_limbs);
  GLECMA_KernelStatus status = GLECMA_KSTATUS_RETRY_MEMORY;
  GMATH_Limb * out = NULL;
  if (m != GMATH_OK) {
    call->failure = GLECMA_ERR_INTERNAL;
    goto done;
  }
  if (!glecma_kernel_work(call, ((uint64_t)a.count + out_limbs + 1u) * GMATH_LIMB_BITS)) {
    status = GLECMA_KSTATUS_UNWIND;
    goto done;
  }
  out = gcu_allocator_malloc(agent->allocator, (out_limbs != 0 ? out_limbs : 1u) * sizeof(GMATH_Limb));
  if (out == NULL) {
    call->failure = GLECMA_ERR_OOM;
    goto done;
  }
  GMATH_IntBuf buf = {out, out_limbs, 0, false};
  if (op == 0) {
    m = gmath_int_neg(a, &buf);
  } else if (op == 1) {
    m = gmath_int_not(a, max_bits, &buf);
  } else if (op == 2) {
    m = gmath_int_add(a, one, max_bits, &buf);
  } else {
    m = gmath_int_sub(a, one, max_bits, &buf);
  }
  if (m == GMATH_ERR_LIMIT) {
    status = raise(call, GLECMA_ERROR_CODE_BIGINT_TOO_LARGE);
    goto done;
  }
  if (m != GMATH_OK) {
    call->failure = GLECMA_ERR_INTERNAL;
    goto done;
  }
  status = answer_bigint(call, buf.negative, out, buf.count);
done:
  gcu_allocator_free(agent->allocator, out);
  gcu_allocator_free(agent->allocator, x.limbs);
  return status;
}

/* bigint_compare(a, b): -1, 0 or 1 as the BigInt `a` is below, equal to or above `b`, a BigInt or a Number (exactly,
 * clause 6.1.6.2.12 and 7.2.14); `undefined` when `b` is a NaN, which no order holds for. Any other operand is not
 * applicable. */
GLECMA_KernelStatus glecma_kernel_bigint_compare(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value bv = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(agent, call->args[1], &bv) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  BigOperand x, y;
  memset(&y, 0, sizeof(y));
  GLECMA_Result s = operand_read(agent, call->args[0], &x);
  if (s == GLECMA_OK && glecma_value_is_bigint(bv)) {
    s = operand_read(agent, call->args[1], &y);
  } else if (s == GLECMA_OK && !glecma_value_is_number(bv)) {
    s = GLECMA_ERR_INVALID;
  }
  GLECMA_KernelStatus status = GLECMA_KSTATUS_RETRY_MEMORY;
  if (s != GLECMA_OK) {
    call->failure = s == GLECMA_ERR_OOM ? s : GLECMA_ERR_INVALID;
    status = s == GLECMA_ERR_OOM ? GLECMA_KSTATUS_RETRY_MEMORY : GLECMA_KSTATUS_NOT_APPLICABLE;
    goto done;
  }
  if (!glecma_kernel_work(call, ((uint64_t)x.value.count + y.value.count + 1u) * GMATH_LIMB_BITS)) {
    status = GLECMA_KSTATUS_UNWIND;
    goto done;
  }
  int order = 0;
  GMATH_Result m = glecma_value_is_bigint(bv) ? gmath_int_compare(x.value, y.value, &order)
                                              : gmath_int_compare_double(x.value, glecma_number_value(bv), &order);
  if (m != GMATH_OK) {
    call->failure = GLECMA_ERR_INTERNAL;
    goto done;
  }
  if (order == GMATH_INT_UNORDERED) {
    status = answer_undefined(call);
  } else {
    call->failure = glecma_handle_new(agent, glecma_number((double)order), &call->result, NULL);
    status = call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
  }
done:
  gcu_allocator_free(agent->allocator, y.limbs);
  gcu_allocator_free(agent->allocator, x.limbs);
  return status;
}
