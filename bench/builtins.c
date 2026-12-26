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
 * What a built-in call costs through each of the three layers (documentation/design.md, "The layers"), measured: a
 * scalar built-in with its layer-1 fast path, the same call with the agent forced to the general path (the dialect's
 * steps), the same call to a built-in that is a kernel bound directly, and a callback-heavy built-in (a join over
 * objects whose toString is script). A second group reads and writes a property through a proxy, with and without a
 * trap, beside the same on the object, a third walks a generator through a chain of iterator helpers and through the
 * same work written by hand, and a fourth runs promise jobs. Each case is a script of one loop compiled and run in a realm with the built-ins,
 * timed from the run's start to its end, and reported as nanoseconds an iteration; the empty loop is measured first, and
 * the call's own cost is the case's figure less the empty loop's. The first three groups keep their counters in global
 * variables, so their empty loop is mostly the general path of global access; the fourth has its loop in a function and an
 * empty loop of its own. New cases take the second form.
 *
 *   builtins          the cases, nine repeats each
 *   builtins --smoke  1,000 iterations, once
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "agent/agent.h"
#include "compile/compile.h"
#include "interp/interp.h"
#include "object/object.h"
#include "realm/realm.h"
#include "builtins/builtins.h"
#include "unit/records.h"
#include "unit/unit.h"

#include <ghoti.io/chron/clock.h>
#include <ghoti.io/chron/zone.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <stdlib.h>

/* The bytes a heap holds before it collects: one call is measured without a collection, a sweep with them, since what it
 * leaves behind grows with the square of the text. */
static uint64_t gc_threshold = UINT64_C(1) << 40;
#define SWEEP_GC_THRESHOLD (UINT64_C(16) << 20)

static bool smoke = false;
/* The zone of the realm a case runs in (Date's cases); NULL is UTC. The clock is the machine's. */
static const GCHRON_Zone * realm_zone = NULL;

static void share(GRCORE_Options * options) {
  (void)grcore_options_set_capabilities(options, GRCORE_CAPABILITY_SHARED_MEMORY);
}

static int repeats(void) {
  return smoke ? 1 : MEASURE_REPEATS;
}

/* Runs `text` (a script that ends with the loop's count in `i`) `repeats()` times and returns the figure per iteration. */
static MeasureFigure measure_script(const char * text, int64_t n, bool general_only, uint64_t * fast_taken,
    double * instructions) {
  double ns[MEASURE_REPEATS];
  for (int r = 0; r < repeats(); r++) {
    MeasureWorld w;
    GLECMA_Agent * agent = NULL;
    measure_world_open_tuned(&w, gc_threshold, share);
    if (glecma_agent_attach(w.ctx, NULL, &agent) != GLECMA_OK || glecma_scope_open(agent, NULL) != GLECMA_OK) {
      measure_setup_failed("an agent");
    }
    glecma_agent_set_slow_paths_only(agent, general_only);
    GLECMA_Source * source = NULL;
    GLECMA_Tree * tree = NULL;
    GLECMA_Unit * unit = NULL;
    GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
    if (glecma_source_create_utf8(text, strlen(text), NULL, NULL, NULL, &source) != GLECMA_OK ||
        glecma_parse(source, &options, NULL, NULL, &tree) != GLECMA_OK ||
        glecma_compile_mode(tree, GLECMA_COMPILE_LAZY, NULL, NULL, NULL, NULL, &unit) != GLECMA_OK) {
      measure_setup_failed("a script's compile");
    }
    GLECMA_Handle realm, record;
    GLECMA_RealmOptions realm_options = GLECMA_REALM_OPTIONS_INIT;
    realm_options.zone = realm_zone;
    realm_options.clock = gchron_clock_system();
    if (glecma_realm_create_with(agent, GLECMA_REALM_HOST_HELD, NULL, &realm_options, &realm, NULL) != GLECMA_OK ||
        glecma_realm_set_current(agent, realm, NULL) != GLECMA_OK ||
        glecma_unit_record_bind(agent, realm, unit->identity, unit->ordinal, &record, NULL) != GLECMA_OK ||
        glecma_unit_record_install(agent, record, unit, NULL) != GLECMA_OK || glecma_interp_setup(agent, NULL) != GLECMA_OK ||
        glecma_run_prepare_script(agent, record, GLECMA_NO_HANDLE, NULL) != GLECMA_OK) {
      measure_setup_failed("a script's record");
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
      fprintf(stderr, "builtins: the script ended with result %d and a value that is not %lld\n  %s\n", (int)result,
          (long long)n, text);
      measure_setup_failed("a script's answer");
    }
    *fast_taken = glecma_builtins_fast_taken(agent);
    *instructions = (double)glecma_interp_stats(agent).instructions;
    glecma_unit_release(unit);
    glecma_tree_destroy(tree);
    glecma_source_release(source);
    glecma_scope_close(agent);
    measure_world_close(&w);
  }
  return measure_figure(ns, repeats(), (double)n);
}

