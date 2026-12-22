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
 * The C fast paths of the conversions. See convert.h.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/convert.h"

#include "bigint/bigint.h"
#include "key/key.h"
#include "object/host.h"
#include "object/methods.h"
#include "string/str.h"

#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/decimal.h>
#include <ghoti.io/math/elementary.h>

#include <math.h>
#include <string.h>

/* ---- Exponentiation ------------------------------------------------------------------------ */

double glecma_number_exponentiate(double base, double exponent) {
  if (exponent != exponent || (gmath_fabs(exponent) == (double)INFINITY && gmath_fabs(base) == 1.0)) {
    return (double)NAN;
  }
  return gmath_pow(base, exponent);
}

/* ---- Number to String ---------------------------------------------------------------------- */

GLECMA_Result glecma_number_to_string(GLECMA_Agent * agent, double d, GLECMA_Handle * out, GLECMA_Failure * failure) {
  char text[48];
  size_t n = 0;
  if (isnan(d)) {
    memcpy(text, "NaN", 3);
    n = 3;
  } else if (d == 0.0) {
    text[n++] = '0';
  } else if (isinf(d)) {
    if (d < 0) {
      text[n++] = '-';
    }
    memcpy(text + n, "Infinity", 8);
    n += 8;
  } else {
    GMATH_Decimal dec;
    if (d < 0) {
      text[n++] = '-';
      d = -d;
    }
    if (gmath_decimal_shortest(d, &dec) != GMATH_OK) {
      return glecma_string_from_latin1(agent, (const uint8_t *)"NaN", 3, out, failure);
    }
    int k = (int)dec.length;
    int e = dec.exponent + k; // the position of the decimal point: value = 0.DIGITS * 10^e
    if (k <= e && e <= 21) {
      memcpy(text + n, dec.digits, (size_t)k);
      n += (size_t)k;
      for (int i = 0; i < e - k; i++) {
        text[n++] = '0';
      }
    } else if (0 < e && e <= 21) {
      memcpy(text + n, dec.digits, (size_t)e);
      n += (size_t)e;
      text[n++] = '.';
      memcpy(text + n, dec.digits + e, (size_t)(k - e));
      n += (size_t)(k - e);
    } else if (-6 < e && e <= 0) {
      text[n++] = '0';
      text[n++] = '.';
      for (int i = 0; i < -e; i++) {
        text[n++] = '0';
      }
      memcpy(text + n, dec.digits, (size_t)k);
      n += (size_t)k;
    } else {
      text[n++] = dec.digits[0];
      if (k > 1) {
        text[n++] = '.';
        memcpy(text + n, dec.digits + 1, (size_t)(k - 1));
        n += (size_t)(k - 1);
      }
      text[n++] = 'e';
      int x = e - 1;
      text[n++] = x < 0 ? '-' : '+';
      if (x < 0) {
        x = -x;
      }
      char rev[8];
      int c = 0;
      do {
        rev[c++] = (char)('0' + x % 10);
        x /= 10;
      } while (x > 0);
      while (c > 0) {
        text[n++] = rev[--c];
      }
    }
  }
  return glecma_string_from_latin1(agent, (const uint8_t *)text, n, out, failure);
}

/* ---- String to Number ---------------------------------------------------------------------- */

bool glecma_unit_is_space(uint16_t c) {
  switch (c) {
  case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x20: case 0xA0: case 0x1680: case 0x2028:
  case 0x2029: case 0x202F: case 0x205F: case 0x3000: case 0xFEFF:
    return true;
  default:
    return c >= 0x2000 && c <= 0x200A;
  }
}

/* The digits of a numeral as they are read, in a buffer of fixed size. No double and no point halfway between two
 * neighbors has more than 767 significant decimal digits, so past DIGITS_KEPT of them all that can matter is whether one
 * is not zero, which a last digit 1 stands for. A numeral of any length is so read exactly and without an allocation. */
#define DIGITS_KEPT 800u

typedef struct Digits {
  char kept[DIGITS_KEPT + 1u];
  size_t count;
  int64_t scale; // the value is the kept digits times the radix to this power
  bool any;      // a digit was read, a leading zero among them
  bool more;     // a digit that was not kept is not zero
} Digits;

