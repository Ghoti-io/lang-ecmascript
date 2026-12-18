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
 * What the interpreter costs, measured: instructions a second of a counted
 * loop, and the price of stopping that loop at a poll and starting it again
 * (a paused-and-resumed loop). With the realm and shape measurements it is the
 * permanent interpreter benchmark set (documentation/benchmarks.md).
 *
 *   interp           a million iterations (five million instructions), then the
 *                    same loop paused at every 1,000th, 100th and 10th poll
 *   interp --smoke   1,000 iterations, once
 *   interp --plain-once   the plain loop once, for a profiler
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "agent/agent.h"
#include "compile/compile.h"
#include "interp/interp.h"
#include "realm/realm.h"
#include "unit/records.h"
#include "unit/unit.h"

#include <ghoti.io/runtime-core/a/stack.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <stdlib.h>

static bool smoke = false;
static bool plain_once = false; /* for a profiler: the plain loop, once, no calibration */
static bool double_loop = false; /* the loop's sum accumulates 0.5, a double, instead of the counter */
static double plain_total_ns = 0.0; /* the best unpaused run, for the paused ones to be read against */

static int repeats(void) {
  return smoke || plain_once ? 1 : MEASURE_REPEATS;
}

static int64_t feedback(GLECMA_Unit * u, GLECMA_SiteKind kind) {
  if (glecma_unit_add_feedback(u, kind) != GLECMA_OK) {
    measure_setup_failed("a feedback slot");
  }
  return (int64_t)u->feedback_count - 1;
}

static void emit(GLECMA_Unit * u, uint32_t op, int64_t a, int64_t b, int64_t c, int64_t d) {
  int64_t operands[GLECMA_OPERANDS_MAX] = {a, b, c, d};
  if (glecma_unit_emit(u, op, operands, 4) != GLECMA_OK) {
    measure_setup_failed("an instruction");
  }
}

/* The loop: i = 0; sum = 0; while (i < n) { sum += i; i++; } return sum. Built
 * twice, the first time to learn the offsets the jumps need (every
 * instruction is emitted at one width, so they do not move). */
static GLECMA_Unit * build_loop(int64_t n, uint32_t head, uint32_t done, uint32_t * out_head, uint32_t * out_done) {
  GLECMA_Unit * u = NULL;
  if (glecma_unit_new(NULL, &u, NULL) != GLECMA_OK || glecma_unit_set_slots(u, 8) != GLECMA_OK) {
    measure_setup_failed("a unit");
  }
  u->kind = GLECMA_UNITKIND_SCRIPT;
  u->flags = GLECMA_UNIT_STRICT;
  u->source_end = 1000;
  for (int i = 0; i < (int)GLECMA_IDENTITY_SIZE; i++) {
    u->identity[i] = (uint8_t)(i + 1);
  }
  *glecma_unit_add_poll(u) = u->code_size;
  emit(u, GLECMA_OP_Entry, 0, 0, 0, 0);
  emit(u, GLECMA_OP_LoadInt, 0, 0, 0, 0);
  emit(u, GLECMA_OP_LoadInt, 1, 0, 0, 0);
  if (double_loop) {
    emit(u, GLECMA_OP_LoadInt, 3, 1, 0, 0);
    emit(u, GLECMA_OP_LoadInt, 4, 2, 0, 0);
    emit(u, GLECMA_OP_Div, 3, 3, 4, feedback(u, GLECMA_SITE_ARITHMETIC));
  }
  *out_head = u->code_size;
  emit(u, GLECMA_OP_LessThanImm, 2, 0, n, feedback(u, GLECMA_SITE_COMPARISON));
  uint32_t at = u->code_size;
  emit(u, GLECMA_OP_JumpIfFalse, 2, feedback(u, GLECMA_SITE_BRANCH), (int64_t)done - (int64_t)at, 0);
  emit(u, GLECMA_OP_Add, 1, 1, double_loop ? 3 : 0, feedback(u, GLECMA_SITE_ARITHMETIC));
  emit(u, GLECMA_OP_AddImm, 0, 0, 1, feedback(u, GLECMA_SITE_ARITHMETIC));
  at = u->code_size;
  *glecma_unit_add_poll(u) = at;
  emit(u, GLECMA_OP_JumpLoop, (int64_t)head - (int64_t)at, 0, 0, 0);
  *out_done = u->code_size;
  emit(u, GLECMA_OP_Return, 1, 0, 0, 0);
  GLECMA_Position * p = glecma_unit_add_position(u);
  p->offset = 0;
  p->line = 1;
  p->column = 0;
  p->kind = GLECMA_LOCATION_NONE;
  p->source_offset = 0;
  return u;
}

