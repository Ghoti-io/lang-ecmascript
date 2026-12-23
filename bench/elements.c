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
 * What indexed elements cost, measured:
 *
 * - index masking: the time of an element read through the layer
 *   (find, then the value) and through [[Get]], in a context with the
 *   masking policy on and in one of the same group with it off, over the
 *   same object and the same random indices; the difference is what
 *   masking costs a read;
 * - the same difference for a buffer: a read of a Float64Array's element, and
 *   of eight bytes of a DataView at an odd offset, each with its look at the
 *   view, which every read by a script takes;
 * - the bytes per element of each form: a packed vector, a holey one (every
 *   other index), and a map (indices spread over the whole range), as the
 *   heap counts them once the stores grown out of are collected;
 * - the time per element of filling each form, store growth included.
 *
 *   elements           every measurement, repeated
 *   elements --smoke   one small population, every measurement once
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "agent/agent.h"
#include "buffer/element.h"
#include "key/key.h"
#include "object/buffer_object.h"
#include "object/elements.h"
#include "object/object.h"
#include "object/view_object.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/b/masking.h>

static bool smoke = false;

static int repeats(void) {
  return smoke ? 1 : MEASURE_REPEATS;
}

/* Two contexts of one group, the second with index masking off, each with a
 * heap that collects only when the harness asks and an agent. */
typedef struct {
  GRCORE_Group * group;
  GRCORE_Context * ctx[2];
  GRHEAP_Heap * heap[2];
  GLECMA_Agent * agent[2];
} Worlds;

static void worlds_open(Worlds * w) {
  memset(w, 0, sizeof(*w));
  if (grcore_group_create(NULL, NULL, &w->group) != GRCORE_OK) {
    measure_setup_failed("a group");
  }
  for (int i = 0; i < 2; i++) {
    GRCORE_Options * o = NULL;
    if (grcore_options_create(NULL, &o) != GRCORE_OK ||
        (i == 1 && grcore_options_set_index_masking(o, false) != GRCORE_OK) ||
        grcore_context_create(w->group, o, &w->ctx[i]) != GRCORE_OK) {
      measure_setup_failed("a context");
    }
    grcore_options_destroy(o);
    GRHEAP_Options * h = NULL;
    if (grheap_options_create(NULL, &h) != GRHEAP_OK) {
      measure_setup_failed("heap options");
    }
    grheap_options_set_gc_threshold(h, UINT64_C(1) << 40);
    grheap_options_set_torture(h, false);
    grheap_options_set_verify(h, GRHEAP_VERIFY_OFF);
    grheap_options_set_mark_torture(h, GRHEAP_MARK_TORTURE_OFF);
    if (grheap_heap_create(w->ctx[i], h, &w->heap[i]) != GRHEAP_OK) {
      measure_setup_failed("a heap");
    }
    grheap_options_destroy(h);
    if (glecma_agent_attach(w->ctx[i], NULL, &w->agent[i]) != GLECMA_OK ||
        glecma_scope_open(w->agent[i], NULL) != GLECMA_OK) {
      measure_setup_failed("an agent");
    }
  }
  if (!grcore_context_index_masking(w->ctx[0]) || grcore_context_index_masking(w->ctx[1])) {
    measure_setup_failed("the masking policy as asked");
  }
}

static void worlds_close(Worlds * w) {
  for (int i = 0; i < 2; i++) {
    glecma_scope_close(w->agent[i]);
    if (grcore_context_destroy(w->ctx[i]) != GRCORE_OK) {
      measure_setup_failed("tearing a context down");
    }
  }
  if (grcore_group_destroy(w->group) != GRCORE_OK) {
    measure_setup_failed("tearing the group down");
  }
}

static GLECMA_Value word(GLECMA_Agent * agent, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, h, &v) != GLECMA_OK) {
    measure_setup_failed("a handle");
  }
  return v;
}

static GLECMA_Handle index_key(GLECMA_Agent * agent, uint64_t index) {
  GLECMA_Handle h;
  if (glecma_key_from_uint64(agent, index, &h, NULL) != GLECMA_OK) {
    measure_setup_failed("a key");
  }
  return h;
}

/* Defines element `index` of the object in `o` as a plain data property. */
static void add(GLECMA_Agent * agent, GLECMA_Handle o, uint64_t index, int32_t v) {
  if (glecma_scope_open(agent, NULL) != GLECMA_OK) {
    measure_setup_failed("a scope");
  }
  GLECMA_Handle vh;
  bool ok = false;
  if (glecma_handle_new(agent, glecma_number_from_int32(v), &vh, NULL) != GLECMA_OK) {
    measure_setup_failed("a handle");
  }
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      true, true, true, vh, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  if (glecma_object_define_own_property(agent, o, index_key(agent, index), &d, &ok, NULL) != GLECMA_OK || !ok) {
    measure_setup_failed("a define");
  }
  glecma_scope_close(agent);
}

