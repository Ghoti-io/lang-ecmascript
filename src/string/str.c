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
 * the UTF-16 form. A long string that is made from others may be a view
 * instead: the same header, then the cell that holds the text and where in it
 * the string begins (documentation/design.md, "Strings"). UTF-8 is converted
 * only by cutil's length-delimited conversions; this file reads and writes
 * code units and never decodes a multi-byte form.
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
/** The flag bit that says the cell is a ViewCell. */
#define FLAG_VIEW 0x04u
/** The flag bit that says a concatenation made the string: the next one onto
 *  it leaves room to grow. */
#define FLAG_BUILT 0x08u
/** The flag bit that says a view's text is a BufferCell's. */
#define FLAG_BUFFER 0x10u

typedef struct {
  uint32_t length;    ///< Code units.
  uint8_t kind;       ///< A GLECMA_StringKind.
  uint8_t flags;      ///< FLAG_HASHED, FLAG_ATOM, FLAG_VIEW, FLAG_BUILT, FLAG_BUFFER.
  uint16_t reserved;  ///< Zero.
  uint32_t hash;      ///< Valid when FLAG_HASHED is set and `hash_epoch` is
                      ///< the agent's.
  uint32_t hash_epoch; ///< The agent's hash epoch `hash` was taken under.
  unsigned char text[]; ///< At offset 16: bytes, or uint16_t in host order.
} StringCell;

_Static_assert(offsetof(StringCell, text) == 16, "the header is sixteen bytes, and the text is 8-aligned");

// A string whose text another cell holds: a StringCell that is no view, or a
// BufferCell. Its first sixteen bytes are a StringCell's, and are read and
// written as one.
typedef struct {
  uint32_t header[4];
  GLECMA_Value owner; ///< Traced. Undefined only while the string is made.
  uint32_t offset;    ///< Where the text begins in the owner's, in units.
  uint32_t reserved;  ///< Zero.
} ViewCell;

// Text that views share and concatenation extends in place. Units `begin` to
// `end` are the text of some view and never change; the units outside them are
// free, and no view names one.
typedef struct {
  uint32_t capacity; ///< Units.
  uint32_t kind;     ///< A GLECMA_StringKind.
  uint32_t begin;
  uint32_t end;
  unsigned char text[]; ///< At offset 16, as a StringCell's.
} BufferCell;

_Static_assert(offsetof(BufferCell, text) == offsetof(StringCell, text), "an owner's text is at one offset");
_Static_assert(sizeof(ViewCell) == 32, "a view is two words more than a header");
_Static_assert(GLECMA_STRING_UNITS_MAX <= UINT32_MAX && GLECMA_STRING_UNITS_MAX == INT32_MAX,
    "a length fits the header and is an int32");

// A view's cell, from the pointer its header is read through. The two structs
// share no member that both access (the header is read and written only as a
// StringCell's, the rest only as a ViewCell's), and the conversion is here, from
// a pointer to no type, so that it is written once.
static const ViewCell * view_of(const void * cell) {
  return cell;
}

static ViewCell * view_of_mut(void * cell) {
  return cell;
}

// Where a string's text begins.
static const unsigned char * text8(const StringCell * s) {
  if ((s->flags & FLAG_VIEW) == 0) {
    return s->text;
  }
  const ViewCell * v = view_of(s);
  const unsigned char * owner = glecma_value_cell(v->owner);
  return owner + offsetof(StringCell, text) + (size_t)v->offset * (s->kind == GLECMA_STRING_LATIN1 ? 1u : 2u);
}

static const uint16_t * text16(const StringCell * s) {
  return (const uint16_t *)(const void *)text8(s);
}

// The text of a string being made, which is no view.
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

static void view_trace(GRHEAP_Tracer * tracer, void * payload) {
  grheap_trace_word(tracer, &((ViewCell *)payload)->owner);
}

static const GRHEAP_Type view_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript string view", sizeof(ViewCell), view_trace,
    NULL, NULL, string_snapshot, string_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_string_view_type(void) {
  return &view_type;
}

static GRHEAP_Result buffer_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type buffer_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript string buffer", sizeof(BufferCell), NULL,
    NULL, NULL, string_snapshot, buffer_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_string_buffer_type(void) {
  return &buffer_type;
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
  const GRHEAP_Type * type = glecma_type_of(agent, cell);
  return type == &string_type || type == &view_type ? cell : NULL;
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
  return s->kind == GLECMA_STRING_LATIN1 ? text8(s)[i] : text16(s)[i];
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
  return s->kind == GLECMA_STRING_LATIN1 ? text8(s) : NULL;
}

