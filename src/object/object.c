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
#include "object/array.h"
#include "object/buffer_object.h"
#include "object/view_object.h"
#include "object/elements.h"
#include "object/host.h"
#include "object/methods.h"
#include "object/object_internal.h"
#include "object/islots.h"
#include "object/namespace.h"
#include "object/proxy.h"
#include "object/string_object.h"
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

_Static_assert(offsetof(GLECMA_Object, shape) == GLECMA_OBJECT_SHAPE, "the shape's offset");
_Static_assert(offsetof(GLECMA_Object, slots) == GLECMA_OBJECT_SLOTS, "the named store's offset");
_Static_assert(offsetof(GLECMA_Object, inline_slots) == GLECMA_OBJECT_HEADER, "the inline slots' offset");
_Static_assert(offsetof(GLECMA_NamedStore, words) == GLECMA_NAMED_STORE_WORDS, "the out-of-line slots' offset");

void glecma_object_trace_common(GRHEAP_Tracer * tracer, GLECMA_Object * o) {
  grheap_trace_word(tracer, &o->shape);
  grheap_trace_word(tracer, &o->slots);
  glecma_elements_trace(tracer, o);
  grheap_trace_word(tracer, &o->info);
  for (uint32_t i = 0; i < o->inline_used; i++) {
    grheap_trace_word(tracer, &o->inline_slots[i]);
  }
}

