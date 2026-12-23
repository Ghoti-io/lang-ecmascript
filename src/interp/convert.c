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

size_t glecma_number_text(double d, char text[GLECMA_NUMBER_TEXT_MAX]) {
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
      memcpy(text, "NaN", 3);
      return 3;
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
  return n;
}

GLECMA_Result glecma_number_to_string(GLECMA_Agent * agent, double d, GLECMA_Handle * out, GLECMA_Failure * failure) {
  char text[GLECMA_NUMBER_TEXT_MAX];
  const size_t n = glecma_number_text(d, text);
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

/* A String read a code unit at a time, that reports the units it has read once every poll interval. A poll may move the
 * string, so its word is found again through its handle. */
typedef struct Reader {
  GLECMA_Agent * agent;
  GLECMA_Handle string;
  GLECMA_WorkPoll * poll;
  GLECMA_Value word;
  const uint8_t * bytes; // the units when they are held in eight bits, else NULL
  uint32_t length;
  uint32_t read; // units read since the last report
} Reader;

static void reader_find(Reader * r, GLECMA_Value word) {
  r->word = word;
  r->bytes = glecma_string_value_latin1(word);
}

/* The unit at `i`, or 0 past the end. */
static uint16_t reader_unit(const Reader * r, uint32_t i) {
  return i >= r->length ? 0u : r->bytes != NULL ? r->bytes[i] : glecma_string_value_unit_at(r->word, i);
}

/* Counts one unit read; false when the poll ended the run. */
static bool reader_count(Reader * r) {
  if (++r->read < GLECMA_STRING_WORK_CHUNK) {
    return true;
  }
  r->read = 0;
  if (!r->poll->work(r->poll->context, GLECMA_STRING_WORK_CHUNK)) {
    r->poll->aborted = true;
    return false;
  }
  GLECMA_Value word = GLECMA_UNDEFINED;
  (void)glecma_handle_get(r->agent, r->string, &word);
  reader_find(r, word);
  return true;
}

/* The integer the digits of a radix from 2 to 36 write, from `i` on: up to `end`, where any other unit makes it NaN, or
 * (`prefix`) up to the first unit that is no digit, where no digit at all does. False when the poll ended the run. */
static bool read_integer(Reader * r, uint32_t i, uint32_t end, uint32_t radix, bool prefix, double * out) {
  Digits d;
  d.count = 0;
  d.scale = 0;
  d.any = d.more = false;
  *out = (double)NAN;
  for (; i < end; i++) {
    const uint16_t c = reader_unit(r, i);
    const uint32_t v = c >= '0' && c <= '9' ? (uint32_t)(c - '0')
        : c >= 'a' && c <= 'z'              ? (uint32_t)(c - 'a') + 10u
        : c >= 'A' && c <= 'Z'              ? (uint32_t)(c - 'A') + 10u
                                            : 99u;
    if (v >= radix) {
      if (!prefix) {
        return true;
      }
      break;
    }
    take_digit(&d, (char)c, false);
    if (!reader_count(r)) {
      return false;
    }
  }
  unsigned bits = 0;
  while (1u << (bits + 1u) <= radix) {
    bits++;
  }
  // In a radix of 2^bits a digit that was not kept scales the rest by a power of two, which is exact; in any other, the
  // least value of more than DIGITS_KEPT digits is past every double already, and so it is there past 1,024 of them.
  if (d.scale != 0 && (1u << bits != radix || d.scale >= 1024)) {
    *out = (double)INFINITY;
    return true;
  }
  end_digits(&d);
  double value = 0.0;
  if (!d.any || (d.count != 0 && gmath_radix_to_double(d.kept, d.count, radix, &value, NULL) != GMATH_OK)) {
    return true;
  }
  *out = d.scale == 0 ? value : gmath_scalbn(value, (int)d.scale * (int)bits);
  return true;
}

/* StringNumericLiteral (clause 7.1.4.1) of units `i` to `end`, or (`prefix`, for parseFloat) the longest prefix of them
 * that is a StrDecimalLiteral: NaN for none. False when the poll ended the run. */
static bool read_decimal(Reader * r, uint32_t i, uint32_t end, bool prefix, double * out) {
  uint16_t c = reader_unit(r, i);
  const bool negative = c == '-';
  if (negative || c == '+') {
    i++;
  }
  static const char infinity[8] = {'I', 'n', 'f', 'i', 'n', 'i', 't', 'y'};
  if (end - i == 8u || (prefix && end - i > 8u)) {
    uint32_t same = 0;
    while (same < 8u && reader_unit(r, i + same) == (uint16_t)infinity[same]) {
      same++;
    }
    if (same == 8u) {
      *out = negative ? -(double)INFINITY : (double)INFINITY;
      return true;
    }
  }
  // StrUnsignedDecimalLiteral: digits with at most one point among or beside them, then an exponent.
  Digits d;
  d.count = 0;
  d.scale = 0;
  d.any = d.more = false;
  *out = (double)NAN;
  bool fraction = false;
  for (; i < end; i++) {
    c = reader_unit(r, i);
    if (c >= '0' && c <= '9') {
      take_digit(&d, (char)c, fraction);
    } else if (c == '.' && !fraction) {
      fraction = true;
    } else {
      break;
    }
    if (!reader_count(r)) {
      return false;
    }
  }
  if (!d.any) {
    return true;
  }
  if (i < end && (c == 'e' || c == 'E')) {
    i++;
    bool below = false;
    if (i < end && (reader_unit(r, i) == '-' || reader_unit(r, i) == '+')) {
      below = reader_unit(r, i) == '-';
      i++;
    }
    // Held at a bound no scale of a string's digits can bring back into a double's range.
    int64_t exponent = 0;
    bool any = false;
    for (; i < end; i++) {
      c = reader_unit(r, i);
      if (c < '0' || c > '9') {
        break;
      }
      any = true;
      exponent = exponent < INT64_C(1000000000000) ? exponent * 10 + (c - '0') : exponent;
      if (!reader_count(r)) {
        return false;
      }
    }
    if (!any && !prefix) {
      return true;
    }
    d.scale += below ? -exponent : exponent;
  }
  if (i < end && !prefix) {
    return true;
  }
  end_digits(&d);
  double value = negative ? -0.0 : 0.0;
  if (d.count != 0 && gmath_decimal_to_double(negative, d.kept, d.count, d.scale, &value, NULL) != GMATH_OK) {
    return true;
  }
  *out = value;
  return true;
}

/* The first unit from `i` on that is no white space. False when the poll ended the run. */
static bool skip_space(Reader * r, uint32_t * i) {
  while (*i < r->length && glecma_unit_is_space(reader_unit(r, *i))) {
    ++*i;
    if (!reader_count(r)) {
      return false;
    }
  }
  return true;
}

/* StringToNumber (clause 7.1.4.1.1) of the reader's string. False when the poll ended the run. */
static bool read_number(Reader * r, double * out) {
  uint32_t i = 0, end = r->length;
  if (!skip_space(r, &i)) {
    return false;
  }
  while (end > i && glecma_unit_is_space(reader_unit(r, end - 1u))) {
    end--;
    if (!reader_count(r)) {
      return false;
    }
  }
  if (i == end) {
    *out = 0.0;
    return true;
  }
  if (reader_unit(r, i) == '0' && end - i > 2u) {
    const uint16_t x = reader_unit(r, i + 1u) | 0x20u;
    if (x == 'x' || x == 'o' || x == 'b') {
      return read_integer(r, i + 2u, end, x == 'x' ? 16u : x == 'o' ? 8u : 2u, false, out);
    }
  }
  return read_decimal(r, i, end, false, out);
}

/* A reader of the string a handle holds; false when it holds none. */
static bool reader_open(Reader * r, GLECMA_Agent * agent, GLECMA_Handle string, GLECMA_WorkPoll * poll) {
  GLECMA_Value word = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, string, &word) != GLECMA_OK || !glecma_value_is_string(word)) {
    return false;
  }
  *r = (Reader){agent, string, poll, word, NULL, glecma_string_value_length(word), 0};
  reader_find(r, word);
  return true;
}

