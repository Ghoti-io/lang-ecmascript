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
 * The kernels of JSON but for the quoting of a string (clause 25.5; documentation/design.md, "JSON").
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "interp/convert.h"
#include "json/quote.h"
#include "json/reader.h"
#include "key/key.h"
#include "object/array.h"
#include "object/function.h"
#include "object/islots.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "string/str.h"
#include "value/value.h"

#include <math.h>
#include <stdio.h>

static bool json_work(void * context, uint64_t units) {
  return glecma_kernel_work(context, units);
}

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (i < call->argc) {
    (void)glecma_handle_get(call->agent, call->args[i], &v);
  }
  return v;
}

static GLECMA_KernelStatus refused(GLECMA_KernelCall * call, GLECMA_Result r) {
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, GLECMA_Value v) {
  const GLECMA_Result r = glecma_handle_new(call->agent, v, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* The SyntaxError of a text that is no JSON, with the unit it is wrong at. */
static GLECMA_KernelStatus throw_syntax(GLECMA_KernelCall * call, uint32_t at) {
  const GLECMA_Value text = operand(call, 0);
  char detail[64];
  if (at >= glecma_string_value_length(text)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_JSON_SYNTAX, "it ends too soon");
  }
  const unsigned c = glecma_string_value_unit_at(text, at);
  if (c > 0x20 && c < 0x7F) {
    (void)snprintf(detail, sizeof(detail), "'%c' at %lu", (char)c, (unsigned long)at);
  } else {
    (void)snprintf(detail, sizeof(detail), "U+%04X at %lu", c, (unsigned long)at);
  }
  return glecma_kernel_throw(call, GLECMA_ERROR_CODE_JSON_SYNTAX, detail);
}

typedef GLECMA_KernelStatus (*Increment)(GLECMA_KernelCall * call, uint64_t * spent);

/* The body of the entry: one increment, then its work to the poll. A refusal and a throw report none. */
static GLECMA_KernelStatus incremental(GLECMA_KernelCall * call, Increment increment) {
  uint64_t spent = 0;
  const GLECMA_KernelStatus status = increment(call, &spent);
  if ((status == GLECMA_KSTATUS_DONE || status == GLECMA_KSTATUS_MORE) && !glecma_kernel_work(call, spent)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return status;
}

static GLECMA_KernelStatus parse_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Value records = operand(call, 1), progress = operand(call, 2);
  if (call->argc != 3 || !glecma_value_is_string(operand(call, 0)) || (records != GLECMA_TRUE && records != GLECMA_FALSE) ||
      (!glecma_value_is_undefined(progress) && !glecma_value_is_json_reader(agent, progress))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_WorkPoll poll = {json_work, call, false};
  GLECMA_JsonStep step = GLECMA_JSON_MORE;
  GLECMA_Handle reader = call->args[2], value;
  uint32_t at = 0;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, &f);
  if (r == GLECMA_OK && glecma_value_is_undefined(progress)) {
    r = glecma_json_reader_new(agent, records == GLECMA_TRUE, agent->run_limits.json_nesting, &reader, &f);
  }
  if (r == GLECMA_OK) {
    r = glecma_json_read(agent, reader, call->args[0], GLECMA_KERNEL_INCREMENT_UNITS, value, &step, &at, spent, &poll, &f);
  }
  if (r != GLECMA_OK) {
    if (poll.aborted) {
      return GLECMA_KSTATUS_UNWIND;
    }
    if (r == GLECMA_ERR_INVALID) {
      return GLECMA_KSTATUS_NOT_APPLICABLE;
    }
    return glecma_kernel_cap(r, &f) ? glecma_kernel_throw(call, GLECMA_ERROR_CODE_JSON_SIZE, f.limit) : refused(call, r);
  }
  switch (step) {
  case GLECMA_JSON_MORE:
    call->result = reader;
    return GLECMA_KSTATUS_MORE;
  case GLECMA_JSON_SYNTAX:
    return throw_syntax(call, at);
  case GLECMA_JSON_NESTING:
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_JSON_NESTING, NULL);
  case GLECMA_JSON_THREW:
    return GLECMA_KSTATUS_THREW;
  default:
    call->result = value;
    return GLECMA_KSTATUS_DONE;
  }
}

/* json_parse(text, records, progress): the value of a JSON text, or its record (json/reader.h). */
GLECMA_KernelStatus glecma_kernel_json_parse(GLECMA_KernelCall * call) {
  return incremental(call, parse_increment);
}

