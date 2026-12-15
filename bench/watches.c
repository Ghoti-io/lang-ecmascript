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
 * What a watch costs its setter, measured: with `n` watches already set
 * (one write watch on property "x" of each of `n` objects), the time of
 * setting one more and clearing it again, the pair the debugger makes. The
 * set finds the property's bit and appends a row; the clear scans the table
 * for its row, so the figure grows with `n`. It is what the `watches`
 * option's default and largest value are read against.
 *
 *   watches           n = 64, 4,095 and 65,535, repeated
 *   watches --smoke   n = 64, once
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "agent/agent.h"
#include "key/key.h"
#include "object/object.h"
#include "value/value.h"

static bool smoke = false;

static int repeats(void) {
  return smoke ? 1 : MEASURE_REPEATS;
}

/* The `watches` option for the world being opened: n + 1, so that the one
 * extra watch the measured pair sets is within the cap whatever n is. */
static uint64_t world_cap = 0;

static void set_cap(GRCORE_Options * o) {
  GLECMA_Result r = glecma_options_set(o, GLECMA_OPTION_WATCHES, world_cap);
  if (r != GLECMA_OK) {
    fprintf(stderr, "watches: the watches option refused %llu (result %d)\n", (unsigned long long)world_cap, (int)r);
    fflush(stderr);
    measure_setup_failed("the watches option");
  }
}

static GLECMA_Handle object_with_x(GLECMA_Agent * agent, GLECMA_Handle x) {
  GLECMA_Handle o, v;
  bool ok = false;
  if (glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &o, NULL) != GLECMA_OK ||
      glecma_handle_new(agent, glecma_number_from_int32(1), &v, NULL) != GLECMA_OK) {
    measure_setup_failed("an object");
  }
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      true, true, true, v, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  if (glecma_object_define_own_property(agent, o, x, &d, &ok, NULL) != GLECMA_OK || !ok) {
    measure_setup_failed("a define");
  }
  return o;
}

static void measure_pair(uint32_t n, uint32_t pairs) {
  double ns[MEASURE_REPEATS];
  for (int r = 0; r < repeats(); r++) {
    MeasureWorld w;
    GLECMA_Agent * agent = NULL;
    world_cap = (uint64_t)n + 1;
    measure_world_open_tuned(&w, UINT64_C(1) << 40, set_cap); /* nothing collects but the harness */
    if (glecma_agent_attach(w.ctx, NULL, &agent) != GLECMA_OK || glecma_scope_open(agent, NULL) != GLECMA_OK) {
      measure_setup_failed("an agent");
    }
    GLECMA_Handle x;
    if (glecma_key_from_latin1(agent, (const uint8_t *)"x", 1, &x, NULL) != GLECMA_OK) {
      measure_setup_failed("a key");
    }
    for (uint32_t i = 0; i < n; i++) {
      if (glecma_scope_open(agent, NULL) != GLECMA_OK) {
        measure_setup_failed("a scope");
      }
      bool found = false;
      GLECMA_Result sr = glecma_watch_set(agent, object_with_x(agent, x), x, GLECMA_WATCH_WRITE, &found, NULL);
      if (sr != GLECMA_OK || !found) {
        fprintf(stderr, "watches: watch %u of %u: result %d\n", i + 1, n, (int)sr);
        fflush(stderr);
        measure_setup_failed("a watch");
      }
      glecma_scope_close(agent);
    }
    GLECMA_Handle last = object_with_x(agent, x);
    if (grheap_collect(w.heap) != GRHEAP_OK) {
      measure_setup_failed("a collection");
    }
    double start = measure_now_ns();
    for (uint32_t p = 0; p < pairs; p++) {
      bool done = false;
      if (glecma_watch_set(agent, last, x, GLECMA_WATCH_WRITE, &done, NULL) != GLECMA_OK || !done ||
          glecma_watch_clear(agent, last, x, GLECMA_WATCH_WRITE, &done, NULL) != GLECMA_OK || !done) {
        fprintf(stderr, "watches: n=%u, pair %u: set/clear did not complete\n", n, p);
        fflush(stderr);
        measure_setup_failed("a set and a clear");
      }
    }
    ns[r] = measure_now_ns() - start;
    if (glecma_watch_count(agent) != n) {
      measure_setup_failed("the count of watches");
    }
    glecma_scope_close(agent);
    measure_world_close(&w);
  }
  MeasureFigure f = measure_figure(ns, repeats(), pairs);
  printf("watch n=%-6u set and clear one more: %.0f ns per pair (median %.0f, spread %.1f%%)\n", n, f.best, f.median,
      f.spread);
}

int main(int argc, char ** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else {
      fprintf(stderr, "watches: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  printf("lang-ecmascript %s, watches measurement, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");
  double cal[MEASURE_REPEATS];
  uint64_t sink = 0;
  uint64_t steps = smoke ? 1000000ull : 200000000ull;
  for (int r = 0; r < repeats(); r++) {
    sink ^= measure_calibration(steps, &cal[r]);
  }
  MeasureFigure fc = measure_figure(cal, repeats(), (double)steps);
  printf("calibration-xorshift best %.2f ns/step  median %.2f  spread %.1f%%\n", fc.best, fc.median, fc.spread);
  if (smoke) {
    measure_pair(64, 64);
  } else {
    measure_pair(64, 100000);
    measure_pair(4095, 10000);
    measure_pair(65535, 1000);
  }
  printf("(sink %llx)\n", (unsigned long long)sink);
  return 0;
}
