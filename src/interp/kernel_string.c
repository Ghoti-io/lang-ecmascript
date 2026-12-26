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
 * The kernels of String (clauses 22.1 and B.2.2) that work on code units: search, building, trimming, well-formedness,
 * splitting, and the string iterator's step (documentation/design.md, "String"). Each is given primitives: the unit that
 * calls it has converted them. A kernel that reads a string in stretches finds the string again after every poll, which
 * may have moved it.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "interp/convert.h"
#include "json/quote.h"
#include "key/key.h"
#include "object/array.h"
#include "object/function.h"
#include "object/islots.h"
#include "realm/realm.h"
#include "string/str.h"

#include <math.h>
#include <string.h>

/* The code units one stretch of work reads or writes before it reports them. */
#define STRETCH GLECMA_KERNEL_POLL_INTERVAL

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

/* The operand itself is the answer. */
static GLECMA_KernelStatus same(GLECMA_KernelCall * call, uint32_t i) {
  return done(call, operand(call, i));
}

static GLECMA_KernelStatus refused(GLECMA_KernelCall * call, GLECMA_Result r) {
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus too_long(GLECMA_KernelCall * call) {
  return glecma_kernel_throw(call, GLECMA_ERROR_CODE_STRING_LENGTH, NULL);
}

/* A Number operand as an index of a string of `n` units: held to 0 and `n`; any other operand is 0. */
static uint32_t index_operand(const GLECMA_KernelCall * call, uint32_t i, uint32_t n) {
  const GLECMA_Value v = operand(call, i);
  const double d = glecma_value_is_number(v) ? glecma_number_value(v) : 0.0;
  return d >= (double)n ? n : d > 0.0 ? (uint32_t)d : 0u;
}

/* The units of a string where they lie now. Good until the next allocation or poll. */
typedef struct Units {
  const uint8_t * narrow;
  const uint16_t * wide; // one of the two
  uint32_t length;
} Units;

static Units units_of(GLECMA_Value s) {
  const Units u = {glecma_string_value_latin1(s), glecma_string_value_utf16(s), glecma_string_value_length(s)};
  return u;
}

static uint16_t unit(const Units * u, uint32_t i) {
  return u->narrow != NULL ? u->narrow[i] : u->wide[i];
}

static Units handle_units(const GLECMA_KernelCall * call, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, h, &v);
  return units_of(v);
}

/* ---- Building ------------------------------------------------------------------------------------------------- */

/* The string a kernel builds: made at its final length, then written from the start. */
typedef struct Build {
  GLECMA_Handle string;
  uint32_t at;
} Build;

/* Makes the string of `length` units, held in sixteen bits a unit when `wide`. DONE, or the status to answer. */
static GLECMA_KernelStatus build_begin(GLECMA_KernelCall * call, Build * b, uint64_t length, bool wide) {
  if (length > call->agent->options[GLECMA_OPTION_STRING_UNITS]) {
    return too_long(call);
  }
  b->at = 0;
  const GLECMA_Result r = glecma_string_new_space(call->agent, (size_t)length, wide, &b->string, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* Writes at most a stretch of units `from` to `end` of a string; how many it wrote. */
static uint32_t put_stretch(GLECMA_KernelCall * call, Build * b, GLECMA_Handle from_string, uint32_t from, uint32_t end) {
  const uint32_t n = end - from > STRETCH ? STRETCH : end - from;
  const Units u = handle_units(call, from_string);
  GLECMA_Value out = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, b->string, &out);
  if (u.narrow != NULL) {
    glecma_string_write_latin1(out, b->at, u.narrow + from, n);
  } else {
    glecma_string_write_utf16(out, b->at, u.wide + from, n);
  }
  b->at += n;
  return n;
}

static void put_ascii(GLECMA_KernelCall * call, Build * b, const char * text) {
  GLECMA_Value out = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, b->string, &out);
  const size_t n = strlen(text);
  glecma_string_write_latin1(out, b->at, (const uint8_t *)text, n);
  b->at += (uint32_t)n;
}

static GLECMA_KernelStatus build_done(GLECMA_KernelCall * call, const Build * b) {
  call->result = b->string;
  return GLECMA_KSTATUS_DONE;
}

/* Copies units `from` to `end` of the string `h` into a build. False when the run is unwinding. */
static bool put(GLECMA_KernelCall * call, Build * b, GLECMA_Handle h, uint32_t from, uint32_t end) {
  while (from < end) {
    const uint32_t n = put_stretch(call, b, h, from, end);
    from += n;
    if (!glecma_kernel_work(call, n)) {
      return false;
    }
  }
  return true;
}

/* Writes `total` units of the string `h` repeated, from its start, into a build. What is written already is copied in
 * turn, so the copies are long ones however short the string is. */
static bool put_repeated(GLECMA_KernelCall * call, Build * b, GLECMA_Handle h, uint32_t total) {
  const uint32_t base = b->at, stop = b->at + total;
  const uint32_t once = handle_units(call, h).length;
  if (!put(call, b, h, 0, once < total ? once : total)) {
    return false;
  }
  while (b->at < stop) {
    const uint32_t have = b->at - base, left = stop - b->at;
    if (!put(call, b, b->string, base, base + (have < left ? have : left))) {
      return false;
    }
  }
  return true;
}

static bool string_work(void * context, uint64_t units) {
  return glecma_kernel_work(context, units);
}

/* string_to_key(string): the string's atom, which is the String itself or one equal to it. ToPropertyKey of a long String
 * (clause 7.1.19) is this: the text is hashed and compared here, and an atom is a key without being read again. */
