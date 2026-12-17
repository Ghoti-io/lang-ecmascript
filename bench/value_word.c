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
 * The value-word measurement: the three candidates of
 * documentation/design.md, "The value word", each encoded here as data and a
 * few functions and each measured under the per-type codec (its elements
 * store is a heap object of a type that names the candidate's codec, every
 * store goes through the heap's store entry), with one harness:
 *
 *   A  NaN-boxing, references tagged (the word the engine uses)
 *   B  NaN-boxing, pointer-favoring (doubles offset by 2^49)
 *   C  low-bit tagging, doubles boxed in the heap
 *
 * It records, per candidate: the address bits it encodes on a 64-bit and a
 * 32-bit target; the time and the allocations of store, load and type-test
 * loops over four populations; the bytes per value of an elements store; the
 * collections per million Number results; the mark loop's cost with two
 * engines' types in one heap; for C, the F64 and I32 conversions and the raw
 * frame-state locations a generated arithmetic workload would need at frame
 * rebuilds, which compiled code needs if its Numbers are not to allocate; and
 * the false-retention rate of the conservative decoder
 * over generated populations of doubles, measured, not asserted. Candidate D
 * (a two-word value) does not fit a one-word guest slot and is not measured.
 *
 *   value_word           every measurement, the full workload
 *   value_word --smoke   every measurement once, on a tiny workload
 *
 * The figures and the machine class they were taken on are recorded in
 * documentation/design.md; there is no interpreter yet, so this is run again
 * under the real dispatch loop once there is.
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include <ghoti.io/runtime-core/b/roots.h>
#include <ghoti.io/runtime-heap/roots.h>
#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/type.h>

#include <math.h>
#include <stddef.h>

/* ---- The cells every candidate refers to --------------------------------- */

/* A referenced cell carries its kind, which candidate B (one reference tag)
 * and C's fourth subtag read from the cell instead of the word. */
enum { KIND_OBJECT = 0, KIND_STRING = 1, KIND_SYMBOL = 2, KIND_BIGINT = 3 };

typedef struct {
  uint64_t kind;
  uint64_t pad;
} Cell;

static const GRHEAP_Type cell_type = GRHEAP_TYPE_INIT("bench cell", sizeof(Cell), NULL, NULL, NULL, NULL, NULL);

/* Candidate C's heap Number. */
typedef struct {
  double value;
} NumberBox;

static const GRHEAP_Type box_type = GRHEAP_TYPE_INIT("bench number box", sizeof(NumberBox), NULL, NULL, NULL, NULL, NULL);

/* ---- The candidates ------------------------------------------------------- */

typedef struct Candidate Candidate;

typedef struct {
  MeasureWorld world;
  const Candidate * cand;
  uint64_t boxes; /* Numbers boxed (candidate C) */
} Ctx;

struct Candidate {
  const char * id;
  const char * name;
  unsigned address_bits_64;
  unsigned address_bits_32;
  bool boxes_doubles;
  GRCORE_ValueCodec codec; /* the tag test and decode; the conservative decoder is its mask, shift and base */
  uint64_t (*number)(Ctx * c, double d, bool * ok);
  bool (*is_number)(uint64_t w);
  double (*number_value)(uint64_t w);
  uint64_t (*reference)(const Cell * cell);
  bool (*is_reference)(uint64_t w);
  int (*kind)(uint64_t w);
  uint64_t undefined;
};

static uint64_t bits_of(double d) {
  uint64_t b;
  memcpy(&b, &d, sizeof(b));
  return b;
}

static double double_of(uint64_t b) {
  double d;
  memcpy(&d, &b, sizeof(d));
  return d;
}

static bool int32_of(double d, int32_t * out) {
  if (d >= -2147483648.0 && d <= 2147483647.0) {
    int32_t i = (int32_t)d;
    if ((double)i == d && !(i == 0 && bits_of(d) >> 63 != 0)) {
      *out = i;
      return true;
    }
  }
  return false;
}

/* A: the engine's word (src/value/value.h), spelled out again so the three
 * candidates are measured by the same code. */
#define A_REF UINT64_C(0xFFFC000000000000)
static uint64_t a_number(Ctx * c, double d, bool * ok) {
  (void)c;
  *ok = true;
  if (d != d) {
    return UINT64_C(0x7FF8000000000000);
  }
  int32_t i;
  if (int32_of(d, &i)) {
    return (UINT64_C(0xFFF9) << 48) | (uint32_t)i;
  }
  return bits_of(d);
}
static bool a_is_number(uint64_t w) {
  return w < (UINT64_C(0xFFFA) << 48);
}
static double a_number_value(uint64_t w) {
  return (w >> 48) == UINT64_C(0xFFF9) ? (double)(int32_t)(uint32_t)w : double_of(w);
}
static uint64_t a_reference(const Cell * cell) {
  return A_REF | ((uint64_t)cell->kind << 48) | (uint64_t)(uintptr_t)cell;
}
static bool a_is_reference(uint64_t w) {
  return (w & A_REF) == A_REF;
}
static int a_kind(uint64_t w) {
  return (int)((w >> 48) & 3u);
}

/* B: a reference is the pointer, high sixteen bits zero; int32 and the other
 * immediates sit in [2^48, 2^49); a double is its bits plus 2^49, which no
 * canonical double wraps. */
#define B_OFFSET (UINT64_C(1) << 49)
#define B_INT (UINT64_C(1) << 48)
static uint64_t b_number(Ctx * c, double d, bool * ok) {
  (void)c;
  *ok = true;
  if (d != d) {
    return UINT64_C(0x7FF8000000000000) + B_OFFSET;
  }
  int32_t i;
  if (int32_of(d, &i)) {
    return B_INT | (uint32_t)i;
  }
  return bits_of(d) + B_OFFSET;
}
static bool b_is_number(uint64_t w) {
  return w >= B_INT && (w < B_INT + (UINT64_C(1) << 32) || w >= B_OFFSET);
}
static double b_number_value(uint64_t w) {
  return w < B_OFFSET ? (double)(int32_t)(uint32_t)w : double_of(w - B_OFFSET);
}
static uint64_t b_reference(const Cell * cell) {
  return (uint64_t)(uintptr_t)cell;
}
static bool b_is_reference(uint64_t w) {
  return (w >> 48) == 0 && w != 0;
}
static int b_kind(uint64_t w) {
  return (int)((const Cell *)(uintptr_t)w)->kind;
}

/* C: low four bits. A reference has them 00ss (s: object, string, a boxed
 * Number, the rest read from the cell), an int32 is (i << 32) | 1, the other
 * immediates (code << 4) | 2; a double that is not an int32 is a heap box. */
static uint64_t c_number(Ctx * c, double d, bool * ok) {
  int32_t i;
  if (d == d && int32_of(d, &i)) {
    *ok = true;
    return ((uint64_t)(uint32_t)i << 32) | 1u;
  }
  void * cell = NULL;
  if (grheap_alloc(c->world.heap, &box_type, &cell) != GRHEAP_OK) {
    *ok = false;
    return 0;
  }
  ((NumberBox *)cell)->value = d != d ? double_of(UINT64_C(0x7FF8000000000000)) : d;
  c->boxes++;
  *ok = true;
  return (uint64_t)(uintptr_t)cell | 0x8u;
}
static bool c_is_number(uint64_t w) {
  return (w & 0xFu) == 1u || (w & 0xFu) == 0x8u;
}
static double c_number_value(uint64_t w) {
  if ((w & 0xFu) == 1u) {
    return (double)(int32_t)(uint32_t)(w >> 32);
  }
  return ((const NumberBox *)(uintptr_t)(w & ~UINT64_C(0xF)))->value;
}
static uint64_t c_reference(const Cell * cell) {
  unsigned sub = cell->kind == KIND_OBJECT ? 0x0u : cell->kind == KIND_STRING ? 0x4u : 0xCu;
  return (uint64_t)(uintptr_t)cell | sub;
}
static bool c_is_reference(uint64_t w) {
  return (w & 3u) == 0 && w != 0 && (w & 0xFu) != 0x8u;
}
static int c_kind(uint64_t w) {
  switch (w & 0xFu) {
    case 0x0u:
      return KIND_OBJECT;
    case 0x4u:
      return KIND_STRING;
    default:
      return (int)((const Cell *)(uintptr_t)(w & ~UINT64_C(0xF)))->kind;
  }
}

static const Candidate candidates[] = {
    {"A", "NaN-boxing, references tagged", 48, 32, false,
        {A_REF, A_REF, UINT64_C(0x0000FFFFFFFFFFFF), 0, 0}, a_number, a_is_number, a_number_value, a_reference,
        a_is_reference, a_kind, (UINT64_C(0xFFFA) << 48)},
    {"B", "NaN-boxing, pointer-favoring", 48, 32, false,
        {UINT64_C(0xFFFF000000000000), 0, UINT64_C(0x0000FFFFFFFFFFFF), 0, 0}, b_number, b_is_number, b_number_value,
        b_reference, b_is_reference, b_kind, B_INT + (UINT64_C(1) << 32)},
    {"C", "low-bit tagging, doubles boxed", 64, 32, true, {0x3u, 0x0u, ~UINT64_C(0xF), 0, 0}, c_number, c_is_number,
        c_number_value, c_reference, c_is_reference, c_kind, 0x2u},
};
#define CANDIDATES (sizeof(candidates) / sizeof(candidates[0]))

/* ---- The elements store, one type per candidate --------------------------- */

typedef struct {
  uint64_t length;
  uint64_t words[];
} Elements;

static void elements_trace(GRHEAP_Tracer * t, void * payload) {
  Elements * e = payload;
  for (uint64_t i = 0; i < e->length; i++) {
    grheap_trace_word(t, &e->words[i]);
  }
}

static GRHEAP_Type element_types[CANDIDATES];

static void make_types(void) {
  for (size_t i = 0; i < CANDIDATES; i++) {
    GRHEAP_Type t = GRHEAP_TYPE_INIT_CODEC("bench elements", sizeof(Elements), elements_trace, NULL, NULL, NULL,
        NULL, &candidates[i].codec);
    element_types[i] = t;
  }
}

static Elements * new_elements(Ctx * c, size_t index, uint64_t n, void ** root) {
  void * cell = NULL;
  if (grheap_alloc_sized(c->world.heap, &element_types[index], sizeof(Elements) + n * 8u, &cell) != GRHEAP_OK) {
    measure_setup_failed("an elements store");
  }
  Elements * e = cell;
  e->length = n;
  for (uint64_t i = 0; i < n; i++) {
    grheap_store_word(c->world.heap, e, &e->words[i], c->cand->undefined);
  }
  *root = e;
  if (grheap_root_add(c->world.heap, root) != GRHEAP_OK) {
    measure_setup_failed("rooting the elements store");
  }
  return e;
}

/* ---- Populations --------------------------------------------------------- */

enum { POP_INTS = 0, POP_DOUBLES, POP_REFS, POP_MIXED, POP_COUNT };
static const char * const pop_names[POP_COUNT] = {"integers", "non-integer doubles", "references", "mixed"};

typedef struct {
  int what; /* 0 number, 1 reference, 2 undefined */
  double number;
  size_t cell;
} Source;

static void make_population(int pop, Source * src, size_t n, size_t cells, uint64_t seed) {
  uint64_t s = seed;
  for (size_t i = 0; i < n; i++) {
    int kind = pop;
    if (pop == POP_MIXED) {
      uint64_t r = measure_next(&s) % 10;
      kind = r < 4 ? POP_INTS : r < 7 ? POP_DOUBLES : r < 9 ? POP_REFS : POP_COUNT;
    }
    switch (kind) {
      case POP_INTS:
        src[i].what = 0;
        src[i].number = (double)(int32_t)(measure_next(&s) % 2000001u) - 1000000.0;
        break;
      case POP_DOUBLES:
        src[i].what = 0;
        src[i].number = (measure_unit(&s) - 0.5) * 2e6 + 0.25;
        break;
      case POP_REFS:
        src[i].what = 1;
        src[i].cell = (size_t)(measure_next(&s) % cells);
        break;
      default:
        src[i].what = 2;
        break;
    }
  }
}

/* ---- 1. Store, load and type-test loops -------------------------------- */

#define CELLS 1024

typedef struct {
  MeasureFigure per_value;
  double allocations_per_value;
  double collections_per_mvalue;
  double bytes_per_value;
} LoopResult;

static LoopResult loop_case(size_t ci, int pop, uint64_t n, int rounds, int repeats) {
  Ctx c = {.cand = &candidates[ci]};
  measure_world_open(&c.world, GRHEAP_DEFAULT_GC_THRESHOLD);
  void * cells_root = NULL;
  Elements * cells_e = new_elements(&c, ci, CELLS, &cells_root);
  for (size_t i = 0; i < CELLS; i++) {
    void * cell = NULL;
    if (grheap_alloc(c.world.heap, &cell_type, &cell) != GRHEAP_OK) {
      measure_setup_failed("a cell");
    }
    ((Cell *)cell)->kind = i % 4u;
    cells_e = cells_root;
    grheap_store_word(c.world.heap, cells_e, &cells_e->words[i], c.cand->reference(cell));
  }
  void * root = NULL;
  new_elements(&c, ci, n, &root);
  Source * src = calloc((size_t)n, sizeof(*src));
  if (src == NULL) {
    measure_setup_failed("the population");
  }
  make_population(pop, src, (size_t)n, CELLS, 0xC0FFEEu + (uint64_t)pop);
  double ns[MEASURE_REPEATS];
  uint64_t sink = 0;
  GRHEAP_Stats before = measure_stats(&c.world);
  uint64_t setup_live_bytes = before.live_bytes;
  for (int r = 0; r < repeats; r++) {
    double start = measure_now_ns();
    for (int round = 0; round < rounds; round++) {
      for (uint64_t i = 0; i < n; i++) {
        uint64_t w = c.cand->undefined;
        if (src[i].what == 0) {
          bool ok;
          w = c.cand->number(&c, src[i].number + (double)round, &ok);
          if (!ok) {
            measure_setup_failed("a Number");
          }
        } else if (src[i].what == 1) {
          Elements * ce = cells_root;
          w = ce->words[src[i].cell];
        }
        Elements * e = root; /* found again: the number may have allocated */
        grheap_store_word(c.world.heap, e, &e->words[i], w);
      }
      Elements * e = root;
      double sum = 0.0;
      for (uint64_t i = 0; i < n; i++) {
        uint64_t w = e->words[i];
        if (c.cand->is_number(w)) {
          sum += c.cand->number_value(w);
        } else if (c.cand->is_reference(w)) {
          sink += (uint64_t)c.cand->kind(w);
        } else {
          sink += 1;
        }
      }
      sink += (uint64_t)(int64_t)sum;
    }
    ns[r] = measure_now_ns() - start;
  }
  GRHEAP_Stats after = measure_stats(&c.world);
  /* Bytes per value: the elements store's word, and the live box each
   * boxed Number holds after a collection keeps exactly what is stored. */
  if (grheap_collect(c.world.heap) != GRHEAP_OK) {
    measure_setup_failed("a collection");
  }
  GRHEAP_Stats live = measure_stats(&c.world);
  LoopResult res;
  double values = (double)n * (double)rounds;
  res.per_value = measure_figure(ns, repeats, values);
  res.allocations_per_value = (double)(after.allocations - before.allocations) / (values * repeats);
  res.collections_per_mvalue = (double)(after.collections - before.collections) / (values * repeats) * 1e6;
  res.bytes_per_value = 8.0 + (live.live_bytes > setup_live_bytes ? (double)(live.live_bytes - setup_live_bytes) / (double)n : 0.0);
  if (sink == UINT64_C(0x123456789)) {
    fprintf(stderr, "(sink)\n"); /* keeps the loads */
  }
  free(src);
  measure_world_close(&c.world);
  return res;
}

/* ---- 2. Collections per million Number results --------------------------- */

static double collections_per_million_results(size_t ci, uint64_t results) {
  Ctx c = {.cand = &candidates[ci]};
  measure_world_open(&c.world, GRHEAP_DEFAULT_GC_THRESHOLD);
  void * root = NULL;
  new_elements(&c, ci, 64, &root);
  GRHEAP_Stats before = measure_stats(&c.world);
  double x = 0.5;
  for (uint64_t i = 0; i < results; i++) {
    x = x * 1.0000001 + 0.25; /* an arithmetic result that is not an integer */
    bool ok;
    uint64_t w = c.cand->number(&c, x, &ok);
    Elements * e = root;
    grheap_store_word(c.world.heap, e, &e->words[i % 64u], w);
  }
  GRHEAP_Stats after = measure_stats(&c.world);
  measure_world_close(&c.world);
  return (double)(after.collections - before.collections) / (double)results * 1e6;
}

/* ---- 3. The mark loop with two engines' types in one heap --------------- */

/* The second engine: lang-tang's encoding (low four bits, a reference tag 0),
 * a node of two words, one its own and one the candidate's, reported with
 * the candidate's codec (per slot kind). */
static const GRCORE_ValueCodec second_codec = {0xFu, 0x0u, ~UINT64_C(0xF), 0, 0};
static const GRCORE_ValueCodec * second_foreign_codec;

typedef struct {
  uint64_t own;
  uint64_t foreign;
} Node;

static void own_node_trace(GRHEAP_Tracer * t, void * payload) {
  Node * n = payload;
  grheap_trace_word(t, &n->own);
  grheap_trace_word(t, &n->foreign);
}
static void second_node_trace(GRHEAP_Tracer * t, void * payload) {
  Node * n = payload;
  grheap_trace_word(t, &n->own);
  grheap_trace_word_with(t, &n->foreign, second_foreign_codec);
}
static const GRHEAP_Type second_node_type = GRHEAP_TYPE_INIT_CODEC("bench second-engine node", sizeof(Node),
    second_node_trace, NULL, NULL, NULL, NULL, &second_codec);

typedef struct {
  MeasureFigure one_engine;
  MeasureFigure two_engines;
} MarkResult;

/* An object reference to a cell, in a candidate's word. */
static uint64_t object_word(size_t ci, const void * cell) {
  switch (ci) {
    case 0:
      return A_REF | (uint64_t)(uintptr_t)cell;
    case 1:
      return (uint64_t)(uintptr_t)cell;
    default:
      return (uint64_t)(uintptr_t)cell;
  }
}

static MarkResult mark_case(size_t ci, size_t nodes, int repeats) {
  MarkResult res;
  GRHEAP_Type own_type = GRHEAP_TYPE_INIT_CODEC("bench node", sizeof(Node), own_node_trace, NULL, NULL, NULL, NULL,
      &candidates[ci].codec);
  second_foreign_codec = &candidates[ci].codec;
  for (int two = 0; two < 2; two++) {
    Ctx c = {.cand = &candidates[ci]};
    measure_world_open(&c.world, UINT64_C(1) << 40); /* nothing collects but the measured calls */
    void ** cells = calloc(nodes, sizeof(void *));
    if (cells == NULL) {
      measure_setup_failed("the node table");
    }
    /* With two engines, every other node is the second engine's. */
    for (size_t i = 0; i < nodes; i++) {
      bool second = two && (i % 2u) == 1u;
      if (grheap_alloc(c.world.heap, second ? &second_node_type : &own_type, &cells[i]) != GRHEAP_OK) {
        measure_setup_failed("a node");
      }
    }
    /* A ring through `own` and a random edge through `foreign`: an own node's
     * words are both the candidate's; a second-engine node's `own` is
     * lang-tang's word (the address, tag zero) and its `foreign` is the
     * candidate's, which its trace reports with the candidate's codec. */
    uint64_t s = 77;
    for (size_t i = 0; i < nodes; i++) {
      Node * n = cells[i];
      bool second = two && (i % 2u) == 1u;
      const void * next = cells[(i + 1) % nodes];
      const void * other = cells[(size_t)(measure_next(&s) % nodes)];
      grheap_store_word(c.world.heap, n, &n->own, second ? (uint64_t)(uintptr_t)next : object_word(ci, next));
      grheap_store_word(c.world.heap, n, &n->foreign, object_word(ci, other));
    }
    void * root = cells[0];
    if (grheap_root_add(c.world.heap, &root) != GRHEAP_OK) {
      measure_setup_failed("the root");
    }
    free(cells);
    double ns[MEASURE_REPEATS];
    for (int r = 0; r < repeats; r++) {
      double start = measure_now_ns();
      if (grheap_collect(c.world.heap) != GRHEAP_OK) {
        measure_setup_failed("a collection");
      }
      ns[r] = measure_now_ns() - start;
    }
    GRHEAP_Stats st = measure_stats(&c.world);
    if (st.live_objects != nodes || st.invalid_pointers != 0) {
      fprintf(stderr, "value_word: the %s graph kept %llu of %zu nodes, %llu invalid pointers\n", candidates[ci].id,
          (unsigned long long)st.live_objects, nodes, (unsigned long long)st.invalid_pointers);
      measure_setup_failed("the mark graph is not what was built");
    }
    MeasureFigure f = measure_figure(ns, repeats, 1.0);
    if (two) {
      res.two_engines = f;
    } else {
      res.one_engine = f;
    }
    measure_world_close(&c.world);
  }
  return res;
}

/* ---- 4. Candidate C's conversions at frame rebuilds ---------------------- */

/* A generated arithmetic workload over sixteen locals, with a frame rebuild
 * (a deoptimization) every fifty operations. Under A and B a rebuild reads
 * every local as BITS; under C each live local that holds a Number must be
 * converted back into a word: an I32 conversion for an int32, an F64
 * conversion (a box, an allocation) for any other double, and the compiled
 * code must carry the local as a raw location for the rebuild to read. */
typedef struct {
  double f64_per_kop;
  double i32_per_kop;
  double raw_per_rebuild;
} ConversionResult;

static ConversionResult conversion_model(uint64_t ops) {
  double locals[16];
  uint64_t s = 4242;
  for (int i = 0; i < 16; i++) {
    locals[i] = (double)(int)(measure_next(&s) % 100u);
  }
  uint64_t f64 = 0, i32 = 0, rebuilds = 0, raw = 0;
  for (uint64_t op = 1; op <= ops; op++) {
    int d = (int)(measure_next(&s) % 16u);
    int a = (int)(measure_next(&s) % 16u);
    int b = (int)(measure_next(&s) % 16u);
    switch (measure_next(&s) % 6u) {
      case 0:
        locals[d] = locals[a] + locals[b];
        break;
      case 1:
        locals[d] = locals[a] - locals[b];
        break;
      case 2:
        locals[d] = locals[a] * 0.5;
        break;
      case 3:
        locals[d] = locals[b] != 0.0 ? locals[a] / locals[b] : 1.0;
        break;
      case 4:
        locals[d] = (double)(int)(measure_next(&s) % 1000u); /* a loop counter, an index */
        break;
      default:
        locals[d] = floor(locals[a]);
        break;
    }
    if (!(fabs(locals[d]) < 1e12)) {
      locals[d] = 1.0;
    }
    if (op % 50u == 0) {
      rebuilds++;
      for (int i = 0; i < 16; i++) {
        int32_t k;
        if (int32_of(locals[i], &k)) {
          i32++;
        } else {
          f64++;
        }
        raw++;
      }
    }
  }
  ConversionResult r;
  r.f64_per_kop = (double)f64 / (double)ops * 1000.0;
  r.i32_per_kop = (double)i32 / (double)ops * 1000.0;
  r.raw_per_rebuild = rebuilds ? (double)raw / (double)rebuilds : 0.0;
  return r;
}

/* ---- 5. False retention by the conservative decoder ---------------------- */

enum { DIST_UNIT = 0, DIST_PRICES, DIST_GAUSS, DIST_GROWTH, DIST_INTEGRAL, DIST_COUNT };
static const char * const dist_names[DIST_COUNT] = {"uniform [0, 1)", "prices (k / 100)", "normal, sd 1000",
    "compound growth", "integral values"};

static double draw(int dist, uint64_t * s, double * state) {
  switch (dist) {
    case DIST_UNIT:
      return measure_unit(s);
    case DIST_PRICES:
      return (double)(measure_next(s) % 10000000u) / 100.0;
    case DIST_GAUSS: {
      double u1 = measure_unit(s) + 1e-300, u2 = measure_unit(s);
      return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2) * 1000.0;
    }
    case DIST_GROWTH:
      *state = *state * 1.0001 + measure_unit(s);
      return *state;
    default:
      return (double)(measure_next(s) % 4294967296u) * 1024.0;
  }
}

