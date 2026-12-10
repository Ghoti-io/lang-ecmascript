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
 * What the object model's storage costs, measured:
 *
 * - the transition table per entry: the bytes of the weak array per live
 *   child, and the collection time it adds per child, against one weak cell
 *   per child held in a slot array (the other way to hold children weakly),
 *   and the time a collection takes to clear and report children that died;
 * - a shape, a property table entry, and an accessor pair, in heap bytes;
 * - the bytes per property of an object in shape form and in the dictionary
 *   form, for objects that share their shape, which is where the
 *   object_properties default and the property threshold are read from.
 *
 *   object_shapes           every measurement, repeated
 *   object_shapes --smoke   one small population, every measurement once
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "agent/agent.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/object_internal.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/type.h>

#include <stddef.h>

static bool smoke = false;

static int repeats(void) {
  return smoke ? 1 : MEASURE_REPEATS;
}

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

static uint64_t cell_bytes(uint64_t payload) {
  return (GRHEAP_HEADER_BYTES + payload + 1u + 15u) / 16u * 16u;
}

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

static GLECMA_Value word(World * w, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_handle_get(w->agent, h, &v) != GLECMA_OK) {
    measure_setup_failed("a handle");
  }
  return v;
}

static GLECMA_Value key(World * w, const char * prefix, uint64_t i) {
  char text[32];
  int len = snprintf(text, sizeof(text), "%s%llu", prefix, (unsigned long long)i);
  GLECMA_Handle h;
  if (glecma_key_from_latin1(w->agent, (const uint8_t *)text, (size_t)len, &h, NULL) != GLECMA_OK) {
    measure_setup_failed("a key");
  }
  return word(w, h);
}

static void set_thresholds(World * w, uint32_t dictionary, uint32_t fanout) {
  GLECMA_ShapeThresholds t = {dictionary, fanout, GLECMA_OBJECT_INLINE_SLOTS};
  if (glecma_agent_set_shape_thresholds(w->agent, &t) != GLECMA_OK) {
    measure_setup_failed("the thresholds");
  }
}

/* Adds data property `k` (a key word) holding `v` to the object in `o`. */
static void add(World * w, GLECMA_Handle o, GLECMA_Value k, int32_t v) {
  if (glecma_scope_open(w->agent, NULL) != GLECMA_OK) {
    measure_setup_failed("a scope");
  }
  GLECMA_Handle kh, vh;
  bool ok = false;
  if (glecma_handle_new(w->agent, k, &kh, NULL) != GLECMA_OK ||
      glecma_handle_new(w->agent, glecma_number_from_int32(v), &vh, NULL) != GLECMA_OK) {
    measure_setup_failed("a handle");
  }
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      true, true, true, vh, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  if (glecma_object_define_own_property(w->agent, o, kh, &d, &ok, NULL) != GLECMA_OK || !ok) {
    measure_setup_failed("a define");
  }
  glecma_scope_close(w->agent);
}

/* N objects made from one prototype, each with a key of its own: N children
 * of the prototype's initial shape. Returns the slot array holding them. */
static GLECMA_Handle children(World * w, GLECMA_Handle proto, uint32_t n) {
  GLECMA_Handle keep;
  if (glecma_slots_new(w->agent, n, &keep, NULL) != GLECMA_OK) {
    measure_setup_failed("the slot array");
  }
  for (uint32_t i = 0; i < n; i++) {
    if (glecma_scope_open(w->agent, NULL) != GLECMA_OK) {
      measure_setup_failed("a scope");
    }
    GLECMA_Handle o;
    if (glecma_object_new(w->agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, &o, NULL) != GLECMA_OK) {
      measure_setup_failed("an object");
    }
    add(w, o, key(w, "c", i), 1);
    if (glecma_slots_set(w->agent, keep, i, word(w, o)) != GLECMA_OK) {
      measure_setup_failed("holding an object");
    }
    glecma_scope_close(w->agent);
  }
  return keep;
}

/* ---- One weak cell per entry, for the comparison --------------------------------- */