GLECMA_KernelStatus glecma_kernel_string_to_key(GLECMA_KernelCall * call) {
  if (call->argc != 1 || !glecma_value_is_string(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_WorkPoll poll = {string_work, call, false};
  const GLECMA_Result r = glecma_atom_from_string_polled(call->agent, call->args[0], &call->result, &poll, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : poll.aborted ? GLECMA_KSTATUS_UNWIND : refused(call, r);
}

/* string_substring(string, start, end): the units from `start` up to `end`, each held to the string's bounds; the empty
 * string when they cross. */
GLECMA_KernelStatus glecma_kernel_string_substring(GLECMA_KernelCall * call) {
  if (call->argc != 3 || !glecma_value_is_string(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t n = glecma_string_value_length(operand(call, 0));
  const uint32_t start = index_operand(call, 1, n);
  const uint32_t end = index_operand(call, 2, n);
  GLECMA_WorkPoll poll = {string_work, call, false};
  const GLECMA_Result r = glecma_string_substring_polled(call->agent, call->args[0], start, end > start ? end : start,
      &call->result, &poll, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : poll.aborted ? GLECMA_KSTATUS_UNWIND : refused(call, r);
}

/* string_repeat(string, count): the string `count` times (clause 22.1.3.18), an integral Number of 0 or more. A result
 * past the cap is a RangeError, known before anything is allocated. */
GLECMA_KernelStatus glecma_kernel_string_repeat(GLECMA_KernelCall * call) {
  const GLECMA_Value cv = operand(call, 1);
  if (call->argc != 2 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_number(cv)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t n = glecma_string_value_length(operand(call, 0));
  const double count = glecma_number_value(cv);
  if (n == 0 || count == 1.0) {
    return same(call, 0);
  }
  const double cap = (double)call->agent->options[GLECMA_OPTION_STRING_UNITS];
  if (count > cap) {
    return too_long(call);
  }
  const uint64_t total = count >= 1.0 ? (uint64_t)count * n : 0u;
  Build b;
  const GLECMA_KernelStatus status = build_begin(call, &b, total, total != 0 && units_of(operand(call, 0)).wide != NULL);
  if (status != GLECMA_KSTATUS_DONE) {
    return status;
  }
  if (!put_repeated(call, &b, call->args[0], (uint32_t)total)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return build_done(call, &b);
}

/* string_pad(string, length, filler, start): StringPad (clause 22.1.3.17.2): the string made `length` units long by the
 * filler repeated and cut, put before it when `start` is true and after it otherwise. */
GLECMA_KernelStatus glecma_kernel_string_pad(GLECMA_KernelCall * call) {
  const GLECMA_Value lv = operand(call, 1);
  if (call->argc != 4 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_number(lv) ||
      !glecma_value_is_string(operand(call, 2))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t n = glecma_string_value_length(operand(call, 0));
  const double length = glecma_number_value(lv);
  if (!(length > (double)n) || glecma_string_value_length(operand(call, 2)) == 0) {
    return same(call, 0);
  }
  if (length > (double)call->agent->options[GLECMA_OPTION_STRING_UNITS]) {
    return too_long(call);
  }
  const uint32_t fill = (uint32_t)length - n;
  const bool first = operand(call, 3) == GLECMA_TRUE;
  Build b;
  const GLECMA_KernelStatus status = build_begin(call, &b, (uint64_t)n + fill,
      units_of(operand(call, 0)).wide != NULL || units_of(operand(call, 2)).wide != NULL);
  if (status != GLECMA_KSTATUS_DONE) {
    return status;
  }
  if (first) {
    if (!put_repeated(call, &b, call->args[2], fill)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  if (!put(call, &b, call->args[0], 0u, n)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  if (!first) {
    if (!put_repeated(call, &b, call->args[2], fill)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  return build_done(call, &b);
}

/* The elements and attributes of the methods of clause B.2.2, by the number a row of builtins.def passes. */
static const struct {
  const char * tag;
  const char * attribute; // NULL for none
} html_forms[] = {
    {"a", "name"}, {"big", NULL}, {"blink", NULL}, {"b", NULL}, {"tt", NULL}, {"font", "color"}, {"font", "size"},
    {"i", NULL}, {"a", "href"}, {"small", NULL}, {"strike", NULL}, {"sub", NULL}, {"sup", NULL},
};

/* string_html(string, form, value): CreateHTML (clause B.2.2.2.1): the string inside an element, whose attribute, when
 * the form has one, is the string `value` with each quotation mark written as `&quot;`. */
GLECMA_KernelStatus glecma_kernel_string_html(GLECMA_KernelCall * call) {
  const GLECMA_Value fv = operand(call, 1);
  if (call->argc != 3 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_number(fv) ||
      !(glecma_number_value(fv) >= 0.0 && glecma_number_value(fv) < (double)(sizeof(html_forms) / sizeof(html_forms[0])))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const char * tag = html_forms[(uint32_t)glecma_number_value(fv)].tag;
  const char * attribute = html_forms[(uint32_t)glecma_number_value(fv)].attribute;
  if (attribute != NULL && !glecma_value_is_string(operand(call, 2))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t n = glecma_string_value_length(operand(call, 0));
  const uint32_t value_length = attribute != NULL ? glecma_string_value_length(operand(call, 2)) : 0u;
  uint64_t quotes = 0;
  for (uint32_t i = 0, stop; i < value_length; i = stop) {
    stop = value_length - i > STRETCH ? i + STRETCH : value_length;
    const Units u = units_of(operand(call, 2));
    for (uint32_t k = i; k < stop; k++) {
      quotes += unit(&u, k) == '"';
    }
    if (!glecma_kernel_work(call, stop - i)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  uint64_t total = (uint64_t)n + 2u * strlen(tag) + 5u;
  if (attribute != NULL) {
    total += strlen(attribute) + 4u + value_length + quotes * 5u;
  }
  Build b;
  const GLECMA_KernelStatus status = build_begin(call, &b, total,
      units_of(operand(call, 0)).wide != NULL || (attribute != NULL && units_of(operand(call, 2)).wide != NULL));
  if (status != GLECMA_KSTATUS_DONE) {
    return status;
  }
  put_ascii(call, &b, "<");
  put_ascii(call, &b, tag);
  if (attribute != NULL) {
    put_ascii(call, &b, " ");
    put_ascii(call, &b, attribute);
    put_ascii(call, &b, "=\"");
    for (uint32_t i = 0; i < value_length;) {
      Units u = units_of(operand(call, 2));
      uint32_t stop = i;
      while (stop < value_length && stop - i < STRETCH && unit(&u, stop) != '"') {
        stop++;
      }
      if (!put(call, &b, call->args[2], i, stop)) {
        return GLECMA_KSTATUS_UNWIND;
      }
      i = stop;
      u = units_of(operand(call, 2));
      if (i < value_length && unit(&u, i) == '"') {
        put_ascii(call, &b, "&quot;");
        i++;
        if (!glecma_kernel_work(call, 6)) {
          return GLECMA_KSTATUS_UNWIND;
        }
      }
    }
    put_ascii(call, &b, "\"");
  }
  put_ascii(call, &b, ">");
  if (!put(call, &b, call->args[0], 0u, n)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  put_ascii(call, &b, "</");
  put_ascii(call, &b, tag);
  put_ascii(call, &b, ">");
  return build_done(call, &b);
}

/* ToUint16 (clause 7.1.10) of a Number. */
static uint32_t to_uint16(double d) {
  const double m = d - d == 0.0 ? fmod(trunc(d), 65536.0) : 0.0;
  return (uint32_t)(m < 0.0 ? m + 65536.0 : m);
}

/* Whether a word is a Number that is a code point. */
static bool is_code_point(GLECMA_Value v) {
  return glecma_value_is_number(v) && glecma_number_value(v) >= 0.0 && glecma_number_value(v) <= 1114111.0 &&
         glecma_number_value(v) == (double)(uint32_t)glecma_number_value(v);
}

/* The Number `i` of a list, or the Number that stands for a list of one. */
static GLECMA_Value number_at(const GLECMA_KernelCall * call, uint32_t i) {
  const GLECMA_Value source = operand(call, 0);
  return glecma_value_is_number(source) ? source : glecma_slots_value_words(source, NULL)[i];
}

/* string_from_units(numbers, points): the string of the code units (ToUint16 of each), or, when `points` is true, of the
 * code points a list of Numbers names; `numbers` may be one Number. `undefined` when an element is no Number, or no code
 * point: the caller then converts them one at a time. */
GLECMA_KernelStatus glecma_kernel_string_from_units(GLECMA_KernelCall * call) {
  const GLECMA_Value source = operand(call, 0);
  const bool points = operand(call, 1) == GLECMA_TRUE;
  uint32_t count = 1;
  if (call->argc != 2) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_number(source)) {
    if (!glecma_value_is_object(source) ||
        glecma_type_of(call->agent, glecma_value_cell(source)) != glecma_slots_type()) {
      return GLECMA_KSTATUS_NOT_APPLICABLE;
    }
    (void)glecma_slots_value_words(source, &count);
  }
  uint64_t total = 0;
  bool wide = false;
  for (uint32_t i = 0; i < count; i++) {
    const GLECMA_Value v = number_at(call, i);
    if (!glecma_value_is_number(v) || (points && !is_code_point(v))) {
      return done(call, GLECMA_UNDEFINED);
    }
    const uint32_t c = points ? (uint32_t)glecma_number_value(v) : to_uint16(glecma_number_value(v));
    total += c > 0xFFFFu ? 2u : 1u;
    wide = wide || c > 0xFFu;
    if (!glecma_kernel_work(call, 1)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  Build b;
  const GLECMA_KernelStatus status = build_begin(call, &b, total, wide);
  if (status != GLECMA_KSTATUS_DONE) {
    return status;
  }
  for (uint32_t i = 0; i < count; i++) {
    const GLECMA_Value v = number_at(call, i);
    const uint32_t c = points ? (uint32_t)glecma_number_value(v) : to_uint16(glecma_number_value(v));
    const uint16_t pair[2] = {(uint16_t)(c > 0xFFFFu ? 0xD800u + ((c - 0x10000u) >> 10u) : c),
        (uint16_t)(0xDC00u + ((c - 0x10000u) & 0x3FFu))};
    GLECMA_Value out = GLECMA_UNDEFINED;
    (void)glecma_handle_get(call->agent, b.string, &out);
    glecma_string_write_utf16(out, b.at, pair, c > 0xFFFFu ? 2u : 1u);
    b.at += c > 0xFFFFu ? 2u : 1u;
    if (!glecma_kernel_work(call, 1)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  return build_done(call, &b);
}

/* ---- Reading one place ------------------------------------------------------------------------------------------ */

/* string_unit_at(string, index, what): what is at the index, a Number whose fraction is dropped and which is 0 when it
 * is NaN: the code unit as a Number, NaN outside the string (`what` 0, charCodeAt); the code point that starts there as a
 * Number (1, codePointAt); the string of the unit, empty outside (2, charAt) or `undefined` outside (3, at). */
/* The index string_unit_at reads of a string of `length` units at the Number `at`: `length` for one outside it. */
static uint32_t unit_position(double at, uint32_t length) {
  const uint32_t i = at > 0.0 ? (at < (double)length ? (uint32_t)at : length) : 0u; // a NaN is not above 0
  return at <= -1.0 ? length : i;
}

/* The code unit, or with `code_points` the code point, at `i`, which is in the string. */
static int32_t unit_or_point(const Units * u, uint32_t i, bool code_points) {
  uint32_t c = unit(u, i);
  if (code_points && (c & 0xFC00u) == 0xD800u && i + 1u < u->length && (unit(u, i + 1u) & 0xFC00u) == 0xDC00u) {
    c = 0x10000u + ((c - 0xD800u) << 10u) + (unit(u, i + 1u) - 0xDC00u);
  }
  return (int32_t)c;
}

bool glecma_string_unit_value(GLECMA_Value text, double at, bool code_points, GLECMA_Value * out) {
  const Units u = units_of(text);
  if (u.narrow == NULL && u.wide == NULL) {
    return false;
  }
  const uint32_t i = unit_position(at, u.length);
  *out = i == u.length ? (code_points ? GLECMA_UNDEFINED : glecma_number((double)NAN))
                       : glecma_number_from_int32(unit_or_point(&u, i, code_points));
  return true;
}

GLECMA_KernelStatus glecma_kernel_string_unit_at(GLECMA_KernelCall * call) {
  const GLECMA_Value iv = operand(call, 1), wv = operand(call, 2);
  if (call->argc != 3 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_number(iv) ||
      !glecma_value_is_number(wv)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const Units u = units_of(operand(call, 0));
  const double what = glecma_number_value(wv);
  const uint32_t i = unit_position(glecma_number_value(iv), u.length);
  if (i == u.length) {
    if (what == 2.0) {
      const GLECMA_Result r = glecma_string_from_latin1(call->agent, (const uint8_t *)"", 0, &call->result, NULL);
      return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
    }
    return done(call, what == 0.0 ? glecma_number((double)NAN) : GLECMA_UNDEFINED);
  }
  if (what >= 2.0) {
    const GLECMA_Result r = glecma_string_substring(call->agent, call->args[0], i, i + 1u, &call->result, NULL);
    return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
  }
  return done(call, glecma_number_from_int32(unit_or_point(&u, i, what == 1.0)));
}

/* ---- Well-formedness (clauses 22.1.3.10 and 22.1.3.31) ----------------------------------------------------------- */

/* The place of the first surrogate at or after `from` that has no pair, or the length. False when the run is
 * unwinding. */
static bool find_lone(GLECMA_KernelCall * call, uint32_t from, uint32_t * out) {
  const uint32_t n = handle_units(call, call->args[0]).length;
  while (from < n) {
    const Units u = handle_units(call, call->args[0]);
    if (u.narrow != NULL) {
      break; // no surrogate fits a byte
    }
    const uint32_t start = from, stop = n - from > STRETCH ? from + STRETCH : n;
    while (from < stop) {
      const uint16_t c = u.wide[from];
      if ((c & 0xF800u) != 0xD800u) {
        from++;
      } else if (c < 0xDC00u && from + 1u < n && (u.wide[from + 1u] & 0xFC00u) == 0xDC00u) {
        from += 2;
      } else {
        *out = from;
        return glecma_kernel_work(call, from - start + 1u);
      }
    }
    if (!glecma_kernel_work(call, from - start)) {
      return false;
    }
  }
  *out = n;
  return true;
}

/* string_is_well_formed(string): IsStringWellFormedUnicode. */
GLECMA_KernelStatus glecma_kernel_string_is_well_formed(GLECMA_KernelCall * call) {
  if (call->argc != 1 || !glecma_value_is_string(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  uint32_t at = 0;
  if (!find_lone(call, 0, &at)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return done(call, glecma_value_from_bool(at == glecma_string_value_length(operand(call, 0))));
}

/* string_to_well_formed(string): the string with U+FFFD for each surrogate that has no pair; itself when none lacks
 * one. */
GLECMA_KernelStatus glecma_kernel_string_to_well_formed(GLECMA_KernelCall * call) {
  if (call->argc != 1 || !glecma_value_is_string(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t n = glecma_string_value_length(operand(call, 0));
  uint32_t at = 0;
  if (!find_lone(call, 0, &at)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  if (at == n) {
    return same(call, 0);
  }
  Build b;
  const GLECMA_KernelStatus status = build_begin(call, &b, n, true);
  if (status != GLECMA_KSTATUS_DONE) {
    return status;
  }
  while (b.at < n) {
    if (!put(call, &b, call->args[0], b.at, at)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    if (at < n) {
      const uint16_t replacement = 0xFFFDu;
      GLECMA_Value out = GLECMA_UNDEFINED;
      (void)glecma_handle_get(call->agent, b.string, &out);
      glecma_string_write_utf16(out, b.at++, &replacement, 1);
      if (!find_lone(call, at + 1u, &at)) {
        return GLECMA_KSTATUS_UNWIND;
      }
    }
  }
  return build_done(call, &b);
}

/* ---- Trimming (clause 22.1.3.32.1) ------------------------------------------------------------------------------- */

/* string_trim(string, sides): TrimString: without the white space and line terminators at the start (sides 1), at the
 * end (2), or at both (3). */
GLECMA_KernelStatus glecma_kernel_string_trim(GLECMA_KernelCall * call) {
  const GLECMA_Value sv = operand(call, 1);
  if (call->argc != 2 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_number(sv)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const unsigned sides = glecma_number_value(sv) == 1.0 ? 1u : glecma_number_value(sv) == 2.0 ? 2u : 3u;
  uint32_t start = 0, end = glecma_string_value_length(operand(call, 0));
  for (bool more = (sides & 1u) != 0; more;) {
    const Units u = units_of(operand(call, 0));
    const uint32_t from = start;
    while (start < end && start - from < STRETCH && glecma_unit_is_space(unit(&u, start))) {
      start++;
    }
    more = start - from == STRETCH;
    if (!glecma_kernel_work(call, start - from)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  for (bool more = (sides & 2u) != 0; more;) {
    const Units u = units_of(operand(call, 0));
    const uint32_t from = end;
    while (end > start && from - end < STRETCH && glecma_unit_is_space(unit(&u, end - 1u))) {
      end--;
    }
    more = from - end == STRETCH;
    if (!glecma_kernel_work(call, from - end)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  GLECMA_WorkPoll poll = {string_work, call, false};
  const GLECMA_Result r = glecma_string_substring_polled(call->agent, call->args[0], start, end, &call->result, &poll, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : poll.aborted ? GLECMA_KSTATUS_UNWIND : refused(call, r);
}

/* ---- Search (clauses 6.1.4.1 and 6.1.4.2) ------------------------------------------------------------------------ */

/* One search for a string in another. The search compares at each place in turn, which is the quickest way for nearly
 * every text; when that has compared more units than SLACK and four a place, it changes to the two-way algorithm
 * (Crochemore and Perrin, "Two-way string-matching", 1991), whose comparisons are at most twice the text's length and
 * which needs no memory. A search from the end reads both strings backwards. */
typedef struct Search {
  GLECMA_KernelCall * call;
  GLECMA_Handle text, pattern;
  Units t, p;       // good until the next report
  uint32_t n, m;
  uint32_t work;    // comparisons not reported yet
  bool backward;
  bool planned;     // the two-way algorithm is in use, with:
  bool periodic;
  uint32_t cut, period;
} Search;

#define SEARCH_SLACK 1024u

static void search_refresh(Search * s) {
  s->t = handle_units(s->call, s->text);
  s->p = handle_units(s->call, s->pattern);
}

static void search_begin(Search * s, GLECMA_KernelCall * call, GLECMA_Handle text, GLECMA_Handle pattern, bool backward) {
  memset(s, 0, sizeof(*s));
  s->call = call;
  s->text = text;
  s->pattern = pattern;
  s->backward = backward;
  search_refresh(s);
  s->n = s->t.length;
  s->m = s->p.length;
}

static uint16_t text_unit(const Search * s, uint32_t i) {
  return unit(&s->t, s->backward ? s->n - 1u - i : i);
}

static uint16_t pattern_unit(const Search * s, uint32_t i) {
  return unit(&s->p, s->backward ? s->m - 1u - i : i);
}

/* Counts `units` of comparison, reporting them a stretch at a time. False when the run is unwinding. */
static bool search_work(Search * s, uint32_t units) {
  s->work += units;
  if (s->work < STRETCH) {
    return true;
  }
  const uint32_t work = s->work;
  s->work = 0;
  if (!glecma_kernel_work(s->call, work)) {
    return false;
  }
  search_refresh(s);
  return true;
}

/* The place before which the greatest suffix of the pattern begins, under the order of the units or its reverse, and
 * that suffix's period. The place is one less than the suffix's start, so -1 is the whole pattern. */
static bool greatest_suffix(Search * s, bool reverse, int64_t * out_cut, uint32_t * out_period) {
  int64_t cut = -1;
  uint32_t j = 0, k = 1, period = 1;
  while (j + k < s->m) {
    const uint16_t a = pattern_unit(s, j + k), b = pattern_unit(s, (uint32_t)(cut + (int64_t)k));
    if (a == b) {
      if (k == period) {
        j += period;
        k = 1;
      } else {
        k++;
      }
    } else if ((a < b) != reverse) {
      j += k;
      k = 1;
      period = (uint32_t)((int64_t)j - cut);
    } else {
      cut = j;
      j++;
      k = period = 1;
    }
    if (!search_work(s, 1)) {
      return false;
    }
  }
  *out_cut = cut;
  *out_period = period;
  return true;
}

/* Finds the critical place of the pattern and its period. */
static bool search_plan(Search * s) {
  int64_t cut = 0, other_cut = 0;
  uint32_t period = 1, other = 1;
  if (!greatest_suffix(s, false, &cut, &period) || !greatest_suffix(s, true, &other_cut, &other)) {
    return false;
  }
  if (other_cut > cut) {
    cut = other_cut;
    period = other;
  }
  s->cut = (uint32_t)(cut + 1);
  s->periodic = s->cut + period <= s->m;
  for (uint32_t i = 0; s->periodic && i < s->cut; i++) {
    s->periodic = pattern_unit(s, i) == pattern_unit(s, i + period);
    if (!search_work(s, 1)) {
      return false;
    }
  }
  s->period = s->periodic ? period : (s->cut > s->m - s->cut ? s->cut : s->m - s->cut) + 1u;
  s->planned = true;
  return true;
}

/* The two-way search from place `at`: `*found` is the place, or the text's length. */
static bool search_two_way(Search * s, uint32_t at, uint32_t * found) {
  uint32_t memory = 0; // how much of the pattern's start is known to match, for a periodic one
  while (at <= s->n - s->m) {
    const uint32_t from = s->cut > memory ? s->cut : memory;
    uint32_t i = from;
    while (i < s->m && pattern_unit(s, i) == text_unit(s, at + i)) {
      i++;
      if (!search_work(s, 1)) {
        return false;
      }
    }
    if (i < s->m) {
      at += i - s->cut + 1u;
      memory = 0;
    } else {
      i = s->cut;
      while (i > memory && pattern_unit(s, i - 1u) == text_unit(s, at + i - 1u)) {
        i--;
        if (!search_work(s, 1)) {
          return false;
        }
      }
      if (i <= memory) {
        *found = at;
        return true;
      }
      at += s->period;
      memory = s->periodic ? s->m - s->period : 0;
    }
    if (!search_work(s, 1)) {
      return false;
    }
  }
  *found = s->n;
  return true;
}

/* The next place from `at` on, of at most a stretch, at which the text has the pattern's first unit; `end` when none
 * has. */
static uint32_t next_first(const Search * s, uint32_t at, uint32_t end) {
  const uint16_t first = pattern_unit(s, 0);
  if (!s->backward && s->t.narrow != NULL) {
    if (first > 0xFFu) {
      return end;
    }
    const uint8_t * hit = memchr(s->t.narrow + at, first, end - at);
    return hit != NULL ? (uint32_t)(hit - s->t.narrow) : end;
  }
  while (at < end && text_unit(s, at) != first) {
    at++;
  }
  return at;
}

/* The first place at or after `at` where the pattern is, counted in the direction of the search; the text's length when
 * there is none. False when the run is unwinding. The pattern is not empty. */
static bool search_next(Search * s, uint32_t at, uint32_t * found) {
  *found = s->n;
  if (s->m > s->n) {
    return true;
  }
  const uint32_t last = s->n - s->m, start = at;
  uint64_t compared = 0;
  while (!s->planned && at <= last) {
    const uint32_t from = at, end = last + 1u - at > STRETCH ? at + STRETCH : last + 1u;
    at = next_first(s, at, end);
    if (!search_work(s, at - from + 1u)) {
      return false;
    }
    if (at == end) {
      continue;
    }
    uint32_t i = 1;
    while (i < s->m && pattern_unit(s, i) == text_unit(s, at + i)) {
      i++;
      if (!search_work(s, 1)) {
        return false;
      }
    }
    if (i == s->m) {
      *found = at;
      return true;
    }
    compared += i;
    at++;
    if (compared > SEARCH_SLACK + 4u * (uint64_t)(at - start) && !search_plan(s)) {
      return false;
    }
  }
  return !s->planned || at > last || search_two_way(s, at, found);
}

/* string_search(string, pattern, from, mode): StringIndexOf (mode 0), the first place at or after `from`; StringLast-
 * IndexOf (1), the last at or before it; or whether the pattern is at `from` itself (2), a Boolean. A place is a Number,
 * -1 for none. */
GLECMA_KernelStatus glecma_kernel_string_search(GLECMA_KernelCall * call) {
  const GLECMA_Value mv = operand(call, 3);
  if (call->argc != 4 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_string(operand(call, 1)) ||
      !glecma_value_is_number(mv)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t n = glecma_string_value_length(operand(call, 0)), m = glecma_string_value_length(operand(call, 1));
  const uint32_t from = index_operand(call, 2, n);
  const double mode = glecma_number_value(mv);
  Search s;
  search_begin(&s, call, call->args[0], call->args[1], mode == 1.0);
  uint32_t found = n;
  if (mode == 2.0) {
    bool equal = m <= n - from;
    for (uint32_t i = 0; equal && i < m; i++) {
      equal = pattern_unit(&s, i) == text_unit(&s, from + i);
      if (!search_work(&s, 1)) {
        return GLECMA_KSTATUS_UNWIND;
      }
    }
    if (!glecma_kernel_work(call, s.work)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    return done(call, glecma_value_from_bool(equal));
  }
  if (m > n || (mode != 1.0 && m > n - from)) {
    return done(call, glecma_number_from_int32(-1));
  }
  if (m == 0) {
    return done(call, glecma_number_from_int32((int32_t)from));
  }
  const uint32_t last = from < n - m ? from : n - m; // the last place a match may begin, read forwards
  if (!search_next(&s, mode == 1.0 ? n - m - last : from, &found) || !glecma_kernel_work(call, s.work)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  const bool none = found == n;
  return done(call, glecma_number_from_int32(none ? -1 : (int32_t)(mode == 1.0 ? n - m - found : found)));
}

/* ---- Replacing with a string (clauses 22.1.3.19, 22.1.3.20 and 22.1.3.19.1) --------------------------------------- */

/* One piece of a replacement text (GetSubstitution with no captures and no named captures, which is every use a String
 * method makes of it): the units of the template it covers, and where the units that stand for them are. */
typedef struct Piece {
  uint32_t template_units;
  int source; // 0 the template, 1 the string
  uint32_t from, end;
} Piece;

/* The piece of the template at `at`: a reference, or units up to the next `$`, at most a stretch. */
static Piece template_piece(const Units * t, uint32_t at, uint32_t position, uint32_t matched, uint32_t length) {
  const uint16_t next = at + 1u < t->length ? unit(t, at + 1u) : 0;
  if (unit(t, at) == '$') {
    switch (next) {
    case '$':
      return (Piece){2, 0, at, at + 1u};
    case '&':
      return (Piece){2, 1, position, position + matched};
    case '`':
      return (Piece){2, 1, 0, position};
    case '\'':
      return (Piece){2, 1, position + matched, length};
    default:
      return (Piece){1, 0, at, at + 1u};
    }
  }
  uint32_t end = at + 1u;
  while (end < t->length && end - at < STRETCH && unit(t, end) != '$') {
    end++;
  }
  return (Piece){end - at, 0, at, end};
}

/* string_substitute(string, search, template, all): the string with the first match of `search`, or every one when `all`
 * is true, replaced by the template with its references read. A result past the cap is a RangeError, known before anything
 * is allocated: the matches are found once to measure it and once to write it. */
GLECMA_KernelStatus glecma_kernel_string_substitute(GLECMA_KernelCall * call) {
  if (call->argc != 4 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_string(operand(call, 1)) ||
      !glecma_value_is_string(operand(call, 2))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const bool all = operand(call, 3) == GLECMA_TRUE;
  const uint64_t cap = call->agent->options[GLECMA_OPTION_STRING_UNITS];
  Search s;
  search_begin(&s, call, call->args[0], call->args[1], false);
  const uint32_t n = s.n, m = s.m, step = m > 0 ? m : 1u;
  const uint32_t template_length = glecma_string_value_length(operand(call, 2));
  bool plain = true; // the template has no `$`
  for (uint32_t i = 0; i < template_length && plain;) {
    const Units t = units_of(operand(call, 2));
    const Piece piece = template_piece(&t, i, 0, 0, 0);
    plain = unit(&t, i) != '$';
    i += piece.template_units;
    if (!glecma_kernel_work(call, piece.template_units)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  uint64_t total = n;
  Build b = {GLECMA_NO_HANDLE, 0};
  for (unsigned pass = 0; pass < 2; pass++) {
    uint32_t at = 0, copied = 0; // where the search is, and how much of the string is written
    bool any = false;
    for (bool more = true; more;) {
      uint32_t found = n + 1u;
      if (m == 0) {
        found = at <= n ? at : found;
      } else if (at <= n) {
        search_refresh(&s);
        if (!search_next(&s, at, &found)) {
          return GLECMA_KSTATUS_UNWIND;
        }
        found = found == n ? n + 1u : found;
      }
      if (found > n) {
        break;
      }
      any = true;
      if (pass == 1 && !put(call, &b, call->args[0], copied, found)) {
        return GLECMA_KSTATUS_UNWIND;
      }
      copied = found + m;
      if (pass == 0) {
        total -= m;
      }
      if (plain) {
        if (pass == 0) {
          total += template_length;
          if (!glecma_kernel_work(call, 1)) {
            return GLECMA_KSTATUS_UNWIND;
          }
        } else if (!put(call, &b, call->args[2], 0, template_length)) {
          return GLECMA_KSTATUS_UNWIND;
        }
      } else {
        for (uint32_t i = 0; i < template_length;) {
          const Units t = units_of(operand(call, 2));
          const Piece piece = template_piece(&t, i, found, m, n);
          i += piece.template_units;
          if (pass == 0) {
            total += piece.end - piece.from;
          } else if (!put(call, &b, call->args[piece.source == 0 ? 2 : 0], piece.from, piece.end)) {
            return GLECMA_KSTATUS_UNWIND;
          }
          if (!glecma_kernel_work(call, piece.template_units)) {
            return GLECMA_KSTATUS_UNWIND;
          }
        }
      }
      // What is left of the string is at most `n`, so a total this far past the cap stays past it.
      if (total > cap + n) {
        return too_long(call);
      }
      at = found + step;
      more = all;
    }
    if (!any) {
      return same(call, 0);
    }
    if (pass == 0) {
      const GLECMA_KernelStatus status = build_begin(call, &b, total,
          units_of(operand(call, 0)).wide != NULL || units_of(operand(call, 2)).wide != NULL);
      if (status != GLECMA_KSTATUS_DONE) {
        return status;
      }
    } else if (!put(call, &b, call->args[0], copied, n)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  if (!glecma_kernel_work(call, s.work)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return build_done(call, &b);
}

/* ---- Splitting (clause 22.1.3.23) ---------------------------------------------------------------------------------- */

/* The intrinsic `which` of the running realm. */
static GLECMA_Result current_intrinsic(GLECMA_Agent * agent, GLECMA_Intrinsic which, GLECMA_Handle * out) {
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  bool populated = false;
  *out = GLECMA_NO_HANDLE;
  const GLECMA_Result r = glecma_realm_current(agent, &realm, NULL);
  return r == GLECMA_OK ? glecma_realm_intrinsic(agent, realm, which, out, &populated, NULL) : r;
}

/* Adds units `start` to `end` of the string to the array; the string `whole` itself when they are all of it. */
static GLECMA_Result split_append(GLECMA_KernelCall * call, GLECMA_Handle array, uint32_t start, uint32_t end,
    GLECMA_WorkPoll * poll) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Result r = glecma_scope_open(agent, NULL);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle piece = GLECMA_NO_HANDLE;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  r = glecma_string_substring_polled(agent, call->args[0], start, end, &piece, poll, NULL);
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &o, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_array_append(agent, array, piece, false, &o, NULL);
  }
  (void)glecma_scope_close(agent);
  return r;
}

/* string_split(string, separator, limit): steps 7 to 17 of String.prototype.split: the array of the pieces between the
 * separators, at most `limit` of them; an undefined separator is in no string. */
GLECMA_KernelStatus glecma_kernel_string_split(GLECMA_KernelCall * call) {
  const GLECMA_Value lv = operand(call, 2);
  if (call->argc != 3 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_number(lv) ||
      !(glecma_value_is_string(operand(call, 1)) || glecma_value_is_undefined(operand(call, 1)))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const bool whole = glecma_value_is_undefined(operand(call, 1));
  const double limit = glecma_number_value(lv);
  GLECMA_Handle proto, array;
  GLECMA_Result r = current_intrinsic(call->agent, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &proto);
  if (r == GLECMA_OK) {
    r = glecma_array_create(call->agent, 0, proto, &array, NULL);
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  call->result = array;
  Search s;
  search_begin(&s, call, call->args[0], call->args[whole ? 0 : 1], false);
  GLECMA_WorkPoll poll = {string_work, call, false};
  const uint32_t n = s.n, m = whole ? 0u : s.m;
  if (limit == 0.0 || (n == 0 && !whole && m == 0)) {
    return GLECMA_KSTATUS_DONE;
  }
  uint32_t start = 0, end = n;
  double count = 0;
  for (bool more = true; more && count < limit; count++) {
    if (whole) {
      more = false;
    } else if (m == 0) {
      end = start + 1u;
      more = end < n;
    } else {
      search_refresh(&s); // the last piece's allocation may have moved both strings
      if (!search_next(&s, start, &end)) {
        return GLECMA_KSTATUS_UNWIND;
      }
      more = end < n;
    }
    r = split_append(call, array, start, end, &poll);
    if (poll.aborted || !glecma_kernel_work(call, 1)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    start = end + m;
  }
  return glecma_kernel_work(call, s.work) ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_UNWIND;
}

/* string_units_cap(): the most code units a String may have, the agent's option `string_units`. */
GLECMA_KernelStatus glecma_kernel_string_units_cap(GLECMA_KernelCall * call) {
  return done(call, glecma_number((double)call->agent->options[GLECMA_OPTION_STRING_UNITS]));
}

/* ---- The string iterator (clause 22.1.5.1.1) ------------------------------------------------------------------------ */

/* string_iterator_next(this): %StringIteratorPrototype%.next: the string of the next code point, in an iterator result
 * object of the running realm. */
GLECMA_KernelStatus glecma_kernel_string_iterator_next(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Value iterator = operand(call, 0);
  GLECMA_Value s = GLECMA_UNDEFINED, next = GLECMA_UNDEFINED;
  if (call->argc != 1) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_object(iterator) || !glecma_islot_get(agent, iterator, GLECMA_ISLOT_ITERATED_OBJECT, &s) ||
      !glecma_value_is_string(s) || !glecma_islot_get(agent, iterator, GLECMA_ISLOT_ITERATOR_NEXT_INDEX, &next)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
  }
  const Units u = units_of(s);
  const uint32_t at = (uint32_t)glecma_number_value(next);
  uint32_t end = at;
  if (at < u.length) {
    end = at + 1u;
    end += (unit(&u, at) & 0xFC00u) == 0xD800u && end < u.length && (unit(&u, end) & 0xFC00u) == 0xDC00u;
  }
  GLECMA_Handle text, value, after, object;
  GLECMA_Result r = glecma_handle_new(agent, s, &text, NULL);
  if (r == GLECMA_OK) {
    r = end > at ? glecma_string_substring(agent, text, at, end, &value, NULL)
                 : glecma_handle_new(agent, GLECMA_UNDEFINED, &value, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_kernel_iterator_result(agent, value, end == at, &object);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, glecma_number_from_int32((int32_t)end), &after, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, call->args[0], GLECMA_ISLOT_ITERATOR_NEXT_INDEX, after, NULL); // the one effect, last
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  call->result = object;
  return GLECMA_KSTATUS_DONE;
}

/* ---- JSON ------------------------------------------------------------------------------------------------------ */

/* The escape of the unit at `i` of a string of `n` units, or 0 for one that stands for itself. */
static char json_escape_at(const Units * u, uint32_t i, uint32_t n) {
  const uint16_t c = unit(u, i);
  const char e = glecma_json_escape(c);
  return e == 0 && glecma_json_lone(i == 0 ? 0 : unit(u, i - 1u), c, i + 1u < n ? unit(u, i + 1u) : 0) ? 'u' : e;
}

/* json_quote(string): QuoteJSONString (clause 25.5.4.3). */
GLECMA_KernelStatus glecma_kernel_json_quote(GLECMA_KernelCall * call) {
  if (call->argc != 1 || !glecma_value_is_string(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t n = glecma_string_value_length(operand(call, 0));
  uint64_t total = (uint64_t)n + 2u;
  bool wide = false;
  for (uint32_t i = 0, stop; i < n; i = stop) {
    stop = n - i > STRETCH ? i + STRETCH : n;
    const Units u = units_of(operand(call, 0));
    for (uint32_t k = i; k < stop; k++) {
      const uint16_t c = unit(&u, k);
      const char e = json_escape_at(&u, k, n);
      if (e != 0) {
        total += e != 'u' ? 1u : GLECMA_JSON_ESCAPE_MAX - 1u;
      } else {
        wide = wide || c > 0xFF;
      }
    }
    if (!glecma_kernel_work(call, stop - i)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  Build b;
  const GLECMA_KernelStatus status = build_begin(call, &b, total, wide);
  if (status != GLECMA_KSTATUS_DONE) {
    return status;
  }
  put_ascii(call, &b, "\"");
  for (uint32_t i = 0; i < n;) {
    Units u = units_of(operand(call, 0));
    uint32_t stop = i;
    while (stop < n && stop - i < STRETCH && json_escape_at(&u, stop, n) == 0) {
      stop++;
    }
    if (stop != i && !put(call, &b, call->args[0], i, stop)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    i = stop;
    u = units_of(operand(call, 0));
    uint32_t escapes = 0;
    for (; i < n && escapes < STRETCH / 8u; i++, escapes++) {
      const char e = json_escape_at(&u, i, n);
      if (e == 0) {
        break;
      }
      char text[GLECMA_JSON_ESCAPE_MAX + 1u];
      text[glecma_json_escape_write(e, unit(&u, i), text)] = '\0';
      put_ascii(call, &b, text);
    }
    if (escapes != 0 && !glecma_kernel_work(call, escapes)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  put_ascii(call, &b, "\"");
  return build_done(call, &b);
}
