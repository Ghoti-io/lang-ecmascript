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
 * The kernels of Math (clause 21.3.2): one per function, each a call of `math` or a few lines the clause fixes exactly.
 * The unit that calls one has converted its arguments, so an operand is a Number, and an operand of another type is not
 * applicable. The exact sums keep their accumulator in a progress object (bigint/progress.h) between two values.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "bigint/progress.h"
#include "interp/convert.h"
#include "realm/realm.h"

#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/binary16.h>
#include <ghoti.io/math/elementary.h>
#include <ghoti.io/math/sum.h>

#include <math.h>

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (i < call->argc) {
    (void)glecma_handle_get(call->agent, call->args[i], &v);
  }
  return v;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, double d) {
  call->failure = glecma_handle_new(call->agent, glecma_number(d), &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus unary(GLECMA_KernelCall * call, double (*fn)(double)) {
  const GLECMA_Value x = operand(call, 0);
  return call->argc == 1 && glecma_value_is_number(x) ? done(call, fn(glecma_number_value(x)))
                                                      : GLECMA_KSTATUS_NOT_APPLICABLE;
}

static GLECMA_KernelStatus binary(GLECMA_KernelCall * call, double (*fn)(double, double)) {
  const GLECMA_Value x = operand(call, 0), y = operand(call, 1);
  return call->argc == 2 && glecma_value_is_number(x) && glecma_value_is_number(y)
      ? done(call, fn(glecma_number_value(x), glecma_number_value(y)))
      : GLECMA_KSTATUS_NOT_APPLICABLE;
}

/* ---- What the clauses fix exactly ------------------------------------------------------------------------------- */

/* Math.round (clause 21.3.2.29): the nearest integer, a tie toward +infinity, and -0 for what rounds to zero from
 * below. The difference from the floor is exact, where x + 0.5 would round. */
static double round_half_up(double x) {
  double r = gmath_floor(x);
  if (x - r >= 0.5) {
    r += 1.0;
  }
  return r == 0.0 ? gmath_copysign(r, x) : r;
}

/* Math.sign (clause 21.3.2.30): a zero and a NaN are themselves. */
static double sign_of(double x) {
  return x > 0.0 ? 1.0 : x < 0.0 ? -1.0 : x;
}

/* Math.fround (clause 21.3.2.17): one rounding to binary32, ties to even. */
static double to_binary32(double x) {
  return (double)(float)x;
}

/* Math.f16round (clause 21.3.2.18): one rounding from binary64 to binary16, never by way of binary32. */
static double to_binary16(double x) {
  return gmath_binary16_to_double(gmath_binary16_from_double(x));
}

/* Math.clz32 (clause 21.3.2.11) of a Number ToUint32 gave. */
static double leading_zeros(double x) {
  uint32_t n = x >= 0.0 && x <= 4294967295.0 ? (uint32_t)x : 0u;
  double count = 32.0;
  for (; n != 0; n >>= 1) {
    count -= 1.0;
  }
  return count;
}

/* Math.max and Math.min (clauses 21.3.2.25 and 21.3.2.26) of two: a NaN is the answer, and +0 is above -0. */
static double greater(double x, double y) {
  if (x != x || y != y) {
    return (double)NAN;
  }
  if (x == 0.0 && y == 0.0) {
    return __builtin_signbit(x) ? y : x;
  }
  return x > y ? x : y;
}

static double lesser(double x, double y) {
  if (x != x || y != y) {
    return (double)NAN;
  }
  if (x == 0.0 && y == 0.0) {
    return __builtin_signbit(x) ? x : y;
  }
  return x < y ? x : y;
}

/* Math.imul (clause 21.3.2.20) of two Numbers ToUint32 gave: the low 32 bits of the product as an int32. */
static double product32(double x, double y) {
  const uint32_t a = x >= 0.0 && x <= 4294967295.0 ? (uint32_t)x : 0u;
  const uint32_t b = y >= 0.0 && y <= 4294967295.0 ? (uint32_t)y : 0u;
  const uint32_t p = a * b;
  return p >= 0x80000000u ? (double)p - 4294967296.0 : (double)p;
}

/* Math.hypot (clause 21.3.2.19) of two. */
static double hypotenuse(double x, double y) {
  GMATH_Hypot h;
  double d = (double)NAN;
  (void)gmath_hypot_init(&h);
  (void)gmath_hypot_add(&h, x);
  (void)gmath_hypot_add(&h, y);
  (void)gmath_hypot_result(&h, &d);
  return d;
}

/* ---- The functions ---------------------------------------------------------------------------------------------- */

GLECMA_KernelStatus glecma_kernel_math_abs(GLECMA_KernelCall * call) {
  return unary(call, gmath_fabs);
}

GLECMA_KernelStatus glecma_kernel_math_acos(GLECMA_KernelCall * call) {
  return unary(call, gmath_acos);
}

GLECMA_KernelStatus glecma_kernel_math_acosh(GLECMA_KernelCall * call) {
  return unary(call, gmath_acosh);
}

GLECMA_KernelStatus glecma_kernel_math_asin(GLECMA_KernelCall * call) {
  return unary(call, gmath_asin);
}

GLECMA_KernelStatus glecma_kernel_math_asinh(GLECMA_KernelCall * call) {
  return unary(call, gmath_asinh);
}

GLECMA_KernelStatus glecma_kernel_math_atan(GLECMA_KernelCall * call) {
  return unary(call, gmath_atan);
}

GLECMA_KernelStatus glecma_kernel_math_atanh(GLECMA_KernelCall * call) {
  return unary(call, gmath_atanh);
}

GLECMA_KernelStatus glecma_kernel_math_cbrt(GLECMA_KernelCall * call) {
  return unary(call, gmath_cbrt);
}

GLECMA_KernelStatus glecma_kernel_math_ceil(GLECMA_KernelCall * call) {
  return unary(call, gmath_ceil);
}

GLECMA_KernelStatus glecma_kernel_math_clz32(GLECMA_KernelCall * call) {
  return unary(call, leading_zeros);
}

GLECMA_KernelStatus glecma_kernel_math_cos(GLECMA_KernelCall * call) {
  return unary(call, gmath_cos);
}

GLECMA_KernelStatus glecma_kernel_math_cosh(GLECMA_KernelCall * call) {
  return unary(call, gmath_cosh);
}

GLECMA_KernelStatus glecma_kernel_math_exp(GLECMA_KernelCall * call) {
  return unary(call, gmath_exp);
}

GLECMA_KernelStatus glecma_kernel_math_expm1(GLECMA_KernelCall * call) {
  return unary(call, gmath_expm1);
}

GLECMA_KernelStatus glecma_kernel_math_floor(GLECMA_KernelCall * call) {
  return unary(call, gmath_floor);
}

GLECMA_KernelStatus glecma_kernel_math_fround(GLECMA_KernelCall * call) {
  return unary(call, to_binary32);
}

GLECMA_KernelStatus glecma_kernel_math_f16round(GLECMA_KernelCall * call) {
  return unary(call, to_binary16);
}

GLECMA_KernelStatus glecma_kernel_math_log(GLECMA_KernelCall * call) {
  return unary(call, gmath_log);
}

GLECMA_KernelStatus glecma_kernel_math_log1p(GLECMA_KernelCall * call) {
  return unary(call, gmath_log1p);
}

GLECMA_KernelStatus glecma_kernel_math_log10(GLECMA_KernelCall * call) {
  return unary(call, gmath_log10);
}

GLECMA_KernelStatus glecma_kernel_math_log2(GLECMA_KernelCall * call) {
  return unary(call, gmath_log2);
}

GLECMA_KernelStatus glecma_kernel_math_round(GLECMA_KernelCall * call) {
  return unary(call, round_half_up);
}

GLECMA_KernelStatus glecma_kernel_math_sign(GLECMA_KernelCall * call) {
  return unary(call, sign_of);
}

GLECMA_KernelStatus glecma_kernel_math_sin(GLECMA_KernelCall * call) {
  return unary(call, gmath_sin);
}

GLECMA_KernelStatus glecma_kernel_math_sinh(GLECMA_KernelCall * call) {
  return unary(call, gmath_sinh);
}

GLECMA_KernelStatus glecma_kernel_math_sqrt(GLECMA_KernelCall * call) {
  return unary(call, gmath_sqrt);
}

GLECMA_KernelStatus glecma_kernel_math_tan(GLECMA_KernelCall * call) {
  return unary(call, gmath_tan);
}

GLECMA_KernelStatus glecma_kernel_math_tanh(GLECMA_KernelCall * call) {
  return unary(call, gmath_tanh);
}

GLECMA_KernelStatus glecma_kernel_math_trunc(GLECMA_KernelCall * call) {
  return unary(call, gmath_trunc);
}

GLECMA_KernelStatus glecma_kernel_math_atan2(GLECMA_KernelCall * call) {
  return binary(call, gmath_atan2);
}

GLECMA_KernelStatus glecma_kernel_math_hypot(GLECMA_KernelCall * call) {
  return binary(call, hypotenuse);
}

GLECMA_KernelStatus glecma_kernel_math_imul(GLECMA_KernelCall * call) {
  return binary(call, product32);
}

GLECMA_KernelStatus glecma_kernel_math_max(GLECMA_KernelCall * call) {
  return binary(call, greater);
}

GLECMA_KernelStatus glecma_kernel_math_min(GLECMA_KernelCall * call) {
  return binary(call, lesser);
}

GLECMA_KernelStatus glecma_kernel_math_pow(GLECMA_KernelCall * call) {
  return binary(call, glecma_number_exponentiate);
}

/* ---- The accumulators --------------------------------------------------------------------------------------------- */

enum { PROGRESS_SUM = 16, PROGRESS_HYPOT };

/* The accumulator an operand is, as the kernel's result, or a new one of `bytes` zero bytes, which `math` defines as
 * the empty sum. NULL when it is refused. */
static void * accumulator(GLECMA_KernelCall * call, uint32_t kernel, size_t bytes) {
  GLECMA_Progress * p = glecma_progress_of(call->agent, operand(call, 0));
  if (p != NULL && p->kernel == kernel) {
    call->failure = glecma_handle_new(call->agent, operand(call, 0), &call->result, NULL);
    return call->failure == GLECMA_OK ? glecma_progress_bytes(p) : NULL;
  }
  call->failure = glecma_progress_new(call->agent, false, 0, bytes, &call->result, NULL);
  if (call->failure != GLECMA_OK) {
    return NULL;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, call->result, &v);
  p = glecma_progress_of(call->agent, v);
  p->kernel = kernel;
  return glecma_progress_bytes(p);
}

static const void * accumulated(const GLECMA_KernelCall * call, uint32_t kernel) {
  GLECMA_Progress * p = glecma_progress_of(call->agent, operand(call, 0));
  return p != NULL && p->kernel == kernel ? glecma_progress_bytes(p) : NULL;
}

/* math_sum_step(sum, x): Math.sumPrecise's sum with x added exactly; `sum` is what the last step answered, or
 * undefined for the empty sum. */
GLECMA_KernelStatus glecma_kernel_math_sum_step(GLECMA_KernelCall * call) {
  const GLECMA_Value x = operand(call, 1);
  if (call->argc != 2 || !glecma_value_is_number(x)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GMATH_Sum * sum = accumulator(call, PROGRESS_SUM, sizeof(GMATH_Sum));
  if (sum == NULL) {
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  (void)gmath_sum_add(sum, glecma_number_value(x));
  return GLECMA_KSTATUS_DONE;
}

/* math_sum_result(sum): the sum, rounded once; -0 for the empty one. */
GLECMA_KernelStatus glecma_kernel_math_sum_result(GLECMA_KernelCall * call) {
  const GMATH_Sum * sum = accumulated(call, PROGRESS_SUM);
  double d = -0.0;
  if (sum != NULL) {
    (void)gmath_sum_result(sum, &d);
  }
  return done(call, d);
}

/* math_hypot_step(sum, x) and math_hypot_result(sum): the same for Math.hypot of more than two arguments. */
GLECMA_KernelStatus glecma_kernel_math_hypot_step(GLECMA_KernelCall * call) {
  const GLECMA_Value x = operand(call, 1);
  if (call->argc != 2 || !glecma_value_is_number(x)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GMATH_Hypot * sum = accumulator(call, PROGRESS_HYPOT, sizeof(GMATH_Hypot));
  if (sum == NULL) {
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  (void)gmath_hypot_add(sum, glecma_number_value(x));
  return GLECMA_KSTATUS_DONE;
}

GLECMA_KernelStatus glecma_kernel_math_hypot_result(GLECMA_KernelCall * call) {
  const GMATH_Hypot * sum = accumulated(call, PROGRESS_HYPOT);
  double d = 0.0;
  if (sum != NULL) {
    (void)gmath_hypot_result(sum, &d);
  }
  return done(call, d);
}

/* math_random(): Math.random (clause 21.3.2.28), bound directly: the next draw of the current realm's generator. */
GLECMA_KernelStatus glecma_kernel_math_random(GLECMA_KernelCall * call) {
  // The handle first: a refusal of it after the draw would leave a draw out of the sequence.
  const GLECMA_KernelStatus status = done(call, 0.0);
  double d = 0.0;
  if (status != GLECMA_KSTATUS_DONE) {
    return status;
  }
  if (glecma_realm_random(call->agent, &d) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE; // no realm is current
  }
  (void)glecma_handle_set(call->agent, call->result, glecma_number(d));
  return status;
}

/* ---- The same functions on doubles ------------------------------------------------------------------------------ */

/* A kernel of Math and the function it applies: the built-in's call from a frame's slots computes with it, so that
 * one function answers both ways. */
typedef struct {
  GLECMA_KernelFn kernel;
  double (*unary)(double);
  double (*binary)(double, double);
} DoubleRow;

#define DOUBLE_KERNELS(U, B) \
  U(math_abs, gmath_fabs) \
  U(math_acos, gmath_acos) \
  U(math_acosh, gmath_acosh) \
  U(math_asin, gmath_asin) \
  U(math_asinh, gmath_asinh) \
  U(math_atan, gmath_atan) \
  U(math_atanh, gmath_atanh) \
  U(math_cbrt, gmath_cbrt) \
  U(math_ceil, gmath_ceil) \
  U(math_clz32, leading_zeros) \
  U(math_cos, gmath_cos) \
  U(math_cosh, gmath_cosh) \
  U(math_exp, gmath_exp) \
  U(math_expm1, gmath_expm1) \
  U(math_floor, gmath_floor) \
  U(math_fround, to_binary32) \
  U(math_f16round, to_binary16) \
  U(math_log, gmath_log) \
  U(math_log1p, gmath_log1p) \
  U(math_log10, gmath_log10) \
  U(math_log2, gmath_log2) \
  U(math_round, round_half_up) \
  U(math_sign, sign_of) \
  U(math_sin, gmath_sin) \
  U(math_sinh, gmath_sinh) \
  U(math_sqrt, gmath_sqrt) \
  U(math_tan, gmath_tan) \
  U(math_tanh, gmath_tanh) \
  U(math_trunc, gmath_trunc) \
  B(math_atan2, gmath_atan2) \
  B(math_hypot, hypotenuse) \
  B(math_imul, product32) \
  B(math_max, greater) \
  B(math_min, lesser) \
  B(math_pow, glecma_number_exponentiate)

static const DoubleRow double_rows[] = {
#define U(name, fn) {glecma_kernel_##name, fn, NULL},
#define B(name, fn) {glecma_kernel_##name, NULL, fn},
    DOUBLE_KERNELS(U, B)
#undef U
#undef B
};

bool glecma_math_on_doubles(GLECMA_KernelFn kernel, const double * x, uint32_t count, double * out) {
  for (size_t i = 0; i < sizeof(double_rows) / sizeof(double_rows[0]); i++) {
    if (double_rows[i].kernel == kernel) {
      if (count == 1u && double_rows[i].unary != NULL) {
        *out = double_rows[i].unary(x[0]);
        return true;
      }
      if (count == 2u && double_rows[i].binary != NULL) {
        *out = double_rows[i].binary(x[0], x[1]);
        return true;
      }
      return false;
    }
  }
  return false;
}