static GLECMA_Unit * sealed_loop(int64_t n) {
  uint32_t head = 0, done = 0, h2, d2;
  GLECMA_Unit * probe = build_loop(n, 0, 0, &head, &done);
  glecma_unit_release(probe);
  GLECMA_Unit * u = build_loop(n, head, done, &h2, &d2);
  GLECMA_VerifyError error;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_SealOptions options = {GLECMA_ORIGIN_COMPILER, NULL, &error};
  if (h2 != head || d2 != done || glecma_unit_seal(u, &options, &f) != GLECMA_OK) {
    measure_setup_failed("sealing the loop");
  }
  return u;
}

/* A key that votes to pause at every `every`th poll it is asked at; its request
 * stays pending, so every poll asks it. */
typedef struct {
  uint64_t every, seen;
} Pacer;

static void pacer_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  (void)context;
  Pacer * p = value;
  if (p->every != 0 && ++p->seen % p->every == 0) {
    (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
  }
}

static const GRCORE_Key pacer_key = GRCORE_KEY_INIT("interp bench pacer", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE,
    NULL, pacer_poll, NULL, NULL, NULL, NULL);

typedef struct {
  double ns;
  uint64_t instructions;
  uint64_t pauses;
  double result;
} Timing;

static Timing run_once(int64_t n, uint64_t every) {
  MeasureWorld w;
  GLECMA_Agent * agent = NULL;
  measure_world_open(&w, UINT64_C(1) << 40);
  if (glecma_agent_attach(w.ctx, NULL, &agent) != GLECMA_OK || glecma_scope_open(agent, NULL) != GLECMA_OK) {
    measure_setup_failed("an agent");
  }
  GLECMA_Handle realm, record;
  GLECMA_Unit * u = sealed_loop(n);
  if (glecma_realm_create(agent, GLECMA_REALM_HOST_HELD, NULL, &realm, NULL) != GLECMA_OK ||
      glecma_unit_record_bind(agent, realm, u->identity, u->ordinal, &record, NULL) != GLECMA_OK ||
      glecma_unit_record_install(agent, record, u, NULL) != GLECMA_OK ||
      glecma_interp_setup(agent, NULL) != GLECMA_OK) {
    measure_setup_failed("a record");
  }
  Pacer pacer = {every, 0};
  if (every != 0) {
    GRCORE_RequestKind kind;
    GRCORE_Port * port = NULL;
    if (grcore_context_request_kind(w.ctx, &pacer_key, &kind) != GRCORE_OK ||
        grcore_context_port(w.ctx, &port) != GRCORE_OK ||
        grcore_context_register(w.ctx, &pacer_key, &pacer) != GRCORE_OK || grcore_port_post(port, kind) != GRCORE_OK) {
      measure_setup_failed("a pacer");
    }
    grcore_port_release(port);
  }
  Timing t = {0.0, 0, 0, 0.0};
  GRCORE_Outcome outcome;
  double start = measure_now_ns();
  if (glecma_run_prepare_script(agent, record, GLECMA_NO_HANDLE, NULL) != GLECMA_OK ||
      grcore_run(w.ctx, glecma_agent_entry, agent, &outcome) != GRCORE_OK) {
    measure_setup_failed("a run");
  }
  while (outcome == GRCORE_OUTCOME_PAUSED) {
    t.pauses++;
    if (grcore_resume(w.ctx, &outcome) != GRCORE_OK) {
      measure_setup_failed("a resume");
    }
  }
  t.ns = measure_now_ns() - start;
  t.instructions = glecma_interp_stats(agent).instructions;
  t.result = glecma_number_value(glecma_agent_root(agent, GLECMA_ROOT_RUN_RESULT));
  glecma_unit_release(u);
  glecma_scope_close(agent);
  measure_world_close(&w);
  return t;
}