/* json_raw_text(string): whether the text begins and ends with a unit that JSON.rawJSON takes (clause 25.5.3, steps 2 to 4). */
GLECMA_KernelStatus glecma_kernel_json_raw_text(GLECMA_KernelCall * call) {
  const GLECMA_Value s = operand(call, 0);
  if (!glecma_value_is_string(s)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t n = glecma_string_value_length(s);
  bool good = n != 0;
  for (int side = 0; good && side < 2; side++) {
    const uint16_t c = glecma_string_value_unit_at(s, side == 0 ? 0 : n - 1u);
    good = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '"' || (side == 0 && c == '-');
  }
  return done(call, glecma_value_from_bool(good));
}

/* json_raw_create(string): the frozen object of JSON.rawJSON (clause 25.5.3, steps 7 to 11). */
GLECMA_KernelStatus glecma_kernel_json_raw_create(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  if (!glecma_value_is_string(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle null, yes, name;
  bool added = false;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_NULL, &null, NULL);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_TRUE, &yes, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_key_from_latin1(agent, (const uint8_t *)"rawJSON", 7, &name, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, null, &call->result, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, call->result, GLECMA_ISLOT_IS_RAW_JSON, yes, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_object_add_data(agent, call->result, name, GLECMA_ATTR_ENUMERABLE, call->args[0], &added, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_object_prevent_extensions(agent, call->result, NULL);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* JSON.isRawJSON (clause 25.5.1). */
GLECMA_KernelStatus glecma_kernel_json_is_raw_json(GLECMA_KernelCall * call) {
  GLECMA_Value slot = GLECMA_UNDEFINED;
  return done(call, glecma_value_from_bool(glecma_value_is_object(operand(call, 0)) &&
                        glecma_islot_get(call->agent, operand(call, 0), GLECMA_ISLOT_IS_RAW_JSON, &slot)));
}

/* json_kind(object): what JSON.stringify takes an object for (clause 25.5.4.2, step 4): 1 a Number, 2 a String, 3 a Boolean, 4 a BigInt,
 * 5 raw JSON text, 0 itself. */
GLECMA_KernelStatus glecma_kernel_json_kind(GLECMA_KernelCall * call) {
  static const struct { uint32_t slot, kind; } kinds[] = {{GLECMA_ISLOT_IS_RAW_JSON, 5}, {GLECMA_ISLOT_NUMBER_DATA, 1},
    {GLECMA_ISLOT_STRING_DATA, 2}, {GLECMA_ISLOT_BOOLEAN_DATA, 3}, {GLECMA_ISLOT_BIGINT_DATA, 4}};
  const GLECMA_Value v = operand(call, 0);
  uint32_t kind = 0;
  for (size_t i = 0; glecma_value_is_object(v) && kind == 0 && i < sizeof(kinds) / sizeof(kinds[0]); i++) {
    GLECMA_Value slot = GLECMA_UNDEFINED;
    kind = glecma_islot_get(call->agent, v, kinds[i].slot, &slot) ? kinds[i].kind : 0;
  }
  return done(call, glecma_number_from_int32((int32_t)kind));
}

/* json_enter(chain, object): the chain of the objects being written, with this one the innermost; undefined when it is in it already. A
 * chain is undefined or a slot array of an object and the chain around it. */
GLECMA_KernelStatus glecma_kernel_json_enter(GLECMA_KernelCall * call) {
  enum { ENTERED_OBJECT, ENTERED_OUTER, ENTERED_WORDS };
  GLECMA_Agent * agent = call->agent;
  GLECMA_Handle at, made;
  if (call->argc != 2 || !glecma_value_is_object(operand(call, 1))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Result r = glecma_handle_new(agent, operand(call, 0), &at, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  for (;;) {
    // Nothing is allocated between two polls, so the words are read where they are.
    const GLECMA_Value object = operand(call, 1);
    GLECMA_Value link = GLECMA_UNDEFINED;
    uint32_t walked = 0;
    (void)glecma_handle_get(agent, at, &link);
    while (!glecma_value_is_undefined(link) && walked < GLECMA_KERNEL_POLL_INTERVAL) {
      const GLECMA_Value * words = glecma_slots_value_words(link, NULL);
      if (words[ENTERED_OBJECT] == object) {
        return done(call, GLECMA_UNDEFINED);
      }
      link = words[ENTERED_OUTER];
      walked++;
    }
    if (walked == 0) {
      break;
    }
    (void)glecma_handle_set(agent, at, link);
    if (!glecma_kernel_work(call, walked)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  r = glecma_slots_new(agent, ENTERED_WORDS, &made, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  (void)glecma_slots_set(agent, made, ENTERED_OBJECT, operand(call, 1));
  (void)glecma_slots_set(agent, made, ENTERED_OUTER, operand(call, 0));
  call->result = made;
  return GLECMA_KSTATUS_DONE;
}

/* ---- A plain value, written at once ---------------------------------------------------------------------------- */

/* The most units of text written, with one for each property looked at: a poll interval's work. */
#define PLAIN_UNITS GLECMA_KERNEL_POLL_INTERVAL
/* How deep a value is followed, and how many objects are asked for a `toJSON`. */
enum { PLAIN_DEPTH = 64, PLAIN_CHAIN = 4 };

typedef struct {
  const GLECMA_Agent * agent;
  GLECMA_Value to_json, length; // the two names, atoms
  GLECMA_Value indent, gap;     // Strings
  uint32_t at, work;
  uint16_t units[PLAIN_UNITS];
} Plain;

static bool plain_unit(Plain * p, uint16_t c) {
  if (p->work >= PLAIN_UNITS) {
    return false;
  }
  p->work++;
  p->units[p->at++] = c;
  return true;
}

static bool plain_text(Plain * p, const char * text, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (!plain_unit(p, (uint8_t)text[i])) {
      return false;
    }
  }
  return true;
}

static bool plain_string(Plain * p, GLECMA_Value s) {
  const uint32_t n = glecma_string_value_length(s);
  for (uint32_t i = 0; i < n; i++) {
    if (!plain_unit(p, glecma_string_value_unit_at(s, i))) {
      return false;
    }
  }
  return true;
}

static bool plain_quoted(Plain * p, GLECMA_Value s) {
  const uint32_t n = glecma_string_value_length(s);
  if (n >= PLAIN_UNITS || !plain_unit(p, '"')) {
    return false;
  }
  uint16_t before = 0, c = n != 0 ? glecma_string_value_unit_at(s, 0) : 0;
  for (uint32_t i = 0; i < n; i++) {
    const uint16_t after = i + 1u < n ? glecma_string_value_unit_at(s, i + 1u) : 0;
    char e = glecma_json_escape(c);
    if (e == 0 && glecma_json_lone(before, c, after)) {
      e = 'u';
    }
    char text[GLECMA_JSON_ESCAPE_MAX];
    if (e == 0 ? !plain_unit(p, c) : !plain_text(p, text, glecma_json_escape_write(e, c, text))) {
      return false;
    }
    before = c;
    c = after;
  }
  return plain_unit(p, '"');
}

/* The new line before a member at `depth`, when there is a gap. */
static bool plain_line(Plain * p, uint32_t depth) {
  if (glecma_string_value_length(p->gap) == 0) {
    return true;
  }
  if (!plain_unit(p, '\n') || !plain_string(p, p->indent)) {
    return false;
  }
  for (uint32_t i = 0; i < depth; i++) {
    if (!plain_string(p, p->gap)) {
      return false;
    }
  }
  return true;
}

/* Whether an object, or one of the few on its chain, has a `toJSON`; or may have. */
static bool plain_has_to_json(const Plain * p, GLECMA_Value v) {
  GLECMA_Value found = GLECMA_UNDEFINED, on = v;
  for (int i = 0; on != GLECMA_NULL; i++) {
    if (i == PLAIN_CHAIN || !glecma_value_is_ordinary_object(p->agent, on)) {
      return true;
    }
    on = glecma_object_prototype_word(on);
  }
  return !glecma_object_fast_get(p->agent, v, p->to_json, &found) || !glecma_value_is_undefined(found);
}

static bool plain_value(Plain * p, GLECMA_Value v, uint32_t depth);

/* The members of an array, or of an object that has elements: the first `n` indices, each an own data property nothing watches. */
static bool plain_element(Plain * p, GLECMA_Value v, uint32_t i, GLECMA_Value * out) {
  const GLECMA_OwnPeek own = glecma_object_element_at(p->agent, v, i, out);
  return p->work++ < PLAIN_UNITS && own.found && own.kind == GLECMA_PROP_DATA && own.watch == 0;
}

static bool plain_array(Plain * p, GLECMA_Value v, uint32_t depth) {
  GLECMA_Value length = GLECMA_UNDEFINED, member = GLECMA_UNDEFINED;
  bool writable = false;
  if (!glecma_object_own_data(p->agent, v, p->length, &length, &writable) || !plain_unit(p, '[')) {
    return false;
  }
  const double n = glecma_number_value(length);
  if (n > PLAIN_UNITS) {
    return false;
  }
  for (uint32_t i = 0; i < (uint32_t)n; i++) {
    if ((i != 0 && !plain_unit(p, ',')) || !plain_line(p, depth + 1u) || !plain_element(p, v, i, &member)) {
      return false;
    }
    const bool nothing = glecma_value_is_undefined(member) || glecma_value_is_symbol(member);
    if (nothing ? !plain_text(p, "null", 4) : !plain_value(p, member, depth + 1u)) {
      return false;
    }
  }
  return (n == 0 || plain_line(p, depth)) && plain_unit(p, ']');
}

/* One member of an object, whose name is a String, or an index below 2^32 - 1. */
static bool plain_member(Plain * p, GLECMA_Value name, uint32_t index, GLECMA_Value value, uint32_t depth, bool * any) {
  char text[GLECMA_NUMBER_TEXT_MAX];
  if (glecma_value_is_undefined(value) || glecma_value_is_symbol(value)) {
    return true;
  }
  if ((*any && !plain_unit(p, ',')) || !plain_line(p, depth + 1u)) {
    return false;
  }
  *any = true;
  if (glecma_value_is_string(name) ? !plain_quoted(p, name)
                                   : !plain_unit(p, '"') || !plain_text(p, text, glecma_number_text(index, text)) || !plain_unit(p, '"')) {
    return false;
  }
  return plain_unit(p, ':') && (glecma_string_value_length(p->gap) == 0 || plain_unit(p, ' ')) && plain_value(p, value, depth + 1u);
}

static bool plain_object(Plain * p, GLECMA_Value v, uint32_t depth) {
  uint32_t elements = 0;
  const uint32_t named = glecma_object_named_places(v);
  bool any = false;
  if (!glecma_object_elements_packed(v, &elements) || !plain_unit(p, '{')) {
    return false;
  }
  GLECMA_Value name = GLECMA_UNDEFINED, value = GLECMA_UNDEFINED;
  for (uint32_t i = 0; i < elements; i++) {
    if (!plain_element(p, v, i, &value) || !plain_member(p, GLECMA_UNDEFINED, i, value, depth, &any)) {
      return false;
    }
  }
  for (uint32_t i = 0; i < named; i++) {
    const GLECMA_OwnPeek own = glecma_object_named_at(v, i, &name, &value);
    if (p->work++ >= PLAIN_UNITS) {
      return false;
    }
    if (!own.found || (own.attributes & GLECMA_ATTR_ENUMERABLE) == 0 || glecma_value_is_symbol(name)) {
      continue;
    }
    // A number is an integer name past the array indices.
    if (own.kind != GLECMA_PROP_DATA || !glecma_value_is_string(name) || !plain_member(p, name, 0, value, depth, &any)) {
      return false;
    }
  }
  return (!any || plain_line(p, depth)) && plain_unit(p, '}');
}

static bool plain_value(Plain * p, GLECMA_Value v, uint32_t depth) {
  char text[GLECMA_NUMBER_TEXT_MAX];
  if (glecma_value_is_string(v)) {
    return plain_quoted(p, v);
  }
  if (glecma_value_is_number(v)) {
    const double d = glecma_number_value(v);
    return __builtin_isfinite(d) ? plain_text(p, text, glecma_number_text(d, text)) : plain_text(p, "null", 4);
  }
  if (v == GLECMA_NULL) {
    return plain_text(p, "null", 4);
  }
  if (glecma_value_is_boolean(v)) {
    return v == GLECMA_TRUE ? plain_text(p, "true", 4) : plain_text(p, "false", 5);
  }
  if (depth >= PLAIN_DEPTH) {
    return false;
  }
  const bool array = glecma_array_is_plain(p->agent, v);
  if ((!array && !glecma_object_is_plain(p->agent, v)) || plain_has_to_json(p, v)) {
    return false;
  }
  return array ? plain_array(p, v, depth) : plain_object(p, v, depth);
}

/* json_plain(value, indent, gap): the text of an object or an array that is written without running anything of a program (clause 25.5.4.2),
 * or undefined, with nothing done, for any other, and for one whose text is longer than a poll interval. `indent` is what stands before the
 * line the value is on. Nothing is allocated while the value is read, so nothing it reads can change. */
GLECMA_KernelStatus glecma_kernel_json_plain(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  if (call->argc != 3 || !glecma_value_is_string(operand(call, 1)) || !glecma_value_is_string(operand(call, 2))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle to_json, length;
  GLECMA_Result r = glecma_key_from_latin1(agent, (const uint8_t *)"toJSON", 6, &to_json, NULL);
  if (r == GLECMA_OK) {
    r = glecma_key_from_latin1(agent, (const uint8_t *)"length", 6, &length, NULL);
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  Plain p;
  p.agent = agent;
  p.to_json = glecma_hv(agent, to_json);
  p.length = glecma_hv(agent, length);
  p.indent = operand(call, 1);
  p.gap = operand(call, 2);
  p.at = p.work = 0;
  if (!glecma_value_is_object(operand(call, 0)) || !plain_value(&p, operand(call, 0), 0) || p.at > agent->options[GLECMA_OPTION_STRING_UNITS]) {
    return done(call, GLECMA_UNDEFINED);
  }
  r = glecma_string_from_utf16(agent, p.units, p.at, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}