const uint16_t * glecma_string_value_utf16(GLECMA_Value v) {
  const StringCell * s = cell_of(v);
  return s->kind == GLECMA_STRING_UTF16 ? text16(s) : NULL;
}

GLECMA_Result glecma_string_new_space(GLECMA_Agent * agent, size_t n, bool wide, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (over_cap(agent, n)) {
    return too_long(failure);
  }
  const GLECMA_StringKind kind = wide || !latin1_form ? GLECMA_STRING_UTF16 : GLECMA_STRING_LATIN1;
  StringCell * s = NULL;
  return new_cell(agent, (uint32_t)n, kind, out_handle, &s, failure); // the heap fills a payload with zeros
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

/* ---- Strings made from others ------------------------------------------------- */

// The shortest result that is a view. A copy of fewer units costs about what
// a view does, and a short string holds on to no other's text.
#define SHARED_UNITS 256u
// A substring that is a view is at least this share of the text it keeps
// alive; a smaller one is copied.
#define SHARED_PART 8u
// The length from which a buffer's room is half its text and not all of it.
#define LONG_UNITS (UINT64_C(1) << 20)

/* The answer of an operation whose caller said, of a report of work, that the run is unwinding. */
static GLECMA_Result unwinding(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
  return GLECMA_ERR_LIMIT;
}

static BufferCell * buffer_of(const StringCell * s) {
  return glecma_value_cell(view_of(s)->owner);
}

// Copies units `from` to `end` of a string to unit `at` of the text another
// handle's string holds (`target` false: a cell just made) or its buffer does
// (`target` true), in chunks. Both are found again after every report, which
// may be a point at which a collection moves them.
static bool copy_polled(GLECMA_Agent * agent, GLECMA_Handle to, bool target, uint32_t at, GLECMA_Handle from_string,
    uint32_t from, uint32_t end, GLECMA_WorkPoll * poll) {
  while (from < end) {
    const uint32_t n = end - from > GLECMA_STRING_WORK_CHUNK ? GLECMA_STRING_WORK_CHUNK : end - from;
    const StringCell * source = string_of(agent, from_string);
    StringCell * dst = string_of(agent, to);
    unsigned char * text = target ? buffer_of(dst)->text : dst->text;
    const bool narrow = target ? buffer_of(dst)->kind == GLECMA_STRING_LATIN1 : dst->kind == GLECMA_STRING_LATIN1;
    if (narrow && source->kind == GLECMA_STRING_LATIN1) {
      memcpy(text + at, text8(source) + from, n);
    } else if (narrow) {
      for (uint32_t i = 0; i < n; i++) {
        text[at + i] = (unsigned char)text16(source)[from + i];
      }
    } else if (source->kind == GLECMA_STRING_UTF16) {
      memcpy((uint16_t *)(void *)text + at, text16(source) + from, (size_t)n * sizeof(uint16_t));
    } else {
      for (uint32_t i = 0; i < n; i++) {
        ((uint16_t *)(void *)text)[at + i] = text8(source)[from + i];
      }
    }
    from += n;
    at += n;
    if (!glecma_work_report(poll, n)) {
      return false;
    }
  }
  return true;
}

// Makes a handle and a view of no text yet, as new_cell does: it reads as the
// empty string until its owner is stored.
static GLECMA_Result new_view(GLECMA_Agent * agent, GLECMA_StringKind kind, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  GLECMA_Handle handle;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, &view_type, sizeof(ViewCell), &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  StringCell * s = cell;
  s->length = 0;
  s->kind = (uint8_t)kind;
  s->flags = FLAG_VIEW;
  s->reserved = 0;
  s->hash = 0;
  s->hash_epoch = 0;
  ViewCell * v = cell;
  v->offset = 0;
  v->reserved = 0;
  glecma_store(agent, v, &v->owner, GLECMA_UNDEFINED);
  (void)glecma_handle_set(agent, handle, glecma_value_from_cell(GLECMA_TAG_STRING, v));
  *out_handle = handle;
  return GLECMA_OK;
}

// The units past the text a new buffer has: as many as the text, so that what
// a loop of additions copies is at most twice what it adds; half as many for a
// long text, where the room costs more than the copies.
static uint64_t slack_for(uint64_t length) {
  return length < LONG_UNITS ? length : length / 2u;
}

// Whether the view `s` can grow by `n` units where its text is, at the back
// or at the front: no other view has taken the room there.
static bool has_room(const StringCell * s, bool back, uint32_t n) {
  const ViewCell * v = view_of(s);
  const BufferCell * b = buffer_of(s);
  return back ? v->offset + s->length == b->end && b->capacity - b->end >= n : v->offset == b->begin && b->begin >= n;
}

// A concatenation whose longer part was made by one, as a view of a buffer:
// the shorter part is written beside the longer where that lies when there is
// room, and both are copied to a buffer with room otherwise. `*done` is false
// when there was no memory for the buffer, and nothing has changed.
static GLECMA_Result concat_shared(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b, GLECMA_StringKind kind,
    GLECMA_Handle * out_handle, bool * done, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  const bool back = string_of(agent, a)->length >= string_of(agent, b)->length;
  const GLECMA_Handle longer = back ? a : b, shorter = back ? b : a;
  const uint32_t grown = string_of(agent, longer)->length, added = string_of(agent, shorter)->length;
  *done = false;
  GLECMA_Handle out;
  GLECMA_Result r = new_view(agent, kind, &out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const StringCell * x = string_of(agent, longer);
  if ((x->flags & FLAG_BUFFER) != 0 && x->kind == kind && has_room(x, back, added)) {
    const uint32_t offset = view_of(x)->offset;
    ViewCell * v = view_of_mut(string_of(agent, out));
    glecma_store(agent, v, &v->owner, view_of(x)->owner);
    const uint32_t at = back ? offset + grown : offset - added;
    BufferCell * buffer = buffer_of(string_of(agent, out));
    v->offset = back ? offset : at;
    // The room is taken before it is written: a report below may run other
    // code of the agent, which may extend the same text.
    if (back) {
      buffer->end = at + added;
    } else {
      buffer->begin = at;
    }
    if (!copy_polled(agent, out, true, at, shorter, 0, added, poll)) {
      return unwinding(failure);
    }
  } else {
    const uint64_t capacity = (uint64_t)grown + added + slack_for((uint64_t)grown + added);
    const uint64_t bytes = offsetof(BufferCell, text) + capacity * (kind == GLECMA_STRING_LATIN1 ? 1u : 2u);
    void * cell = NULL;
    if (bytes > SIZE_MAX / 2u ||
        glecma_alloc(agent, &buffer_type, (size_t)bytes, &cell, NULL) != GLECMA_OK) {
      glecma_handle_drop_last(agent);
      return GLECMA_OK;
    }
    BufferCell * buffer = cell;
    buffer->capacity = (uint32_t)capacity;
    buffer->kind = kind;
    buffer->begin = back ? 0u : (uint32_t)capacity - (grown + added);
    buffer->end = buffer->begin + grown + added;
    const uint32_t begin = buffer->begin;
    ViewCell * v = view_of_mut(string_of(agent, out));
    v->offset = begin;
    glecma_store(agent, v, &v->owner, glecma_value_from_cell(GLECMA_TAG_OBJECT, buffer));
    const uint32_t first = back ? grown : added;
    if (!copy_polled(agent, out, true, begin, a, 0, first, poll) ||
        !copy_polled(agent, out, true, begin + first, b, 0, back ? added : grown, poll)) {
      return unwinding(failure);
    }
  }
  StringCell * s = string_of(agent, out);
  s->length = grown + added;
  s->flags |= FLAG_BUILT | FLAG_BUFFER;
  *out_handle = out;
  *done = true;
  return GLECMA_OK;
}

GLECMA_Result glecma_string_concat_polled(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b,
    GLECMA_Handle * out_handle, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  const StringCell * x = string_of(agent, a);
  const StringCell * y = string_of(agent, b);
  if (x == NULL || y == NULL || out_handle == NULL) {
    return invalid(failure, "A handle that does not hold a string, or a NULL output");
  }
  const uint32_t first = x->length, second = y->length;
  const uint64_t length = (uint64_t)first + second;
  if (over_cap(agent, length)) {
    return too_long(failure);
  }
  if (second == 0) {
    return same_string(agent, a, out_handle, failure);
  }
  if (first == 0) {
    return same_string(agent, b, out_handle, failure);
  }
  const GLECMA_StringKind kind = x->kind == GLECMA_STRING_LATIN1 && y->kind == GLECMA_STRING_LATIN1
      ? GLECMA_STRING_LATIN1
      : GLECMA_STRING_UTF16;
  bool done = false;
  if (length >= SHARED_UNITS && ((first >= second ? x : y)->flags & FLAG_BUILT) != 0) {
    GLECMA_Result r = concat_shared(agent, a, b, kind, out_handle, &done, poll, failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  if (!done) {
    // The allocation is a GC point: the operands may move, so they are found
    // again through their handles, never through a pointer taken before.
    StringCell * s = NULL;
    GLECMA_Result r = new_cell(agent, (uint32_t)length, kind, out_handle, &s, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    s->flags |= FLAG_BUILT;
    if (!copy_polled(agent, *out_handle, false, 0, a, 0, first, poll) ||
        !copy_polled(agent, *out_handle, false, first, b, 0, second, poll)) {
      return unwinding(failure);
    }
  }
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

GLECMA_Result glecma_string_concat(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  return glecma_string_concat_polled(agent, a, b, out_handle, NULL, failure);
}

// The units of text a substring that shares the string's text would keep.
static uint32_t owned_units(const StringCell * s) {
  if ((s->flags & FLAG_VIEW) == 0) {
    return s->length;
  }
  const ViewCell * v = view_of(s);
  const void * owner = glecma_value_cell(v->owner);
  return (s->flags & FLAG_BUFFER) != 0 ? ((const BufferCell *)owner)->capacity : ((const StringCell *)owner)->length;
}

GLECMA_Result glecma_string_substring_polled(GLECMA_Agent * agent, GLECMA_Handle h, uint32_t start, uint32_t end,
    GLECMA_Handle * out_handle, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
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
  const uint32_t length = end - start;
  if (length >= SHARED_UNITS && length >= owned_units(x) / SHARED_PART) {
    GLECMA_Result r = new_view(agent, (GLECMA_StringKind)x->kind, out_handle, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Value owner = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, h, &owner);
    x = string_of(agent, h); // found again after the GC point
    StringCell * s = string_of(agent, *out_handle);
    ViewCell * v = view_of_mut(s);
    v->offset = start;
    if ((x->flags & FLAG_VIEW) != 0) {
      owner = view_of(x)->owner;
      v->offset += view_of(x)->offset;
    }
    s->flags |= x->flags & (FLAG_BUFFER | FLAG_BUILT); // still what a loop builds: `s = s.slice(1) + x`
    s->length = length;
    glecma_store(agent, v, &v->owner, owner);
    glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
    return GLECMA_OK;
  }
  // A copy of sixteen-bit text whose units all fit is held as bytes.
  GLECMA_StringKind kind = x->kind;
  if (kind == GLECMA_STRING_UTF16 && latin1_form) {
    kind = GLECMA_STRING_LATIN1;
    for (uint32_t i = start; i < end && kind == GLECMA_STRING_LATIN1;) {
      const uint32_t n = end - i > GLECMA_STRING_WORK_CHUNK ? GLECMA_STRING_WORK_CHUNK : end - i;
      if (!fits_latin1(text16(string_of(agent, h)) + i, n)) {
        kind = GLECMA_STRING_UTF16;
      }
      i += n;
      if (!glecma_work_report(poll, n)) {
        return unwinding(failure);
      }
    }
  }
  StringCell * s = NULL;
  GLECMA_Result r = new_cell(agent, length, kind, out_handle, &s, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!copy_polled(agent, *out_handle, false, 0, h, start, end, poll)) {
    return unwinding(failure);
  }
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

GLECMA_Result glecma_string_substring(GLECMA_Agent * agent, GLECMA_Handle h, uint32_t start, uint32_t end,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  return glecma_string_substring_polled(agent, h, start, end, out_handle, NULL, failure);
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
    return a->length == 0 || memcmp(text8(a), text8(b), (size_t)a->length * width) == 0;
  }
  const StringCell * narrow = a->kind == GLECMA_STRING_LATIN1 ? a : b;
  const StringCell * wide = a->kind == GLECMA_STRING_LATIN1 ? b : a;
  for (uint32_t i = 0; i < a->length; i++) {
    if (text8(narrow)[i] != text16(wide)[i]) {
      return false;
    }
  }
  return true;
}

static int cells_compare(const StringCell * a, const StringCell * b) {
  uint32_t n = a->length < b->length ? a->length : b->length;
  if (a->kind == GLECMA_STRING_LATIN1 && b->kind == GLECMA_STRING_LATIN1) {
    // Bytes compare as unsigned, which is the code units' order.
    int c = n == 0 ? 0 : memcmp(text8(a), text8(b), n);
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
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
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
      int c = memcmp(text8(x) + done, text8(y) + done, m);
      if (c != 0) {
        uint32_t i = done;
        while (text8(x)[i] == text8(y)[i]) {
          i++;
        }
        if (!glecma_work_report(poll, i - done + 1u)) {
          glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
          return GLECMA_ERR_LIMIT;
        }
        *out_order = c < 0 ? -1 : 1;
        return GLECMA_OK;
      }
      done += m;
      if (!glecma_work_report(poll, m)) {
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
        if (!glecma_work_report(poll, i - done + 1u)) {
          glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
          return GLECMA_ERR_LIMIT;
        }
        *out_order = u < v ? -1 : 1;
        return GLECMA_OK;
      }
    }
    done += m;
    if (!glecma_work_report(poll, m)) {
      glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
      return GLECMA_ERR_LIMIT;
    }
  }
  *out_order = total < other ? -1 : (total > other ? 1 : 0);
  return GLECMA_OK;
}

GLECMA_Result glecma_string_equal_polled(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b, bool * out_equal,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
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
    const unsigned char * u = text8(s);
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

_Static_assert(GLECMA_STRING_WORK_CHUNK % 4u == 0, "a chunk of work is a whole number of the hash's steps");

GLECMA_Result glecma_string_hash_polled(GLECMA_Agent * agent, GLECMA_Handle h, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure) {
  StringCell * s = string_of(agent, h);
  if (s == NULL) {
    return invalid(failure, "A handle that does not hold a string");
  }
  if ((s->flags & FLAG_HASHED) != 0 && s->hash_epoch == agent->hash_epoch) {
    return GLECMA_OK;
  }
  // As hash_cell, stopping after every chunk but the last, whose units are fewer than a chunk and more than none. The
  // string is found again after each report, which may move it.
  const uint64_t seed = agent->hash_seed;
  const uint32_t epoch = agent->hash_epoch;
  const uint32_t n = s->length;
  uint64_t x = finish(seed) ^ ((uint64_t)n * UINT64_C(0x9E3779B97F4A7C15));
  uint32_t i = 0;
  while (n - i >= GLECMA_STRING_WORK_CHUNK) {
    const uint32_t end = i + GLECMA_STRING_WORK_CHUNK;
    if (s->kind == GLECMA_STRING_LATIN1) {
      const unsigned char * u = text8(s);
      for (; i < end; i += 4) {
        const uint64_t c = (uint64_t)u[i] | (uint64_t)u[i + 1] << 16 | (uint64_t)u[i + 2] << 32 | (uint64_t)u[i + 3] << 48;
        HASH_STEP(x, c, seed);
      }
    } else {
      const uint16_t * u = text16(s);
      for (; i < end; i += 4) {
        const uint64_t c = (uint64_t)u[i] | (uint64_t)u[i + 1] << 16 | (uint64_t)u[i + 2] << 32 | (uint64_t)u[i + 3] << 48;
        HASH_STEP(x, c, seed);
      }
    }
    if (!glecma_work_report(poll, GLECMA_STRING_WORK_CHUNK)) {
      return unwinding(failure);
    }
    s = string_of(agent, h);
  }
  const uint32_t rest = n - i;
  uint64_t c = 0;
  for (; i + 4 <= n; i += 4) {
    c = (uint64_t)unit_at(s, i) | (uint64_t)unit_at(s, i + 1) << 16 | (uint64_t)unit_at(s, i + 2) << 32 |
        (uint64_t)unit_at(s, i + 3) << 48;
    HASH_STEP(x, c, seed);
  }
  c = 0;
  for (unsigned k = 0; i < n; i++, k++) {
    c |= (uint64_t)unit_at(s, i) << (16u * k);
  }
  HASH_STEP(x, c, seed);
  s->hash = (uint32_t)(finish(x) >> 32);
  s->hash_epoch = epoch;
  s->flags |= FLAG_HASHED;
  return glecma_work_report(poll, rest) ? GLECMA_OK : unwinding(failure);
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
      return n == 0 || memcmp(text8(s), u, n) == 0;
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
    return n == 0 || memcmp(text8(s), u, n * sizeof(uint16_t)) == 0;
  }
  for (size_t i = 0; i < n; i++) {
    if (text8(s)[i] != u[i]) {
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
          piece[j] = text8(s)[i + j];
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
