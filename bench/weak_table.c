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
 * What an entry of a WeakMap costs, measured: the ephemeron table that the engine uses (collection/weak_table.h, its pairs and its index
 * counted) against the other way a collector offers, one ephemeron object an entry, linked in chains from an array of heads. For each number
 * of entries, every key alive: the bytes an entry, the time to insert one, to look one up, and that of a collection an entry. What a key
 * pays for its stable ID, whichever way it is kept, is reported apart, and is in neither.
 *
 *   weak_table           10, 1,000 and 100,000 entries, nine repeats each
 *   weak_table --smoke   10 entries, once
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "agent/agent.h"
#include "collection/weak_table.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/object.h"
#include "value/equal.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/weak.h>

#include <stddef.h>

static bool smoke = false;

static int repeats(void) {
  return smoke ? 1 : MEASURE_REPEATS;
}

/* ---- One object an entry ------------------------------------------------------------------------------------------- */

typedef struct Entry {
  GLECMA_Value next; /* the entry after it in its chain, or undefined */
  GLECMA_Value key;
  GLECMA_Value value;
  uint64_t hash;
} Entry;

static void entry_trace(GRHEAP_Tracer * tracer, void * payload) {
  grheap_trace_word(tracer, &((Entry *)payload)->next);
}

static const GRHEAP_WeakSpec entry_weak = {GRHEAP_EPHEMERON, 0, offsetof(Entry, key), offsetof(Entry, value), true, NULL};
static const GRHEAP_Type entry_type = GRHEAP_TYPE_INIT_CODEC("a weak entry of the benchmark", sizeof(Entry), entry_trace, NULL, &entry_weak,
    NULL, NULL, &glecma_value_codec);

typedef struct Chains {
  GLECMA_Handle heads; /* a slot array, a power of two of them */
  uint32_t capacity, count;
} Chains;

static GLECMA_Value word_in(GLECMA_Agent * agent, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, h, &v);
  return v;
}

static void chains_room(GLECMA_Agent * agent, Chains * c, uint32_t capacity) {
  GLECMA_Handle made;
  if (glecma_slots_new(agent, capacity, &made, NULL) != GLECMA_OK) {
    measure_setup_failed("an array of heads");
  }
  uint32_t n = 0;
  GLECMA_Value * to = glecma_slots_value_words(word_in(agent, made), &n);
  for (uint32_t i = 0; i < capacity; i++) {
    glecma_store(agent, glecma_value_cell(word_in(agent, made)), &to[i], GLECMA_UNDEFINED);
  }
  for (uint32_t i = 0; i < c->capacity; i++) {
    GLECMA_Value at = glecma_slots_value_words(word_in(agent, c->heads), &n)[i];
    while (!glecma_value_is_undefined(at)) {
      Entry * e = glecma_value_cell(at);
      const GLECMA_Value after = e->next;
      GLECMA_Value * head = &to[e->hash & (capacity - 1u)];
      glecma_store(agent, e, &e->next, *head);
      glecma_store(agent, glecma_value_cell(word_in(agent, made)), head, at);
      at = after;
    }
  }
  if (c->heads == GLECMA_NO_HANDLE) {
    c->heads = made;
  } else {
    (void)glecma_handle_set(agent, c->heads, word_in(agent, made));
  }
  c->capacity = capacity;
}

static GLECMA_Value * head_of(GLECMA_Agent * agent, const Chains * c, uint32_t hash) {
  uint32_t n = 0;
  return &glecma_slots_value_words(word_in(agent, c->heads), &n)[hash & (c->capacity - 1u)];
}

static Entry * chains_find(GLECMA_Agent * agent, const Chains * c, GLECMA_Value key, uint32_t hash) {
  for (GLECMA_Value at = *head_of(agent, c, hash); !glecma_value_is_undefined(at);) {
    Entry * e = glecma_value_cell(at);
    if (e->hash == hash && grheap_weak_read_word(glecma_agent_heap(agent), e, &e->key) == key) {
      return e;
    }
    at = e->next;
  }
  return NULL;
}

