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