typedef struct {
  uint64_t * words;
  size_t count;
  GRCORE_ValueCodec codec;
} Range;

static void range_enumerate(GRCORE_Context * context, void * value, const GRCORE_RootVisitor * visitor) {
  (void)context;
  Range * r = value;
  if (visitor->range == NULL) {
    return;
  }
  GRCORE_ConservativeRange range = {(uint64_t)(uintptr_t)r->words, (uint64_t)(uintptr_t)(r->words + r->count),
      r->codec.mask, r->codec.shift, r->codec.base};
  visitor->range(visitor->user, &range);
}

static const GRCORE_RootSource range_source = GRCORE_ROOT_SOURCE_INIT("bench conservative range", range_enumerate);

/* Of `n` doubles drawn from `dist`, encoded as the candidate encodes a Number
 * that is not a reference, how many words the conservative decoder reads as
 * an address inside a live cell of a heap holding `live` cells. */
static double false_retention(size_t ci, int dist, size_t n, size_t live) {
  Ctx c = {.cand = &candidates[ci]};
  measure_world_open(&c.world, UINT64_C(1) << 40);
  void * keep_root = NULL;
  Elements * keep = new_elements(&c, ci, live, &keep_root);
  for (size_t i = 0; i < live; i++) {
    void * cell = NULL;
    if (grheap_alloc(c.world.heap, &cell_type, &cell) != GRHEAP_OK) {
      measure_setup_failed("a live cell");
    }
    keep = keep_root;
    grheap_store_word(c.world.heap, keep, &keep->words[i], c.cand->reference(cell));
  }
  Range r;
  r.words = calloc(n, sizeof(uint64_t));
  r.count = n;
  r.codec = c.cand->codec;
  if (r.words == NULL) {
    measure_setup_failed("the range");
  }
  uint64_t s = 1000u + (uint64_t)dist;
  double state = 1.0;
  for (size_t i = 0; i < n; i++) {
    double d = draw(dist, &s, &state);
    if (c.cand->boxes_doubles) {
      /* C boxes every double that is not an int32: its word is a true
       * reference. What the decoder can misread is an int32 immediate. */
      int32_t k;
      r.words[i] = int32_of(d, &k) ? (((uint64_t)(uint32_t)k << 32) | 1u) : 0u;
    } else {
      bool ok;
      r.words[i] = c.cand->number(&c, d, &ok);
    }
  }
  if (grcore_context_add_root_source(c.world.ctx, &range_source, &r) != GRCORE_OK) {
    measure_setup_failed("the range source");
  }
  GRHEAP_Stats before = measure_stats(&c.world);
  if (grheap_collect(c.world.heap) != GRHEAP_OK) {
    measure_setup_failed("a collection");
  }
  GRHEAP_Stats after = measure_stats(&c.world);
  grcore_context_remove_root_source(c.world.ctx, &range_source, &r);
  free(r.words);
  measure_world_close(&c.world);
  return (double)(after.conservative_hits - before.conservative_hits) / (double)n;
}

