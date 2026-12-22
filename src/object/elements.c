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
 * The element layer: the only code that reads or writes an object's
 * `elements` word or an element store (`tools/check-elements.sh`).
 *
 * **The vector** is a heap object of value words with a sixteen-byte header
 * (form, length, capacity, elements present). Its length is one past its
 * highest present index, so its last word is never a hole; the trace reads
 * words [0, length), and a word leaves that range only after the heap's
 * range-clear entry cleared it. Slots past the length are zero.
 *
 * **The map** is a small heap object (the form and the dictionary) over an
 * insertion-ordered dictionary of the object model (`dict.c`) whose keys are
 * index key words: the value or accessor pair or lazy argument, and the full
 * entry info, per element. Its keys are sorted when they are listed.
 *
 * **The going-sparse rule.** A plain element stays in (or goes to) the vector
 * while the vector's length would be at most the larger of `dense_min` and
 * `sparse_ratio` times the elements present; past that the elements go to a
 * map. A map whose elements are all plain goes back to a vector when the
 * vector would be at most half that bound; it is looked at when its
 * population reaches a power of two, so the scan is paid once per doubling.
 * The vector is also bounded by the `elements_length` option, and the map by
 * `sparse_elements`.
 *
 * **Index masking.** Every helper that checks an index against a bound then
 * computes the slot through a slot function of its own, which masks the
 * index under the context's policy (runtime-core's `grcore_index_masked`, the
 * policy read once at attach). A mispredicted check therefore touches slot 0,
 * which every vector has (its capacity is at least one, and an object with no
 * element has no vector to index).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/elements.h"
#include "object/object_internal.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/masking.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/store.h>

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---- The stores --------------------------------------------------------------- */

typedef struct {
  uint32_t form;     ///< PACKED or HOLEY.
  uint32_t length;   ///< One past the highest present index.
  uint32_t capacity; ///< Words, at least one.
  uint32_t count;    ///< Elements present.
  GLECMA_Value words[];
} Vector;

typedef struct {
  uint32_t form; ///< SPARSE.
  uint32_t reserved;
  GLECMA_Value dict; ///< The dictionary: index key words to values and entry infos.
} Map;

_Static_assert(offsetof(GLECMA_Object, elements) == GLECMA_OBJECT_ELEMENTS, "the element store's offset in an object");
_Static_assert(offsetof(Vector, form) == GLECMA_ELEMENTS_FORM_OFFSET, "the form is the first word of a vector");
_Static_assert(offsetof(Map, form) == GLECMA_ELEMENTS_FORM_OFFSET, "the form is the first word of a map");
_Static_assert(offsetof(Vector, words) == GLECMA_ELEMENT_VECTOR_WORDS, "a vector's words follow its header");
_Static_assert(GLECMA_ELEMENTS_FORM_COUNT == GLECMA_ELEMENTS_RESERVED_FIRST &&
                   GLECMA_ELEMENTS_SPARSE < GLECMA_ELEMENTS_RESERVED_FIRST &&
                   GLECMA_ELEMENTS_RESERVED_LAST == 7,
    "the forms 4 to 7 are the unboxed kinds' and stay unused until they arrive");
_Static_assert(GLECMA_ELEMENT_PLAIN_INFO == (GLECMA_ATTR_ALL | (GLECMA_PROP_DATA << GLECMA_INFO_KIND_SHIFT)),
    "a vector's elements are plain data");

/** @brief The longest vector: one past the largest array index. */
#define VECTOR_MAX UINT32_C(0xFFFFFFFF)

static void vector_trace(GRHEAP_Tracer * tracer, void * payload) {
  Vector * v = payload;
  for (uint32_t i = 0; i < v->length; i++) {
    grheap_trace_word(tracer, &v->words[i]);
  }
}

static void map_trace(GRHEAP_Tracer * tracer, void * payload) {
  Map * m = payload;
  grheap_trace_word(tracer, &m->dict);
}

static GRHEAP_Result no_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result no_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type vector_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript element vector", sizeof(Vector),
    vector_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

static const GRHEAP_Type map_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript element map", sizeof(Map), map_trace,
    NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_element_vector_type(void) {
  return &vector_type;
}

const GRHEAP_Type * glecma_element_map_type(void) {
  return &map_type;
}

/* ---- The slot functions --------------------------------------------------------- */

// The index a helper uses after its bounds check passed: the index itself
// when it is below the bound, and 0 when it is not, under the masking policy
// of the agent's context. Each helper has its own, so that the test can show
// every one masks (glecma_elements_probe).
static inline uint32_t masked(const GLECMA_Agent * agent, uint32_t index, uint32_t bound) {
  return (uint32_t)grcore_index_masked(index, bound, agent->index_masking);
}

static uint32_t get_slot(const GLECMA_Agent * agent, uint32_t index, uint32_t length) {
  return masked(agent, index, length);
}

static uint32_t write_slot(const GLECMA_Agent * agent, uint32_t index, uint32_t length) {
  return masked(agent, index, length);
}

