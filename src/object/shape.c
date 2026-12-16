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
 * Shapes, the property table shapes share along a chain, the transition
 * table, the object type table and the root shapes.
 *
 * **The transition table** is a weak array of the heap (a weak list): a
 * parent holds its children weakly, so a shape no object and no child
 * reaches is collected and its slot cleared; a child holds its parent
 * strongly. Every read of a slot is the heap's weak-read entry, never a
 * plain load (the poison arm catches one). Slots are filled in order; when
 * every slot is filled, the live children are copied in order into a new
 * table of twice as many (at most the fan-out threshold), slot by slot
 * through the weak read and the store entry. A transition is matched by the
 * child's own label (how it was made, its key, its entry info or its
 * prototype), compared as words: no key and no code holds a shape's address.
 * A table counts its live children: an append raises the count, and the
 * array's `cleared` function lowers it by the slots the heap's report lists
 * (`grheap_weak_cleared_next`), so the fan-out check and the size of the next
 * build read a count, not a scan. A heap image writes a slot whose child it
 * does not hold cleared without a report, so after a restore the count can
 * be above the children held, never below, until the table is built again
 * (which counts by weak read); a count above can only send an object to the
 * dictionary form early, which nothing can observe.
 *
 * **The property table** holds a shape's keys and their info words in
 * insertion order. A shape that adds a property shares its parent's table
 * and appends to it in place when it is the table's tip (the parent's count
 * is the table's `used`), so a chain of n additions costs one table of n
 * entries, not n tables. Any other change copies. Entries [0, n) of a table
 * are never changed once written, so every shape of n properties that names
 * it reads the same n. A table of ::GLECMA_PTABLE_HASHED entries or more has
 * a hash index under the agent's hash epoch; an index taken under another
 * epoch is rebuilt in place at the next lookup (plain data, no allocation),
 * so a rehash under a new seed reaches every shape without a list of them.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "key/key_internal.h"
#include "object/methods.h"
#include "object/object_internal.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/image.h>
#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/weak.h>

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* ---- Heap types ----------------------------------------------------------------- */

// Nothing of the object model holds a host pointer (a type is an ordinal, a
// materializer an id), so an image needs nothing named but the type a shape
// stands for (shape_snapshot): every other hook writes and reads nothing. The
// weak lists are written as weak by the heap itself.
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

static void shape_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Shape * s = payload;
  GLECMA_Value * words = &s->parent;
  for (unsigned i = 0; i < GLECMA_SHAPE_WORDS; i++) {
    grheap_trace_word(tracer, &words[i]);
  }
}

_Static_assert(offsetof(GLECMA_Shape, table) == (GLECMA_SHAPE_WORDS - 1u) * sizeof(GLECMA_Value),
    "a shape's traced words are its first GLECMA_SHAPE_WORDS");
_Static_assert(offsetof(GLECMA_PropertyTable, keys) == GLECMA_PTABLE_KEYS, "the keys' offset as published");
_Static_assert(offsetof(GLECMA_WeakList, slots) == GLECMA_WEAK_LIST_SLOTS, "the slots' offset as published");

static void ptable_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_PropertyTable * t = payload;
  for (uint32_t i = 0; i < t->used; i++) {
    grheap_trace_word(tracer, &t->keys[i]);
  }
}

static GRHEAP_Result shape_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer);
static GRHEAP_Result shape_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user);

static const GRHEAP_Type shape_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript shape", sizeof(GLECMA_Shape),
    shape_trace, NULL, NULL, shape_snapshot, shape_restore, &glecma_value_codec);

static const GRHEAP_Type ptable_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript property table",
    sizeof(GLECMA_PropertyTable), ptable_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

// The heap's report of the slots a collection cleared: each held a referent
// the count held. Plain C, with the heap busy: it reads the report and writes
// the list's plain header, nothing else.
static void weak_list_cleared(GRHEAP_Heap * heap, void * payload) {
  GLECMA_WeakList * list = payload;
  size_t cursor = 0, index = 0;
  while (grheap_weak_cleared_next(heap, payload, &cursor, &index)) {
    list->live--;
  }
}

static const GRHEAP_WeakSpec weak_list_spec = {
    GRHEAP_WEAK_ARRAY, offsetof(GLECMA_WeakList, slots), 0, 0, true, weak_list_cleared};

// No trace function: the header is plain data and the slots are the heap's.
static const GRHEAP_Type transition_table_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript transition table",
    sizeof(GLECMA_WeakList), NULL, NULL, &weak_list_spec, no_snapshot, no_restore, &glecma_value_codec);

