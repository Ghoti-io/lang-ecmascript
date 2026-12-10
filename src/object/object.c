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
 * Ordinary objects: slot storage, the essential internal methods of clause
 * 10.1, the location record, the watch bits and lazy data slots.
 *
 * **Storage.** Property i of an object whose shape is not a dictionary's is
 * in slot i: inline when i is below the object's inline capacity, otherwise
 * in the named store. The counts the trace functions read (`inline_used`, the
 * store's `used`) always equal the slots the shape names, so a slot leaves
 * the traced set only by a delete of the last property, which clears it
 * through the heap's range-clear entry before the count falls.
 *
 * **GC points.** Every allocation is one, and objects can move. Every heap
 * value a function needs after one is held in a handle, and every cell
 * pointer is found again from its handle after one. An operation makes every
 * allocation it needs before it changes anything, so a refusal changes
 * nothing.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "key/key.h"
#include "key/key_internal.h"
#include "object/elements.h"
#include "object/object_internal.h"
#include "value/equal.h"

#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/store.h>

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---- Heap types ----------------------------------------------------------------- */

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

_Static_assert(offsetof(GLECMA_Object, inline_slots) == GLECMA_OBJECT_HEADER, "the inline slots' offset");

static void object_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Object * o = payload;
  grheap_trace_word(tracer, &o->shape);
  grheap_trace_word(tracer, &o->slots);
  glecma_elements_trace(tracer, o);
  grheap_trace_word(tracer, &o->info);
  for (uint32_t i = 0; i < o->inline_used; i++) {
    grheap_trace_word(tracer, &o->inline_slots[i]);
  }
}

static void store_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_NamedStore * s = payload;
  for (uint32_t i = 0; i < s->used; i++) {
    grheap_trace_word(tracer, &s->words[i]);
  }
}

static void pair_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_AccessorPair * p = payload;
  grheap_trace_word(tracer, &p->get);
  grheap_trace_word(tracer, &p->set);
}

static const GRHEAP_Type object_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript ordinary object",
    GLECMA_OBJECT_HEADER, object_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

static const GRHEAP_Type named_store_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript named store",
    sizeof(GLECMA_NamedStore), store_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

static const GRHEAP_Type accessor_pair_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript accessor pair",
    sizeof(GLECMA_AccessorPair), pair_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_object_type(void) {
  return &object_type;
}

const GRHEAP_Type * glecma_named_store_type(void) {
  return &named_store_type;
}

const GRHEAP_Type * glecma_accessor_pair_type(void) {
  return &accessor_pair_type;
}

bool glecma_value_is_ordinary_object(const GLECMA_Agent * agent, GLECMA_Value v) {
  return agent != NULL && glecma_value_is_object(v) &&
         grheap_type_of(agent->heap, glecma_value_cell(v)) == &object_type;
}

/* ---- Checks ------------------------------------------------------------------------ */

static bool failure_ok(const GLECMA_Failure * failure) {
  return failure == NULL || failure->size >= GLECMA_FAILURE_HEADER_SIZE;
}

static bool is_key(const GLECMA_Agent * agent, GLECMA_Value k) {
  return glecma_key_is_index(k) || glecma_key_is_symbol(k) || (glecma_key_is_atom(k) && glecma_value_is_atom(agent, k));
}

static GLECMA_Result check(const GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Failure * failure) {
  if (!glecma_value_is_ordinary_object(agent, glecma_hv(agent, object))) {
    return glecma_object_invalid(failure, "The handle does not hold an ordinary object");
  }
  if (key != GLECMA_NO_HANDLE) {
    GLECMA_Value k = GLECMA_UNDEFINED;
    if (glecma_handle_get(agent, key, &k) != GLECMA_OK || !is_key(agent, k)) {
      return glecma_object_invalid(failure, "The handle does not hold a property key");
    }
  }
  return GLECMA_OK;
}

static GLECMA_Result limit(GLECMA_Failure * failure, const char * message, const char * name) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT, message, NULL, name, 0, NULL);
  return GLECMA_ERR_LIMIT;
}

/* ---- Storage --------------------------------------------------------------------- */

static GLECMA_Object * obj_of(const GLECMA_Agent * agent, GLECMA_Handle h) {
  return glecma_cell_of(glecma_hv(agent, h));
}

static GLECMA_Shape * shape_of(const GLECMA_Object * o) {
  return glecma_cell_of(o->shape);
}

static bool is_dict(const GLECMA_Object * o) {
  return (shape_of(o)->flags & GLECMA_SHAPE_DICTIONARY) != 0;
}

// Slot i of an object that is not a dictionary, and the cell that holds it.
static GLECMA_Value * slot_ptr(GLECMA_Object * o, uint32_t i, void ** out_holder) {
  if (i < o->inline_capacity) {
    *out_holder = o;
    return &o->inline_slots[i];
  }
  GLECMA_NamedStore * s = glecma_cell_of(o->slots);
  *out_holder = s;
  return &s->words[i - o->inline_capacity];
}

/** @brief An own property found: the entry (the slot, for a shape's; the
 *  element layer's slot or entry, for an element) and its info. */
typedef struct {
  bool found;
  bool dict;
  uint32_t index;
  uint32_t info;
  bool element; ///< An array-index key: the element layer's.
  bool sparse;  ///< An element in a map.
} Own;

// Whether a key is an element's: an array index, 0 to 2^32 - 2. The integer
// indices above are named properties.
static bool element_key(GLECMA_Value key) {
  return glecma_key_is_array_index(key);
}

static uint32_t element_index(GLECMA_Value key) {
  return (uint32_t)glecma_key_index(key);
}

static GLECMA_ElementFound element_of(const Own * w) {
  GLECMA_ElementFound f = {w->found, w->sparse, w->index, w->info};
  return f;
}

static Own own_find(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key) {
  Own w = {false, false, 0, 0, false, false};
  if (element_key(key)) {
    GLECMA_ElementFound f = glecma_elements_find(agent, object, element_index(key));
    w.found = f.found;
    w.index = f.entry;
    w.info = f.info;
    w.element = true;
    w.sparse = f.sparse;
    return w;
  }
  const GLECMA_Object * o = glecma_cell_of(object);
  if (is_dict(o)) {
    int64_t e = glecma_dict_find(agent, o->slots, key);
    if (e >= 0) {
      w.found = true;
      w.dict = true;
      w.index = (uint32_t)e;
      w.info = glecma_dict_info(glecma_cell_of(o->slots))[e];
    }
    return w;
  }
  int64_t e = glecma_shape_find(agent, o->shape, key);
  if (e >= 0) {
    w.found = true;
    w.index = (uint32_t)e;
    w.info = glecma_shape_info_at(o->shape, (uint32_t)e);
  }
  return w;
}

static GLECMA_Value own_value(GLECMA_Value object, const Own * w) {
  if (w->element) {
    GLECMA_ElementFound f = element_of(w);
    return glecma_elements_value(object, &f);
  }
  GLECMA_Object * o = glecma_cell_of(object);
  if (w->dict) {
    GLECMA_Dictionary * d = glecma_cell_of(o->slots);
    return d->entries[2u * w->index + 1u];
  }
  void * holder = NULL;
  return *slot_ptr(o, w->index, &holder);
}

static void own_store(GLECMA_Agent * agent, GLECMA_Value object, const Own * w, GLECMA_Value v) {
  if (w->element) {
    GLECMA_ElementFound f = element_of(w);
    glecma_elements_write(agent, object, &f, v);
    return;
  }
  GLECMA_Object * o = glecma_cell_of(object);
  if (w->dict) {
    GLECMA_Dictionary * d = glecma_cell_of(o->slots);
    glecma_store(agent, d, &d->entries[2u * w->index + 1u], v);
    return;
  }
  void * holder = NULL;
  GLECMA_Value * slot = slot_ptr(o, w->index, &holder);
  glecma_store(agent, holder, slot, v);
}