/* ---- The report ---------------------------------------------------------- */

int main(int argc, char ** argv) {
  int smoke = 0;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = 1;
    } else {
      fprintf(stderr, "value_word: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  make_types();
  int repeats = smoke ? 1 : MEASURE_REPEATS;
  uint64_t n = smoke ? 256 : 65536;
  int rounds = smoke ? 1 : 16;

  printf("lang-ecmascript %s, value-word measurement, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");
  double cal_ns[MEASURE_REPEATS];
  uint64_t cal_n = smoke ? 1000000u : 200000000u;
  uint64_t cal_sink = 0;
  for (int r = 0; r < repeats; r++) {
    cal_sink ^= measure_calibration(cal_n, &cal_ns[r]);
  }
  MeasureFigure cal = measure_figure(cal_ns, repeats, (double)cal_n);
  printf("calibration-xorshift best %.2f ns/step, median %.2f, spread %.1f%% (sink %llx)\n\n", cal.best, cal.median,
      cal.spread, (unsigned long long)cal_sink);

  printf("Address bits encoded\n");
  for (size_t ci = 0; ci < CANDIDATES; ci++) {
    printf("  %s %-32s 64-bit target %u, 32-bit target %u\n", candidates[ci].id, candidates[ci].name,
        candidates[ci].address_bits_64, candidates[ci].address_bits_32);
  }

  printf("\nStore, load and type-test loops (per value: one store through the heap's entry, one load, one class test)\n");
  printf("  %-3s %-20s %12s %12s %8s %14s %14s %10s\n", "", "population", "best ns", "median ns", "spread",
      "allocs/value", "colls/M values", "bytes/value");
  for (size_t ci = 0; ci < CANDIDATES; ci++) {
    for (int pop = 0; pop < POP_COUNT; pop++) {
      LoopResult r = loop_case(ci, pop, n, rounds, repeats);
      printf("  %-3s %-20s %12.3f %12.3f %7.1f%% %14.4f %14.1f %10.2f\n", candidates[ci].id, pop_names[pop],
          r.per_value.best, r.per_value.median, r.per_value.spread, r.allocations_per_value,
          r.collections_per_mvalue, r.bytes_per_value);
    }
  }

  printf("\nCollections per million Number results (non-integer results, default threshold)\n");
  for (size_t ci = 0; ci < CANDIDATES; ci++) {
    printf("  %s %10.1f\n", candidates[ci].id, collections_per_million_results(ci, smoke ? 10000u : 1000000u));
  }

  printf("\nMark loop, one full collection (best of %d), %s nodes\n", repeats, smoke ? "2000" : "100000");
  printf("  %-3s %18s %18s %10s\n", "", "one engine (us)", "two engines (us)", "ratio");
  for (size_t ci = 0; ci < CANDIDATES; ci++) {
    MarkResult m = mark_case(ci, smoke ? 2000u : 100000u, repeats);
    printf("  %-3s %12.1f (%4.1f%%) %12.1f (%4.1f%%) %10.3f\n", candidates[ci].id, m.one_engine.best / 1000.0,
        m.one_engine.spread, m.two_engines.best / 1000.0, m.two_engines.spread, m.two_engines.best / m.one_engine.best);
  }

  ConversionResult conv = conversion_model(smoke ? 10000u : 10000000u);
  printf("\nFrame rebuilds of a generated arithmetic workload (16 locals, a rebuild every 50 operations)\n");
  printf("  A, B: every local is BITS; no conversion, no raw location\n");
  printf("  C: %.2f F64 conversions (each a box) and %.2f I32 conversions per 1000 operations; %.1f raw locations per rebuild\n",
      conv.f64_per_kop, conv.i32_per_kop, conv.raw_per_rebuild);

  size_t fr_n = smoke ? 4096u : 1000000u;
  size_t fr_live = smoke ? 512u : 20000u;
  printf("\nFalse retention by the conservative decoder: share of %zu Number words read as an address in one of %zu live cells\n",
      fr_n, fr_live);
  for (int dist = 0; dist < DIST_COUNT; dist++) {
    printf("  %-20s", dist_names[dist]);
    for (size_t ci = 0; ci < CANDIDATES; ci++) {
      printf("  %s %.6f", candidates[ci].id, false_retention(ci, dist, fr_n, fr_live));
    }
    printf("\n");
  }
  printf("  (C boxes every double that is not an int32, so its row counts the int32 immediates only)\n");
  return 0;
}