typedef struct {
  GLECMA_Value target;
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
static const GRHEAP_Type weak_cell_type = GRHEAP_TYPE_INIT_CODEC("object_shapes weak cell", sizeof(WeakCell), NULL,
    NULL, &weak_cell_spec, no_snapshot, no_restore, &glecma_value_codec);

/* ---- The transition table -------------------------------------------------------------- */

static void measure_transitions(uint32_t n) {
  World a;
  world_open(&a);
  set_thresholds(&a, GLECMA_SHAPE_DICTIONARY_PROPERTIES, n + 1u);
  GLECMA_Handle proto, parent;
  if (glecma_object_new(a.agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &proto, NULL) != GLECMA_OK ||
      glecma_object_new(a.agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, &parent, NULL) != GLECMA_OK) {
    measure_setup_failed("the prototype");
  }
  GLECMA_Handle shape;
  if (glecma_handle_new(a.agent, glecma_object_shape_value(word(&a, parent)), &shape, NULL) != GLECMA_OK) {
    measure_setup_failed("the parent shape");
  }
  GLECMA_Handle kids = children(&a, proto, n);
  if (grheap_collect(a.w.heap) != GRHEAP_OK) {
    measure_setup_failed("a collection");
  }
  uint32_t live = 0, capacity = 0;
  glecma_shape_transition_stats(a.agent, word(&a, shape), &live, &capacity);
  double t_table = collect_best(&a);
  uint64_t table = cell_bytes(GLECMA_WEAK_LIST_SLOTS + (uint64_t)capacity * 8u);
  /* The same shapes, held by their objects, with the table cut away: the
   * collection's baseline. */
  GLECMA_Shape * s = glecma_value_cell(word(&a, shape));
  glecma_store(a.agent, s, &s->transitions, GLECMA_UNDEFINED);
  double t_base = collect_best(&a);
  /* One weak cell per child, held in a slot array. */
  GRHEAP_Stats before = measure_stats(&a.w);
  GLECMA_Handle cells;
  if (glecma_slots_new(a.agent, n, &cells, NULL) != GLECMA_OK) {
    measure_setup_failed("the cell array");
  }
  for (uint32_t i = 0; i < n; i++) {
    void * cell = NULL;
    GLECMA_Value o = GLECMA_UNDEFINED;
    if (glecma_alloc(a.agent, &weak_cell_type, sizeof(WeakCell), &cell, NULL) != GLECMA_OK) {
      measure_setup_failed("a weak cell");
    }
    glecma_slots_get(a.agent, kids, i, &o);
    grheap_store_word(a.w.heap, cell, &((WeakCell *)cell)->target, glecma_object_shape_value(o));
    if (glecma_slots_set(a.agent, cells, i, glecma_value_from_cell(GLECMA_TAG_OBJECT, cell)) != GLECMA_OK) {
      measure_setup_failed("holding a weak cell");
    }
  }
  GRHEAP_Stats after = measure_stats(&a.w);
  double t_cells = collect_best(&a);
  world_close(&a);
  printf("transition table, N=%-7u live %u, %u slots\n", n, live, capacity);
  printf("  weak array            %6.1f bytes per child (%llu bytes)\n", (double)table / (double)live,
      (unsigned long long)table);
  printf("  one weak cell each    %6.1f bytes per child\n", (double)(after.live_bytes - before.live_bytes) / (double)n);
  printf("  collection, shapes without a table %.0f ns; with the table %.0f ns (%+.2f ns per child); with the cells "
         "%.0f ns (%+.2f ns per child)\n",
      t_base, t_table, (t_table - t_base) / (double)n, t_cells, (t_cells - t_base) / (double)n);
}

/* N children made and dropped, then one collection that collects them: with
 * the parent's table, whose slots it clears and reports to the table, or
 * with the table cut away. The best over the repeats, each in a world of its
 * own. */
static double dropped_children_best(uint32_t n, bool table) {
  double ns[MEASURE_REPEATS];
  for (int r = 0; r < repeats(); r++) {
    World a;
    world_open(&a);
    set_thresholds(&a, GLECMA_SHAPE_DICTIONARY_PROPERTIES, n + 1u);
    GLECMA_Handle proto, parent, shape;
    if (glecma_object_new(a.agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &proto, NULL) != GLECMA_OK ||
        glecma_object_new(a.agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, &parent, NULL) != GLECMA_OK ||
        glecma_handle_new(a.agent, glecma_object_shape_value(word(&a, parent)), &shape, NULL) != GLECMA_OK ||
        glecma_scope_open(a.agent, NULL) != GLECMA_OK) {
      measure_setup_failed("the prototype");
    }
    (void)children(&a, proto, n);
    if (!table) {
      GLECMA_Shape * s = glecma_value_cell(word(&a, shape));
      glecma_store(a.agent, s, &s->transitions, GLECMA_UNDEFINED);
    }
    glecma_scope_close(a.agent);
    double start = measure_now_ns();
    if (grheap_collect(a.w.heap) != GRHEAP_OK) {
      measure_setup_failed("a collection");
    }
    ns[r] = measure_now_ns() - start;
    world_close(&a);
  }
  return measure_figure(ns, repeats(), 1.0).best;
}

/* What dying children cost the table: the collection with the table less
 * the one without, per child, which is the clearing and the cleared report. */
static void measure_transitions_dropped(uint32_t n) {
  double t_table = dropped_children_best(n, true);
  double t_base = dropped_children_best(n, false);
  printf("transition table, N=%-7u dropped: collection with the table %.0f ns, without %.0f ns (%+.2f ns per cleared "
         "child)\n",
      n, t_table, t_base, (t_table - t_base) / (double)n);
}

/* ---- Bytes per property in each form ------------------------------------------------- */

static void measure_forms(uint32_t objects, uint32_t properties) {
  double per[2];
  for (int dict = 0; dict < 2; dict++) {
    World a;
    world_open(&a);
    set_thresholds(&a, dict ? 0u : properties + 1u, GLECMA_SHAPE_TRANSITION_FANOUT);
    GLECMA_Handle keep;
    if (glecma_slots_new(a.agent, objects, &keep, NULL) != GLECMA_OK) {
      measure_setup_failed("the slot array");
    }
    GLECMA_Handle keys;
    if (glecma_slots_new(a.agent, properties, &keys, NULL) != GLECMA_OK) {
      measure_setup_failed("the keys");
    }
    for (uint32_t p = 0; p < properties; p++) {
      glecma_slots_set(a.agent, keys, p, key(&a, "p", p));
    }
    if (grheap_collect(a.w.heap) != GRHEAP_OK) {
      measure_setup_failed("a collection");
    }
    GRHEAP_Stats before = measure_stats(&a.w);
    for (uint32_t i = 0; i < objects; i++) {
      if (glecma_scope_open(a.agent, NULL) != GLECMA_OK) {
        measure_setup_failed("a scope");
      }
      GLECMA_Handle o;
      if (glecma_object_new(a.agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &o, NULL) != GLECMA_OK) {
        measure_setup_failed("an object");
      }
      for (uint32_t p = 0; p < properties; p++) {
        GLECMA_Value k = GLECMA_UNDEFINED;
        glecma_slots_get(a.agent, keys, p, &k);
        add(&a, o, k, (int32_t)p);
      }
      glecma_slots_set(a.agent, keep, i, word(&a, o));
      glecma_scope_close(a.agent);
    }
    if (grheap_collect(a.w.heap) != GRHEAP_OK) {
      measure_setup_failed("a collection");
    }
    GRHEAP_Stats after = measure_stats(&a.w);
    per[dict] = (double)(after.live_bytes - before.live_bytes) / (double)objects / (double)properties;
    world_close(&a);
  }
  printf("forms, %u objects of %u properties: shape form %.1f bytes per property, dictionary %.1f (x%.2f)\n", objects,
      properties, per[0], per[1], per[1] / per[0]);
}

int main(int argc, char ** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else {
      fprintf(stderr, "object_shapes: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  printf("lang-ecmascript %s, object storage measurement, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");
  double cal[MEASURE_REPEATS];
  uint64_t sink = 0;
  uint64_t steps = smoke ? 1000000ull : 200000000ull;
  for (int r = 0; r < repeats(); r++) {
    sink ^= measure_calibration(steps, &cal[r]);
  }
  MeasureFigure fc = measure_figure(cal, repeats(), (double)steps);
  printf("calibration-xorshift best %.2f ns/step  median %.2f  spread %.1f%%\n", fc.best, fc.median, fc.spread);
  printf("heap cells: shape %llu bytes, accessor pair %llu, object header %llu (+8 per inline slot), "
         "property table %llu + 12 per entry (+8 hashed)\n",
      (unsigned long long)cell_bytes(sizeof(GLECMA_Shape)), (unsigned long long)cell_bytes(sizeof(GLECMA_AccessorPair)),
      (unsigned long long)cell_bytes(GLECMA_OBJECT_HEADER), (unsigned long long)cell_bytes(GLECMA_PTABLE_KEYS));
  if (smoke) {
    measure_transitions(64);
    measure_transitions_dropped(64);
    measure_forms(64, 8);
  } else {
    measure_transitions(64);
    measure_transitions(1000);
    measure_transitions(64000);
    measure_transitions_dropped(64);
    measure_transitions_dropped(1000);
    measure_transitions_dropped(64000);
    measure_forms(10000, 4);
    measure_forms(10000, 16);
    measure_forms(2000, 128);
  }
  printf("(sink %llx)\n", (unsigned long long)sink);
  return 0;
}
