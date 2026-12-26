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
 * A RegExp over a pattern, flags and subject the input gives: compiled at run time, then asked for what `exec`,
 * `replace`, `split`, `match`, `matchAll` and `search` answer. The script runs twice, in one piece and paused by fuel
 * again and again, each in a world of its own with a memory budget, and two runs that finish answer the same.
 */

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "agent/agent.h"
#include "compile/compile.h"
#include "fuzz_common.h"
#include "interp/interp.h"
#include "realm/realm.h"
#include "string/str.h"
#include "unit/records.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/run.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/options.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PATTERN_MOST 96u
#define SUBJECT_MOST 96u
#define ANSWER_MOST 4096u

/* A byte of the input as a code unit: the low half is itself, the rest is mostly the characters a pattern is made of. */
static unsigned unit_of(uint8_t byte) {
  static const char marks[] = "()[]{}|*+?^$\\.-,:=!<>/dDwWsSbBkpPuqv0123456789anLN&~";
  static const unsigned odd[] = {0x17F, 0x212A, 0xE9, 0x3A9, 0x2028, 0xD800, 0xD83D, 0xDE00, 0xDFFF, 0xFFFF, 0, 0x100};
  if (byte < 0x80) {
    return byte;
  }
  if (byte < 0xF0) {
    return (unsigned)marks[(byte - 0x80u) % (sizeof(marks) - 1u)];
  }
  return odd[(byte - 0xF0u) % (sizeof(odd) / sizeof(odd[0]))];
}

static size_t quoted(char * out, const uint8_t * data, size_t n) {
  size_t at = 0;
  out[at++] = '\'';
  for (size_t i = 0; i < n; i++) {
    at += (size_t)snprintf(out + at, 8, "\\u%04x", unit_of(data[i]));
  }
  out[at++] = '\'';
  out[at] = 0;
  return at;
}

/* The script of one input: its completion value is what every method answered, or the name of what was thrown. */
static size_t program(char * out, size_t size, const uint8_t * data, size_t pattern, size_t subject) {
  static const char letters[] = "dgimsyuv";
  char flags[10];
  size_t f = 0;
  for (size_t i = 0; i < 8; i++) {
    if ((data[0] >> i) & 1u) {
      flags[f++] = letters[i];
    }
  }
  flags[f] = 0;
  char p[PATTERN_MOST * 6u + 3u], s[SUBJECT_MOST * 6u + 3u];
  (void)quoted(p, data + 3, pattern);
  (void)quoted(s, data + 3 + pattern, subject);
  return (size_t)snprintf(out, size,
      "var o; try { var r = new RegExp(%s, '%s'), s = %s; r.lastIndex = %u; var m = r.exec(s); "
      "o = [m === null ? m : [m.index, m.join(), m.indices && m.indices.join(), m.groups && Object.keys(m.groups).join()], "
      "r.lastIndex, r.test(s), s.replace(r, '<$1$&$<a>>'), s.split(r, %u).join(), String(s.match(r)), s.search(r), "
      "Array.from(s.matchAll(new RegExp(r, r.flags.indexOf('g') < 0 ? r.flags + 'g' : r.flags)), String).join(), "
      "RegExp.lastMatch, RegExp.escape(s)].join(';') } catch (e) { o = e.name } o",
      p, flags, s, (unsigned)(data[1] % 100u), (unsigned)(data[1] >> 4));
}