// The named properties: what the object_properties cap counts. The elements
// have caps of their own.
static uint32_t own_count(const GLECMA_Object * o) {
  return is_dict(o) ? ((const GLECMA_Dictionary *)glecma_cell_of(o->slots))->live : shape_of(o)->count;
}

/* ---- Making objects -------------------------------------------------------------- */

GLECMA_Result glecma_object_new(GLECMA_Agent * agent, uint32_t type, GLECMA_Handle proto, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL || type >= glecma_object_type_count(agent)) {
    return glecma_object_invalid(failure, "A NULL agent or output, or a type that is not registered");
  }
  GLECMA_Value p = proto == GLECMA_NO_HANDLE ? GLECMA_NULL : glecma_hv(agent, proto);
  if (p != GLECMA_NULL && !glecma_value_is_ordinary_object(agent, p)) {
    return glecma_object_invalid(failure, "The prototype is neither an ordinary object nor null");
  }
  GLECMA_Handle result;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &result, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  // The shape: the root for a null prototype; the prototype's initial shape
  // for an ordinary object; otherwise the transition from the type's root.
  GLECMA_Handle shape = GLECMA_NO_HANDLE;
  GLECMA_Handle root = GLECMA_NO_HANDLE;
  bool dictionary = false;
  if (p == GLECMA_NULL) {
    r = glecma_shape_root(agent, type, &shape, failure);
  } else if (type == GLECMA_OBJECT_TYPE_ORDINARY) {
    r = glecma_shape_initial(agent, proto, &shape, failure);
  } else {
    r = glecma_shape_root(agent, type, &root, failure);
    if (r == GLECMA_OK) {
      GLECMA_Transition label = {GLECMA_MADE_PROTO, GLECMA_NO_HANDLE, 0, proto};
      r = glecma_shape_transition(agent, root, &label, &shape, failure);
    }
    if (r == GLECMA_OK && shape == GLECMA_NO_HANDLE) {
      dictionary = true;
      r = glecma_shape_new_dictionary(agent, root, &shape, failure);
    }
  }
  GLECMA_Handle dict = GLECMA_NO_HANDLE;
  if (r == GLECMA_OK && dictionary) {
    r = glecma_dict_new(agent, 4u, &dict, failure);
  }
  uint32_t inline_capacity = dictionary ? 0u : agent->thresholds.inline_slots;
  void * cell = NULL;
  if (r == GLECMA_OK) {
    r = glecma_alloc(agent, &object_type, GLECMA_OBJECT_HEADER + (size_t)inline_capacity * sizeof(GLECMA_Value),
        &cell, failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Object * o = cell;
  o->inline_capacity = inline_capacity;
  o->inline_used = 0;
  GLECMA_Value shape_word = glecma_hv(agent, shape);
  if (dictionary) {
    GLECMA_Shape * s = glecma_cell_of(shape_word);
    glecma_store(agent, s, &s->proto, glecma_hv(agent, proto));
  }
  glecma_store(agent, o, &o->shape, shape_word);
  glecma_store(agent, o, &o->slots, dictionary ? glecma_hv(agent, dict) : GLECMA_UNDEFINED);
  glecma_elements_init(agent, o);
  glecma_store(agent, o, &o->info, GLECMA_UNDEFINED);
  (void)glecma_scope_close(agent);
  (void)glecma_handle_set(agent, result, glecma_value_from_cell(GLECMA_TAG_OBJECT, o));
  *out_handle = result;
  return glecma_object_ok(failure);
}

/* ---- The dictionary form -------------------------------------------------------------- */

// The watch bits and lazy flag of a dictionary, from its live entries.
static void dict_refresh_flags(GLECMA_Object * o) {
  GLECMA_Shape * s = shape_of(o);
  GLECMA_Dictionary * d = glecma_cell_of(o->slots);
  const uint32_t * info = glecma_dict_info(d);
  uint32_t flags = 0;
  for (uint32_t e = 0; e < d->used; e++) {
    if ((info[e] & GLECMA_INFO_DELETED) == 0) {
      flags |= glecma_info_watch(info[e]) << GLECMA_SHAPE_WATCH_SHIFT;
      if (glecma_info_kind(info[e]) == GLECMA_PROP_LAZY) {
        flags |= GLECMA_SHAPE_LAZY;
      }
    }
  }
  s->flags = (s->flags & ~(GLECMA_SHAPE_WATCH_MASK | GLECMA_SHAPE_LAZY)) | flags;
}

// Moves an object to the dictionary form with room for `extra` entries more:
// a dictionary shape of its own and a dictionary holding its properties in
// order. Its slots are cleared before their count falls. A GC point.
static GLECMA_Result to_dictionary(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t extra,
    GLECMA_Failure * failure) {
  GLECMA_Object * o = obj_of(agent, object);
  if (is_dict(o)) {
    return GLECMA_OK;
  }
  uint32_t n = shape_of(o)->count;
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle shape, dict, dshape;
  r = glecma_handle_new(agent, o->shape, &shape, failure);
  if (r == GLECMA_OK) {
    uint64_t want = (uint64_t)n + extra + n / 2u;
    r = glecma_dict_new(agent, want > UINT32_MAX ? UINT32_MAX : (uint32_t)want, &dict, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_shape_new_dictionary(agent, shape, &dshape, failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  o = obj_of(agent, object);
  GLECMA_Value d = glecma_hv(agent, dict);
  for (uint32_t i = 0; i < n; i++) {
    void * holder = NULL;
    glecma_dict_append(agent, d, glecma_shape_key_at(o->shape, i), *slot_ptr(o, i, &holder),
        glecma_shape_info_at(o->shape, i));
  }
  (void)grheap_clear_range(agent->heap, o, &o->inline_slots[0], (size_t)o->inline_used * sizeof(GLECMA_Value));
  o->inline_used = 0;
  glecma_store(agent, o, &o->slots, d);
  glecma_store(agent, o, &o->shape, glecma_hv(agent, dshape));
  dict_refresh_flags(o);
  (void)glecma_scope_close(agent);
  glecma_chain_changed(agent, glecma_hv(agent, object), GLECMA_CELL_STORE_PROTOTYPE_CHAIN_DICTIONARY_ENTERED);
  return GLECMA_OK;
}

/* ---- Adding, changing and deleting ------------------------------------------------------ */

static GLECMA_Result alloc_pair(GLECMA_Agent * agent, GLECMA_Handle get, GLECMA_Handle set, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, &accessor_pair_type, sizeof(GLECMA_AccessorPair), &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_AccessorPair * p = cell;
  glecma_store(agent, p, &p->get, get == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED : glecma_hv(agent, get));
  glecma_store(agent, p, &p->set, set == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED : glecma_hv(agent, set));
  (void)glecma_handle_set(agent, *out, glecma_value_from_cell(GLECMA_TAG_OBJECT, p));
  return GLECMA_OK;
}

// Adds an own property the object does not have, extensible: entry `info`,
// slot value the word in `value`. An element is the element layer's, and
// invalidates the no-indexed-property cells naming the object as the store
// `element_store` (the route that added it). A GC point; a refusal changes
// nothing.
static GLECMA_Result own_add(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, uint32_t info,
    GLECMA_Handle value, GLECMA_CellStore element_store, GLECMA_Failure * failure) {
  if (element_key(glecma_hv(agent, key))) {
    GLECMA_Result added = glecma_elements_add(agent, object, element_index(glecma_hv(agent, key)), info, value, failure);
    if (added == GLECMA_OK) {
      glecma_indexed_added(agent, glecma_hv(agent, object), element_store);
    }
    return added;
  }
  GLECMA_Object * o = obj_of(agent, object);
  uint32_t n = own_count(o);
  if ((uint64_t)n + 1u > agent->options[GLECMA_OPTION_OBJECT_PROPERTIES]) {
    return limit(failure, "The object would have more own properties than the object_properties cap",
        "object_properties");
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!is_dict(o) && n + 1u > agent->thresholds.dictionary_properties) {
    r = to_dictionary(agent, object, 1u, failure);
  }
  GLECMA_Handle store = GLECMA_NO_HANDLE, child = GLECMA_NO_HANDLE;
  o = obj_of(agent, object);
  if (r == GLECMA_OK && !is_dict(o)) {
    // Room for slot n first, then the shape; either refusal changes nothing.
    if (n >= o->inline_capacity) {
      uint32_t at = n - o->inline_capacity;
      const GLECMA_NamedStore * old = glecma_value_is_object(o->slots) ? glecma_cell_of(o->slots) : NULL;
      if (old == NULL || at >= old->capacity) {
        uint32_t capacity = at < 2u ? 4u : at * 2u;
        r = glecma_handle_new(agent, GLECMA_UNDEFINED, &store, failure);
        void * cell = NULL;
        if (r == GLECMA_OK) {
          r = glecma_alloc(agent, &named_store_type,
              offsetof(GLECMA_NamedStore, words) + (size_t)capacity * sizeof(GLECMA_Value), &cell, failure);
        }
        if (r == GLECMA_OK) {
          GLECMA_NamedStore * s = cell;
          s->capacity = capacity;
          s->used = 0;
          (void)glecma_handle_set(agent, store, glecma_value_from_cell(GLECMA_TAG_OBJECT, s));
        }
      }
    }
    GLECMA_Handle shape = GLECMA_NO_HANDLE;
    if (r == GLECMA_OK) {
      r = glecma_handle_new(agent, obj_of(agent, object)->shape, &shape, failure);
    }
    if (r == GLECMA_OK) {
      GLECMA_Transition label = {GLECMA_MADE_ADD, key, info, GLECMA_NO_HANDLE};
      r = glecma_shape_transition(agent, shape, &label, &child, failure);
    }
    if (r == GLECMA_OK && child == GLECMA_NO_HANDLE) {
      r = to_dictionary(agent, object, 1u, failure);
    }
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  o = obj_of(agent, object);
  if (!is_dict(o)) {
    if (store != GLECMA_NO_HANDLE) {
      GLECMA_Value sw = glecma_hv(agent, store);
      GLECMA_NamedStore * s = glecma_cell_of(sw);
      if (glecma_value_is_object(o->slots)) {
        GLECMA_NamedStore * old = glecma_cell_of(o->slots);
        for (uint32_t i = 0; i < old->used; i++) {
          s->used = i + 1u;
          glecma_store(agent, s, &s->words[i], old->words[i]);
        }
      }
      glecma_store(agent, o, &o->slots, sw);
    }
    // The count first, then the word: the slot is zero (cleared when it was
    // last given back), which traces as a Number.
    void * holder = NULL;
    if (n < o->inline_capacity) {
      o->inline_used = n + 1u;
    } else {
      ((GLECMA_NamedStore *)glecma_cell_of(o->slots))->used = n - o->inline_capacity + 1u;
    }
    GLECMA_Value * slot = slot_ptr(o, n, &holder);
    glecma_store(agent, holder, slot, glecma_hv(agent, value));
    glecma_store(agent, o, &o->shape, glecma_hv(agent, child));
  } else {
    if (!glecma_dict_make_room(agent, o->slots)) {
      GLECMA_Handle old, grown;
      r = glecma_handle_new(agent, o->slots, &old, failure);
      if (r == GLECMA_OK) {
        r = glecma_dict_grow(agent, old, &grown, failure);
      }
      if (r != GLECMA_OK) {
        (void)glecma_scope_close(agent);
        return r;
      }
      o = obj_of(agent, object);
      glecma_store(agent, o, &o->slots, glecma_hv(agent, grown));
    }
    glecma_dict_append(agent, o->slots, glecma_hv(agent, key), glecma_hv(agent, value), info);
    shape_of(o)->flags |= (glecma_info_watch(info) << GLECMA_SHAPE_WATCH_SHIFT) |
                          (glecma_info_kind(info) == GLECMA_PROP_LAZY ? GLECMA_SHAPE_LAZY : 0u);
  }
  (void)glecma_scope_close(agent);
  glecma_chain_changed(agent, glecma_hv(agent, object), GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_ADDED);
  return GLECMA_OK;
}

// Changes an own property the object has: its entry becomes `info` (by a
// reconfigure or watch transition, or in place in a dictionary) and, when
// `value` is a handle, its slot the word it holds. `store` is the cells.def
// store to report, or GLECMA_CELL_STORE_COUNT for none. A GC point.
// An element's change is the element layer's, and invalidates no
// prototype-chain cell: those stand for named lookups (the no-indexed-property
// cell stands for indexed ones, and only an element added falsifies it).
static GLECMA_Result own_change(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_ShapeMade made,
    uint32_t label_info, uint32_t info, GLECMA_Handle value, GLECMA_CellStore store, GLECMA_Failure * failure) {
  if (element_key(glecma_hv(agent, key))) {
    return glecma_elements_change(agent, object, element_index(glecma_hv(agent, key)), info, value, failure);
  }
  GLECMA_Object * o = obj_of(agent, object);
  GLECMA_Handle child = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  Own w = own_find(agent, glecma_hv(agent, object), glecma_hv(agent, key));
  if (!is_dict(o) && w.info != info) {
    GLECMA_Handle shape;
    r = glecma_handle_new(agent, o->shape, &shape, failure);
    if (r == GLECMA_OK) {
      GLECMA_Transition label = {made, key, label_info, GLECMA_NO_HANDLE};
      r = glecma_shape_transition(agent, shape, &label, &child, failure);
    }
    if (r == GLECMA_OK && child == GLECMA_NO_HANDLE) {
      r = to_dictionary(agent, object, 0u, failure);
    }
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  w = own_find(agent, ow, glecma_hv(agent, key));
  o = glecma_cell_of(ow);
  if (value != GLECMA_NO_HANDLE) {
    own_store(agent, ow, &w, glecma_hv(agent, value));
  }
  if (w.dict) {
    glecma_dict_info(glecma_cell_of(o->slots))[w.index] = info;
    dict_refresh_flags(o);
  } else if (child != GLECMA_NO_HANDLE) {
    glecma_store(agent, o, &o->shape, glecma_hv(agent, child));
  }
  (void)glecma_scope_close(agent);
  if (store != GLECMA_CELL_STORE_COUNT) {
    glecma_chain_changed(agent, ow, store);
  }
  return GLECMA_OK;
}

// Makes a lazy own property's value, if the object has one for `key`: the
// materializer runs, then the property becomes the data property it stood
// for. A GC point; a refusal leaves it lazy.
static GLECMA_Result materialize(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Failure * failure) {
  Own w = own_find(agent, glecma_hv(agent, object), glecma_hv(agent, key));
  if (!w.found || glecma_info_kind(w.info) != GLECMA_PROP_LAZY) {
    return GLECMA_OK;
  }
  GLECMA_MaterializeFn fn = glecma_materializer_fn((GLECMA_Materializer)glecma_info_materializer(w.info));
  GLECMA_Value argument = own_value(glecma_hv(agent, object), &w);
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle value;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, failure);
  if (r == GLECMA_OK) {
    r = fn == NULL ? glecma_object_invalid(failure, "A lazy slot names no materializer")
                   : fn(agent, argument, value, failure);
  }
  if (r == GLECMA_OK) {
    uint32_t info = glecma_info_make(glecma_info_attrs(w.info), GLECMA_PROP_DATA, glecma_info_watch(w.info), 0u);
    r = own_change(agent, object, key, GLECMA_MADE_RECONFIGURE, info, info, value, GLECMA_CELL_STORE_COUNT, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

/* ---- Reading descriptors ---------------------------------------------------------------- */

static bool is_accessor_desc(const GLECMA_PropertyDescriptor * d) {
  return (d->fields & (GLECMA_DESC_GET | GLECMA_DESC_SET)) != 0;
}

static bool is_data_desc(const GLECMA_PropertyDescriptor * d) {
  return (d->fields & (GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE)) != 0;
}

GLECMA_Value glecma_accessor_pair_get(GLECMA_Value pair) {
  return ((const GLECMA_AccessorPair *)glecma_cell_of(pair))->get;
}

GLECMA_Value glecma_accessor_pair_set(GLECMA_Value pair) {
  return ((const GLECMA_AccessorPair *)glecma_cell_of(pair))->set;
}

GLECMA_Result glecma_object_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    bool * out_found, GLECMA_PropertyDescriptor * out_desc, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_found == NULL || out_desc == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = materialize(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  Own w = own_find(agent, ow, glecma_hv(agent, key));
  *out_found = w.found;
  GLECMA_PropertyDescriptor d = {0, false, false, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  if (!w.found) {
    *out_desc = d;
    return glecma_object_ok(failure);
  }
  uint32_t attrs = glecma_info_attrs(w.info);
  d.enumerable = (attrs & GLECMA_ATTR_ENUMERABLE) != 0;
  d.configurable = (attrs & GLECMA_ATTR_CONFIGURABLE) != 0;
  GLECMA_Value v = own_value(ow, &w);
  if (glecma_info_kind(w.info) == GLECMA_PROP_ACCESSOR) {
    d.fields = GLECMA_DESC_GET | GLECMA_DESC_SET | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    r = glecma_handle_new(agent, glecma_accessor_pair_get(v), &d.get, failure);
    if (r == GLECMA_OK) {
      r = glecma_handle_new(agent, glecma_accessor_pair_set(v), &d.set, failure);
      if (r != GLECMA_OK) {
        glecma_handle_drop_last(agent);
      }
    }
  } else {
    d.fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    d.writable = (attrs & GLECMA_ATTR_WRITABLE) != 0;
    r = glecma_handle_new(agent, v, &d.value, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  *out_desc = d;
  return glecma_object_ok(failure);
}

/* ---- ValidateAndApplyPropertyDescriptor ------------------------------------------------- */

static bool desc_value_same(const GLECMA_Agent * agent, GLECMA_Handle h, GLECMA_Value current) {
  return glecma_same_value(h == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED : glecma_hv(agent, h), current);
}

static GLECMA_Value desc_word(const GLECMA_Agent * agent, GLECMA_Handle h) {
  return h == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED : glecma_hv(agent, h);
}

// `element_store` is the route reported when the define adds an element: a
// define, or a set that made the property.
static GLECMA_Result define(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_CellStore element_store, bool * out_ok, GLECMA_Failure * failure) {
  *out_ok = false;
  GLECMA_Result r = materialize(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  Own w = own_find(agent, ow, glecma_hv(agent, key));
  const GLECMA_Object * o = glecma_cell_of(ow);
  uint32_t f = desc->fields;
  if (!w.found) {
    if ((shape_of(o)->flags & GLECMA_SHAPE_EXTENSIBLE) == 0) {
      return glecma_object_ok(failure);
    }
    uint32_t attrs = ((f & GLECMA_DESC_ENUMERABLE) && desc->enumerable ? GLECMA_ATTR_ENUMERABLE : 0u) |
                     ((f & GLECMA_DESC_CONFIGURABLE) && desc->configurable ? GLECMA_ATTR_CONFIGURABLE : 0u);
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Handle value = GLECMA_NO_HANDLE;
    uint32_t kind = GLECMA_PROP_DATA;
    if (is_accessor_desc(desc)) {
      kind = GLECMA_PROP_ACCESSOR;
      r = alloc_pair(agent, (f & GLECMA_DESC_GET) ? desc->get : GLECMA_NO_HANDLE,
          (f & GLECMA_DESC_SET) ? desc->set : GLECMA_NO_HANDLE, &value, failure);
    } else {
      attrs |= (f & GLECMA_DESC_WRITABLE) && desc->writable ? GLECMA_ATTR_WRITABLE : 0u;
      r = glecma_handle_new(agent, (f & GLECMA_DESC_VALUE) ? desc_word(agent, desc->value) : GLECMA_UNDEFINED,
          &value, failure);
    }
    if (r == GLECMA_OK) {
      r = own_add(agent, object, key, glecma_info_make(attrs, kind, 0u, 0u), value, element_store, failure);
    }
    (void)glecma_scope_close(agent);
    *out_ok = r == GLECMA_OK;
    return r == GLECMA_OK ? glecma_object_ok(failure) : r;
  }
  if (f == 0) {
    *out_ok = true;
    return glecma_object_ok(failure);
  }
  uint32_t attrs = glecma_info_attrs(w.info);
  bool accessor = glecma_info_kind(w.info) == GLECMA_PROP_ACCESSOR;
  GLECMA_Value current = own_value(ow, &w);
  bool configurable = (attrs & GLECMA_ATTR_CONFIGURABLE) != 0;
  bool enumerable = (attrs & GLECMA_ATTR_ENUMERABLE) != 0;
  if (!configurable) {
    if ((f & GLECMA_DESC_CONFIGURABLE) && desc->configurable) {
      return glecma_object_ok(failure);
    }
    if ((f & GLECMA_DESC_ENUMERABLE) && desc->enumerable != enumerable) {
      return glecma_object_ok(failure);
    }
    bool generic = !is_accessor_desc(desc) && !is_data_desc(desc);
    if (!generic && is_accessor_desc(desc) != accessor) {
      return glecma_object_ok(failure);
    }
    if (accessor) {
      if ((f & GLECMA_DESC_GET) && !desc_value_same(agent, desc->get, glecma_accessor_pair_get(current))) {
        return glecma_object_ok(failure);
      }
      if ((f & GLECMA_DESC_SET) && !desc_value_same(agent, desc->set, glecma_accessor_pair_set(current))) {
        return glecma_object_ok(failure);
      }
    } else if ((attrs & GLECMA_ATTR_WRITABLE) == 0) {
      if ((f & GLECMA_DESC_WRITABLE) && desc->writable) {
        return glecma_object_ok(failure);
      }
      if ((f & GLECMA_DESC_VALUE) && !desc_value_same(agent, desc->value, current)) {
        return glecma_object_ok(failure);
      }
    }
  }
  // The new attributes and kind.
  uint32_t nattrs = attrs;
  if (f & GLECMA_DESC_CONFIGURABLE) {
    nattrs = desc->configurable ? (nattrs | GLECMA_ATTR_CONFIGURABLE) : (nattrs & ~GLECMA_ATTR_CONFIGURABLE);
  }
  if (f & GLECMA_DESC_ENUMERABLE) {
    nattrs = desc->enumerable ? (nattrs | GLECMA_ATTR_ENUMERABLE) : (nattrs & ~GLECMA_ATTR_ENUMERABLE);
  }
  uint32_t watch = glecma_info_watch(w.info);
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  uint32_t kind = accessor ? GLECMA_PROP_ACCESSOR : GLECMA_PROP_DATA;
  bool new_get = false, new_set = false;
  if (accessor && is_data_desc(desc)) {
    // Accessor to data: writable false unless given, value undefined unless given.
    kind = GLECMA_PROP_DATA;
    nattrs = (nattrs & ~GLECMA_ATTR_WRITABLE) | ((f & GLECMA_DESC_WRITABLE) && desc->writable ? GLECMA_ATTR_WRITABLE : 0u);
    r = glecma_handle_new(agent, (f & GLECMA_DESC_VALUE) ? desc_word(agent, desc->value) : GLECMA_UNDEFINED, &value,
        failure);
  } else if (!accessor && is_accessor_desc(desc)) {
    kind = GLECMA_PROP_ACCESSOR;
    nattrs &= ~GLECMA_ATTR_WRITABLE;
    r = alloc_pair(agent, (f & GLECMA_DESC_GET) ? desc->get : GLECMA_NO_HANDLE,
        (f & GLECMA_DESC_SET) ? desc->set : GLECMA_NO_HANDLE, &value, failure);
  } else if (accessor) {
    // The pair belongs to this property alone: changed in place, once the
    // rest has succeeded.
    const GLECMA_AccessorPair * p = glecma_cell_of(current);
    new_get = (f & GLECMA_DESC_GET) && !glecma_same_value(p->get, desc_word(agent, desc->get));
    new_set = (f & GLECMA_DESC_SET) && !glecma_same_value(p->set, desc_word(agent, desc->set));
  } else {
    if (f & GLECMA_DESC_WRITABLE) {
      nattrs = desc->writable ? (nattrs | GLECMA_ATTR_WRITABLE) : (nattrs & ~GLECMA_ATTR_WRITABLE);
    }
    if (f & GLECMA_DESC_VALUE) {
      r = glecma_handle_new(agent, desc_word(agent, desc->value), &value, failure);
    }
  }
  uint32_t info = glecma_info_make(nattrs, kind, watch, 0u);
  if (r == GLECMA_OK) {
    if (info != w.info) {
      r = own_change(agent, object, key, GLECMA_MADE_RECONFIGURE, info, info, value,
          GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_RECONFIGURED, failure);
    } else if (value != GLECMA_NO_HANDLE) {
      GLECMA_Value ow2 = glecma_hv(agent, object);
      Own w2 = own_find(agent, ow2, glecma_hv(agent, key));
      own_store(agent, ow2, &w2, glecma_hv(agent, value));
    }
    if (r == GLECMA_OK && (new_get || new_set)) {
      GLECMA_Value ow2 = glecma_hv(agent, object);
      Own w2 = own_find(agent, ow2, glecma_hv(agent, key));
      GLECMA_AccessorPair * p = glecma_cell_of(own_value(ow2, &w2));
      if (new_get) {
        glecma_store(agent, p, &p->get, desc_word(agent, desc->get));
      }
      if (new_set) {
        glecma_store(agent, p, &p->set, desc_word(agent, desc->set));
      }
      if (info == w.info) {
        glecma_chain_changed(agent, ow2, GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_RECONFIGURED);
      }
    }
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    return r;
  }
  *out_ok = true;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_object_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, bool * out_ok, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || desc == NULL || out_ok == NULL) {
    return glecma_object_invalid(failure, "A NULL agent, descriptor or output");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (is_accessor_desc(desc) && is_data_desc(desc)) {
    return glecma_object_invalid(failure, "A descriptor with both data and accessor fields");
  }
  return define(agent, object, key, desc, GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED, out_ok, failure);
}

/* ---- Delete ------------------------------------------------------------------------------ */

GLECMA_Result glecma_object_delete(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, bool * out_ok,
    GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_ok == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  GLECMA_Value k = glecma_hv(agent, key);
  Own w = own_find(agent, ow, k);
  if (!w.found) {
    *out_ok = true;
    return glecma_object_ok(failure);
  }
  if ((glecma_info_attrs(w.info) & GLECMA_ATTR_CONFIGURABLE) == 0) {
    *out_ok = false;
    return glecma_object_ok(failure);
  }
  if (w.element) {
    // The element layer clears its slot before any count falls, and an
    // element removed invalidates no cell.
    GLECMA_ElementFound f = element_of(&w);
    glecma_elements_remove(agent, ow, &f);
    *out_ok = true;
    return glecma_object_ok(failure);
  }
  GLECMA_Object * o = glecma_cell_of(ow);
  if (!w.dict) {
    const GLECMA_Shape * s = shape_of(o);
    if (w.index + 1u == s->count && s->made_by == GLECMA_MADE_ADD && s->key == k) {
      // The last property added: its slot is cleared, then given back, and the
      // object goes back to the shape it had before the add.
      void * holder = NULL;
      GLECMA_Value * slot = slot_ptr(o, w.index, &holder);
      (void)grheap_clear_range(agent->heap, holder, slot, sizeof(GLECMA_Value));
      if (w.index < o->inline_capacity) {
        o->inline_used = w.index;
      } else {
        ((GLECMA_NamedStore *)holder)->used = w.index - o->inline_capacity;
      }
      glecma_store(agent, o, &o->shape, s->parent);
      glecma_chain_changed(agent, ow, GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_DELETED);
      *out_ok = true;
      return glecma_object_ok(failure);
    }
    r = to_dictionary(agent, object, 0u, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    ow = glecma_hv(agent, object);
    w = own_find(agent, ow, glecma_hv(agent, key));
    o = glecma_cell_of(ow);
  }
  glecma_dict_delete(agent, o->slots, w.index);
  if (glecma_info_watch(w.info) != 0) {
    dict_refresh_flags(o);
  }
  glecma_chain_changed(agent, ow, GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_DELETED);
  *out_ok = true;
  return glecma_object_ok(failure);
}

/* ---- Has, get, set -------------------------------------------------------------------------- */

GLECMA_Result glecma_object_has_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, bool * out_has,
    GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_has == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value k = glecma_hv(agent, key);
  for (GLECMA_Value o = glecma_hv(agent, object); glecma_value_is_object(o); o = shape_of(glecma_cell_of(o))->proto) {
    if (own_find(agent, o, k).found) {
      *out_has = true;
      return glecma_object_ok(failure);
    }
  }
  *out_has = false;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_object_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle receiver,
    GLECMA_GetResult * out, GLECMA_Failure * failure) {
  (void)receiver; // a getter is returned for the caller to call with it
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle result;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &result, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Handle cursor;
  r = glecma_handle_new(agent, glecma_hv(agent, object), &cursor, failure);
  bool getter = false;
  GLECMA_Value answer = GLECMA_UNDEFINED;
  while (r == GLECMA_OK) {
    r = materialize(agent, cursor, key, failure);
    if (r != GLECMA_OK) {
      break;
    }
    GLECMA_Value c = glecma_hv(agent, cursor);
    Own w = own_find(agent, c, glecma_hv(agent, key));
    if (w.found) {
      GLECMA_Value v = own_value(c, &w);
      if (glecma_info_kind(w.info) == GLECMA_PROP_ACCESSOR) {
        answer = glecma_accessor_pair_get(v);
        getter = answer != GLECMA_UNDEFINED;
      } else {
        answer = v;
      }
      break;
    }
    GLECMA_Value p = shape_of(glecma_cell_of(c))->proto;
    if (!glecma_value_is_object(p)) {
      break;
    }
    (void)glecma_handle_set(agent, cursor, p);
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  (void)glecma_handle_set(agent, result, answer);
  out->getter = getter;
  out->handle = result;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_object_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle value,
    GLECMA_Handle receiver, GLECMA_SetResult * out, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value scratch = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, value, &scratch) != GLECMA_OK || glecma_handle_get(agent, receiver, &scratch) != GLECMA_OK) {
    return glecma_object_invalid(failure, "A value or receiver handle that is not valid");
  }
  GLECMA_Handle result;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &result, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Handle cursor;
  r = glecma_handle_new(agent, glecma_hv(agent, object), &cursor, failure);
  // OrdinarySet: the own descriptor on the object or its chain.
  bool found = false;
  uint32_t info = glecma_info_make(GLECMA_ATTR_ALL, GLECMA_PROP_DATA, 0u, 0u);
  GLECMA_Value setter = GLECMA_UNDEFINED;
  while (r == GLECMA_OK) {
    r = materialize(agent, cursor, key, failure);
    if (r != GLECMA_OK) {
      break;
    }
    GLECMA_Value c = glecma_hv(agent, cursor);
    Own w = own_find(agent, c, glecma_hv(agent, key));
    if (w.found) {
      found = true;
      info = w.info;
      if (glecma_info_kind(w.info) == GLECMA_PROP_ACCESSOR) {
        setter = glecma_accessor_pair_set(own_value(c, &w));
      }
      break;
    }
    GLECMA_Value p = shape_of(glecma_cell_of(c))->proto;
    if (!glecma_value_is_object(p)) {
      break;
    }
    (void)glecma_handle_set(agent, cursor, p);
  }
  (void)found;
  bool ok = false;
  bool is_setter = false;
  if (r == GLECMA_OK && glecma_info_kind(info) == GLECMA_PROP_ACCESSOR) {
    is_setter = setter != GLECMA_UNDEFINED;
    ok = is_setter;
  } else if (r == GLECMA_OK && (glecma_info_attrs(info) & GLECMA_ATTR_WRITABLE) != 0 &&
             glecma_value_is_ordinary_object(agent, glecma_hv(agent, receiver))) {
    // The receiver's own property, written, or a new one made.
    r = materialize(agent, receiver, key, failure);
    if (r == GLECMA_OK) {
      GLECMA_Value rv = glecma_hv(agent, receiver);
      Own e = own_find(agent, rv, glecma_hv(agent, key));
      if (e.found) {
        if (glecma_info_kind(e.info) != GLECMA_PROP_ACCESSOR && (glecma_info_attrs(e.info) & GLECMA_ATTR_WRITABLE)) {
          own_store(agent, rv, &e, glecma_hv(agent, value));
          ok = true;
        }
      } else {
        GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                           GLECMA_DESC_CONFIGURABLE,
            true, true, true, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
        r = define(agent, receiver, key, &d, GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_SET, &ok, failure);
      }
    }
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  (void)glecma_handle_set(agent, result, setter);
  out->setter = is_setter;
  out->ok = ok;
  out->handle = is_setter ? result : GLECMA_NO_HANDLE;
  if (!is_setter) {
    glecma_handle_drop_last(agent);
  }
  return glecma_object_ok(failure);
}

/* ---- OwnPropertyKeys ---------------------------------------------------------------------- */

// Key i of an object's named properties (in creation order), and whether it
// is live.
static bool key_at(const GLECMA_Object * o, uint32_t i, GLECMA_Value * out) {
  if (is_dict(o)) {
    GLECMA_Dictionary * d = glecma_cell_of(o->slots);
    if (glecma_dict_info(d)[i] & GLECMA_INFO_DELETED) {
      return false;
    }
    *out = d->entries[2u * i];
    return true;
  }
  *out = glecma_shape_key_at(o->shape, i);
  return true;
}

static uint32_t key_span(const GLECMA_Object * o) {
  return is_dict(o) ? ((const GLECMA_Dictionary *)glecma_cell_of(o->slots))->used : shape_of(o)->count;
}

GLECMA_Result glecma_object_own_keys(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle * out_keys,
    GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_keys == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_Result r = check(agent, object, GLECMA_NO_HANDLE, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  // The elements' indices, ascending (from the element layer, into a buffer
  // of the agent's allocator), then the named keys in creation order: the
  // strings (the integer indices past the array index range among them),
  // then the symbols.
  GLECMA_Value ow = glecma_hv(agent, object);
  uint32_t indices = glecma_elements_count(ow);
  uint32_t count = own_count(glecma_cell_of(ow)) + indices;
  uint32_t local[16];
  uint32_t * sorted = local;
  if (indices > 16u) {
    uint64_t refusals = grcore_context_memory_refusals(agent->context);
    sorted = gcu_allocator_malloc(agent->allocator, (size_t)indices * sizeof(uint32_t));
    if (sorted == NULL) {
      return glecma_agent_alloc_failed(agent->context, refusals, failure);
    }
  }
  GLECMA_Handle keys;
  r = glecma_slots_new(agent, count, &keys, failure);
  if (r == GLECMA_OK) {
    ow = glecma_hv(agent, object);
    const GLECMA_Object * o = glecma_cell_of(ow);
    uint32_t at = glecma_elements_indices(ow, sorted, indices);
    for (uint32_t i = 0; i < at; i++) {
      (void)glecma_slots_set(agent, keys, i, glecma_key_of_index(sorted[i]));
    }
    uint32_t span = key_span(o);
    for (int pass = 0; pass < 2; pass++) {
      for (uint32_t i = 0; i < span; i++) {
        GLECMA_Value k;
        if (!key_at(o, i, &k) || glecma_key_is_symbol(k) != (pass == 1)) {
          continue;
        }
        (void)glecma_slots_set(agent, keys, at++, k);
      }
    }
    *out_keys = keys;
  }
  if (sorted != local) {
    gcu_allocator_free(agent->allocator, sorted);
  }
  return r == GLECMA_OK ? glecma_object_ok(failure) : r;
}

/* ---- Prototype and extensibility --------------------------------------------------------- */

GLECMA_Result glecma_object_get_prototype(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle * out_proto,
    GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_proto == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_Result r = check(agent, object, GLECMA_NO_HANDLE, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_handle_new(agent, shape_of(obj_of(agent, object))->proto, out_proto, failure);
  return r == GLECMA_OK ? glecma_object_ok(failure) : r;
}

GLECMA_Result glecma_object_set_prototype(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle proto,
    bool * out_ok, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_ok == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_Result r = check(agent, object, GLECMA_NO_HANDLE, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, proto, &v) != GLECMA_OK ||
      (v != GLECMA_NULL && !glecma_value_is_ordinary_object(agent, v))) {
    return glecma_object_invalid(failure, "The prototype is neither an ordinary object nor null");
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  const GLECMA_Shape * s = shape_of(glecma_cell_of(ow));
  *out_ok = false;
  if (s->proto == v) {
    *out_ok = true;
    return glecma_object_ok(failure);
  }
  if ((s->flags & GLECMA_SHAPE_EXTENSIBLE) == 0) {
    return glecma_object_ok(failure);
  }
  for (GLECMA_Value p = v; glecma_value_is_object(p); p = shape_of(glecma_cell_of(p))->proto) {
    if (p == ow) {
      return glecma_object_ok(failure);
    }
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle child = GLECMA_NO_HANDLE;
  if ((s->flags & GLECMA_SHAPE_DICTIONARY) == 0) {
    GLECMA_Handle shape;
    r = glecma_handle_new(agent, ((const GLECMA_Object *)glecma_cell_of(ow))->shape, &shape, failure);
    if (r == GLECMA_OK) {
      GLECMA_Transition label = {GLECMA_MADE_PROTO, GLECMA_NO_HANDLE, 0u, proto};
      r = glecma_shape_transition(agent, shape, &label, &child, failure);
    }
    if (r == GLECMA_OK && child == GLECMA_NO_HANDLE) {
      r = to_dictionary(agent, object, 0u, failure);
    }
  }
  if (r == GLECMA_OK) {
    GLECMA_Object * o = obj_of(agent, object);
    if (child != GLECMA_NO_HANDLE) {
      glecma_store(agent, o, &o->shape, glecma_hv(agent, child));
    } else {
      GLECMA_Shape * ds = shape_of(o);
      glecma_store(agent, ds, &ds->proto, glecma_hv(agent, proto));
    }
    *out_ok = true;
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    return r;
  }
  glecma_chain_changed(agent, glecma_hv(agent, object), GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROTOTYPE_CHANGED);
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_object_is_extensible(GLECMA_Agent * agent, GLECMA_Handle object, bool * out_extensible,
    GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_extensible == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_Result r = check(agent, object, GLECMA_NO_HANDLE, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  *out_extensible = (shape_of(obj_of(agent, object))->flags & GLECMA_SHAPE_EXTENSIBLE) != 0;
  return glecma_object_ok(failure);
}

// A transition with no key (extensions, integrity), or the same change in
// place in a dictionary by `in_place`.
static GLECMA_Result shape_step(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_ShapeMade made, uint32_t info,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle child = GLECMA_NO_HANDLE;
  if (!is_dict(obj_of(agent, object))) {
    GLECMA_Handle shape;
    r = glecma_handle_new(agent, obj_of(agent, object)->shape, &shape, failure);
    if (r == GLECMA_OK) {
      GLECMA_Transition label = {made, GLECMA_NO_HANDLE, info, GLECMA_NO_HANDLE};
      r = glecma_shape_transition(agent, shape, &label, &child, failure);
    }
    if (r == GLECMA_OK && child == GLECMA_NO_HANDLE) {
      r = to_dictionary(agent, object, 0u, failure);
    }
  }
  if (r == GLECMA_OK) {
    GLECMA_Object * o = obj_of(agent, object);
    if (child != GLECMA_NO_HANDLE) {
      glecma_store(agent, o, &o->shape, glecma_hv(agent, child));
    } else if (made == GLECMA_MADE_EXTENSIONS) {
      shape_of(o)->flags &= ~GLECMA_SHAPE_EXTENSIBLE;
    } else {
      GLECMA_Dictionary * d = glecma_cell_of(o->slots);
      uint32_t * di = glecma_dict_info(d);
      for (uint32_t e = 0; e < d->used; e++) {
        if ((di[e] & GLECMA_INFO_DELETED) == 0) {
          uint32_t x = di[e] & ~GLECMA_ATTR_CONFIGURABLE;
          if (info == GLECMA_INTEGRITY_FROZEN && glecma_info_kind(x) != GLECMA_PROP_ACCESSOR) {
            x &= ~GLECMA_ATTR_WRITABLE;
          }
          di[e] = x;
        }
      }
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_object_prevent_extensions(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL) {
    return glecma_object_invalid(failure, "A NULL agent");
  }
  GLECMA_Result r = check(agent, object, GLECMA_NO_HANDLE, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if ((shape_of(obj_of(agent, object))->flags & GLECMA_SHAPE_EXTENSIBLE) == 0) {
    return glecma_object_ok(failure);
  }
  r = shape_step(agent, object, GLECMA_MADE_EXTENSIONS, 0u, failure);
  return r == GLECMA_OK ? glecma_object_ok(failure) : r;
}

// Whether the level would change any property's attributes.
static bool integrity_changes(const GLECMA_Object * o, GLECMA_IntegrityLevel level) {
  for (uint32_t i = 0, span = key_span(o); i < span; i++) {
    uint32_t info;
    if (is_dict(o)) {
      GLECMA_Dictionary * d = glecma_cell_of(o->slots);
      info = glecma_dict_info(d)[i];
      if (info & GLECMA_INFO_DELETED) {
        continue;
      }
    } else {
      info = glecma_shape_info_at(o->shape, i);
    }
    if ((info & GLECMA_ATTR_CONFIGURABLE) != 0 ||
        (level == GLECMA_INTEGRITY_FROZEN && glecma_info_kind(info) != GLECMA_PROP_ACCESSOR &&
            (info & GLECMA_ATTR_WRITABLE) != 0)) {
      return true;
    }
  }
  return false;
}

GLECMA_Result glecma_object_set_integrity(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_IntegrityLevel level,
    GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || (level != GLECMA_INTEGRITY_SEALED && level != GLECMA_INTEGRITY_FROZEN)) {
    return glecma_object_invalid(failure, "A NULL agent or a level that is not sealed or frozen");
  }
  GLECMA_Result r = check(agent, object, GLECMA_NO_HANDLE, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if ((shape_of(obj_of(agent, object))->flags & GLECMA_SHAPE_EXTENSIBLE) != 0) {
    r = shape_step(agent, object, GLECMA_MADE_EXTENSIONS, 0u, failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  bool named = integrity_changes(obj_of(agent, object), level);
  bool elements = glecma_elements_integrity_changes(glecma_hv(agent, object), level);
  if (!named && !elements) {
    return glecma_object_ok(failure);
  }
  // The elements' allocation first (a vector becomes a map), then the
  // shape's step, then the elements change: a refusal of either changes
  // nothing of this level.
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle prepared = GLECMA_NO_HANDLE;
  if (elements) {
    r = glecma_elements_integrity_prepare(agent, object, level, &prepared, failure);
  }
  if (r == GLECMA_OK && named) {
    r = shape_step(agent, object, GLECMA_MADE_INTEGRITY, (uint32_t)level, failure);
  }
  if (r == GLECMA_OK && elements) {
    glecma_elements_integrity_apply(agent, glecma_hv(agent, object), level, prepared);
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    return r;
  }
  if (named) {
    glecma_chain_changed(agent, glecma_hv(agent, object), GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_RECONFIGURED);
  }
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_object_test_integrity(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_IntegrityLevel level,
    bool * out_result, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_result == NULL || (level != GLECMA_INTEGRITY_SEALED && level != GLECMA_INTEGRITY_FROZEN)) {
    return glecma_object_invalid(failure, "A NULL agent or output, or a level that is not sealed or frozen");
  }
  GLECMA_Result r = check(agent, object, GLECMA_NO_HANDLE, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_Object * o = obj_of(agent, object);
  *out_result = (shape_of(o)->flags & GLECMA_SHAPE_EXTENSIBLE) == 0 && !integrity_changes(o, level) &&
                !glecma_elements_integrity_changes(glecma_hv(agent, object), level);
  return glecma_object_ok(failure);
}

/* ---- The location record ------------------------------------------------------------------- */

GLECMA_Result glecma_object_lookup(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyLocation * out, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_PropertyLocation loc = {false, false, 0, 0, 0, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  GLECMA_Value k = glecma_hv(agent, key);
  for (GLECMA_Value o = glecma_hv(agent, object); glecma_value_is_object(o); o = glecma_shape_of_object(o)->proto) {
    Own w = own_find(agent, o, k);
    if (!w.found) {
      continue;
    }
    const GLECMA_Shape * s = glecma_shape_of_object(o);
    loc.found = true;
    loc.attributes = (uint8_t)glecma_info_attrs(w.info);
    loc.kind = (uint8_t)glecma_info_kind(w.info);
    loc.slot = w.index;
    // Issued only for what a cache may keep: a shape that is not a
    // dictionary's, carries no watch bit, and a slot that is not lazy.
    // Nor for an element, whose slot is not the shape's.
    if (!w.element && !w.dict && (s->flags & GLECMA_SHAPE_WATCH_MASK) == 0 && loc.kind != GLECMA_PROP_LAZY) {
      GLECMA_Value shape_word = ((const GLECMA_Object *)glecma_cell_of(o))->shape;
      r = glecma_handle_new(agent, o, &loc.holder, failure);
      if (r == GLECMA_OK) {
        r = glecma_handle_new(agent, shape_word, &loc.shape, failure);
        if (r != GLECMA_OK) {
          glecma_handle_drop_last(agent);
        }
      }
      if (r != GLECMA_OK) {
        return r;
      }
      loc.issued = true;
    }
    break;
  }
  *out = loc;
  return glecma_object_ok(failure);
}

bool glecma_location_valid(const GLECMA_Agent * agent, const GLECMA_PropertyLocation * location) {
  if (agent == NULL || location == NULL || !location->issued) {
    return false;
  }
  GLECMA_Value holder = glecma_hv(agent, location->holder);
  return glecma_value_is_ordinary_object(agent, holder) &&
         ((const GLECMA_Object *)glecma_cell_of(holder))->shape == glecma_hv(agent, location->shape);
}

// Whether a fast path may go through the record: issued, valid, and a
// holder whose shape is neither a dictionary's nor watched.
static bool fast_ok(const GLECMA_Agent * agent, const GLECMA_PropertyLocation * location) {
  if (!glecma_location_valid(agent, location)) {
    return false;
  }
  const GLECMA_Shape * s = glecma_shape_of_object(glecma_hv(agent, location->holder));
  return (s->flags & (GLECMA_SHAPE_DICTIONARY | GLECMA_SHAPE_WATCH_MASK)) == 0;
}

GLECMA_Result glecma_location_load(GLECMA_Agent * agent, const GLECMA_PropertyLocation * location, bool * out_taken,
    GLECMA_Handle * out_value, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || location == NULL || out_taken == NULL || out_value == NULL) {
    return glecma_object_invalid(failure, "A NULL agent, record or output");
  }
  *out_taken = false;
  if (!fast_ok(agent, location)) {
    return glecma_object_ok(failure);
  }
  GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, location->holder));
  void * holder = NULL;
  GLECMA_Value v = *slot_ptr(o, location->slot, &holder);
  if (location->kind == GLECMA_PROP_ACCESSOR) {
    v = glecma_accessor_pair_get(v);
  }
  GLECMA_Result r = glecma_handle_new(agent, v, out_value, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  *out_taken = true;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_location_store(GLECMA_Agent * agent, const GLECMA_PropertyLocation * location, GLECMA_Handle value,
    bool * out_taken) {
  if (agent == NULL || location == NULL || out_taken == NULL) {
    return GLECMA_ERR_INVALID;
  }
  *out_taken = false;
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, value, &v) != GLECMA_OK) {
    return GLECMA_ERR_INVALID;
  }
  if (!fast_ok(agent, location) || location->kind != GLECMA_PROP_DATA ||
      (location->attributes & GLECMA_ATTR_WRITABLE) == 0) {
    return GLECMA_OK;
  }
  GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, location->holder));
  void * holder = NULL;
  GLECMA_Value * slot = slot_ptr(o, location->slot, &holder);
  glecma_store(agent, holder, slot, v);
  *out_taken = true;
  return GLECMA_OK;
}

/* ---- Watch bits ------------------------------------------------------------------------------ */

GLECMA_Result glecma_object_set_watch_bits(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, uint32_t bits,
    bool * out_found, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_found == NULL || (bits & ~(GLECMA_WATCH_WRITE | GLECMA_WATCH_READ)) != 0) {
    return glecma_object_invalid(failure, "A NULL agent or output, or a bit that is not a watch bit");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  Own w = own_find(agent, glecma_hv(agent, object), glecma_hv(agent, key));
  *out_found = w.found;
  if (!w.found || glecma_info_watch(w.info) == bits) {
    return glecma_object_ok(failure);
  }
  uint32_t info = (w.info & ~GLECMA_INFO_WATCH_MASK) | (bits << GLECMA_INFO_WATCH_SHIFT);
  r = own_change(agent, object, key, GLECMA_MADE_WATCH, bits, info, GLECMA_NO_HANDLE,
      GLECMA_CELL_STORE_PROTOTYPE_CHAIN_WATCH_CHANGED, failure);
  return r == GLECMA_OK ? glecma_object_ok(failure) : r;
}

uint32_t glecma_object_watch_bits(const GLECMA_Agent * agent, GLECMA_Handle object) {
  GLECMA_Value o = glecma_hv(agent, object);
  if (!glecma_value_is_ordinary_object(agent, o)) {
    return 0;
  }
  return ((glecma_shape_of_object(o)->flags & GLECMA_SHAPE_WATCH_MASK) >> GLECMA_SHAPE_WATCH_SHIFT) |
         glecma_elements_watch_bits(o);
}

/* ---- Lazy slots ------------------------------------------------------------------------------- */

GLECMA_Result glecma_object_define_lazy(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    uint32_t attributes, GLECMA_Materializer materializer, GLECMA_Value argument, bool * out_ok,
    GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_ok == NULL || (attributes & ~GLECMA_ATTR_ALL) != 0 ||
      (unsigned)materializer >= GLECMA_MATERIALIZER_COUNT ||
      !(glecma_value_is_number(argument) || argument == GLECMA_UNDEFINED || argument == GLECMA_NULL ||
          argument == GLECMA_TRUE || argument == GLECMA_FALSE)) {
    return glecma_object_invalid(failure, "A NULL agent or output, attributes, a materializer or an argument not accepted");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  *out_ok = false;
  if (own_find(agent, ow, glecma_hv(agent, key)).found ||
      (glecma_shape_of_object(ow)->flags & GLECMA_SHAPE_EXTENSIBLE) == 0) {
    return glecma_object_ok(failure);
  }
  GLECMA_Handle value;
  r = glecma_handle_new(agent, argument, &value, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = own_add(agent, object, key, glecma_info_make(attributes, GLECMA_PROP_LAZY, 0u, (uint32_t)materializer), value,
      GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_LAZY_DEFINED, failure);
  glecma_handle_drop_last(agent);
  if (r != GLECMA_OK) {
    return r;
  }
  *out_ok = true;
  return glecma_object_ok(failure);
}

/* ---- What a test reads ------------------------------------------------------------------- */

GLECMA_OwnPeek glecma_object_peek(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value * out_value) {
  GLECMA_OwnPeek p = {false, 0, 0, 0, 0};
  Own w = own_find(agent, object, key);
  if (!w.found) {
    return p;
  }
  p.found = true;
  p.attributes = (uint8_t)glecma_info_attrs(w.info);
  p.kind = (uint8_t)glecma_info_kind(w.info);
  p.watch = (uint8_t)glecma_info_watch(w.info);
  p.materializer = glecma_info_materializer(w.info);
  if (out_value != NULL) {
    *out_value = own_value(object, &w);
  }
  return p;
}

GLECMA_Value glecma_object_shape_value(GLECMA_Value object) {
  return ((const GLECMA_Object *)glecma_cell_of(object))->shape;
}

bool glecma_object_is_dictionary(GLECMA_Value object) {
  return is_dict(glecma_cell_of(object));
}

uint32_t glecma_object_property_count(GLECMA_Value object) {
  return own_count(glecma_cell_of(object)) + glecma_elements_count(object);
}
