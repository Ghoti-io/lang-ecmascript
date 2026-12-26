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
 * glecma-perf-run: runs one script of the speed gate (bench/perf/) in a fresh agent and realm and says what it cost.
 *
 *   glecma-perf-run --n N [--slow-paths] [--time] file.js
 *
 * The script reads the global `N`, the number of operations it is to do, and prints a checksum with `print`, so that
 * the work cannot be left out. After the script's lines comes one line:
 *
 *   PERF instructions=.. delegates=.. allocations=.. stores=..
 *
 * the bytecodes executed, the calls into the built-in dialect, and the heap's allocations and barrier stores between
 * the start and the end of the run. They are exact, and the same on every run. `--time` adds `ms=..`, the wall time of
 * the run, which nothing gates. The parse and the compile of the script are outside the run (a function still compiles
 * on its first call, inside it). The host's hash seed is fixed, so that the order of nothing depends on chance.
 *
 * It reaches the engine through internal headers, as a test does, and links the static library.
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "agent/agent.h"
#include "compile/compile.h"
#include "heap/heap.h"
#include "interp/interp.h"
#include "key/key.h"
#include "object/function.h"
#include "object/methods.h"
#include "object/object.h"
#include "realm/realm.h"
#include "string/str.h"
#include "unit/records.h"
#include "unit/unit.h"

#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/options.h>
#include <ghoti.io/runtime-core/b/run.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/options.h>

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DIE(what) \
  do { \
    fprintf(stderr, "perf-run: %s\n", what); \
    exit(2); \
  } while (0)

static double now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static GLECMA_Result native_print(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_slots_get(agent, arguments, 0, &v) == GLECMA_OK) {
    if (glecma_value_is_string(v)) {
      for (uint32_t i = 0; i < glecma_string_value_length(v); i++) {
        uint16_t u = glecma_string_value_unit_at(v, i);
        putchar(u >= 32 && u < 127 ? (char)u : '?');
      }
    } else if (glecma_value_is_number(v)) {
      printf("%.17g", glecma_number_value(v));
    } else {
      printf("(value)");
    }
  }
  putchar('\n');
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

static const GLECMA_Native print_entry = {sizeof(GLECMA_Native), 1, "print", native_print};

/* Defines `name` on the global object as a writable, configurable data property. */
static void define_global(GLECMA_Agent * agent, GLECMA_Handle global, const char * name, GLECMA_Handle value) {
  GLECMA_Handle key;
  if (glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &key, NULL) != GLECMA_OK) {
    DIE("key");
  }
  GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
  d.fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_CONFIGURABLE;
  d.writable = true;
  d.configurable = true;
  d.value = value;
  bool ok = false;
  if (glecma_object_define_own_property(agent, global, key, &d, &ok, NULL) != GLECMA_OK || !ok) {
    DIE("define");
  }
}