static void take_digit(Digits * d, char c, bool fraction) {
  d->any = true;
  if (d->count == 0 && c == '0') {
    d->scale -= fraction;
  } else if (d->count < DIGITS_KEPT) {
    d->kept[d->count++] = c;
    d->scale -= fraction;
  } else {
    d->more = d->more || c != '0';
    d->scale += !fraction;
  }
}

static void end_digits(Digits * d) {
  if (d->more) {
    d->kept[d->count++] = '1';
    d->scale--;
  }
}

/* NonDecimalIntegerLiteral's digits, from `i` to `end`, in a radix of 2^bits. */
static double radix_text_to_number(GLECMA_Value s, uint32_t i, uint32_t end, unsigned bits) {
  Digits d;
  d.count = 0;
  d.scale = 0;
  d.any = d.more = false;
  for (; i < end; i++) {
    const uint16_t c = glecma_string_value_unit_at(s, i);
    const int v = c >= '0' && c <= '9' ? c - '0'
        : c >= 'a' && c <= 'f'         ? c - 'a' + 10
        : c >= 'A' && c <= 'F'         ? c - 'A' + 10
                                       : 16;
    if (v >= 1 << bits) {
      return (double)NAN;
    }
    take_digit(&d, (char)c, false);
  }
  end_digits(&d);
  double value = 0.0;
  if (!d.any || (d.count != 0 && gmath_radix_to_double(d.kept, d.count, 1u << bits, &value, NULL) != GMATH_OK)) {
    return (double)NAN;
  }
  // What was dropped is a power of two, so the product is exact; 800 digits and one more are past 2^800 already.
  return d.scale == 0 || d.count == 0 ? value : d.scale >= 1024 ? (double)INFINITY : gmath_scalbn(value, (int)d.scale * (int)bits);
}

double glecma_string_to_number(GLECMA_Value s) {
  uint32_t i = 0, end = glecma_string_value_length(s);
  while (i < end && glecma_unit_is_space(glecma_string_value_unit_at(s, i))) {
    i++;
  }
  while (end > i && glecma_unit_is_space(glecma_string_value_unit_at(s, end - 1u))) {
    end--;
  }
  if (i == end) {
    return 0.0;
  }
  uint16_t c = glecma_string_value_unit_at(s, i);
  if (c == '0' && end - i > 2u) {
    const uint16_t x = glecma_string_value_unit_at(s, i + 1u) | 0x20u;
    if (x == 'x' || x == 'o' || x == 'b') {
      return radix_text_to_number(s, i + 2u, end, x == 'x' ? 4u : x == 'o' ? 3u : 1u);
    }
  }
  const bool negative = c == '-';
  if (negative || c == '+') {
    i++;
  }
  static const char infinity[8] = {'I', 'n', 'f', 'i', 'n', 'i', 't', 'y'};
  if (end - i == 8u) {
    uint32_t same = 0;
    while (same < 8u && glecma_string_value_unit_at(s, i + same) == (uint16_t)infinity[same]) {
      same++;
    }
    if (same == 8u) {
      return negative ? -(double)INFINITY : (double)INFINITY;
    }
  }
  // StrUnsignedDecimalLiteral: digits with at most one point among or beside them, then an exponent.
  Digits d;
  d.count = 0;
  d.scale = 0;
  d.any = d.more = false;
  bool fraction = false;
  for (; i < end; i++) {
    c = glecma_string_value_unit_at(s, i);
    if (c >= '0' && c <= '9') {
      take_digit(&d, (char)c, fraction);
    } else if (c == '.' && !fraction) {
      fraction = true;
    } else {
      break;
    }
  }
  if (!d.any) {
    return (double)NAN;
  }
  if (i < end) {
    if (c != 'e' && c != 'E') {
      return (double)NAN;
    }
    i++;
    bool below = false;
    if (i < end && (glecma_string_value_unit_at(s, i) == '-' || glecma_string_value_unit_at(s, i) == '+')) {
      below = glecma_string_value_unit_at(s, i) == '-';
      i++;
    }
    if (i == end) {
      return (double)NAN;
    }
    // Held at a bound no scale of a string's digits can bring back into a double's range.
    int64_t exponent = 0;
    for (; i < end; i++) {
      c = glecma_string_value_unit_at(s, i);
      if (c < '0' || c > '9') {
        return (double)NAN;
      }
      exponent = exponent < INT64_C(1000000000000) ? exponent * 10 + (c - '0') : exponent;
    }
    d.scale += below ? -exponent : exponent;
  }
  end_digits(&d);
  double value = negative ? -0.0 : 0.0;
  if (d.count != 0 && gmath_decimal_to_double(negative, d.kept, d.count, d.scale, &value, NULL) != GMATH_OK) {
    return (double)NAN;
  }
  return value;
}

