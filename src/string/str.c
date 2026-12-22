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
 * The string cell: a sixteen-byte header (the length, the kind, flags and the
 * cached hash) and the text, one byte a unit in the Latin-1 form and two in
 * the UTF-16 form. UTF-8 is converted only by cutil's length-delimited
 * conversions; this file reads and writes code units and never decodes a
 * multi-byte form.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "string/str.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-heap/heap.h>

#include <stddef.h>
#include <string.h>

/** The flag bit that says `hash` holds the string's hash, under the seed of
 *  the agent's hash epoch `hash_epoch`. */
#define FLAG_HASHED 0x01u
/** The flag bit that says the string is an atom: the one string of its code
 *  units in the agent's atom table. */
#define FLAG_ATOM 0x02u

typedef struct {
  uint32_t length;    ///< Code units.
  uint8_t kind;       ///< A GLECMA_StringKind, a flat one.
  uint8_t flags;      ///< FLAG_HASHED, FLAG_ATOM.
  uint16_t reserved;  ///< Zero.
  uint32_t hash;      ///< Valid when FLAG_HASHED is set and `hash_epoch` is
                      ///< the agent's.
  uint32_t hash_epoch; ///< The agent's hash epoch `hash` was taken under.
  unsigned char text[]; ///< At offset 16: bytes, or uint16_t in host order.
} StringCell;

_Static_assert(offsetof(StringCell, text) == 16, "the header is sixteen bytes, and the text is 8-aligned");
// The reserved kinds lie outside the flat range every reader here handles,
// and the kind field holds every kind.
_Static_assert(GLECMA_STRING_LATIN1 == 0 && GLECMA_STRING_UTF16 == 1 && GLECMA_STRING_FLAT_KINDS == 2,
    "the flat kinds are the first two");
_Static_assert(GLECMA_STRING_ROPE >= GLECMA_STRING_FLAT_KINDS && GLECMA_STRING_SLICE >= GLECMA_STRING_FLAT_KINDS,
    "a reserved kind must not be a flat kind: nothing reads one yet");
_Static_assert(GLECMA_STRING_KIND_COUNT - 1 <= UINT8_MAX, "the kind field holds every kind");
_Static_assert(GLECMA_STRING_UNITS_MAX <= UINT32_MAX && GLECMA_STRING_UNITS_MAX == INT32_MAX,
    "a length fits the header and is an int32");

static const uint16_t * text16(const StringCell * s) {
  return (const uint16_t *)(const void *)s->text;
}

static uint16_t * text16_mut(StringCell * s) {
  return (uint16_t *)(void *)s->text;
}

// The payload is plain data. A heap image copies it as it is; the cached hash
// is the old agent's seed's, so a restored string is read as not hashed. An
// atom stays an atom: the atom table that holds it is restored with it (an
// atom the image holds is reached from somewhere, so its table slot was
// written, not cleared).
static GRHEAP_Result string_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result string_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)reader;
  (void)user;
  ((StringCell *)payload)->flags &= (uint8_t)~FLAG_HASHED;
  return GRHEAP_OK;
}

static const GRHEAP_Type string_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript string", sizeof(StringCell), NULL,
    NULL, NULL, string_snapshot, string_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_string_type(void) {
  return &string_type;
}

// The test instrument, as the int32 form's: written only while no other
// thread uses the library.
static bool latin1_form = true;

bool glecma_string_latin1_form(void) {
  return latin1_form;
}

void glecma_string_set_latin1_form(bool on) {
  latin1_form = on;
}

/* ---- Finding a string ------------------------------------------------------- */

void * glecma_string_cell(const GLECMA_Agent * agent, GLECMA_Value value) {
  if (agent == NULL || !glecma_value_is_string(value)) {
    return NULL;
  }
  void * cell = glecma_value_cell(value);
  return grheap_type_of(agent->heap, cell) == &string_type ? cell : NULL;
}

static StringCell * string_of(const GLECMA_Agent * agent, GLECMA_Handle handle) {
  GLECMA_Value v;
  if (agent == NULL || glecma_handle_get(agent, handle, &v) != GLECMA_OK) {
    return NULL;
  }
  return glecma_string_cell(agent, v);
}

static const StringCell * cell_of(GLECMA_Value v) {
  return glecma_value_cell(v);
}

static uint16_t unit_at(const StringCell * s, uint32_t i) {
  return s->kind == GLECMA_STRING_LATIN1 ? s->text[i] : text16(s)[i];
}

