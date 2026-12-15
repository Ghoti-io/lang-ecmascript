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
 * What a realm and an environment cost, measured: the time and the heap bytes
 * of creating a realm (its intrinsics, global object, global environment,
 * unit-record table and validity cell), and of a declarative record's
 * bindings (make the name's key, create, initialize and read back). They are what the `realms` and
 * `environment_bindings` options' default values are read against.
 *
 *   realms           1, 100 and 1,000 realms, then 1,000 and 100,000 bindings, repeated
 *   realms --smoke   10 realms and 100 bindings, once
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "agent/agent.h"
#include "env/env.h"
#include "key/key.h"
#include "object/methods.h"
#include "realm/realm.h"
#include "value/value.h"

static bool smoke = false;

static int repeats(void) {
  return smoke ? 1 : MEASURE_REPEATS;
}

static void open_agent(MeasureWorld * w, GLECMA_Agent ** agent) {
  measure_world_open(w, UINT64_C(1) << 40); /* nothing collects but the harness */
  if (glecma_agent_attach(w->ctx, NULL, agent) != GLECMA_OK || glecma_scope_open(*agent, NULL) != GLECMA_OK) {
    measure_setup_failed("an agent");
  }
}

static void measure_realms(uint32_t n) {
  double ns[MEASURE_REPEATS];
  double bytes_per = 0.0, objects_per = 0.0;
  for (int r = 0; r < repeats(); r++) {
    MeasureWorld w;
    GLECMA_Agent * agent = NULL;
    open_agent(&w, &agent);
    GRHEAP_Stats before = measure_stats(&w);
    double start = measure_now_ns();
    for (uint32_t i = 0; i < n; i++) {
      GLECMA_Handle h;
      GLECMA_Failure f = GLECMA_FAILURE_INIT;
      if (glecma_scope_open(agent, NULL) != GLECMA_OK ||
          glecma_realm_create(agent, GLECMA_REALM_HOST_HELD, NULL, &h, &f) != GLECMA_OK) {
        measure_setup_failed("a realm");
      }
      glecma_scope_close(agent);
    }
    ns[r] = measure_now_ns() - start;
    GRHEAP_Stats after = measure_stats(&w);
    bytes_per = (double)(after.live_bytes - before.live_bytes) / (double)n;
    objects_per = (double)(after.live_objects - before.live_objects) / (double)n;
    if (glecma_realm_live_count(agent) != n) {
      measure_setup_failed("the count of realms");
    }
    glecma_scope_close(agent);
    measure_world_close(&w);
  }
  MeasureFigure f = measure_figure(ns, repeats(), (double)n);
  printf("realms n=%-6u create one: %.0f ns (median %.0f, spread %.1f%%), %.0f heap bytes and %.1f objects each\n", n,
      f.best, f.median, f.spread, bytes_per, objects_per);
}

static void measure_bindings(uint32_t n) {
  double ns[MEASURE_REPEATS];
  for (int r = 0; r < repeats(); r++) {
    MeasureWorld w;
    GLECMA_Agent * agent = NULL;
    open_agent(&w, &agent);
    GLECMA_Handle env, one;
    if (glecma_env_new_declarative(agent, GLECMA_NO_HANDLE, &env, NULL) != GLECMA_OK ||
        glecma_handle_new(agent, glecma_number_from_int32(1), &one, NULL) != GLECMA_OK) {
      measure_setup_failed("a declarative record");
    }
    double start = measure_now_ns();
    uint64_t sink = 0;
    for (uint32_t i = 0; i < n; i++) {
      /* The name's key is made in the loop, in a scope of its own (a scope
       * holds at most `handles` handles), so the figure includes it. */
      char text[24];
      int len = snprintf(text, sizeof(text), "b%u", i);
      GLECMA_Handle name;
      if (glecma_scope_open(agent, NULL) != GLECMA_OK ||
          glecma_key_from_latin1(agent, (const uint8_t *)text, (size_t)len, &name, NULL) != GLECMA_OK) {
        measure_setup_failed("a name");
      }
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      if (glecma_outcome_prepare(agent, &o, NULL) != GLECMA_OK ||
          glecma_env_create_mutable_binding(agent, env, name, false, &o, NULL) != GLECMA_OK) {
        measure_setup_failed("a binding");
      }
      if (glecma_outcome_prepare(agent, &o, NULL) != GLECMA_OK ||
          glecma_env_initialize_binding(agent, env, name, one, &o, NULL) != GLECMA_OK) {
        measure_setup_failed("an initialization");
      }
      if (glecma_outcome_prepare(agent, &o, NULL) != GLECMA_OK ||
          glecma_env_get_binding_value(agent, env, name, true, &o, NULL) != GLECMA_OK || o.completion != GLECMA_DONE) {
        measure_setup_failed("a read");
      }
      sink++;
      glecma_scope_close(agent);
    }
    ns[r] = measure_now_ns() - start;
    if (glecma_env_binding_count(agent, env) != n || sink == 0) {
      measure_setup_failed("the count of bindings");
    }
    glecma_scope_close(agent);
    measure_world_close(&w);
  }
  MeasureFigure f = measure_figure(ns, repeats(), (double)n);
  printf("bindings n=%-7u key, create, initialize and read one: %.0f ns (median %.0f, spread %.1f%%)\n", n, f.best, f.median,
      f.spread);
}

int main(int argc, char ** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else {
      fprintf(stderr, "realms: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  printf("lang-ecmascript %s, realms and environments measurement, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");
  double cal[MEASURE_REPEATS];
  uint64_t sink = 0;
  uint64_t steps = smoke ? 1000000ull : 200000000ull;
  for (int r = 0; r < repeats(); r++) {
    sink ^= measure_calibration(steps, &cal[r]);
  }
  MeasureFigure fc = measure_figure(cal, repeats(), (double)steps);
  printf("calibration-xorshift best %.2f ns/step  median %.2f  spread %.1f%%\n", fc.best, fc.median, fc.spread);
  if (smoke) {
    measure_realms(10);
    measure_bindings(100);
  } else {
    measure_realms(1);
    measure_realms(100);
    measure_realms(1000);
    measure_bindings(1000);
    measure_bindings(100000);
  }
  printf("(sink %llx)\n", (unsigned long long)sink);
  return 0;
}
