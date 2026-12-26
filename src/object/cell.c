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
 * Validity cells, the invalidation report, cells.def, and the prototype
 * chain's cells.
 *
 * A cell is a small heap object with a valid bit. It is never made valid
 * again: a holder that wants the fact again takes a new cell.
 *
 * **The prototype-chain cell** of an object O stands for "nothing on the
 * chain from O upward has changed in a way a lookup through it could see".
 * O keeps it in its prototype info. When it is made, it is registered with
 * every object above O, in that object's dependents: a weak list, so a cell
 * nobody holds is collected and its slot cleared. A change to an object
 * (glecma_chain_changed) invalidates its own cell and every cell registered
 * with it, so exactly the cells at and below the change are invalidated, and
 * reported, once each. Registrations need no undoing: an invalid cell in a
 * list is passed over, and the list is emptied (cleared through the heap's
 * range-clear entry before its count falls) when it is acted on.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "object/elements.h"
#include "object/object_internal.h"

#include <ghoti.io/cutil/atomic.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/store.h>

#include <stddef.h>
#include <string.h>

/* ---- cells.def --------------------------------------------------------------------- */

static const char * const cell_names[GLECMA_CELL_COUNT] = {
#define GLECMA_CELL(id, name, fact) [GLECMA_CELL_##id] = name,
#define GLECMA_CELL_STORE(cell, id, name, test)
#include "object/cells.def"
#undef GLECMA_CELL
#undef GLECMA_CELL_STORE
};

typedef struct {
  GLECMA_CellKind cell;
  const char * name;
  const char * test;
} StoreRow;

static const StoreRow store_rows[GLECMA_CELL_STORE_COUNT] = {
#define GLECMA_CELL(id, name, fact)
#define GLECMA_CELL_STORE(cell, id, name, test) [GLECMA_CELL_STORE_##cell##_##id] = {GLECMA_CELL_##cell, name, test},
#include "object/cells.def"
#undef GLECMA_CELL
#undef GLECMA_CELL_STORE
};

// Process-wide: how many valid cells each store has invalidated.
static GCU_Atomic_Size store_counts[GLECMA_CELL_STORE_COUNT];

const char * glecma_cell_name(GLECMA_CellKind kind) {
  return (unsigned)kind < GLECMA_CELL_COUNT ? cell_names[kind] : NULL;
}

const char * glecma_cell_store_name(GLECMA_CellStore store) {
  return (unsigned)store < GLECMA_CELL_STORE_COUNT ? store_rows[store].name : NULL;
}

GLECMA_CellKind glecma_cell_store_cell(GLECMA_CellStore store) {
  return (unsigned)store < GLECMA_CELL_STORE_COUNT ? store_rows[store].cell : GLECMA_CELL_COUNT;
}

const char * glecma_cell_store_test(GLECMA_CellStore store) {
  return (unsigned)store < GLECMA_CELL_STORE_COUNT ? store_rows[store].test : NULL;
}

uint64_t glecma_cell_store_count(GLECMA_CellStore store) {
  return (unsigned)store < GLECMA_CELL_STORE_COUNT ? (uint64_t)gcu_atomic_size_load(&store_counts[store]) : 0;
}

/* ---- Heap types ------------------------------------------------------------------- */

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

static void info_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_ProtoInfo * pi = payload;
  grheap_trace_word(tracer, &pi->cell);
  grheap_trace_word(tracer, &pi->dependents);
  grheap_trace_word(tracer, &pi->initial);
  grheap_trace_word(tracer, &pi->indexed);
  grheap_trace_word(tracer, &pi->privates);
  grheap_trace_word(tracer, &pi->globals);
}

static const GRHEAP_Type proto_info_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript prototype info",
    sizeof(GLECMA_ProtoInfo), info_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

// A cell is plain data: its state and its kind.
static const GRHEAP_Type validity_cell_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript validity cell",
    sizeof(GLECMA_ValidityCell), NULL, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_proto_info_type(void) {
  return &proto_info_type;
}

const GRHEAP_Type * glecma_validity_cell_type(void) {
  return &validity_cell_type;
}

/* ---- The hooks --------------------------------------------------------------------- */