static void measure_loop(int64_t n, uint64_t every) {
  double ns[MEASURE_REPEATS];
  Timing t = {0.0, 0, 0, 0.0};
  for (int r = 0; r < repeats(); r++) {
    t = run_once(n, every);
    ns[r] = t.ns;
    if (t.result != (double_loop ? (double)n * 0.5 : (double)n * (double)(n - 1) / 2.0)) {
      measure_setup_failed("the loop's sum");
    }
  }
  MeasureFigure f = measure_figure(ns, repeats(), (double)t.instructions);
  double total = f.best * (double)t.instructions;
  if (every == 0) {
    plain_total_ns = total;
    printf("interp %sloop n=%-8lld %llu instructions, no pauses: %.2f ns an instruction (median %.2f, spread %.1f%%)\n",
        double_loop ? "double " : "", (long long)n, (unsigned long long)t.instructions, f.best, f.median, f.spread);
  } else {
    printf("interp loop n=%-8lld pause at every %-4llu polls: %llu pauses, %.2f ns an instruction (median %.2f, "
           "spread %.1f%%), %.0f ns a poll over the plain run (the pending request makes every poll ask the key; a pause itself "
           "is the rest)\n",
        (long long)n, (unsigned long long)every, (unsigned long long)t.pauses, f.best, f.median, f.spread,
        (total - plain_total_ns) / (double)(n + 1));
  }
}

/* The price of a function's first call: the compile that makes its unit from its uncompiled constant, per function,
 * against the same function compiled with its script (eager). A script of 256 small functions; the lazy script compile
 * (which leaves each one uncompiled) and the eager one are timed whole, then every function compiled from its constant. */
static void measure_first_call(void) {
  enum { FUNCTIONS = 256 };
  size_t cap = (size_t)FUNCTIONS * 160u;
  char * text = (char *)malloc(cap);
  if (text == NULL) {
    measure_setup_failed("the first-call script");
  }
  size_t used = 0;
  for (int i = 0; i < FUNCTIONS; i++) {
    used += (size_t)snprintf(text + used, cap - used,
        "function f%d(a, b) { var x = a + b; if (x > %d) { return x * 2; } return function() { return x - %d; }; }\n", i,
        i, i);
  }
  GLECMA_Source * source = NULL;
  GLECMA_Tree * tree = NULL;
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  if (glecma_source_create_utf8(text, used, NULL, NULL, NULL, &source) != GLECMA_OK ||
      glecma_parse(source, &options, NULL, NULL, &tree) != GLECMA_OK) {
    measure_setup_failed("the first-call script's parse");
  }
  double lazy_ns[MEASURE_REPEATS], eager_ns[MEASURE_REPEATS], call_ns[MEASURE_REPEATS];
  for (int r = 0; r < repeats(); r++) {
    GLECMA_Unit *lazy = NULL, *eager = NULL;
    double t0 = measure_now_ns();
    if (glecma_compile_mode(tree, GLECMA_COMPILE_LAZY, NULL, NULL, NULL, NULL, &lazy) != GLECMA_OK) {
      measure_setup_failed("the lazy compile");
    }
    double t1 = measure_now_ns();
    if (glecma_compile_mode(tree, GLECMA_COMPILE_EAGER, NULL, NULL, NULL, NULL, &eager) != GLECMA_OK) {
      measure_setup_failed("the eager compile");
    }
    double t2 = measure_now_ns();
    uint32_t compiled = 0;
    for (uint32_t k = 0; k < lazy->constant_count; k++) {
      if (lazy->constants[k].type != GLECMA_CONSTANT_UNCOMPILED) {
        continue;
      }
      GLECMA_Unit * made = NULL;
      if (glecma_compile_function(lazy, &lazy->constants[k].u.uncompiled, NULL, NULL, NULL, &made) != GLECMA_OK) {
        measure_setup_failed("a function's compile");
      }
      glecma_unit_release(made);
      compiled++;
    }
    double t3 = measure_now_ns();
    if (compiled != FUNCTIONS) {
      measure_setup_failed("the count of functions");
    }
    lazy_ns[r] = t1 - t0;
    eager_ns[r] = t2 - t1;
    call_ns[r] = t3 - t2;
    glecma_unit_release(lazy);
    glecma_unit_release(eager);
  }
  MeasureFigure fl = measure_figure(lazy_ns, repeats(), (double)FUNCTIONS);
  MeasureFigure fe = measure_figure(eager_ns, repeats(), (double)FUNCTIONS);
  MeasureFigure fc = measure_figure(call_ns, repeats(), (double)FUNCTIONS);
  printf("compile lazy script (256 functions left uncompiled): %.0f ns a function (median %.0f, spread %.1f%%)\n", fl.best,
      fl.median, fl.spread);
  printf("compile eager script (256 functions and their inner ones): %.0f ns a function (median %.0f, spread %.1f%%)\n",
      fe.best, fe.median, fe.spread);
  printf("compile on first call (each function from its constant, its inner function left uncompiled): %.0f ns a "
         "function (median %.0f, spread %.1f%%)\n",
      fc.best, fc.median, fc.spread);
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  free(text);
}

