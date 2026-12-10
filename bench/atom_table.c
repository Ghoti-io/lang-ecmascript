/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Math.
 *
 * Ghoti.io Math is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Math is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * The atom table's cost per entry, against the alternative it replaced: one
 * weak cell per atom.
 *
 * For each population of N held names it records:
 *   - the bytes the engine's table takes per live atom (the weak array and
 *     its hash index, whole cells, headers and rounding included), right
 *     after a build (the table at its emptiest) and with the table full;
 *   - the bytes one weak cell per atom takes (the heap's own cell bytes of a
 *     cell holding one weak slot, and the eight-byte reference to it a table
 *     of cells needs);
 *   - the time a full collection takes with the N names held by each, less
 *     the time with the N names held and no table at all, per atom: what the
 *     collector pays to judge the weak slots;
 *   - the time a collection takes that clears N atoms' slots (and reports
 *     them to the table's `cleared` function) less one that collects N plain
 *     strings, per atom, and the time to count N held atoms.
 * Every time is the best of nine repeats beside the calibration of the same
 * run. The heap's collector, not the engine, does the weak work, so the
 * figures are scoped to the runtime-heap version the engine is built against.
 *
 *   atom_table           the full workload (N = 1,000, 64,000 and 1,000,000)
 *   atom_table --smoke   one small population, every measurement once
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "agent/agent.h"
#include "heap/heap.h"
#include "key/key.h"
#include "string/str.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/type.h>

#include <stddef.h>

static bool smoke = false;

static int repeats(void) {
  return smoke ? 1 : MEASURE_REPEATS;
}

/* A world with an agent: the measure world, attached. */
typedef struct {
  MeasureWorld w;
  GLECMA_Agent * agent;
} World;

static void world_open(World * w) {
  measure_world_open(&w->w, UINT64_C(1) << 40); /* nothing collects but the harness */
  if (glecma_agent_attach(w->w.ctx, NULL, &w->agent) != GLECMA_OK || glecma_scope_open(w->agent, NULL) != GLECMA_OK) {
    measure_setup_failed("an agent");
  }
}

static void world_close(World * w) {
  glecma_scope_close(w->agent);
  measure_world_close(&w->w);
}

static void name_of(uint64_t i, uint8_t name[24], size_t * n) {
  /* "n" and the decimal digits: a population of distinct short names, as a
   * program's identifiers are. */
  char text[24];
  int len = snprintf(text, sizeof(text), "n%llu", (unsigned long long)i);
  memcpy(name, text, (size_t)len);
  *n = (size_t)len;
}

/* N names held in a slot array: as atoms (`atoms` true), or as plain strings. */
static GLECMA_Handle hold_names(World * w, uint32_t n, bool atoms) {
  GLECMA_Handle keep;
  if (glecma_slots_new(w->agent, n, &keep, NULL) != GLECMA_OK) {
    measure_setup_failed("the slot array");
  }
  for (uint32_t i = 0; i < n; i++) {
    uint8_t name[24];
    size_t len;
    name_of(i, name, &len);
    GLECMA_Handle h;
    GLECMA_Value v;
    if (glecma_scope_open(w->agent, NULL) != GLECMA_OK ||
        (atoms ? glecma_atom_from_latin1(w->agent, name, len, &h, NULL)
               : glecma_string_from_latin1(w->agent, name, len, &h, NULL)) != GLECMA_OK ||
        glecma_handle_get(w->agent, h, &v) != GLECMA_OK || glecma_slots_set(w->agent, keep, i, v) != GLECMA_OK) {
      measure_setup_failed("a name");
    }
    glecma_scope_close(w->agent);
  }
  return keep;
}

/* The heap's cell for a payload: header, payload and the pad byte, rounded to
 * sixteen bytes, as the heap's statistics count it. */
static uint64_t cell_bytes(uint64_t payload) {
  return (GRHEAP_HEADER_BYTES + payload + 1u + 15u) / 16u * 16u;
}

/* The best collection time over the repeats. */
static double collect_best(World * w) {
  double ns[MEASURE_REPEATS];
  for (int r = 0; r < repeats(); r++) {
    double start = measure_now_ns();
    if (grheap_collect(w->w.heap) != GRHEAP_OK) {
      measure_setup_failed("a collection");
    }
    ns[r] = measure_now_ns() - start;
  }
  return measure_figure(ns, repeats(), 1.0).best;
}

