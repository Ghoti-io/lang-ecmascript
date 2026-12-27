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
 * The representation-measurement harness's shared parts: the clock, the
 * repeat-and-report rule of the benchmark set (best, median and spread over
 * a fixed number of repeats, beside the calibration figure of the same run),
 * a deterministic generator, and a host world (a group, a context and its
 * heap) a measurement allocates in. The value-word candidates are measured
 * with it (bench/value_word.c), and the string representations are measured
 * with the same parts.
 *
 * Everything here is static to the program that includes it.
 */

#ifndef GHOTI_IO_GLECMA_BENCH_MEASURE_H
#define GHOTI_IO_GLECMA_BENCH_MEASURE_H

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/options.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/options.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MEASURE_REPEATS 9

/* A measurement that cannot set itself up must not report a short, fast run. */
static inline _Noreturn void measure_setup_failed(const char * what) {
  fprintf(stderr, "measure: setup failed: %s\n", what);
  abort();
}

static inline double measure_now_ns(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return 0.0;
  }
  return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* splitmix64: the generator every population is drawn from, so a figure can be
 * taken again from the same population. */
static inline uint64_t measure_next(uint64_t * state) {
  uint64_t z = (*state += 0x9E3779B97F4A7C15ull);
  z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
  z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
  return z ^ (z >> 31);
}

/* A double in [0, 1) from 53 random bits. */
static inline double measure_unit(uint64_t * state) {
  return (double)(measure_next(state) >> 11) * (1.0 / 9007199254740992.0);
}

/* The calibration: a serial xorshift64 chain, the benchmark set's, so a
 * figure here reads against the same machine figure as one there. */
static inline uint64_t measure_calibration(uint64_t iterations, double * elapsed) {
  uint64_t x = 0x9E3779B97F4A7C15ull;
  double start = measure_now_ns();
  for (uint64_t i = 0; i < iterations; i++) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
  }
  *elapsed = measure_now_ns() - start;
  return x;
}

static inline int measure_compare_double(const void * a, const void * b) {
  double x = *(const double *)a;
  double y = *(const double *)b;
  return (x > y) - (x < y);
}

typedef struct {
  double best;   /* per unit */
  double median; /* per unit */
  double spread; /* (slowest - fastest) / median, percent */
} MeasureFigure;

/* Sorts `ns` (one entry per repeat, each for `units` units) into a figure. */
static inline MeasureFigure measure_figure(double * ns, int repeats, double units) {
  qsort(ns, (size_t)repeats, sizeof(ns[0]), measure_compare_double);
  MeasureFigure f;
  f.best = ns[0] / units;
  f.median = ns[repeats / 2] / units;
  f.spread = ns[repeats / 2] > 0.0 ? (ns[repeats - 1] - ns[0]) / ns[repeats / 2] * 100.0 : 0.0;
  if (!(f.best > 0.0)) {
    measure_setup_failed("a repeat measured no time; the clock is unusable");
  }
  return f;
}

/* As measure_figure(), for entries that are each the difference of two timed
 * stretches, which is what one costs over the other. Noise makes such a
 * difference zero or negative where the two are close (a few entries, one
 * repeat), so no sign is asked of it. `best` is the least. */
static inline MeasureFigure measure_difference(double * ns, int repeats, double units) {
  qsort(ns, (size_t)repeats, sizeof(ns[0]), measure_compare_double);
  MeasureFigure f;
  f.best = ns[0] / units;
  f.median = ns[repeats / 2] / units;
  const double size = ns[repeats / 2] < 0.0 ? -ns[repeats / 2] : ns[repeats / 2];
  f.spread = size > 0.0 ? (ns[repeats - 1] - ns[0]) / size * 100.0 : 0.0;
  return f;
}

/* A host world: what the engine's fixture makes, without the engine. */
typedef struct {
  GRCORE_Group * group;
  GRCORE_Context * ctx;
  GRHEAP_Heap * heap;
} MeasureWorld;

/* `tune`, when not NULL, sets engine options on the context's options before
 * the context is made (a world whose option is not the default). */
static inline void measure_world_open_tuned(MeasureWorld * w, uint64_t gc_threshold, void (*tune)(GRCORE_Options *)) {
  memset(w, 0, sizeof(*w));
  GRCORE_Options * o = NULL;
  if (grcore_group_create(NULL, NULL, &w->group) != GRCORE_OK || grcore_options_create(NULL, &o) != GRCORE_OK) {
    measure_setup_failed("a group and options");
  }
  if (tune != NULL) {
    tune(o);
  }
  if (grcore_context_create(w->group, o, &w->ctx) != GRCORE_OK) {
    measure_setup_failed("a group and a context");
  }
  grcore_options_destroy(o);
  GRHEAP_Options * h = NULL;
  if (grheap_options_create(NULL, &h) != GRHEAP_OK) {
    measure_setup_failed("heap options");
  }
  grheap_options_set_gc_threshold(h, gc_threshold);
  grheap_options_set_torture(h, false);
  grheap_options_set_verify(h, GRHEAP_VERIFY_OFF);
  grheap_options_set_mark_torture(h, GRHEAP_MARK_TORTURE_OFF);
  if (grheap_heap_create(w->ctx, h, &w->heap) != GRHEAP_OK) {
    measure_setup_failed("a heap");
  }
  grheap_options_destroy(h);
}

static inline void measure_world_open(MeasureWorld * w, uint64_t gc_threshold) {
  measure_world_open_tuned(w, gc_threshold, NULL);
}

static inline void measure_world_close(MeasureWorld * w) {
  if (grcore_context_destroy(w->ctx) != GRCORE_OK || grcore_group_destroy(w->group) != GRCORE_OK) {
    measure_setup_failed("tearing the world down");
  }
}

static inline GRHEAP_Stats measure_stats(const MeasureWorld * w) {
  GRHEAP_Stats s;
  if (grheap_stats(w->heap, &s) != GRHEAP_OK) {
    measure_setup_failed("heap statistics");
  }
  return s;
}

#endif /* GHOTI_IO_GLECMA_BENCH_MEASURE_H */