static void object_trace(GRHEAP_Tracer * tracer, void * payload) {
  glecma_object_trace_common(tracer, payload);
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

bool glecma_heap_type_is_object(const GRHEAP_Type * type) {
  return type == &object_type || type == glecma_native_function_heap_type() || type == glecma_script_function_heap_type() || type == glecma_error_heap_type() || type == glecma_arguments_heap_type() || type == glecma_namespace_heap_type() ||
         type == glecma_host_object_heap_type() || type == glecma_proxy_heap_type() ||
         type == glecma_array_buffer_heap_type() || type == glecma_shared_buffer_heap_type() ||
         type == glecma_typed_array_heap_type() || type == glecma_data_view_heap_type();
}

bool glecma_value_is_ordinary_object(const GLECMA_Agent * agent, GLECMA_Value v) {
  return agent != NULL && glecma_value_is_object(v) &&
         glecma_heap_type_is_object(glecma_type_of(agent, glecma_value_cell(v)));
}

/* ---- The method table of an object ------------------------------------------------- */

static const GLECMA_ObjectMethods * methods_of(const GLECMA_Agent * agent, GLECMA_Value object) {
  uint32_t type = glecma_shape_of_object(object)->type;
  return type == GLECMA_OBJECT_TYPE_ORDINARY ? glecma_ordinary_methods() : agent->types[type - 1u].methods;
}

const GLECMA_ObjectMethods * glecma_methods_of(const GLECMA_Agent * agent, GLECMA_Value object) {
  return glecma_value_is_ordinary_object(agent, object) ? methods_of(agent, object) : NULL;
}

// Whether an object's own entry is the Ordinary one: then the storage
// answers for it, with nothing observable (the fast path of every walk).
#define OWN_ORDINARY(agent, object, entry) (methods_of((agent), (object))->entry == glecma_ordinary_##entry)

/* ---- Checks ------------------------------------------------------------------------ */

static bool failure_ok(const GLECMA_Failure * failure) {
  return failure == NULL || failure->size >= GLECMA_FAILURE_HEADER_SIZE;
}

static bool is_key(const GLECMA_Agent * agent, GLECMA_Value k) {
  return glecma_key_is_index(k) || glecma_key_is_symbol(k) || (glecma_key_is_atom(k) && glecma_value_is_atom(agent, k));
}

bool glecma_object_is_key(const GLECMA_Agent * agent, GLECMA_Value k) {
  return agent != NULL && is_key(agent, k);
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

/* ---- The fast paths --------------------------------------------------------------- */

// The walk of OrdinaryGet and OrdinaryHasProperty while nothing needs a
// handle: every object asked answers [[GetOwnProperty]] and
// [[GetPrototypeOf]] the Ordinary way (and, above the first, `entry_ordinary`
// says its [[Get]] or [[HasProperty]] is the Ordinary one, so the walk would
// not have left it for the parent's method), and no shape on it is watched.
// It reads storage only: no allocation, no GC point, no call, no effect, so a
// caller that gets false starts the operation from its first step.
//
// True with `*out_holder` the object that has `key` and `*out_own` what it
// found, or with `*out_own` not found at the chain's end.
//
// A String exotic object's [[GetOwnProperty]] is the Ordinary one for every key
// but an array index (clause 10.4.3.5), so %String.prototype% is walked like any
// other object.
static inline bool reads_own_from_storage(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key) {
  return OWN_ORDINARY(agent, object, get_own_property) ||
      (!element_key(key) && glecma_value_is_string_object(agent, object));
}

static bool walk_fast(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, bool has,
    GLECMA_Value * out_holder, Own * out_own) {
  GLECMA_Value c = object;
  for (;;) {
    if (!reads_own_from_storage(agent, c, key)) {
      return false;
    }
    const GLECMA_Shape * s = shape_of(glecma_cell_of(c));
    if ((s->flags & GLECMA_SHAPE_WATCH_MASK) != 0) {
      return false;
    }
    *out_own = own_find(agent, c, key);
    *out_holder = c;
    if (out_own->found) {
      return true;
    }
    if (!OWN_ORDINARY(agent, c, get_prototype_of)) {
      return false;
    }
    GLECMA_Value parent = s->proto;
    if (!glecma_value_is_object(parent)) {
      return true;
    }
    if (has ? !OWN_ORDINARY(agent, parent, has_property) : !OWN_ORDINARY(agent, parent, get)) {
      return false;
    }
    c = parent;
  }
}

bool glecma_object_fast_get(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value * out_value) {
  GLECMA_Value holder;
  Own w;
  if (agent->slow_paths_only || !walk_fast(agent, object, key, false, &holder, &w)) {
    return false;
  }
  if (!w.found) {
    *out_value = GLECMA_UNDEFINED;
    return true;
  }
  // An accessor's getter is a delegate, a lazy value is materialized and a
  // watched element is reported: the slow path's work.
  if (glecma_info_kind(w.info) != GLECMA_PROP_DATA || glecma_info_watch(w.info) != 0) {
    return false;
  }
  *out_value = own_value(holder, &w);
  return true;
}

bool glecma_object_fast_lookup(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value * out_value, bool * out_found) {
  GLECMA_Value holder;
  Own w;
  if (agent->slow_paths_only || !walk_fast(agent, object, key, true, &holder, &w) ||
      !walk_fast(agent, object, key, false, &holder, &w)) {
    return false;
  }
  if (w.found && (glecma_info_kind(w.info) != GLECMA_PROP_DATA || glecma_info_watch(w.info) != 0)) {
    return false;
  }
  *out_found = w.found;
  *out_value = w.found ? own_value(holder, &w) : GLECMA_UNDEFINED;
  return true;
}

bool glecma_object_fast_has(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, bool * out_has) {
  GLECMA_Value holder;
  Own w;
  if (agent->slow_paths_only || !walk_fast(agent, object, key, true, &holder, &w) ||
      (w.found && glecma_info_watch(w.info) != 0)) {
    return false;
  }
  *out_has = w.found;
  return true;
}

// Whether [[DefineOwnProperty]] of the value of an own writable data property is the Ordinary one's store: an array's own
// has steps of its own for `length`, and for an index at or past it, where no element is.
static bool defines_plainly(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key) {
  return OWN_ORDINARY(agent, object, define_own_property) || (element_key(key) && glecma_value_is_array(agent, object));
}

bool glecma_object_fast_set(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, GLECMA_Value value,
    GLECMA_Value receiver) {
  // Only an own writable data property of the receiver itself: a chain walk, a
  // new property, a setter and every refusal are the slow path's.
  if (agent->slow_paths_only || receiver != object || !OWN_ORDINARY(agent, object, get_own_property) ||
      !defines_plainly(agent, object, key) ||
      (shape_of(glecma_cell_of(object))->flags & GLECMA_SHAPE_WATCH_MASK) != 0) {
    return false;
  }
  Own w = own_find(agent, object, key);
  if (!w.found || glecma_info_kind(w.info) != GLECMA_PROP_DATA || glecma_info_watch(w.info) != 0 ||
      (glecma_info_attrs(w.info) & GLECMA_ATTR_WRITABLE) == 0) {
    return false;
  }
  own_store(agent, object, &w, value);
  glecma_global_key_changed(agent, object, key, GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_SET);
  return true;
}

bool glecma_object_own_data(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, GLECMA_Value * out_value,
    bool * out_writable) {
  Own w = own_find(agent, object, key);
  if (!w.found || glecma_info_kind(w.info) != GLECMA_PROP_DATA || glecma_info_watch(w.info) != 0) {
    return false;
  }
  *out_value = own_value(object, &w);
  *out_writable = (glecma_info_attrs(w.info) & GLECMA_ATTR_WRITABLE) != 0;
  return true;
}

void glecma_object_store_own_data(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, GLECMA_Value value) {
  Own w = own_find(agent, object, key);
  if (w.found) {
    own_store(agent, object, &w, value);
  }
}

bool glecma_object_fast_has_own(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, bool * out_has) {
  if (agent->slow_paths_only || !glecma_value_is_object(object) || !OWN_ORDINARY(agent, object, get_own_property) ||
      (shape_of(glecma_cell_of(object))->flags & GLECMA_SHAPE_WATCH_MASK) != 0) {
    return false;
  }
  Own w = own_find(agent, object, key);
  if (w.found && glecma_info_watch(w.info) != 0) {
    return false;
  }
  *out_has = w.found;
  return true;
}

/* Whether no object from `c` up the chain has an indexed property, and each answers [[GetOwnProperty]], [[Set]] and
 * [[GetPrototypeOf]] the Ordinary way with no watched shape. */
static bool unindexed_chain(const GLECMA_Agent * agent, GLECMA_Value c) {
  while (glecma_value_is_object(c)) {
    if (!OWN_ORDINARY(agent, c, get_own_property) || !OWN_ORDINARY(agent, c, set) ||
        !OWN_ORDINARY(agent, c, get_prototype_of) || glecma_elements_count(c) != 0) {
      return false;
    }
    const GLECMA_Shape * s = shape_of(glecma_cell_of(c));
    if ((s->flags & GLECMA_SHAPE_WATCH_MASK) != 0) {
      return false;
    }
    c = s->proto;
  }
  return true;
}

bool glecma_object_fast_dense(const GLECMA_Agent * agent, GLECMA_Value array) {
  if (!glecma_array_is_plain(agent, array) || !OWN_ORDINARY(agent, array, get_own_property) ||
      !OWN_ORDINARY(agent, array, get_prototype_of)) {
    return false;
  }
  return unindexed_chain(agent, shape_of(glecma_cell_of(array))->proto);
}

bool glecma_object_fast_keys_ok(const GLECMA_Agent * agent, GLECMA_Value object) {
  return !agent->slow_paths_only && glecma_value_is_ordinary_object(agent, object) &&
      OWN_ORDINARY(agent, object, get_own_property) && OWN_ORDINARY(agent, object, own_property_keys) &&
      (shape_of(glecma_cell_of(object))->flags & GLECMA_SHAPE_WATCH_MASK) == 0;
}

bool glecma_object_own_is_enumerable(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key) {
  const Own w = own_find(agent, object, key);
  return w.found && (glecma_info_attrs(w.info) & GLECMA_ATTR_ENUMERABLE) != 0;
}

bool glecma_object_fast_append_ok(const GLECMA_Agent * agent, GLECMA_Value array) {
  // The receiver: an extensible object whose [[Get]] and [[Set]] and [[GetOwnProperty]] are the Ordinary ones, so that a
  // Set of an index it does not have walks the chain and adds the element to the receiver itself.
  if (agent->slow_paths_only || !glecma_value_is_object(array) || !OWN_ORDINARY(agent, array, get_own_property) ||
      !OWN_ORDINARY(agent, array, set) || !OWN_ORDINARY(agent, array, get_prototype_of)) {
    return false;
  }
  const GLECMA_Shape * s = shape_of(glecma_cell_of(array));
  if ((s->flags & GLECMA_SHAPE_WATCH_MASK) != 0 || (s->flags & GLECMA_SHAPE_EXTENSIBLE) == 0) {
    return false;
  }
  // The chain: no object on it has an indexed property (a setter or a read-only element would change the Set), and
  // each answers the walk the Ordinary way.
  return unindexed_chain(agent, s->proto);
}

void glecma_agent_set_slow_paths_only(GLECMA_Agent * agent, bool slow_only) {
  agent->slow_paths_only = slow_only;
}

// The named properties: what the object_properties cap counts. The elements
// have caps of their own.
static uint32_t own_count(const GLECMA_Object * o) {
  return is_dict(o) ? ((const GLECMA_Dictionary *)glecma_cell_of(o->slots))->live : shape_of(o)->count;
}

/* ---- Making objects -------------------------------------------------------------- */

// What a watch hook is given for a property found: its data value, or
// ABSENT for an accessor or a lazy value not made (only a delete meets one).
static GLECMA_Value data_or_absent(GLECMA_Value object, const Own * w) {
  return glecma_info_kind(w->info) == GLECMA_PROP_DATA ? own_value(object, w) : GLECMA_ABSENT;
}

GLECMA_Result glecma_object_new(GLECMA_Agent * agent, uint32_t type, GLECMA_Handle proto, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  return glecma_object_alloc(agent, type, &object_type, 0, proto, out_handle, failure);
}

GLECMA_Result glecma_object_alloc(GLECMA_Agent * agent, uint32_t type, const GRHEAP_Type * heap_type,
    size_t tail_bytes, GLECMA_Handle proto, GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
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
  // A script function has one slot more: a plain sloppy one is made with five properties (`length`, `name`, `arguments`,
  // `caller`, `prototype`), and a fifth past the inline slots would cost every such function a store of its own.
  uint32_t inline_capacity =
      dictionary ? 0u : agent->thresholds.inline_slots + (type == agent->script_function_type ? 1u : 0u);
  void * cell = NULL;
  if (r == GLECMA_OK) {
    r = glecma_alloc(agent, heap_type,
        GLECMA_OBJECT_HEADER + (size_t)inline_capacity * sizeof(GLECMA_Value) + tail_bytes, &cell, failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Object * o = cell;
  o->inline_capacity = inline_capacity;
  o->inline_used = 0;
  if (tail_bytes > 0) {
    memset(glecma_object_tail(o), 0, tail_bytes); // zero words: Numbers, until the type stores its own
  }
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
  // A cell may name a property the object did not have (the iterator prototypes' does).
  glecma_global_key_changed(agent, glecma_hv(agent, object), glecma_hv(agent, key),
      GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED);
  return GLECMA_OK;
}

/* Whether Set(O, key, v) with O itself the receiver does nothing but make the property `key` on O, which O has not:
 * OrdinarySet walks the chain, finds no descriptor, and CreateDataProperty defines it (clause 10.1.9.2 steps 1.b to 2.e).
 * For an array index of an array, ArraySetLength's own steps follow (clause 10.4.2.1 step 3), and `*out_length` is what
 * the length becomes (0 when it stays). Reads storage only. */
static bool adds_plainly(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, GLECMA_Value length_key,
    double * out_length) {
  *out_length = 0.0;
  if (agent->slow_paths_only || !glecma_value_is_ordinary_object(agent, object) ||
      !OWN_ORDINARY(agent, object, get_own_property) || !OWN_ORDINARY(agent, object, set) ||
      !OWN_ORDINARY(agent, object, get_prototype_of)) {
    return false;
  }
  const bool array = glecma_value_is_array(agent, object);
  if (!array && !OWN_ORDINARY(agent, object, define_own_property)) {
    return false;
  }
  const GLECMA_Shape * s = shape_of(glecma_cell_of(object));
  if ((s->flags & GLECMA_SHAPE_WATCH_MASK) != 0 || (s->flags & GLECMA_SHAPE_EXTENSIBLE) == 0 ||
      own_find(agent, object, key).found) {
    return false;
  }
  for (GLECMA_Value c = s->proto; glecma_value_is_object(c);) {
    if (!reads_own_from_storage(agent, c, key) || !OWN_ORDINARY(agent, c, set) ||
        !OWN_ORDINARY(agent, c, get_prototype_of)) {
      return false;
    }
    const GLECMA_Shape * cs = shape_of(glecma_cell_of(c));
    if ((cs->flags & GLECMA_SHAPE_WATCH_MASK) != 0 || own_find(agent, c, key).found) {
      return false;
    }
    c = cs->proto;
  }
  if (array && element_key(key)) {
    const Own length = own_find(agent, object, length_key);
    if (!length.found || glecma_info_kind(length.info) != GLECMA_PROP_DATA || glecma_info_watch(length.info) != 0) {
      return false;
    }
    const double now = glecma_number_value(own_value(object, &length));
    const double index = (double)element_index(key);
    if (index >= now) {
      if ((glecma_info_attrs(length.info) & GLECMA_ATTR_WRITABLE) == 0) {
        return false;
      }
      *out_length = index + 1.0;
    }
  }
  return true;
}

GLECMA_Result glecma_object_fast_add(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, GLECMA_Value value,
    bool * out_taken) {
  *out_taken = false;
  // The key `length` of an array, only looked up when the object is one: no allocation, and an array has made the atom.
  const GLECMA_Value length_word = glecma_value_is_array(agent, object)
      ? glecma_atom_peek_latin1(agent, (const uint8_t *)"length", 6)
      : GLECMA_UNDEFINED;
  double new_length = 0.0;
  if (!adds_plainly(agent, object, key, length_word, &new_length)) {
    return GLECMA_OK;
  }
  GLECMA_Result r = glecma_scope_open(agent, NULL);
  if (r != GLECMA_OK) {
    return r;
  }
  // The length's key is held too: the allocation below is a GC point.
  GLECMA_Handle o = GLECMA_NO_HANDLE, k = GLECMA_NO_HANDLE, v = GLECMA_NO_HANDLE, l = GLECMA_NO_HANDLE;
  r = glecma_handle_new(agent, object, &o, NULL);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, key, &k, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, value, &v, NULL);
  }
  if (r == GLECMA_OK && new_length != 0.0) {
    r = glecma_handle_new(agent, length_word, &l, NULL);
  }
  if (r == GLECMA_OK) {
    // The one allocating step, and it happens whole or not at all; nothing after it can be refused.
    r = own_add(agent, o, k, glecma_info_make(GLECMA_ATTR_WRITABLE | GLECMA_ATTR_ENUMERABLE | GLECMA_ATTR_CONFIGURABLE,
                                 GLECMA_PROP_DATA, 0u, 0u), v, GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_SET, NULL);
  }
  if (r == GLECMA_OK) {
    if (new_length != 0.0) {
      glecma_object_redefine_own_data(agent, glecma_hv(agent, o), glecma_hv(agent, l), glecma_number(new_length));
    }
    *out_taken = true;
  }
  (void)glecma_scope_close(agent);
  return r;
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
  glecma_global_key_changed(agent, ow, glecma_hv(agent, key), GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED);
  if (store != GLECMA_CELL_STORE_COUNT) {
    glecma_chain_changed(agent, ow, store);
  }
  return GLECMA_OK;
}

// A lazy slot whose value is what its materializer says at each read, and so is never made into a data property.
static bool is_live(uint32_t info) {
  return glecma_info_kind(info) == GLECMA_PROP_LAZY &&
         (glecma_info_materializer(info) == GLECMA_MATERIALIZER_FUNCTION_CALLER ||
             glecma_info_materializer(info) == GLECMA_MATERIALIZER_FUNCTION_ARGUMENTS);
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
  const bool live = is_live(w.info);
  GLECMA_Value argument = live ? glecma_hv(agent, object) : own_value(glecma_hv(agent, object), &w);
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
  if (r == GLECMA_OK && live) {
    // The value of this moment goes into the slot, which the caller reads next; the property stays lazy, so the
    // next read asks again. The fast paths and the location records never take a lazy slot.
    GLECMA_Value now = glecma_hv(agent, object);
    Own w2 = own_find(agent, now, glecma_hv(agent, key));
    own_store(agent, now, &w2, glecma_hv(agent, value));
  } else if (r == GLECMA_OK) {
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
  if ((glecma_info_watch(w.info) & GLECMA_WATCH_READ) != 0) {
    GLECMA_Value seen = data_or_absent(ow, &w);
    glecma_watch_notify(agent, GLECMA_WATCH_READ, ow, glecma_hv(agent, key), seen, seen);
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

/** @brief A current descriptor, as words (read where no GC point follows):
 *  storage's, or one a type's [[GetOwnProperty]] reported. */
typedef struct {
  bool found;
  bool accessor;
  uint32_t attrs;
  GLECMA_Value value;
  GLECMA_Value get;
  GLECMA_Value set;
} Current;

static Current current_of_storage(GLECMA_Value object, const Own * w) {
  Current c = {false, false, 0u, GLECMA_UNDEFINED, GLECMA_UNDEFINED, GLECMA_UNDEFINED};
  if (!w->found) {
    return c;
  }
  c.found = true;
  c.attrs = glecma_info_attrs(w->info);
  GLECMA_Value v = own_value(object, w);
  if (glecma_info_kind(w->info) == GLECMA_PROP_ACCESSOR) {
    c.accessor = true;
    c.get = glecma_accessor_pair_get(v);
    c.set = glecma_accessor_pair_set(v);
  } else {
    c.value = v;
  }
  return c;
}

// A complete descriptor (or NULL for undefined) as a Current.
static Current current_of_desc(const GLECMA_Agent * agent, const GLECMA_PropertyDescriptor * d) {
  Current c = {false, false, 0u, GLECMA_UNDEFINED, GLECMA_UNDEFINED, GLECMA_UNDEFINED};
  if (d == NULL) {
    return c;
  }
  c.found = true;
  c.accessor = is_accessor_desc(d);
  c.attrs = (d->enumerable ? GLECMA_ATTR_ENUMERABLE : 0u) | (d->configurable ? GLECMA_ATTR_CONFIGURABLE : 0u) |
            (!c.accessor && d->writable ? GLECMA_ATTR_WRITABLE : 0u);
  if (c.accessor) {
    c.get = desc_word(agent, d->get);
    c.set = desc_word(agent, d->set);
  } else {
    c.value = desc_word(agent, d->value);
  }
  return c;
}

// The validation half of ValidateAndApplyPropertyDescriptor (clause
// 10.1.6.3): whether the descriptor may be applied over `cur`. No GC point.
static bool validate(const GLECMA_Agent * agent, bool extensible, const GLECMA_PropertyDescriptor * desc,
    const Current * cur) {
  uint32_t f = desc->fields;
  if (!cur->found) {
    return extensible; // step 2.a
  }
  if (f == 0) {
    return true; // step 4
  }
  if ((cur->attrs & GLECMA_ATTR_CONFIGURABLE) == 0) { // step 5
    if ((f & GLECMA_DESC_CONFIGURABLE) && desc->configurable) {
      return false;
    }
    if ((f & GLECMA_DESC_ENUMERABLE) && desc->enumerable != ((cur->attrs & GLECMA_ATTR_ENUMERABLE) != 0)) {
      return false;
    }
    bool generic = !is_accessor_desc(desc) && !is_data_desc(desc);
    if (!generic && is_accessor_desc(desc) != cur->accessor) {
      return false;
    }
    if (cur->accessor) {
      if ((f & GLECMA_DESC_GET) && !desc_value_same(agent, desc->get, cur->get)) {
        return false;
      }
      if ((f & GLECMA_DESC_SET) && !desc_value_same(agent, desc->set, cur->set)) {
        return false;
      }
    } else if ((cur->attrs & GLECMA_ATTR_WRITABLE) == 0) {
      if ((f & GLECMA_DESC_WRITABLE) && desc->writable) {
        return false;
      }
      if ((f & GLECMA_DESC_VALUE) && !desc_value_same(agent, desc->value, cur->value)) {
        return false;
      }
    }
  }
  return true;
}

bool glecma_is_compatible_property_descriptor(const GLECMA_Agent * agent, bool extensible,
    const GLECMA_PropertyDescriptor * desc, const GLECMA_PropertyDescriptor * current) {
  if (agent == NULL || desc == NULL) {
    return false;
  }
  Current c = current_of_desc(agent, current);
  return validate(agent, extensible, desc, &c);
}

// The application half (clause 10.1.6.3, steps 2.c to 2.e and 6), on the
// object's storage, once validation has passed: a property the storage lacks
// is made from the descriptor's fields and the defaults; one it has takes the
// fields given. `element_store` is the route reported when it adds an
// element: a define, or a set that made the property. A GC point; a refusal
// changes nothing.
static GLECMA_Result apply(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_CellStore element_store, GLECMA_Failure * failure) {
  GLECMA_Value ow = glecma_hv(agent, object);
  Own w = own_find(agent, ow, glecma_hv(agent, key));
  uint32_t f = desc->fields;
  GLECMA_Result r;
  if (!w.found) {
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
    return r;
  }
  // A watched property: the write reaches the hook once it has succeeded,
  // with the data value before it (held: the steps below are GC points).
  bool watched = (glecma_info_watch(w.info) & GLECMA_WATCH_WRITE) != 0;
  if (is_live(w.info)) {
    // Not writable and not configurable: a define that validation let through changes nothing, and must not turn
    // the slot into a data property that keeps this moment's value.
    return GLECMA_OK;
  }
  if (f == 0) {
    if (watched) {
      GLECMA_Value v = data_or_absent(ow, &w);
      glecma_watch_notify(agent, GLECMA_WATCH_WRITE, ow, glecma_hv(agent, key), v, v);
    }
    return GLECMA_OK;
  }
  uint32_t attrs = glecma_info_attrs(w.info);
  bool accessor = glecma_info_kind(w.info) == GLECMA_PROP_ACCESSOR;
  GLECMA_Value current = own_value(ow, &w);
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
  GLECMA_Handle before = GLECMA_NO_HANDLE;
  if (watched) {
    r = glecma_handle_new(agent, data_or_absent(ow, &w), &before, failure);
    if (r != GLECMA_OK) {
      (void)glecma_scope_close(agent);
      return r;
    }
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
      glecma_global_key_changed(agent, ow2, glecma_hv(agent, key), GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED);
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
        // The pair is the same, so nothing above has told a cell that names the property.
        glecma_global_key_changed(agent, ow2, glecma_hv(agent, key), GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED);
      }
    }
    if (r == GLECMA_OK && watched) {
      GLECMA_Value ow2 = glecma_hv(agent, object);
      Own w2 = own_find(agent, ow2, glecma_hv(agent, key));
      glecma_watch_notify(agent, GLECMA_WATCH_WRITE, ow2, glecma_hv(agent, key), glecma_hv(agent, before),
          data_or_absent(ow2, &w2));
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

void glecma_object_redefine_own_data(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, GLECMA_Value value) {
  const Own w = own_find(agent, object, key);
  if (!w.found || glecma_info_kind(w.info) != GLECMA_PROP_DATA) {
    return;
  }
  const GLECMA_Value before = data_or_absent(object, &w);
  own_store(agent, object, &w, value);
  glecma_global_key_changed(agent, object, key, GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED);
  if ((glecma_info_watch(w.info) & GLECMA_WATCH_WRITE) != 0) {
    glecma_watch_notify(agent, GLECMA_WATCH_WRITE, object, key, before, value);
  }
}

// OrdinaryDefineOwnProperty over the storage alone (the object's own
// [[GetOwnProperty]] and [[IsExtensible]] being the Ordinary ones).
static GLECMA_Result define(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_CellStore element_store, bool * out_ok, GLECMA_Failure * failure) {
  *out_ok = false;
  GLECMA_Result r = materialize(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  Own w = own_find(agent, ow, glecma_hv(agent, key));
  Current cur = current_of_storage(ow, &w);
  bool extensible = (shape_of(glecma_cell_of(ow))->flags & GLECMA_SHAPE_EXTENSIBLE) != 0;
  if (!validate(agent, extensible, desc, &cur)) {
    return glecma_object_ok(failure);
  }
  r = apply(agent, object, key, desc, element_store, failure);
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

static GLECMA_Result remove_own(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Failure * failure);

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
  Own w = own_find(agent, glecma_hv(agent, object), glecma_hv(agent, key));
  if (w.found && (glecma_info_attrs(w.info) & GLECMA_ATTR_CONFIGURABLE) == 0) {
    *out_ok = false;
    return glecma_object_ok(failure);
  }
  r = remove_own(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  *out_ok = true;
  return glecma_object_ok(failure);
}

// Removes the own property `key` from the storage, if it is there (clause
// 10.1.10.1, step 3.a). A GC point (an object leaving the shape tree); a
// refusal changes nothing.
// A property with watch bits `watch` was deleted: its watches end, and a
// write watch reaches the hook.
static void removed_watched(GLECMA_Agent * agent, uint32_t watch, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value before) {
  if (watch == 0) {
    return;
  }
  glecma_watch_forget(agent, object, key);
  if ((watch & GLECMA_WATCH_WRITE) != 0) {
    glecma_watch_notify(agent, GLECMA_WATCH_WRITE, object, key, before, GLECMA_ABSENT);
  }
}

static GLECMA_Result remove_own(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Failure * failure) {
  GLECMA_Value ow = glecma_hv(agent, object);
  GLECMA_Value k = glecma_hv(agent, key);
  Own w = own_find(agent, ow, k);
  if (!w.found) {
    return GLECMA_OK;
  }
  // A watched property: its watches end with it, and a write watch is told
  // of the delete once it is done. Nothing between the two allocates.
  uint32_t watch = glecma_info_watch(w.info);
  GLECMA_Result r;
  if (w.element) {
    // The element layer clears its slot before any count falls, and an
    // element removed invalidates no cell.
    GLECMA_ElementFound f = element_of(&w);
    GLECMA_Value before = data_or_absent(ow, &w);
    glecma_elements_remove(agent, ow, &f);
    removed_watched(agent, watch, ow, k, before);
    return GLECMA_OK;
  }
  GLECMA_Object * o = glecma_cell_of(ow);
  if (!w.dict) {
    const GLECMA_Shape * s = shape_of(o);
    if (w.index + 1u == s->count && s->made_by == GLECMA_MADE_ADD && s->key == k) {
      // The last property added: its slot is cleared, then given back, and the
      // object goes back to the shape it had before the add.
      void * holder = NULL;
      GLECMA_Value * slot = slot_ptr(o, w.index, &holder);
      GLECMA_Value before = data_or_absent(ow, &w);
      (void)grheap_clear_range(agent->heap, holder, slot, sizeof(GLECMA_Value));
      if (w.index < o->inline_capacity) {
        o->inline_used = w.index;
      } else {
        ((GLECMA_NamedStore *)holder)->used = w.index - o->inline_capacity;
      }
      glecma_store(agent, o, &o->shape, s->parent);
      glecma_global_key_changed(agent, ow, k, GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DELETED);
      glecma_chain_changed(agent, ow, GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_DELETED);
      removed_watched(agent, watch, ow, k, before);
      return GLECMA_OK;
    }
    r = to_dictionary(agent, object, 0u, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    ow = glecma_hv(agent, object);
    k = glecma_hv(agent, key);
    w = own_find(agent, ow, k);
    o = glecma_cell_of(ow);
  }
  GLECMA_Value before = data_or_absent(ow, &w);
  glecma_dict_delete(agent, o->slots, w.index);
  if (glecma_info_watch(w.info) != 0) {
    dict_refresh_flags(o);
  }
  glecma_global_key_changed(agent, ow, k, GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DELETED);
  glecma_chain_changed(agent, ow, GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_DELETED);
  removed_watched(agent, watch, ow, k, before);
  return GLECMA_OK;
}

/* ---- Has, get, set -------------------------------------------------------------------------- */

// The storage-level has, get and set are the Ordinary algorithms with the
// outcomes an ordinary chain gives mapped back: a getter or setter found is
// returned. A chain whose objects threw or delegated otherwise is refused as
// invalid: those callers take the outcome (methods.h).
static GLECMA_Result not_completed(GLECMA_Failure * failure) {
  return glecma_object_invalid(failure, "A method on the chain threw or delegated other than to a getter or setter");
}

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
  // A thread that does not own the agent takes the slow path, which refuses it.
  if (glecma_owner_ok(agent) &&
      glecma_object_fast_has(agent, glecma_hv(agent, object), glecma_hv(agent, key), out_has)) {
    return glecma_object_ok(failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Outcome o = {GLECMA_DONE, 0u, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  r = glecma_ordinary_has_property(agent, object, key, &o, failure);
  if (r == GLECMA_OK && o.completion != GLECMA_DONE) {
    r = not_completed(failure);
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    return r;
  }
  *out_has = o.boolean;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_object_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle receiver,
    GLECMA_GetResult * out, GLECMA_Failure * failure) {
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
  if (glecma_handle_get(agent, receiver, &scratch) != GLECMA_OK) {
    return glecma_object_invalid(failure, "A receiver handle that is not valid");
  }
  GLECMA_Handle result;
  GLECMA_Value found = GLECMA_UNDEFINED;
  if (glecma_owner_ok(agent) &&
      glecma_object_fast_get(agent, glecma_hv(agent, object), glecma_hv(agent, key), &found)) {
    r = glecma_handle_new(agent, found, &result, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    out->getter = false;
    out->handle = result;
    return glecma_object_ok(failure);
  }
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &result, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Outcome o = {GLECMA_DONE, 0u, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  r = glecma_ordinary_get(agent, object, key, receiver, &o, failure);
  bool getter = false;
  GLECMA_Value answer = GLECMA_UNDEFINED;
  if (r == GLECMA_OK) {
    if (o.completion == GLECMA_DONE) {
      answer = glecma_hv(agent, o.value);
    } else if (o.completion == GLECMA_DELEGATE && o.routine == GLECMA_ROUTINE_NONE) {
      answer = glecma_hv(agent, o.value);
      getter = true;
    } else {
      r = not_completed(failure);
    }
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
  if (glecma_owner_ok(agent) &&
      glecma_object_fast_set(agent, glecma_hv(agent, object), glecma_hv(agent, key), glecma_hv(agent, value),
          glecma_hv(agent, receiver))) {
    out->setter = false;
    out->ok = true;
    out->handle = GLECMA_NO_HANDLE;
    return glecma_object_ok(failure);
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
  GLECMA_Outcome o = {GLECMA_DONE, 0u, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  r = glecma_ordinary_set(agent, object, key, value, receiver, &o, failure);
  bool ok = false;
  bool is_setter = false;
  GLECMA_Value setter = GLECMA_UNDEFINED;
  if (r == GLECMA_OK) {
    if (o.completion == GLECMA_DONE) {
      ok = o.boolean;
    } else if (o.completion == GLECMA_DELEGATE && o.routine == GLECMA_ROUTINE_CALL_SETTER) {
      is_setter = true;
      ok = true;
      (void)glecma_slots_get(agent, o.arguments, 0, &setter);
    } else {
      r = not_completed(failure);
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
  return glecma_object_own_keys_polled(agent, object, out_keys, NULL, failure);
}

GLECMA_Result glecma_object_own_keys_after_polled(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t length,
    GLECMA_Handle * out_keys, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  if (length == 0) {
    return glecma_object_own_keys_polled(agent, object, out_keys, poll, failure);
  }
  GLECMA_Handle list = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &list, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Handle ordinary = GLECMA_NO_HANDLE, made = GLECMA_NO_HANDLE;
  r = glecma_object_own_keys_polled(agent, object, &ordinary, poll, failure);
  uint32_t extra = 0;
  if (r == GLECMA_OK) {
    (void)glecma_slots_value_words(glecma_hv(agent, ordinary), &extra);
    r = glecma_slots_new(agent, length + extra, &made, failure);
  }
  bool going = true;
  for (uint32_t i = 0; r == GLECMA_OK && going && i < length + extra;) {
    const uint32_t from = i, end = length + extra - i > GLECMA_WORK_CHUNK ? i + GLECMA_WORK_CHUNK : length + extra;
    for (; i < end; i++) {
      GLECMA_Value k = i < length ? glecma_key_of_index(i)
                                  : glecma_slots_value_words(glecma_hv(agent, ordinary), &extra)[i - length];
      (void)glecma_slots_set(agent, made, i, k);
    }
    going = glecma_work_report(poll, end - from);
  }
  if (r == GLECMA_OK && !going) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
    r = GLECMA_ERR_LIMIT;
  }
  if (r == GLECMA_OK) {
    (void)glecma_handle_set(agent, list, glecma_hv(agent, made));
    *out_keys = list;
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
  }
  return r;
}

uint32_t glecma_object_own_key_count(GLECMA_Value object) {
  return own_count(glecma_cell_of(object)) + glecma_elements_count(object);
}

GLECMA_Result glecma_object_own_keys_polled(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle * out_keys,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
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
  uint32_t count = glecma_object_own_key_count(ow);
  uint32_t local[32];
  uint32_t * room = local;
  if (indices > 16u) {
    uint64_t refusals = grcore_context_memory_refusals(agent->context);
    room = (uint64_t)indices * 2u * sizeof(uint32_t) <= SIZE_MAX
        ? gcu_allocator_malloc(agent->allocator, (size_t)indices * 2u * sizeof(uint32_t))
        : NULL;
    if (room == NULL) {
      return glecma_agent_alloc_failed(agent->context, refusals, failure);
    }
  }
  // The object and the list are found again after each report, which may move them; nothing else can change them.
  GLECMA_Handle keys = GLECMA_NO_HANDLE;
  r = glecma_slots_new(agent, count, &keys, failure);
  const uint32_t * sorted = r == GLECMA_OK ? glecma_elements_indices(agent, object, room, indices, poll) : NULL;
  bool going = sorted != NULL;
  uint32_t at = 0;
  while (going && at < indices) {
    const uint32_t from = at, end = indices - at > GLECMA_WORK_CHUNK ? at + GLECMA_WORK_CHUNK : indices;
    for (; at < end; at++) {
      (void)glecma_slots_set(agent, keys, at, glecma_key_of_index(sorted[at]));
    }
    going = glecma_work_report(poll, end - from);
  }
  const uint32_t span = key_span(glecma_cell_of(glecma_hv(agent, object)));
  for (int pass = 0; pass < 2; pass++) {
    for (uint32_t i = 0; going && i < span;) {
      const GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, object));
      const uint32_t from = i, end = span - i > GLECMA_WORK_CHUNK ? i + GLECMA_WORK_CHUNK : span;
      for (; i < end; i++) {
        GLECMA_Value k;
        if (key_at(o, i, &k) && glecma_key_is_symbol(k) == (pass == 1)) {
          (void)glecma_slots_set(agent, keys, at++, k);
        }
      }
      going = glecma_work_report(poll, end - from);
    }
  }
  if (room != local) {
    gcu_allocator_free(agent->allocator, room);
  }
  if (r == GLECMA_OK && !going) {
    glecma_handle_drop_last(agent);
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
    return GLECMA_ERR_LIMIT;
  }
  *out_keys = keys;
  return r == GLECMA_OK ? glecma_object_ok(failure) : r;
}

bool glecma_object_seek_integer_name(GLECMA_Agent * agent, GLECMA_Handle object, uint64_t from, uint64_t to, bool backward,
    uint64_t * out, GLECMA_WorkPoll * poll) {
  bool found = false;
  const uint32_t span = key_span(glecma_cell_of(glecma_hv(agent, object)));
  for (uint32_t i = 0; i < span;) {
    const GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, object)); // found again after each report
    const uint32_t before = i, end = span - i > GLECMA_WORK_CHUNK ? i + GLECMA_WORK_CHUNK : span;
    for (; i < end; i++) {
      GLECMA_Value k;
      if (key_at(o, i, &k) && glecma_key_is_index(k)) {
        const uint64_t index = glecma_key_index(k);
        if (index >= from && index <= to && (!found || (backward ? index > *out : index < *out))) {
          *out = index;
          found = true;
        }
      }
    }
    if (!glecma_work_report(poll, end - before)) {
      return false;
    }
  }
  return found;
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

GLECMA_Value glecma_object_prototype_word(GLECMA_Value object) {
  return glecma_shape_of_object(object)->proto;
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
  // Clause 10.1.2.1, step 8: the walk stops at an object whose
  // [[GetPrototypeOf]] is not the ordinary one (a Proxy's, a host's).
  for (GLECMA_Value p = v; glecma_value_is_object(p); p = shape_of(glecma_cell_of(p))->proto) {
    if (p == ow) {
      return glecma_object_ok(failure);
    }
    if (!OWN_ORDINARY(agent, p, get_prototype_of)) {
      break;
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
  glecma_named_prototype_changed(agent, glecma_hv(agent, object));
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
// place in a dictionary. An integrity level redefines the properties whose
// attributes it changes (clause 7.3.15, by [[DefineOwnProperty]]), so each of
// those is reported to the global binding cells of the object.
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
      if (made == GLECMA_MADE_INTEGRITY) {
        const GLECMA_Shape * s = shape_of(o);
        for (uint32_t i = 0; i < s->count; i++) {
          if (glecma_shape_info_at(s->parent, i) != glecma_shape_info_at(o->shape, i)) {
            glecma_global_key_changed(agent, glecma_hv(agent, object), glecma_shape_key_at(o->shape, i),
                GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED);
          }
        }
      }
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
          if (x != di[e]) {
            di[e] = x;
            glecma_global_key_changed(agent, glecma_hv(agent, object), d->entries[2u * e],
                GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED);
          }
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
      (location->attributes & GLECMA_ATTR_WRITABLE) == 0 ||
      glecma_object_has_global_cells(glecma_hv(agent, location->holder))) {
    return GLECMA_OK; // a global object with binding cells takes the slow path, which reports the write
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
  return glecma_object_value_watch_bits(o);
}

uint32_t glecma_object_value_watch_bits(GLECMA_Value object) {
  return ((glecma_shape_of_object(object)->flags & GLECMA_SHAPE_WATCH_MASK) >> GLECMA_SHAPE_WATCH_SHIFT) |
         glecma_elements_watch_bits(object);
}

/* ---- Adding a property that is not there --------------------------------------------------------- */

// Adds `key` with the entry `info` and the word `word` when the object has no such property and is extensible;
// `*out_ok` false, and nothing changed, otherwise. A GC point.
static GLECMA_Result add_new(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, uint32_t info,
    GLECMA_Value word, GLECMA_CellStore element_store, bool * out_ok, GLECMA_Failure * failure) {
  GLECMA_Value ow = glecma_hv(agent, object);
  *out_ok = false;
  if (own_find(agent, ow, glecma_hv(agent, key)).found ||
      (glecma_shape_of_object(ow)->flags & GLECMA_SHAPE_EXTENSIBLE) == 0) {
    return glecma_object_ok(failure);
  }
  GLECMA_Handle value;
  GLECMA_Result r = glecma_handle_new(agent, word, &value, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = own_add(agent, object, key, info, value, element_store, failure);
  glecma_handle_drop_last(agent);
  if (r != GLECMA_OK) {
    return r;
  }
  *out_ok = true;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_object_add_data(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    uint32_t attributes, GLECMA_Handle value, bool * out_ok, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value word = GLECMA_UNDEFINED;
  if (agent == NULL || out_ok == NULL || (attributes & ~GLECMA_ATTR_ALL) != 0 ||
      glecma_handle_get(agent, value, &word) != GLECMA_OK) {
    return glecma_object_invalid(failure, "A NULL agent or output, attributes or a value not accepted");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  return r != GLECMA_OK ? r
      : add_new(agent, object, key, glecma_info_make(attributes, GLECMA_PROP_DATA, 0u, 0u), word,
            GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED, out_ok, failure);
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
  return r != GLECMA_OK ? r
      : add_new(agent, object, key, glecma_info_make(attributes, GLECMA_PROP_LAZY, 0u, (uint32_t)materializer), argument,
            GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_LAZY_DEFINED, out_ok, failure);
}

/* ---- What a test reads ------------------------------------------------------------------- */

static GLECMA_OwnPeek peek_at(GLECMA_Value object, const Own * w, GLECMA_Value * out_value) {
  GLECMA_OwnPeek p = {false, 0, 0, 0, 0};
  if (!w->found) {
    return p;
  }
  p.found = true;
  p.attributes = (uint8_t)glecma_info_attrs(w->info);
  p.kind = (uint8_t)glecma_info_kind(w->info);
  p.watch = (uint8_t)glecma_info_watch(w->info);
  p.materializer = glecma_info_materializer(w->info);
  if (out_value != NULL) {
    *out_value = own_value(object, w);
  }
  return p;
}

GLECMA_OwnPeek glecma_object_peek(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value * out_value) {
  const Own w = own_find(agent, object, key);
  return peek_at(object, &w, out_value);
}

bool glecma_object_is_plain(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (agent->slow_paths_only || !glecma_value_is_ordinary_object(agent, v) ||
      glecma_shape_of_object(v)->type != GLECMA_OBJECT_TYPE_ORDINARY || glecma_object_value_watch_bits(v) != 0) {
    return false;
  }
  const GLECMA_Object * o = glecma_cell_of(v);
  return glecma_value_is_undefined(o->info) || glecma_value_is_undefined(((const GLECMA_ProtoInfo *)glecma_cell_of(o->info))->privates);
}

bool glecma_object_elements_packed(GLECMA_Value object, uint32_t * out_count) {
  const GLECMA_ElementsForm form = glecma_elements_form(object);
  *out_count = form == GLECMA_ELEMENTS_NONE ? 0 : glecma_elements_count(object);
  return form == GLECMA_ELEMENTS_NONE || form == GLECMA_ELEMENTS_PACKED;
}

GLECMA_OwnPeek glecma_object_element_at(const GLECMA_Agent * agent, GLECMA_Value object, uint32_t i, GLECMA_Value * out_value) {
  const GLECMA_ElementFound f = glecma_elements_find(agent, object, i);
  const Own w = {f.found, false, f.entry, f.info, true, f.sparse};
  return peek_at(object, &w, out_value);
}

uint32_t glecma_object_named_places(GLECMA_Value object) {
  const GLECMA_Object * o = glecma_cell_of(object);
  return is_dict(o) ? ((const GLECMA_Dictionary *)glecma_cell_of(o->slots))->used : shape_of(o)->count;
}

GLECMA_OwnPeek glecma_object_named_at(GLECMA_Value object, uint32_t i, GLECMA_Value * out_key, GLECMA_Value * out_value) {
  const GLECMA_Object * o = glecma_cell_of(object);
  Own w = {true, is_dict(o), i, 0, false, false};
  if (w.dict) {
    GLECMA_Dictionary * d = glecma_cell_of(o->slots);
    w.info = glecma_dict_info(d)[i];
    w.found = (w.info & GLECMA_INFO_DELETED) == 0;
    *out_key = d->entries[2u * i];
  } else {
    w.info = glecma_shape_info_at(o->shape, i);
    *out_key = glecma_shape_key_at(o->shape, i);
  }
  return peek_at(object, &w, out_value);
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

/* ---- The Ordinary internal methods (clause 10.1) ------------------------------------------------- */

// Every entry checks its object and key, and makes the outcome's handles
// when the caller has not (glecma_outcome_prepare): so its answer is written
// into handles of the caller's scope, whatever scopes the entry opens.
static GLECMA_Result entry_begin(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or outcome");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  return glecma_outcome_prepare(agent, out, failure);
}

static GLECMA_Outcome sub_outcome(void) {
  GLECMA_Outcome o = {GLECMA_DONE, 0u, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  return o;
}

static GLECMA_PropertyDescriptor no_desc(void) {
  GLECMA_PropertyDescriptor d = {0, false, false, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  return d;
}

// A sub-step's THREW or DELEGATE taken over: THREW passes up as it is (the
// value is already in the pending-exception slot); DELEGATE becomes the
// routine that resumes the caller's algorithm before that sub-step.
static GLECMA_Result pass_up(GLECMA_Agent * agent, const GLECMA_Outcome * sub, GLECMA_Outcome * out,
    GLECMA_Routine resume, uint32_t n, const GLECMA_Handle * args, GLECMA_Failure * failure) {
  if (sub->completion == GLECMA_THREW) {
    out->completion = GLECMA_THREW;
    return glecma_object_ok(failure);
  }
  return glecma_delegate_routine(agent, out, resume, n, args, NULL, failure);
}

GLECMA_Result glecma_ordinary_get_prototype_of(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, GLECMA_NO_HANDLE, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  return glecma_done_value(agent, out, shape_of(obj_of(agent, object))->proto, failure);
}

GLECMA_Result glecma_ordinary_set_prototype_of(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle proto,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, GLECMA_NO_HANDLE, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value fixed = GLECMA_UNDEFINED;
  if (glecma_islot_get(agent, glecma_hv(agent, object), GLECMA_ISLOT_IMMUTABLE_PROTOTYPE, &fixed)) {
    // SetImmutablePrototype (clause 10.4.7.2): only the prototype it has is accepted.
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, proto, &v);
    return glecma_done_boolean(out, v == GLECMA_NULL, failure);
  }
  bool ok = false;
  r = glecma_object_set_prototype(agent, object, proto, &ok, failure);
  return r == GLECMA_OK ? glecma_done_boolean(out, ok, failure) : r;
}

GLECMA_Result glecma_ordinary_is_extensible(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, GLECMA_NO_HANDLE, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  return glecma_done_boolean(out, (shape_of(obj_of(agent, object))->flags & GLECMA_SHAPE_EXTENSIBLE) != 0, failure);
}

GLECMA_Result glecma_ordinary_prevent_extensions(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, GLECMA_NO_HANDLE, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_object_prevent_extensions(agent, object, failure);
  return r == GLECMA_OK ? glecma_done_boolean(out, true, failure) : r;
}

// OrdinaryGetOwnProperty. `notify` false for a step of another Ordinary
// method that asks the object's own [[GetOwnProperty]]: a step inside a
// method is not a read a watch is told of (see "The watches" in design.md),
// and the C path, which reads the storage for that step, tells it nothing.
static GLECMA_Result ordinary_gop(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, bool notify, GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, key, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (out_desc == NULL) {
    return glecma_object_invalid(failure, "A NULL descriptor output");
  }
  r = glecma_desc_prepare(agent, out_desc, failure);
  if (r == GLECMA_OK) {
    r = materialize(agent, object, key, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  Own w = own_find(agent, ow, glecma_hv(agent, key));
  out_desc->fields = 0;
  out_desc->writable = out_desc->enumerable = out_desc->configurable = false;
  if (!w.found) {
    return glecma_done_boolean(out, false, failure);
  }
  if (notify && (glecma_info_watch(w.info) & GLECMA_WATCH_READ) != 0) {
    GLECMA_Value seen = data_or_absent(ow, &w);
    glecma_watch_notify(agent, GLECMA_WATCH_READ, ow, glecma_hv(agent, key), seen, seen);
  }
  Current c = current_of_storage(ow, &w);
  out_desc->enumerable = (c.attrs & GLECMA_ATTR_ENUMERABLE) != 0;
  out_desc->configurable = (c.attrs & GLECMA_ATTR_CONFIGURABLE) != 0;
  if (c.accessor) {
    out_desc->fields = GLECMA_DESC_GET | GLECMA_DESC_SET | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    (void)glecma_handle_set(agent, out_desc->get, c.get);
    (void)glecma_handle_set(agent, out_desc->set, c.set);
  } else {
    out_desc->fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    out_desc->writable = (c.attrs & GLECMA_ATTR_WRITABLE) != 0;
    (void)glecma_handle_set(agent, out_desc->value, c.value);
  }
  return glecma_done_boolean(out, true, failure);
}

GLECMA_Result glecma_ordinary_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return ordinary_gop(agent, object, key, out_desc, out, true, failure);
}

// A step of an Ordinary method that asks O.[[GetOwnProperty]](P): the
// Ordinary one without the read watch, any other through the table.
static GLECMA_Result own_desc_step(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (OWN_ORDINARY(agent, glecma_hv(agent, object), get_own_property)) {
    return ordinary_gop(agent, object, key, out_desc, out, false, failure);
  }
  return glecma_obj_get_own_property(agent, object, key, out_desc, out, failure);
}

GLECMA_Result glecma_ordinary_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, key, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (desc == NULL || (is_accessor_desc(desc) && is_data_desc(desc))) {
    return glecma_object_invalid(failure, "A NULL descriptor, or one with both data and accessor fields");
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  if (OWN_ORDINARY(agent, ow, get_own_property) && OWN_ORDINARY(agent, ow, is_extensible)) {
    bool ok = false;
    r = define(agent, object, key, desc, GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED, &ok, failure);
    return r == GLECMA_OK ? glecma_done_boolean(out, ok, failure) : r;
  }
  // Step 1: current, through the object's own [[GetOwnProperty]]; step 2:
  // IsExtensible(O); step 3: ValidateAndApplyPropertyDescriptor.
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Outcome sub = sub_outcome();
  GLECMA_PropertyDescriptor current = no_desc();
  GLECMA_Handle desc_object = GLECMA_NO_HANDLE;
  r = own_desc_step(agent, object, key, &current, &sub, failure);
  if (r == GLECMA_OK && sub.completion != GLECMA_DONE) {
    if (sub.completion == GLECMA_DELEGATE) {
      r = glecma_from_property_descriptor(agent, desc, GLECMA_NO_HANDLE, &desc_object, failure);
    }
    if (r == GLECMA_OK) {
      GLECMA_Handle args[3] = {object, key, desc_object};
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_ORDINARY_DEFINE, 3, args, failure);
    }
    (void)glecma_scope_close(agent);
    return r;
  }
  bool found = sub.boolean;
  bool extensible = false;
  if (r == GLECMA_OK) {
    sub = sub_outcome();
    r = glecma_obj_is_extensible(agent, object, &sub, failure);
  }
  if (r == GLECMA_OK && sub.completion != GLECMA_DONE) {
    GLECMA_Handle current_object = GLECMA_NO_HANDLE;
    if (sub.completion == GLECMA_DELEGATE) {
      r = glecma_from_property_descriptor(agent, desc, GLECMA_NO_HANDLE, &desc_object, failure);
      if (r == GLECMA_OK && found) {
        r = glecma_from_property_descriptor(agent, &current, GLECMA_NO_HANDLE, &current_object, failure);
      }
    }
    if (r == GLECMA_OK) {
      GLECMA_Handle args[4] = {object, key, desc_object, current_object};
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_ORDINARY_DEFINE_EXTENSIBLE, 4, args, failure);
    }
    (void)glecma_scope_close(agent);
    return r;
  }
  extensible = sub.boolean;
  if (r == GLECMA_OK) {
    r = glecma_validate_and_apply(agent, object, key, extensible, desc, found ? &current : NULL, out, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_validate_and_apply(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    bool extensible, const GLECMA_PropertyDescriptor * desc, const GLECMA_PropertyDescriptor * current,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, key, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (desc == NULL || (is_accessor_desc(desc) && is_data_desc(desc))) {
    return glecma_object_invalid(failure, "A NULL descriptor, or one with both data and accessor fields");
  }
  Current cur = current_of_desc(agent, current);
  if (!validate(agent, extensible, desc, &cur)) {
    return glecma_done_boolean(out, false, failure);
  }
  r = materialize(agent, object, key, failure);
  if (r == GLECMA_OK) {
    r = apply(agent, object, key, desc, GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED, failure);
  }
  return r == GLECMA_OK ? glecma_done_boolean(out, true, failure) : r;
}

// The parent step every chain walk shares (clause 10.1.7.1 step 3, 10.1.8.1
// step 2.a, 10.1.9.2 step 1.a): the object's [[GetPrototypeOf]], in C when
// it is the Ordinary one. `*out_parent` is set on DONE; otherwise the sub
// outcome is left for the caller to pass up.
static GLECMA_Result parent_of(GLECMA_Agent * agent, GLECMA_Handle cursor, GLECMA_Outcome * sub,
    GLECMA_Value * out_parent, GLECMA_Failure * failure) {
  GLECMA_Value c = glecma_hv(agent, cursor);
  *sub = sub_outcome();
  if (OWN_ORDINARY(agent, c, get_prototype_of)) {
    *out_parent = shape_of(glecma_cell_of(c))->proto;
    return GLECMA_OK;
  }
  GLECMA_Result r = glecma_obj_get_prototype_of(agent, cursor, sub, failure);
  if (r == GLECMA_OK && sub->completion == GLECMA_DONE) {
    *out_parent = glecma_hv(agent, sub->value);
  }
  return r;
}

GLECMA_Result glecma_ordinary_has_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, key, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  bool has = false;
  if (glecma_owner_ok(agent) &&
      glecma_object_fast_has(agent, glecma_hv(agent, object), glecma_hv(agent, key), &has)) {
    return glecma_done_boolean(out, has, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle cursor;
  r = glecma_handle_new(agent, glecma_hv(agent, object), &cursor, failure);
  while (r == GLECMA_OK) {
    GLECMA_Value c = glecma_hv(agent, cursor);
    bool found;
    if (OWN_ORDINARY(agent, c, get_own_property)) {
      found = own_find(agent, c, glecma_hv(agent, key)).found;
    } else {
      GLECMA_Outcome sub = sub_outcome();
      GLECMA_PropertyDescriptor d = no_desc();
      r = own_desc_step(agent, cursor, key, &d, &sub, failure);
      if (r != GLECMA_OK) {
        break;
      }
      if (sub.completion != GLECMA_DONE) {
        GLECMA_Handle args[2] = {cursor, key};
        r = pass_up(agent, &sub, out, GLECMA_ROUTINE_ORDINARY_HAS, 2, args, failure);
        break;
      }
      found = sub.boolean;
    }
    if (found) {
      r = glecma_done_boolean(out, true, failure);
      break;
    }
    GLECMA_Outcome sub = GLECMA_OUTCOME_INIT;
    GLECMA_Value parent = GLECMA_NULL;
    r = parent_of(agent, cursor, &sub, &parent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    if (sub.completion != GLECMA_DONE) {
      GLECMA_Handle args[2] = {cursor, key};
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_ORDINARY_HAS_PARENT, 2, args, failure);
      break;
    }
    if (!glecma_value_is_object(parent)) {
      r = glecma_done_boolean(out, false, failure);
      break;
    }
    (void)glecma_handle_set(agent, cursor, parent);
    if (!OWN_ORDINARY(agent, parent, has_property)) {
      r = glecma_obj_has_property(agent, cursor, key, out, failure); // step 4: parent.[[HasProperty]](P)
      break;
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_ordinary_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, key, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value scratch = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, receiver, &scratch) != GLECMA_OK) {
    return glecma_object_invalid(failure, "A receiver handle that is not valid");
  }
  GLECMA_Value fast = GLECMA_UNDEFINED;
  if (glecma_owner_ok(agent) &&
      glecma_object_fast_get(agent, glecma_hv(agent, object), glecma_hv(agent, key), &fast)) {
    return glecma_done_value(agent, out, fast, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle cursor, getter;
  r = glecma_handle_new(agent, glecma_hv(agent, object), &cursor, failure);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &getter, failure);
  }
  while (r == GLECMA_OK) {
    GLECMA_Value c = glecma_hv(agent, cursor);
    bool found = false, accessor = false;
    GLECMA_Value answer = GLECMA_UNDEFINED;
    if (OWN_ORDINARY(agent, c, get_own_property)) {
      r = materialize(agent, cursor, key, failure);
      if (r != GLECMA_OK) {
        break;
      }
      c = glecma_hv(agent, cursor);
      Own w = own_find(agent, c, glecma_hv(agent, key));
      if (w.found) {
        Current cur = current_of_storage(c, &w);
        found = true;
        accessor = cur.accessor;
        answer = accessor ? cur.get : cur.value;
        if ((glecma_info_watch(w.info) & GLECMA_WATCH_READ) != 0) {
          GLECMA_Value v = data_or_absent(c, &w);
          glecma_watch_notify(agent, GLECMA_WATCH_READ, c, glecma_hv(agent, key), v, v);
        }
      }
    } else {
      GLECMA_Outcome sub = sub_outcome();
      GLECMA_PropertyDescriptor d = no_desc();
      r = own_desc_step(agent, cursor, key, &d, &sub, failure);
      if (r != GLECMA_OK) {
        break;
      }
      if (sub.completion != GLECMA_DONE) {
        GLECMA_Handle args[3] = {cursor, key, receiver};
        r = pass_up(agent, &sub, out, GLECMA_ROUTINE_ORDINARY_GET, 3, args, failure);
        break;
      }
      if (sub.boolean) {
        found = true;
        accessor = is_accessor_desc(&d);
        answer = accessor ? desc_word(agent, d.get) : desc_word(agent, d.value);
      }
    }
    if (found) {
      // Steps 3 to 7: a data property's value, or Call(getter, Receiver),
      // returned as the call form.
      if (accessor && answer != GLECMA_UNDEFINED) {
        (void)glecma_handle_set(agent, getter, answer);
        r = glecma_delegate_call(agent, out, getter, receiver, 0, NULL, failure);
      } else {
        r = glecma_done_value(agent, out, answer, failure);
      }
      break;
    }
    GLECMA_Outcome sub = GLECMA_OUTCOME_INIT;
    GLECMA_Value parent = GLECMA_NULL;
    r = parent_of(agent, cursor, &sub, &parent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    if (sub.completion != GLECMA_DONE) {
      GLECMA_Handle args[3] = {cursor, key, receiver};
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_ORDINARY_GET_PARENT, 3, args, failure);
      break;
    }
    if (!glecma_value_is_object(parent)) {
      r = glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
      break;
    }
    (void)glecma_handle_set(agent, cursor, parent);
    if (!OWN_ORDINARY(agent, parent, get)) {
      r = glecma_obj_get(agent, cursor, key, receiver, out, failure); // step 2.c: parent.[[Get]](P, Receiver)
      break;
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

// OrdinarySetWithOwnDescriptor (clause 10.1.9.2) from step 2.b, once the own
// descriptor was a writable data descriptor: the receiver's own property.
static GLECMA_Result set_receiver(GLECMA_Agent * agent, GLECMA_Handle key, GLECMA_Handle value,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Value rv = glecma_hv(agent, receiver);
  if (!glecma_value_is_ordinary_object(agent, rv)) {
    return glecma_done_boolean(out, false, failure); // step 2.b
  }
  GLECMA_Result r;
  if (OWN_ORDINARY(agent, rv, get_own_property) && OWN_ORDINARY(agent, rv, define_own_property)) {
    r = materialize(agent, receiver, key, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    rv = glecma_hv(agent, receiver);
    Own e = own_find(agent, rv, glecma_hv(agent, key));
    if (e.found) {
      if (glecma_info_kind(e.info) == GLECMA_PROP_ACCESSOR || (glecma_info_attrs(e.info) & GLECMA_ATTR_WRITABLE) == 0) {
        return glecma_done_boolean(out, false, failure); // steps 2.d.i and 2.d.ii
      }
      GLECMA_Value before = own_value(rv, &e);
      own_store(agent, rv, &e, glecma_hv(agent, value)); // step 2.d.iv: the value alone
      glecma_global_key_changed(agent, rv, glecma_hv(agent, key), GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_SET);
      if ((glecma_info_watch(e.info) & GLECMA_WATCH_WRITE) != 0) {
        glecma_watch_notify(agent, GLECMA_WATCH_WRITE, rv, glecma_hv(agent, key), before, glecma_hv(agent, value));
      }
      return glecma_done_boolean(out, true, failure);
    }
    GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                       GLECMA_DESC_CONFIGURABLE,
        true, true, true, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    bool ok = false;
    r = define(agent, receiver, key, &d, GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_SET, &ok, failure);
    return r == GLECMA_OK ? glecma_done_boolean(out, ok, failure) : r; // step 2.e
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Outcome sub = sub_outcome();
  GLECMA_PropertyDescriptor existing = no_desc();
  r = own_desc_step(agent, receiver, key, &existing, &sub, failure); // step 2.c
  if (r == GLECMA_OK && sub.completion != GLECMA_DONE) {
    GLECMA_Handle args[3] = {receiver, key, value};
    r = pass_up(agent, &sub, out, GLECMA_ROUTINE_SET_RECEIVER, 3, args, failure);
  } else if (r == GLECMA_OK && sub.boolean) {
    if (is_accessor_desc(&existing) || !existing.writable) {
      r = glecma_done_boolean(out, false, failure);
    } else {
      GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE, false, false, false, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
      r = glecma_obj_define_own_property(agent, receiver, key, &d, out, failure);
    }
  } else if (r == GLECMA_OK) {
    GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                       GLECMA_DESC_CONFIGURABLE,
        true, true, true, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    r = glecma_obj_define_own_property(agent, receiver, key, &d, out, failure); // CreateDataProperty
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_ordinary_set_receiver(GLECMA_Agent * agent, GLECMA_Handle key, GLECMA_Handle value,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or outcome");
  }
  GLECMA_Value scratch = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, key, &scratch) != GLECMA_OK || !is_key(agent, scratch) ||
      glecma_handle_get(agent, value, &scratch) != GLECMA_OK || glecma_handle_get(agent, receiver, &scratch) != GLECMA_OK) {
    return glecma_object_invalid(failure, "A key, value or receiver handle that is not valid");
  }
  GLECMA_Result r = glecma_outcome_prepare(agent, out, failure);
  return r == GLECMA_OK ? set_receiver(agent, key, value, receiver, out, failure) : r;
}

GLECMA_Result glecma_ordinary_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle value,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, key, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value scratch = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, value, &scratch) != GLECMA_OK || glecma_handle_get(agent, receiver, &scratch) != GLECMA_OK) {
    return glecma_object_invalid(failure, "A value or receiver handle that is not valid");
  }
  if (glecma_owner_ok(agent) &&
      glecma_object_fast_set(agent, glecma_hv(agent, object), glecma_hv(agent, key), glecma_hv(agent, value),
          glecma_hv(agent, receiver))) {
    return glecma_done_boolean(out, true, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle cursor, setter;
  r = glecma_handle_new(agent, glecma_hv(agent, object), &cursor, failure);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &setter, failure);
  }
  while (r == GLECMA_OK) {
    // OrdinarySet step 1: ownDesc, through the object's own [[GetOwnProperty]].
    GLECMA_Value c = glecma_hv(agent, cursor);
    bool found = false;
    Current cur = {false, false, 0u, GLECMA_UNDEFINED, GLECMA_UNDEFINED, GLECMA_UNDEFINED};
    if (OWN_ORDINARY(agent, c, get_own_property)) {
      r = materialize(agent, cursor, key, failure);
      if (r != GLECMA_OK) {
        break;
      }
      c = glecma_hv(agent, cursor);
      Own w = own_find(agent, c, glecma_hv(agent, key));
      cur = current_of_storage(c, &w);
      found = w.found;
    } else {
      GLECMA_Outcome sub = sub_outcome();
      GLECMA_PropertyDescriptor d = no_desc();
      r = own_desc_step(agent, cursor, key, &d, &sub, failure);
      if (r != GLECMA_OK) {
        break;
      }
      if (sub.completion != GLECMA_DONE) {
        GLECMA_Handle args[4] = {cursor, key, value, receiver};
        r = pass_up(agent, &sub, out, GLECMA_ROUTINE_ORDINARY_SET, 4, args, failure);
        break;
      }
      found = sub.boolean;
      if (found) {
        cur = current_of_desc(agent, &d);
      }
    }
    if (found) {
      if (cur.accessor) {
        // Steps 3 to 7: no setter, false; otherwise Call(setter, Receiver,
        // « V ») and true, which is the CALL_SETTER routine.
        if (cur.set == GLECMA_UNDEFINED) {
          r = glecma_done_boolean(out, false, failure);
        } else {
          (void)glecma_handle_set(agent, setter, cur.set);
          GLECMA_Handle args[3] = {setter, receiver, value};
          r = glecma_delegate_routine(agent, out, GLECMA_ROUTINE_CALL_SETTER, 3, args, NULL, failure);
        }
      } else if ((cur.attrs & GLECMA_ATTR_WRITABLE) == 0) {
        r = glecma_done_boolean(out, false, failure); // step 2.a
      } else {
        r = set_receiver(agent, key, value, receiver, out, failure);
      }
      break;
    }
    // Step 1 of OrdinarySetWithOwnDescriptor: the parent's [[Set]], or a
    // writable data property's defaults at the chain's end.
    GLECMA_Outcome sub = GLECMA_OUTCOME_INIT;
    GLECMA_Value parent = GLECMA_NULL;
    r = parent_of(agent, cursor, &sub, &parent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    if (sub.completion != GLECMA_DONE) {
      GLECMA_Handle args[4] = {cursor, key, value, receiver};
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_ORDINARY_SET_PARENT, 4, args, failure);
      break;
    }
    if (!glecma_value_is_object(parent)) {
      r = set_receiver(agent, key, value, receiver, out, failure);
      break;
    }
    (void)glecma_handle_set(agent, cursor, parent);
    if (!OWN_ORDINARY(agent, parent, set)) {
      r = glecma_obj_set(agent, cursor, key, value, receiver, out, failure); // step 1.b.i
      break;
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_ordinary_delete_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, key, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value ow = glecma_hv(agent, object);
  bool found, configurable;
  if (OWN_ORDINARY(agent, ow, get_own_property)) {
    Own w = own_find(agent, ow, glecma_hv(agent, key));
    found = w.found;
    configurable = (glecma_info_attrs(w.info) & GLECMA_ATTR_CONFIGURABLE) != 0;
  } else {
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Outcome sub = sub_outcome();
    GLECMA_PropertyDescriptor d = no_desc();
    r = own_desc_step(agent, object, key, &d, &sub, failure);
    if (r == GLECMA_OK && sub.completion != GLECMA_DONE) {
      GLECMA_Handle args[2] = {object, key};
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_ORDINARY_DELETE, 2, args, failure);
      (void)glecma_scope_close(agent);
      return r;
    }
    found = sub.boolean;
    configurable = d.configurable;
    (void)glecma_scope_close(agent);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  if (!found) {
    return glecma_done_boolean(out, true, failure); // step 2
  }
  if (!configurable) {
    return glecma_done_boolean(out, false, failure); // step 4
  }
  r = remove_own(agent, object, key, failure); // step 3
  return r == GLECMA_OK ? glecma_done_boolean(out, true, failure) : r;
}

GLECMA_Result glecma_object_remove_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL) {
    return glecma_object_invalid(failure, "A NULL agent");
  }
  GLECMA_Result r = check(agent, object, key, failure);
  if (r == GLECMA_OK) {
    r = remove_own(agent, object, key, failure);
  }
  return r == GLECMA_OK ? glecma_object_ok(failure) : r;
}

GLECMA_Result glecma_ordinary_own_property_keys(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = entry_begin(agent, object, GLECMA_NO_HANDLE, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle keys;
  r = glecma_object_own_keys(agent, object, &keys, failure);
  if (r == GLECMA_OK) {
    r = glecma_done_value(agent, out, glecma_hv(agent, keys), failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

/* ---- The ordinary method table ------------------------------------------------------------------- */

static const GLECMA_ObjectMethods ordinary_methods = {
    (uint32_t)sizeof(GLECMA_ObjectMethods),
    0u,
    glecma_ordinary_get_prototype_of,
    glecma_ordinary_set_prototype_of,
    glecma_ordinary_is_extensible,
    glecma_ordinary_prevent_extensions,
    glecma_ordinary_get_own_property,
    glecma_ordinary_define_own_property,
    glecma_ordinary_has_property,
    glecma_ordinary_get,
    glecma_ordinary_set,
    glecma_ordinary_delete_property,
    glecma_ordinary_own_property_keys,
    NULL,
    NULL,
};

const GLECMA_ObjectMethods * glecma_ordinary_methods(void) {
  return &ordinary_methods;
}