static const GRHEAP_Type dependents_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript cell dependents",
    sizeof(GLECMA_WeakList), NULL, NULL, &weak_list_spec, no_snapshot, no_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_shape_type(void) {
  return &shape_type;
}

const GRHEAP_Type * glecma_property_table_type(void) {
  return &ptable_type;
}

const GRHEAP_Type * glecma_transition_table_type(void) {
  return &transition_table_type;
}

const GRHEAP_Type * glecma_cell_dependents_type(void) {
  return &dependents_type;
}

/* ---- Results ------------------------------------------------------------------------ */

GLECMA_Result glecma_object_ok(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

GLECMA_Result glecma_object_invalid(GLECMA_Failure * failure, const char * message) {
  glecma_failure_set(failure, GLECMA_ERR_INVALID, message, NULL, NULL, 0, NULL);
  return GLECMA_ERR_INVALID;
}

/* ---- Weak lists ------------------------------------------------------------------ */

GLECMA_Result glecma_weak_list_new(GLECMA_Agent * agent, const GRHEAP_Type * type, uint32_t capacity,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Handle h;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &h, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc_with(agent, type, offsetof(GLECMA_WeakList, slots) + (size_t)capacity * sizeof(uint64_t),
      GRHEAP_LIFETIME_LONG, &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_WeakList * list = cell;
  list->capacity = capacity;
  list->used = 0;
  list->live = 0;
  list->reserved = 0;
  (void)glecma_handle_set(agent, h, glecma_value_from_cell(GLECMA_TAG_OBJECT, list));
  *out = h;
  return GLECMA_OK;
}

GLECMA_Value glecma_weak_list_read(const GLECMA_Agent * agent, GLECMA_Value list, uint32_t i) {
  const GLECMA_WeakList * l = glecma_cell_of(list);
  return grheap_weak_read_word(agent->heap, l, &l->slots[i]);
}

uint32_t glecma_weak_list_live(const GLECMA_Agent * agent, GLECMA_Value list) {
  (void)agent;
  if (!glecma_value_is_object(list)) {
    return 0;
  }
  return ((const GLECMA_WeakList *)glecma_cell_of(list))->live;
}

void glecma_weak_list_append(GLECMA_Agent * agent, GLECMA_Value list, GLECMA_Value v) {
  GLECMA_WeakList * l = glecma_cell_of(list);
  (void)grheap_store_word(agent->heap, l, &l->slots[l->used], v);
  l->used++;
  l->live++;
}

void glecma_weak_list_copy(GLECMA_Agent * agent, GLECMA_Value from, GLECMA_Value to) {
  if (!glecma_value_is_object(from)) {
    return;
  }
  const GLECMA_WeakList * f = glecma_cell_of(from);
  for (uint32_t i = 0; i < f->used; i++) {
    GLECMA_Value v = glecma_weak_list_read(agent, from, i);
    if (v != 0) {
      glecma_weak_list_append(agent, to, v);
    }
  }
}

/* ---- Object types ----------------------------------------------------------------- */

static const GLECMA_ObjectTypeIdentity ordinary_identity = {0, 0, "lang-ecmascript ordinary object", 1};

static bool identity_equal(const GLECMA_ObjectTypeIdentity * a, const GLECMA_ObjectTypeIdentity * b) {
  return a->registry_id == b->registry_id && a->registry_generation == b->registry_generation &&
         a->version == b->version && strcmp(a->name, b->name) == 0;
}

// Registers or finds a type; an identity registered with another method
// table or another descriptor is refused, so one identity is one type.
GLECMA_Result glecma_object_type_register_entry(GLECMA_Agent * agent, const GLECMA_ObjectTypeIdentity * identity,
    const struct GLECMA_ObjectMethods * methods, const struct GRCORE_HostType * host, uint32_t * out_type,
    GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || identity == NULL || identity->name == NULL || out_type == NULL || methods == NULL) {
    return glecma_object_invalid(failure, "A NULL agent, identity, name, table or output");
  }
  if (identity_equal(identity, &ordinary_identity)) {
    if (methods != glecma_ordinary_methods() || host != NULL) {
      return glecma_object_invalid(failure, "The ordinary type's identity is registered with another table");
    }
    *out_type = GLECMA_OBJECT_TYPE_ORDINARY;
    return glecma_object_ok(failure);
  }
  for (uint32_t i = 0; i < agent->type_count; i++) {
    if (identity_equal(identity, &agent->types[i].identity)) {
      if (agent->types[i].methods != methods || agent->types[i].host != host) {
        return glecma_object_invalid(failure, "The identity is registered with another table or descriptor");
      }
      *out_type = i + 1u;
      return glecma_object_ok(failure);
    }
  }
  if (agent->type_count + 1u >= UINT32_C(0x10000)) {
    return glecma_object_invalid(failure, "The agent has registered as many object types as it can name");
  }
  uint64_t refusals = grcore_context_memory_refusals(agent->context);
  size_t n = strlen(identity->name);
  char * name = gcu_allocator_malloc(agent->allocator, n + 1u);
  if (name == NULL) {
    return glecma_agent_alloc_failed(agent->context, refusals, failure);
  }
  memcpy(name, identity->name, n + 1u);
  if (agent->type_count == agent->type_capacity) {
    uint32_t capacity = agent->type_capacity == 0 ? 4u : agent->type_capacity * 2u;
    refusals = grcore_context_memory_refusals(agent->context);
    GLECMA_ObjectTypeEntry * grown = gcu_allocator_calloc(agent->allocator, capacity, sizeof(GLECMA_ObjectTypeEntry));
    if (grown == NULL) {
      gcu_allocator_free(agent->allocator, name);
      return glecma_agent_alloc_failed(agent->context, refusals, failure);
    }
    if (agent->type_count > 0) {
      memcpy(grown, agent->types, (size_t)agent->type_count * sizeof(GLECMA_ObjectTypeEntry));
    }
    gcu_allocator_free(agent->allocator, agent->types);
    agent->types = grown;
    agent->type_capacity = capacity;
  }
  GLECMA_ObjectTypeEntry * e = &agent->types[agent->type_count];
  e->identity = *identity;
  e->identity.name = name;
  e->methods = methods;
  e->host = host;
  agent->type_count++;
  *out_type = agent->type_count;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_object_type_register(GLECMA_Agent * agent, const GLECMA_ObjectTypeIdentity * identity,
    uint32_t * out_type, GLECMA_Failure * failure) {
  return glecma_object_type_register_entry(agent, identity, glecma_ordinary_methods(), NULL, out_type, failure);
}

// A shape names its object type by the ordinal the agent gave it, which an
// image cannot hold: it writes the type's whole identity (contract 13.1)
// beside the ordinal, and a restore accepts the shape only into an agent whose
// type of that ordinal has that identity. The per-type root shapes of the
// agent record are a slot array by ordinal, so the destination registers its
// types in the order the source did, and this is where a difference is found.
static const GLECMA_ObjectTypeIdentity * identity_of_ordinal(const GLECMA_Agent * agent, uint32_t type) {
  if (type == GLECMA_OBJECT_TYPE_ORDINARY) {
    return &ordinary_identity;
  }
  const GLECMA_ObjectTypeEntry * e = glecma_object_type_entry(agent, type);
  return e == NULL ? NULL : &e->identity;
}

static GRHEAP_Result shape_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  const GLECMA_Agent * agent = glecma_agent_of(context);
  const GLECMA_Shape * s = payload;
  const GLECMA_ObjectTypeIdentity * id = identity_of_ordinal(agent, s->type);
  if (id == NULL) {
    return GRHEAP_ERR_INVALID;
  }
  GRHEAP_Result r = grheap_image_writer_u32(writer, s->type);
  if (r == GRHEAP_OK) {
    r = grheap_image_writer_u64(writer, id->registry_id);
  }
  if (r == GRHEAP_OK) {
    r = grheap_image_writer_u64(writer, id->registry_generation);
  }
  if (r == GRHEAP_OK) {
    r = grheap_image_writer_string(writer, id->name);
  }
  if (r == GRHEAP_OK) {
    r = grheap_image_writer_u32(writer, id->version);
  }
  return r;
}

static GRHEAP_Result shape_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)user;
  const GLECMA_Agent * agent = glecma_agent_of(context);
  const GLECMA_Shape * s = payload;
  uint32_t ordinal = 0, version = 0;
  uint64_t registry_id = 0, generation = 0;
  const char * name = NULL;
  GRHEAP_Result r = grheap_image_reader_u32(reader, &ordinal);
  if (r == GRHEAP_OK) {
    r = grheap_image_reader_u64(reader, &registry_id);
  }
  if (r == GRHEAP_OK) {
    r = grheap_image_reader_u64(reader, &generation);
  }
  if (r == GRHEAP_OK) {
    r = grheap_image_reader_string(reader, &name, NULL);
  }
  if (r == GRHEAP_OK) {
    r = grheap_image_reader_u32(reader, &version);
  }
  if (r != GRHEAP_OK) {
    return r;
  }
  const GLECMA_ObjectTypeIdentity * mine = identity_of_ordinal(agent, ordinal);
  GLECMA_ObjectTypeIdentity theirs = {registry_id, generation, name, version};
  if (ordinal != s->type || mine == NULL || !identity_equal(mine, &theirs)) {
    return GRHEAP_ERR_INVALID;
  }
  return GRHEAP_OK;
}

