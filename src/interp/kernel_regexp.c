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
 * The kernels of RegExp (clause 22.2; documentation/design.md, "Regular expressions"). A RegExp object is an ordinary object whose
 * REGEXP_DATA slot holds a record (regexp/program.h) and whose first property is `lastIndex`. Its pattern is compiled by `regex`
 * into a program cell; a match is `regex`'s, over the subject's own code units.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "buffer/block.h"
#include "heap/heap.h"
#include "interp/interp.h"
#include "key/key.h"
#include "object/array.h"
#include "object/islots.h"
#include "object/methods.h"
#include "object/object.h"
#include "realm/realm.h"
#include "regexp/program.h"
#include "string/str.h"
#include "unit/records.h"
#include "value/value.h"

#include <ghoti.io/regex/regex.h>
#include <ghoti.io/runtime-core/b/budget.h>

#include <string.h>

static GLECMA_Value word_of(const GLECMA_KernelCall * call, GLECMA_Handle handle) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, handle, &v);
  return v;
}

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  return i < call->argc ? word_of(call, call->args[i]) : GLECMA_UNDEFINED;
}

static GLECMA_KernelStatus refused(GLECMA_KernelCall * call, GLECMA_Result r) {
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, GLECMA_Value v) {
  const GLECMA_Result r = glecma_handle_new(call->agent, v, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* The record of a RegExp object, or undefined for any other value (RequireInternalSlot [[RegExpMatcher]]). */
static GLECMA_Value record_of(const GLECMA_KernelCall * call, GLECMA_Value v) {
  GLECMA_Value record = GLECMA_UNDEFINED;
  return glecma_islot_get(call->agent, v, GLECMA_ISLOT_REGEXP_DATA, &record) ? record : GLECMA_UNDEFINED;
}

/* A word of a record. */
static GLECMA_Value field(GLECMA_Value record, uint32_t which) {
  uint32_t length = 0;
  const GLECMA_Value * words = glecma_value_is_undefined(record) ? NULL : glecma_slots_value_words(record, &length);
  return words != NULL && which < length ? words[which] : GLECMA_UNDEFINED;
}

/* ---- Compiling (clause 22.2.3.3, RegExpInitialize) ------------------------------------------------------------------ */

/* What regex's hook reports the work through: it is told the work since it began. */
typedef struct {
  GLECMA_KernelCall * call;
  uint64_t told;
} CompilePoll;

static int compile_poll(void * context, uint64_t work) {
  CompilePoll * p = context;
  const uint64_t more = work - p->told;
  p->told = work;
  return glecma_kernel_work(p->call, more) ? 0 : 1;
}

/* The levels a pattern may nest: its opening parentheses and brackets, which is what regex's recursion is made of. */
static uint32_t nesting_bound(GLECMA_Value source) {
  const uint32_t length = glecma_string_value_length(source);
  uint32_t count = 0;
  for (uint32_t i = 0; i < length && count < GLECMA_REGEXP_NESTING; i++) {
    const uint16_t unit = glecma_string_value_unit_at(source, i);
    count += unit == '(' || unit == '[';
  }
  return count;
}

static GLECMA_KernelStatus too_large(GLECMA_KernelCall * call, const char * what) {
  return glecma_kernel_throw(call, GLECMA_ERROR_CODE_REGEXP_TOO_LARGE, what);
}

/* The names of the groups, each the string that is its property key, or undefined when no group has a name. */
static GLECMA_Result group_names(GLECMA_Agent * agent, const GRX_Regex * regex, GLECMA_Handle * out) {
  const uint32_t groups = (uint32_t)grx_regex_capture_count(regex);
  bool named = false;
  for (uint32_t i = 1; i <= groups && !named; i++) {
    named = grx_regex_capture_name(regex, i) != NULL;
  }
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, out, NULL);
  if (r != GLECMA_OK || !named) {
    return r;
  }
  r = glecma_slots_new(agent, groups, out, NULL);
  for (uint32_t i = 0; r == GLECMA_OK && i < groups; i++) {
    const char * name = grx_regex_capture_name(regex, i + 1u);
    if (name == NULL) {
      continue;
    }
    GLECMA_Handle string, atom;
    r = glecma_scope_open(agent, NULL);
    if (r != GLECMA_OK) {
      break;
    }
    r = glecma_string_from_utf8(agent, name, strlen(name), GCU_UTF_REFUSE, &string, NULL);
    if (r == GLECMA_OK) {
      r = glecma_atom_from_string(agent, string, &atom, NULL);
    }
    if (r == GLECMA_OK) {
      GLECMA_Value v = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, atom, &v);
      r = glecma_slots_set(agent, *out, i, v);
    }
    (void)glecma_scope_close(agent);
  }
  return r;
}

/* What `regex` answered when it built no program. */
static GLECMA_KernelStatus not_compiled(GLECMA_KernelCall * call, GRX_Result g, const GRX_Error * error, uint64_t refusals) {
  switch (g) {
  case GRX_ERR_SYNTAX:
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_REGEXP_SYNTAX, error->message);
  case GRX_ERR_LIMIT:
    // A request voted to stop, or a cap of the engine's was met.
    return error->diag == GRX_DIAG_COMPILE_STOPPED ? GLECMA_KSTATUS_UNWIND : too_large(call, error->message);
  case GRX_ERR_OOM:
    return refused(call, glecma_agent_alloc_failed(call->agent->context, refusals, NULL));
  default:
    return refused(call, GLECMA_ERR_INTERNAL);
  }
}

/*
 * Compiles the program in the handle, which has none. The pattern's units are copied first: the compile polls, a poll may collect,
 * and a collection may move the string. The work reported is a unit a code unit of the pattern and regex's own count. The program's
 * bytes outside the heap are counted last, when it hangs from its rooted cell, as a figure that every target and every budget
 * agrees on, since a collection they cause decides weak references.
 */
static GLECMA_KernelStatus compile_program(GLECMA_KernelCall * call, GLECMA_Handle program) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Limits * limits = &agent->run_limits;
  const GLECMA_RegexpProgram * p = glecma_regexp_program_of(agent, word_of(call, program));
  const GLECMA_Value source = p->source;
  const uint32_t length = glecma_string_value_length(source);
  if (length > limits->regexp_units) {
    return too_large(call, "regexp_units");
  }
  const uint64_t need = (uint64_t)GRX_COMPILE_STACK_BASE + (uint64_t)GRX_COMPILE_STACK_PER_LEVEL * nesting_bound(source);
  const uint64_t headroom = glecma_interp_native_headroom(agent);
  if ((headroom != 0 && headroom < need) || (agent->run_limits_set && limits->native_stack_bytes < need)) {
    return too_large(call, "native_stack_bytes");
  }
  const uint32_t options = p->options;
  const uint64_t refusals = grcore_context_memory_refusals(agent->context);
  uint16_t * units = gcu_allocator_malloc(agent->allocator, ((size_t)length + 1u) * sizeof(uint16_t));
  if (units == NULL) {
    return refused(call, glecma_agent_alloc_failed(agent->context, refusals, NULL));
  }
  for (uint32_t i = 0; i < length; i++) {
    units[i] = glecma_string_value_unit_at(source, i);
  }
  GRX_Limits caps;
  grx_limits_unlimited(&caps);
  caps.max_nesting_depth = GLECMA_REGEXP_NESTING;
  caps.max_captures = (size_t)limits->regexp_groups;
  caps.max_program_size = (size_t)limits->regexp_program;
  const GRX_TextView view = {units, length, GRX_TEXT_UTF16};
  // No pattern-level feature is passed: the registry of features has none (contract 5.4).
  const GRX_DialectOptions dialect = {GLECMA_REGEXP_EDITION, 0};
  CompilePoll state = {call, 0};
  const GRX_CompilePoll poll = {compile_poll, &state, GLECMA_KERNEL_POLL_INTERVAL};
  GRX_Error error;
  grx_error_clear(&error);
  GRX_Regex * regex = NULL;
  uint64_t work = 0;
  const GRX_Result g = grx_regex_compile_polled(&view, GRX_SYNTAX_ECMASCRIPT, options, &dialect, &caps, agent->allocator, &poll,
      &work, &error, &regex);
  gcu_allocator_free(agent->allocator, units);
  if (g != GRX_OK) {
    return not_compiled(call, g, &error, refusals);
  }
  // The work since the last call of the hook, and the pattern's own length.
  if (!glecma_kernel_work(call, (work > state.told ? work - state.told : 0u) + length)) {
    grx_regex_free(regex);
    return GLECMA_KSTATUS_UNWIND;
  }
  GLECMA_Handle names;
  const GLECMA_Result r = group_names(agent, regex, &names);
  if (r != GLECMA_OK) {
    grx_regex_free(regex);
    return refused(call, r);
  }
  GLECMA_RegexpProgram * made = glecma_regexp_program_of(agent, word_of(call, program));
  made->regex = regex;
  made->groups = (uint32_t)grx_regex_capture_count(regex);
  glecma_store(agent, made, &made->names, word_of(call, names));
  const uint64_t bytes = 64u * (uint64_t)grx_regex_program_size(regex) + 8u * (uint64_t)length;
  glecma_external_pressure(agent, bytes);
  glecma_external_added(agent, bytes);
  return GLECMA_KSTATUS_DONE;
}