/* The cost of the constructs of story 5 of the third milestone against the plain forms they replace: a script of one loop
 * is compiled and run, timed from the run's start to its end, and reported as nanoseconds an iteration and an
 * instruction. The scripts use nothing but what the bare interpreter world has (an iterator is written in the script). */
static void measure_script(const char * label, const char * text, int64_t n) {
  double ns[MEASURE_REPEATS];
  uint64_t instructions = 0;
  for (int r = 0; r < repeats(); r++) {
    MeasureWorld w;
    GLECMA_Agent * agent = NULL;
    measure_world_open(&w, UINT64_C(1) << 40);
    if (glecma_agent_attach(w.ctx, NULL, &agent) != GLECMA_OK || glecma_scope_open(agent, NULL) != GLECMA_OK) {
      measure_setup_failed("an agent");
    }
    GLECMA_Source * source = NULL;
    GLECMA_Tree * tree = NULL;
    GLECMA_Unit * unit = NULL;
    GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
    if (glecma_source_create_utf8(text, strlen(text), NULL, NULL, NULL, &source) != GLECMA_OK ||
        glecma_parse(source, &options, NULL, NULL, &tree) != GLECMA_OK ||
        glecma_compile_mode(tree, GLECMA_COMPILE_LAZY, NULL, NULL, NULL, NULL, &unit) != GLECMA_OK) {
      measure_setup_failed("a story 5 script's compile");
    }
    GLECMA_Handle realm, record;
    if (glecma_realm_create(agent, GLECMA_REALM_HOST_HELD, NULL, &realm, NULL) != GLECMA_OK ||
        glecma_realm_set_current(agent, realm, NULL) != GLECMA_OK ||
        glecma_unit_record_bind(agent, realm, unit->identity, unit->ordinal, &record, NULL) != GLECMA_OK ||
        glecma_unit_record_install(agent, record, unit, NULL) != GLECMA_OK || glecma_interp_setup(agent, NULL) != GLECMA_OK ||
        glecma_run_prepare_script(agent, record, GLECMA_NO_HANDLE, NULL) != GLECMA_OK) {
      measure_setup_failed("a story 5 script's record");
    }
    GRCORE_Outcome outcome;
    double start = measure_now_ns();
    GRCORE_Result result = grcore_run(w.ctx, glecma_agent_entry, agent, &outcome);
    while (result == GRCORE_OK && outcome == GRCORE_OUTCOME_PAUSED) {
      result = grcore_resume(w.ctx, &outcome);
    }
    ns[r] = measure_now_ns() - start;
    GLECMA_Value v = glecma_agent_root(agent, GLECMA_ROOT_RUN_RESULT);
    if (result != GRCORE_OK || !glecma_value_is_number(v) || glecma_number_value(v) != (double)n) {
      measure_setup_failed("a story 5 script's answer");
    }
    instructions = glecma_interp_stats(agent).instructions;
    glecma_unit_release(unit);
    glecma_tree_destroy(tree);
    glecma_source_release(source);
    glecma_scope_close(agent);
    measure_world_close(&w);
  }
  MeasureFigure f = measure_figure(ns, repeats(), (double)n);
  printf("story 5 %-34s %6.1f ns an iteration, %5.1f instructions an iteration, %.2f ns an instruction (median %.1f ns, "
         "spread %.1f%%)\n",
      label, f.best, (double)instructions / (double)n, f.best / ((double)instructions / (double)n), f.median, f.spread);
}

