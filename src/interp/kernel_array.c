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
 * The kernels of Array (clause 23.1; documentation/design.md, "Array"): the next index of a walk that leaves holes out,
 * runs of plain elements moved at once, the list of the joins under way, the copy at the end of `join`, and the default comparison of `sort`. Elements are reached through the element layer
 * only (object/elements.h). The walk's two answer indices, never what a property holds: reading it is the unit's.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "interp/convert.h"
#include "object/array.h"
#include "object/elements.h"
#include "object/function.h"
#include "object/methods.h"
#include "object/object.h"
#include "object/proxy.h"
#include "string/str.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/a/stack.h>

#include <string.h>

static bool array_work(void * context, uint64_t units) {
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

/* array_is_array(value): Array.isArray (clause 23.1.2.3), IsArray of its argument. */
GLECMA_KernelStatus glecma_kernel_array_is_array(GLECMA_KernelCall * call) {
  bool revoked = false;
  const bool array = glecma_is_array(call->agent, operand(call, 0), &revoked);
  if (!revoked) {
    return done(call, glecma_value_from_bool(array));
  }
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result r = glecma_outcome_prepare(call->agent, &o, NULL);
  if (r == GLECMA_OK) {
    r = glecma_throw_code(call->agent, &o, GLECMA_ERROR_CODE_PROXY_REVOKED, NULL, NULL);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_THREW : refused(call, r);
}

/* ---- The next index of a walk ---------------------------------------------------------------------------------- */

#define ARRAY_INDEX_LAST UINT32_C(0xFFFFFFFE)
#define INTEGER_INDEX_LAST UINT64_C(9007199254740991)

/* Whether nothing a program or a host wrote runs when the object is asked for a property it does not have, or to delete
 * one, and its own indices are what the object layer holds. */
static bool absent_is_silent(const GLECMA_Agent * agent, GLECMA_Value object) {
  const GLECMA_ObjectMethods * m = glecma_methods_of(agent, object);
  return m->has_property == glecma_ordinary_has_property && m->get_prototype_of == glecma_ordinary_get_prototype_of &&
      m->get_own_property == glecma_ordinary_get_own_property && m->get == glecma_ordinary_get &&
      m->delete_property == glecma_ordinary_delete_property;
}

/* The index in `from` to `to` nearest the start of the walk that the object or one above it has: `none` when there is
 * none, and the start itself when an object there might tell that it was not asked. */
static GLECMA_KernelStatus seek(GLECMA_KernelCall * call, uint64_t from, uint64_t to, bool backward, GLECMA_Value none) {
  GLECMA_Agent * agent = call->agent;
  const uint64_t start = backward ? to : from;
  GLECMA_WorkPoll poll = {array_work, call, false};
  GLECMA_Handle at;
  GLECMA_Result r = glecma_handle_new(agent, operand(call, 0), &at, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  bool any = false;
  uint64_t best = 0;
  for (bool own = true;; own = false) {
    GLECMA_Value o = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, at, &o);
    if (!glecma_value_is_object(o)) {
      break;
    }
    if (!absent_is_silent(agent, o)) {
      return done(call, glecma_number((double)start));
    }
    if (from <= ARRAY_INDEX_LAST) {
      uint32_t index = 0;
      bool found = false;
      const uint32_t last = to < ARRAY_INDEX_LAST ? (uint32_t)to : ARRAY_INDEX_LAST;
      r = glecma_elements_seek(agent, at, own ? call->args[3] : GLECMA_NO_HANDLE, (uint32_t)from, last, backward, &index,
          &found, &poll, NULL);
      if (poll.aborted) {
        return GLECMA_KSTATUS_UNWIND;
      }
      if (r != GLECMA_OK) {
        return refused(call, r);
      }
      if (found && (!any || (backward ? index > best : index < best))) {
        best = index;
        any = true;
      }
    }
    uint64_t index = 0;
    if (to > ARRAY_INDEX_LAST && glecma_object_seek_integer_name(agent, at, from, to, backward, &index, &poll) &&
        (!any || (backward ? index > best : index < best))) {
      best = index;
      any = true;
    }
    if (poll.aborted || !glecma_kernel_work(call, 1)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    if (any && best == start) {
      break;
    }
    (void)glecma_handle_get(agent, at, &o);
    (void)glecma_handle_set(agent, at, glecma_object_prototype_word(o));
  }
  return done(call, any ? glecma_number((double)best) : none);
}

static bool seek_operands(const GLECMA_KernelCall * call, double * first, double * second) {
  const GLECMA_Value a = operand(call, 1), b = operand(call, 2);
  uint32_t words = 0;
  if (call->argc != 4 || !glecma_value_is_object(operand(call, 0)) || !glecma_value_is_number(a) ||
      !glecma_value_is_number(b) || glecma_slots_length(call->agent, call->args[3], &words) != GLECMA_OK || words != 3) {
    return false;
  }
  *first = glecma_number_value(a);
  *second = glecma_number_value(b);
  return *first >= -1.0 && *first <= (double)INTEGER_INDEX_LAST && *second >= 0.0 && *second <= (double)INTEGER_INDEX_LAST;
}

/* array_next_index(object, from, limit, walk): the first index at `from` or past it and below `limit` that HasProperty
 * could answer true for, or `limit`. `walk` is the element layer's list for this walk (KeyList of 3 words). */
GLECMA_KernelStatus glecma_kernel_array_next_index(GLECMA_KernelCall * call) {
  double from, limit;
  if (!seek_operands(call, &from, &limit) || from < 0.0) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (from >= limit) {
    return done(call, operand(call, 2));
  }
  return seek(call, (uint64_t)from, (uint64_t)limit - 1u, false, operand(call, 2));
}

/* array_previous_index(object, from, low, walk): the last index at `from` or before it and not below `low` that
 * HasProperty could answer true for, or `low` - 1. */
GLECMA_KernelStatus glecma_kernel_array_previous_index(GLECMA_KernelCall * call) {
  double from, low;
  if (!seek_operands(call, &from, &low)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_Value none = glecma_number(low - 1.0);
  return from < low ? done(call, none) : seek(call, (uint64_t)low, (uint64_t)from, true, none);
}

/* ---- Runs of plain elements ------------------------------------------------------------------------------------- */

/* The shared body: overwrites, then adds at the end, for as long as an array does both plainly. */
static GLECMA_KernelStatus run_of(GLECMA_KernelCall * call, GLECMA_Handle target, double to, GLECMA_Handle source, double from,
    GLECMA_Handle value, double count, bool backward) {
  GLECMA_Agent * agent = call->agent;
  if (!(count >= 1.0) || !(to >= 0.0) || !(from >= 0.0) || to + count > (double)ARRAY_INDEX_LAST + 1.0 ||
      from + count > (double)ARRAY_INDEX_LAST + 1.0) {
    return done(call, glecma_number(0.0));
  }
  // The answer's place is taken first: a kernel that was refused is run again from its first step, and what a run moved
  // within one array must not be moved twice. So a refusal after some of the work answers for that much.
  GLECMA_Handle answer;
  const GLECMA_Result made = glecma_handle_new(agent, GLECMA_UNDEFINED, &answer, NULL);
  if (made != GLECMA_OK) {
    return refused(call, made);
  }
  const uint32_t n = (uint32_t)count, t = (uint32_t)to, f = (uint32_t)from;
  uint32_t did = 0;
  while (did < n) {
    const uint32_t chunk = n - did > GLECMA_KERNEL_POLL_INTERVAL ? GLECMA_KERNEL_POLL_INTERVAL : n - did;
    const uint32_t skip = backward ? n - did - chunk : did;
    uint32_t now = 0;
    GLECMA_Result r = glecma_array_overwrite_run(agent, target, t + skip, source, f + (source == GLECMA_NO_HANDLE ? 0u : skip),
        value, chunk, backward, &now);
    if (r == GLECMA_OK && now == 0 && !backward) {
      r = glecma_scope_open(agent, NULL);
      if (r == GLECMA_OK) {
        r = glecma_array_append_run(agent, target, t + did, source, f + (source == GLECMA_NO_HANDLE ? 0u : did), value, chunk,
            n - did, &now, NULL);
        (void)glecma_scope_close(agent);
      }
    }
    if (r != GLECMA_OK) {
      if (did == 0) {
        return refused(call, r);
      }
      break; // the unit's next step asks for the memory itself
    }
    did += now;
    if (!glecma_kernel_work(call, now + 1u)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    if (now == 0) {
      break;
    }
  }
  (void)glecma_handle_set(agent, answer, glecma_number((double)did));
  call->result = answer;
  return GLECMA_KSTATUS_DONE;
}

/* array_copy_run(target, to, source, from, count, backward): does `target[to + i] = source[from + i]` for i from 0 up, or from
 * `count` - 1 down, for as long as both are arrays, the source's element is a plain one that is there and the place is a
 * plain element or, going up, the end of the elements; answers how many it did. A Set and a CreateDataProperty are alike
 * there, and nothing a program wrote can run. */
GLECMA_KernelStatus glecma_kernel_array_copy_run(GLECMA_KernelCall * call) {
  const GLECMA_Value to = operand(call, 1), from = operand(call, 3), count = operand(call, 4);
  if (call->argc != 6 || !glecma_value_is_number(to) || !glecma_value_is_number(from) || !glecma_value_is_number(count)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return run_of(call, call->args[0], glecma_number_value(to), call->args[2], glecma_number_value(from), GLECMA_NO_HANDLE,
      glecma_number_value(count), operand(call, 5) == GLECMA_TRUE);
}

/* array_fill_run(target, to, value, count): the same of `target[to + i] = value`. */
GLECMA_KernelStatus glecma_kernel_array_fill_run(GLECMA_KernelCall * call) {
  const GLECMA_Value to = operand(call, 1), count = operand(call, 3);
  if (call->argc != 4 || !glecma_value_is_number(to) || !glecma_value_is_number(count)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return run_of(call, call->args[0], glecma_number_value(to), GLECMA_NO_HANDLE, 0.0, call->args[2], glecma_number_value(count),
      false);
}

/* ---- The default comparison of sort ------------------------------------------------------------------------------ */

/* Operand `i`, or the first of it when it is a pair: a String in a handle, or a Number. */
static GLECMA_Result comparand(GLECMA_KernelCall * call, uint32_t i, GLECMA_Handle * out, double * number, bool * is_number) {
  GLECMA_Value v = operand(call, i);
  uint32_t words = 0;
  if (glecma_slots_length(call->agent, call->args[i], &words) == GLECMA_OK && words == 2) {
    (void)glecma_slots_get(call->agent, call->args[i], 0, &v);
  }
  *is_number = glecma_value_is_number(v);
  if (*is_number) {
    *number = glecma_number_value(v);
    return GLECMA_OK;
  }
  return glecma_value_is_string(v) ? glecma_handle_new(call->agent, v, out, NULL) : GLECMA_ERR_INVALID;
}

/* array_compare_default(x, y): the order of the Strings of two elements (CompareArrayElements, clause 23.1.3.30.2, steps
 * 5 on), -1, 0 or 1. An element is a String, a Number, or a pair of an element's String and the element. */
GLECMA_KernelStatus glecma_kernel_array_compare_default(GLECMA_KernelCall * call) {
  GLECMA_Handle strings[2] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  char text[2][GLECMA_NUMBER_TEXT_MAX];
  size_t length[2] = {0, 0};
  bool is_number[2] = {false, false};
  for (uint32_t i = 0; i < 2; i++) {
    double d = 0.0;
    const GLECMA_Result r = call->argc == 2 ? comparand(call, i, &strings[i], &d, &is_number[i]) : GLECMA_ERR_INVALID;
    if (r != GLECMA_OK) {
      return r == GLECMA_ERR_INVALID ? GLECMA_KSTATUS_NOT_APPLICABLE : refused(call, r);
    }
    if (is_number[i]) {
      length[i] = glecma_number_text(d, text[i]);
    }
  }
  int order = 0;
  if (is_number[0] && is_number[1]) {
    const size_t n = length[0] < length[1] ? length[0] : length[1];
    order = memcmp(text[0], text[1], n);
    order = order != 0 ? order : length[0] < length[1] ? -1 : length[0] > length[1];
  } else if (is_number[0] || is_number[1]) {
    const uint32_t t = is_number[0] ? 0u : 1u;
    GLECMA_Value s = GLECMA_UNDEFINED;
    (void)glecma_handle_get(call->agent, strings[1u - t], &s);
    const uint32_t n = glecma_string_value_length(s);
    for (uint32_t i = 0; order == 0 && i < length[t] && i < n; i++) {
      const uint16_t u = glecma_string_value_unit_at(s, i);
      order = (int)(unsigned char)text[t][i] - (int)u;
    }
    order = order != 0 ? order : length[t] < n ? -1 : length[t] > n;
    order = t == 0 ? order : -order;
  } else {
    GLECMA_WorkPoll poll = {array_work, call, false};
    const GLECMA_Result r = glecma_string_compare_polled(call->agent, strings[0], strings[1], &order, &poll, NULL);
    if (r != GLECMA_OK) {
      return poll.aborted ? GLECMA_KSTATUS_UNWIND : refused(call, r);
    }
  }
  return done(call, glecma_number(order < 0 ? -1.0 : order > 0 ? 1.0 : 0.0));
}

/* ---- The joins under way ----------------------------------------------------------------------------------------- */

/* One object whose join is under way: the object, the one whose join it is inside, and its frame. */
enum { JOINING_OBJECT, JOINING_OUTER, JOINING_FRAME, JOINING_WORDS };

size_t glecma_joining_frame(GLECMA_Value joining) {
  return (size_t)glecma_number_value(glecma_slots_value_words(joining, NULL)[JOINING_FRAME]);
}

GLECMA_Value glecma_joining_outer(GLECMA_Value joining) {
  return glecma_slots_value_words(joining, NULL)[JOINING_OUTER];
}

/* array_join_enter(object): true when a join of the object is under way already, and nothing else happens; else its join
 * is under way from here until the calling frame leaves the stack, by whatever way (frames_left takes it off). */
GLECMA_KernelStatus glecma_kernel_array_join_enter(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Handle at;
  if (call->argc != 1 || !glecma_value_is_object(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Result r = glecma_handle_new(agent, glecma_agent_root(agent, GLECMA_ROOT_JOINING), &at, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  for (;;) {
    // Nothing is allocated between two polls, so the words are read where they are.
    const GLECMA_Value object = operand(call, 0);
    GLECMA_Value link = GLECMA_UNDEFINED;
    uint32_t walked = 0;
    (void)glecma_handle_get(agent, at, &link);
    while (!glecma_value_is_undefined(link) && walked < GLECMA_KERNEL_POLL_INTERVAL) {
      const GLECMA_Value * words = glecma_slots_value_words(link, NULL);
      if (words[JOINING_OBJECT] == object) {
        return done(call, GLECMA_TRUE);
      }
      link = words[JOINING_OUTER];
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
  GLECMA_Handle made;
  r = glecma_slots_new(agent, JOINING_WORDS, &made, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  const GLECMA_KernelStatus status = done(call, GLECMA_FALSE);
  if (status != GLECMA_KSTATUS_DONE) {
    return status; // nothing is under way yet: the kernel is run again from its first step
  }
  const size_t frame = grcore_stack_top(grcore_context_stack(agent->context)).offset;
  (void)glecma_slots_set(agent, made, JOINING_OBJECT, operand(call, 0));
  (void)glecma_slots_set(agent, made, JOINING_OUTER, glecma_agent_root(agent, GLECMA_ROOT_JOINING));
  (void)glecma_slots_set(agent, made, JOINING_FRAME, glecma_number((double)frame));
  GLECMA_Value link = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, made, &link);
  (void)glecma_agent_set_root(agent, GLECMA_ROOT_JOINING, link);
  return status;
}

/* ---- The copy of join ---------------------------------------------------------------------------------------------- */

/* Part `i` of the array `join` collected. */
static GLECMA_Value part(const GLECMA_KernelCall * call, uint32_t i) {
  const GLECMA_Value parts = operand(call, 0);
  const GLECMA_ElementFound f = glecma_elements_find(call->agent, parts, i);
  return f.found ? glecma_elements_value(parts, &f) : GLECMA_UNDEFINED;
}

/* Writes a string at `at` of the string being built, or `count` copies of it. False when the run is unwinding. */
static bool put(GLECMA_KernelCall * call, GLECMA_Handle built, uint32_t * at, GLECMA_Handle string, uint64_t count) {
  GLECMA_Value s = GLECMA_UNDEFINED, out = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, string, &s);
  const uint32_t n = glecma_string_value_length(s);
  for (uint64_t c = 0; n > 0 && c < count; c++) {
    for (uint32_t i = 0; i < n;) {
      const uint32_t m = n - i > GLECMA_KERNEL_POLL_INTERVAL ? GLECMA_KERNEL_POLL_INTERVAL : n - i;
      (void)glecma_handle_get(call->agent, string, &s);
      (void)glecma_handle_get(call->agent, built, &out);
      const uint8_t * narrow = glecma_string_value_latin1(s);
      if (narrow != NULL) {
        glecma_string_write_latin1(out, *at, narrow + i, m);
      } else {
        glecma_string_write_utf16(out, *at, glecma_string_value_utf16(s) + i, m);
      }
      *at += m;
      i += m;
      if (!glecma_kernel_work(call, m)) {
        return false;
      }
    }
  }
  return true;
}

/* array_join_copy(parts, separator): the elements' texts with the separator between every two. `parts` is an array of the
 * engine's own: a String is an element's text, and a Number is that many elements in a row whose text is empty. */
GLECMA_KernelStatus glecma_kernel_array_join_copy(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  uint32_t count = 0;
  if (call->argc != 2 || !glecma_value_is_array(agent, operand(call, 0)) || !glecma_value_is_string(operand(call, 1))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_Result measured = glecma_array_length(agent, call->args[0], &count, NULL);
  if (measured != GLECMA_OK) {
    return refused(call, measured);
  }
  const uint32_t width = glecma_string_value_length(operand(call, 1));
  const uint64_t cap = agent->options[GLECMA_OPTION_STRING_UNITS];
  bool wide = false;
  uint64_t total = 0, elements = 0;
  for (uint32_t i = 0; i < count; i++) {
    const GLECMA_Value p = part(call, i);
    if (glecma_value_is_string(p)) {
      total += glecma_string_value_length(p);
      wide = wide || glecma_string_value_utf16(p) != NULL;
      elements++;
    } else if (glecma_value_is_number(p)) {
      elements += (uint64_t)glecma_number_value(p); // at most 2^53 - 1 in all: the length of what is joined
    } else {
      return GLECMA_KSTATUS_NOT_APPLICABLE;
    }
    if (!glecma_kernel_work(call, 1)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  const uint64_t separators = width != 0 && elements > 1u ? elements - 1u : 0u;
  if (total > cap || (separators != 0 && separators > (cap - total) / width)) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    GLECMA_Result r = glecma_outcome_prepare(agent, &o, NULL);
    if (r == GLECMA_OK) {
      r = glecma_throw_code(agent, &o, GLECMA_ERROR_CODE_STRING_LENGTH, NULL, NULL);
    }
    return r == GLECMA_OK ? GLECMA_KSTATUS_THREW : refused(call, r);
  }
  if (count == 1u && separators == 0 && glecma_value_is_string(part(call, 0))) {
    return done(call, part(call, 0));
  }
  total += separators * width;
  wide = wide || (separators != 0 && glecma_string_value_utf16(operand(call, 1)) != NULL);
  GLECMA_Handle built, text;
  GLECMA_Result r = glecma_string_new_space(agent, (size_t)total, wide, &built, NULL);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &text, NULL);
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  uint32_t at = 0;
  uint64_t before = 0; // the elements written
  for (uint32_t i = 0; i < count; i++) {
    const GLECMA_Value p = part(call, i);
    const bool string = glecma_value_is_string(p);
    const uint64_t here = string ? 1u : (uint64_t)glecma_number_value(p);
    (void)glecma_handle_set(agent, text, p);
    if (!put(call, built, &at, call->args[1], before != 0 ? here : here - 1u) || (string && !put(call, built, &at, text, 1u)) ||
        !glecma_kernel_work(call, 1)) {
      return GLECMA_KSTATUS_UNWIND;
    }
    before += here;
  }
  call->result = built;
  return GLECMA_KSTATUS_DONE;
}