static void chains_insert(GLECMA_Agent * agent, Chains * c, GLECMA_Handle key, GLECMA_Handle value) {
  uint32_t hash = 0;
  if (glecma_value_hash(agent, word_in(agent, key), &hash, NULL) != GLECMA_OK) {
    measure_setup_failed("a hash");
  }
  if (chains_find(agent, c, word_in(agent, key), hash) != NULL) {
    return;
  }
  if (c->count == c->capacity) {
    chains_room(agent, c, c->capacity * 2u);
  }
  void * cell = NULL;
  if (glecma_alloc(agent, &entry_type, sizeof(Entry), &cell, NULL) != GLECMA_OK) {
    measure_setup_failed("an entry");
  }
  Entry * e = cell;
  GLECMA_Value * head = head_of(agent, c, hash);
  e->hash = hash;
  glecma_store(agent, e, &e->next, *head);
  glecma_store(agent, e, &e->key, word_in(agent, key));
  glecma_store(agent, e, &e->value, word_in(agent, value));
  glecma_store(agent, glecma_value_cell(word_in(agent, c->heads)), head, glecma_value_from_cell(GLECMA_TAG_OBJECT, e));
  c->count++;
}

/* ---- The engine's table -------------------------------------------------------------------------------------------- */

static void table_insert(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle key, GLECMA_Handle value) {
  GLECMA_MapPlace place;
  if (glecma_weak_table_find(agent, table, key, &place, NULL, NULL) != GLECMA_OK ||
      glecma_weak_table_reserve(agent, table, NULL, NULL) != GLECMA_OK) {
    measure_setup_failed("an insertion");
  }
  glecma_weak_table_add(agent, table, key, value, place.hash);
}

/* ---- The measurement ----------------------------------------------------------------------------------------------- */

typedef struct Costs {
  double insert[MEASURE_REPEATS], find[MEASURE_REPEATS], collect[MEASURE_REPEATS], bytes, id_bytes;
} Costs;

static uint64_t live_bytes(const MeasureWorld * w) {
  if (grheap_collect(w->heap) != GRHEAP_OK) {
    measure_setup_failed("a collection");
  }
  return measure_stats(w).live_bytes;
}