/* ---- The fast paths ------------------------------------------------------------------------ */

GLECMA_ConvStatus glecma_fast_to_primitive(GLECMA_Value v, GLECMA_Value * out) {
  if (glecma_value_is_object(v)) {
    return GLECMA_CONV_DECLINED;
  }
  *out = v;
  return GLECMA_CONV_DONE;
}

GLECMA_ConvStatus glecma_fast_to_number(GLECMA_Value v, double * out) {
  if (glecma_value_is_number(v)) {
    *out = glecma_number_value(v);
  } else if (glecma_value_is_undefined(v)) {
    *out = (double)NAN;
  } else if (glecma_value_is_null(v) || v == GLECMA_FALSE) {
    *out = 0.0;
  } else if (v == GLECMA_TRUE) {
    *out = 1.0;
  } else if (glecma_value_is_string(v)) {
    *out = glecma_string_to_number(v);
  } else if (glecma_value_is_symbol(v) || glecma_value_is_bigint(v)) {
    return GLECMA_CONV_TYPE_ERROR;
  } else {
    return GLECMA_CONV_DECLINED;
  }
  return GLECMA_CONV_DONE;
}

GLECMA_Result glecma_fast_to_string(GLECMA_Agent * agent, GLECMA_Value v, GLECMA_Handle * out,
    GLECMA_ConvStatus * status, GLECMA_Failure * failure) {
  *status = GLECMA_CONV_DONE;
  const char * fixed = NULL;
  if (glecma_value_is_string(v)) {
    return glecma_handle_new(agent, v, out, failure);
  } else if (glecma_value_is_number(v)) {
    return glecma_number_to_string(agent, glecma_number_value(v), out, failure);
  } else if (glecma_value_is_undefined(v)) {
    fixed = "undefined";
  } else if (glecma_value_is_null(v)) {
    fixed = "null";
  } else if (v == GLECMA_TRUE) {
    fixed = "true";
  } else if (v == GLECMA_FALSE) {
    fixed = "false";
  } else if (glecma_value_is_symbol(v)) {
    *status = GLECMA_CONV_TYPE_ERROR;
    return GLECMA_OK;
  } else {
    *status = GLECMA_CONV_DECLINED; // an object, or a BigInt (its digits arrive with the BigInt operators)
    return GLECMA_OK;
  }
  return glecma_string_from_latin1(agent, (const uint8_t *)fixed, strlen(fixed), out, failure);
}

GLECMA_Result glecma_fast_to_property_key(GLECMA_Agent * agent, GLECMA_Value v, GLECMA_Handle * out,
    GLECMA_ConvStatus * status, GLECMA_Failure * failure) {
  *status = GLECMA_CONV_DONE;
  if (glecma_value_is_symbol(v)) {
    GLECMA_Handle h;
    GLECMA_Result r = glecma_handle_new(agent, v, &h, failure);
    return r == GLECMA_OK ? glecma_key_from_symbol(agent, h, out, failure) : r;
  }
  if (glecma_value_is_number(v)) {
    double d = glecma_number_value(v);
    if (d >= 0.0 && d < 9007199254740992.0 && d == floor(d)) {
      return glecma_key_from_uint64(agent, (uint64_t)d, out, failure);
    }
  }
  GLECMA_Handle s;
  GLECMA_Result r = glecma_fast_to_string(agent, v, &s, status, failure);
  if (r != GLECMA_OK || *status != GLECMA_CONV_DONE) {
    return r;
  }
  return glecma_key_from_string(agent, s, out, failure);
}

