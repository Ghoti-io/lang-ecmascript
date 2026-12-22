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
 * The value word's codec, the Number constructor and the Number comparisons.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "value/value.h"

#include <float.h>

// A Number's arithmetic is binary64 arithmetic: a target that computes a `double` in a wider format (the x87 stack of
// 32-bit x86 without -mfpmath=sse) rounds twice and gives other bits. 1 widens only a `float`.
_Static_assert(FLT_EVAL_METHOD == 0 || FLT_EVAL_METHOD == 1, "a double is computed as a double");

// The spare tag is reserved and nothing builds on it: it lies outside the
// reference tag test (so a word with it would never be traced) and outside
// the Number range, and no constructor here makes it.
_Static_assert((GLECMA_TAG_SPARE << GLECMA_VALUE_TAG_SHIFT & GLECMA_VALUE_REFERENCE_BITS) !=
        GLECMA_VALUE_REFERENCE_BITS,
    "the spare tag must not pass the reference tag test");
_Static_assert(GLECMA_TAG_SPARE == GLECMA_TAG_MISC + 1 && GLECMA_TAG_SPARE + 1 == GLECMA_TAG_OBJECT,
    "the spare tag is the one tag between the immediates and the references");
// The reference tag test is one mask compare that exactly the four reference
// tags pass.
_Static_assert((GLECMA_TAG_OBJECT << GLECMA_VALUE_TAG_SHIFT) == GLECMA_VALUE_REFERENCE_BITS,
    "the first reference tag is the test's bits");
_Static_assert(GLECMA_TAG_BIGINT == UINT64_C(0xFFFF), "the last reference tag is the last tag");
// The canonical NaN is a double, below every tag, and the pattern below the
// first tag (some hardware's default NaN) is not a tag.
_Static_assert(GLECMA_VALUE_CANONICAL_NAN < GLECMA_VALUE_FIRST_TAGGED, "the canonical NaN is a double");
_Static_assert(GLECMA_TAG_INT32 == UINT64_C(0xFFF9), "0xFFF8 is never a tag");
_Static_assert(GLECMA_VALUE_ADDRESS_MASK == (UINT64_C(1) << GLECMA_VALUE_ADDRESS_BITS) - 1,
    "the address mask is the address bits");

const GRCORE_ValueCodec glecma_value_codec = {
    .tag_mask = GLECMA_VALUE_REFERENCE_BITS,
    .tag_value = GLECMA_VALUE_REFERENCE_BITS,
    .mask = GLECMA_VALUE_ADDRESS_MASK,
    .shift = 0,
    .base = 0,
};

// The test instrument that forces the int32 form off. Written only while no
// other thread uses the library (value.h says so), read on every Number made.
static bool int32_form = true;

bool glecma_value_int32_form(void) {
  return int32_form;
}

void glecma_value_set_int32_form(bool on) {
  int32_form = on;
}

GLECMA_Value glecma_number(double d) {
  if (d != d) {
    return GLECMA_VALUE_CANONICAL_NAN;
  }
  // In range and integral, and not -0 (a zero whose sign bit is set; read from
  // the bits, because mingw's signbit() converts to float, which the build
  // refuses). The range test comes first: converting a double outside int32
  // range is undefined.
  if (int32_form && d >= -2147483648.0 && d <= 2147483647.0) {
    int32_t i = (int32_t)d;
    if ((double)i == d && !(i == 0 && glecma_double_bits(d) >> 63 != 0)) {
      return glecma_value_tagged(GLECMA_TAG_INT32, (uint32_t)i);
    }
  }
  return glecma_double_bits(d);
}

GLECMA_Value glecma_number_from_int32(int32_t i) {
  if (int32_form) {
    return glecma_value_tagged(GLECMA_TAG_INT32, (uint32_t)i);
  }
  return glecma_double_bits((double)i);
}

bool glecma_number_equal(GLECMA_Value x, GLECMA_Value y) {
  if (glecma_value_is_int32(x) && glecma_value_is_int32(y)) {
    return x == y;
  }
  return glecma_number_value(x) == glecma_number_value(y);
}

bool glecma_number_same_value(GLECMA_Value x, GLECMA_Value y) {
  if (glecma_value_is_int32(x) && glecma_value_is_int32(y)) {
    return x == y;
  }
  double a = glecma_number_value(x);
  double b = glecma_number_value(y);
  if (a != a) {
    return b != b;
  }
  // Equal doubles with different bits are only the two zeros.
  return glecma_double_bits(a) == glecma_double_bits(b);
}

bool glecma_number_same_value_zero(GLECMA_Value x, GLECMA_Value y) {
  if (glecma_value_is_int32(x) && glecma_value_is_int32(y)) {
    return x == y;
  }
  double a = glecma_number_value(x);
  double b = glecma_number_value(y);
  if (a != a) {
    return b != b;
  }
  return a == b;
}