static uint32_t add_slot(const GLECMA_Agent * agent, uint32_t index, uint32_t capacity) {
  return masked(agent, index, capacity);
}

static uint32_t remove_slot(const GLECMA_Agent * agent, uint32_t index, uint32_t length) {
  return masked(agent, index, length);
}

static uint32_t truncate_slot(const GLECMA_Agent * agent, uint32_t index, uint32_t length) {
  return masked(agent, index, length);
}

static uint32_t sparse_slot(const GLECMA_Agent * agent, uint32_t entry, uint32_t used) {
  return masked(agent, entry, used);
}

typedef uint32_t (*SlotFn)(const GLECMA_Agent *, uint32_t, uint32_t);

static const struct {
  SlotFn slot;
  const char * name;
} helpers[GLECMA_ELEMENT_HELPER_COUNT] = {
    [GLECMA_ELEMENT_HELPER_GET] = {get_slot, "get"},
    [GLECMA_ELEMENT_HELPER_WRITE] = {write_slot, "write"},
    [GLECMA_ELEMENT_HELPER_ADD] = {add_slot, "add"},
    [GLECMA_ELEMENT_HELPER_REMOVE] = {remove_slot, "remove"},
    [GLECMA_ELEMENT_HELPER_TRUNCATE] = {truncate_slot, "truncate"},
    [GLECMA_ELEMENT_HELPER_SPARSE] = {sparse_slot, "sparse"},
};

const char * glecma_element_helper_name(GLECMA_ElementHelper helper) {
  return (unsigned)helper < GLECMA_ELEMENT_HELPER_COUNT ? helpers[helper].name : NULL;
}

/* ---- The object's word ------------------------------------------------------------ */

static GLECMA_Value store_of(GLECMA_Value object) {
  return ((const GLECMA_Object *)glecma_cell_of(object))->elements;
}

static GLECMA_ElementsForm form_of(GLECMA_Value store) {
  if (!glecma_value_is_object(store)) {
    return GLECMA_ELEMENTS_NONE;
  }
  return (GLECMA_ElementsForm) * (const uint32_t *)glecma_cell_of(store);
}

static bool is_vector(GLECMA_ElementsForm form) {
  return form == GLECMA_ELEMENTS_PACKED || form == GLECMA_ELEMENTS_HOLEY;
}

static void set_store(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value store) {
  GLECMA_Object * o = glecma_cell_of(object);
  glecma_store(agent, o, &o->elements, store);
}

void glecma_elements_init(GLECMA_Agent * agent, void * object) {
  GLECMA_Object * o = object;
  glecma_store(agent, o, &o->elements, GLECMA_UNDEFINED);
}

void glecma_elements_trace(GRHEAP_Tracer * tracer, void * object) {
  GLECMA_Object * o = object;
  grheap_trace_word(tracer, &o->elements);
}

static GLECMA_Dictionary * dict_of_map(GLECMA_Value store) {
  return glecma_cell_of(((const Map *)glecma_cell_of(store))->dict);
}

/* ---- Reading ------------------------------------------------------------------------ */

GLECMA_ElementsForm glecma_elements_form(GLECMA_Value object) {
  return form_of(store_of(object));
}

uint32_t glecma_elements_count(GLECMA_Value object) {
  GLECMA_Value store = store_of(object);
  GLECMA_ElementsForm form = form_of(store);
  if (is_vector(form)) {
    return ((const Vector *)glecma_cell_of(store))->count;
  }
  return form == GLECMA_ELEMENTS_SPARSE ? dict_of_map(store)->live : 0u;
}

GLECMA_ElementFound glecma_elements_find(const GLECMA_Agent * agent, GLECMA_Value object, uint32_t index) {
  GLECMA_ElementFound f = {false, false, 0, 0};
  GLECMA_Value store = store_of(object);
  GLECMA_ElementsForm form = form_of(store);
  if (is_vector(form)) {
    const Vector * v = glecma_cell_of(store);
    if (index >= v->length) {
      return f;
    }
    uint32_t at = get_slot(agent, index, v->length);
    if (v->words[at] == GLECMA_HOLE) {
      return f;
    }
    f.found = true;
    f.entry = at;
    f.info = GLECMA_ELEMENT_PLAIN_INFO;
    return f;
  }
  if (form == GLECMA_ELEMENTS_SPARSE) {
    GLECMA_Value dict = ((const Map *)glecma_cell_of(store))->dict;
    int64_t e = glecma_dict_find(agent, dict, glecma_key_of_index(index));
    GLECMA_Dictionary * d = glecma_cell_of(dict);
    if (e < 0 || (uint64_t)e >= d->used) {
      return f;
    }
    uint32_t at = sparse_slot(agent, (uint32_t)e, d->used);
    f.found = true;
    f.sparse = true;
    f.entry = at;
    f.info = glecma_dict_info(d)[at];
  }
  return f;
}

