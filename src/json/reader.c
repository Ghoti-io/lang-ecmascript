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
 * The reader of JSON text (json/reader.h).
 *
 * A part is a run of steps. Each step makes what it needs first and writes the state last, so a step that is refused is done again from its
 * beginning, and nothing before it is.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "json/reader.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/array.h"
#include "object/methods.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "realm/realm.h"
#include "string/str.h"

#include <string.h>

/* Where the reader is. */
enum {
  P_VALUE,      ///< Before a value.
  P_FIRST,      ///< Behind `[`: a value, or the end.
  P_FIRST_NAME, ///< Behind `{`: a name, or the end.
  P_NAME,       ///< Behind a comma in an object.
  P_COLON,      ///< Behind a name.
  P_AFTER,      ///< Behind a value: a comma, or the end of the container or of the text.
  P_STRING,     ///< In a string: its end is being looked for.
  P_COPY,       ///< Behind a long string: its units are being written.
  P_KEY,        ///< Behind a long name: its key is to be made.
  P_NUMBER,     ///< In a numeral, one phase for each place in its grammar.
  P_MINUS = P_NUMBER,
  P_ZERO,
  P_INTEGER,
  P_POINT,
  P_FRACTION,
  P_E,
  P_E_SIGN,
  P_EXPONENT,
  P_NUMBER_END, ///< Behind a numeral: its value is to be made.
  P_CLOSE,      ///< A container has ended.
  P_RECORD,     ///< A primitive is read, and its record is to be made.
  P_PUT,        ///< A value is read, its record is made, and it goes into its container.
  P_PUT_RECORD, ///< Then its record does.
  P_COUNT
};

/* A stretch of the stack: the one before it, and this many levels of three words each. */
enum { SEGMENT_LEVELS = 256, LEVEL_WORDS = 3, SEGMENT_WORDS = 1 + SEGMENT_LEVELS * LEVEL_WORDS };

/* A string of at most this many units is put together outside the heap. */
#define SHORT_UNITS 256u

#define TRACED_WORDS 7u
_Static_assert(offsetof(GLECMA_JsonReader, record) == (TRACED_WORDS - 1u) * sizeof(GLECMA_Value), "the traced words come first");

/* ---- The heap type ------------------------------------------------------------------------------------------------- */

static void reader_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Value * words = payload;
  for (unsigned i = 0; i < TRACED_WORDS; i++) {
    grheap_trace_word(tracer, &words[i]);
  }
}

static GRHEAP_Result reader_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

/* No run goes on from an image, so a reader in one belonged to nothing any more. It comes back unusable, and what the image says of its state
 * is never used. */
static GRHEAP_Result reader_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)context;
  (void)reader;
  (void)user;
  ((GLECMA_JsonReader *)payload)->phase = P_COUNT;
  return GRHEAP_OK;
}

static const GRHEAP_Type reader_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript json reader", sizeof(GLECMA_JsonReader), reader_trace,
    NULL, NULL, reader_snapshot, reader_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_json_reader_type(void) {
  return &reader_type;
}

bool glecma_value_is_json_reader(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_object(v) && grheap_type_of(agent->heap, glecma_value_cell(v)) == &reader_type;
}

GLECMA_Result glecma_json_reader_new(GLECMA_Agent * agent, bool records, uint64_t nesting, GLECMA_Handle * out_reader,
    GLECMA_Failure * failure) {
  GLECMA_Handle made;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &made, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, &reader_type, sizeof(GLECMA_JsonReader), &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_JsonReader * j = cell;
  GLECMA_Value * words = cell;
  for (unsigned i = 0; i < TRACED_WORDS; i++) {
    glecma_store(agent, j, &words[i], GLECMA_UNDEFINED);
  }
  j->nesting = nesting;
  j->records = records;
  j->phase = P_VALUE;
  (void)glecma_handle_set(agent, made, glecma_value_from_cell(GLECMA_TAG_OBJECT, j));
  *out_reader = made;
  return GLECMA_OK;
}

/* ---- One part of a reading ----------------------------------------------------------------------------------------- */