static GLECMA_Handle new_object(GLECMA_Agent * agent) {
  GLECMA_Handle h;
  if (glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &h, NULL) != GLECMA_OK) {
    measure_setup_failed("an object");
  }
  return h;
}

/* Masking: `reads` element reads at random indices below `n` of a packed
 * vector of `n`, through the layer and through [[Get]], in each context. */
static void measure_masking(uint32_t n, uint32_t reads) {
  Worlds w;
  worlds_open(&w);
  uint32_t * indices = malloc(sizeof(uint32_t) * reads);
  GLECMA_Handle * keys = malloc(sizeof(GLECMA_Handle) * 64u);
  if (indices == NULL || keys == NULL) {
    measure_setup_failed("the index population");
  }
  uint64_t state = 0x5EED0005u;
  for (uint32_t i = 0; i < reads; i++) {
    indices[i] = (uint32_t)(measure_next(&state) % n);
  }
  double layer[2], get[2];
  uint64_t sink = 0;
  for (int c = 0; c < 2; c++) {
    GLECMA_Agent * agent = w.agent[c];
    GLECMA_Handle o = new_object(agent);
    for (uint32_t i = 0; i < n; i++) {
      add(agent, o, i, (int32_t)i);
    }
    GLECMA_Value ow = word(agent, o);
    if (glecma_elements_form(ow) != GLECMA_ELEMENTS_PACKED) {
      measure_setup_failed("a packed vector");
    }
    double ns[MEASURE_REPEATS];
    for (int r = 0; r < repeats(); r++) {
      double start = measure_now_ns();
      for (uint32_t i = 0; i < reads; i++) {
        GLECMA_ElementFound f = glecma_elements_find(agent, ow, indices[i]);
        sink += glecma_elements_value(ow, &f);
      }
      ns[r] = measure_now_ns() - start;
    }
    layer[c] = measure_figure(ns, repeats(), reads).best;
    /* [[Get]]: 64 keys, cycled, so the key's making is outside the loop. */
    for (uint32_t k = 0; k < 64u; k++) {
      keys[k] = index_key(agent, indices[k]);
    }
    uint32_t gets = reads / 16u;
    for (int r = 0; r < repeats(); r++) {
      double start = measure_now_ns();
      for (uint32_t i = 0; i < gets; i++) {
        if (glecma_scope_open(agent, NULL) != GLECMA_OK) {
          measure_setup_failed("a scope");
        }
        GLECMA_GetResult g;
        if (glecma_object_get(agent, o, keys[i & 63u], o, &g, NULL) != GLECMA_OK) {
          measure_setup_failed("a get");
        }
        sink += word(agent, g.handle);
        glecma_scope_close(agent);
      }
      ns[r] = measure_now_ns() - start;
    }
    get[c] = measure_figure(ns, repeats(), gets).best;
  }
  printf("masking n=%-7u element read through the layer: on %.2f ns, off %.2f ns (%+.2f ns); "
         "through [[Get]]: on %.1f ns, off %.1f ns (%+.1f ns)  (sink %llx)\n",
      n, layer[0], layer[1], layer[0] - layer[1], get[0], get[1], get[0] - get[1], (unsigned long long)sink);
  free(keys);
  free(indices);
  worlds_close(&w);
}

/* Masking of a buffer's bytes: `reads` loads of eight bytes at random elements of a Float64Array of `n`, and of a DataView of
 * the bytes from the second on. */