const GLECMA_ObjectTypeEntry * glecma_object_type_entry(const GLECMA_Agent * agent, uint32_t type) {
  return agent == NULL || type == GLECMA_OBJECT_TYPE_ORDINARY || type > agent->type_count ? NULL
                                                                                          : &agent->types[type - 1u];
}

uint32_t glecma_object_type_count(const GLECMA_Agent * agent) {
  return agent == NULL ? 0 : agent->type_count + 1u;
}

void glecma_agent_types_release(GLECMA_Agent * agent) {
  for (uint32_t i = 0; i < agent->type_count; i++) {
    gcu_allocator_free(agent->allocator, (void *)(uintptr_t)agent->types[i].identity.name);
  }
  gcu_allocator_free(agent->allocator, agent->types);
  agent->types = NULL;
  agent->type_count = 0;
  agent->type_capacity = 0;
}

/* ---- Thresholds --------------------------------------------------------------------- */

void glecma_agent_shape_thresholds(const GLECMA_Agent * agent, GLECMA_ShapeThresholds * out) {
  *out = agent->thresholds;
}

GLECMA_Result glecma_agent_set_shape_thresholds(GLECMA_Agent * agent, const GLECMA_ShapeThresholds * thresholds) {
  if (agent == NULL || thresholds == NULL || thresholds->inline_slots > GLECMA_OBJECT_INLINE_SLOTS_MAX) {
    return GLECMA_ERR_INVALID;
  }
  agent->thresholds = *thresholds;
  return GLECMA_OK;
}