/* Reports what was read since the last whole interval; `ok` is what the reading answered. */
static bool reader_close(Reader * r, bool ok) {
  if (ok && r->read != 0 && !r->poll->work(r->poll->context, r->read)) {
    r->poll->aborted = true;
    return false;
  }
  return ok;
}

bool glecma_string_to_number_polled(GLECMA_Agent * agent, GLECMA_Handle string, double * out, GLECMA_WorkPoll * poll) {
  Reader r;
  *out = (double)NAN;
  return !reader_open(&r, agent, string, poll) || reader_close(&r, read_number(&r, out));
}

bool glecma_string_parse_float_polled(GLECMA_Agent * agent, GLECMA_Handle string, double * out,
    GLECMA_WorkPoll * poll) {
  Reader r;
  uint32_t i = 0;
  *out = (double)NAN;
  return !reader_open(&r, agent, string, poll) ||
         reader_close(&r, skip_space(&r, &i) && read_decimal(&r, i, r.length, true, out));
}

bool glecma_string_parse_int_polled(GLECMA_Agent * agent, GLECMA_Handle string, int32_t radix, double * out,
    GLECMA_WorkPoll * poll) {
  Reader r;
  uint32_t i = 0;
  *out = (double)NAN;
  if (!reader_open(&r, agent, string, poll)) {
    return true;
  }
  if (!skip_space(&r, &i)) {
    return false;
  }
  const uint16_t sign = reader_unit(&r, i);
  i += sign == '-' || sign == '+';
  if (radix != 0 && (radix < 2 || radix > 36)) {
    return reader_close(&r, true);
  }
  if ((radix == 0 || radix == 16) && reader_unit(&r, i) == '0' && (reader_unit(&r, i + 1u) | 0x20u) == 'x') {
    i += 2u;
    radix = 16;
  }
  const bool ok = read_integer(&r, i, r.length, radix == 0 ? 10u : (uint32_t)radix, true, out);
  *out = sign == '-' ? -*out : *out;
  return reader_close(&r, ok);
}

/* ---- The fast paths ------------------------------------------------------------------------ */

bool glecma_value_is_long_text(GLECMA_Value v) {
  return glecma_value_is_string(v) && glecma_string_value_length(v) >= GLECMA_STRING_WORK_CHUNK;
}

bool glecma_value_is_unkeyed_text(GLECMA_Value v) {
  return glecma_value_is_long_text(v) && !glecma_string_value_is_atom(v);
}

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
    if (glecma_value_is_long_text(v)) {
      return GLECMA_CONV_DECLINED;
    }
    // Fewer units than an interval, so the reader has nothing to report.
    Reader r = {NULL, GLECMA_NO_HANDLE, NULL, v, NULL, glecma_string_value_length(v), 0};
    reader_find(&r, v);
    (void)read_number(&r, out);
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
  if (glecma_value_is_unkeyed_text(v)) {
    *status = GLECMA_CONV_DECLINED;
    return GLECMA_OK;
  }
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