static void measure_view_masking(uint32_t n, uint32_t reads) {
  Worlds w;
  worlds_open(&w);
  double best[2][2];
  uint64_t sink = 0;
  for (int c = 0; c < 2; c++) {
    GLECMA_Agent * agent = w.agent[c];
    GLECMA_Handle buffer = GLECMA_NO_HANDLE, view[2] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    GLECMA_BlockAnswer answer = GLECMA_BLOCK_REFUSED;
    const uint64_t bytes = ((uint64_t)n + 1u) * 8u;
    if (glecma_array_buffer_create(agent, GLECMA_NO_HANDLE, bytes, GLECMA_BLOCK_FIXED, &buffer, &answer, NULL) != GLECMA_OK ||
        answer != GLECMA_BLOCK_DONE ||
        glecma_typed_array_create(agent, GLECMA_NO_HANDLE, GLECMA_KIND_FLOAT64, buffer, 0, n, &view[0], NULL) != GLECMA_OK ||
        glecma_data_view_create(agent, GLECMA_NO_HANDLE, buffer, 1, bytes - 1u, &view[1], NULL) != GLECMA_OK) {
      measure_setup_failed("a view");
    }
    // Written first: bytes nobody has written are all of one page, and in the cache.
    const GLECMA_Witness whole = glecma_witness_of_view(agent, word(agent, view[0]), GLECMA_LENGTH_UNORDERED);
    for (uint32_t i = 0; i < n; i++) {
      glecma_raw_store(agent, &whole, (size_t)i * 8u, 8, i);
    }
    for (int v = 0; v < 2; v++) {
      const GLECMA_Value vw = word(agent, view[v]);
      double ns[MEASURE_REPEATS];
      for (int r = 0; r < repeats(); r++) {
        uint64_t state = 0x5EED0011u;
        double start = measure_now_ns();
        for (uint32_t i = 0; i < reads; i++) {
          const size_t position = (size_t)(measure_next(&state) % n) * 8u;
          const GLECMA_Witness at = glecma_witness_of_view(agent, vw, GLECMA_LENGTH_UNORDERED);
          sink += position + 8u <= at.length * at.width ? glecma_raw_load(agent, &at, at.start + position, 8) : 1u;
        }
        ns[r] = measure_now_ns() - start;
      }
      best[v][c] = measure_figure(ns, repeats(), reads).best;
    }
  }
  printf("masking n=%-7u typed array element: on %.2f ns, off %.2f ns (%+.2f ns); DataView at an odd offset: on %.2f ns, "
         "off %.2f ns (%+.2f ns)  (sink %llx)\n",
      n, best[0][0], best[0][1], best[0][0] - best[0][1], best[1][0], best[1][1], best[1][0] - best[1][1],
      (unsigned long long)sink);
  worlds_close(&w);
}

/* Bytes kept per element and fill time per element for each form. */
static void measure_forms(uint32_t n) {
  static const char * const names[] = {"packed", "holey (every other)", "sparse (whole range)"};
  for (int form = 0; form < 3; form++) {
    double ns[MEASURE_REPEATS];
    double bytes = 0.0;
    for (int r = 0; r < repeats(); r++) {
      MeasureWorld w;
      GLECMA_Agent * agent = NULL;
      measure_world_open(&w, UINT64_C(1) << 40); /* nothing collects but the harness */
      if (glecma_agent_attach(w.ctx, NULL, &agent) != GLECMA_OK || glecma_scope_open(agent, NULL) != GLECMA_OK) {
        measure_setup_failed("an agent");
      }
      GLECMA_Handle o = new_object(agent);
      if (grheap_collect(w.heap) != GRHEAP_OK) {
        measure_setup_failed("a collection");
      }
      GRHEAP_Stats before = measure_stats(&w);
      uint64_t state = 0xE1E0u;
      double start = measure_now_ns();
      for (uint32_t i = 0; i < n; i++) {
        uint64_t index = form == 0   ? i
                         : form == 1 ? 2u * (uint64_t)i
                                     : (uint64_t)(measure_unit(&state) * 4294967295.0); /* below 2^32 - 1 */
        add(agent, o, index, (int32_t)i);
      }
      ns[r] = measure_now_ns() - start;
      if (grheap_collect(w.heap) != GRHEAP_OK) {
        measure_setup_failed("a collection");
      }
      GRHEAP_Stats after = measure_stats(&w);
      uint32_t count = glecma_elements_count(word(agent, o));
      bytes = (double)(after.live_bytes - before.live_bytes) / count;
      glecma_scope_close(agent);
      measure_world_close(&w);
    }
    MeasureFigure f = measure_figure(ns, repeats(), n);
    printf("form n=%-7u %-22s %.1f bytes per element kept; fill %.1f ns per element (median %.1f)\n", n,
        names[form], bytes, f.best, f.median);
  }
}

int main(int argc, char ** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else {
      fprintf(stderr, "elements: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  printf("lang-ecmascript %s, indexed elements measurement, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");
  double cal[MEASURE_REPEATS];
  uint64_t sink = 0;
  uint64_t steps = smoke ? 1000000ull : 200000000ull;
  for (int r = 0; r < repeats(); r++) {
    sink ^= measure_calibration(steps, &cal[r]);
  }
  MeasureFigure fc = measure_figure(cal, repeats(), (double)steps);
  printf("calibration-xorshift best %.2f ns/step  median %.2f  spread %.1f%%\n", fc.best, fc.median, fc.spread);
  if (smoke) {
    measure_masking(64, 4096);
    measure_view_masking(64, 4096);
    measure_forms(64);
  } else {
    measure_masking(64, 1u << 22);
    measure_masking(1u << 16, 1u << 22);
    measure_masking(1u << 22, 1u << 22);
    measure_view_masking(64, 1u << 22);
    measure_view_masking(1u << 16, 1u << 22);
    measure_view_masking(1u << 22, 1u << 22);
    measure_forms(1000);
    measure_forms(100000);
  }
  printf("(sink %llx)\n", (unsigned long long)sink);
  return 0;
}