/* Runs the script, refuelled `slice` at a time when it is not 0. Answers whether it finished, with its value. */
static bool run_once(const char * text, size_t length, size_t memory, uint64_t slice, uint16_t * answer, uint32_t * units) {
  GRCORE_Group * group = NULL;
  GRCORE_Context * ctx = NULL;
  GRHEAP_Heap * heap = NULL;
  GRCORE_Options * options = NULL;
  GRHEAP_Options * hoptions = NULL;
  check(grcore_group_create(NULL, NULL, &group) == GRCORE_OK);
  check(grcore_options_create(NULL, &options) == GRCORE_OK);
  check(grcore_options_set_memory_bytes(options, memory) == GRCORE_OK);
  check(grcore_context_create(group, options, &ctx) == GRCORE_OK);
  grcore_options_destroy(options);
  check(grheap_options_create(NULL, &hoptions) == GRHEAP_OK);
  check(grheap_options_set_mode(hoptions, GRHEAP_MODE_COLLECTED) == GRHEAP_OK);
  grheap_options_set_verify(hoptions, GRHEAP_VERIFY_ABORT);
  check(grheap_heap_create(ctx, hoptions, &heap) == GRHEAP_OK);
  grheap_options_destroy(hoptions);
  GLECMA_Agent * agent = NULL;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  check(glecma_agent_attach(ctx, &failure, &agent) == GLECMA_OK);
  check(glecma_scope_open(agent, NULL) == GLECMA_OK);
  GLECMA_Handle realm = GLECMA_NO_HANDLE, record = GLECMA_NO_HANDLE;
  check(glecma_realm_create(agent, GLECMA_REALM_HOST_HELD, NULL, &realm, NULL) == GLECMA_OK);
  check(glecma_realm_set_current(agent, realm, NULL) == GLECMA_OK);

  GLECMA_Source * source = NULL;
  GLECMA_Tree * tree = NULL;
  GLECMA_Unit * unit = NULL;
  GLECMA_ParseOptions parse = GLECMA_PARSE_OPTIONS_INIT;
  check(glecma_source_create_utf8(text, length, NULL, NULL, NULL, &source) == GLECMA_OK);
  check(glecma_parse(source, &parse, NULL, NULL, &tree) == GLECMA_OK);
  check(glecma_compile(tree, NULL, NULL, NULL, NULL, &unit) == GLECMA_OK);
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  check(glecma_unit_record_bind(agent, realm, unit->identity, unit->ordinal, &record, NULL) == GLECMA_OK);
  check(glecma_unit_record_install(agent, record, unit, NULL) == GLECMA_OK);
  check(glecma_run_prepare_script(agent, record, GLECMA_NO_HANDLE, NULL) == GLECMA_OK);

  uint64_t fuel = slice;
  if (slice != 0) {
    check(grcore_context_set_fuel(ctx, fuel) == GRCORE_OK);
  }
  uint64_t scope = 0;
  check(grcore_context_fuel_scope_open(ctx, 4000000u, GRCORE_SCOPE_POLICY_UNWIND, &scope) == GRCORE_OK);
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  GRCORE_Result result = grcore_run(ctx, glecma_agent_entry, agent, &outcome);
  for (int n = 0; result == GRCORE_OK && outcome == GRCORE_OUTCOME_PAUSED && slice != 0 && n < 100000; n++) {
    fuel = grcore_context_fuel_used(ctx) + slice;
    check(grcore_context_set_fuel(ctx, fuel) == GRCORE_OK);
    result = grcore_resume(ctx, &outcome);
  }
  check(result == GRCORE_OK || result == GRCORE_ERR_LIMIT);
  check(glecma_interp_reason(agent) != GLECMA_REASON_INTERNAL);
  const GLECMA_Value value = glecma_agent_root(agent, GLECMA_ROOT_RUN_RESULT);
  const bool finished = result == GRCORE_OK && outcome == GRCORE_OUTCOME_FINISHED && glecma_value_is_string(value);
  *units = 0;
  if (finished) {
    const uint32_t n = glecma_string_value_length(value);
    for (uint32_t i = 0; i < n && i < ANSWER_MOST; i++) {
      answer[(*units)++] = glecma_string_value_unit_at(value, i);
    }
  }
  (void)grcore_context_fuel_scope_close(ctx, scope);
  check(grcore_context_destroy(ctx) == GRCORE_OK);
  check(grcore_group_destroy(group) == GRCORE_OK);
  glecma_unit_release(unit);
  return finished;
}

static void run(const uint8_t * data, size_t size) {
  if (size < 4u) {
    return;
  }
  size_t pattern = data[2] % (PATTERN_MOST + 1u);
  pattern = pattern > size - 3u ? size - 3u : pattern;
  size_t subject = size - 3u - pattern;
  subject = subject > SUBJECT_MOST ? SUBJECT_MOST : subject;
  char text[4096];
  const size_t length = program(text, sizeof text, data, pattern, subject);
  check(length < sizeof text);
  const size_t memory = (data[1] & 1u) != 0 ? 4u << 20 : 32u << 20;
  static uint16_t whole[ANSWER_MOST], sliced[ANSWER_MOST];
  uint32_t a = 0, b = 0;
  const bool first = run_once(text, length, memory, 0, whole, &a);
  const bool second = run_once(text, length, 32u << 20, 500u + data[2], sliced, &b);
  if (first && second) {
    check(a == b && memcmp(whole, sliced, a * sizeof(uint16_t)) == 0);
  }
}

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  run(data, size);
  return 0;
}
