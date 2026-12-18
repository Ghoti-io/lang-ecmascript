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
 * The kernel measurements (documentation/design.md, "The poll interval and the fuel per work unit"): the time of a
 * string kernel's work per code unit in each form pairing, the time of one runtime poll taken by a kernel call, and
 * from them the time between polls at the fixed interval and the fuel per work unit.
 *
 *   kernels          the figures
 *   kernels --smoke  a small operand, once
 */

#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "agent/agent.h"
#include "agent/agent_internal.h"
#include "interp/interp.h"
#include "interp/kernel.h"
#include "realm/realm.h"
#include "string/str.h"
#include "unit/records.h"
#include "unit/unit.h"

#include <ghoti.io/runtime-core/b/run.h>

static bool smoke = false;

static bool no_poll(void * context, uint64_t units) {
  (void)context;
  (void)units;
  return true;
}

static GLECMA_Handle make_string(GLECMA_Agent * agent, size_t n, bool wide) {
  GLECMA_Handle h;
  if (wide) {
    uint16_t * u = malloc(n * sizeof(uint16_t));
    for (size_t i = 0; i < n; i++) {
      u[i] = (uint16_t)(i + 1 == n ? 0x4E00u : 'a');
    }
    if (glecma_string_from_utf16(agent, u, n, &h, NULL) != GLECMA_OK) {
      measure_setup_failed("a wide string");
    }
    free(u);
  } else {
    uint8_t * u = malloc(n);
    memset(u, 'a', n);
    if (glecma_string_from_latin1(agent, u, n, &h, NULL) != GLECMA_OK) {
      measure_setup_failed("a narrow string");
    }
    free(u);
  }
  return h;
}

/* One repeat of `what` (0 compare, 1 equal, 2 concat) over `count` operations of `n` units each, in ns per unit. */
static double time_kernel(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b, int what, int count, size_t n,
    bool polled) {
  GLECMA_StringPoll poll = {no_poll, NULL, false};
  double start = measure_now_ns();
  for (int i = 0; i < count; i++) {
    int order;
    bool equal;
    GLECMA_Handle out;
    GLECMA_Result r = GLECMA_OK;
    if (what == 0) {
      r = glecma_string_compare_polled(agent, a, b, &order, polled ? &poll : NULL, NULL);
    } else if (what == 1) {
      r = glecma_string_equal_polled(agent, a, b, &equal, polled ? &poll : NULL, NULL);
    } else {
      r = glecma_string_concat_polled(agent, a, b, &out, polled ? &poll : NULL, NULL);
      glecma_handle_drop_last(agent);
    }
    if (r != GLECMA_OK) {
      measure_setup_failed("a string operation");
    }
  }
  return (measure_now_ns() - start) / ((double)count * (double)n);
}

int main(int argc, char ** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    }
  }
  MeasureWorld w;
  GLECMA_Agent * agent = NULL;
  measure_world_open(&w, UINT64_C(1) << 40);
  if (glecma_agent_attach(w.ctx, NULL, &agent) != GLECMA_OK || glecma_scope_open(agent, NULL) != GLECMA_OK) {
    measure_setup_failed("an agent");
  }
  size_t n = smoke ? 8192u : 1u << 20;
  int count = smoke ? 1 : 16;
  int repeats = smoke ? 1 : MEASURE_REPEATS;
  GLECMA_Handle narrow_a = make_string(agent, n, false), narrow_b = make_string(agent, n, false);
  GLECMA_Handle wide_a = make_string(agent, n, true), wide_b = make_string(agent, n, true);
  struct {
    const char * name;
    GLECMA_Handle a, b;
  } forms[] = {{"latin1/latin1", narrow_a, narrow_b}, {"latin1/utf16", narrow_a, wide_b}, {"utf16/utf16", wide_a, wide_b}};
  const char * ops[] = {"compare", "equal", "concat"};
  double worst = 0.0, best = 1e9;
  printf("kernels: operand %zu code units, %d operations a repeat, %d repeats\n", n, count, repeats);
  for (int op = 0; op < 3; op++) {
    for (int f = 0; f < 3; f++) {
      double ns[MEASURE_REPEATS], nsp[MEASURE_REPEATS];
      for (int r = 0; r < repeats; r++) {
        ns[r] = time_kernel(agent, forms[f].a, forms[f].b, op, count, n, false);
        nsp[r] = time_kernel(agent, forms[f].a, forms[f].b, op, count, n, true);
      }
      MeasureFigure fg = measure_figure(ns, repeats, 1.0), fp = measure_figure(nsp, repeats, 1.0);
      printf("  %-7s %-14s %7.3f ns/unit best, %7.3f median; with the work callback every %u units: %7.3f best\n",
          ops[op], forms[f].name, fg.best, fg.median, GLECMA_STRING_WORK_CHUNK, fp.best);
      if (fg.median > worst) {
        worst = fg.median;
      }
      if (fg.best < best) {
        best = fg.best;
      }
    }
  }
  printf("kernels: a poll interval of %u units is %.2f us at the slowest figure and %.2f us at the fastest\n",
      GLECMA_KERNEL_POLL_INTERVAL, worst * GLECMA_KERNEL_POLL_INTERVAL / 1000.0,
      best * GLECMA_KERNEL_POLL_INTERVAL / 1000.0);
  glecma_scope_close(agent);
  measure_world_close(&w);
  return 0;
}