GLECMA_Value glecma_elements_value(GLECMA_Value object, const GLECMA_ElementFound * found) {
  GLECMA_Value store = store_of(object);
  if (found->sparse) {
    return dict_of_map(store)->entries[2u * found->entry + 1u];
  }
  return ((const Vector *)glecma_cell_of(store))->words[found->entry];
}

// Puts `n` indices in ascending order by their bytes, the lowest first, each pass keeping the order of the one before;
// `spare` has room for as many. Answers which of the two holds them, or NULL when the caller stopped it.
static uint32_t * sort_indices(uint32_t * a, uint32_t * spare, uint32_t n, GLECMA_WorkPoll * poll) {
  for (uint32_t shift = 0; shift < 32u; shift += 8u) {
    uint32_t start[257] = {0};
    for (uint32_t i = 0; i < n;) {
      const uint32_t from = i, end = n - i > GLECMA_WORK_CHUNK ? i + GLECMA_WORK_CHUNK : n;
      for (; i < end; i++) {
        start[((a[i] >> shift) & 0xFFu) + 1u]++;
      }
      if (!glecma_work_report(poll, end - from)) {
        return NULL;
      }
    }
    if (start[((a[0] >> shift) & 0xFFu) + 1u] == n) {
      continue; // every index has the same byte here
    }
    for (uint32_t b = 0; b < 256u; b++) {
      start[b + 1u] += start[b];
    }
    for (uint32_t i = 0; i < n;) {
      const uint32_t from = i, end = n - i > GLECMA_WORK_CHUNK ? i + GLECMA_WORK_CHUNK : n;
      for (; i < end; i++) {
        spare[start[(a[i] >> shift) & 0xFFu]++] = a[i];
      }
      if (!glecma_work_report(poll, end - from)) {
        return NULL;
      }
    }
    uint32_t * t = a;
    a = spare;
    spare = t;
  }
  return a;
}

uint32_t * glecma_elements_indices(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t * room, uint32_t count,
    GLECMA_WorkPoll * poll) {
  // The store is found again after each report, which may move it; nothing else can change it.
  GLECMA_Value store = store_of(glecma_hv(agent, object));
  const GLECMA_ElementsForm form = form_of(store);
  uint32_t n = 0;
  bool ascending = true;
  if (is_vector(form)) {
    for (uint32_t i = 0; n < count;) {
      const Vector * v = glecma_cell_of(store_of(glecma_hv(agent, object)));
      const uint32_t from = i, end = v->length - i > GLECMA_WORK_CHUNK ? i + GLECMA_WORK_CHUNK : v->length;
      for (; i < end && n < count; i++) {
        if (v->words[i] != GLECMA_HOLE) {
          room[n++] = i;
        }
      }
      if (!glecma_work_report(poll, i - from)) {
        return NULL;
      }
    }
  } else if (form == GLECMA_ELEMENTS_SPARSE) {
    for (uint32_t e = 0; n < count;) {
      const GLECMA_Dictionary * d = dict_of_map(store_of(glecma_hv(agent, object)));
      const uint32_t * info = glecma_dict_info((GLECMA_Dictionary *)d);
      const uint32_t from = e, end = d->used - e > GLECMA_WORK_CHUNK ? e + GLECMA_WORK_CHUNK : d->used;
      for (; e < end && n < count; e++) {
        if ((info[e] & GLECMA_INFO_DELETED) == 0) {
          const uint32_t index = (uint32_t)glecma_key_index(d->entries[2u * e]);
          ascending = ascending && (n == 0 || room[n - 1u] < index);
          room[n++] = index;
        }
      }
      if (!glecma_work_report(poll, e - from)) {
        return NULL;
      }
    }
  }
  return ascending ? room : sort_indices(room, room + count, n, poll);
}

uint32_t glecma_elements_watch_bits(GLECMA_Value object) {
  GLECMA_Value store = store_of(object);
  if (form_of(store) != GLECMA_ELEMENTS_SPARSE) {
    return 0;
  }
  GLECMA_Dictionary * d = dict_of_map(store);
  const uint32_t * info = glecma_dict_info(d);
  uint32_t bits = 0;
  for (uint32_t e = 0; e < d->used; e++) {
    if ((info[e] & GLECMA_INFO_DELETED) == 0) {
      bits |= glecma_info_watch(info[e]);
    }
  }
  return bits;
}

/* ---- Making stores ------------------------------------------------------------------ */

static GLECMA_Result limit(GLECMA_Failure * failure, const char * message, const char * name) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT, message, NULL, name, 0, NULL);
  return GLECMA_ERR_LIMIT;
}

// A new vector of `capacity` words, length 0, in a new handle. A GC point.
static GLECMA_Result vector_new(GLECMA_Agent * agent, uint32_t capacity, GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, &vector_type, offsetof(Vector, words) + (size_t)capacity * sizeof(GLECMA_Value), &cell,
      failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  Vector * v = cell;
  v->form = GLECMA_ELEMENTS_PACKED;
  v->length = 0;
  v->capacity = capacity;
  v->count = 0;
  (void)glecma_handle_set(agent, *out, glecma_value_from_cell(GLECMA_TAG_OBJECT, v));
  return GLECMA_OK;
}