/* ---- One weak cell per entry ----------------------------------------------- */

typedef struct {
  GLECMA_Value target; /* weak, encoded */
} WeakCell;

static GRHEAP_Result no_snapshot(GRCORE_Context * c, void * p, GRHEAP_ImageWriter * wr) {
  (void)c;
  (void)p;
  (void)wr;
  return GRHEAP_OK;
}

static GRHEAP_Result no_restore(GRCORE_Context * c, void * p, GRHEAP_ImageReader * rd, void * u) {
  (void)c;
  (void)p;
  (void)rd;
  (void)u;
  return GRHEAP_OK;
}

static const GRHEAP_WeakSpec weak_cell_spec = {GRHEAP_WEAK_CELL, offsetof(WeakCell, target), 0, 0, true, NULL};
static const GRHEAP_Type weak_cell_type = GRHEAP_TYPE_INIT_CODEC("atom_table weak cell", sizeof(WeakCell), NULL,
    NULL, &weak_cell_spec, no_snapshot, no_restore, &glecma_value_codec);

/* N weak cells, each naming one of the held strings, held in a slot array. */
static void hold_cells(World * w, GLECMA_Handle names, uint32_t n) {
  GLECMA_Handle cells;
  if (glecma_slots_new(w->agent, n, &cells, NULL) != GLECMA_OK) {
    measure_setup_failed("the cell array");
  }
  for (uint32_t i = 0; i < n; i++) {
    void * cell = NULL;
    GLECMA_Value target;
    if (glecma_alloc(w->agent, &weak_cell_type, sizeof(WeakCell), &cell, NULL) != GLECMA_OK) {
      measure_setup_failed("a weak cell");
    }
    /* The allocation was a GC point; nothing collects in this world but the
     * harness, so the cell and the names stay where they are. */
    glecma_slots_get(w->agent, names, i, &target);
    grheap_store_word(w->w.heap, cell, &((WeakCell *)cell)->target, target);
    if (glecma_slots_set(w->agent, cells, i, glecma_value_from_cell(GLECMA_TAG_OBJECT, cell)) != GLECMA_OK) {
      measure_setup_failed("holding a weak cell");
    }
  }
}

/* ---- The measurement ---------------------------------------------------------- */

static void measure(uint32_t n) {
  /* No table: the names alone, the baseline of the collection time. */
  World base;
  world_open(&base);
  (void)hold_names(&base, n, false);
  double t_base = collect_best(&base);
  world_close(&base);

  /* The engine's table. */
  World a;
  world_open(&a);
  (void)hold_names(&a, n, true);
  double t_table = collect_best(&a);
  GLECMA_AtomTableStats st;
  glecma_atom_table_stats(a.agent, &st);
  uint64_t live = glecma_atom_count(a.agent);
  uint64_t table = cell_bytes(st.table_bytes) + cell_bytes(st.index_bytes);
  /* At its emptiest, just after a build, the table holds `live` atoms in
   * 2 x live + 2 slots rounded up to a power of two; full, it holds one per
   * slot. The figures bound the cost between them. */
  double emptiest = (double)table / (double)live;
  double full = (double)(cell_bytes(8u + (uint64_t)st.capacity * 8u) + cell_bytes(8u + (uint64_t)st.buckets * 8u)) /
                (double)st.capacity;
  world_close(&a);

  /* One weak cell per atom, and a table of references to the cells. */
  World c;
  world_open(&c);
  GLECMA_Handle names = hold_names(&c, n, false);
  GRHEAP_Stats before = measure_stats(&c.w);
  hold_cells(&c, names, n);
  GRHEAP_Stats after = measure_stats(&c.w);
  double t_cells = collect_best(&c);
  double cells = (double)(after.live_bytes - before.live_bytes) / (double)n;
  world_close(&c);

  printf("N=%-8u live atoms %llu, table %u slots, index %u buckets\n", n, (unsigned long long)live, st.capacity,
      st.buckets);
  printf("  weak array + index    %6.1f bytes per atom as measured (%llu bytes), %5.1f when full\n", emptiest,
      (unsigned long long)table, full);
  printf("  one weak cell each    %6.1f bytes per atom (cell and its reference in a slot array)\n", cells);
  printf("  collection, names alone %.0f ns; with the table %.0f ns (+%.2f ns per atom); with the cells %.0f ns "
         "(+%.2f ns per atom)\n",
      t_base, t_table, (t_table - t_base) / (double)n, t_cells, (t_cells - t_base) / (double)n);
}