typedef struct Part {
  GLECMA_Agent * agent;
  GLECMA_Handle reader, text, object_prototype, array_prototype;
  GLECMA_WorkPoll * poll;
  GLECMA_Failure * failure;
  GLECMA_JsonStep step;
  uint32_t length; // of the text
  uint64_t spent;
} Part;

static GLECMA_Value word_in(const Part * p, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(p->agent, h, &v);
  return v;
}

static GLECMA_JsonReader * at(const Part * p) {
  return glecma_value_cell(word_in(p, p->reader));
}

static void put(const Part * p, GLECMA_Value * slot, GLECMA_Value v) {
  glecma_store(p->agent, at(p), slot, v);
}

/* The text's units. It is found again after whatever may move it. */
typedef struct Units {
  const uint8_t * bytes;
  const uint16_t * words;
} Units;

static Units units_of(const Part * p) {
  const GLECMA_Value text = word_in(p, p->text);
  Units u = {glecma_string_value_latin1(text), NULL};
  if (u.bytes == NULL) {
    u.words = glecma_string_value_utf16(text);
  }
  return u;
}

static inline uint16_t unit(const Units * u, uint32_t i) {
  return u->bytes != NULL ? u->bytes[i] : u->words[i];
}

static GLECMA_Result syntax(Part * p, uint32_t where) {
  at(p)->at = where;
  p->step = GLECMA_JSON_SYNTAX;
  return GLECMA_OK;
}

/* ---- Strings ------------------------------------------------------------------------------------------------------- */