/* ---- Refusals ----------------------------------------------------------------- */

static GLECMA_Result invalid(GLECMA_Failure * failure, const char * message) {
  glecma_failure_set(failure, GLECMA_ERR_INVALID, message, NULL, NULL, 0, NULL);
  return GLECMA_ERR_INVALID;
}

static GLECMA_Result too_long(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The string would be longer than the string_units cap", NULL,
      "string_units", 0, NULL);
  return GLECMA_ERR_LIMIT;
}

static bool header_ok(GLECMA_Failure * failure) {
  return failure == NULL || failure->size >= GLECMA_FAILURE_HEADER_SIZE;
}

static bool over_cap(const GLECMA_Agent * agent, uint64_t units) {
  return units > agent->options[GLECMA_OPTION_STRING_UNITS];
}

/* ---- Making a cell ------------------------------------------------------------- */

// Makes a handle and then a cell of `length` units of `kind`, the header
// written and the text not; points the handle at it. The handle is made
// first, so that once the cell exists nothing can fail. The allocation is a
// GC point: the caller finds every operand again afterwards.
static GLECMA_Result new_cell(GLECMA_Agent * agent, uint32_t length, GLECMA_StringKind kind,
    GLECMA_Handle * out_handle, StringCell ** out_cell, GLECMA_Failure * failure) {
  GLECMA_Handle handle;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  size_t bytes = offsetof(StringCell, text) + (size_t)length * (kind == GLECMA_STRING_LATIN1 ? 1u : 2u);
  void * cell = NULL;
  r = glecma_alloc(agent, &string_type, bytes, &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  StringCell * s = cell;
  s->length = length;
  s->kind = (uint8_t)kind;
  s->flags = 0;
  s->reserved = 0;
  s->hash = 0;
  s->hash_epoch = 0;
  (void)glecma_handle_set(agent, handle, glecma_value_from_cell(GLECMA_TAG_STRING, s));
  *out_handle = handle;
  *out_cell = s;
  return GLECMA_OK;
}

// A new handle naming the string another handle holds (an operation whose
// result is one of its operands).
static GLECMA_Result same_string(GLECMA_Agent * agent, GLECMA_Handle s, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  GLECMA_Value v;
  (void)glecma_handle_get(agent, s, &v);
  GLECMA_Result r = glecma_handle_new(agent, v, out_handle, failure);
  if (r == GLECMA_OK) {
    glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  }
  return r;
}

// Whether every unit fits in eight bits.
static bool fits_latin1(const uint16_t * units, size_t n) {
  uint16_t any = 0;
  for (size_t i = 0; i < n; i++) {
    any |= units[i];
  }
  return any <= 0xFFu;
}

// The form a string of these units is made in.
static GLECMA_StringKind form_for(const uint16_t * units, size_t n) {
  return latin1_form && fits_latin1(units, n) ? GLECMA_STRING_LATIN1 : GLECMA_STRING_UTF16;
}

static void write_units(StringCell * s, const uint16_t * units, size_t n) {
  if (s->kind == GLECMA_STRING_LATIN1) {
    for (size_t i = 0; i < n; i++) {
      s->text[i] = (unsigned char)units[i];
    }
  } else if (n > 0) {
    memcpy(s->text, units, n * sizeof(uint16_t));
  }
}

static GLECMA_Result check_make(GLECMA_Agent * agent, const void * units, size_t n, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (agent == NULL || out_handle == NULL || (units == NULL && n > 0)) {
    return invalid(failure, "A NULL agent, input or output");
  }
  if (over_cap(agent, n)) {
    return too_long(failure);
  }
  return GLECMA_OK;
}

GLECMA_Result glecma_string_from_latin1(GLECMA_Agent * agent, const uint8_t * units, size_t n,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Result r = check_make(agent, units, n, out_handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_StringKind kind = latin1_form ? GLECMA_STRING_LATIN1 : GLECMA_STRING_UTF16;
  StringCell * s = NULL;
  r = new_cell(agent, (uint32_t)n, kind, out_handle, &s, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (kind == GLECMA_STRING_LATIN1) {
    if (n > 0) {
      memcpy(s->text, units, n);
    }
  } else {
    for (size_t i = 0; i < n; i++) {
      text16_mut(s)[i] = units[i];
    }
  }
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

GLECMA_Result glecma_string_from_utf16(GLECMA_Agent * agent, const uint16_t * units, size_t n,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Result r = check_make(agent, units, n, out_handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  StringCell * s = NULL;
  r = new_cell(agent, (uint32_t)n, form_for(units, n), out_handle, &s, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  write_units(s, units, n);
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

const uint8_t * glecma_string_value_latin1(GLECMA_Value v) {
  const StringCell * s = cell_of(v);
  return s->kind == GLECMA_STRING_LATIN1 ? s->text : NULL;
}

GLECMA_Result glecma_string_new_space(GLECMA_Agent * agent, size_t n, bool wide, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (over_cap(agent, n)) {
    return too_long(failure);
  }
  const GLECMA_StringKind kind = wide || !latin1_form ? GLECMA_STRING_UTF16 : GLECMA_STRING_LATIN1;
  StringCell * s = NULL;
  GLECMA_Result r = new_cell(agent, (uint32_t)n, kind, out_handle, &s, failure);
  if (r == GLECMA_OK && n > 0) {
    memset(s->text, 0, n * (kind == GLECMA_STRING_LATIN1 ? 1u : 2u));
  }
  return r;
}

void glecma_string_write_latin1(GLECMA_Value v, uint32_t at, const uint8_t * units, size_t n) {
  StringCell * s = glecma_value_cell(v);
  if (s->kind == GLECMA_STRING_LATIN1) {
    if (n > 0) {
      memcpy(s->text + at, units, n);
    }
    return;
  }
  for (size_t i = 0; i < n; i++) {
    text16_mut(s)[at + i] = units[i];
  }
}

void glecma_string_write_utf16(GLECMA_Value v, uint32_t at, const uint16_t * units, size_t n) {
  StringCell * s = glecma_value_cell(v);
  if (s->kind == GLECMA_STRING_LATIN1) {
    for (size_t i = 0; i < n; i++) {
      s->text[at + i] = (unsigned char)units[i];
    }
  } else if (n > 0) {
    memcpy(text16_mut(s) + at, units, n * sizeof(uint16_t));
  }
}

// The UTF-16 a conversion is read into before its form is known, on the
// stack when it is short.
#define SMALL_UNITS 256u

GLECMA_Result glecma_string_from_utf8(GLECMA_Agent * agent, const char * bytes, size_t n, GCU_Utf_Rule rule,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL || (bytes == NULL && n > 0) || (unsigned)rule >= GCU_UTF_RULE_COUNT) {
    return invalid(failure, "A NULL agent, input or output, or a rule outside the list");
  }
  // ASCII is well-formed UTF-8 under every rule and is one unit a byte, so it
  // is copied as it is; anything else is cutil's to convert.
  unsigned char any = 0;
  for (size_t i = 0; i < n; i++) {
    any |= (unsigned char)bytes[i];
  }
  if (any < 0x80u) {
    return glecma_string_from_latin1(agent, (const uint8_t *)bytes, n, out_handle, failure);
  }
  size_t units = 0;
  size_t at = 0;
  GCU_Utf_Status st = gcu_utf8_to_utf16_n(bytes, n, NULL, 0, rule, &units, &at);
  if (st == GCU_UTF_ERR_MALFORMED) {
    GLECMA_Location where = {at, 0, 0};
    glecma_failure_set(failure, GLECMA_ERR_CORRUPT, "The UTF-8 is ill-formed under the rule chosen", &where, NULL,
        0, NULL);
    return GLECMA_ERR_CORRUPT;
  }
  if (st != GCU_UTF_OK) {
    return invalid(failure, "The UTF-8 conversion refused its arguments");
  }
  if (over_cap(agent, units)) {
    return too_long(failure);
  }
  uint16_t small[SMALL_UNITS];
  uint16_t * buffer = small;
  if (units > SMALL_UNITS) {
    uint64_t refusals = grcore_context_memory_refusals(agent->context);
    buffer = gcu_allocator_malloc(agent->allocator, units * sizeof(uint16_t));
    if (buffer == NULL) {
      return glecma_agent_alloc_failed(agent->context, refusals, failure);
    }
  }
  st = gcu_utf8_to_utf16_n(bytes, n, buffer, units, rule, &units, NULL);
  GLECMA_Result r = st == GCU_UTF_OK ? glecma_string_from_utf16(agent, buffer, units, out_handle, failure)
                                     : invalid(failure, "The UTF-8 conversion did not repeat its measurement");
  if (buffer != small) {
    gcu_allocator_free(agent->allocator, buffer);
  }
  return r;
}

/* Reports `units` of work to a polling caller; false when the caller says the run is unwinding. */
static bool report_work(GLECMA_StringPoll * poll, uint64_t units) {
  if (poll == NULL || poll->work == NULL || units == 0) {
    return true;
  }
  if (!poll->work(poll->context, units)) {
    poll->aborted = true;
    return false;
  }
  return true;
}

GLECMA_Result glecma_string_concat_polled(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b,
    GLECMA_Handle * out_handle, GLECMA_StringPoll * poll, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  const StringCell * x = string_of(agent, a);
  const StringCell * y = string_of(agent, b);
  if (x == NULL || y == NULL || out_handle == NULL) {
    return invalid(failure, "A handle that does not hold a string, or a NULL output");
  }
  uint64_t length = (uint64_t)x->length + y->length;
  if (over_cap(agent, length)) {
    return too_long(failure);
  }
  if (y->length == 0) {
    return same_string(agent, a, out_handle, failure);
  }
  if (x->length == 0) {
    return same_string(agent, b, out_handle, failure);
  }
  GLECMA_StringKind kind = x->kind == GLECMA_STRING_LATIN1 && y->kind == GLECMA_STRING_LATIN1
      ? GLECMA_STRING_LATIN1
      : GLECMA_STRING_UTF16;
  StringCell * s = NULL;
  GLECMA_Result r = new_cell(agent, (uint32_t)length, kind, out_handle, &s, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  // The allocation was a GC point: the operands may have moved, so they are
  // found again through their handles, never through a pointer taken before.
  x = string_of(agent, a);
  y = string_of(agent, b);
  const StringCell * parts[2] = {x, y};
  uint32_t at = 0;
  for (int p = 0; p < 2; p++) {
    for (uint32_t done = 0; done < parts[p]->length;) {
      uint32_t n = parts[p]->length - done;
      if (n > GLECMA_STRING_WORK_CHUNK) {
        n = GLECMA_STRING_WORK_CHUNK;
      }
      const StringCell * part = parts[p];
      StringCell * dst = (StringCell *)string_of(agent, *out_handle);
      if (kind == GLECMA_STRING_LATIN1) {
        memcpy(dst->text + at, part->text + done, n);
      } else if (part->kind == GLECMA_STRING_UTF16) {
        memcpy(text16_mut(dst) + at, text16(part) + done, (size_t)n * sizeof(uint16_t));
      } else {
        for (uint32_t i = 0; i < n; i++) {
          text16_mut(dst)[at + i] = part->text[done + i];
        }
      }
      done += n;
      at += n;
      if (!report_work(poll, n)) {
        glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
        return GLECMA_ERR_LIMIT;
      }
      // A poll may be a point at which a collection moves things: find the operands again.
      parts[0] = string_of(agent, a);
      parts[1] = string_of(agent, b);
    }
  }
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

GLECMA_Result glecma_string_concat(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  return glecma_string_concat_polled(agent, a, b, out_handle, NULL, failure);
}

GLECMA_Result glecma_string_substring(GLECMA_Agent * agent, GLECMA_Handle h, uint32_t start, uint32_t end,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  const StringCell * x = string_of(agent, h);
  if (x == NULL || out_handle == NULL) {
    return invalid(failure, "A handle that does not hold a string, or a NULL output");
  }
  if (start > end || end > x->length) {
    return invalid(failure, "A substring range outside the string");
  }
  if (start == 0 && end == x->length) {
    return same_string(agent, h, out_handle, failure);
  }
  uint32_t length = end - start;
  // A substring of sixteen-bit text whose units all fit is held as bytes, so
  // that a string's form depends only on its units.
  GLECMA_StringKind kind = x->kind == GLECMA_STRING_LATIN1 ? GLECMA_STRING_LATIN1
                                                           : form_for(text16(x) + start, length);
  StringCell * s = NULL;
  GLECMA_Result r = new_cell(agent, length, kind, out_handle, &s, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  x = string_of(agent, h); // found again after the GC point
  if (x->kind == GLECMA_STRING_LATIN1) {
    if (kind == GLECMA_STRING_LATIN1) {
      memcpy(s->text, x->text + start, length);
    } else {
      for (uint32_t i = 0; i < length; i++) {
        text16_mut(s)[i] = x->text[start + i];
      }
    }
  } else {
    write_units(s, text16(x) + start, length);
  }
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

/* ---- Reading ---------------------------------------------------------------------- */

GLECMA_Result glecma_string_length(const GLECMA_Agent * agent, GLECMA_Handle h, uint32_t * out_length) {
  const StringCell * s = string_of(agent, h);
  if (s == NULL || out_length == NULL) {
    return GLECMA_ERR_INVALID;
  }
  *out_length = s->length;
  return GLECMA_OK;
}

GLECMA_Result glecma_string_unit_at(const GLECMA_Agent * agent, GLECMA_Handle h, uint32_t index,
    uint16_t * out_unit) {
  const StringCell * s = string_of(agent, h);
  if (s == NULL || out_unit == NULL || index >= s->length) {
    return GLECMA_ERR_INVALID;
  }
  *out_unit = unit_at(s, index);
  return GLECMA_OK;
}

GLECMA_Result glecma_string_units(const GLECMA_Agent * agent, GLECMA_Handle h, uint32_t start, uint32_t count,
    uint16_t * out) {
  const StringCell * s = string_of(agent, h);
  if (s == NULL || (out == NULL && count > 0) || start > s->length || count > s->length - start) {
    return GLECMA_ERR_INVALID;
  }
  for (uint32_t i = 0; i < count; i++) {
    out[i] = unit_at(s, start + i);
  }
  return GLECMA_OK;
}

GLECMA_Result glecma_string_kind(const GLECMA_Agent * agent, GLECMA_Handle h, GLECMA_StringKind * out_kind) {
  const StringCell * s = string_of(agent, h);
  if (s == NULL || out_kind == NULL) {
    return GLECMA_ERR_INVALID;
  }
  *out_kind = (GLECMA_StringKind)s->kind;
  return GLECMA_OK;
}

uint32_t glecma_string_value_length(GLECMA_Value v) {
  return cell_of(v)->length;
}

uint16_t glecma_string_value_unit_at(GLECMA_Value v, uint32_t index) {
  return unit_at(cell_of(v), index);
}

static bool cells_equal(const StringCell * a, const StringCell * b) {
  if (a == b) {
    return true;
  }
  if (a->length != b->length) {
    return false;
  }
  if (a->kind == b->kind) {
    size_t width = a->kind == GLECMA_STRING_LATIN1 ? 1u : 2u;
    return a->length == 0 || memcmp(a->text, b->text, (size_t)a->length * width) == 0;
  }
  const StringCell * narrow = a->kind == GLECMA_STRING_LATIN1 ? a : b;
  const StringCell * wide = a->kind == GLECMA_STRING_LATIN1 ? b : a;
  for (uint32_t i = 0; i < a->length; i++) {
    if (narrow->text[i] != text16(wide)[i]) {
      return false;
    }
  }
  return true;
}

static int cells_compare(const StringCell * a, const StringCell * b) {
  uint32_t n = a->length < b->length ? a->length : b->length;
  if (a->kind == GLECMA_STRING_LATIN1 && b->kind == GLECMA_STRING_LATIN1) {
    // Bytes compare as unsigned, which is the code units' order.
    int c = n == 0 ? 0 : memcmp(a->text, b->text, n);
    if (c != 0) {
      return c < 0 ? -1 : 1;
    }
  } else {
    for (uint32_t i = 0; i < n; i++) {
      uint16_t x = unit_at(a, i);
      uint16_t y = unit_at(b, i);
      if (x != y) {
        return x < y ? -1 : 1;
      }
    }
  }
  return a->length < b->length ? -1 : (a->length > b->length ? 1 : 0);
}

bool glecma_string_value_equal(GLECMA_Value a, GLECMA_Value b) {
  return cells_equal(cell_of(a), cell_of(b));
}

int glecma_string_value_compare(GLECMA_Value a, GLECMA_Value b) {
  return cells_compare(cell_of(a), cell_of(b));
}

/* The code unit order and equality of two strings, in chunks that report their work. */
GLECMA_Result glecma_string_compare_polled(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b, int * out_order,
    GLECMA_StringPoll * poll, GLECMA_Failure * failure) {
  const StringCell * x = string_of(agent, a);
  const StringCell * y = string_of(agent, b);
  if (x == NULL || y == NULL || out_order == NULL) {
    return invalid(failure, "A handle that does not hold a string, or a NULL output");
  }
  uint32_t n = x->length < y->length ? x->length : y->length;
  uint32_t total = x->length;
  uint32_t other = y->length;
  for (uint32_t done = 0; done < n;) {
    uint32_t m = n - done;
    if (m > GLECMA_STRING_WORK_CHUNK) {
      m = GLECMA_STRING_WORK_CHUNK;
    }
    x = string_of(agent, a);
    y = string_of(agent, b);
    if (x->kind == GLECMA_STRING_LATIN1 && y->kind == GLECMA_STRING_LATIN1) {
      // Bytes compare as unsigned, which is the code units' order; a chunk is read by the library at once.
      int c = memcmp(x->text + done, y->text + done, m);
      if (c != 0) {
        uint32_t i = done;
        while (x->text[i] == y->text[i]) {
          i++;
        }
        if (!report_work(poll, i - done + 1u)) {
          glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
          return GLECMA_ERR_LIMIT;
        }
        *out_order = c < 0 ? -1 : 1;
        return GLECMA_OK;
      }
      done += m;
      if (!report_work(poll, m)) {
        glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
        return GLECMA_ERR_LIMIT;
      }
      continue;
    }
    for (uint32_t i = done; i < done + m; i++) {
      uint16_t u = unit_at(x, i);
      uint16_t v = unit_at(y, i);
      if (u != v) {
        // The work done to find the difference is reported before the answer.
        if (!report_work(poll, i - done + 1u)) {
          glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
          return GLECMA_ERR_LIMIT;
        }
        *out_order = u < v ? -1 : 1;
        return GLECMA_OK;
      }
    }
    done += m;
    if (!report_work(poll, m)) {
      glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
      return GLECMA_ERR_LIMIT;
    }
  }
  *out_order = total < other ? -1 : (total > other ? 1 : 0);
  return GLECMA_OK;
}

GLECMA_Result glecma_string_equal_polled(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b, bool * out_equal,
    GLECMA_StringPoll * poll, GLECMA_Failure * failure) {
  const StringCell * x = string_of(agent, a);
  const StringCell * y = string_of(agent, b);
  if (x == NULL || y == NULL || out_equal == NULL) {
    return invalid(failure, "A handle that does not hold a string, or a NULL output");
  }
  if (x->length != y->length) {
    *out_equal = false; // lengths differ: no unit is read
    return GLECMA_OK;
  }
  int order = 0;
  GLECMA_Result r = glecma_string_compare_polled(agent, a, b, &order, poll, failure);
  if (r == GLECMA_OK) {
    *out_equal = order == 0;
  }
  return r;
}

GLECMA_Result glecma_string_equal(const GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b, bool * out_equal) {
  const StringCell * x = string_of(agent, a);
  const StringCell * y = string_of(agent, b);
  if (x == NULL || y == NULL || out_equal == NULL) {
    return GLECMA_ERR_INVALID;
  }
  *out_equal = cells_equal(x, y);
  return GLECMA_OK;
}

GLECMA_Result glecma_string_compare(const GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b,
    int * out_order) {
  const StringCell * x = string_of(agent, a);
  const StringCell * y = string_of(agent, b);
  if (x == NULL || y == NULL || out_order == NULL) {
    return GLECMA_ERR_INVALID;
  }
  *out_order = cells_compare(x, y);
  return GLECMA_OK;
}

/* ---- The hash ---------------------------------------------------------------------- */

// Over code units, four to a 64-bit chunk built by shifts, so that a string
// hashes the same in either form and on every target; the seed enters every
// step. The keyed-hash requirements (flooding, the seed's draw and the
// host's override) are the property-key layer's, which tests them.
static uint64_t finish(uint64_t x) {
  x ^= x >> 30;
  x *= UINT64_C(0xBF58476D1CE4E5B9);
  x ^= x >> 27;
  x *= UINT64_C(0x94D049BB133111EB);
  return x ^ (x >> 31);
}

#define HASH_STEP(h, c, seed)                                                                                \
  do {                                                                                                        \
    (h) = ((h) ^ (c)) * UINT64_C(0x9FB21C651E98DF25);                                                         \
    (h) ^= ((h) >> 29) + (seed);                                                                              \
  } while (0)

static uint32_t hash_cell(uint64_t seed, const StringCell * s) {
  uint64_t h = finish(seed) ^ ((uint64_t)s->length * UINT64_C(0x9E3779B97F4A7C15));
  uint32_t n = s->length;
  uint32_t i = 0;
  uint64_t c;
  if (s->kind == GLECMA_STRING_LATIN1) {
    const unsigned char * u = s->text;
    for (; i + 4 <= n; i += 4) {
      c = (uint64_t)u[i] | (uint64_t)u[i + 1] << 16 | (uint64_t)u[i + 2] << 32 | (uint64_t)u[i + 3] << 48;
      HASH_STEP(h, c, seed);
    }
  } else {
    const uint16_t * u = text16(s);
    for (; i + 4 <= n; i += 4) {
      c = (uint64_t)u[i] | (uint64_t)u[i + 1] << 16 | (uint64_t)u[i + 2] << 32 | (uint64_t)u[i + 3] << 48;
      HASH_STEP(h, c, seed);
    }
  }
  c = 0;
  for (unsigned k = 0; i < n; i++, k++) {
    c |= (uint64_t)unit_at(s, i) << (16u * k);
  }
  HASH_STEP(h, c, seed);
  return (uint32_t)(finish(h) >> 32);
}

uint32_t glecma_string_hash_units(uint64_t seed, const uint16_t * units, size_t n) {
  uint64_t h = finish(seed) ^ ((uint64_t)n * UINT64_C(0x9E3779B97F4A7C15));
  size_t i = 0;
  uint64_t c;
  for (; i + 4 <= n; i += 4) {
    c = (uint64_t)units[i] | (uint64_t)units[i + 1] << 16 | (uint64_t)units[i + 2] << 32 |
        (uint64_t)units[i + 3] << 48;
    HASH_STEP(h, c, seed);
  }
  c = 0;
  for (unsigned k = 0; i < n; i++, k++) {
    c |= (uint64_t)units[i] << (16u * k);
  }
  HASH_STEP(h, c, seed);
  return (uint32_t)(finish(h) >> 32);
}

uint32_t glecma_string_value_hash(const GLECMA_Agent * agent, GLECMA_Value v) {
  StringCell * s = glecma_value_cell(v);
  if ((s->flags & FLAG_HASHED) == 0 || s->hash_epoch != agent->hash_epoch) {
    // Plain data, not a reference: no store entry is needed. A hash taken
    // under an earlier seed (before a rehash) is taken again.
    s->hash = hash_cell(agent->hash_seed, s);
    s->hash_epoch = agent->hash_epoch;
    s->flags |= FLAG_HASHED;
  }
  return s->hash;
}

uint32_t glecma_string_hash_latin1(uint64_t seed, const uint8_t * units, size_t n) {
  uint64_t h = finish(seed) ^ ((uint64_t)n * UINT64_C(0x9E3779B97F4A7C15));
  size_t i = 0;
  uint64_t c;
  for (; i + 4 <= n; i += 4) {
    c = (uint64_t)units[i] | (uint64_t)units[i + 1] << 16 | (uint64_t)units[i + 2] << 32 |
        (uint64_t)units[i + 3] << 48;
    HASH_STEP(h, c, seed);
  }
  c = 0;
  for (unsigned k = 0; i < n; i++, k++) {
    c |= (uint64_t)units[i] << (16u * k);
  }
  HASH_STEP(h, c, seed);
  return (uint32_t)(finish(h) >> 32);
}

uint32_t glecma_string_value_hash_under(uint64_t seed, GLECMA_Value v) {
  return hash_cell(seed, cell_of(v));
}

/* ---- Atoms ------------------------------------------------------------------------- */

bool glecma_string_value_is_atom(GLECMA_Value v) {
  return (cell_of(v)->flags & FLAG_ATOM) != 0;
}

void glecma_string_value_mark_atom(GLECMA_Value v) {
  // Plain data in an immutable string: no store entry is needed.
  ((StringCell *)glecma_value_cell(v))->flags |= FLAG_ATOM;
}

bool glecma_string_value_equals_units(GLECMA_Value v, const void * units, size_t n, bool wide) {
  const StringCell * s = cell_of(v);
  if ((size_t)s->length != n) {
    return false;
  }
  if (!wide) {
    const uint8_t * u = units;
    if (s->kind == GLECMA_STRING_LATIN1) {
      return n == 0 || memcmp(s->text, u, n) == 0;
    }
    for (size_t i = 0; i < n; i++) {
      if (text16(s)[i] != u[i]) {
        return false;
      }
    }
    return true;
  }
  const uint16_t * u = units;
  if (s->kind == GLECMA_STRING_UTF16) {
    return n == 0 || memcmp(s->text, u, n * sizeof(uint16_t)) == 0;
  }
  for (size_t i = 0; i < n; i++) {
    if (s->text[i] != u[i]) {
      return false;
    }
  }
  return true;
}

GLECMA_Result glecma_string_make_word(GLECMA_Agent * agent, const void * units, size_t n, bool wide,
    GRHEAP_Lifetime lifetime, GLECMA_Value * out_word, GLECMA_Failure * failure) {
  GLECMA_StringKind kind = !wide ? (latin1_form ? GLECMA_STRING_LATIN1 : GLECMA_STRING_UTF16)
                                 : form_for(units, n);
  size_t bytes = offsetof(StringCell, text) + n * (kind == GLECMA_STRING_LATIN1 ? 1u : 2u);
  void * cell = NULL;
  GLECMA_Result r = glecma_alloc_with(agent, &string_type, bytes, lifetime, &cell, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  StringCell * s = cell;
  s->length = (uint32_t)n;
  s->kind = (uint8_t)kind;
  s->flags = 0;
  s->reserved = 0;
  s->hash = 0;
  s->hash_epoch = 0;
  if (!wide) {
    const uint8_t * u = units;
    if (kind == GLECMA_STRING_LATIN1) {
      if (n > 0) {
        memcpy(s->text, u, n);
      }
    } else {
      for (size_t i = 0; i < n; i++) {
        text16_mut(s)[i] = u[i];
      }
    }
  } else {
    write_units(s, units, n);
  }
  *out_word = glecma_value_from_cell(GLECMA_TAG_STRING, s);
  return GLECMA_OK;
}

GLECMA_Result glecma_string_hash(GLECMA_Agent * agent, GLECMA_Handle h, uint32_t * out_hash) {
  GLECMA_Value v;
  if (string_of(agent, h) == NULL || out_hash == NULL) {
    return GLECMA_ERR_INVALID;
  }
  (void)glecma_handle_get(agent, h, &v);
  *out_hash = glecma_string_value_hash(agent, v);
  return GLECMA_OK;
}

/* ---- To UTF-8 ------------------------------------------------------------------------ */

GLECMA_Result glecma_string_to_utf8(const GLECMA_Agent * agent, GLECMA_Handle h, GCU_Utf_Rule rule, char * out,
    size_t capacity, size_t * written, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  const StringCell * s = string_of(agent, h);
  if (s == NULL || (unsigned)rule >= GCU_UTF_RULE_COUNT || (out == NULL && capacity != 0)) {
    return invalid(failure, "A handle that does not hold a string, a rule outside the list, or a NULL destination");
  }
  size_t need = 0;
  size_t at = 0;
  GCU_Utf_Status st = GCU_UTF_OK;
  if (s->kind == GLECMA_STRING_UTF16) {
    st = gcu_utf16_to_utf8_n(text16(s), s->length, out, capacity, rule, &need, &at);
  } else {
    // Latin-1 holds no surrogate, so cutil converts it in pieces widened on
    // the stack: measured first, so that nothing is written unless it fits.
    uint16_t piece[SMALL_UNITS];
    for (int pass = 0; pass < 2 && st == GCU_UTF_OK; pass++) {
      if (pass == 1 && (out == NULL || need > capacity)) {
        break;
      }
      size_t total = 0;
      for (uint32_t i = 0; i < s->length && st == GCU_UTF_OK; i += SMALL_UNITS) {
        uint32_t k = s->length - i < SMALL_UNITS ? s->length - i : SMALL_UNITS;
        for (uint32_t j = 0; j < k; j++) {
          piece[j] = s->text[i + j];
        }
        size_t w = 0;
        st = pass == 0 ? gcu_utf16_to_utf8_n(piece, k, NULL, 0, rule, &w, NULL)
                       : gcu_utf16_to_utf8_n(piece, k, out + total, capacity - total, rule, &w, NULL);
        total += w;
      }
      if (pass == 0) {
        need = total;
      }
    }
    if (st == GCU_UTF_OK && need > capacity && out != NULL) {
      st = GCU_UTF_ERR_CAPACITY;
    }
  }
  if (written != NULL && (st == GCU_UTF_OK || st == GCU_UTF_ERR_CAPACITY)) {
    *written = need;
  }
  if (st == GCU_UTF_ERR_MALFORMED) {
    GLECMA_Location where = {at, 0, 0};
    glecma_failure_set(failure, GLECMA_ERR_CORRUPT, "The string holds an unpaired surrogate", &where, NULL, 0, NULL);
    return GLECMA_ERR_CORRUPT;
  }
  if (st == GCU_UTF_ERR_CAPACITY) {
    return invalid(failure, "The destination is too small; the size needed is reported");
  }
  if (st != GCU_UTF_OK) {
    return invalid(failure, "The UTF-8 conversion refused its arguments");
  }
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}