GLECMA_Result glecma_agent_set_internal_hooks(GLECMA_Agent * agent, const GLECMA_InternalHooks * hooks) {
  if (agent == NULL || hooks == NULL ||
      hooks->size < offsetof(GLECMA_InternalHooks, invalidated_user) + sizeof(void *)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_InternalHooks copy = {0};
  size_t n = hooks->size < sizeof(copy) ? hooks->size : sizeof(copy);
  memcpy(&copy, hooks, n);
  copy.size = (uint32_t)sizeof(copy);
  agent->hooks = copy;
  return GLECMA_OK;
}

/* ---- Cells ------------------------------------------------------------------------- */

static GLECMA_ValidityCell * cell_cell(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return glecma_type_of(agent, cell) == &validity_cell_type ? cell : NULL;
}

bool glecma_cell_value_valid(const GLECMA_Agent * agent, GLECMA_Value cell) {
  const GLECMA_ValidityCell * c = cell_cell(agent, cell);
  return c != NULL && (c->state & 1u) != 0;
}

GLECMA_CellKind glecma_cell_value_kind(const GLECMA_Agent * agent, GLECMA_Value cell) {
  const GLECMA_ValidityCell * c = cell_cell(agent, cell);
  return c == NULL ? GLECMA_CELL_COUNT : (GLECMA_CellKind)c->kind;
}

// Invalidates a valid cell and reports it; an invalid one is passed over, so
// a cell is reported once. Plain C: no GC point, no script.
static void invalidate(GLECMA_Agent * agent, GLECMA_Value word, GLECMA_CellStore store) {
  GLECMA_ValidityCell * c = glecma_cell_of(word);
  if ((c->state & 1u) == 0) {
    return;
  }
  c->state &= ~1u;
  gcu_atomic_size_fetch_add(&store_counts[store], 1u);
  if (agent->hooks.invalidated != NULL) {
    agent->hooks.invalidated(agent->hooks.invalidated_user, agent, word);
  }
}

// Invalidates every cell a weak list of registrations holds, and spends
// them: the slots are cleared through the heap before the count falls.
static void invalidate_list(GLECMA_Agent * agent, GLECMA_Value list_word, GLECMA_CellStore store) {
  if (!glecma_value_is_object(list_word)) {
    return;
  }
  GLECMA_WeakList * list = glecma_cell_of(list_word);
  for (uint32_t i = 0; i < list->used; i++) {
    GLECMA_Value c = glecma_weak_list_read(agent, list_word, i);
    if (c != 0) {
      invalidate(agent, c, store);
    }
  }
  (void)grheap_clear_range(agent->heap, list, &list->slots[0], (size_t)list->used * sizeof(uint64_t));
  list->used = 0;
  list->live = 0;
}

void glecma_cell_invalidate(GLECMA_Agent * agent, GLECMA_Value cell, GLECMA_CellStore store) {
  if (cell_cell(agent, cell) != NULL) {
    invalidate(agent, cell, store);
  }
}

GLECMA_Result glecma_cell_new(GLECMA_Agent * agent, GLECMA_CellKind kind, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  void * raw = NULL;
  GLECMA_Result r = glecma_alloc(agent, &validity_cell_type, sizeof(GLECMA_ValidityCell), &raw, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_ValidityCell * c = raw;
  c->state = 1u;
  c->kind = (uint32_t)kind;
  return glecma_handle_new(agent, glecma_value_from_cell(GLECMA_TAG_OBJECT, c), out, failure);
}

void glecma_chain_changed(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_CellStore store) {
  GLECMA_Object * o = glecma_cell_of(object);
  if (!glecma_value_is_object(o->info)) {
    return;
  }
  GLECMA_ProtoInfo * pi = glecma_cell_of(o->info);
  if (glecma_value_is_object(pi->cell)) {
    invalidate(agent, pi->cell, store);
    glecma_store(agent, pi, &pi->cell, GLECMA_UNDEFINED);
  }
  invalidate_list(agent, pi->dependents, store);
}

void glecma_indexed_added(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_CellStore store) {
  GLECMA_Object * o = glecma_cell_of(object);
  if (glecma_value_is_object(o->info)) {
    invalidate_list(agent, ((GLECMA_ProtoInfo *)glecma_cell_of(o->info))->indexed, store);
  }
}

GLECMA_Result glecma_proto_info_ensure(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Failure * failure) {
  const GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, object));
  if (glecma_value_is_object(o->info)) {
    return GLECMA_OK;
  }
  void * cell = NULL;
  GLECMA_Result r = glecma_alloc(agent, &proto_info_type, sizeof(GLECMA_ProtoInfo), &cell, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_ProtoInfo * pi = cell;
  glecma_store(agent, pi, &pi->cell, GLECMA_UNDEFINED);
  glecma_store(agent, pi, &pi->dependents, GLECMA_UNDEFINED);
  glecma_store(agent, pi, &pi->initial, GLECMA_UNDEFINED);
  glecma_store(agent, pi, &pi->indexed, GLECMA_UNDEFINED);
  glecma_store(agent, pi, &pi->privates, GLECMA_UNDEFINED);
  glecma_store(agent, pi, &pi->globals, GLECMA_UNDEFINED);
  GLECMA_Object * found = glecma_cell_of(glecma_hv(agent, object)); // after the GC point
  glecma_store(agent, found, &found->info, glecma_value_from_cell(GLECMA_TAG_OBJECT, pi));
  return GLECMA_OK;
}

// The object `depth` steps up the chain from the one in `object`, or null.
static GLECMA_Value ancestor(const GLECMA_Agent * agent, GLECMA_Handle object, uint32_t depth) {
  GLECMA_Value o = glecma_hv(agent, object);
  for (uint32_t i = 0; i < depth && glecma_value_is_object(o); i++) {
    o = glecma_shape_of_object(o)->proto;
  }
  return o;
}

// The registration list of a prototype info: its dependents (chain cells of
// objects below it) or its indexed list (no-indexed-property cells).
static GLECMA_Value * list_of(GLECMA_ProtoInfo * pi, bool indexed) {
  return indexed ? &pi->indexed : &pi->dependents;
}

// Registers the cell in `cell` with the object in `holder`: appended to one
// of its lists, which is built again with its live cells when full.
static GLECMA_Result register_with(GLECMA_Agent * agent, GLECMA_Handle holder, GLECMA_Handle cell, bool indexed,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_proto_info_ensure(agent, holder, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, holder));
  GLECMA_Value word = *list_of(glecma_cell_of(o->info), indexed);
  const GLECMA_WeakList * list = glecma_value_is_object(word) ? glecma_cell_of(word) : NULL;
  if (list == NULL || list->used == list->capacity) {
    uint32_t live = glecma_weak_list_live(agent, word);
    uint32_t capacity = live < 2u ? 4u : live * 2u;
    GLECMA_Handle grown;
    r = glecma_weak_list_new(agent, glecma_cell_dependents_type(), capacity, &grown, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    o = glecma_cell_of(glecma_hv(agent, holder));
    GLECMA_ProtoInfo * found = glecma_cell_of(o->info);
    GLECMA_Value gword = glecma_hv(agent, grown);
    glecma_weak_list_copy(agent, *list_of(found, indexed), gword);
    glecma_store(agent, found, list_of(found, indexed), gword);
  }
  o = glecma_cell_of(glecma_hv(agent, holder));
  glecma_weak_list_append(agent, *list_of(glecma_cell_of(o->info), indexed), glecma_hv(agent, cell));
  return GLECMA_OK;
}

// Whether a lookup through the chain from the object may be cached: no
// dictionary-form object and no watched shape on it.
static bool chain_cacheable(const GLECMA_Agent * agent, GLECMA_Handle object) {
  for (GLECMA_Value o = glecma_hv(agent, object); glecma_value_is_object(o);) {
    const GLECMA_Shape * s = glecma_shape_of_object(o);
    if ((s->flags & (GLECMA_SHAPE_DICTIONARY | GLECMA_SHAPE_WATCH_MASK)) != 0) {
      return false;
    }
    o = s->proto;
  }
  return true;
}

GLECMA_Result glecma_object_chain_cell(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle * out_cell,
    GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_cell == NULL || !glecma_value_is_ordinary_object(agent, glecma_hv(agent, object))) {
    return glecma_object_invalid(failure, "A NULL agent or output, or a handle that is not an ordinary object");
  }
  *out_cell = GLECMA_NO_HANDLE;
  if (!chain_cacheable(agent, object)) {
    return glecma_object_ok(failure);
  }
  const GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, object));
  if (glecma_value_is_object(o->info)) {
    const GLECMA_ProtoInfo * pi = glecma_cell_of(o->info);
    if (glecma_cell_value_valid(agent, pi->cell)) {
      return glecma_handle_new(agent, pi->cell, out_cell, failure);
    }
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
  GLECMA_Handle cell = GLECMA_NO_HANDLE;
  r = glecma_proto_info_ensure(agent, object, failure);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &cell, failure);
  }
  if (r == GLECMA_OK) {
    void * raw = NULL;
    r = glecma_alloc(agent, &validity_cell_type, sizeof(GLECMA_ValidityCell), &raw, failure);
    if (r == GLECMA_OK) {
      GLECMA_ValidityCell * c = raw;
      c->state = 1u;
      c->kind = GLECMA_CELL_PROTOTYPE_CHAIN;
      (void)glecma_handle_set(agent, cell, glecma_value_from_cell(GLECMA_TAG_OBJECT, c));
    }
  }
  // Registered with every object above this one. A refusal part way leaves
  // the cell registered with some: harmless, since nothing holds it.
  GLECMA_Handle above = GLECMA_NO_HANDLE;
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &above, failure);
  }
  for (uint32_t depth = 1; r == GLECMA_OK; depth++) {
    GLECMA_Value a = ancestor(agent, object, depth);
    if (!glecma_value_is_object(a)) {
      break;
    }
    (void)glecma_handle_set(agent, above, a);
    r = register_with(agent, above, cell, false, failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Value cword = glecma_hv(agent, cell);
  GLECMA_Object * found = glecma_cell_of(glecma_hv(agent, object));
  GLECMA_ProtoInfo * pi = glecma_cell_of(found->info);
  glecma_store(agent, pi, &pi->cell, cword);
  (void)glecma_scope_close(agent);
  (void)glecma_handle_set(agent, result, cword);
  *out_cell = result;
  return glecma_object_ok(failure);
}

/* ---- The no-indexed-property cell -------------------------------------------------- */

GLECMA_Result glecma_object_no_indexed_cell(GLECMA_Agent * agent, const GLECMA_Handle * objects, uint32_t n,
    GLECMA_Handle * out_cell, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || objects == NULL || n == 0 || out_cell == NULL) {
    return glecma_object_invalid(failure, "A NULL agent, list or output, or no object");
  }
  for (uint32_t i = 0; i < n; i++) {
    if (!glecma_value_is_ordinary_object(agent, glecma_hv(agent, objects[i]))) {
      return glecma_object_invalid(failure, "A handle that is not an ordinary object");
    }
  }
  *out_cell = GLECMA_NO_HANDLE;
  for (uint32_t i = 0; i < n; i++) {
    if (glecma_elements_count(glecma_hv(agent, objects[i])) != 0) {
      return glecma_object_ok(failure);
    }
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
  GLECMA_Handle cell;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &cell, failure);
  if (r == GLECMA_OK) {
    void * raw = NULL;
    r = glecma_alloc(agent, &validity_cell_type, sizeof(GLECMA_ValidityCell), &raw, failure);
    if (r == GLECMA_OK) {
      GLECMA_ValidityCell * c = raw;
      c->state = 1u;
      c->kind = GLECMA_CELL_NO_INDEXED_PROTOTYPE;
      (void)glecma_handle_set(agent, cell, glecma_value_from_cell(GLECMA_TAG_OBJECT, c));
    }
  }
  // Registered with every object it names. A refusal part way leaves it
  // registered with some: harmless, since nothing holds it.
  for (uint32_t i = 0; r == GLECMA_OK && i < n; i++) {
    r = register_with(agent, objects[i], cell, true, failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Value cword = glecma_hv(agent, cell);
  (void)glecma_scope_close(agent);
  (void)glecma_handle_set(agent, result, cword);
  *out_cell = result;
  return glecma_object_ok(failure);
}

/* ---- Cells of named properties: a global binding, a realm's own objects ---------------- */

bool glecma_object_has_global_cells(GLECMA_Value object) {
  const GLECMA_Object * o = glecma_cell_of(object);
  return glecma_value_is_object(o->info) &&
         glecma_value_is_object(((const GLECMA_ProtoInfo *)glecma_cell_of(o->info))->globals);
}

/* The kinds of cell that name properties of a realm's own objects, and the rows of their stores: a change of a named
 * property (deleted, set, defined), and of the prototype of an object the cell names, or the count for a kind whose fact
 * says nothing of a prototype. */
typedef struct {
  GLECMA_CellKind kind;
  GLECMA_CellStore deleted, set, defined, prototype;
} NamedKind;

static const NamedKind named_kinds[] = {
  {GLECMA_CELL_ITERATOR_PROTOTYPE_INITIAL, GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_SET, GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED},
  {GLECMA_CELL_PROMISE_PROTOTYPE_INITIAL, GLECMA_CELL_STORE_PROMISE_PROTOTYPE_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_PROMISE_PROTOTYPE_INITIAL_PROPERTY_SET, GLECMA_CELL_STORE_PROMISE_PROTOTYPE_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_PROMISE_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED},
  {GLECMA_CELL_PROMISE_SPECIES, GLECMA_CELL_STORE_PROMISE_SPECIES_PROPERTY_DELETED,
    GLECMA_CELL_STORE_PROMISE_SPECIES_PROPERTY_SET, GLECMA_CELL_STORE_PROMISE_SPECIES_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_COUNT},
  {GLECMA_CELL_STRING_PROTOTYPE_INITIAL, GLECMA_CELL_STORE_STRING_PROTOTYPE_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_STRING_PROTOTYPE_INITIAL_PROPERTY_DEFINED, GLECMA_CELL_STORE_STRING_PROTOTYPE_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_STRING_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED},
  {GLECMA_CELL_STRING_ITERATOR_INITIAL, GLECMA_CELL_STORE_STRING_ITERATOR_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_STRING_ITERATOR_INITIAL_PROPERTY_SET, GLECMA_CELL_STORE_STRING_ITERATOR_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_COUNT},
  {GLECMA_CELL_ARRAY_PROTOTYPE_INITIAL, GLECMA_CELL_STORE_ARRAY_PROTOTYPE_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_ARRAY_PROTOTYPE_INITIAL_PROPERTY_DEFINED, GLECMA_CELL_STORE_ARRAY_PROTOTYPE_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_ARRAY_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED},
  {GLECMA_CELL_ARRAY_SPECIES, GLECMA_CELL_STORE_ARRAY_SPECIES_PROPERTY_DELETED,
    GLECMA_CELL_STORE_ARRAY_SPECIES_PROPERTY_DEFINED, GLECMA_CELL_STORE_ARRAY_SPECIES_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_COUNT},
  {GLECMA_CELL_ARRAY_ITERATOR_INITIAL, GLECMA_CELL_STORE_ARRAY_ITERATOR_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_ARRAY_ITERATOR_INITIAL_PROPERTY_SET, GLECMA_CELL_STORE_ARRAY_ITERATOR_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_COUNT},
  {GLECMA_CELL_TYPEDARRAY_PROTOTYPE_INITIAL, GLECMA_CELL_STORE_TYPEDARRAY_PROTOTYPE_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_TYPEDARRAY_PROTOTYPE_INITIAL_PROPERTY_SET, GLECMA_CELL_STORE_TYPEDARRAY_PROTOTYPE_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_TYPEDARRAY_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED},
  {GLECMA_CELL_TYPEDARRAY_SPECIES, GLECMA_CELL_STORE_TYPEDARRAY_SPECIES_PROPERTY_DELETED,
    GLECMA_CELL_STORE_TYPEDARRAY_SPECIES_PROPERTY_SET, GLECMA_CELL_STORE_TYPEDARRAY_SPECIES_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_TYPEDARRAY_SPECIES_PROTOTYPE_CHANGED},
  {GLECMA_CELL_TYPEDARRAY_ITERATOR_INITIAL, GLECMA_CELL_STORE_TYPEDARRAY_ITERATOR_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_TYPEDARRAY_ITERATOR_INITIAL_PROPERTY_SET, GLECMA_CELL_STORE_TYPEDARRAY_ITERATOR_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_COUNT},
  {GLECMA_CELL_MAP_ITERATOR_INITIAL, GLECMA_CELL_STORE_MAP_ITERATOR_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_MAP_ITERATOR_INITIAL_PROPERTY_SET, GLECMA_CELL_STORE_MAP_ITERATOR_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_COUNT},
  {GLECMA_CELL_SET_ITERATOR_INITIAL, GLECMA_CELL_STORE_SET_ITERATOR_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_SET_ITERATOR_INITIAL_PROPERTY_SET, GLECMA_CELL_STORE_SET_ITERATOR_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_COUNT},
  {GLECMA_CELL_REGEXP_PROTOTYPE_INITIAL, GLECMA_CELL_STORE_REGEXP_PROTOTYPE_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_REGEXP_PROTOTYPE_INITIAL_PROPERTY_SET, GLECMA_CELL_STORE_REGEXP_PROTOTYPE_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_COUNT},
  {GLECMA_CELL_REGEXP_SPECIES, GLECMA_CELL_STORE_REGEXP_SPECIES_PROPERTY_DELETED,
    GLECMA_CELL_STORE_REGEXP_SPECIES_PROPERTY_SET, GLECMA_CELL_STORE_REGEXP_SPECIES_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_COUNT},
  {GLECMA_CELL_REGEXP_STRING_ITERATOR_INITIAL, GLECMA_CELL_STORE_REGEXP_STRING_ITERATOR_INITIAL_PROPERTY_DELETED,
    GLECMA_CELL_STORE_REGEXP_STRING_ITERATOR_INITIAL_PROPERTY_SET, GLECMA_CELL_STORE_REGEXP_STRING_ITERATOR_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_COUNT},
};

static const NamedKind * named_kind(const GLECMA_ValidityCell * cell) {
  for (size_t i = 0; i < sizeof(named_kinds) / sizeof(named_kinds[0]); i++) {
    if (cell->kind == (uint32_t)named_kinds[i].kind) {
      return &named_kinds[i];
    }
  }
  return NULL;
}

/* The store row of the cell's own kind that a change of a named property, given as the global binding's row, is. */
static GLECMA_CellStore store_of_kind(const GLECMA_ValidityCell * cell, GLECMA_CellStore store) {
  const NamedKind * k = named_kind(cell);
  return k == NULL                                              ? store
      : store == GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DELETED ? k->deleted
      : store == GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_SET     ? k->set
                                                                   : k->defined;
}

/* The (key, cell) pairs registered with the object, or NULL. */
static GLECMA_Value * key_cells(GLECMA_Value object, void ** out_holder, uint32_t * out_n) {
  const GLECMA_Object * o = glecma_cell_of(object);
  if (!glecma_value_is_object(o->info)) {
    return NULL;
  }
  const GLECMA_ProtoInfo * pi = glecma_cell_of(o->info);
  if (!glecma_value_is_object(pi->globals)) {
    return NULL;
  }
  *out_holder = glecma_cell_of(pi->globals);
  return glecma_slots_value_words(pi->globals, out_n);
}

void glecma_global_key_changed(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key, GLECMA_CellStore store) {
  uint32_t n = 0;
  void * holder = NULL;
  GLECMA_Value * words = key_cells(object, &holder, &n);
  for (uint32_t i = 0; words != NULL && i + 1u < n && words[i] != GLECMA_UNDEFINED; i += 2u) {
    if (words[i] == key) {
      GLECMA_Value cell = words[i + 1u];
      const GLECMA_ValidityCell * c = cell_cell(agent, cell);
      if (c != NULL) {
        invalidate(agent, cell, store_of_kind(c, store));
      }
      // Unregistered: the pair is given back to the next request, and the
      // slot-array words are written through the store entry.
      glecma_store(agent, holder, &words[i + 1u], GLECMA_UNDEFINED);
    }
  }
}

void glecma_named_prototype_changed(GLECMA_Agent * agent, GLECMA_Value object) {
  uint32_t n = 0;
  void * holder = NULL;
  GLECMA_Value * words = key_cells(object, &holder, &n);
  for (uint32_t i = 0; words != NULL && i + 1u < n && words[i] != GLECMA_UNDEFINED; i += 2u) {
    const GLECMA_ValidityCell * c = cell_cell(agent, words[i + 1u]);
    const NamedKind * k = c == NULL ? NULL : named_kind(c);
    if (k != NULL && k->prototype != GLECMA_CELL_STORE_COUNT) {
      invalidate(agent, words[i + 1u], k->prototype);
      glecma_store(agent, holder, &words[i + 1u], GLECMA_UNDEFINED);
    }
  }
}

/* Registers the cell under the key with the object, whose info exists. A GC point. */
static GLECMA_Result register_key_cell(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle cell,
    GLECMA_Failure * failure) {
  uint32_t len = 0, at = UINT32_MAX;
  void * holder = NULL;
  GLECMA_Value * words = key_cells(glecma_hv(agent, object), &holder, &len);
  for (uint32_t i = 0; words != NULL && i + 1u < len; i += 2u) {
    // A free pair: never used, or whose cell was spent.
    if (words[i] == GLECMA_UNDEFINED || !glecma_cell_value_valid(agent, words[i + 1u])) {
      at = i;
      break;
    }
  }
  if (at == UINT32_MAX) {
    uint32_t grown = len == 0 ? 8u : len * 2u;
    GLECMA_Handle array = GLECMA_NO_HANDLE;
    GLECMA_Result r;
    if (len == 0) {
      r = glecma_slots_new(agent, grown, &array, failure);
    } else {
      GLECMA_Handle old;
      const GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, object));
      r = glecma_handle_new(agent, ((const GLECMA_ProtoInfo *)glecma_cell_of(o->info))->globals, &old, failure);
      if (r == GLECMA_OK) {
        r = glecma_slots_resize(agent, old, grown, &array, failure);
      }
    }
    if (r != GLECMA_OK) {
      return r;
    }
    const GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, object));
    GLECMA_ProtoInfo * pi = glecma_cell_of(o->info);
    glecma_store(agent, pi, &pi->globals, glecma_hv(agent, array));
    at = len;
    words = key_cells(glecma_hv(agent, object), &holder, &len);
  }
  glecma_store(agent, holder, &words[at], glecma_hv(agent, key));
  glecma_store(agent, holder, &words[at + 1u], glecma_hv(agent, cell));
  return GLECMA_OK;
}