static void with_n(char * out, size_t cap, const char * body, int64_t n) {
  char * o = out;
  for (const char * c = body; *c != '\0' && o < out + cap - 24; c++) {
    if (c[0] == 'N' && (c[1] == ';' || c[1] == ' ' || c[1] == ')') && (c == body || c[-1] == ' ' || c[-1] == '<' || c[-1] == '(')) {
      o += snprintf(o, 24, "%lld", (long long)n);
    } else {
      *o++ = *c;
    }
  }
  *o = '\0';
}

static double empty_loop_ns = 0.0;
static const char * only = NULL; // --match: the cases whose label holds this text, and the empty loops they are judged by

static void report(const char * label, const char * body, int64_t n, bool general_only, int64_t units_per_iteration) {
  if (only != NULL && strstr(label, only) == NULL && strncmp(label, "empty loop", 10) != 0) {
    return;
  }
  char text[1536];
  with_n(text, sizeof(text), body, n);
  uint64_t taken = 0;
  double instructions = 0;
  MeasureFigure f = measure_script(text, n, general_only, &taken, &instructions);
  double per_call = (f.best - empty_loop_ns) / (double)units_per_iteration;
  printf("%-52s %8.1f ns an iteration (median %.1f, spread %.1f%%), %7.1f ns a call over the empty loop, %.0f instructions "
         "an iteration, %llu fast-path calls\n",
      label, f.best, f.median, f.spread, empty_loop_ns > 0.0 ? per_call : 0.0, instructions / (double)n,
      (unsigned long long)taken);
  if (empty_loop_ns == 0.0) {
    empty_loop_ns = f.best;
  }
}

/* A case whose loop is inside a function, against the empty loop inside a function (the first call). */
static void report_in_as(const char * label, const char * body, int64_t n, bool general_only) {
  static double function_loop_ns = 0.0;
  const double global_loop_ns = empty_loop_ns;
  empty_loop_ns = function_loop_ns;
  report(label, body, n, general_only, 1);
  function_loop_ns = empty_loop_ns;
  empty_loop_ns = global_loop_ns;
}

static void report_in(const char * label, const char * body, int64_t n) {
  report_in_as(label, body, n, false);
}

/* One expression of `i` inside a function, with the fast paths and without. */
static void report_two(const char * kind, const char * name, const char * setup, const char * expression, int64_t n) {
  char label[80], body[512];
  snprintf(body, sizeof(body), "function f() { %s var s = 0; for (var i = 0; i < N; i++) { s = %s; } return i; } f();", setup, expression);
  snprintf(label, sizeof(label), "%s: %s, fast path", kind, name);
  report_in_as(label, body, n, false);
  snprintf(label, sizeof(label), "%s: %s, general path", kind, name);
  report_in_as(label, body, n, true);
}

static void report_both(const char * name, const char * setup, const char * expression, int64_t n) {
  report_two("number", name, setup, expression, n);
}

/* The same for a method that has no fast path. */
static void report_one(const char * kind, const char * name, const char * setup, const char * expression, int64_t n) {
  char label[80], body[512];
  snprintf(body, sizeof(body), "function f() { %s var s = 0; for (var i = 0; i < N; i++) { s = %s; } return i; } f();", setup, expression);
  snprintf(label, sizeof(label), "%s: %s", kind, name);
  report_in_as(label, body, n, false);
}

/* Work over strings whose size doubles: the figure is for one unit of the work, so it is level where the work is linear and
 * doubles with the size where it is not. */
static void report_sweep(const char * name, const char * body, int64_t least, int64_t most) {
  const uint64_t calls_threshold = gc_threshold;
  gc_threshold = SWEEP_GC_THRESHOLD;
  for (int64_t n = least; n <= most; n *= 2) {
    char label[96];
    snprintf(label, sizeof(label), "string sweep: %s, %lld", name, (long long)n);
    report_in_as(label, body, n, false);
  }
  gc_threshold = calls_threshold;
}