/* A new program cell for a pattern, not yet compiled, in a new handle. */
static GLECMA_Result program_new(GLECMA_KernelCall * call, GLECMA_Handle source, uint32_t options, GLECMA_Handle * out) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, out, NULL);
  void * cell = NULL;
  if (r == GLECMA_OK) {
    r = glecma_alloc(agent, glecma_regexp_program_type(), sizeof(GLECMA_RegexpProgram), &cell, NULL);
  }
  if (r == GLECMA_OK) {
    GLECMA_RegexpProgram * p = cell; // the heap gives it zeroed
    p->options = options;
    glecma_store(agent, p, &p->source, word_of(call, source));
    glecma_store(agent, p, &p->names, GLECMA_UNDEFINED);
    r = glecma_handle_set(agent, *out, glecma_value_from_cell(GLECMA_TAG_OBJECT, p));
  }
  return r;
}

/* The flags of a string as bits; false for text that is no set of flags (clause 22.2.3.3, steps 7 and 8). */
static bool flag_bits(GLECMA_Value flags, uint32_t * bits) {
  const uint32_t length = glecma_string_value_length(flags);
  *bits = 0;
  for (uint32_t i = 0; i < length; i++) { // at most nine, since a ninth repeats one
    if (!glecma_regexp_flag_add(bits, glecma_string_value_unit_at(flags, i))) {
      return false;
    }
  }
  return true;
}

/*
 * regexp_compile(source, flags, from): the program of a pattern under these flags. `from` is a RegExp object, a program, or
 * undefined; its program is answered when it was compiled from the same string with the same options, since `g`, `y` and `d` do
 * not reach a program.
 */
GLECMA_KernelStatus glecma_kernel_regexp_compile(GLECMA_KernelCall * call) {
  if (call->argc != 3 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_string(operand(call, 1))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  uint32_t bits = 0;
  if (!flag_bits(operand(call, 1), &bits)) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_REGEXP_FLAGS, NULL);
  }
  const uint32_t options = glecma_regexp_options(bits);
  GLECMA_Value from = operand(call, 2);
  const GLECMA_Value record = record_of(call, from);
  if (!glecma_value_is_undefined(record)) {
    from = field(record, GLECMA_REGEXP_PROGRAM);
  }
  const GLECMA_RegexpProgram * p = glecma_regexp_program_of(call->agent, from);
  if (p != NULL && p->options == options && p->source == operand(call, 0)) {
    return done(call, from);
  }
  GLECMA_Handle program;
  const GLECMA_Result r = program_new(call, call->args[0], options, &program);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  const GLECMA_KernelStatus status = compile_program(call, program);
  if (status == GLECMA_KSTATUS_DONE) {
    return done(call, word_of(call, program));
  }
  return status;
}

/* ---- The objects ---------------------------------------------------------------------------------------------------- */

/* A record with `words` in its first places, in a new handle. */
static GLECMA_Result record_new(GLECMA_KernelCall * call, GLECMA_Handle * out) {
  return glecma_slots_new(call->agent, GLECMA_REGEXP_WORDS, out, NULL);
}