/* N names made and dropped (as atoms, or as plain strings), then one
 * collection, which collects them and, for the atoms, clears their slots and
 * reports them to the table: the best over the repeats, each on fresh
 * garbage. */
static double collect_dropped_best(World * w, uint32_t n, bool atoms) {
  double ns[MEASURE_REPEATS];
  for (int r = 0; r < repeats(); r++) {
    if (glecma_scope_open(w->agent, NULL) != GLECMA_OK) {
      measure_setup_failed("a scope");
    }
    for (uint32_t i = 0; i < n; i++) {
      uint8_t name[24];
      size_t len;
      name_of((uint64_t)r * n + i + 1000000000u, name, &len);
      GLECMA_Handle h;
      if (glecma_scope_open(w->agent, NULL) != GLECMA_OK ||
          (atoms ? glecma_atom_from_latin1(w->agent, name, len, &h, NULL)
                 : glecma_string_from_latin1(w->agent, name, len, &h, NULL)) != GLECMA_OK) {
        measure_setup_failed("a dropped name");
      }
      glecma_scope_close(w->agent);
    }
    glecma_scope_close(w->agent);
    double start = measure_now_ns();
    if (grheap_collect(w->w.heap) != GRHEAP_OK) {
      measure_setup_failed("a collection");
    }
    ns[r] = measure_now_ns() - start;
  }
  return measure_figure(ns, repeats(), 1.0).best;
}

/* The cost of what dies: a collection that clears N atoms' slots (and reports
 * them to the table) against one that collects N plain strings, per atom; and
 * what counting the atoms costs with N held. */
static void measure_cleared(uint32_t n) {
  World s;
  world_open(&s);
  double t_strings = collect_dropped_best(&s, n, false);
  world_close(&s);
  World a;
  world_open(&a);
  (void)hold_names(&a, n, true);
  double t_atoms = collect_dropped_best(&a, n, true);
  double cnt[MEASURE_REPEATS];
  uint64_t total = 0;
  for (int r = 0; r < repeats(); r++) {
    double start = measure_now_ns();
    for (int k = 0; k < 1000; k++) {
      total += glecma_atom_count(a.agent);
    }
    cnt[r] = measure_now_ns() - start;
  }
  MeasureFigure fcount = measure_figure(cnt, repeats(), 1000.0);
  world_close(&a);
  printf("N=%-8u dropped: collection clearing N atoms %.0f ns, N plain strings %.0f ns (%+.2f ns per cleared atom); "
         "counting %llu held atoms %.1f ns\n",
      n, t_atoms, t_strings, (t_atoms - t_strings) / (double)n, (unsigned long long)(total / (1000u * (uint64_t)repeats())),
      fcount.best);
}

int main(int argc, char ** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else {
      fprintf(stderr, "atom_table: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  printf("lang-ecmascript %s, atom-table measurement, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");
  double cal[MEASURE_REPEATS];
  uint64_t sink = 0;
  uint64_t steps = smoke ? 1000000ull : 200000000ull;
  for (int r = 0; r < repeats(); r++) {
    sink ^= measure_calibration(steps, &cal[r]);
  }
  MeasureFigure fc = measure_figure(cal, repeats(), (double)steps);
  printf("calibration-xorshift best %.2f ns/step  median %.2f  spread %.1f%%\n", fc.best, fc.median, fc.spread);
  if (smoke) {
    measure(256);
    measure_cleared(256);
  } else {
    measure(1000);
    measure(64000);
    measure(1000000);
    measure_cleared(1000);
    measure_cleared(64000);
    measure_cleared(1000000);
  }
  printf("(sink %llx)\n", (unsigned long long)sink);
  return 0;
}