// A new map over a new dictionary of `capacity` entries, in a new handle. A
// GC point.
static GLECMA_Result map_new(GLECMA_Agent * agent, uint32_t capacity, GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Handle dict;
  void * cell = NULL;
  r = glecma_dict_new(agent, capacity, &dict, failure);
  if (r == GLECMA_OK) {
    r = glecma_alloc(agent, &map_type, sizeof(Map), &cell, failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    glecma_handle_drop_last(agent);
    return r;
  }
  Map * m = cell;
  m->form = GLECMA_ELEMENTS_SPARSE;
  m->reserved = 0;
  glecma_store(agent, m, &m->dict, glecma_hv(agent, dict));
  (void)glecma_scope_close(agent);
  (void)glecma_handle_set(agent, *out, glecma_value_from_cell(GLECMA_TAG_OBJECT, m));
  return GLECMA_OK;
}

// Appends a vector's elements to an empty map with room, entry infos
// `info_of` gives (the plain info, or the plain info sealed or frozen).
static void vector_into_map(GLECMA_Agent * agent, GLECMA_Value vector, GLECMA_Value map, uint32_t info) {
  const Vector * v = glecma_cell_of(vector);
  GLECMA_Value dict = ((const Map *)glecma_cell_of(map))->dict;
  for (uint32_t i = 0; i < v->length; i++) {
    if (v->words[i] != GLECMA_HOLE) {
      glecma_dict_append(agent, dict, glecma_key_of_index(i), v->words[i], info);
    }
  }
}

// The map an object's vector becomes, with room for `extra` entries more, in
// a new handle and not yet installed. A GC point.
static GLECMA_Result map_of_vector(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t extra, uint32_t info,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  uint32_t count = glecma_elements_count(glecma_hv(agent, object));
  uint64_t want = (uint64_t)count + extra + count / 2u;
  GLECMA_Result r = map_new(agent, want > UINT32_MAX ? UINT32_MAX : (uint32_t)want, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  vector_into_map(agent, store_of(glecma_hv(agent, object)), glecma_hv(agent, *out), info);
  return GLECMA_OK;
}

/* ---- The going-sparse rule ---------------------------------------------------------------- */

// Whether a vector of `length` words may hold `population` elements.
static bool vector_fits(const GLECMA_Agent * agent, uint64_t length, uint64_t population) {
  const GLECMA_ElementThresholds * t = &agent->element_thresholds;
  uint64_t bound = (uint64_t)t->sparse_ratio * population;
  return length <= (bound > t->dense_min ? bound : t->dense_min);
}

// Whether a map of all plain elements whose highest index is `highest` goes
// back to a vector: half the going-sparse bound, so that a store at the
// boundary does not move back and forth.
static bool vector_refits(const GLECMA_Agent * agent, uint64_t length, uint64_t population) {
  const GLECMA_ElementThresholds * t = &agent->element_thresholds;
  uint64_t bound = (uint64_t)t->sparse_ratio * population / 2u;
  return length <= (bound > t->dense_min / 2u ? bound : t->dense_min / 2u);
}

// The capacity a vector grows to for `need` words: half again, at least four,
// at most the cap.
static uint32_t grown_capacity(uint64_t old_capacity, uint64_t need, uint64_t cap) {
  uint64_t c = old_capacity + old_capacity / 2u;
  c = c < need ? need : c;
  c = c < 4u ? 4u : c;
  c = c > cap ? cap : c;
  return (uint32_t)(c < need ? need : c);
}

/* ---- Changing --------------------------------------------------------------------------- */

void glecma_elements_write(GLECMA_Agent * agent, GLECMA_Value object, const GLECMA_ElementFound * found,
    GLECMA_Value value) {
  GLECMA_Value store = store_of(object);
  if (found->sparse) {
    GLECMA_Dictionary * d = dict_of_map(store);
    if (found->entry >= d->used) {
      return;
    }
    uint32_t at = sparse_slot(agent, found->entry, d->used);
    glecma_store(agent, d, &d->entries[2u * at + 1u], value);
    return;
  }
  Vector * v = glecma_cell_of(store);
  if (found->entry >= v->length) {
    return;
  }
  uint32_t at = write_slot(agent, found->entry, v->length);
  glecma_store(agent, v, &v->words[at], value);
}

// Puts a plain element at `index` in the object's vector, which has the room
// (index below its capacity). Not a GC point.
static void vector_put(GLECMA_Agent * agent, GLECMA_Value object, uint32_t index, GLECMA_Value value) {
  Vector * v = glecma_cell_of(store_of(object));
  if (index >= v->capacity) {
    return;
  }
  uint32_t at = add_slot(agent, index, v->capacity);
  if (at >= v->length) {
    // The words between the old length and this one become holes. Each is
    // zero until written (cleared when last given back, or never used),
    // which traces as a Number, so the length covers it first.
    if (at > v->length) {
      v->form = GLECMA_ELEMENTS_HOLEY;
    }
    for (uint32_t i = v->length; i < at; i++) {
      v->length = i + 1u;
      glecma_store(agent, v, &v->words[i], GLECMA_HOLE);
    }
    v->length = at + 1u;
  }
  glecma_store(agent, v, &v->words[at], value);
  v->count++;
}

// Copies a vector's words into a larger empty one. Not a GC point.
static void vector_copy(GLECMA_Agent * agent, GLECMA_Value from, GLECMA_Value to) {
  const Vector * f = glecma_cell_of(from);
  Vector * t = glecma_cell_of(to);
  for (uint32_t i = 0; i < f->length; i++) {
    t->length = i + 1u;
    glecma_store(agent, t, &t->words[i], f->words[i]);
  }
  t->form = f->form;
  t->count = f->count;
}

// Adds an entry to the object's map, growing its dictionary when full. A GC
// point; a refusal changes nothing.
static GLECMA_Result map_add(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t index, uint32_t info,
    GLECMA_Handle value, GLECMA_Failure * failure) {
  GLECMA_Value store = store_of(glecma_hv(agent, object));
  Map * m = glecma_cell_of(store);
  if (!glecma_dict_make_room(agent, m->dict)) {
    GLECMA_Result r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Handle old, grown;
    r = glecma_handle_new(agent, m->dict, &old, failure);
    if (r == GLECMA_OK) {
      r = glecma_dict_grow(agent, old, &grown, failure);
    }
    if (r != GLECMA_OK) {
      (void)glecma_scope_close(agent);
      return r;
    }
    m = glecma_cell_of(store_of(glecma_hv(agent, object)));
    glecma_store(agent, m, &m->dict, glecma_hv(agent, grown));
    (void)glecma_scope_close(agent);
  }
  m = glecma_cell_of(store_of(glecma_hv(agent, object)));
  glecma_dict_append(agent, m->dict, glecma_key_of_index(index), glecma_hv(agent, value), info);
  return GLECMA_OK;
}

// The highest index of a map whose elements are all plain, or false when one
// is not plain.
static bool map_all_plain(GLECMA_Value store, uint64_t * out_highest) {
  GLECMA_Dictionary * d = dict_of_map(store);
  const uint32_t * info = glecma_dict_info(d);
  uint64_t highest = 0;
  for (uint32_t e = 0; e < d->used; e++) {
    if ((info[e] & GLECMA_INFO_DELETED) != 0) {
      continue;
    }
    if (info[e] != GLECMA_ELEMENT_PLAIN_INFO) {
      return false;
    }
    uint64_t i = glecma_key_index(d->entries[2u * e]);
    highest = i > highest ? i : highest;
  }
  *out_highest = highest;
  return true;
}

// A map of plain elements made a vector of `length` words: allocated, filled
// and installed. A GC point; a refusal leaves the map, which is correct.
static GLECMA_Result map_to_vector(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t length,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle vector;
  r = vector_new(agent, length < 4u ? 4u : length, &vector, failure);
  if (r == GLECMA_OK) {
    GLECMA_Value object_word = glecma_hv(agent, object);
    GLECMA_Dictionary * d = dict_of_map(store_of(object_word));
    const uint32_t * info = glecma_dict_info(d);
    GLECMA_Value vw = glecma_hv(agent, vector);
    Vector * v = glecma_cell_of(vw);
    // Holes first over the whole length, then the elements over them.
    for (uint32_t i = 0; i < length; i++) {
      v->length = i + 1u;
      glecma_store(agent, v, &v->words[i], GLECMA_HOLE);
    }
    for (uint32_t e = 0; e < d->used; e++) {
      if ((info[e] & GLECMA_INFO_DELETED) == 0) {
        uint32_t i = (uint32_t)glecma_key_index(d->entries[2u * e]);
        glecma_store(agent, v, &v->words[i], d->entries[2u * e + 1u]);
        v->count++;
      }
    }
    v->form = v->count == v->length ? GLECMA_ELEMENTS_PACKED : GLECMA_ELEMENTS_HOLEY;
    set_store(agent, object_word, vw);
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_elements_add(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t index, uint32_t info,
    GLECMA_Handle value, GLECMA_Failure * failure) {
  GLECMA_Value ow = glecma_hv(agent, object);
  GLECMA_Value store = store_of(ow);
  GLECMA_ElementsForm form = form_of(store);
  uint64_t count = glecma_elements_count(ow);
  bool plain = info == GLECMA_ELEMENT_PLAIN_INFO;
  uint64_t length_cap = agent->options[GLECMA_OPTION_ELEMENTS_LENGTH];
  if (plain && form != GLECMA_ELEMENTS_SPARSE) {
    uint64_t old_length = is_vector(form) ? ((const Vector *)glecma_cell_of(store))->length : 0u;
    uint64_t need = (uint64_t)index + 1u > old_length ? (uint64_t)index + 1u : old_length;
    if (vector_fits(agent, need, count + 1u)) {
      if (need > length_cap) {
        return limit(failure, "The vector of elements would be longer than the elements_length cap",
            "elements_length");
      }
      uint64_t capacity = is_vector(form) ? ((const Vector *)glecma_cell_of(store))->capacity : 0u;
      if (need > capacity) {
        GLECMA_Result r = glecma_scope_open(agent, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        GLECMA_Handle grown;
        r = vector_new(agent, grown_capacity(capacity, need, length_cap), &grown, failure);
        if (r != GLECMA_OK) {
          (void)glecma_scope_close(agent);
          return r;
        }
        ow = glecma_hv(agent, object);
        GLECMA_Value gw = glecma_hv(agent, grown);
        if (is_vector(form)) {
          vector_copy(agent, store_of(ow), gw);
        }
        set_store(agent, ow, gw);
        (void)glecma_scope_close(agent);
      }
      vector_put(agent, glecma_hv(agent, object), index, glecma_hv(agent, value));
      return GLECMA_OK;
    }
  }
  // The map: the elements' own, or one made now.
  if (count + 1u > agent->options[GLECMA_OPTION_SPARSE_ELEMENTS]) {
    return limit(failure, "The map of elements would have more entries than the sparse_elements cap",
        "sparse_elements");
  }
  if (form != GLECMA_ELEMENTS_SPARSE) {
    GLECMA_Result r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Handle map;
    r = is_vector(form) ? map_of_vector(agent, object, 1u, GLECMA_ELEMENT_PLAIN_INFO, &map, failure)
                        : map_new(agent, 4u, &map, failure);
    if (r != GLECMA_OK) {
      (void)glecma_scope_close(agent);
      return r;
    }
    // The map has room for the entry, so the add below cannot be refused.
    set_store(agent, glecma_hv(agent, object), glecma_hv(agent, map));
    (void)glecma_scope_close(agent);
  }
  GLECMA_Result r = map_add(agent, object, index, info, value, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  // A map of plain elements dense enough goes back to a vector, looked at
  // once per doubling of its population.
  uint64_t live = count + 1u;
  uint64_t highest = 0;
  if (live >= 8u && (live & (live - 1u)) == 0 && map_all_plain(store_of(glecma_hv(agent, object)), &highest) &&
      vector_refits(agent, highest + 1u, live) && highest + 1u <= length_cap) {
    // A refusal leaves the elements in the map, which holds them correctly.
    GLECMA_Failure ignored = GLECMA_FAILURE_INIT;
    (void)map_to_vector(agent, object, (uint32_t)(highest + 1u), &ignored);
  }
  return GLECMA_OK;
}

GLECMA_Result glecma_elements_change(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t index, uint32_t info,
    GLECMA_Handle value, GLECMA_Failure * failure) {
  GLECMA_ElementFound f = glecma_elements_find(agent, glecma_hv(agent, object), index);
  if (!f.found) {
    glecma_failure_set(failure, GLECMA_ERR_INTERNAL, "An element changed that the object does not have", NULL, NULL,
        0, NULL);
    return GLECMA_ERR_INTERNAL;
  }
  if (!f.sparse && info != GLECMA_ELEMENT_PLAIN_INFO) {
    // The element stops being plain: the vector becomes a map first.
    GLECMA_Result r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Handle map;
    r = map_of_vector(agent, object, 0u, GLECMA_ELEMENT_PLAIN_INFO, &map, failure);
    if (r != GLECMA_OK) {
      (void)glecma_scope_close(agent);
      return r;
    }
    set_store(agent, glecma_hv(agent, object), glecma_hv(agent, map));
    (void)glecma_scope_close(agent);
    f = glecma_elements_find(agent, glecma_hv(agent, object), index);
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  if (value != GLECMA_NO_HANDLE) {
    glecma_elements_write(agent, ow, &f, glecma_hv(agent, value));
  }
  if (f.sparse) {
    GLECMA_Dictionary * d = dict_of_map(store_of(ow));
    if (f.entry < d->used) {
      glecma_dict_info(d)[sparse_slot(agent, f.entry, d->used)] = info;
    }
  }
  return GLECMA_OK;
}

// A vector's length after dropping the holes below `length`.
static uint32_t trimmed(const Vector * v, uint32_t length) {
  while (length > 0 && v->words[length - 1u] == GLECMA_HOLE) {
    length--;
  }
  return length;
}

// Shortens a vector to `length` (at most its length) and then past any holes
// it ends with: the vacated words are cleared through the heap's range-clear
// entry before the length falls. An empty vector is dropped. Not a GC point.
static void vector_shorten(GLECMA_Agent * agent, GLECMA_Value object, uint32_t length) {
  Vector * v = glecma_cell_of(store_of(object));
  uint32_t keep = trimmed(v, length);
  (void)grheap_clear_range(agent->heap, v, &v->words[keep], (size_t)(v->length - keep) * sizeof(GLECMA_Value));
  v->length = keep;
  if (v->count == 0) {
    set_store(agent, object, GLECMA_UNDEFINED);
  }
}

void glecma_elements_remove(GLECMA_Agent * agent, GLECMA_Value object, const GLECMA_ElementFound * found) {
  GLECMA_Value store = store_of(object);
  if (found->sparse) {
    GLECMA_Dictionary * d = dict_of_map(store);
    if (found->entry >= d->used) {
      return;
    }
    glecma_dict_delete(agent, ((const Map *)glecma_cell_of(store))->dict, sparse_slot(agent, found->entry, d->used));
    if (d->live == 0) {
      set_store(agent, object, GLECMA_UNDEFINED);
    }
    return;
  }
  Vector * v = glecma_cell_of(store);
  if (found->entry >= v->length) {
    return;
  }
  uint32_t at = remove_slot(agent, found->entry, v->length);
  v->count--;
  if (at + 1u == v->length) {
    // The last element: it and the holes below it leave the vector.
    vector_shorten(agent, object, at);
    return;
  }
  glecma_store(agent, v, &v->words[at], GLECMA_HOLE);
  v->form = GLECMA_ELEMENTS_HOLEY;
}

// Removes entry `e` of the map's dictionary as its [[Delete]] would (ArraySetLength deletes the elements one by one): a
// watched one's watches end, and a write watch is told. Nothing here allocates.
static void truncate_entry(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value dict, uint32_t e) {
  GLECMA_Dictionary * d = glecma_cell_of(dict);
  const uint32_t info = glecma_dict_info(d)[e], watch = glecma_info_watch(info);
  GLECMA_Value key = d->entries[2u * e];
  GLECMA_Value before = glecma_info_kind(info) == GLECMA_PROP_DATA ? d->entries[2u * e + 1u] : GLECMA_ABSENT;
  glecma_dict_delete(agent, dict, sparse_slot(agent, e, d->used));
  if (watch != 0) {
    glecma_watch_forget(agent, object, key);
    if ((watch & GLECMA_WATCH_WRITE) != 0) {
      glecma_watch_notify(agent, GLECMA_WATCH_WRITE, object, key, before, GLECMA_ABSENT);
    }
  }
}

bool glecma_elements_truncate(GLECMA_Agent * agent, GLECMA_Handle object, uint64_t length, uint64_t * out_length,
    GLECMA_WorkPoll * poll) {
  // The object is found again after each report, which may move it; nothing else can change it.
  *out_length = length;
  GLECMA_Value ow = glecma_hv(agent, object);
  const GLECMA_ElementsForm form = form_of(store_of(ow));
  if (is_vector(form)) {
    // Every element of a vector is configurable: none stops the truncation.
    for (;;) {
      ow = glecma_hv(agent, object);
      if (!is_vector(form_of(store_of(ow)))) {
        return true; // no element is left
      }
      Vector * v = glecma_cell_of(store_of(ow));
      if (length >= v->length) {
        return true;
      }
      const uint32_t end = v->length;
      const uint32_t to = end - length > GLECMA_WORK_CHUNK ? end - GLECMA_WORK_CHUNK : (uint32_t)length;
      const uint32_t at = truncate_slot(agent, to, end);
      for (uint32_t i = at; i < end; i++) {
        v->count -= v->words[i] != GLECMA_HOLE;
      }
      vector_shorten(agent, ow, at);
      if (!glecma_work_report(poll, end - at)) {
        return false;
      }
    }
  }
  if (form != GLECMA_ELEMENTS_SPARSE) {
    return true;
  }
  // The highest element at or past `length` that is not configurable stops the deletion one above it; every element
  // above that goes.
  GLECMA_Dictionary * d = dict_of_map(store_of(ow));
  uint64_t stop = length;
  for (uint32_t e = 0; e < d->used;) {
    const uint32_t from = e, end = d->used - e > GLECMA_WORK_CHUNK ? e + GLECMA_WORK_CHUNK : d->used;
    const uint32_t * info = glecma_dict_info(d);
    for (; e < end; e++) {
      if ((info[e] & GLECMA_INFO_DELETED) != 0 || (info[e] & GLECMA_ATTR_CONFIGURABLE) != 0) {
        continue;
      }
      const uint64_t i = glecma_key_index(d->entries[2u * e]);
      if (i >= length && i + 1u > stop) {
        stop = i + 1u;
      }
    }
    if (!glecma_work_report(poll, end - from)) {
      return false;
    }
    d = dict_of_map(store_of(glecma_hv(agent, object)));
  }
  uint32_t done = 0;
  for (uint32_t e = d->used; e-- > 0;) {
    // A delete from the end gives back the deleted entries below it, so `used` can fall below the next entry looked at.
    if (e < d->used && (glecma_dict_info(d)[e] & GLECMA_INFO_DELETED) == 0 && glecma_key_index(d->entries[2u * e]) >= stop) {
      ow = glecma_hv(agent, object);
      truncate_entry(agent, ow, ((const Map *)glecma_cell_of(store_of(ow)))->dict, e);
    }
    if (++done == GLECMA_WORK_CHUNK) {
      done = 0;
      if (!glecma_work_report(poll, GLECMA_WORK_CHUNK)) {
        return false;
      }
      d = dict_of_map(store_of(glecma_hv(agent, object)));
    }
  }
  if (d->live == 0) {
    set_store(agent, glecma_hv(agent, object), GLECMA_UNDEFINED);
  }
  *out_length = stop;
  return true;
}

uint32_t glecma_elements_truncate_work(GLECMA_Value object, uint64_t length) {
  GLECMA_Value store = store_of(object);
  const GLECMA_ElementsForm form = form_of(store);
  if (is_vector(form)) {
    const uint32_t n = ((const Vector *)glecma_cell_of(store))->length;
    return length < n ? n - (uint32_t)length : 0;
  }
  return form == GLECMA_ELEMENTS_SPARSE ? dict_of_map(store)->used : 0;
}

/* ---- Integrity levels ---------------------------------------------------------------------- */

static uint32_t with_level(uint32_t info, GLECMA_IntegrityLevel level) {
  uint32_t x = info & ~GLECMA_ATTR_CONFIGURABLE;
  if (level == GLECMA_INTEGRITY_FROZEN && glecma_info_kind(x) != GLECMA_PROP_ACCESSOR) {
    x &= ~GLECMA_ATTR_WRITABLE;
  }
  return x;
}

bool glecma_elements_integrity_changes(GLECMA_Value object, GLECMA_IntegrityLevel level) {
  GLECMA_Value store = store_of(object);
  GLECMA_ElementsForm form = form_of(store);
  if (is_vector(form)) {
    return ((const Vector *)glecma_cell_of(store))->count > 0;
  }
  if (form != GLECMA_ELEMENTS_SPARSE) {
    return false;
  }
  GLECMA_Dictionary * d = dict_of_map(store);
  const uint32_t * info = glecma_dict_info(d);
  for (uint32_t e = 0; e < d->used; e++) {
    if ((info[e] & GLECMA_INFO_DELETED) == 0 && with_level(info[e], level) != info[e]) {
      return true;
    }
  }
  return false;
}

GLECMA_Result glecma_elements_integrity_prepare(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_IntegrityLevel level, GLECMA_Handle * out_prepared, GLECMA_Failure * failure) {
  *out_prepared = GLECMA_NO_HANDLE;
  if (!is_vector(glecma_elements_form(glecma_hv(agent, object)))) {
    return GLECMA_OK;
  }
  return map_of_vector(agent, object, 0u, with_level(GLECMA_ELEMENT_PLAIN_INFO, level), out_prepared, failure);
}

void glecma_elements_integrity_apply(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_IntegrityLevel level,
    GLECMA_Handle prepared) {
  if (prepared != GLECMA_NO_HANDLE) {
    set_store(agent, object, glecma_hv(agent, prepared));
    return;
  }
  GLECMA_Value store = store_of(object);
  if (form_of(store) != GLECMA_ELEMENTS_SPARSE) {
    return;
  }
  GLECMA_Dictionary * d = dict_of_map(store);
  uint32_t * info = glecma_dict_info(d);
  for (uint32_t e = 0; e < d->used; e++) {
    if ((info[e] & GLECMA_INFO_DELETED) == 0) {
      info[e] = with_level(info[e], level);
    }
  }
}

/* ---- What a test reads ------------------------------------------------------------------------ */

bool glecma_elements_probe(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_ElementHelper helper,
    uint32_t index, uint64_t * out_slot) {
  if ((unsigned)helper >= GLECMA_ELEMENT_HELPER_COUNT || out_slot == NULL) {
    return false;
  }
  GLECMA_Value store = store_of(object);
  GLECMA_ElementsForm form = form_of(store);
  uint32_t bound;
  if (helper == GLECMA_ELEMENT_HELPER_SPARSE) {
    if (form != GLECMA_ELEMENTS_SPARSE) {
      return false;
    }
    bound = dict_of_map(store)->used;
  } else {
    if (!is_vector(form)) {
      return false;
    }
    const Vector * v = glecma_cell_of(store);
    bound = helper == GLECMA_ELEMENT_HELPER_ADD ? v->capacity : v->length;
  }
  *out_slot = helpers[helper].slot(agent, index, bound);
  return true;
}

GLECMA_ElementStats glecma_elements_stats(GLECMA_Value object) {
  GLECMA_ElementStats s = {GLECMA_ELEMENTS_NONE, 0, 0, 0};
  GLECMA_Value store = store_of(object);
  s.form = form_of(store);
  if (is_vector(s.form)) {
    const Vector * v = glecma_cell_of(store);
    s.count = v->count;
    s.length = v->length;
    s.capacity = v->capacity;
  } else if (s.form == GLECMA_ELEMENTS_SPARSE) {
    const GLECMA_Dictionary * d = dict_of_map(store);
    s.count = d->live;
    s.length = d->used;
    s.capacity = d->capacity;
  }
  return s;
}