/* Date: construction, the getters with and without the offset cache of the realm (times a month apart always miss it in
 * a zone with a summer), Date.parse of the edition's format and toISOString, in UTC and in a zone. */
static void report_dates(int64_t n) {
  GCHRON_ZoneDb * zones = NULL;
  const GCHRON_Zone * york = NULL;
  if (gchron_zonedb_embedded(NULL, NULL, &zones) != GCHRON_OK ||
      gchron_zonedb_zone(zones, "America/New_York", &york) != GCHRON_OK) {
    measure_setup_failed("the time zone database");
  }
  for (int i = 0; i < 2; i++) {
    realm_zone = i == 0 ? NULL : york;
    const char * kind = i == 0 ? "Date in UTC" : "Date in a zone";
    report_one(kind, "new Date()", "", "new Date()", n);
    report_one(kind, "new Date(number)", "", "new Date(i)", n);
    report_one(kind, "new Date of fields", "", "new Date(2025, 0, 1, 0, 0, i)", n);
    report_one(kind, "getHours, one offset", "var d = new Date(0);", "d.getHours()", n);
    report_one(kind, "getHours, two dates a season apart", "var d = [new Date(0), new Date(15552000000)];", "d[i & 1].getHours()", n);
    report_one(kind, "Date.parse of an ISO string", "var t = '2025-06-03T10:20:30.000';", "Date.parse(t)", n);
    report_one(kind, "toISOString", "var d = new Date(0);", "d.toISOString()", n);
  }
  realm_zone = NULL;
  /* The longest one call of Date.parse can take: a comment that fills its cap, in one call that cannot be suspended. */
  report_one("Date in UTC", "Date.parse of 2^20 units", "var t = 'Jan 1 1970 00:00 GMT (' + 'x'.repeat(1048552) + ')';",
      "Date.parse(t)", n / 1000 + 1);
  gchron_zonedb_destroy(zones);
}