static void measure_story5(void) {
  int64_t n = smoke ? 1000 : 200000;
  char text[1024];
  struct {
    const char * label;
    const char * body;
  } cases[] = {
      {"plain property reads", "var o = { a: 1, b: 2 }; var s = 0; for (var i = 0; i < N; i++) { s += o.a + o.b; } s = i;"},
      {"object pattern with a default",
          "var o = { a: 1 }; var s = 0; for (var i = 0; i < N; i++) { var { a, b = 2 } = o; s += a + b; } s = i;"},
      {"object rest", "var o = { a: 1, b: 2, c: 3 }; var s = 0; for (var i = 0; i < N; i++) { var { a, ...r } = o; s += r.b; } s = i;"},
      {"call with a default and a rest",
          "function f(a, b = 1, ...r) { return a + b + r.length; } var s = 0; for (var i = 0; i < N; i++) { s += f(1, 2, 3); } s = i;"},
      {"tagged template",
          "function t(s, v) { return v; } var s = 0; for (var i = 0; i < N; i++) { s += t`a${1}b`; } s = i;"},
      {"for-of over a script iterator",
          "var it = { [Symbol.iterator]() { var k = 0; return { next() { k++; return { value: k, done: k > 4 }; } }; } }; "
          "var s = 0; for (var i = 0; i < N / 4; i++) { for (var v of it) { s += v; } } s = i * 4;"},
      {"BigInt add", "var x = 1n, s = 0; for (var i = 0; i < N; i++) { x = x + 1n; } s = i;"},
  };
  for (size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
    char * out = text;
    for (const char * c = cases[k].body; *c != '\0' && out < text + sizeof(text) - 24; c++) {
      if (c[0] == 'N' && (c[1] == ';' || c[1] == ' ' || c[1] == ')') && (c == cases[k].body || c[-1] == ' ' || c[-1] == '<')) {
        out += snprintf(out, 24, "%lld", (long long)n);
      } else {
        *out++ = *c;
      }
    }
    *out = '\0';
    measure_script(cases[k].label, text, n);
  }
}

int main(int argc, char ** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else if (strcmp(argv[i], "--plain-once") == 0) {
      plain_once = true;
    } else {
      fprintf(stderr, "interp: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  if (plain_once) {
    measure_loop(1000000, 0);
    return 0;
  }
  printf("lang-ecmascript %s, interpreter measurement, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");
  double cal[MEASURE_REPEATS];
  uint64_t sink = 0;
  uint64_t steps = smoke ? 1000000ull : 200000000ull;
  for (int r = 0; r < repeats(); r++) {
    sink ^= measure_calibration(steps, &cal[r]);
  }
  MeasureFigure fc = measure_figure(cal, repeats(), (double)steps);
  printf("calibration-xorshift best %.2f ns/step  median %.2f  spread %.1f%%\n", fc.best, fc.median, fc.spread);
  if (smoke) {
    measure_loop(1000, 0);
    measure_loop(1000, 10);
    double_loop = true;
    measure_loop(1000, 0);
    measure_first_call();
    measure_story5();
  } else {
    measure_loop(1000000, 0);
    measure_loop(1000000, 1000);
    measure_loop(1000000, 100);
    measure_loop(1000000, 10);
    double_loop = true;
    measure_loop(1000000, 0);
    measure_first_call();
    measure_story5();
  }
  printf("(sink %llx)\n", (unsigned long long)sink);
  return 0;
}