int main(int argc, char ** argv) {
  double n = 0;
  bool slow = false, timed = false;
  const char * path = NULL;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--n") && i + 1 < argc) {
      n = (double)strtoull(argv[++i], NULL, 10);
    } else if (!strcmp(argv[i], "--slow-paths")) {
      slow = true;
    } else if (!strcmp(argv[i], "--time")) {
      timed = true;
    } else {
      path = argv[i];
    }
  }
  if (path == NULL || n <= 0) {
    DIE("usage: glecma-perf-run --n N [--slow-paths] [--time] file.js");
  }
  FILE * f = fopen(path, "rb");
  if (f == NULL) {
    DIE("cannot open the script");
  }
  static char text[1 << 16];
  size_t length = fread(text, 1, sizeof(text), f);
  fclose(f);

  GLECMA_Source * source = NULL;
  GLECMA_Tree * tree = NULL;
  GLECMA_ParseOptions po = GLECMA_PARSE_OPTIONS_INIT;
  if (glecma_source_create_utf8(text, length, NULL, NULL, NULL, &source) != GLECMA_OK ||
      glecma_parse(source, &po, NULL, NULL, &tree) != GLECMA_OK) {
    DIE("parse");
  }

  GRCORE_Group * group;
  GRCORE_Context * context;
  GRCORE_Options * options;
  GRHEAP_Heap * heap;
  GRHEAP_Options * heap_options;
  GLECMA_Agent * agent;
  if (grcore_group_create(NULL, NULL, &group) != GRCORE_OK || grcore_options_create(NULL, &options) != GRCORE_OK) {
    DIE("group");
  }
  (void)grcore_options_set_fuel(options, UINT64_C(1) << 60);
  (void)grcore_options_set_memory_bytes(options, UINT64_C(1) << 31);
  if (glecma_options_set_hash_seed(options, UINT64_C(0x9e3779b97f4a7c15)) != GLECMA_OK) {
    DIE("seed");
  }
  if (grcore_context_create(group, options, &context) != GRCORE_OK) {
    DIE("context");
  }
  grcore_options_destroy(options);
  if (grheap_options_create(NULL, &heap_options) != GRHEAP_OK ||
      grheap_heap_create(context, heap_options, &heap) != GRHEAP_OK) {
    DIE("heap");
  }
  grheap_options_destroy(heap_options);
  if (glecma_agent_attach(context, NULL, &agent) != GLECMA_OK || glecma_scope_open(agent, NULL) != GLECMA_OK) {
    DIE("agent");
  }
  glecma_agent_set_slow_paths_only(agent, slow);

  GLECMA_Handle realm, global, record, print, function_prototype;
  GLECMA_Unit * unit = NULL;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  if (glecma_realm_create(agent, GLECMA_REALM_HOST_HELD, NULL, &realm, NULL) != GLECMA_OK ||
      glecma_realm_set_current(agent, realm, NULL) != GLECMA_OK ||
      glecma_realm_global_object(agent, realm, &global, NULL) != GLECMA_OK ||
      glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &function_prototype, NULL, NULL) !=
          GLECMA_OK ||
      glecma_native_function_new(agent, &print_entry, function_prototype, &print, NULL) != GLECMA_OK) {
    DIE("realm");
  }
  GLECMA_Handle operations;
  if (glecma_handle_new(agent, glecma_number(n), &operations, NULL) != GLECMA_OK) {
    DIE("handle");
  }
  define_global(agent, global, "print", print);
  define_global(agent, global, "N", operations);
  if (glecma_compile_mode(tree, GLECMA_COMPILE_LAZY, NULL, NULL, NULL, &failure, &unit) != GLECMA_OK) {
    DIE("compile");
  }
  if (glecma_unit_record_bind(agent, realm, unit->identity, unit->ordinal, &record, NULL) != GLECMA_OK ||
      glecma_unit_record_install(agent, record, unit, NULL) != GLECMA_OK ||
      glecma_interp_setup(agent, NULL) != GLECMA_OK ||
      glecma_run_prepare_script(agent, record, global, NULL) != GLECMA_OK) {
    DIE("prepare");
  }

  GRHEAP_Stats before, after;
  grheap_stats(heap, &before);
  GRCORE_Outcome outcome;
  const double start = now_ms();
  GRCORE_Result result = grcore_run(context, glecma_agent_entry, agent, &outcome);
  while (result == GRCORE_OK && outcome == GRCORE_OUTCOME_PAUSED) {
    result = grcore_resume(context, &outcome);
  }
  const double ms = now_ms() - start;
  if (result != GRCORE_OK) {
    const char * what = glecma_interp_unsupported_what(agent);
    fprintf(stderr, "perf-run: the run ended %d reason %d %s\n", (int)result, (int)glecma_interp_reason(agent),
        what != NULL ? what : "");
    return 1;
  }
  const GLECMA_InterpStats interp = glecma_interp_stats(agent);
  grheap_stats(heap, &after);
  printf("PERF instructions=%" PRIu64 " delegates=%" PRIu64 " allocations=%" PRIu64 " stores=%" PRIu64,
      interp.instructions, interp.delegates, (uint64_t)(after.allocations - before.allocations),
      (uint64_t)(after.stores - before.stores));
  if (timed) {
    printf(" ms=%.3f", ms);
  }
  putchar('\n');

  glecma_unit_release(unit);
  glecma_scope_close(agent);
  (void)grcore_context_destroy(context);
  (void)grcore_group_destroy(group);
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  return 0;
}