int main(int argc, char ** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else if (strcmp(argv[i], "--match") == 0 && i + 1 < argc) {
      only = argv[++i];
    } else {
      fprintf(stderr, "builtins: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  printf("lang-ecmascript %s, built-in call measurement, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");
  double cal[MEASURE_REPEATS];
  uint64_t sink = 0;
  uint64_t steps = smoke ? 1000000ull : 200000000ull;
  for (int r = 0; r < repeats(); r++) {
    sink ^= measure_calibration(steps, &cal[r]);
  }
  MeasureFigure fc = measure_figure(cal, repeats(), (double)steps);
  printf("calibration-xorshift best %.2f ns/step  median %.2f  spread %.1f%%\n", fc.best, fc.median, fc.spread);
  const int64_t n = smoke ? 1000 : 200000;
  report("empty loop", "var s = 0; for (var i = 0; i < N; i++) { s += i; } s = i;", n, false, 1);
  /* A scalar built-in, in the three forms: the fast path, the dialect's steps, and a kernel bound directly. */
  report("hasOwnProperty, layer 1 (fast path)", "var o = {a: 1}; var s = 0; for (var i = 0; i < N; i++) { if (o.hasOwnProperty('a')) s++; } s = i;", n,
      false, 1);
  report("hasOwnProperty, layer 2 (general path)", "var o = {a: 1}; var s = 0; for (var i = 0; i < N; i++) { if (o.hasOwnProperty('a')) s++; } s = i;", n,
      true, 1);
  report("Object.is, layer 3 (a kernel bound directly)", "var s = 0; for (var i = 0; i < N; i++) { if (Object.is(i, i)) s++; } s = i;", n, false, 1);
  report("push of one value, layer 1 (fast path)", "var a = []; for (var i = 0; i < N; i++) { a.push(i); } var s = i;", n, false, 1);
  report("push of one value, layer 2 (general path)", "var a = []; for (var i = 0; i < N; i++) { a.push(i); } var s = i;", n, true, 1);
  /* A callback-heavy built-in: a join over eight objects whose toString is script. */
  const int64_t m = smoke ? 100 : 20000;
  report("join of eight objects with a script toString", "var o = {toString() { return 'x'; }}; var l = [o, o, o, o, o, o, o, o];"
         " var s = 0; for (var i = 0; i < N; i++) { s += l.join().length; } s = i;", m, false, 1);
  /* The enumeration of an object's own properties, and a call through a bound function beside the direct one. */
  report("Object.keys of eight properties", "var o = {a: 1, b: 2, c: 3, d: 4, e: 5, f: 6, g: 7, h: 8}; var s = 0;"
         " for (var i = 0; i < N; i++) { s += Object.keys(o).length; } s = i;", m, false, 1);
  report("for-in over eight properties", "var o = {a: 1, b: 2, c: 3, d: 4, e: 5, f: 6, g: 7, h: 8}; var s = 0;"
         " for (var i = 0; i < N; i++) { for (var k in o) { s++; } } s = i;", m, false, 1);
  report("a call of a script function", "function f(a, b) { return b; } var s = 0; for (var i = 0; i < N; i++) { s += f(1, i); } s = i;",
         n, false, 1);
  report("a call with two arguments past the parameters", "function f(a) { return a; } var s = 0; for (var i = 0; i < N; i++) { s += f(i, 1, 2); } s = i;",
         n, false, 1);
  report("a function expression made", "var s; for (var i = 0; i < N; i++) { s = function() {}; } s = i;", n, false, 1);
  report("a call of the same function bound to one argument", "function f(a, b) { return b; } var g = f.bind(null, 1); var s = 0;"
         " for (var i = 0; i < N; i++) { s += g(i); } s = i;", n, false, 1);
  /* A property read and write through a proxy, beside the same on the object: with no trap the proxy's routine forwards
   * to the target, and with a trap it calls script, which here forwards with Reflect. */
  report("get of a property of an object", "var p = {a: 1}; var s = 0; for (var i = 0; i < N; i++) { s += p.a; } s = i;", n,
      false, 1);
  report("get through a proxy with no trap", "var p = new Proxy({a: 1}, {}); var s = 0; for (var i = 0; i < N; i++) { s += p.a; }"
         " s = i;", m, false, 1);
  report("get through a proxy with a get trap", "var p = new Proxy({a: 1}, {get: function (t, k) { return t[k]; }}); var s = 0;"
         " for (var i = 0; i < N; i++) { s += p.a; } s = i;", m, false, 1);
  report("set of a property of an object", "var p = {a: 1}; var s = 0; for (var i = 0; i < N; i++) { p.a = i; } s = i;", n, false,
      1);
  report("set through a proxy with no trap", "var p = new Proxy({a: 1}, {}); var s = 0; for (var i = 0; i < N; i++) { p.a = i; }"
         " s = i;", m, false, 1);
  report("set through a proxy with a set trap", "var p = new Proxy({a: 1}, {set: function (t, k, v) { t[k] = v; return true; }});"
         " var s = 0; for (var i = 0; i < N; i++) { p.a = i; } s = i;", m, false, 1);
  /* A chain of iterator helpers over a generator, beside the same work as one loop written by hand over the same generator
   * and beside the bare walk of it: an iteration is one value the generator yields. */
  const char * gen = "function* g(n) { for (var i = 0; i < n; i++) yield i; } var s = 0; ";
  char body[1024];
  snprintf(body, sizeof(body), "%sfor (var x of g(N )) { s += x; } s = N ;", gen);
  report("for-of over a generator", body, n, false, 1);
  snprintf(body, sizeof(body), "%svar c = 0; for (var x of g(N )) { var y = x * 2; if (y %% 3 !== 0) { if (c++ >= N ) break; s += y; } } s = N ;", gen);
  report("map, filter and take by hand over a generator", body, n, false, 1);
  snprintf(body, sizeof(body), "%sfor (var y of g(N ).map(function (x) { return x * 2; }).filter(function (y) { return y %% 3 !== 0; })"
           ".take(N )) { s += y; } s = N ;", gen);
  report("map, filter and take of a generator's helpers", body, n, false, 1);
  /* Promise jobs: the run drains them, so a case's figure holds the making of its promises and the running of its jobs. */
  report_in("empty loop, inside a function", "function f() { var s = 0; for (var i = 0; i < N; i++) { s += i; } return i; } f();", n);
  report_in("a chain of then calls", "function g(x) { return x + 1; } function f() { var p = Promise.resolve(0);"
            " for (var i = 0; i < N; i++) { p = p.then(g); } return i; } f();", m);
  report_in("Promise.all over that many promises", "function f() { var a = []; for (var i = 0; i < N; i++) { a[i] = Promise.resolve(i); }"
            " Promise.all(a); return i; } f();", m);
  report_in("an await loop", "async function g() { for (var i = 0; i < N; i++) { await i; } } function f() { g(); return N ; } f();", m);
  /* Numbers: a function of numbers called with Numbers, the two common formats, and the four global functions. */
  report_both("Math.abs", "", "Math.abs(i)", n);
  report_both("Math.floor", "", "Math.floor(i + 0.5)", n);
  report_both("Math.max of two", "", "Math.max(i, 7)", n);
  report_both("Math.sqrt", "", "Math.sqrt(i)", n);
  report_both("Math.sin", "", "Math.sin(i)", n);
  report_both("Math.pow", "", "Math.pow(i, 0.7)", n);
  report_both("toString of an integer", "", "i.toString()", n);
  report_both("toString of a fraction", "", "(i / 7).toString()", n);
  report_both("toFixed(2) of a fraction", "", "(i / 7).toFixed(2)", n);
  report_both("parseInt of a short string", "var t = '12345';", "parseInt(t, 10)", n);
  report_both("parseFloat of a short string", "var t = '123.45';", "parseFloat(t)", n);
  report_both("isNaN", "", "isNaN(i)", n);
  report_both("isFinite", "", "isFinite(i)", n);
  /* Strings: the methods a loop over text calls, on a short string; then what decides the representation, a string built a
   * piece at a time and the parts of a long one, each at sizes that double. */
  const char * text = "var t = 'the quick brown fox jumps over the lazy dog';";
  report_two("string", "charCodeAt", text, "t.charCodeAt(i % 43)", n);
  report_two("string", "codePointAt", text, "t.codePointAt(i % 43)", n);
  report_two("string", "charAt", text, "t.charAt(i % 43)", n);
  report_two("string", "indexOf", text, "t.indexOf('lazy')", n);
  report_two("string", "slice", text, "t.slice(4, 9)", n);
  report_two("string", "substring", text, "t.substring(4, 9)", n);
  report_one("string", "startsWith", text, "t.startsWith('the q')", n);
  report_one("string", "trim", text, "t.trim()", n);
  report_one("string", "toUpperCase", text, "t.toUpperCase()", n);
  report_one("string", "replace", text, "t.replace('fox', 'cat')", n);
  report_one("string", "split", text, "t.split(' ')", n);
  report_one("string", "localeCompare", text, "t.localeCompare('the quick brown fix')", n);
  report_one("string", "normalize", text, "t.normalize()", n);
  /* Arrays: what a loop calls on one, then each method over a whole array, for each of its elements. */
  report_two("array", "push and pop", "var a = [1, 2, 3];", "(a.push(i), a.pop())", n);
  report_two("array", "store to an element", "var a = [1, 2, 3];", "(a[i % 3] = i)", n);
  report_one("array", "indexOf in 8", "var a = [1, 2, 3, 4, 5, 6, 7, 8];", "a.indexOf(8)", n);
  report_one("array", "slice of 8", "var a = [1, 2, 3, 4, 5, 6, 7, 8];", "a.slice()", n);
  report_one("array", "join of 8", "var a = [1, 2, 3, 4, 5, 6, 7, 8];", "a.join()", n);
  const char * const whole[][2] = {
      {"forEach", "a.forEach(function (x) { s += x; });"},
      {"map", "a.map(function (x) { return x + 1; });"},
      {"reduce", "a.reduce(function (p, x) { return p + x; });"},
      {"filter", "a.filter(function (x) { return x & 1; });"},
      {"sort with a comparator", "a.sort(function (x, y) { return x - y; });"},
      {"sort of Numbers with none", "a.sort();"},
      {"sort of strings with none", "a = a.map(String); a.sort();"},
      {"sort of a list in order", "for (var i = 0; i < N; i++) { a[i] = i; } a.sort(function (x, y) { return x - y; });"},
      {"join", "a.join();"},
      {"slice", "a.slice(1);"},
      {"fill", "a.fill(0);"},
      {"reverse", "a.reverse();"},
      {"shift from a queue of 2,000", "for (var k = 0; k < N; k += 2000) { var q = a.slice(k, k + 2000); while (q.length) { q.shift(); } }"}};
  for (size_t i = 0; i < sizeof(whole) / sizeof(whole[0]); i++) {
    char label[80], body[512];
    snprintf(label, sizeof(label), "array: %s, for each element", whole[i][0]);
    snprintf(body, sizeof(body), "function f() { var s = 0, a = []; for (var i = 0; i < N; i++) { a.push((i * 7919) %% 1000003); } %s return N ; } f();", whole[i][1]);
    report_in(label, body, smoke ? 2000 : 100000);
  }
  report_in("array: made with push, for each element", "function f() { var a = []; for (var i = 0; i < N; i++) { a.push((i * 7919) % 1000003); } return N ; } f();",
      smoke ? 2000 : 100000);
  /* Typed arrays: one element read and written, of each kind, by an index the loop computes; DataView with its fast path and
   * without; then the methods that a kernel does, for each element or byte. */
  const char * const kinds[] = {"Int8", "Uint8", "Uint8Clamped", "Int16", "Uint16", "Int32", "Uint32", "BigInt64", "BigUint64", "Float16", "Float32", "Float64"};
  for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
    char name[48], setup[96];
    const bool big = strncmp(kinds[i], "Big", 3) == 0;
    snprintf(setup, sizeof(setup), "var a = new %sArray(64); a.fill(%s);", kinds[i], big ? "5n" : "5");
    snprintf(name, sizeof(name), "read of %s", kinds[i]);
    report_one("typed array", name, setup, "a[i & 63]", n);
    snprintf(name, sizeof(name), "write of %s", kinds[i]);
    report_one("typed array", name, setup, big ? "(a[i & 63] = 7n)" : "(a[i & 63] = i)", n);
  }
  for (size_t i = 0; i < 9; i++) { // the integers; Uint8Clamped has no atomic operations
    if (i == 2) {
      continue;
    }
    char name[48], setup[96];
    const bool big = strncmp(kinds[i], "Big", 3) == 0;
    snprintf(setup, sizeof(setup), "var a = new %sArray(new SharedArrayBuffer(512));", kinds[i]);
    snprintf(name, sizeof(name), "load of %s", kinds[i]);
    report_one("Atomics", name, setup, "Atomics.load(a, i & 63)", n);
    snprintf(name, sizeof(name), "add to %s", kinds[i]);
    report_one("Atomics", name, setup, big ? "Atomics.add(a, i & 63, 7n)" : "Atomics.add(a, i & 63, 7)", n);
  }
  report_one("Atomics", "add to Int32, not shared", "var a = new Int32Array(64);", "Atomics.add(a, i & 63, 7)", n);
  report_one("Atomics", "notify with nobody waiting", "var a = new Int32Array(new SharedArrayBuffer(512));", "Atomics.notify(a, i & 63)", n);
  const char * view = "var v = new DataView(new ArrayBuffer(64));";
  report_two("DataView", "getUint8", view, "v.getUint8(i & 31)", n);
  report_two("DataView", "getFloat64, little-endian", view, "v.getFloat64(i & 31, true)", n);
  report_two("DataView", "getInt32, big-endian", view, "v.getInt32(i & 31)", n);
  report_two("DataView", "setInt32, little-endian", view, "v.setInt32(i & 31, i, true)", n);
  report_one("typed array", "length", "var a = new Int8Array(64);", "a.length", n);
  report_one("typed array", "byteLength", "var a = new Int8Array(64);", "a.byteLength", n);
  report_one("array", "length", "var a = [1, 2, 3];", "a.length", n);
  report_one("object", "a getter on the prototype", "var a = Object.create({get x() { return 3; }});", "a.x", n);
  report_one("typed array", "made of 8 elements", "", "new Int32Array(8)", n);
  report_one("typed array", "subarray", "var a = new Int8Array(64);", "a.subarray(4, 9)", n);
  report_one("typed array", "set of 8 from a typed array", "var a = new Int32Array(64), b = new Int32Array(8);", "a.set(b, 9)", n);
  report_one("typed array", "fill of 8", "var a = new Int32Array(8);", "a.fill(3)", n);
  report_one("typed array", "at", "var a = new Int32Array(8);", "a.at(-1)", n);
  const char * const bytes[][3] = {
      {"set from an array, for each element", "Int32Array", "a.set(b);"},
      {"set from another kind, for each element", "Int32Array", "a.set(new Float64Array(N ));"},
      {"fill, for each element", "Int32Array", "a.fill(3);"},
      {"indexOf, for each element", "Int32Array", "a.indexOf(-1);"},
      {"forEach, for each element", "Int32Array", "a.forEach(function (x) { s += x; });"},
      {"sort of Uint8 with none", "Uint8Array", "a.sort();"},
      {"sort of Float64 with none", "Float64Array", "a.sort();"},
      {"sort of Float64 with a comparator", "Float64Array", "a.sort(function (x, y) { return x - y; });"},
      {"toBase64 and fromBase64, for each byte", "Uint8Array", "Uint8Array.fromBase64(a.toBase64());"},
      {"toHex and fromHex, for each byte", "Uint8Array", "Uint8Array.fromHex(a.toHex());"}};
  for (size_t i = 0; i < sizeof(bytes) / sizeof(bytes[0]); i++) {
    char label[80], body[512];
    snprintf(label, sizeof(label), "typed array: %s", bytes[i][0]);
    snprintf(body, sizeof(body), "function f() { var s = 0, a = new %s(N ), b = []; for (var i = 0; i < N; i++) { b.push(a[i] = (i * 7919) %% 1000003); } %s return N ; } f();",
        bytes[i][1], bytes[i][2]);
    report_in(label, body, smoke ? 2000 : 100000);
  }
  report_in("typed array: made and filled by a loop, for each element", "function f() { var s = 0, a = new Int32Array(N ), b = []; for (var i = 0; i < N; i++) { b.push(a[i] = (i * 7919) % 1000003); }"
            " return N ; } f();", smoke ? 2000 : 100000);
  /* The keyed collections: one key found, then a whole collection made, walked and emptied, for each entry. */
  report_one("collection", "get of a Map of 1,000", "var m = new Map(); for (var k = 0; k < 1000; k++) m.set(k, k);", "m.get(i % 1000)", n);
  report_one("collection", "get of a Map by string", "var m = new Map(), t = ['alpha', 'beta', 'gamma', 'delta']; for (var x of t) m.set(x, 1);", "m.get(t[i & 3])", n);
  report_one("collection", "set of a key a Map has", "var m = new Map([[1, 1]]);", "m.set(1, i)", n);
  report_one("collection", "has of a Set of 1,000", "var m = new Set(); for (var k = 0; k < 1000; k++) m.add(k);", "m.has(i % 1000)", n);
  report_one("collection", "get of a WeakMap", "var o = {}, m = new WeakMap([[o, 1]]);", "m.get(o)", n);
  const char * const keyed[][2] = {
      {"set of new Numbers", "var m = new Map(); for (var i = 0; i < N; i++) { m.set(i, i); }"},
      {"add of new Numbers", "var m = new Set(); for (var i = 0; i < N; i++) { m.add(i); }"},
      {"add and delete, a queue", "var m = new Set(); for (var i = 0; i < N; i++) { m.add(i); if (i > 99) { m.delete(i - 100); } }"},
      {"set of new objects in a WeakMap", "var m = new WeakMap(); for (var i = 0; i < N; i++) { m.set({}, i); }"},
      {"objects made, for comparison", "for (var i = 0; i < N; i++) { m = {}; } var m;"},
      {"a Set made of an Array", "var a = Array.from({length: N }, function (x, i) { return i; }), m = new Set(a);"},
      {"that and a Set copied 10 times", "var a = Array.from({length: N }, function (x, i) { return i; }), m = new Set(a); for (var i = 0; i < 10; i++) { new Set(m); }"},
      {"that and for-of over it", "var a = Array.from({length: N }, function (x, i) { return i; }), m = new Set(a), s = 0; for (var x of m) { s += x; }"},
      {"that and forEach", "var a = Array.from({length: N }, function (x, i) { return i; }), m = new Set(a), s = 0; m.forEach(function (x) { s += x; });"},
      {"that and union with itself", "var a = Array.from({length: N }, function (x, i) { return i; }), m = new Set(a); m.union(m);"}};
  for (size_t i = 0; i < sizeof(keyed) / sizeof(keyed[0]); i++) {
    char label[80], body[512];
    snprintf(label, sizeof(label), "collection: %s, for each entry", keyed[i][0]);
    snprintf(body, sizeof(body), "function f() { %s return N ; } f();", keyed[i][1]);
    report_in(label, body, smoke ? 2000 : 100000);
  }
  /* JSON: a document of N records, each about 100 units of text, 1 MB in all; each case is the one before it and one thing more. */
  const char * const json[][2] = {
      {"the records made", ""},
      {"that and stringify", "var t = JSON.stringify(a);"},
      {"that and parse", "var t = JSON.stringify(a); JSON.parse(t);"},
      {"that and parse with a reviver", "var t = JSON.stringify(a); JSON.parse(t); JSON.parse(t, function (k, v) { return v; });"},
      {"made and stringify with a replacer", "JSON.stringify(a, function (k, v) { return v; });"},
      {"made and stringify with a gap", "JSON.stringify(a, null, 2);"}};
  for (size_t i = 0; i < sizeof(json) / sizeof(json[0]); i++) {
    char label[80], body[512];
    snprintf(label, sizeof(label), "JSON: %s, for each record", json[i][0]);
    snprintf(body, sizeof(body), "function f() { var a = []; for (var i = 0; i < N; i++) { a.push({id: i, name: 'record ' + i, score: i / 8, tags: ['alpha', 'beta'], ok: true, at: {x: 1, y: -2.5}, none: null}); } %s return N ; } f();",
        json[i][1]);
    report_in(label, body, smoke ? 100 : 10000);
  }
  const int64_t least = smoke ? 1000 : 16000, most = smoke ? 2000 : 1024000;
  report_sweep("+= of one unit", "function f() { var s = ''; for (var i = 0; i < N; i++) { s += 'x'; } return s.length; } f();", least, most);
  report_sweep("+= of one unit, read each time", "function f() { var s = '', c = 0; for (var i = 0; i < N; i++) { s += 'x'; c += s.charCodeAt(i); }"
               " return c / 120; } f();", least, most);
  report_sweep("join of N one-unit strings", "function f() { var a = []; for (var i = 0; i < N; i++) { a.push('x'); } return a.join('').length; } f();", least,
      most);
  report_sweep("slice(i) for every i", "function f() { var s = 'x'.repeat(N ), p; for (var i = 0; i < N; i++) { p = s.slice(i); } return i; } f();",
      least, most);
  report_sweep("substring(1) until nothing is left", "function f() { var s = 'x'.repeat(N ), i = 0; while (s.length) { s = s.substring(1); i++; }"
               " return i; } f();", least, most);
  /* RegExp: exec and test of an untouched object with the short cut and without; a literal made at every turn; and the methods
   * that call a pattern once a match or once a place, over a string of N letters, for each match. */
  report_two("regexp", "exec", "var r = /(b)c/;", "r.exec('aaaabc')", n);
  report_two("regexp", "test", "var r = /(b)c/;", "r.test('aaaabc')", n);
  report_one("regexp", "a literal at every turn", "", "/(b)c/.test('aaaabc')", n);
  report_one("regexp", "new RegExp at every turn", "", "new RegExp('(b)c').test('aaaabc')", smoke ? 200 : 20000);
  const int64_t places = smoke ? 1000 : 100000;
  report_in("regexp: replace with a function, for each match", "function f() { var s = 'ab'.repeat(N ); return s.replace(/b/g, function (m) {"
            " return m; }).length / 2; } f();", places);
  report_in("regexp: replace by a string, for each match", "function f() { var s = 'ab'.repeat(N ); return s.replace(/b/g, 'c').length / 2; } f();",
      places);
  report_in("regexp: match with g, for each match", "function f() { var s = 'ab'.repeat(N ); return s.match(/b/g).length; } f();", places);
  report_in("regexp: split, for each unit", "function f() { var s = 'a'.repeat(N ); return s.split(/,/).length + N - 1; } f();", places);
  report_in("regexp: split by a string, for each unit", "function f() { var s = 'a'.repeat(N ); return s.split(',').length + N - 1; } f();", places);
  /* BigInts of 1,000 and 1,000,000 bits, in increments the run polls between. */
  const int64_t few = smoke ? 2 : 20;
  report_in("multiply of BigInts of 1,000 bits", "function f() { var a = (1n << 1000n) / 7n, s; for (var i = 0; i < N; i++) { s = a * a; }"
            " return i; } f();", m);
  report_in("toString of a BigInt of 1,000 bits", "function f() { var a = (1n << 1000n) / 7n, s; for (var i = 0; i < N; i++) { s = a.toString(); }"
            " return i; } f();", m);
  report_in("multiply of BigInts of 1,000,000 bits", "function f() { var a = (1n << 1000000n) / 7n, s; for (var i = 0; i < N; i++) { s = a * a; }"
            " return i; } f();", few);
  report_in("toString of a BigInt of 1,000,000 bits", "function f() { var a = (1n << 1000000n) / 7n, s; for (var i = 0; i < N; i++) {"
            " s = a.toString(); } return i; } f();", few);
  printf("(sink %llx)\n", (unsigned long long)sink);
  report_dates(smoke ? 100 : 100000);
  return 0;
}