GLECMA_Result glecma_global_property_cell(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle * out_cell, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_proto_info_ensure(agent, object, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  // An existing valid cell for the key is reused (a name has one cell).
  uint32_t n = 0;
  void * holder = NULL;
  const GLECMA_Value * words = key_cells(glecma_hv(agent, object), &holder, &n);
  for (uint32_t i = 0; words != NULL && i + 1u < n && words[i] != GLECMA_UNDEFINED; i += 2u) {
    if (words[i] == glecma_hv(agent, key) && glecma_cell_value_valid(agent, words[i + 1u]) &&
        cell_cell(agent, words[i + 1u])->kind == GLECMA_CELL_GLOBAL_BINDING) {
      return glecma_handle_new(agent, words[i + 1u], out_cell, failure);
    }
  }
  GLECMA_Handle cell;
  r = glecma_cell_new(agent, GLECMA_CELL_GLOBAL_BINDING, &cell, failure);
  if (r == GLECMA_OK) {
    r = register_key_cell(agent, object, key, cell, failure);
  }
  if (r == GLECMA_OK) {
    *out_cell = cell;
  }
  return r;
}

/* ---- The cells of a realm's own objects ------------------------------------------------ */

GLECMA_Result glecma_object_name_cell(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle cell,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_proto_info_ensure(agent, object, failure);
  return r == GLECMA_OK ? register_key_cell(agent, object, key, cell, failure) : r;
}