/* regexp_alloc(prototype, legacy) (RegExpAlloc, clause 22.2.3.2): an object with `lastIndex` and an empty record. */
GLECMA_KernelStatus glecma_kernel_regexp_alloc(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  if (call->argc != 2 || !glecma_value_is_object(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle record, key, zero, realm = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, call->args[0], &call->result, NULL);
  if (r == GLECMA_OK) {
    r = glecma_key_from_latin1(agent, (const uint8_t *)"lastIndex", 9, &key, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, glecma_number_from_int32(0), &zero, NULL);
  }
  if (r == GLECMA_OK) {
    const GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
        GLECMA_DESC_CONFIGURABLE, true, false, false, zero, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    bool ok = false;
    r = glecma_object_define_own_property(agent, call->result, key, &d, &ok, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_current(agent, &realm, NULL);
  }
  if (r == GLECMA_OK) {
    r = record_new(call, &record);
  }
  if (r == GLECMA_OK) {
    r = glecma_slots_set(agent, record, GLECMA_REGEXP_REALM, word_of(call, realm));
  }
  if (r == GLECMA_OK) {
    r = glecma_slots_set(agent, record, GLECMA_REGEXP_LEGACY, glecma_value_from_bool(operand(call, 1) == GLECMA_TRUE));
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, call->result, GLECMA_ISLOT_REGEXP_DATA, record, NULL);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* regexp_install(object, source, flags, program): a new record in place of the object's, by one store. */
GLECMA_KernelStatus glecma_kernel_regexp_install(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  uint32_t bits = 0;
  if (call->argc != 4 || glecma_value_is_undefined(record_of(call, operand(call, 0))) ||
      !glecma_value_is_string(operand(call, 1)) || !glecma_value_is_string(operand(call, 2)) || !flag_bits(operand(call, 2), &bits) ||
      glecma_regexp_program_of(agent, operand(call, 3)) == NULL) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle record;
  GLECMA_Result r = record_new(call, &record);
  if (r == GLECMA_OK) {
    const GLECMA_Value old = record_of(call, operand(call, 0));
    const GLECMA_Value words[GLECMA_REGEXP_WORDS] = {[GLECMA_REGEXP_SOURCE] = operand(call, 1),
        [GLECMA_REGEXP_FLAGS] = operand(call, 2), [GLECMA_REGEXP_BITS] = glecma_number_from_int32((int32_t)bits),
        [GLECMA_REGEXP_PROGRAM] = operand(call, 3), [GLECMA_REGEXP_REALM] = field(old, GLECMA_REGEXP_REALM),
        [GLECMA_REGEXP_LEGACY] = field(old, GLECMA_REGEXP_LEGACY)};
    for (uint32_t i = 0; r == GLECMA_OK && i < GLECMA_REGEXP_WORDS; i++) {
      r = glecma_slots_set(agent, record, i, words[i]); // no allocation, so no word above has moved
    }
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  glecma_islot_replace(agent, operand(call, 0), GLECMA_ISLOT_REGEXP_DATA, word_of(call, record));
  return done(call, GLECMA_UNDEFINED);
}

/* regexp_original(value, which): a word of the record of a RegExp object (GLECMA_REGEXP_*), or undefined for any other value. */
GLECMA_KernelStatus glecma_kernel_regexp_original(GLECMA_KernelCall * call) {
  if (call->argc != 2 || !glecma_value_is_number(operand(call, 1))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const double which = glecma_number_value(operand(call, 1));
  if (!(which >= 0.0 && which < (double)GLECMA_REGEXP_WORDS && which != (double)GLECMA_REGEXP_PROGRAM)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return done(call, field(record_of(call, operand(call, 0)), (uint32_t)which));
}

/* regexp_flag(value, bit): whether a RegExp object has a flag, or undefined for any other value (RegExpHasFlag, clause 22.2.6.4.1). */
GLECMA_KernelStatus glecma_kernel_regexp_flag(GLECMA_KernelCall * call) {
  if (call->argc != 2 || !glecma_value_is_number(operand(call, 1))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_Value record = record_of(call, operand(call, 0));
  if (glecma_value_is_undefined(record)) {
    return done(call, GLECMA_UNDEFINED);
  }
  const uint32_t bits = (uint32_t)glecma_number_value(field(record, GLECMA_REGEXP_BITS));
  const uint32_t bit = (uint32_t)glecma_number_value(operand(call, 1));
  return done(call, glecma_value_from_bool((bits & bit) != 0));
}

/* ---- Matching (clause 22.2.7.2, RegExpBuiltinExec) ------------------------------------------------------------------- */

/* The most work one call of regexp_match asks of the search, and the most a run may have done and still be kept: the two stacks
 * of a run grow with the work of its search, so one that did no more than this holds little. */
#define REGEXP_STEP 4096u

/* The program of a match gets its run back, to keep for the next search. */
static void give_back(GLECMA_Agent * agent, GLECMA_RegexpMatch * m) {
  GLECMA_RegexpProgram * p = glecma_regexp_program_of(agent, m->program);
  if (p != NULL && p->idle == NULL && grx_run_work(m->run) <= REGEXP_STEP) {
    p->idle = m->run;
  } else {
    grx_run_destroy(m->run);
  }
  m->run = NULL;
}

/* The subject of the kernel being called: its second operand. */
static GLECMA_Value call_subject(const GLECMA_KernelCall * call) {
  return operand(call, 1);
}

/* A run for a match that has none, at the start of its search. */
static GLECMA_KernelStatus start_run(GLECMA_KernelCall * call, GLECMA_RegexpMatch * m) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_RegexpProgram * p = glecma_regexp_program_of(agent, m->program);
  const uint64_t refusals = grcore_context_memory_refusals(agent->context);
  GRX_Run * run = p->idle;
  p->idle = NULL;
  if (run == NULL) {
    GRX_Limits limits;
    grx_limits_unlimited(&limits); // the fuel and the memory of the context are what end a search
    const GRX_Result g = grx_run_create(p->regex, &limits, agent->allocator, &run);
    if (g != GRX_OK) {
      return refused(call, g == GRX_ERR_OOM ? glecma_agent_alloc_failed(agent->context, refusals, NULL) : GLECMA_ERR_INTERNAL);
    }
  }
  if (grx_run_start(run, m->begin, (m->bits & GLECMA_REGEXP_STICKY) != 0 ? GRX_RUN_ANCHORED : GRX_RUN_NONE) != GRX_OK) {
    grx_run_destroy(run);
    return refused(call, GLECMA_ERR_INTERNAL);
  }
  m->run = run;
  return GLECMA_KSTATUS_DONE;
}

/* A new match cell for the program in a handle, in a new handle. Its size is known before any of the search is done, so
 * nothing is allocated after a step that found something. */
static GLECMA_Result match_new(GLECMA_KernelCall * call, GLECMA_Handle program, GLECMA_Handle subject, uint32_t begin,
    uint32_t bits, GLECMA_Handle * out) {
  GLECMA_Agent * agent = call->agent;
  const uint32_t groups = glecma_regexp_program_of(agent, word_of(call, program))->groups;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, out, NULL);
  void * cell = NULL;
  if (r == GLECMA_OK) {
    r = glecma_alloc(agent, glecma_regexp_match_type(), glecma_regexp_match_size(groups), &cell, NULL);
  }
  if (r == GLECMA_OK) {
    GLECMA_RegexpMatch * m = cell; // the heap gives it zeroed
    m->begin = begin;
    m->bits = bits;
    m->groups = groups;
    glecma_store(agent, m, &m->program, word_of(call, program));
    glecma_store(agent, m, &m->subject, word_of(call, subject));
    r = glecma_handle_set(agent, *out, glecma_value_from_cell(GLECMA_TAG_OBJECT, m));
  }
  return r;
}

/* The first call: the program of the object, compiled if it is a restored one, and the cell. */
static GLECMA_KernelStatus match_begin(GLECMA_KernelCall * call, GLECMA_Handle * cell) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Value record = record_of(call, operand(call, 0));
  if (glecma_value_is_undefined(record) || !glecma_value_is_string(operand(call, 1)) || !glecma_value_is_number(operand(call, 2))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const double index = glecma_number_value(operand(call, 2));
  if (!(index >= 0.0 && index <= (double)glecma_string_value_length(operand(call, 1)))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t bits = (uint32_t)glecma_number_value(field(record, GLECMA_REGEXP_BITS));
  GLECMA_Handle program;
  GLECMA_Result r = glecma_handle_new(agent, field(record, GLECMA_REGEXP_PROGRAM), &program, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  if (glecma_regexp_program_of(agent, word_of(call, program))->regex == NULL) {
    const GLECMA_KernelStatus status = compile_program(call, program);
    if (status != GLECMA_KSTATUS_DONE) {
      return status;
    }
  }
  r = match_new(call, program, call->args[1], (uint32_t)index, bits, cell);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* One step of the cursor's search, of at most REGEXP_STEP units of regex's work, its new work added to `spent`. A match
 * that is found has its spans in the cell. The subject's address is read for this call: the string may have moved, or changed
 * its form, since the last. */
static GLECMA_KernelStatus search_step(GLECMA_KernelCall * call, GLECMA_RegexpMatch * m, GRX_RunStatus * found,
    uint64_t * spent) {
  GLECMA_Agent * agent = call->agent;
  const uint8_t * bytes = glecma_string_value_latin1(m->subject);
  const GRX_TextView subject = {bytes != NULL ? (const void *)bytes : (const void *)glecma_string_value_utf16(m->subject),
      glecma_string_value_length(m->subject), bytes != NULL ? GRX_TEXT_LATIN1 : GRX_TEXT_UTF16};
  const uint64_t refusals = grcore_context_memory_refusals(agent->context);
  const GRX_Result g = grx_run_step(m->run, &subject, REGEXP_STEP, found);
  if (g != GRX_OK) {
    // A run that failed repeats its failure, so it is dropped, and the retry searches from the start with another.
    grx_run_destroy(m->run);
    m->run = NULL;
    return refused(call, g == GRX_ERR_OOM ? glecma_agent_alloc_failed(agent->context, refusals, NULL) : GLECMA_ERR_INTERNAL);
  }
  const uint64_t work = grx_run_work(m->run);
  if (work > m->charged) {
    *spent += work - m->charged;
    m->charged = work;
  }
  if (*found == GRX_RUN_MATCHED) {
    const GRX_Match * match = grx_run_match(m->run);
    uint32_t * span = glecma_regexp_match_span(m);
    for (uint32_t i = 0; i <= m->groups; i++) {
      GRX_Capture capture = {GRX_NPOS, GRX_NPOS};
      (void)grx_match_group(match, i, &capture);
      span[2u * i] = capture.start == GRX_NPOS ? UINT32_MAX : (uint32_t)capture.start;
      span[2u * i + 1u] = capture.end == GRX_NPOS ? UINT32_MAX : (uint32_t)capture.end;
    }
  }
  return GLECMA_KSTATUS_DONE;
}

/* One step of a search of at most REGEXP_STEP units of regex's work: null or the match cell when it is over, and otherwise
 * MORE with the cell. */
static GLECMA_KernelStatus match_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Handle cell = GLECMA_NO_HANDLE;
  if (glecma_value_is_undefined(operand(call, 3))) {
    const GLECMA_KernelStatus status = match_begin(call, &cell);
    if (status != GLECMA_KSTATUS_DONE) {
      return status;
    }
  } else {
    cell = call->args[3];
  }
  GLECMA_RegexpMatch * m = glecma_regexp_match_of(agent, word_of(call, cell));
  if (m == NULL) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (m->run == NULL) {
    const GLECMA_KernelStatus status = start_run(call, m);
    if (status != GLECMA_KSTATUS_DONE) {
      return status;
    }
  }
  GRX_RunStatus found = GRX_RUN_MORE;
  const GLECMA_KernelStatus stepped = search_step(call, m, &found, spent);
  if (stepped != GLECMA_KSTATUS_DONE) {
    return stepped;
  }
  if (found == GRX_RUN_MORE) {
    call->result = cell;
    return GLECMA_KSTATUS_MORE;
  }
  if (found == GRX_RUN_MATCHED) {
    give_back(agent, m);
    call->result = cell;
    return GLECMA_KSTATUS_DONE;
  }
  give_back(agent, m);
  return done(call, GLECMA_NULL);
}

/* A kernel that does one bounded increment a call, and reports what it did. */
static GLECMA_KernelStatus incremental(GLECMA_KernelCall * call, GLECMA_KernelStatus (*increment)(GLECMA_KernelCall *, uint64_t *)) {
  uint64_t spent = 0;
  const GLECMA_KernelStatus status = increment(call, &spent);
  if ((status == GLECMA_KSTATUS_DONE || status == GLECMA_KSTATUS_MORE) && !glecma_kernel_work(call, spent)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return status;
}

/* regexp_match(object, subject, index, progress): searches the subject from `index`, at or after it, or at it alone for a
 * sticky one. Null when there is no match, and otherwise the match cell. */
GLECMA_KernelStatus glecma_kernel_regexp_match(GLECMA_KernelCall * call) {
  if (call->argc != 4) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return incremental(call, match_increment);
}

/* regexp_end(match): where the whole match ends. */
GLECMA_KernelStatus glecma_kernel_regexp_end(GLECMA_KernelCall * call) {
  const GLECMA_RegexpMatch * m = call->argc == 1 ? glecma_regexp_match_of(call->agent, operand(call, 0)) : NULL;
  if (m == NULL || glecma_regexp_match_span(m)[1] == UINT32_MAX) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return done(call, glecma_number_from_int32((int32_t)glecma_regexp_match_span(m)[1]));
}

typedef struct {
  GLECMA_KernelCall * call;
  bool aborted;
} SubstringPoll;

static bool substring_work(void * context, uint64_t units) {
  SubstringPoll * p = context;
  p->aborted = !glecma_kernel_work(p->call, units);
  return !p->aborted;
}

/* ---- A pristine object ------------------------------------------------------------------------------------------------- */

/* regexp_pristine(object, species): whether the symbol methods may take the short way: a RegExp object with the realm's
 * RegExp.prototype as it was made, nothing of its own that the clauses would read from it, and a `lastIndex` that can be
 * written; with `species`, what SpeciesConstructor reads is as it was made too, and the object has no @@match of its own, which the
 * constructor of the splitter would read. */
GLECMA_KernelStatus glecma_kernel_regexp_pristine(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  if (call->argc != 2) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (glecma_value_is_undefined(record_of(call, operand(call, 0))) || agent->slow_paths_only) {
    return done(call, GLECMA_FALSE);
  }
  GLECMA_Handle realm = GLECMA_NO_HANDLE, cell = GLECMA_NO_HANDLE, initial = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_realm_current(agent, &realm, NULL);
  bool pristine = false;
  if (r == GLECMA_OK) {
    r = glecma_realm_regexp_prototype_cell(agent, realm, &cell, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_REG_EXP_PROTOTYPE, &initial, NULL, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_object_get_prototype(agent, call->args[0], &proto, NULL);
  }
  if (r == GLECMA_OK) {
    pristine = glecma_cell_value_valid(agent, word_of(call, cell)) && proto != GLECMA_NO_HANDLE &&
        word_of(call, proto) == word_of(call, initial);
  }
  if (r == GLECMA_OK && pristine && operand(call, 1) == GLECMA_TRUE) {
    r = glecma_realm_regexp_species_cell(agent, realm, &cell, NULL);
    pristine = r == GLECMA_OK && glecma_cell_value_valid(agent, word_of(call, cell));
  }
  static const char * const names[] = {"exec", "flags", "hasIndices", "global", "ignoreCase", "multiline", "dotAll", "unicode",
      "unicodeSets", "sticky", "constructor", "lastIndex"};
  for (size_t i = 0; r == GLECMA_OK && pristine && i < sizeof(names) / sizeof(names[0]); i++) {
    GLECMA_Handle key;
    bool found = false;
    GLECMA_PropertyDescriptor d = {0};
    r = glecma_key_from_latin1(agent, (const uint8_t *)names[i], strlen(names[i]), &key, NULL);
    if (r == GLECMA_OK) {
      r = glecma_object_get_own_property(agent, call->args[0], key, &found, &d, NULL);
    }
    const bool last = i + 1u == sizeof(names) / sizeof(names[0]);
    pristine = r == GLECMA_OK && (last ? found && (d.fields & GLECMA_DESC_VALUE) != 0 && d.writable : !found);
  }
  // The splitter's constructor asks IsRegExp of the object, so an own @@match of it is read too, and may run a getter.
  if (r == GLECMA_OK && pristine && operand(call, 1) == GLECMA_TRUE) {
    GLECMA_Handle key;
    bool found = false;
    GLECMA_PropertyDescriptor d = {0};
    r = glecma_symbol_well_known(agent, GLECMA_WELL_KNOWN_MATCH, &key, NULL);
    if (r == GLECMA_OK) {
      r = glecma_object_get_own_property(agent, call->args[0], key, &found, &d, NULL);
    }
    pristine = r == GLECMA_OK && !found;
  }
  return r == GLECMA_OK ? done(call, glecma_value_from_bool(pristine)) : refused(call, r);
}

/* ---- The legacy static properties (the RegExp Legacy Static Properties proposal) --------------------------------------- */

static bool legacy_on(GLECMA_KernelCall * call, GLECMA_Result * r) {
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  *r = glecma_realm_current(call->agent, &realm, NULL);
  return *r == GLECMA_OK &&
      glecma_realm_extension_enabled(call->agent, realm, GLECMA_EXTENSION_REGEXP_LEGACY_STATICS);
}

/* regexp_matched(match): the match is the last one of the running realm, when the realm keeps them. */
GLECMA_KernelStatus glecma_kernel_regexp_matched(GLECMA_KernelCall * call) {
  if (call->argc != 1 || glecma_regexp_match_of(call->agent, operand(call, 0)) == NULL) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Result r = GLECMA_OK;
  if (legacy_on(call, &r)) {
    r = glecma_realm_regexp_matched(call->agent, operand(call, 0));
  }
  return r == GLECMA_OK ? done(call, GLECMA_UNDEFINED) : refused(call, r);
}

/* regexp_may_compile(object): whether `compile` may change a RegExp object. With the extension on, only one of the running
 * realm that %RegExp% itself made may be. */
GLECMA_KernelStatus glecma_kernel_regexp_may_compile(GLECMA_KernelCall * call) {
  const GLECMA_Value record = call->argc == 1 ? record_of(call, operand(call, 0)) : GLECMA_UNDEFINED;
  if (glecma_value_is_undefined(record)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Result r = GLECMA_OK;
  const bool on = legacy_on(call, &r);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  return done(call, glecma_value_from_bool(!on || (field(record, GLECMA_REGEXP_LEGACY) == GLECMA_TRUE &&
                                                      field(record, GLECMA_REGEXP_REALM) ==
                                                          glecma_realm_current_word(call->agent))));
}

/* regexp_static(which, value): `input` (0), `lastMatch` (1), `lastParen` (2), `leftContext` (3), `rightContext` (4) and
 * `$1` to `$9` (5 to 13) of the last match, all "" before the first; with a `value` that is a string, `input` is set to it
 * instead. */
GLECMA_KernelStatus glecma_kernel_regexp_static(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  if (call->argc != 2 || !glecma_value_is_number(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t which = (uint32_t)glecma_number_value(operand(call, 0));
  if (which == 0 && glecma_value_is_string(operand(call, 1))) {
    const GLECMA_Result r = glecma_realm_regexp_set_input(agent, operand(call, 1));
    return r == GLECMA_OK ? done(call, GLECMA_UNDEFINED) : refused(call, r);
  }
  GLECMA_Value match = GLECMA_UNDEFINED, input = GLECMA_UNDEFINED;
  glecma_realm_regexp_last(agent, &match, &input);
  const GLECMA_RegexpMatch * m = glecma_regexp_match_of(agent, match);
  if (which == 0 && !glecma_value_is_undefined(input)) {
    return done(call, input);
  }
  uint32_t start = 0, end = 0;
  if (m != NULL) {
    const uint32_t * span = glecma_regexp_match_span(m);
    const uint32_t group = which == 1 ? 0 : which == 2 ? m->groups : which >= 5 ? which - 4u : 0;
    if (which == 0) {
      return done(call, m->subject);
    }
    if (which == 3) {
      end = span[0];
    } else if (which == 4) {
      start = span[1];
      end = glecma_string_value_length(m->subject);
    } else if (group <= m->groups && (which != 2 || m->groups != 0) && span[2u * group] != UINT32_MAX) {
      start = span[2u * group];
      end = span[2u * group + 1u];
    }
  }
  if (start == end) {
    const GLECMA_Result r = glecma_string_from_latin1(agent, (const uint8_t *)"", 0, &call->result, NULL);
    return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
  }
  GLECMA_Handle subject;
  GLECMA_Result r = glecma_handle_new(agent, m->subject, &subject, NULL);
  SubstringPoll state = {call, false};
  GLECMA_WorkPoll poll = {substring_work, &state, false};
  if (r == GLECMA_OK) {
    r = glecma_string_substring_polled(agent, subject, start, end, &call->result, &poll, NULL);
  }
  if (poll.aborted || state.aborted) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* ---- The result of a match (clause 22.2.7.2, steps 20 on) ------------------------------------------------------------- */

/* CreateDataPropertyOrThrow of an ASCII name on an object the program cannot reach yet. */
static GLECMA_Result put_named(GLECMA_KernelCall * call, GLECMA_Handle object, const char * name, GLECMA_Handle value) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Handle key;
  GLECMA_Result r = glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &key, NULL);
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &o, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_op_create_data_property_or_throw(agent, object, key, value, &o, NULL);
  }
  return r == GLECMA_OK && o.completion != GLECMA_DONE ? GLECMA_ERR_INTERNAL : r;
}

static GLECMA_Result append(GLECMA_Agent * agent, GLECMA_Handle array, GLECMA_Handle value) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result r = glecma_outcome_prepare(agent, &o, NULL);
  if (r == GLECMA_OK) {
    r = glecma_array_append(agent, array, value, false, &o, NULL);
  }
  return r == GLECMA_OK && o.completion != GLECMA_DONE ? GLECMA_ERR_INTERNAL : r;
}

/* The property of `groups` for group `i`, whose value is in `value`: a name used twice takes the value of the group that took
 * part, and keeps the place of the first. */
static GLECMA_Result put_group(GLECMA_KernelCall * call, GLECMA_Handle names, GLECMA_Handle groups, uint32_t i,
    bool participated, GLECMA_Handle value) {
  GLECMA_Agent * agent = call->agent;
  uint32_t count = 0;
  const GLECMA_Value * words = glecma_slots_value_words(word_of(call, names), &count);
  if (i >= count || glecma_value_is_undefined(words[i])) {
    return GLECMA_OK;
  }
  GLECMA_Handle string, key;
  GLECMA_Result r = glecma_handle_new(agent, words[i], &string, NULL);
  if (r == GLECMA_OK) {
    r = glecma_key_from_string(agent, string, &key, NULL);
  }
  if (r == GLECMA_OK && !participated) {
    bool found = false;
    GLECMA_PropertyDescriptor d = {0};
    r = glecma_object_get_own_property(agent, groups, key, &found, &d, NULL);
    if (r != GLECMA_OK || found) {
      return r;
    }
  }
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &o, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_op_create_data_property_or_throw(agent, groups, key, value, &o, NULL);
  }
  return r == GLECMA_OK && o.completion != GLECMA_DONE ? GLECMA_ERR_INTERNAL : r;
}

/* The handles the building of a result keeps. */
typedef struct {
  GLECMA_Handle array, names, groups, indices, index_groups, proto, undefined;
} Result;

/* The number `n` in a new handle. */
static GLECMA_Result number(GLECMA_Agent * agent, uint32_t n, GLECMA_Handle * out) {
  return glecma_handle_new(agent, glecma_number((double)n), out, NULL);
}

/* The array, its `index` and `input`, and the objects for the named groups and the indices. */
static GLECMA_Result result_begin(GLECMA_KernelCall * call, Result * out) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_RegexpMatch * m = glecma_regexp_match_of(agent, operand(call, 0));
  const bool has_indices = (m->bits & GLECMA_REGEXP_HAS_INDICES) != 0;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, at, input, none;
  GLECMA_Result r = glecma_handle_new(agent, glecma_regexp_program_of(agent, m->program)->names, &out->names, NULL);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &out->undefined, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_NULL, &none, NULL);
  }
  const bool named = r == GLECMA_OK && !glecma_value_is_undefined(word_of(call, out->names));
  out->groups = out->undefined;
  out->index_groups = out->undefined;
  if (r == GLECMA_OK) {
    r = glecma_realm_current(agent, &realm, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &out->proto, NULL, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_array_create(agent, 0, out->proto, &out->array, NULL);
  }
  if (r == GLECMA_OK && named) {
    r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, none, &out->groups, NULL);
  }
  if (r == GLECMA_OK && named && has_indices) {
    r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, none, &out->index_groups, NULL);
  }
  if (r == GLECMA_OK && has_indices) {
    r = glecma_array_create(agent, 0, out->proto, &out->indices, NULL);
  }
  m = glecma_regexp_match_of(agent, operand(call, 0));
  if (r == GLECMA_OK) {
    r = number(agent, glecma_regexp_match_span(m)[0], &at);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, glecma_regexp_match_of(agent, operand(call, 0))->subject, &input, NULL);
  }
  if (r == GLECMA_OK) {
    r = put_named(call, out->array, "index", at);
  }
  if (r == GLECMA_OK) {
    r = put_named(call, out->array, "input", input);
  }
  if (r == GLECMA_OK) {
    r = put_named(call, out->array, "groups", out->groups);
  }
  return r;
}

/* Group `i`: the element of the array, and of the indices, and the properties its name has. */
static GLECMA_KernelStatus result_group(GLECMA_KernelCall * call, const Result * out, uint32_t i) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_RegexpMatch * m = glecma_regexp_match_of(agent, operand(call, 0));
  const uint32_t start = glecma_regexp_match_span(m)[2u * i], end = glecma_regexp_match_span(m)[2u * i + 1u];
  const bool participated = start != UINT32_MAX, has_indices = (m->bits & GLECMA_REGEXP_HAS_INDICES) != 0;
  GLECMA_Handle value = out->undefined, pair = out->undefined, subject, low, high;
  GLECMA_Result r = glecma_handle_new(agent, m->subject, &subject, NULL);
  if (r == GLECMA_OK && participated) {
    SubstringPoll state = {call, false};
    GLECMA_WorkPoll poll = {substring_work, &state, false};
    r = glecma_string_substring_polled(agent, subject, start, end, &value, &poll, NULL);
    if (poll.aborted || state.aborted) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  if (r == GLECMA_OK) {
    r = append(agent, out->array, value);
  }
  if (r == GLECMA_OK && i != 0 && !glecma_value_is_undefined(word_of(call, out->names))) {
    r = put_group(call, out->names, out->groups, i - 1u, participated, value);
  }
  if (r == GLECMA_OK && has_indices) {
    if (participated) {
      r = glecma_array_create(agent, 0, out->proto, &pair, NULL);
      if (r == GLECMA_OK) {
        r = number(agent, start, &low);
      }
      if (r == GLECMA_OK) {
        r = number(agent, end, &high);
      }
      if (r == GLECMA_OK) {
        r = append(agent, pair, low);
      }
      if (r == GLECMA_OK) {
        r = append(agent, pair, high);
      }
    }
    if (r == GLECMA_OK) {
      r = append(agent, out->indices, pair);
    }
    if (r == GLECMA_OK && i != 0 && !glecma_value_is_undefined(word_of(call, out->names))) {
      r = put_group(call, out->names, out->index_groups, i - 1u, participated, pair);
    }
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* regexp_build_result(match): the array `exec` answers for a match. */
GLECMA_KernelStatus glecma_kernel_regexp_build_result(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_RegexpMatch * m = call->argc == 1 ? glecma_regexp_match_of(agent, operand(call, 0)) : NULL;
  if (m == NULL) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint32_t groups = m->groups;
  const bool has_indices = (m->bits & GLECMA_REGEXP_HAS_INDICES) != 0;
  Result out = {0};
  GLECMA_Result r = result_begin(call, &out);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  for (uint32_t i = 0; i <= groups; i++) {
    r = glecma_scope_open(agent, NULL);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    GLECMA_KernelStatus status = result_group(call, &out, i);
    (void)glecma_scope_close(agent);
    if (status == GLECMA_KSTATUS_DONE && !glecma_kernel_work(call, 1u)) {
      status = GLECMA_KSTATUS_UNWIND;
    }
    if (status != GLECMA_KSTATUS_DONE) {
      return status;
    }
  }
  if (has_indices) {
    r = put_named(call, out.indices, "groups", out.index_groups);
    if (r == GLECMA_OK) {
      r = put_named(call, out.array, "indices", out.indices);
    }
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
  }
  call->result = out.array;
  return GLECMA_KSTATUS_DONE;
}

/* ---- EscapeRegExpPattern (clause 22.2.6.13.1) ------------------------------------------------------------------------ */

/*
 * The source as a literal would read it: a solidus outside a class is escaped, and a line terminator is its escape, whether or
 * not a backslash stood before it. A class ends at the first `]` that no backslash escapes, as the lexical grammar of a literal
 * has it, whatever nesting `v` allows. A pattern may be as long as a string may be, so it is read an interval at a time, and
 * the source is read again from the record after each report, which may move it.
 */
typedef struct {
  uint32_t at;
  uint64_t n;
  bool escaped, in_class, changed; ///< `changed`: the result is not the source (a backslash and a line feed is as long).
} Escape;

/* One interval of the source, to `out` when it is not NULL; false when there was none left. */
static bool escape_step(GLECMA_Value source, Escape * e, uint16_t * out) {
  const uint32_t length = glecma_string_value_length(source);
  const uint32_t end = length - e->at > GLECMA_KERNEL_POLL_INTERVAL ? e->at + GLECMA_KERNEL_POLL_INTERVAL : length;
  for (; e->at < end; e->at++) {
    const uint16_t unit = glecma_string_value_unit_at(source, e->at);
    const char * terminator = unit == 0x000Au ? "\\n" : unit == 0x000Du ? "\\r" : unit == 0x2028u ? "\\u2028"
        : unit == 0x2029u ? "\\u2029" : NULL;
    if (terminator != NULL) {
      e->changed = true;
      for (const char * c = terminator + (e->escaped ? 1 : 0); *c != 0; c++, e->n++) {
        if (out != NULL) {
          out[e->n] = (uint16_t)*c;
        }
      }
      e->escaped = false;
      continue;
    }
    if (unit == '/' && !e->escaped && !e->in_class) {
      if (out != NULL) {
        out[e->n] = '\\';
      }
      e->n++;
      e->changed = true;
    }
    if (!e->escaped) {
      e->in_class = unit == '[' || (e->in_class && unit != ']');
    }
    e->escaped = !e->escaped && unit == '\\';
    if (out != NULL) {
      out[e->n] = unit;
    }
    e->n++;
  }
  return e->at < length;
}

/* The source of the RegExp object that is the first operand. */
static GLECMA_Value source_of(const GLECMA_KernelCall * call) {
  return field(record_of(call, operand(call, 0)), GLECMA_REGEXP_SOURCE);
}

/* The whole source, reporting each interval: its escaped length in `e`, or false when the poll unwinds. */
static bool escape_source(GLECMA_KernelCall * call, uint16_t * out, Escape * e) {
  *e = (Escape){0, 0, false, false, false};
  for (;;) {
    const uint32_t from = e->at;
    const bool more = escape_step(source_of(call), e, out);
    if (!glecma_kernel_work(call, e->at - from)) {
      return false;
    }
    if (!more) {
      return true;
    }
  }
}

/* regexp_source(value): the `source` of a RegExp object, "(?:)" for an empty pattern, or undefined for any other value. */
GLECMA_KernelStatus glecma_kernel_regexp_source(GLECMA_KernelCall * call) {
  if (call->argc != 1) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (glecma_value_is_undefined(record_of(call, operand(call, 0)))) {
    return done(call, GLECMA_UNDEFINED);
  }
  GLECMA_Agent * agent = call->agent;
  if (glecma_string_value_length(source_of(call)) == 0) {
    static const uint8_t empty[4] = {'(', '?', ':', ')'};
    const GLECMA_Result r = glecma_string_from_latin1(agent, empty, sizeof(empty), &call->result, NULL);
    return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
  }
  Escape e;
  if (!escape_source(call, NULL, &e)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  if (!e.changed) {
    return done(call, source_of(call));
  }
  const uint64_t escaped = e.n;
  if (escaped > UINT32_MAX) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_STRING_LENGTH, NULL);
  }
  const uint64_t refusals = grcore_context_memory_refusals(agent->context);
  uint16_t * units = gcu_allocator_malloc(agent->allocator, (size_t)escaped * sizeof(uint16_t));
  if (units == NULL) {
    return refused(call, glecma_agent_alloc_failed(agent->context, refusals, NULL));
  }
  GLECMA_KernelStatus status = GLECMA_KSTATUS_UNWIND;
  if (escape_source(call, units, &e)) {
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    const GLECMA_Result r = glecma_string_from_utf16(agent, units, (size_t)escaped, &call->result, &f);
    status = r == GLECMA_OK ? GLECMA_KSTATUS_DONE
        : glecma_kernel_cap(r, &f) ? glecma_kernel_throw(call, GLECMA_ERROR_CODE_STRING_LENGTH, NULL) : refused(call, r);
  }
  gcu_allocator_free(agent->allocator, units);
  return status;
}

/* ---- Every match at once, for an object nothing has touched ------------------------------------------------------------ */

/*
 * `@@match` and `@@replace` with `g`, and `@@split`, ask a pattern for one match after another, and no script can run between two
 * of them when the object is pristine: the whole list is found here. Split searches forward from a place instead of trying each
 * place with `y`, which is the same: the first match the search finds is at the first place an anchored one exists.
 */
typedef enum { MATCH_ALL_STRINGS = 0, MATCH_ALL_CELLS = 1, MATCH_ALL_SPLIT = 2 } MatchAllMode;

/* What is kept between the increments, in a slot array. */
enum {
  ALL_CURSOR,    // the match cell that holds the search
  ALL_LIST,      // the array the answers go to
  ALL_AT,        // where the next search begins
  ALL_PIECE,     // split: where the next piece begins
  ALL_COUNT,     // the answers kept
  ALL_LAST,      // the spans of the last match the clauses would have run, for the legacy statics, or undefined
  ALL_SEARCHING, // whether a search is under way
  ALL_WORDS
};

static GLECMA_Value all_word(const GLECMA_KernelCall * call, GLECMA_Handle state, uint32_t i) {
  uint32_t count = 0;
  return glecma_slots_value_words(word_of(call, state), &count)[i];
}

static uint32_t all_number(const GLECMA_KernelCall * call, GLECMA_Handle state, uint32_t i) {
  return (uint32_t)glecma_number_value(all_word(call, state, i));
}

static GLECMA_Result all_set(GLECMA_KernelCall * call, GLECMA_Handle state, uint32_t i, GLECMA_Value value) {
  return glecma_slots_set(call->agent, state, i, value);
}

static GLECMA_Result all_set_number(GLECMA_KernelCall * call, GLECMA_Handle state, uint32_t i, uint32_t value) {
  return all_set(call, state, i, glecma_number((double)value));
}

/* The state of a search for every match: nothing is searched yet. */
static GLECMA_KernelStatus all_begin(GLECMA_KernelCall * call, GLECMA_Handle * state) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Value record = record_of(call, operand(call, 0));
  if (glecma_value_is_undefined(record)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  uint32_t bits = (uint32_t)glecma_number_value(field(record, GLECMA_REGEXP_BITS));
  const bool split = (uint32_t)glecma_number_value(operand(call, 2)) == MATCH_ALL_SPLIT;
  bits = split ? bits & ~(uint32_t)GLECMA_REGEXP_STICKY : bits;
  GLECMA_Handle program, cursor, list = GLECMA_NO_HANDLE, realm = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_handle_new(agent, field(record, GLECMA_REGEXP_PROGRAM), &program, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  if (glecma_regexp_program_of(agent, word_of(call, program))->regex == NULL) {
    const GLECMA_KernelStatus status = compile_program(call, program);
    if (status != GLECMA_KSTATUS_DONE) {
      return status;
    }
  }
  r = glecma_slots_new(agent, ALL_WORDS, state, NULL);
  if (r == GLECMA_OK) {
    r = match_new(call, program, call->args[1], 0, bits, &cursor);
  }
  if (r == GLECMA_OK) {
    r = all_set(call, *state, ALL_CURSOR, word_of(call, cursor));
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_current(agent, &realm, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &proto, NULL, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_array_create(agent, 0, proto, &list, NULL);
  }
  if (r == GLECMA_OK) {
    r = all_set(call, *state, ALL_LIST, word_of(call, list));
  }
  for (uint32_t i = ALL_AT; r == GLECMA_OK && i <= ALL_COUNT; i++) {
    r = all_set_number(call, *state, i, 0);
  }
  if (r == GLECMA_OK) {
    r = all_set(call, *state, ALL_SEARCHING, GLECMA_FALSE);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* The value at place `index` of the list, which a step run again writes a second time. */
static GLECMA_Result list_put(GLECMA_KernelCall * call, GLECMA_Handle state, uint32_t index, GLECMA_Handle value) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Handle list, key;
  GLECMA_Result r = glecma_handle_new(agent, all_word(call, state, ALL_LIST), &list, NULL);
  if (r == GLECMA_OK) {
    r = glecma_key_from_uint64(agent, index, &key, NULL);
  }
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &o, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_op_create_data_property_or_throw(agent, list, key, value, &o, NULL);
  }
  return r == GLECMA_OK && o.completion != GLECMA_DONE ? GLECMA_ERR_INTERNAL : r;
}

/* The units `start` to `end` of the subject to place `index` of the list; `copied` counts them. */
static GLECMA_KernelStatus list_put_part(GLECMA_KernelCall * call, GLECMA_Handle state, uint32_t index, uint32_t start,
    uint32_t end) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Handle subject, part = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_handle_new(agent, call_subject(call), &subject, NULL);
  SubstringPoll polling = {call, false};
  GLECMA_WorkPoll poll = {substring_work, &polling, false};
  if (r == GLECMA_OK) {
    r = glecma_string_substring_polled(agent, subject, start, end, &part, &poll, NULL);
  }
  if (poll.aborted || polling.aborted) {
    return GLECMA_KSTATUS_UNWIND;
  }
  if (r == GLECMA_OK) {
    r = list_put(call, state, index, part);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* A new match cell with the spans of the cursor's last match. */
static GLECMA_Result match_copy(GLECMA_KernelCall * call, GLECMA_Handle state, GLECMA_Handle * out) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_RegexpMatch * cursor = glecma_regexp_match_of(agent, all_word(call, state, ALL_CURSOR));
  GLECMA_Handle program;
  GLECMA_Result r = glecma_handle_new(agent, cursor->program, &program, NULL);
  if (r == GLECMA_OK) {
    r = match_new(call, program, call->args[1], 0, glecma_regexp_match_of(agent, all_word(call, state, ALL_CURSOR))->bits, out);
  }
  if (r == GLECMA_OK) {
    cursor = glecma_regexp_match_of(agent, all_word(call, state, ALL_CURSOR));
    GLECMA_RegexpMatch * copy = glecma_regexp_match_of(agent, word_of(call, *out));
    memcpy(glecma_regexp_match_span(copy), glecma_regexp_match_span(cursor),
        2u * ((size_t)copy->groups + 1u) * sizeof(uint32_t));
  }
  return r;
}

/* The cursor's match is one the clauses ran: its spans are kept for the statics, in one cell that is written over. */
static GLECMA_Result keep_last(GLECMA_KernelCall * call, GLECMA_Handle state) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_RegexpMatch * last = glecma_regexp_match_of(agent, all_word(call, state, ALL_LAST));
  if (last != NULL) {
    const GLECMA_RegexpMatch * cursor = glecma_regexp_match_of(agent, all_word(call, state, ALL_CURSOR));
    memcpy(glecma_regexp_match_span(last), glecma_regexp_match_span(cursor),
        2u * ((size_t)last->groups + 1u) * sizeof(uint32_t));
    return GLECMA_OK;
  }
  GLECMA_Handle copy;
  const GLECMA_Result r = match_copy(call, state, &copy);
  return r == GLECMA_OK ? all_set(call, state, ALL_LAST, word_of(call, copy)) : r;
}

/* AdvanceStringIndex (clause 22.2.7.3). */
static uint32_t advanced(GLECMA_Value subject, uint32_t at, bool unicode) {
  if (unicode && at + 1u < glecma_string_value_length(subject) && (glecma_string_value_unit_at(subject, at) & 0xFC00u) == 0xD800u &&
      (glecma_string_value_unit_at(subject, at + 1u) & 0xFC00u) == 0xDC00u) {
    return at + 2u;
  }
  return at + 1u;
}

/* The groups of the cursor's program. */
static uint32_t groups_of(const GLECMA_KernelCall * call, GLECMA_Handle state) {
  return glecma_regexp_match_of(call->agent, all_word(call, state, ALL_CURSOR))->groups;
}

/* What a match found by the cursor adds to the list; `over` when nothing more is to be searched. */
static GLECMA_KernelStatus all_take(GLECMA_KernelCall * call, GLECMA_Handle state, bool * over) {
  GLECMA_Agent * agent = call->agent;
  const MatchAllMode mode = (MatchAllMode)(uint32_t)glecma_number_value(operand(call, 2));
  const uint32_t limit = (uint32_t)glecma_number_value(operand(call, 3));
  const uint32_t length = glecma_string_value_length(call_subject(call));
  const GLECMA_RegexpMatch * m = glecma_regexp_match_of(agent, all_word(call, state, ALL_CURSOR));
  const uint32_t start = glecma_regexp_match_span(m)[0], groups = m->groups;
  const uint32_t end = glecma_regexp_match_span(m)[1] < length ? glecma_regexp_match_span(m)[1] : length;
  const bool unicode = (m->bits & (GLECMA_REGEXP_UNICODE | GLECMA_REGEXP_UNICODE_SETS)) != 0;
  uint32_t count = all_number(call, state, ALL_COUNT), piece = all_number(call, state, ALL_PIECE), next = end;
  GLECMA_Result r = GLECMA_OK;
  if (mode == MATCH_ALL_SPLIT) {
    if (start >= length) {
      *over = true; // the clauses try no place at the end
      return GLECMA_KSTATUS_DONE;
    }
    r = keep_last(call, state);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    if (end == piece) {
      next = advanced(call_subject(call), start, unicode);
    } else {
      GLECMA_KernelStatus status = list_put_part(call, state, count, piece, start);
      count += status == GLECMA_KSTATUS_DONE ? 1u : 0u;
      for (uint32_t i = 1; status == GLECMA_KSTATUS_DONE && i <= groups && count < limit; i++, count++) {
        // A scope for each group: a pattern may have more groups than one scope holds handles.
        r = glecma_scope_open(agent, NULL);
        if (r != GLECMA_OK) {
          status = refused(call, r);
          break;
        }
          const uint32_t * span = glecma_regexp_match_span(glecma_regexp_match_of(agent, all_word(call, state, ALL_CURSOR)));
          if (span[2u * i] != UINT32_MAX) {
            status = list_put_part(call, state, count, span[2u * i], span[2u * i + 1u]);
          } else {
            GLECMA_Handle undefined;
            r = glecma_handle_new(agent, GLECMA_UNDEFINED, &undefined, NULL);
            if (r == GLECMA_OK) {
              r = list_put(call, state, count, undefined);
            }
            status = r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
          }
          if (status == GLECMA_KSTATUS_DONE && !glecma_kernel_work(call, 1u)) {
            status = GLECMA_KSTATUS_UNWIND;
          }
        (void)glecma_scope_close(agent);
      }
      if (status != GLECMA_KSTATUS_DONE) {
        return status;
      }
      *over = count >= limit;
      piece = end;
    }
  } else {
    if (mode == MATCH_ALL_STRINGS) {
      const GLECMA_KernelStatus status = list_put_part(call, state, count, start, end);
      if (status != GLECMA_KSTATUS_DONE) {
        return status;
      }
      r = keep_last(call, state);
    } else {
      GLECMA_Handle copy;
      r = match_copy(call, state, &copy);
      if (r == GLECMA_OK) {
        r = list_put(call, state, count, copy);
      }
      if (r == GLECMA_OK) {
        r = all_set(call, state, ALL_LAST, word_of(call, copy));
      }
    }
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    count++;
    next = start == end ? advanced(call_subject(call), end, unicode) : end;
  }
  // Everything this match gave is in the list: now, and only now, the search moves on.
  r = all_set_number(call, state, ALL_COUNT, count);
  if (r == GLECMA_OK) {
    r = all_set_number(call, state, ALL_PIECE, piece);
  }
  if (r == GLECMA_OK) {
    r = all_set_number(call, state, ALL_AT, next);
  }
  if (r == GLECMA_OK) {
    r = all_set(call, state, ALL_SEARCHING, GLECMA_FALSE);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* The answer: split's last piece, the statics, and the list or null. */
static GLECMA_KernelStatus all_end(GLECMA_KernelCall * call, GLECMA_Handle state) {
  GLECMA_Agent * agent = call->agent;
  const MatchAllMode mode = (MatchAllMode)(uint32_t)glecma_number_value(operand(call, 2));
  const uint32_t count = all_number(call, state, ALL_COUNT);
  if (mode == MATCH_ALL_SPLIT && count < (uint32_t)glecma_number_value(operand(call, 3))) {
    const GLECMA_KernelStatus status = list_put_part(call, state, count, all_number(call, state, ALL_PIECE),
        glecma_string_value_length(call_subject(call)));
    if (status != GLECMA_KSTATUS_DONE) {
      return status;
    }
  }
  if (glecma_regexp_match_of(agent, all_word(call, state, ALL_LAST)) != NULL) {
    GLECMA_Result r = GLECMA_OK;
    if (legacy_on(call, &r)) {
      r = glecma_realm_regexp_matched(agent, all_word(call, state, ALL_LAST));
    }
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
  }
  GLECMA_RegexpMatch * cursor = glecma_regexp_match_of(agent, all_word(call, state, ALL_CURSOR));
  if (cursor->run != NULL) {
    give_back(agent, cursor);
  }
  return done(call, mode == MATCH_ALL_STRINGS && count == 0 ? GLECMA_NULL : all_word(call, state, ALL_LIST));
}

/* Searches and takes matches until an interval of work is done, or none is left. */
static GLECMA_KernelStatus match_all_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  GLECMA_Agent * agent = call->agent;
  if (!glecma_value_is_string(operand(call, 1)) || !glecma_value_is_number(operand(call, 2)) ||
      !glecma_value_is_number(operand(call, 3))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle state = call->args[4];
  if (glecma_value_is_undefined(operand(call, 4))) {
    const GLECMA_KernelStatus status = all_begin(call, &state);
    if (status != GLECMA_KSTATUS_DONE) {
      return status;
    }
  }
  while (*spent < REGEXP_STEP) {
    GLECMA_Result r = glecma_scope_open(agent, NULL);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    bool over = false, searching = all_word(call, state, ALL_SEARCHING) == GLECMA_TRUE;
    GLECMA_KernelStatus status = GLECMA_KSTATUS_DONE;
    GLECMA_RegexpMatch * m = glecma_regexp_match_of(agent, all_word(call, state, ALL_CURSOR));
    if (!searching) {
      const uint32_t at = all_number(call, state, ALL_AT), length = glecma_string_value_length(call_subject(call));
      const bool split = (uint32_t)glecma_number_value(operand(call, 2)) == MATCH_ALL_SPLIT;
      over = at > length || (split && at >= length);
      if (!over) {
        m->begin = at;
        m->charged = 0;
        if (m->run != NULL && grx_run_start(m->run, at,
                (m->bits & GLECMA_REGEXP_STICKY) != 0 ? GRX_RUN_ANCHORED : GRX_RUN_NONE) != GRX_OK) {
          status = refused(call, GLECMA_ERR_INTERNAL);
        }
        if (status == GLECMA_KSTATUS_DONE) {
          r = all_set(call, state, ALL_SEARCHING, GLECMA_TRUE);
          status = r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
        }
      }
    }
    // A search that has no run is one that was refused, or that an image carried: it begins again where it began.
    m = glecma_regexp_match_of(agent, all_word(call, state, ALL_CURSOR));
    if (!over && status == GLECMA_KSTATUS_DONE && m->run == NULL) {
      status = start_run(call, m);
    }
    GRX_RunStatus found = GRX_RUN_MORE;
    if (!over && status == GLECMA_KSTATUS_DONE) {
      status = search_step(call, glecma_regexp_match_of(agent, all_word(call, state, ALL_CURSOR)), &found, spent);
    }
    if (!over && status == GLECMA_KSTATUS_DONE) {
      if (found == GRX_RUN_NO_MATCH) {
        over = true;
      } else if (found == GRX_RUN_MATCHED) {
        status = all_take(call, state, &over);
        *spent += 1u + groups_of(call, state);
      }
    }
    (void)glecma_scope_close(agent);
    if (status == GLECMA_KSTATUS_DONE && over) {
      return all_end(call, state);
    }
    if (status != GLECMA_KSTATUS_DONE) {
      return status;
    }
    if (found == GRX_RUN_MORE) {
      break;
    }
  }
  call->result = state;
  return GLECMA_KSTATUS_MORE;
}

/* regexp_match_all(object, subject, mode, limit, progress): every match of a pristine RegExp object, from the start. */
GLECMA_KernelStatus glecma_kernel_regexp_match_all(GLECMA_KernelCall * call) {
  if (call->argc != 5) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return incremental(call, match_all_increment);
}

/* ---- EncodeForRegExpEscape (clauses 22.2.5.1 and 22.2.5.1.1) --------------------------------------------------------- */

/* The most units one unit of the string becomes: a backslash, `u` and four digits. */
#define ESCAPED_UNIT_MAX 6u

/* WhiteSpace and LineTerminator but the five that are ControlEscape (clauses 12.2 and 12.3). */
static bool is_space_to_escape(uint32_t c) {
  return c == 0x0020u || c == 0x00A0u || c == 0x1680u || (c >= 0x2000u && c <= 0x200Au) || c == 0x2028u || c == 0x2029u ||
      c == 0x202Fu || c == 0x205Fu || c == 0x3000u || c == 0xFEFFu;
}

/* `\` and `lead`, then `digits` lower-case hexadecimal digits of `c`; the units written. */
static uint32_t hex_escape(uint16_t * out, char lead, uint32_t c, uint32_t digits) {
  out[0] = '\\';
  out[1] = (uint16_t)lead;
  for (uint32_t i = 0; i < digits; i++) {
    out[2u + i] = (uint16_t)"0123456789abcdef"[(c >> (4u * (digits - 1u - i))) & 0xFu];
  }
  return 2u + digits;
}

/* The escape of the code point `c`, which was `width` code units, the first of the string when `first`. */
static uint32_t encode_for_escape(uint16_t out[ESCAPED_UNIT_MAX], uint32_t c, bool first) {
  if (first && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
    return hex_escape(out, 'x', c, 2);
  }
  const bool ascii = c != 0 && c < 0x80u;
  if (ascii && strchr("^$\\.*+?()[]{}|/", (int)c) != NULL) {
    out[0] = '\\';
    out[1] = (uint16_t)c;
    return 2;
  }
  if (c >= 0x09u && c <= 0x0Du) {
    out[0] = '\\';
    out[1] = (uint16_t)"tnvfr"[c - 0x09u];
    return 2;
  }
  if ((ascii && strchr(",-=<>#&!%:;@~'`\"", (int)c) != NULL) || is_space_to_escape(c) || (c >= 0xD800u && c <= 0xDFFFu)) {
    return c <= 0xFFu ? hex_escape(out, 'x', c, 2) : hex_escape(out, 'u', c, 4);
  }
  if (c > 0xFFFFu) {
    out[0] = (uint16_t)(0xD800u + ((c - 0x10000u) >> 10u));
    out[1] = (uint16_t)(0xDC00u + ((c - 0x10000u) & 0x3FFu));
    return 2;
  }
  out[0] = (uint16_t)c;
  return 1;
}

/* The whole string escaped, to `out` when it is not NULL, reporting each interval: its length in `n`, or false when the poll
 * unwinds. The string is read again after each report, which may move it. */
static bool escape_string(GLECMA_KernelCall * call, uint16_t * out, uint64_t * n) {
  const uint32_t length = glecma_string_value_length(operand(call, 0));
  uint32_t at = 0;
  *n = 0;
  while (at < length) {
    const GLECMA_Value s = operand(call, 0);
    const uint32_t from = at;
    const uint32_t end = length - at > GLECMA_KERNEL_POLL_INTERVAL ? at + GLECMA_KERNEL_POLL_INTERVAL : length;
    while (at < end) {
      const bool first = at == 0;
      uint32_t c = glecma_string_value_unit_at(s, at++);
      if (c >= 0xD800u && c <= 0xDBFFu && at < length) {
        const uint32_t trail = glecma_string_value_unit_at(s, at);
        if (trail >= 0xDC00u && trail <= 0xDFFFu) {
          c = 0x10000u + ((c - 0xD800u) << 10u) + (trail - 0xDC00u);
          at++;
        }
      }
      uint16_t piece[ESCAPED_UNIT_MAX];
      const uint32_t written = encode_for_escape(piece, c, first);
      if (out != NULL) {
        memcpy(out + *n, piece, written * sizeof(uint16_t));
      }
      *n += written;
    }
    if (!glecma_kernel_work(call, at - from)) {
      return false;
    }
  }
  return true;
}

/* regexp_escape(string): `RegExp.escape` (clause 22.2.5.1). */
GLECMA_KernelStatus glecma_kernel_regexp_escape(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  if (call->argc != 1 || !glecma_value_is_string(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  uint64_t n = 0;
  if (!escape_string(call, NULL, &n)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  if (n > agent->options[GLECMA_OPTION_STRING_UNITS] || n > UINT32_MAX) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_STRING_LENGTH, NULL);
  }
  if (n == 0) {
    return done(call, operand(call, 0));
  }
  const uint64_t refusals = grcore_context_memory_refusals(agent->context);
  uint16_t * units = gcu_allocator_malloc(agent->allocator, (size_t)n * sizeof(uint16_t));
  if (units == NULL) {
    return refused(call, glecma_agent_alloc_failed(agent->context, refusals, NULL));
  }
  GLECMA_KernelStatus status = GLECMA_KSTATUS_UNWIND;
  if (escape_string(call, units, &n)) {
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    const GLECMA_Result r = glecma_string_from_utf16(agent, units, (size_t)n, &call->result, &f);
    status = r == GLECMA_OK ? GLECMA_KSTATUS_DONE
        : glecma_kernel_cap(r, &f) ? glecma_kernel_throw(call, GLECMA_ERROR_CODE_STRING_LENGTH, NULL) : refused(call, r);
  }
  gcu_allocator_free(agent->allocator, units);
  return status;
}

/* ---- The literal's program ------------------------------------------------------------------------------------------ */

/* regexp_literal_keep(record, slot, program): keeps the program a literal of the unit record made, for its next evaluation. */
GLECMA_KernelStatus glecma_kernel_regexp_literal_keep(GLECMA_KernelCall * call) {
  if (call->argc != 3 || !glecma_value_is_number(operand(call, 1)) ||
      glecma_regexp_program_of(call->agent, operand(call, 2)) == NULL) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_Result r = glecma_unit_record_keep_program(call->agent, call->args[0],
      (uint32_t)glecma_number_value(operand(call, 1)), call->args[2], NULL);
  return r == GLECMA_OK ? done(call, operand(call, 2)) : refused(call, r);
}