static int hex_digit(uint16_t c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* The unit an escape stands for, `*i` on its backslash, and past it afterwards; or -1 with `*i` on what is no escape, which is the
 * text's length when that ends in it. */
static int32_t escape(const Units * u, uint32_t length, uint32_t * i) {
  if (++*i >= length) {
    return -1;
  }
  const uint16_t c = unit(u, *i);
  if (c == 'u') {
    int32_t value = 0;
    for (int k = 0; k < 4; k++) {
      const int digit = ++*i < length ? hex_digit(unit(u, *i)) : -1;
      if (digit < 0) {
        return -1;
      }
      value = value * 16 + digit;
    }
    ++*i;
    return value;
  }
  static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
  for (size_t k = 0; k < sizeof(from) - 1u; k++) {
    if (c == (uint8_t)from[k]) {
      ++*i;
      return (uint8_t)to[k];
    }
  }
  return -1;
}

/* Writes the units from `*i` on, escapes read, until `count` are written. The text was found good up to there. */
static void write_out(const Units * u, uint32_t length, uint32_t * i, uint16_t * out, uint32_t count) {
  for (uint32_t k = 0; k < count; k++) {
    const uint16_t c = unit(u, *i);
    if (c == '\\') {
      out[k] = (uint16_t)escape(u, length, i);
    } else {
      out[k] = c;
      ++*i;
    }
  }
}

/* The string token is read: its value, or its key, goes to the state. */
static GLECMA_Result string_made(Part * p, GLECMA_Value v) {
  GLECMA_JsonReader * j = at(p);
  if (j->naming) {
    put(p, &j->key, v);
    j->phase = P_COLON;
  } else {
    put(p, &j->value, v);
    j->phase = j->records ? P_RECORD : P_PUT;
  }
  return GLECMA_OK;
}

/* Looks for the string's end, at most `budget` units on. */
static GLECMA_Result string_step(Part * p, uint32_t budget) {
  GLECMA_JsonReader * j = at(p);
  const Units u = units_of(p);
  const uint32_t limit = p->length - j->at < budget ? p->length : j->at + budget;
  uint32_t i = j->at, length = j->length, any = 0;
  while (i < limit) {
    const uint16_t c = unit(&u, i);
    if (c == '"') {
      break;
    }
    if (c < 0x20) {
      return syntax(p, i);
    }
    if (c == '\\') {
      const int32_t v = escape(&u, p->length, &i); // it may pass `limit` by five units
      if (v < 0) {
        return syntax(p, i);
      }
      any |= (uint32_t)v;
      j->escaped = 1;
    } else {
      any |= c;
      i++;
    }
    length++;
  }
  p->spent += i - j->at;
  j->at = i;
  j->length = length;
  j->wide |= any > 0xFF;
  if (i >= p->length) {
    return syntax(p, p->length);
  }
  if (i >= limit) {
    return GLECMA_OK; // more of it in the next step
  }
  // The end is found. Until the state says so, a refusal finds it again at once: `at` is on it.
  const uint32_t end = i;
  GLECMA_Handle made;
  GLECMA_Result r = GLECMA_OK;
  if (length > SHORT_UNITS) {
    if (j->escaped || length > GLECMA_WORK_CHUNK) {
      r = glecma_string_new_space(p->agent, length, j->wide != 0, &made, p->failure);
      if (r != GLECMA_OK) {
        return r;
      }
      j = at(p);
      put(p, &j->token, word_in(p, made));
      j->end = end;
      j->at = j->start + 1u;
      j->written = 0;
      j->phase = P_COPY;
      return GLECMA_OK;
    }
    r = glecma_string_substring(p->agent, p->text, j->start + 1u, end, &made, p->failure);
    if (r != GLECMA_OK) {
      return r;
    }
    p->spent += length;
    j = at(p);
    j->at = j->end = end + 1u;
    if (j->naming) {
      put(p, &j->token, word_in(p, made));
      j->phase = P_KEY;
      return GLECMA_OK;
    }
    return string_made(p, word_in(p, made));
  }
  uint16_t units[SHORT_UNITS];
  uint32_t from = j->start + 1u;
  if (u.bytes != NULL && !j->escaped) {
    uint8_t bytes[SHORT_UNITS];
    memcpy(bytes, u.bytes + from, length);
    r = j->naming ? glecma_key_from_latin1(p->agent, bytes, length, &made, p->failure)
                  : glecma_string_from_latin1(p->agent, bytes, length, &made, p->failure);
  } else {
    write_out(&u, p->length, &from, units, length);
    r = j->naming ? glecma_key_from_utf16(p->agent, units, length, &made, p->failure)
                  : glecma_string_from_utf16(p->agent, units, length, &made, p->failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  p->spent += length;
  j = at(p);
  j->at = j->end = end + 1u;
  return string_made(p, word_in(p, made));
}

/* Writes the next units of a long string. Allocates nothing. */
static GLECMA_Result copy_step(Part * p, uint32_t budget) {
  GLECMA_JsonReader * j = at(p);
  const Units u = units_of(p);
  uint16_t units[SHORT_UNITS];
  uint8_t bytes[SHORT_UNITS];
  for (uint32_t done = 0; done < budget && j->written < j->length;) {
    const uint32_t left = j->length - j->written, part = left < SHORT_UNITS ? left : SHORT_UNITS, from = j->at;
    write_out(&u, p->length, &j->at, units, part);
    if (j->wide) {
      glecma_string_write_utf16(j->token, j->written, units, part);
    } else {
      for (uint32_t k = 0; k < part; k++) {
        bytes[k] = (uint8_t)units[k];
      }
      glecma_string_write_latin1(j->token, j->written, bytes, part);
    }
    j->written += part;
    done += j->at - from;
    p->spent += j->at - from;
  }
  if (j->written < j->length) {
    return GLECMA_OK;
  }
  j->at = ++j->end;
  if (j->naming) {
    j->phase = P_KEY;
    return GLECMA_OK;
  }
  const GLECMA_Value made = j->token;
  put(p, &j->token, GLECMA_UNDEFINED);
  return string_made(p, made);
}

/* The key of a long name: all of it is read at once, in parts that are reported. */
static GLECMA_Result key_step(Part * p) {
  GLECMA_Handle name, atom, key;
  GLECMA_Result r = glecma_handle_new(p->agent, at(p)->token, &name, p->failure);
  if (r == GLECMA_OK) {
    r = glecma_atom_from_string_polled(p->agent, name, &atom, p->poll, p->failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_key_from_string(p->agent, atom, &key, p->failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  put(p, &at(p)->token, GLECMA_UNDEFINED);
  return string_made(p, word_in(p, key));
}

/* ---- Numerals ------------------------------------------------------------------------------------------------------ */

/* Reads digits and what is between them, at most `budget` units on. */
static GLECMA_Result number_step(Part * p, uint32_t budget) {
  GLECMA_JsonReader * j = at(p);
  const Units u = units_of(p);
  const uint32_t limit = p->length - j->at < budget ? p->length : j->at + budget, from = j->at;
  uint32_t phase = j->phase, i = from;
  for (; i < limit && phase != P_NUMBER_END; i++) {
    const uint16_t c = unit(&u, i);
    const bool digit = c >= '0' && c <= '9';
    uint32_t next = P_NUMBER_END;
    switch (phase) {
    case P_MINUS:
      next = c == '0' ? P_ZERO : digit ? P_INTEGER : P_COUNT;
      break;
    case P_INTEGER:
      next = digit ? P_INTEGER : c == '.' ? P_POINT : c == 'e' || c == 'E' ? P_E : P_NUMBER_END;
      break;
    case P_ZERO:
      next = c == '.' ? P_POINT : c == 'e' || c == 'E' ? P_E : P_NUMBER_END;
      break;
    case P_POINT:
      next = digit ? P_FRACTION : P_COUNT;
      break;
    case P_FRACTION:
      next = digit ? P_FRACTION : c == 'e' || c == 'E' ? P_E : P_NUMBER_END;
      break;
    case P_E:
      next = digit ? P_EXPONENT : c == '-' || c == '+' ? P_E_SIGN : P_COUNT;
      j->below = c == '-';
      break;
    case P_E_SIGN:
      next = digit ? P_EXPONENT : P_COUNT;
      break;
    default:
      next = digit ? P_EXPONENT : P_NUMBER_END;
      break;
    }
    if (next == P_COUNT) {
      return syntax(p, i);
    }
    if (next == P_EXPONENT) {
      // Held at a bound that no number of digits brings back into a double's range.
      j->exponent = j->exponent < INT64_C(1000000000000) ? j->exponent * 10 + (c - '0') : j->exponent;
    } else if (digit) {
      glecma_digits_take(&j->digits, (char)c, next == P_FRACTION);
    }
    phase = next;
    if (next == P_NUMBER_END) {
      break; // the unit is not the numeral's
    }
  }
  p->spent += i - from;
  j->at = i;
  if (i == p->length && phase != P_NUMBER_END) {
    if (phase == P_MINUS || phase == P_POINT || phase == P_E || phase == P_E_SIGN) {
      return syntax(p, i);
    }
    phase = P_NUMBER_END;
  }
  j->phase = phase;
  return GLECMA_OK;
}

static GLECMA_Result number_end(Part * p) {
  GLECMA_JsonReader * j = at(p);
  j->digits.scale += j->below ? -j->exponent : j->exponent;
  const double value = glecma_digits_decimal(&j->digits, j->negative != 0);
  j->end = j->at;
  put(p, &j->value, glecma_number(value));
  j->phase = j->records ? P_RECORD : P_PUT;
  return GLECMA_OK;
}

/* ---- Containers ---------------------------------------------------------------------------------------------------- */

/* An array or an object without a prototype, for records. */
static GLECMA_Result bare_array(Part * p, GLECMA_Handle * out) {
  return glecma_array_create(p->agent, 0, GLECMA_NO_HANDLE, out, p->failure);
}

static GLECMA_Result bare_object(Part * p, GLECMA_Handle * out) {
  GLECMA_Handle null;
  const GLECMA_Result r = glecma_handle_new(p->agent, GLECMA_NULL, &null, p->failure);
  return r == GLECMA_OK ? glecma_object_new(p->agent, GLECMA_OBJECT_TYPE_ORDINARY, null, out, p->failure) : r;
}

/* The words of a level in the stretch of the stack that is in use. */
static GLECMA_Value * level_words(const GLECMA_JsonReader * j, uint64_t level) {
  uint32_t n = 0;
  return glecma_slots_value_words(j->levels, &n) + 1u + (size_t)(level - j->first_level) * LEVEL_WORDS;
}

/* Opens a container: the one it is in goes on the stack. */
static GLECMA_Result open_container(Part * p, bool array) {
  if (at(p)->open >= at(p)->nesting) {
    p->step = GLECMA_JSON_NESTING;
    return GLECMA_OK;
  }
  GLECMA_Handle made, children = GLECMA_NO_HANDLE, segment = GLECMA_NO_HANDLE;
  GLECMA_Result r = array ? glecma_array_create(p->agent, 0, p->array_prototype, &made, p->failure)
                          : glecma_object_new(p->agent, GLECMA_OBJECT_TYPE_ORDINARY, p->object_prototype, &made, p->failure);
  if (r == GLECMA_OK && at(p)->records) {
    r = array ? bare_array(p, &children) : bare_object(p, &children);
  }
  // The levels hold the containers around the innermost: the one at depth `open` is level `open` - 1.
  const uint64_t open = at(p)->open;
  const bool full = open != 0 && (glecma_value_is_undefined(at(p)->levels) || open - 1u == at(p)->first_level + SEGMENT_LEVELS);
  if (r == GLECMA_OK && full) {
    r = glecma_slots_new(p->agent, SEGMENT_WORDS, &segment, p->failure);
    if (r == GLECMA_OK) {
      r = glecma_slots_set(p->agent, segment, 0, at(p)->levels);
    }
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_JsonReader * j = at(p);
  if (open != 0) {
    if (full) {
      put(p, &j->levels, word_in(p, segment));
      j->first_level = open - 1u;
    }
    GLECMA_Value * words = level_words(j, open - 1u);
    void * cell = glecma_value_cell(j->levels);
    glecma_store(p->agent, cell, &words[0], j->container);
    glecma_store(p->agent, cell, &words[1], j->key);
    glecma_store(p->agent, cell, &words[2], j->children);
  }
  put(p, &j->container, word_in(p, made));
  put(p, &j->key, GLECMA_UNDEFINED);
  put(p, &j->children, children == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED : word_in(p, children));
  j->open = open + 1u;
  j->at++;
  j->phase = array ? P_FIRST : P_FIRST_NAME;
  return GLECMA_OK;
}

/* A record: an array of a value and one or two words more. */
static GLECMA_Result make_record(Part * p, const GLECMA_Value * words, uint32_t count, GLECMA_Handle * out) {
  GLECMA_Handle held[3];
  GLECMA_Result r = GLECMA_OK;
  for (uint32_t i = 0; r == GLECMA_OK && i < count; i++) {
    r = glecma_handle_new(p->agent, words[i], &held[i], p->failure);
  }
  if (r == GLECMA_OK) {
    r = bare_array(p, out);
  }
  for (uint32_t i = 0; r == GLECMA_OK && i < count; i++) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    r = glecma_array_append(p->agent, *out, held[i], false, &o, p->failure);
  }
  return r;
}

/* The innermost container has ended: it is the value read, and the one around it is open again. */
static GLECMA_Result close_step(Part * p) {
  GLECMA_JsonReader * j = at(p);
  if (j->records) {
    const GLECMA_Value words[2] = {j->container, j->children};
    GLECMA_Handle record;
    const GLECMA_Result r = make_record(p, words, 2, &record);
    if (r != GLECMA_OK) {
      return r;
    }
    j = at(p);
    put(p, &j->record, word_in(p, record));
  }
  put(p, &j->value, j->container);
  const uint64_t open = --j->open;
  if (open == 0) {
    put(p, &j->container, GLECMA_UNDEFINED);
    put(p, &j->key, GLECMA_UNDEFINED);
    put(p, &j->children, GLECMA_UNDEFINED);
  } else {
    if (open - 1u < j->first_level) {
      uint32_t n = 0;
      put(p, &j->levels, glecma_slots_value_words(j->levels, &n)[0]);
      j->first_level -= SEGMENT_LEVELS;
    }
    const GLECMA_Value * words = level_words(j, open - 1u);
    put(p, &j->container, words[0]);
    put(p, &j->key, words[1]);
    put(p, &j->children, words[2]);
  }
  j->phase = P_PUT;
  return GLECMA_OK;
}

/* The record of a primitive, with the bounds of its text. */
static GLECMA_Result record_step(Part * p) {
  const GLECMA_JsonReader * j = at(p);
  const GLECMA_Value words[3] = {j->value, glecma_number((double)j->start), glecma_number((double)j->end)};
  GLECMA_Handle record;
  const GLECMA_Result r = make_record(p, words, 3, &record);
  if (r == GLECMA_OK) {
    put(p, &at(p)->record, word_in(p, record));
    at(p)->phase = P_PUT;
  }
  return r;
}

/* Puts a value into an array or, by the state's key, an object. */
static GLECMA_Result put_into(Part * p, GLECMA_Value container, GLECMA_Value value) {
  GLECMA_Handle into, v, key;
  const bool array = glecma_value_is_array(p->agent, container);
  GLECMA_Result r = glecma_handle_new(p->agent, container, &into, p->failure);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(p->agent, value, &v, p->failure);
  }
  if (r == GLECMA_OK && !array) {
    r = glecma_handle_new(p->agent, at(p)->key, &key, p->failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (array) {
    r = glecma_array_append(p->agent, into, v, false, &o, p->failure);
  } else {
    bool added = false;
    r = glecma_object_add_data(p->agent, into, key, GLECMA_ATTR_ALL, v, &added, p->failure);
    if (r == GLECMA_OK && !added) {
      r = glecma_op_create_data_property(p->agent, into, key, v, &o, p->failure); // the name is there: the last value counts
    }
  }
  if (r == GLECMA_OK && o.completion == GLECMA_THREW) {
    p->step = GLECMA_JSON_THREW;
  }
  return r;
}

/* The value goes into the container, and its record among the container's records: two steps, so that neither is done twice. */
static GLECMA_Result put_step(Part * p) {
  p->spent++;
  const GLECMA_JsonReader * j = at(p);
  const bool record = j->phase == P_PUT_RECORD;
  if (j->open != 0) {
    const GLECMA_Result r = record ? put_into(p, j->children, j->record) : put_into(p, j->container, j->value);
    if (r != GLECMA_OK || p->step != GLECMA_JSON_MORE) {
      return r;
    }
  }
  at(p)->phase = !record && at(p)->records ? P_PUT_RECORD : P_AFTER;
  return GLECMA_OK;
}

/* ---- The grammar --------------------------------------------------------------------------------------------------- */

static void begin_string(GLECMA_JsonReader * j, bool naming) {
  j->start = j->at++;
  j->length = j->wide = j->escaped = 0;
  j->naming = naming;
  j->phase = P_STRING;
}

/* `null`, `true` or `false`. */
static GLECMA_Result word_step(Part * p, const Units * u, const char * word, GLECMA_Value value) {
  GLECMA_JsonReader * j = at(p);
  uint32_t i = j->at;
  for (const char * c = word; *c != '\0'; c++, i++) {
    if (i >= p->length || unit(u, i) != (uint8_t)*c) {
      return syntax(p, i);
    }
  }
  p->spent += i - j->at;
  j->start = j->at;
  j->at = j->end = i;
  put(p, &j->value, value);
  j->phase = j->records ? P_RECORD : P_PUT;
  return GLECMA_OK;
}

/* Between tokens: white space, at most `budget` units of it, and what the next token begins with. */
static GLECMA_Result grammar_step(Part * p, uint32_t budget) {
  GLECMA_JsonReader * j = at(p);
  const Units u = units_of(p);
  const uint32_t from = j->at, limit = p->length - from < budget ? p->length : from + budget;
  uint32_t i = from;
  uint16_t c = 0;
  while (i < limit && ((c = unit(&u, i)) == ' ' || c == '\n' || c == '\r' || c == '\t')) {
    i++;
  }
  p->spent += i - from + 1u;
  j->at = i;
  if (i == p->length) {
    if (j->phase == P_AFTER && j->open == 0) {
      p->step = GLECMA_JSON_DONE;
      return GLECMA_OK;
    }
    return syntax(p, i);
  }
  if (i == limit) {
    return GLECMA_OK;
  }
  switch (j->phase) {
  case P_AFTER: {
    const bool array = j->open != 0 && glecma_value_is_array(p->agent, j->container);
    if (j->open != 0 && c == ',') {
      j->at++;
      j->phase = array ? P_VALUE : P_NAME;
      return GLECMA_OK;
    }
    if (j->open != 0 && c == (array ? ']' : '}')) {
      j->at++;
      j->phase = P_CLOSE;
      return GLECMA_OK;
    }
    return syntax(p, i);
  }
  case P_COLON:
    if (c != ':') {
      return syntax(p, i);
    }
    j->at++;
    j->phase = P_VALUE;
    return GLECMA_OK;
  case P_FIRST_NAME:
    if (c == '}') {
      j->at++;
      j->phase = P_CLOSE;
      return GLECMA_OK;
    }
    // fall through
  case P_NAME:
    if (c != '"') {
      return syntax(p, i);
    }
    begin_string(j, true);
    return GLECMA_OK;
  case P_FIRST:
    if (c == ']') {
      j->at++;
      j->phase = P_CLOSE;
      return GLECMA_OK;
    }
    break;
  default:
    break;
  }
  switch (c) {
  case '"':
    begin_string(j, false);
    return GLECMA_OK;
  case '[':
    return open_container(p, true);
  case '{':
    return open_container(p, false);
  case 'n':
    return word_step(p, &u, "null", GLECMA_NULL);
  case 't':
    return word_step(p, &u, "true", GLECMA_TRUE);
  case 'f':
    return word_step(p, &u, "false", GLECMA_FALSE);
  default:
    if (c != '-' && !(c >= '0' && c <= '9')) {
      return syntax(p, i);
    }
    j->start = i;
    glecma_digits_begin(&j->digits);
    j->exponent = 0;
    j->below = 0;
    j->negative = c == '-';
    j->at += j->negative;
    j->phase = P_MINUS; // before the first digit
    return GLECMA_OK;
  }
}

static GLECMA_Result one_step(Part * p, uint32_t budget) {
  switch (at(p)->phase) {
  case P_STRING:
    return string_step(p, budget);
  case P_COPY:
    return copy_step(p, budget);
  case P_KEY:
    return key_step(p);
  case P_NUMBER_END:
    return number_end(p);
  case P_CLOSE:
    return close_step(p);
  case P_RECORD:
    return record_step(p);
  case P_PUT:
  case P_PUT_RECORD:
    return put_step(p);
  default:
    return at(p)->phase >= P_NUMBER && at(p)->phase < P_NUMBER_END ? number_step(p, budget) : grammar_step(p, budget);
  }
}

GLECMA_Result glecma_json_read(GLECMA_Agent * agent, GLECMA_Handle reader, GLECMA_Handle text, uint32_t units, GLECMA_Handle out,
    GLECMA_JsonStep * out_step, uint32_t * out_at, uint64_t * out_spent, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  Part p = {agent, reader, text, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, poll, failure, GLECMA_JSON_MORE, 0, 0};
  GLECMA_Handle realm;
  p.length = glecma_string_value_length(word_in(&p, text));
  if (at(&p)->phase >= P_COUNT || at(&p)->at > p.length) {
    return GLECMA_ERR_INVALID; // out of an image, or of another text
  }
  GLECMA_Result r = glecma_realm_current(agent, &realm, failure);
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &p.object_prototype, NULL, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &p.array_prototype, NULL, failure);
  }
  while (r == GLECMA_OK && p.step == GLECMA_JSON_MORE && p.spent < units) {
    r = glecma_scope_open(agent, failure);
    if (r == GLECMA_OK) {
      r = one_step(&p, units - (uint32_t)p.spent);
      (void)glecma_scope_close(agent);
    }
  }
  if (r == GLECMA_OK) {
    const GLECMA_JsonReader * j = at(&p);
    if (p.step == GLECMA_JSON_DONE) {
      (void)glecma_handle_set(agent, out, j->records ? j->record : j->value);
    }
    *out_step = p.step;
    *out_at = j->at;
    *out_spent = p.spent;
  }
  return r;
}