void glecma_agent_element_thresholds(const GLECMA_Agent * agent, GLECMA_ElementThresholds * out) {
  *out = agent->element_thresholds;
}

GLECMA_Result glecma_agent_set_element_thresholds(GLECMA_Agent * agent, const GLECMA_ElementThresholds * thresholds) {
  if (agent == NULL || thresholds == NULL) {
    return GLECMA_ERR_INVALID;
  }
  agent->element_thresholds = *thresholds;
  return GLECMA_OK;
}

/* ---- Making shapes and tables --------------------------------------------------------- */

// A new shape, every word undefined and the rest zero, in a new handle. A GC
// point. The cell is valid until the next one.
static GLECMA_Result shape_alloc(GLECMA_Agent * agent, GLECMA_Handle * out, GLECMA_Shape ** out_shape,
    GLECMA_Failure * failure) {
  GLECMA_Handle h;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &h, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc_with(agent, &shape_type, sizeof(GLECMA_Shape), GRHEAP_LIFETIME_LONG, &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Shape * s = cell;
  GLECMA_Value * words = &s->parent;
  for (unsigned i = 0; i < GLECMA_SHAPE_WORDS; i++) {
    glecma_store(agent, s, &words[i], GLECMA_UNDEFINED);
  }
  glecma_store(agent, s, &s->proto, GLECMA_NULL);
  (void)glecma_handle_set(agent, h, glecma_value_from_cell(GLECMA_TAG_OBJECT, s));
  agent->shapes_made++;
  *out = h;
  *out_shape = s;
  return GLECMA_OK;
}

static size_t ptable_bytes(uint32_t capacity) {
  uint32_t buckets = capacity >= GLECMA_PTABLE_HASHED ? 2u * capacity : 0u;
  return offsetof(GLECMA_PropertyTable, keys) + (size_t)capacity * (sizeof(GLECMA_Value) + sizeof(uint32_t)) +
         (size_t)buckets * sizeof(uint32_t);
}

static GLECMA_Result ptable_new(GLECMA_Agent * agent, uint32_t capacity, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  GLECMA_Handle h;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &h, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc_with(agent, &ptable_type, ptable_bytes(capacity), GRHEAP_LIFETIME_LONG, &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_PropertyTable * t = cell;
  t->capacity = capacity;
  t->used = 0;
  t->epoch = 0;
  t->buckets = capacity >= GLECMA_PTABLE_HASHED ? 2u * capacity : 0u;
  (void)glecma_handle_set(agent, h, glecma_value_from_cell(GLECMA_TAG_OBJECT, t));
  *out = h;
  return GLECMA_OK;
}

static void bucket_put(uint32_t * bucket, uint32_t buckets, uint32_t entry, uint32_t hash) {
  uint32_t i = glecma_hash_index_first(buckets, hash);
  while (bucket[i] != 0) {
    i = glecma_hash_index_next(buckets, i);
  }
  bucket[i] = entry + 1u;
}

// Builds a table's hash index again under the agent's epoch: plain data, so
// a lookup may do it on a table another shape shares without a GC point.
static void ptable_rebuild(const GLECMA_Agent * agent, GLECMA_PropertyTable * t) {
  uint32_t * bucket = glecma_ptable_bucket(t);
  memset(bucket, 0, (size_t)t->buckets * sizeof(uint32_t));
  for (uint32_t i = 0; i < t->used; i++) {
    bucket_put(bucket, t->buckets, i, glecma_key_hash(agent, t->keys[i]));
  }
  t->epoch = agent->hash_epoch;
}

static void ptable_append(GLECMA_Agent * agent, GLECMA_PropertyTable * t, GLECMA_Value key, uint32_t info) {
  uint32_t i = t->used;
  (void)grheap_store_word(agent->heap, t, &t->keys[i], key);
  glecma_ptable_info(t)[i] = info;
  t->used = i + 1u;
  if (t->buckets != 0 && t->epoch == agent->hash_epoch) {
    bucket_put(glecma_ptable_bucket(t), t->buckets, i, glecma_key_hash(agent, key));
  }
}

int64_t glecma_shape_find(const GLECMA_Agent * agent, GLECMA_Value shape, GLECMA_Value key) {
  const GLECMA_Shape * s = glecma_cell_of(shape);
  uint32_t n = s->count;
  if (n == 0) {
    return -1;
  }
  GLECMA_PropertyTable * t = glecma_cell_of(s->table);
  if (t->buckets == 0) {
    for (uint32_t i = 0; i < n; i++) {
      if (t->keys[i] == key) {
        return i;
      }
    }
    return -1;
  }
  if (t->epoch != agent->hash_epoch) {
    ptable_rebuild(agent, t);
  }
  const uint32_t * bucket = glecma_ptable_bucket(t);
  for (uint32_t i = glecma_hash_index_first(t->buckets, glecma_key_hash(agent, key)); bucket[i] != 0;
       i = glecma_hash_index_next(t->buckets, i)) {
    uint32_t e = bucket[i] - 1u;
    if (e < n && t->keys[e] == key) {
      return e;
    }
  }
  return -1;
}

GLECMA_Value glecma_shape_key_at(GLECMA_Value shape, uint32_t i) {
  const GLECMA_Shape * s = glecma_cell_of(shape);
  const GLECMA_PropertyTable * t = glecma_cell_of(s->table);
  return t->keys[i];
}

uint32_t glecma_shape_info_at(GLECMA_Value shape, uint32_t i) {
  const GLECMA_Shape * s = glecma_cell_of(shape);
  GLECMA_PropertyTable * t = glecma_cell_of(s->table);
  return glecma_ptable_info(t)[i];
}

/* ---- Root shapes ----------------------------------------------------------------------- */

GLECMA_Result glecma_shape_root(GLECMA_Agent * agent, uint32_t type, GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_agent_record_ensure(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_AgentRecord * record = glecma_agent_record(agent);
  uint32_t length = 0;
  GLECMA_Value * roots = glecma_value_is_object(record->root_shapes)
                             ? glecma_slots_value_words(record->root_shapes, &length)
                             : NULL;
  if (type < length && glecma_value_is_object(roots[type])) {
    return glecma_handle_new(agent, roots[type], out, failure);
  }
  // The table of roots, as long as the type table, then the root itself.
  GLECMA_Handle table = GLECMA_NO_HANDLE;
  uint32_t want = glecma_object_type_count(agent);
  if (length < want) {
    GLECMA_Handle old;
    r = glecma_handle_new(agent, record->root_shapes, &old, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    r = length == 0 ? glecma_slots_new_with(agent, want, GRHEAP_LIFETIME_LONG, &table, failure)
                    : glecma_slots_resize(agent, old, want, &table, failure);
    if (r != GLECMA_OK) {
      glecma_handle_drop_last(agent);
      return r;
    }
  }
  GLECMA_Handle h;
  GLECMA_Shape * s = NULL;
  r = shape_alloc(agent, &h, &s, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  s->type = type;
  s->flags = GLECMA_SHAPE_EXTENSIBLE;
  s->made_by = GLECMA_MADE_ROOT;
  record = glecma_agent_record(agent); // found again after the GC points
  if (table != GLECMA_NO_HANDLE) {
    glecma_store(agent, record, &record->root_shapes, glecma_hv(agent, table));
  }
  roots = glecma_slots_value_words(record->root_shapes, NULL);
  glecma_store(agent, glecma_cell_of(record->root_shapes), &roots[type], glecma_hv(agent, h));
  *out = h;
  return glecma_object_ok(failure);
}

GLECMA_Value glecma_shape_value_root(const GLECMA_Agent * agent, uint32_t type) {
  const GLECMA_AgentRecord * record = glecma_agent_record(agent);
  if (record == NULL || !glecma_value_is_object(record->root_shapes)) {
    return GLECMA_UNDEFINED;
  }
  uint32_t length = 0;
  GLECMA_Value * roots = glecma_slots_value_words(record->root_shapes, &length);
  return type < length ? roots[type] : GLECMA_UNDEFINED;
}

uint32_t glecma_shape_value_type(GLECMA_Value shape) {
  return ((const GLECMA_Shape *)glecma_cell_of(shape))->type;
}

/* ---- Transitions ------------------------------------------------------------------------ */

static bool label_matches(const GLECMA_Agent * agent, const GLECMA_Shape * child, const GLECMA_Transition * label) {
  if (child->made_by != (uint32_t)label->made_by) {
    return false;
  }
  switch (label->made_by) {
    case GLECMA_MADE_ADD:
    case GLECMA_MADE_RECONFIGURE:
    case GLECMA_MADE_WATCH:
      return child->key == glecma_hv(agent, label->key) && child->info == label->info;
    case GLECMA_MADE_PROTO:
      return child->proto == glecma_hv(agent, label->proto);
    case GLECMA_MADE_INTEGRITY:
      return child->info == label->info;
    default:
      return true;
  }
}

static GLECMA_Value find_child(const GLECMA_Agent * agent, const GLECMA_Shape * from, const GLECMA_Transition * label) {
  if (!glecma_value_is_object(from->transitions)) {
    return 0;
  }
  const GLECMA_WeakList * l = glecma_cell_of(from->transitions);
  for (uint32_t i = 0; i < l->used; i++) {
    GLECMA_Value child = glecma_weak_list_read(agent, from->transitions, i);
    if (child != 0 && label_matches(agent, glecma_cell_of(child), label)) {
      return child;
    }
  }
  return 0;
}

// The watch and lazy flags of a table's first n entries.
static uint32_t entry_flags(GLECMA_PropertyTable * t, uint32_t n) {
  uint32_t flags = 0;
  const uint32_t * info = glecma_ptable_info(t);
  for (uint32_t i = 0; i < n; i++) {
    flags |= glecma_info_watch(info[i]) << GLECMA_SHAPE_WATCH_SHIFT;
    if (glecma_info_kind(info[i]) == GLECMA_PROP_LAZY) {
      flags |= GLECMA_SHAPE_LAZY;
    }
  }
  return flags;
}

// The capacity of a table made for a shape of n entries that its children
// may extend: room to grow by half, within the property threshold.
static uint32_t table_capacity(const GLECMA_Agent * agent, uint32_t n) {
  uint32_t limit = agent->thresholds.dictionary_properties > n ? agent->thresholds.dictionary_properties : n;
  uint32_t want = n + n / 2u + 4u;
  return want < limit ? want : (limit > 0 ? limit : 1u);
}

static uint32_t integrity_info(uint32_t info, uint32_t level) {
  uint32_t out = info & ~GLECMA_ATTR_CONFIGURABLE;
  if (level == GLECMA_INTEGRITY_FROZEN && glecma_info_kind(info) != GLECMA_PROP_ACCESSOR) {
    out &= ~GLECMA_ATTR_WRITABLE;
  }
  return out;
}

GLECMA_Result glecma_shape_transition(GLECMA_Agent * agent, GLECMA_Handle from_h, const GLECMA_Transition * label,
    GLECMA_Handle * out_child, GLECMA_Failure * failure) {
  const GLECMA_Shape * from = glecma_cell_of(glecma_hv(agent, from_h));
  GLECMA_Value existing = find_child(agent, from, label);
  if (existing != 0) {
    return glecma_handle_new(agent, existing, out_child, failure);
  }
  // The fan-out: a shape with as many live children as the threshold makes
  // no more. A table never has more slots than the threshold, so a table
  // with room has fewer live children than it, unless a test lowered it.
  uint32_t fanout = agent->thresholds.transition_fanout;
  const GLECMA_WeakList * tt = glecma_value_is_object(from->transitions) ? glecma_cell_of(from->transitions) : NULL;
  bool need_table = tt == NULL || tt->used == tt->capacity;
  uint32_t live = 0;
  if (need_table || tt->used >= fanout) {
    live = glecma_weak_list_live(agent, from->transitions);
    if (live >= fanout) {
      *out_child = GLECMA_NO_HANDLE;
      return glecma_object_ok(failure);
    }
  }
  uint32_t n = from->count;
  // What the child's property table is: the parent's, the parent's with one
  // entry appended in place (the parent is the table's tip and it has room),
  // or a new one.
  bool appends = label->made_by == GLECMA_MADE_ADD;
  bool shares = label->made_by == GLECMA_MADE_PROTO || label->made_by == GLECMA_MADE_EXTENSIONS ||
                (label->made_by == GLECMA_MADE_INTEGRITY && n == 0);
  bool append_in_place = false;
  if (appends && glecma_value_is_object(from->table)) {
    const GLECMA_PropertyTable * t = glecma_cell_of(from->table);
    append_in_place = t->used == n && n < t->capacity;
  }
  bool new_table = !shares && !append_in_place;

  // Every allocation first, each held in a handle; nothing changes until all
  // have succeeded. The result's handle is made first, so that it is the one
  // left in the caller's scope.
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
  GLECMA_Handle grown = GLECMA_NO_HANDLE, table = GLECMA_NO_HANDLE, child_h = GLECMA_NO_HANDLE;
  if (need_table) {
    uint32_t capacity = live == 0 ? 1u : live * 2u;
    capacity = capacity > fanout ? fanout : capacity;
    capacity = capacity < live + 1u ? live + 1u : capacity;
    r = glecma_weak_list_new(agent, &transition_table_type, capacity, &grown, failure);
  }
  if (r == GLECMA_OK && new_table) {
    r = ptable_new(agent, table_capacity(agent, appends ? n + 1u : n), &table, failure);
  }
  GLECMA_Shape * child = NULL;
  if (r == GLECMA_OK) {
    r = shape_alloc(agent, &child_h, &child, failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    glecma_handle_drop_last(agent);
    return r;
  }

  // Nothing below is a GC point. Every cell is found again from its handle.
  GLECMA_Value from_word = glecma_hv(agent, from_h);
  GLECMA_Shape * parent = glecma_cell_of(from_word);
  GLECMA_Value child_word = glecma_hv(agent, child_h);
  child = glecma_cell_of(child_word);
  glecma_store(agent, child, &child->parent, from_word);
  GLECMA_Value key = GLECMA_UNDEFINED;
  if (label->made_by == GLECMA_MADE_ADD || label->made_by == GLECMA_MADE_RECONFIGURE ||
      label->made_by == GLECMA_MADE_WATCH) {
    key = glecma_hv(agent, label->key);
    glecma_store(agent, child, &child->key, key);
  }
  glecma_store(agent, child, &child->proto,
      label->made_by == GLECMA_MADE_PROTO ? glecma_hv(agent, label->proto) : parent->proto);
  child->type = parent->type;
  child->count = appends ? n + 1u : n;
  child->made_by = (uint32_t)label->made_by;
  child->info = label->info;
  uint32_t flags = parent->flags;
  if (label->made_by == GLECMA_MADE_EXTENSIONS) {
    flags &= ~GLECMA_SHAPE_EXTENSIBLE;
  }
  if (shares) {
    glecma_store(agent, child, &child->table, parent->table);
  } else if (append_in_place) {
    GLECMA_PropertyTable * t = glecma_cell_of(parent->table);
    ptable_append(agent, t, key, label->info);
    glecma_store(agent, child, &child->table, parent->table);
    flags |= entry_flags(t, n + 1u);
  } else {
    GLECMA_Value tword = glecma_hv(agent, table);
    GLECMA_PropertyTable * t = glecma_cell_of(tword);
    int64_t changed = -1;
    if (label->made_by == GLECMA_MADE_RECONFIGURE || label->made_by == GLECMA_MADE_WATCH) {
      changed = glecma_shape_find(agent, from_word, key);
    }
    for (uint32_t i = 0; i < n; i++) {
      uint32_t info = glecma_shape_info_at(from_word, i);
      if ((int64_t)i == changed) {
        info = label->made_by == GLECMA_MADE_RECONFIGURE
                   ? label->info
                   : (info & ~GLECMA_INFO_WATCH_MASK) | (label->info << GLECMA_INFO_WATCH_SHIFT);
      } else if (label->made_by == GLECMA_MADE_INTEGRITY) {
        info = integrity_info(info, label->info);
      }
      ptable_append(agent, t, glecma_shape_key_at(from_word, i), info);
    }
    if (appends) {
      ptable_append(agent, t, key, label->info);
    }
    if (t->buckets != 0) {
      ptable_rebuild(agent, t);
    }
    glecma_store(agent, child, &child->table, tword);
    flags = (flags & ~(GLECMA_SHAPE_WATCH_MASK | GLECMA_SHAPE_LAZY)) | entry_flags(t, child->count);
  }
  child->flags = flags;

  // Link: the parent's table, built again with its live children when it was
  // full, then the child in the next slot.
  if (grown != GLECMA_NO_HANDLE) {
    GLECMA_Value gword = glecma_hv(agent, grown);
    glecma_weak_list_copy(agent, parent->transitions, gword);
    glecma_store(agent, parent, &parent->transitions, gword);
  }
  glecma_weak_list_append(agent, parent->transitions, child_word);
  (void)glecma_scope_close(agent);
  (void)glecma_handle_set(agent, result, child_word);
  *out_child = result;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_shape_new_dictionary(GLECMA_Agent * agent, GLECMA_Handle like, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  GLECMA_Shape * s = NULL;
  GLECMA_Result r = shape_alloc(agent, out, &s, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_Shape * from = glecma_cell_of(glecma_hv(agent, like));
  glecma_store(agent, s, &s->proto, from->proto);
  s->type = from->type;
  s->flags = (from->flags | GLECMA_SHAPE_DICTIONARY);
  s->made_by = GLECMA_MADE_DICTIONARY;
  agent->shapes_made--; // counted apart, as a dictionary
  agent->dictionaries_made++;
  return GLECMA_OK;
}

GLECMA_Result glecma_shape_initial(GLECMA_Agent * agent, GLECMA_Handle proto, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_proto_info_ensure(agent, proto, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_Object * p = glecma_cell_of(glecma_hv(agent, proto));
  const GLECMA_ProtoInfo * info = glecma_cell_of(p->info);
  if (glecma_value_is_object(info->initial)) {
    return glecma_handle_new(agent, info->initial, out, failure);
  }
  GLECMA_Handle root;
  r = glecma_shape_root(agent, GLECMA_OBJECT_TYPE_ORDINARY, &root, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle h;
  GLECMA_Shape * s = NULL;
  r = shape_alloc(agent, &h, &s, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  // Found again after the GC points. The root's handle stays under the
  // result's: the caller's scope keeps both, the result on top.
  GLECMA_Value proto_word = glecma_hv(agent, proto);
  glecma_store(agent, s, &s->parent, glecma_hv(agent, root));
  glecma_store(agent, s, &s->proto, proto_word);
  s->type = GLECMA_OBJECT_TYPE_ORDINARY;
  s->flags = GLECMA_SHAPE_EXTENSIBLE;
  s->made_by = GLECMA_MADE_PROTO;
  p = glecma_cell_of(proto_word);
  GLECMA_ProtoInfo * pi = glecma_cell_of(p->info);
  glecma_store(agent, pi, &pi->initial, glecma_hv(agent, h));
  *out = h;
  return glecma_object_ok(failure);
}

void glecma_shape_transition_stats(const GLECMA_Agent * agent, GLECMA_Value shape, uint32_t * out_live,
    uint32_t * out_capacity) {
  const GLECMA_Shape * s = glecma_cell_of(shape);
  *out_live = glecma_weak_list_live(agent, s->transitions);
  *out_capacity =
      glecma_value_is_object(s->transitions) ? ((const GLECMA_WeakList *)glecma_cell_of(s->transitions))->capacity : 0;
}

uint32_t glecma_shape_transition_count_by_read(const GLECMA_Agent * agent, GLECMA_Value shape) {
  const GLECMA_Shape * s = glecma_cell_of(shape);
  if (!glecma_value_is_object(s->transitions)) {
    return 0;
  }
  const GLECMA_WeakList * l = glecma_cell_of(s->transitions);
  uint32_t live = 0;
  for (uint32_t i = 0; i < l->used; i++) {
    live += glecma_weak_list_read(agent, s->transitions, i) != 0;
  }
  return live;
}

uint64_t glecma_agent_shapes_made(const GLECMA_Agent * agent) {
  return agent->shapes_made;
}

uint64_t glecma_agent_dictionaries_made(const GLECMA_Agent * agent) {
  return agent->dictionaries_made;
}