/* One field of a descriptor object: found as an own data property of the object or of an ordinary prototype. */
static GLECMA_Result read_field(GLECMA_Agent * agent, GLECMA_Handle object, const char * name, bool * found,
    GLECMA_Handle * value, GLECMA_ConvStatus * status, GLECMA_Failure * failure) {
  GLECMA_Handle key;
  GLECMA_Result r = glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &key, failure);
  GLECMA_Handle cur = object;
  *found = false;
  for (;;) {
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Value cv = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, cur, &cv);
    if (!glecma_value_is_object(cv) || glecma_methods_of(agent, cv) != glecma_ordinary_methods()) {
      *status = GLECMA_CONV_DECLINED;
      return GLECMA_OK;
    }
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
    r = glecma_outcome_prepare(agent, &o, failure);
    if (r == GLECMA_OK) {
      r = glecma_desc_prepare(agent, &d, failure);
    }
    if (r == GLECMA_OK) {
      r = glecma_ordinary_get_own_property(agent, cur, key, &d, &o, failure);
    }
    if (r != GLECMA_OK) {
      return r;
    }
    if (o.completion != GLECMA_DONE) {
      *status = GLECMA_CONV_DECLINED;
      return GLECMA_OK;
    }
    if (o.boolean) {
      if (glecma_desc_is_accessor(&d)) {
        *status = GLECMA_CONV_DECLINED;
        return GLECMA_OK;
      }
      *found = true;
      *value = d.value;
      return GLECMA_OK;
    }
    GLECMA_Outcome po = GLECMA_OUTCOME_INIT;
    r = glecma_outcome_prepare(agent, &po, failure);
    if (r == GLECMA_OK) {
      r = glecma_ordinary_get_prototype_of(agent, cur, &po, failure);
    }
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Value pv = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, po.value, &pv);
    if (!glecma_value_is_object(pv)) {
      return GLECMA_OK;
    }
    cur = po.value;
    r = GLECMA_OK;
  }
}

static bool to_bool(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (glecma_value_is_undefined(v) || glecma_value_is_null(v) || v == GLECMA_FALSE) {
    return false;
  }
  if (glecma_value_is_number(v)) {
    double d = glecma_number_value(v);
    return !(d == 0 || isnan(d));
  }
  if (glecma_value_is_string(v)) {
    return glecma_string_value_length(v) != 0;
  }
  if (glecma_value_is_bigint(v)) {
    return glecma_bigint_value_sign(v) != 0;
  }
  return !glecma_value_is_htmldda(agent, v); // ToBoolean, Annex B.3.6
}

GLECMA_Result glecma_fast_to_property_descriptor(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_PropertyDescriptor * out, GLECMA_ConvStatus * status, GLECMA_Failure * failure) {
  *status = GLECMA_CONV_DONE;
  GLECMA_Result r = glecma_desc_prepare(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  static const struct {
    const char * name;
    uint32_t field;
  } fields[] = {{"enumerable", GLECMA_DESC_ENUMERABLE}, {"configurable", GLECMA_DESC_CONFIGURABLE},
      {"value", GLECMA_DESC_VALUE}, {"writable", GLECMA_DESC_WRITABLE}, {"get", GLECMA_DESC_GET},
      {"set", GLECMA_DESC_SET}};
  for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
    bool found;
    GLECMA_Handle value = GLECMA_NO_HANDLE;
    r = read_field(agent, object, fields[i].name, &found, &value, status, failure);
    if (r != GLECMA_OK || *status != GLECMA_CONV_DONE) {
      return r;
    }
    if (!found) {
      continue;
    }
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, value, &v);
    out->fields |= fields[i].field;
    switch (fields[i].field) {
    case GLECMA_DESC_ENUMERABLE: out->enumerable = to_bool(agent, v); break;
    case GLECMA_DESC_CONFIGURABLE: out->configurable = to_bool(agent, v); break;
    case GLECMA_DESC_WRITABLE: out->writable = to_bool(agent, v); break;
    case GLECMA_DESC_VALUE: out->value = value; break;
    case GLECMA_DESC_GET: out->get = value; break;
    default: out->set = value; break;
    }
  }
  return GLECMA_OK;
}
