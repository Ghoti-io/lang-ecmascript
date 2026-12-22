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
 * The kernels of Number and of the two number parsers (clauses 19.2.4, 19.2.5 and 21.1): the digits are `math`'s and
 * their arrangement is ECMA-262's, except for toLocaleString, whose arrangement is `math`'s number pattern applier
 * given the root locale's data, which the `locale` library holds. An operand has been converted by the unit that calls
 * the kernel; one of another type is not applicable.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "interp/convert.h"
#include "object/function.h"
#include "object/islots.h"
#include "string/str.h"

#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/locale/numbers.h>
#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/decimal.h>
#include <ghoti.io/math/number_format.h>

#include <math.h>
#include <string.h>

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (i < call->argc) {
    (void)glecma_handle_get(call->agent, call->args[i], &v);
  }
  return v;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, GLECMA_Value v) {
  call->failure = glecma_handle_new(call->agent, v, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus throw_code(GLECMA_KernelCall * call, uint32_t code) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (glecma_outcome_prepare(call->agent, &o, NULL) == GLECMA_OK &&
      glecma_throw_code(call->agent, &o, code, NULL, NULL) == GLECMA_OK) {
    return GLECMA_KSTATUS_THREW;
  }
  call->failure = GLECMA_ERR_OOM;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

static bool is_finite(double x) {
  return x - x == 0.0;
}

static const double NOT_A_NUMBER = (double)NAN;

/* ---- Predicates and thisNumberValue, bound directly as built-ins ----------------------------------------------- */

/* Number.isFinite (clause 21.1.2.2). */
GLECMA_KernelStatus glecma_kernel_number_is_finite(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  return done(call, glecma_value_from_bool(glecma_value_is_number(v) && is_finite(glecma_number_value(v))));
}

static bool is_integral(GLECMA_Value v) {
  return glecma_value_is_number(v) && is_finite(glecma_number_value(v)) &&
         gmath_trunc(glecma_number_value(v)) == glecma_number_value(v);
}

/* Number.isInteger (clause 21.1.2.3). */
GLECMA_KernelStatus glecma_kernel_number_is_integer(GLECMA_KernelCall * call) {
  return done(call, glecma_value_from_bool(is_integral(operand(call, 0))));
}

/* Number.isNaN (clause 21.1.2.4). */
GLECMA_KernelStatus glecma_kernel_number_is_nan(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  return done(call, glecma_value_from_bool(glecma_value_is_number(v) && glecma_number_value(v) != glecma_number_value(v)));
}

/* Number.isSafeInteger (clause 21.1.2.5). */
GLECMA_KernelStatus glecma_kernel_number_is_safe_integer(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  return done(call, glecma_value_from_bool(is_integral(v) && glecma_number_value(v) >= -9007199254740991.0 &&
                    glecma_number_value(v) <= 9007199254740991.0));
}

/* ThisNumberValue (clause 21.1.3.7.1), which is Number.prototype.valueOf. */
GLECMA_KernelStatus glecma_kernel_number_value_of(GLECMA_KernelCall * call) {
  GLECMA_Value v = operand(call, 0);
  if (glecma_value_is_object(v)) {
    GLECMA_Value slot = GLECMA_UNDEFINED;
    (void)glecma_islot_get(call->agent, v, GLECMA_ISLOT_NUMBER_DATA, &slot);
    v = slot;
  }
  return glecma_value_is_number(v) ? done(call, v) : throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
}

/* ThisBigIntValue (clause 21.2.3.4.1), which is BigInt.prototype.valueOf. */
GLECMA_KernelStatus glecma_kernel_bigint_value_of(GLECMA_KernelCall * call) {
  GLECMA_Value v = operand(call, 0);
  if (glecma_value_is_object(v)) {
    GLECMA_Value slot = GLECMA_UNDEFINED;
    (void)glecma_islot_get(call->agent, v, GLECMA_ISLOT_BIGINT_DATA, &slot);
    v = slot;
  }
  return glecma_value_is_bigint(v) ? done(call, v) : throw_code(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER);
}

/* ---- Reading a number (clauses 19.2.4 and 19.2.5) -------------------------------------------------------------- */

/* A stretch of a string as the bytes `math` reads: the string's own when it is held in eight bits, a copy otherwise. */
typedef struct Text {
  const char * bytes;
  char * copy; // of the agent's allocator, or NULL
  char small[64];
} Text;

/* The code units from `from` to `to`, every one of them ASCII. The bytes hold until the next allocation or poll, or
 * until the text is closed when `keep` asks for a copy. */
static bool text_open(GLECMA_Agent * agent, Text * t, GLECMA_Value string, uint32_t from, uint32_t to, bool keep) {
  const uint8_t * latin1 = keep ? NULL : glecma_string_value_latin1(string);
  t->copy = NULL;
  if (latin1 != NULL) {
    t->bytes = (const char *)latin1 + from;
    return true;
  }
  char * p = t->small;
  if (to - from > sizeof(t->small)) {
    p = t->copy = gcu_allocator_malloc(agent->allocator, to - from);
    if (p == NULL) {
      return false;
    }
  }
  for (uint32_t i = from; i < to; i++) {
    p[i - from] = (char)glecma_string_value_unit_at(string, i);
  }
  t->bytes = p;
  return true;
}

static void text_close(GLECMA_Agent * agent, Text * t) {
  if (t->copy != NULL) {
    gcu_allocator_free(agent->allocator, t->copy);
  }
}

static uint16_t unit(GLECMA_Value string, uint32_t i, uint32_t length) {
  return i < length ? glecma_string_value_unit_at(string, i) : 0;
}

static bool is_digit(uint16_t c) {
  return c >= '0' && c <= '9';
}

/* The end of the run of units of a class that starts at `i`, read in stretches of a poll interval by the caller. */
static uint32_t space_end(GLECMA_Value string, uint32_t i, uint32_t stop) {
  while (i < stop && glecma_unit_is_space(glecma_string_value_unit_at(string, i))) {
    i++;
  }
  return i;
}

static uint32_t digit_value(uint16_t c) {
  return is_digit(c) ? (uint32_t)(c - '0')
      : c >= 'a' && c <= 'z' ? (uint32_t)(c - 'a') + 10u
      : c >= 'A' && c <= 'Z' ? (uint32_t)(c - 'A') + 10u
                             : 99u;
}

static uint32_t digits_end(GLECMA_Value string, uint32_t i, uint32_t stop, uint32_t radix) {
  while (i < stop && digit_value(glecma_string_value_unit_at(string, i)) < radix) {
    i++;
  }
  return i;
}

/* The next stop of a scan at `i`: at most one poll interval on. */
static uint32_t stop_after(uint32_t i, uint32_t length) {
  return length - i > GLECMA_KERNEL_POLL_INTERVAL ? i + GLECMA_KERNEL_POLL_INTERVAL : length;
}

/* number_parse_float(string): parseFloat (clause 19.2.4) of a String: white space off the front, then the longest
 * prefix that is a StrDecimalLiteral, or NaN. */
GLECMA_KernelStatus glecma_kernel_number_parse_float(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value s = operand(call, 0);
  if (call->argc != 1 || !glecma_value_is_string(s)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t length = glecma_string_value_length(s);
  uint32_t start = 0;
  for (uint32_t next = 0;; start = next) {
    next = space_end(s, start, stop_after(start, length));
    if (!glecma_kernel_work(call, next - start)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    s = operand(call, 0);
    if (next == start) {
      break;
    }
  }
  uint32_t i = start;
  const bool negative = unit(s, i, length) == '-';
  if (negative || unit(s, i, length) == '+') {
    i++;
  }
  static const char infinity[8] = {'I', 'n', 'f', 'i', 'n', 'i', 't', 'y'};
  uint32_t same = 0;
  while (same < 8u && unit(s, i + same, length) == (uint16_t)infinity[same]) {
    same++;
  }
  if (same == 8u) {
    return done(call, glecma_number(negative ? -(double)INFINITY : (double)INFINITY));
  }
  // The extent of the literal: digits, a point and digits, an exponent when it is whole. `math` reads the same grammar;
  // the extent is found here, in stretches that poll, so that only the literal is handed over.
  uint32_t digits = 0;
  for (int part = 0; part < 3; part++) {
    uint32_t from = i;
    if (part == 1) {
      if (unit(s, i, length) != '.') {
        continue;
      }
      from = i + 1u;
    } else if (part == 2) {
      const uint16_t e = unit(s, i, length);
      if (digits == 0 || (e != 'e' && e != 'E')) {
        break;
      }
      from = i + 1u;
      if (unit(s, from, length) == '+' || unit(s, from, length) == '-') {
        from++;
      }
    }
    uint32_t end = from;
    for (uint32_t next = from;; end = next) {
      next = digits_end(s, end, stop_after(end, length), 10);
      if (!glecma_kernel_work(call, next - end)) {
        return GLECMA_KSTATUS_UNWIND;
      }
      s = operand(call, 0);
      if (next == end) {
        break;
      }
    }
    if (part == 2 && end == from) {
      break;
    }
    digits += part == 2 ? 0u : end - from;
    if (part != 1 || digits != 0) {
      i = end;
    }
  }
  if (digits == 0) {
    return done(call, glecma_number(NOT_A_NUMBER));
  }
  Text t;
  if (!text_open(agent, &t, s, start, i, false)) {
    call->failure = GLECMA_ERR_OOM;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  double value = NOT_A_NUMBER;
  const GMATH_Result m = gmath_decimal_parse(t.bytes, i - start, &value, NULL, NULL);
  text_close(agent, &t);
  if (m != GMATH_OK) {
    call->failure = GLECMA_ERR_INTERNAL;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  return done(call, glecma_number(value));
}

/* number_parse_int(string, radix): parseInt (clause 19.2.5) of a String and an int32. */
GLECMA_KernelStatus glecma_kernel_number_parse_int(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value s = operand(call, 0);
  const GLECMA_Value rv = operand(call, 1);
  if (call->argc != 2 || !glecma_value_is_string(s) || !glecma_value_is_number(rv)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t length = glecma_string_value_length(s);
  uint32_t i = 0;
  for (uint32_t next = 0;; i = next) {
    next = space_end(s, i, stop_after(i, length));
    if (!glecma_kernel_work(call, next - i)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    s = operand(call, 0);
    if (next == i) {
      break;
    }
  }
  const bool negative = unit(s, i, length) == '-';
  if (negative || unit(s, i, length) == '+') {
    i++;
  }
  double r = glecma_number_value(rv);
  if (r != 0.0 && !(r >= 2.0 && r <= 36.0)) {
    return done(call, glecma_number(NOT_A_NUMBER));
  }
  if ((r == 0.0 || r == 16.0) && unit(s, i, length) == '0' &&
      (unit(s, i + 1u, length) == 'x' || unit(s, i + 1u, length) == 'X')) {
    i += 2u;
    r = 16.0;
  }
  const uint32_t radix = r == 0.0 ? 10u : (uint32_t)r;
  uint32_t end = i;
  for (uint32_t next = i;; end = next) {
    next = digits_end(s, end, stop_after(end, length), radix);
    if (!glecma_kernel_work(call, next - end)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    s = operand(call, 0);
    if (next == end) {
      break;
    }
  }
  if (end == i) {
    return done(call, glecma_number(NOT_A_NUMBER));
  }
  Text t;
  if (!text_open(agent, &t, s, i, end, false)) {
    call->failure = GLECMA_ERR_OOM;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  double value = NOT_A_NUMBER;
  const GMATH_Result m = gmath_radix_to_double(t.bytes, end - i, radix, &value, NULL);
  text_close(agent, &t);
  if (m != GMATH_OK) {
    call->failure = GLECMA_ERR_INTERNAL;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  return done(call, glecma_number(negative ? -value : value));
}

/* ---- Writing a number (clauses 6.1.6.1.20 and 21.1.3) ---------------------------------------------------------- */

/* The longest text: Number::toString of the least subnormal in base 2 is "0." and 1,074 digits, and the greatest is
 * 1,024 digits; toFixed gives 21 digits, a point and 100 more. With a sign, all fit. */
#define TEXT_MAX 1100u

typedef struct Writer {
  size_t length;
  char text[TEXT_MAX];
} Writer;

static void put(Writer * w, char c) {
  if (w->length < TEXT_MAX) {
    w->text[w->length++] = c;
  }
}

static void put_run(Writer * w, const char * s, size_t n) {
  for (size_t i = 0; i < n; i++) {
    put(w, s[i]);
  }
}

static void put_zeros(Writer * w, int n) {
  for (int i = 0; i < n; i++) {
    put(w, '0');
  }
}

static GLECMA_KernelStatus written(GLECMA_KernelCall * call, const Writer * w) {
  call->failure =
      glecma_string_from_latin1(call->agent, (const uint8_t *)w->text, w->length, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* `length` digits times the radix to the power `exponent`, written with no exponent. */
static void put_positional(Writer * w, const char * digits, int length, int exponent) {
  const int point = length + exponent; // digits before the point
  if (exponent >= 0) {
    put_run(w, digits, (size_t)length);
    put_zeros(w, exponent);
  } else if (point > 0) {
    put_run(w, digits, (size_t)point);
    put(w, '.');
    put_run(w, digits + point, (size_t)(length - point));
  } else {
    put(w, '0');
    put(w, '.');
    put_zeros(w, -point);
    put_run(w, digits, (size_t)length);
  }
}

/* The same digits as one of them, the rest after a point, and the power of ten of the first. */
static void put_scientific(Writer * w, const char * digits, int length, int exponent) {
  int e = length + exponent - 1;
  put(w, digits[0]);
  if (length > 1) {
    put(w, '.');
    put_run(w, digits + 1, (size_t)(length - 1));
  }
  put(w, 'e');
  put(w, e < 0 ? '-' : '+');
  e = e < 0 ? -e : e;
  if (e >= 100) {
    put(w, (char)('0' + e / 100));
  }
  if (e >= 10) {
    put(w, (char)('0' + e / 10 % 10));
  }
  put(w, (char)('0' + e % 10));
}

/* The operands of a writer: a finite Number and a count within a range. */
static bool number_and_count(const GLECMA_KernelCall * call, double least, double most, double * x, unsigned * count) {
  const GLECMA_Value xv = operand(call, 0), nv = operand(call, 1);
  if (call->argc != 2 || !glecma_value_is_number(xv) || !glecma_value_is_number(nv) ||
      !is_finite(glecma_number_value(xv)) || !(glecma_number_value(nv) >= least && glecma_number_value(nv) <= most)) {
    return false;
  }
  *x = glecma_number_value(xv);
  *count = (unsigned)glecma_number_value(nv);
  return true;
}

/* number_to_radix(x, radix): Number::toString (clause 6.1.6.1.20) of a finite Number in a radix from 2 to 36: the
 * shortest digits that read back as x, never with an exponent. */
GLECMA_KernelStatus glecma_kernel_number_to_radix(GLECMA_KernelCall * call) {
  double x = 0.0;
  unsigned radix = 0;
  GMATH_RadixDigits d;
  if (!number_and_count(call, 2.0, 36.0, &x, &radix) || gmath_radix_shortest(x, radix, &d) != GMATH_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  Writer w = {0, {0}};
  if (x < 0.0) {
    put(&w, '-');
  }
  put_positional(&w, d.digits, (int)d.length, d.exponent);
  return written(call, &w);
}

/* number_to_fixed(x, f): Number.prototype.toFixed (clause 21.1.3.3) from step 10 on: a finite x below 10^21 in
 * magnitude, and 0 to 100 digits. */
GLECMA_KernelStatus glecma_kernel_number_to_fixed(GLECMA_KernelCall * call) {
  double x = 0.0;
  unsigned f = 0;
  GMATH_DecimalDigits d;
  if (!number_and_count(call, 0.0, GMATH_DECIMAL_MAX_FRACTION, &x, &f) || !(gmath_fabs(x) < 1e21) ||
      gmath_decimal_round_fraction(x, f, GMATH_DECIMAL_TIE_AWAY, &d) != GMATH_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  Writer w = {0, {0}};
  if (x < 0.0) {
    put(&w, '-');
  }
  put_positional(&w, d.digits, (int)d.length, d.exponent);
  return written(call, &w);
}

/* number_to_exponential(x, f): Number.prototype.toExponential (clause 21.1.3.2) from step 7 on: a finite x, and 0 to
 * 100 digits after the point, or `undefined` for as many as are needed. */
GLECMA_KernelStatus glecma_kernel_number_to_exponential(GLECMA_KernelCall * call) {
  const GLECMA_Value xv = operand(call, 0);
  double x = 0.0;
  unsigned f = 0;
  Writer w = {0, {0}};
  if (call->argc == 2 && glecma_value_is_undefined(operand(call, 1)) && glecma_value_is_number(xv)) {
    GMATH_Decimal d;
    x = glecma_number_value(xv);
    if (gmath_decimal_shortest(x, &d) != GMATH_OK) {
      return GLECMA_KSTATUS_NOT_APPLICABLE;
    }
    if (x < 0.0) {
      put(&w, '-');
    }
    put_scientific(&w, d.digits, (int)d.length, d.exponent);
    return written(call, &w);
  }
  GMATH_DecimalDigits d;
  if (!number_and_count(call, 0.0, GMATH_DECIMAL_MAX_FRACTION, &x, &f) ||
      gmath_decimal_round_significant(x, f + 1u, GMATH_DECIMAL_TIE_AWAY, &d) != GMATH_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (x < 0.0) {
    put(&w, '-');
  }
  put_scientific(&w, d.digits, (int)d.length, d.exponent);
  return written(call, &w);
}

/* number_to_precision(x, p): Number.prototype.toPrecision (clause 21.1.3.5) from step 7 on: a finite x, and 1 to 100
 * significant digits. */
GLECMA_KernelStatus glecma_kernel_number_to_precision(GLECMA_KernelCall * call) {
  double x = 0.0;
  unsigned p = 0;
  GMATH_DecimalDigits d;
  if (!number_and_count(call, 1.0, 100.0, &x, &p) ||
      gmath_decimal_round_significant(x, p, GMATH_DECIMAL_TIE_AWAY, &d) != GMATH_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  Writer w = {0, {0}};
  if (x < 0.0) {
    put(&w, '-');
  }
  const int e = (int)d.length + d.exponent - 1;
  if (e < -6 || e >= (int)p) {
    put_scientific(&w, d.digits, (int)d.length, d.exponent);
  } else {
    put_positional(&w, d.digits, (int)d.length, d.exponent);
  }
  return written(call, &w);
}

/* ---- The root locale's form (clauses 21.1.3.4 and 21.2.3.2) ----------------------------------------------------- */

/* The tokens of a pattern: the number, and up to this many literals and symbols around it. */
#define TOKENS_MAX 8u

/* The most code units a pattern's quoted literals are unquoted into. */
#define LITERALS_MAX 32u

/* A number format as `math` takes one, made of the data `locale` gives. */
typedef struct RootFormat {
  GMATH_NumberFormat format;
  GMATH_NumberToken positive[TOKENS_MAX], negative[TOKENS_MAX + 1u];
  uint16_t literals[LITERALS_MAX];
} RootFormat;

static GMATH_NumberText text_of(const GLOC_String * s) {
  GMATH_NumberText t = {s->units, s->length};
  return t;
}

/* The tokens of an LDML decimal pattern with one part: its number, and before and after it literals, quoted or not,
 * and the sign and percent symbols. False for a pattern this does not read (a second part, a currency), which no
 * decimal pattern of the root locale is; a test holds the data to it. */
static bool pattern_tokens(const GLOC_String * pattern, RootFormat * f, size_t * count) {
  size_t n = 0, literal = 0;
  bool number = false, in_number = false, quoted = false;
  for (size_t i = 0; i < pattern->length; i++) {
    const uint16_t c = pattern->units[i];
    if (!quoted && (c == '#' || c == ',' || c == '.' || c == '0')) {
      if (number && !in_number) {
        return false;
      }
      if (!number) {
        if (n == TOKENS_MAX) {
          return false;
        }
        f->positive[n++].type = GMATH_TOKEN_NUMBER;
      }
      number = in_number = true;
      continue;
    }
    in_number = false;
    if (c == '\'') {
      if (i + 1u < pattern->length && pattern->units[i + 1u] == '\'') {
        i++; // two quotes are one, inside a quoted run or not
      } else {
        quoted = !quoted;
        continue;
      }
    } else if (!quoted && (c == ';' || c == 0xA4 || c == '@' || c == 'E' || c == '*' || (c >= '1' && c <= '9'))) {
      return false;
    }
    if (n == TOKENS_MAX || literal == LITERALS_MAX) {
      return false;
    }
    const bool plain = quoted || c == '\'';
    if (!plain && (c == '-' || c == '+' || c == '%')) {
      f->positive[n++].type = c == '-' ? GMATH_TOKEN_MINUS_SIGN : c == '+' ? GMATH_TOKEN_PLUS_SIGN
                                                                          : GMATH_TOKEN_PERCENT_SIGN;
      continue;
    }
    f->literals[literal] = c;
    f->positive[n].type = GMATH_TOKEN_LITERAL;
    f->positive[n].text.data = &f->literals[literal++];
    f->positive[n++].text.length = 1;
  }
  *count = n;
  return number && !quoted;
}

/* The format of a data set: its decimal pattern, with the minus sign before it for a negative number, which is what an
 * LDML pattern of one part means. */
static bool root_format(const GLOC_NumberData * data, RootFormat * f) {
  size_t count = 0;
  memset(f, 0, sizeof(*f));
  if (data == NULL || !pattern_tokens(&data->decimal_pattern, f, &count)) {
    return false;
  }
  f->negative[0].type = GMATH_TOKEN_MINUS_SIGN;
  memcpy(f->negative + 1, f->positive, count * sizeof(f->positive[0]));
  f->format.encoding = GMATH_ENCODING_UTF16;
  f->format.positive.tokens = f->positive;
  f->format.positive.count = count;
  f->format.negative.tokens = f->negative;
  f->format.negative.count = count + 1u;
  f->format.decimal = text_of(&data->decimal);
  f->format.group = text_of(&data->group);
  f->format.minus_sign = text_of(&data->minus_sign);
  f->format.plus_sign = text_of(&data->plus_sign);
  f->format.percent_sign = text_of(&data->percent_sign);
  f->format.approximately_sign = text_of(&data->approximately_sign);
  f->format.exponent_separator = text_of(&data->exponential);
  f->format.nan = text_of(&data->nan);
  f->format.infinity = text_of(&data->infinity);
  memcpy(f->format.digits, data->digits, sizeof(f->format.digits));
  f->format.primary_grouping = data->primary_grouping;
  f->format.secondary_grouping = data->secondary_grouping;
  f->format.minimum_grouping_digits = data->minimum_grouping_digits;
  return true;
}

/* number_format_pattern(x): Number.prototype.toLocaleString (clause 21.1.3.4): the root locale's default decimal form,
 * which is ECMA-402's for the locale `und` with default options. */
GLECMA_KernelStatus glecma_kernel_number_format_pattern(GLECMA_KernelCall * call) {
  const GLECMA_Value v = operand(call, 0);
  RootFormat f;
  GMATH_Decimal storage;
  GMATH_NumberValue value;
  uint16_t text[640]; // 309 digits, 102 separators and a fraction of three
  size_t length = 0, parts = 0;
  if (call->argc != 1 || !glecma_value_is_number(v)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!root_format(gloc_root_number_data(NULL), &f) ||
      gmath_number_value_default(glecma_number_value(v), &storage, &value) != GMATH_OK ||
      gmath_number_format(&f.format, &value, text, sizeof(text) / sizeof(text[0]), &length, NULL, 0, &parts) !=
          GMATH_OK) {
    call->failure = GLECMA_ERR_INTERNAL;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  call->failure = glecma_string_from_utf16(call->agent, text, length, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* bigint_format_pattern(digits): BigInt.prototype.toLocaleString (clause 21.2.3.2) of the BigInt whose decimal text is
 * the String `digits`: the same form. The text is written once to be measured and once into the string, a piece at a
 * time. A text past the string cap is a RangeError. */
GLECMA_KernelStatus glecma_kernel_bigint_format_pattern(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Value s = operand(call, 0);
  RootFormat f;
  if (call->argc != 1 || !glecma_value_is_string(s) || glecma_string_value_length(s) == 0) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t n = glecma_string_value_length(s);
  const uint32_t sign = glecma_string_value_unit_at(s, 0) == '-' ? 1u : 0u;
  if (sign == n) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  Text t;
  if (!text_open(agent, &t, s, sign, n, true)) {
    call->failure = GLECMA_ERR_OOM;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  const GMATH_NumberValue value = {GMATH_NUMBER_FINITE, sign != 0, t.bytes, n - sign, 0, 1, 0};
  GLECMA_KernelStatus status = GLECMA_KSTATUS_DONE;
  uint64_t total = 0;
  bool wide = false;
  const bool have_format = root_format(gloc_root_number_data(NULL), &f);
  for (int pass = 0; pass < 2 && status == GLECMA_KSTATUS_DONE; pass++) {
    GMATH_NumberWriter w;
    GMATH_NumberPiece piece = {GMATH_PART_LITERAL, 0, false};
    uint16_t units[256];
    uint64_t at = 0;
    if (!have_format || gmath_number_format_begin(&w, &f.format, &value) != GMATH_OK) {
      status = GLECMA_KSTATUS_NOT_APPLICABLE; // the string is no integer's digits
      break;
    }
    if (pass == 1) {
      call->failure = glecma_string_new_space(agent, (size_t)total, wide, &call->result, NULL);
      if (call->failure != GLECMA_OK) {
        status = call->failure == GLECMA_ERR_LIMIT ? throw_code(call, GLECMA_ERROR_CODE_STRING_LENGTH)
                                                   : GLECMA_KSTATUS_RETRY_MEMORY;
        break;
      }
    }
    do {
      if (gmath_number_format_next(&w, units, sizeof(units) / sizeof(units[0]), &piece) != GMATH_OK) {
        call->failure = GLECMA_ERR_INTERNAL;
        status = GLECMA_KSTATUS_RETRY_MEMORY;
        break;
      }
      if (pass == 0) {
        for (size_t i = 0; i < piece.length; i++) {
          wide = wide || units[i] > 0xFFu;
        }
        total += piece.length;
      } else {
        GLECMA_Value out = GLECMA_UNDEFINED;
        (void)glecma_handle_get(agent, call->result, &out);
        glecma_string_write_utf16(out, (uint32_t)at, units, piece.length);
        at += piece.length;
      }
      if (!glecma_kernel_work(call, piece.length)) {
        status = GLECMA_KSTATUS_UNWIND;
        break;
      }
    } while (piece.length != 0);
  }
  text_close(agent, &t);
  return status;
}