static void measure_once(uint32_t n, bool table, int r, Costs * out) {
  MeasureWorld w;
  GLECMA_Agent * agent = NULL;
  measure_world_open(&w, UINT64_C(1) << 40); /* nothing collects but the harness */
  if (glecma_agent_attach(w.ctx, NULL, &agent) != GLECMA_OK || glecma_scope_open(agent, NULL) != GLECMA_OK) {
    measure_setup_failed("an agent");
  }
  GLECMA_Handle keys, value, t = GLECMA_NO_HANDLE, key;
  Chains chains = {GLECMA_NO_HANDLE, 0, 0};
  if (glecma_slots_new(agent, n, &keys, NULL) != GLECMA_OK || glecma_handle_new(agent, GLECMA_TRUE, &value, NULL) != GLECMA_OK ||
      glecma_handle_new(agent, GLECMA_UNDEFINED, &key, NULL) != GLECMA_OK) {
    measure_setup_failed("the keys");
  }
  for (uint32_t i = 0; i < n; i++) {
    GLECMA_Handle o;
    if (glecma_scope_open(agent, NULL) != GLECMA_OK ||
        glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &o, NULL) != GLECMA_OK ||
        glecma_slots_set(agent, keys, i, word_in(agent, o)) != GLECMA_OK) {
      measure_setup_failed("a key");
    }
    (void)glecma_scope_close(agent);
  }
  uint32_t length = 0, hash = 0;
  // The IDs are in a table of the heap beside its cells, and the loop makes no cell.
  const uint64_t without_ids = grcore_context_memory_in_use(w.ctx);
  for (uint32_t i = 0; i < n; i++) {
    if (glecma_value_hash(agent, glecma_slots_value_words(word_in(agent, keys), &length)[i], &hash, NULL) != GLECMA_OK) {
      measure_setup_failed("a stable ID");
    }
  }
  out->id_bytes = ((double)grcore_context_memory_in_use(w.ctx) - (double)without_ids) / n;
  const uint64_t before = live_bytes(&w);
  double start = measure_now_ns();
  if (grheap_collect(w.heap) != GRHEAP_OK) {
    measure_setup_failed("a collection");
  }
  const double collect_without = measure_now_ns() - start;

  if (table && glecma_weak_table_new(agent, &t, NULL) != GLECMA_OK) {
    measure_setup_failed("a table");
  } else if (!table) {
    chains_room(agent, &chains, GLECMA_WEAK_TABLE_LEAST);
  }
  start = measure_now_ns();
  for (uint32_t i = 0; i < n; i++) {
    if (glecma_scope_open(agent, NULL) != GLECMA_OK) {
      measure_setup_failed("a scope");
    }
    (void)glecma_handle_set(agent, key, glecma_slots_value_words(word_in(agent, keys), &length)[i]);
    if (table) {
      table_insert(agent, t, key, value);
    } else {
      chains_insert(agent, &chains, key, value);
    }
    (void)glecma_scope_close(agent);
  }
  out->insert[r] = measure_now_ns() - start;

  out->bytes = ((double)live_bytes(&w) - (double)before) / n;
  start = measure_now_ns();
  if (grheap_collect(w.heap) != GRHEAP_OK) {
    measure_setup_failed("a collection");
  }
  out->collect[r] = measure_now_ns() - start - collect_without;

  uint32_t found = 0;
  const uint32_t rounds = n < 100000u ? 100000u / n : 1u;
  start = measure_now_ns();
  for (uint32_t round = 0; round < rounds; round++) {
    for (uint32_t i = 0; i < n; i++) {
      const GLECMA_Value word = glecma_slots_value_words(word_in(agent, keys), &length)[(i * UINT64_C(7919)) % n];
      if (table) {
        GLECMA_MapPlace place;
        (void)glecma_handle_set(agent, key, word);
        found += glecma_weak_table_find(agent, t, key, &place, NULL, NULL) == GLECMA_OK && place.index != GLECMA_MAP_TABLE_NONE;
      } else {
        found += glecma_value_hash(agent, word, &hash, NULL) == GLECMA_OK && chains_find(agent, &chains, word, hash) != NULL;
      }
    }
  }
  out->find[r] = (measure_now_ns() - start) / rounds;
  if (found != rounds * n) {
    measure_setup_failed("a lookup");
  }
  glecma_scope_close(agent);
  measure_world_close(&w);
}

static void measure(uint32_t n) {
  for (int table = 1; table >= 0; table--) {
    Costs costs;
    for (int r = 0; r < repeats(); r++) {
      measure_once(n, table, r, &costs);
    }
    const MeasureFigure insert = measure_figure(costs.insert, repeats(), n), find = measure_figure(costs.find, repeats(), n),
                        collect = measure_difference(costs.collect, repeats(), n);
    printf("%-22s n=%-7u %6.1f bytes an entry (and %.1f for the key's ID), insert %6.1f ns (spread %.1f%%), look up %6.1f ns (%.1f%%), "
           "a collection %6.1f ns (%.1f%%)\n",
        table ? "one table" : "one object an entry", n, costs.bytes, costs.id_bytes, insert.best, insert.spread, find.best, find.spread,
        collect.median, collect.spread);
  }
}

int main(int argc, char ** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else {
      fprintf(stderr, "weak_table: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  printf("lang-ecmascript %s, weak table measurement, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");
  double cal[MEASURE_REPEATS];
  uint64_t sink = 0;
  const uint64_t steps = smoke ? 1000000ull : 200000000ull;
  for (int r = 0; r < repeats(); r++) {
    sink ^= measure_calibration(steps, &cal[r]);
  }
  const MeasureFigure fc = measure_figure(cal, repeats(), (double)steps);
  printf("calibration-xorshift best %.2f ns/step  median %.2f  spread %.1f%%\n", fc.best, fc.median, fc.spread);
  measure(10);
  if (!smoke) {
    measure(1000);
    measure(100000);
  }
  printf("(sink %llx)\n", (unsigned long long)sink);
  return 0;
}
