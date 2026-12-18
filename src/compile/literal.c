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
 * Numeric literal values from `math`. See literal.h.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "compile/literal.h"

#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/math/bigint.h>
#include <ghoti.io/math/decimal.h>

#include <string.h>

/* The literal's characters without separators, as ASCII, in memory of the allocator's.
 * A character that is not ASCII is not a literal's. */
static GLECMA_Result ascii(const GLECMA_Allocator * allocator, const uint16_t * text, size_t length,
    char ** out, size_t * out_length) {
  char * buffer = gcu_allocator_malloc(allocator, length + 1u);
  if (buffer == NULL) {
    return GLECMA_ERR_OOM;
  }
  size_t n = 0;
  for (size_t i = 0; i < length; i++) {
    if (text[i] == '_') {
      continue;
    }
    if (text[i] >= 0x80u) {
      gcu_allocator_free(allocator, buffer);
      return GLECMA_ERR_INVALID;
    }
    buffer[n++] = (char)text[i];
  }
  buffer[n] = '\0';
  *out = buffer;
  *out_length = n;
  return GLECMA_OK;
}

/* The radix a prefix names, and the length of the prefix: 0 for none. */
static unsigned prefix_radix(const char * s, size_t n, size_t * prefix) {
  *prefix = 0;
  if (n >= 2 && s[0] == '0') {
    switch (s[1]) {
    case 'x': case 'X': *prefix = 2; return 16;
    case 'o': case 'O': *prefix = 2; return 8;
    case 'b': case 'B': *prefix = 2; return 2;
    default: break;
    }
  }
  return 10;
}

GLECMA_Result glecma_literal_number(const GLECMA_Allocator * allocator, const uint16_t * text, size_t length,
    bool legacy_octal, bool non_octal_decimal, double * out) {
  char * s;
  size_t n;
  GLECMA_Result r = ascii(allocator, text, length, &s, &n);
  if (r != GLECMA_OK) {
    return r;
  }
  GMATH_Result m;
  size_t prefix;
  unsigned radix = prefix_radix(s, n, &prefix);
  if (n == 0) {
    m = GMATH_ERR_INVALID;
  } else if (radix != 10) {
    m = n > prefix ? gmath_radix_to_double(s + prefix, n - prefix, radix, out, NULL) : GMATH_ERR_INVALID;
  } else if (legacy_octal && !non_octal_decimal) {
    m = gmath_radix_to_double(s, n, 8, out, NULL);
  } else {
    size_t consumed = 0;
    m = gmath_decimal_parse(s, n, out, &consumed, NULL);
    if (m == GMATH_OK && consumed != n) {
      m = GMATH_ERR_INVALID;
    }
  }
  gcu_allocator_free(allocator, s);
  return m == GMATH_OK ? GLECMA_OK : GLECMA_ERR_INVALID;
}

GLECMA_Result glecma_literal_bigint(const GLECMA_Allocator * allocator, const uint16_t * text, size_t length,
    uint32_t ** out_words, uint32_t * out_count) {
  char * s;
  size_t n;
  GLECMA_Result r = ascii(allocator, text, length, &s, &n);
  if (r != GLECMA_OK) {
    return r;
  }
  if (n < 2 || s[n - 1u] != 'n') {
    gcu_allocator_free(allocator, s);
    return GLECMA_ERR_INVALID;
  }
  n--;
  size_t prefix;
  unsigned radix = prefix_radix(s, n, &prefix);
  const char * digits = s + prefix;
  size_t count = n - prefix;
  if (count == 0) {
    gcu_allocator_free(allocator, s);
    return GLECMA_ERR_INVALID;
  }
  uint64_t max_bits = (uint64_t)count * 4u + 64u;
  if (max_bits > GMATH_INT_BITS_MAX) {
    max_bits = GMATH_INT_BITS_MAX;
  }
  size_t limbs = 0, scratch_limbs = 0;
  GMATH_Result m = gmath_int_from_digits_size(digits, count, radix, max_bits, &limbs, &scratch_limbs);
  GMATH_Limb * words = NULL;
  GMATH_Limb * scratch = NULL;
  GLECMA_Result result = GLECMA_ERR_INVALID;
  if (m == GMATH_OK) {
    words = gcu_allocator_malloc(allocator, (limbs != 0 ? limbs : 1u) * sizeof(GMATH_Limb));
    scratch = scratch_limbs != 0 ? gcu_allocator_malloc(allocator, scratch_limbs * sizeof(GMATH_Limb)) : NULL;
    if (words == NULL || (scratch_limbs != 0 && scratch == NULL)) {
      result = GLECMA_ERR_OOM;
    } else {
      GMATH_IntBuf buf = {words, limbs, 0, false};
      m = gmath_int_from_digits(digits, count, radix, false, max_bits, &buf, scratch, scratch_limbs);
      if (m == GMATH_OK) {
        *out_words = words;
        *out_count = (uint32_t)buf.count;
        words = NULL;
        result = GLECMA_OK;
      }
    }
  }
  gcu_allocator_free(allocator, scratch);
  gcu_allocator_free(allocator, words);
  gcu_allocator_free(allocator, s);
  return result;
}
