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
 * @stability free
 *
 * The layouts src/object/ shares, and the functions its files call in each
 * other. Never installed; the tests reach these through object.h only.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_OBJECT_INTERNAL_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_OBJECT_INTERNAL_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "core/work.h"
#include "object/object.h"

#include <ghoti.io/runtime-core/b/budget.h>

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Entry info: one 32-bit word per property --------------------------------- */

#define GLECMA_INFO_ATTRS 0x7u
#define GLECMA_INFO_KIND_SHIFT 3u
#define GLECMA_INFO_KIND_MASK (0x3u << GLECMA_INFO_KIND_SHIFT)
#define GLECMA_INFO_WATCH_SHIFT 5u
#define GLECMA_INFO_WATCH_MASK (0x3u << GLECMA_INFO_WATCH_SHIFT)
/** A dictionary entry that was deleted (a key word cannot mark it: the word
 *  of the index key 0 is 0). */
#define GLECMA_INFO_DELETED 0x80u
#define GLECMA_INFO_MATERIALIZER_SHIFT 16u

static inline uint32_t glecma_info_make(uint32_t attrs, uint32_t kind, uint32_t watch, uint32_t materializer) {
  return (attrs & GLECMA_INFO_ATTRS) | (kind << GLECMA_INFO_KIND_SHIFT) | (watch << GLECMA_INFO_WATCH_SHIFT) |
         (materializer << GLECMA_INFO_MATERIALIZER_SHIFT);
}
static inline uint32_t glecma_info_attrs(uint32_t info) {
  return info & GLECMA_INFO_ATTRS;
}
static inline uint32_t glecma_info_kind(uint32_t info) {
  return (info & GLECMA_INFO_KIND_MASK) >> GLECMA_INFO_KIND_SHIFT;
}
static inline uint32_t glecma_info_watch(uint32_t info) {
  return (info & GLECMA_INFO_WATCH_MASK) >> GLECMA_INFO_WATCH_SHIFT;
}
static inline uint32_t glecma_info_materializer(uint32_t info) {
  return info >> GLECMA_INFO_MATERIALIZER_SHIFT;
}

/* ---- Shapes ---------------------------------------------------------------------------- */

/** @brief Shape flags. The watch bits sit where every access already reads
 *  (the flags word beside the count), as ::GLECMA_WATCH_WRITE and
 *  ::GLECMA_WATCH_READ shifted by ::GLECMA_SHAPE_WATCH_SHIFT. */
#define GLECMA_SHAPE_EXTENSIBLE 0x1u
#define GLECMA_SHAPE_DICTIONARY 0x2u
#define GLECMA_SHAPE_WATCH_SHIFT 2u
#define GLECMA_SHAPE_WATCH_MASK (0x3u << GLECMA_SHAPE_WATCH_SHIFT)
#define GLECMA_SHAPE_LAZY 0x10u ///< Some property is lazy.

/** @brief How a shape was made: the label of the transition from its parent. */
typedef enum {
  GLECMA_MADE_ROOT = 0,
  GLECMA_MADE_ADD,         ///< `key`, entry `info`: one property more.
  GLECMA_MADE_RECONFIGURE, ///< `key`, entry `info`: attributes or kind changed.
  GLECMA_MADE_PROTO,       ///< `proto`: the prototype changed.
  GLECMA_MADE_EXTENSIONS,  ///< Made not extensible.
  GLECMA_MADE_INTEGRITY,   ///< `info`: sealed or frozen.
  GLECMA_MADE_WATCH,       ///< `key`, `info`: the key's watch bits.
  GLECMA_MADE_DICTIONARY,  ///< A dictionary shape, owned by one object.
} GLECMA_ShapeMade;

/**
 * @brief A shape. Its first ::GLECMA_SHAPE_WORDS words are traced; the rest is
 *   plain data. Property i of a shape that is not a dictionary's is in slot i
 *   and is entry i of the property table, which shapes along one chain share.
 */
typedef struct {
  GLECMA_Value parent;      ///< Strong: the shape this one was made from; undefined for a root and a dictionary shape.
  GLECMA_Value proto;       ///< The prototype: an object, or null.
  GLECMA_Value key;         ///< The transition's key, or undefined.
  GLECMA_Value transitions; ///< The transition table (weak), or undefined.
  GLECMA_Value table;       ///< The property table, or undefined with no property.
  uint32_t type;            ///< The object type's ordinal in the agent.
  uint32_t count;           ///< Properties (not a dictionary's).
  uint32_t flags;
  uint32_t made_by;         ///< ::GLECMA_ShapeMade.
  uint32_t info;            ///< The transition's label (an entry info, a level, watch bits).
  uint32_t reserved;
} GLECMA_Shape;

#define GLECMA_SHAPE_WORDS 5u

/** @brief Where the property table's keys begin. */
#define GLECMA_PTABLE_KEYS 16u

/** @brief A property table: keys (traced, the first `used`), then an info
 *  word per key, then, for a table of ::GLECMA_PTABLE_HASHED entries or more,
 *  twice as many hash buckets (an entry plus one, 0 empty) under the hash
 *  epoch `epoch`. Entries are appended in place only by the shape whose count
 *  is `used`, so entries [0, n) of a table are the properties of every shape
 *  of n properties that names it. */
typedef struct GLECMA_PropertyTable GLECMA_PropertyTable;
#ifndef __cplusplus
struct GLECMA_PropertyTable {
  uint32_t capacity;
  uint32_t used;
  uint32_t epoch;
  uint32_t buckets;
  GLECMA_Value keys[];
};
#endif

#define GLECMA_PTABLE_HASHED 9u

/** @brief A weak list: the transition table and a prototype's cell
 *  dependents. A weak array of the heap from `slots` to the end of the
 *  payload; filled in order, not reused until it is built again. `live`
 *  counts the slots that hold a referent: an append raises it, and the
 *  heap's cleared report lowers it. */
typedef struct GLECMA_WeakList GLECMA_WeakList;
#ifndef __cplusplus
struct GLECMA_WeakList {
  uint32_t capacity;
  uint32_t used;
  uint32_t live;
  uint32_t reserved;
  uint64_t slots[];
};
#endif
#define GLECMA_WEAK_LIST_SLOTS 16u

/* ---- Objects -------------------------------------------------------------------------- */

/** @brief An ordinary object: four traced words, the inline slot counts, then
 *  the inline slots (traced, the first `inline_used`). */
typedef struct GLECMA_Object GLECMA_Object;
#ifndef __cplusplus
struct GLECMA_Object {
  GLECMA_Value shape;
  GLECMA_Value slots;    ///< The named store, the dictionary, or undefined.
  GLECMA_Value elements; ///< The element store, or undefined: the element layer's alone.
  GLECMA_Value info;     ///< The prototype info, or undefined.
  uint32_t inline_capacity;
  uint32_t inline_used;
  GLECMA_Value inline_slots[];
};
#endif
/** @brief The offsets a shape guard and a slot access are made of. */
#define GLECMA_OBJECT_SHAPE 0u
#define GLECMA_OBJECT_SLOTS 8u
#define GLECMA_OBJECT_ELEMENTS 16u
#define GLECMA_OBJECT_HEADER 40u

/** @brief The out-of-line named store: slots past the inline ones (traced, the
 *  first `used`). */
typedef struct GLECMA_NamedStore GLECMA_NamedStore;
#ifndef __cplusplus
struct GLECMA_NamedStore {
  uint32_t capacity;
  uint32_t used;
  GLECMA_Value words[];
};
#endif
#define GLECMA_NAMED_STORE_WORDS 8u

/** @brief A dictionary: an insertion-ordered hash table. Entries are (key,
 *  value) word pairs (traced, the first `used`), then an info word per entry,
 *  then the buckets (an entry plus one; 0 empty) under the hash epoch. A
 *  deleted entry is marked in its info and its words are cleared through the
 *  store entry; deleting the last entry lowers `used` after clearing it. */
typedef struct GLECMA_Dictionary GLECMA_Dictionary;
#ifndef __cplusplus
struct GLECMA_Dictionary {
  uint32_t capacity;
  uint32_t used;
  uint32_t live;
  uint32_t epoch;
  uint32_t buckets;
  uint32_t filled; ///< Buckets in use, stale ones included.
  GLECMA_Value entries[];
};
#endif

typedef struct {
  GLECMA_Value get;
  GLECMA_Value set;
} GLECMA_AccessorPair;

/** @brief What an object keeps beside its properties, made when first
 *  needed: as a prototype, its chain cell, the cells of objects below it
 *  (weakly), the initial shape of an ordinary object made with it as
 *  prototype, and the no-indexed-property cells that name it (weakly); and
 *  its private elements (object/private.h), a slot array or undefined. */
typedef struct {
  GLECMA_Value cell;
  GLECMA_Value dependents;
  GLECMA_Value initial;
  GLECMA_Value indexed;
  GLECMA_Value privates;
  GLECMA_Value globals; ///< A slot array of (key, cell) pairs, undefined-padded: the cells that name this object's properties; strong.
} GLECMA_ProtoInfo;

typedef struct {
  uint32_t state; ///< Bit 0: valid.
  uint32_t kind;  ///< ::GLECMA_CellKind.
} GLECMA_ValidityCell;

/* ---- Between the files ----------------------------------------------------------------- */

static inline void * glecma_cell_of(GLECMA_Value v) {
  return glecma_value_cell(v);
}

/** @brief The value a handle holds (the caller knows it is valid). */
static inline GLECMA_Value glecma_hv(const GLECMA_Agent * agent, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, h, &v);
  return v;
}

#ifndef __cplusplus
static inline GLECMA_Shape * glecma_shape_of_object(GLECMA_Value object) {
  return glecma_cell_of(((GLECMA_Object *)glecma_cell_of(object))->shape);
}
static inline uint32_t * glecma_ptable_info(GLECMA_PropertyTable * t) {
  // The info words follow the keys in the same payload; only ever read as uint32_t.
  return (uint32_t *)(void *)((char *)t + GLECMA_PTABLE_KEYS + (size_t)t->capacity * sizeof(GLECMA_Value));
}
static inline uint32_t * glecma_ptable_bucket(GLECMA_PropertyTable * t) {
  return glecma_ptable_info(t) + t->capacity;
}
static inline uint32_t * glecma_dict_info(GLECMA_Dictionary * d) {
  return (uint32_t *)(void *)((char *)d + offsetof(GLECMA_Dictionary, entries) +
                               2u * (size_t)d->capacity * sizeof(GLECMA_Value));
}
static inline uint32_t * glecma_dict_bucket(GLECMA_Dictionary * d) {
  return glecma_dict_info(d) + d->capacity;
}
#endif

/** @brief Ok and invalid, with the record written. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_ok(GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_object_invalid(GLECMA_Failure * failure, const char * message);

/** @brief Allocates a weak list (transition table or dependents) of
 *  `capacity` slots and holds it in a new handle. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_weak_list_new(GLECMA_Agent * agent, const GRHEAP_Type * type,
    uint32_t capacity, GLECMA_Handle * out, GLECMA_Failure * failure);
/** @brief The live entries of a weak list: its count, which the heap's
 *  cleared report keeps exact after every collection. */
GLECMA_INTERNAL_API uint32_t glecma_weak_list_live(const GLECMA_Agent * agent, GLECMA_Value list);
/** @brief Copies a weak list's live entries, in order, into an empty one
 *  that has room (weak read, then the store entry). Not a GC point. */
GLECMA_INTERNAL_API void glecma_weak_list_copy(GLECMA_Agent * agent, GLECMA_Value from, GLECMA_Value to);
/** @brief Appends to a weak list with room. Not a GC point. */
GLECMA_INTERNAL_API void glecma_weak_list_append(GLECMA_Agent * agent, GLECMA_Value list, GLECMA_Value v);
/** @brief Entry i of a weak list, through the weak-read entry; 0 when cleared. */
GLECMA_INTERNAL_API GLECMA_Value glecma_weak_list_read(const GLECMA_Agent * agent, GLECMA_Value list, uint32_t i);

/* shape.c */
/** @brief The root shape of a type, made on first use. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_shape_root(GLECMA_Agent * agent, uint32_t type, GLECMA_Handle * out,
    GLECMA_Failure * failure);
/** @brief The entry of `key` in a shape that is not a dictionary's, or -1.
 *  Not a GC point (a stale hash index is rebuilt in place). */
GLECMA_INTERNAL_API int64_t glecma_shape_find(const GLECMA_Agent * agent, GLECMA_Value shape, GLECMA_Value key);
/** @brief Entry i's key and info of a shape that is not a dictionary's. */
GLECMA_INTERNAL_API GLECMA_Value glecma_shape_key_at(GLECMA_Value shape, uint32_t i);
GLECMA_INTERNAL_API uint32_t glecma_shape_info_at(GLECMA_Value shape, uint32_t i);

/** @brief The label of a transition. */
typedef struct {
  GLECMA_ShapeMade made_by;
  GLECMA_Handle key;   ///< Add, reconfigure, watch; else ::GLECMA_NO_HANDLE. A handle: the key may move.
  uint32_t info;       ///< Add, reconfigure: the entry's info; watch: the bits; integrity: the level.
  GLECMA_Handle proto; ///< Proto: the prototype (an object or null); else ::GLECMA_NO_HANDLE.
} GLECMA_Transition;

/**
 * @brief The shape a transition from the shape in `from` leads to: the one the
 *   table holds, or a new one. `*out_child` is a new handle; ::GLECMA_NO_HANDLE
 *   when the shape cannot make another transition (its fan-out is at the
 *   threshold): the caller makes the object a dictionary. A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_shape_transition(GLECMA_Agent * agent, GLECMA_Handle from,
    const GLECMA_Transition * label, GLECMA_Handle * out_child, GLECMA_Failure * failure);

/** @brief Allocates a dictionary shape with the type, prototype and flags of
 *  the shape in `like`. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_shape_new_dictionary(GLECMA_Agent * agent, GLECMA_Handle like,
    GLECMA_Handle * out, GLECMA_Failure * failure);

/** @brief The initial shape of an ordinary object made with the prototype in
 *  `proto` (an object): kept in the prototype's info. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_shape_initial(GLECMA_Agent * agent, GLECMA_Handle proto,
    GLECMA_Handle * out, GLECMA_Failure * failure);

/* dict.c */
GLECMA_INTERNAL_API GLECMA_Result glecma_dict_new(GLECMA_Agent * agent, uint32_t capacity, GLECMA_Handle * out,
    GLECMA_Failure * failure);
/** @brief The entry of `key`, or -1. Not a GC point. */
GLECMA_INTERNAL_API int64_t glecma_dict_find(const GLECMA_Agent * agent, GLECMA_Value dict, GLECMA_Value key);
/** @brief Appends an entry to a dictionary that has room. Not a GC point. */
GLECMA_INTERNAL_API void glecma_dict_append(GLECMA_Agent * agent, GLECMA_Value dict, GLECMA_Value key,
    GLECMA_Value value, uint32_t info);
/** @brief Whether a dictionary has room for one more entry, after compacting
 *  in place (which clears the vacated entries first). Not a GC point. */
GLECMA_INTERNAL_API bool glecma_dict_make_room(GLECMA_Agent * agent, GLECMA_Value dict);
/** @brief Deletes entry i. Not a GC point. */
GLECMA_INTERNAL_API void glecma_dict_delete(GLECMA_Agent * agent, GLECMA_Value dict, uint32_t i);
/** @brief A new dictionary of twice the capacity holding the live entries in
 *  order. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_dict_grow(GLECMA_Agent * agent, GLECMA_Handle dict, GLECMA_Handle * out,
    GLECMA_Failure * failure);

/* cell.c */
/** @brief An object changed in a way a lookup through it could see: its own
 *  chain cell, and every cell registered with it, are invalidated and
 *  reported, each once. Not a GC point. */
GLECMA_INTERNAL_API void glecma_chain_changed(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_CellStore store);
/** @brief An element was added to the object: every no-indexed-property
 *  cell that names it is invalidated and reported, each once. Not a GC
 *  point. */
GLECMA_INTERNAL_API void glecma_indexed_added(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_CellStore store);
/** @brief The prototype info of an object, made when it has none. A GC
 *  point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_proto_info_ensure(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Failure * failure);

/* object.c: the object layout every brand shares */
struct GRHEAP_Tracer;
/** @brief Traces the words every object of this engine has: the header and
 *  the inline slots in use. A brand's trace calls it, then traces its tail. */
GLECMA_INTERNAL_API void glecma_object_trace_common(GRHEAP_Tracer * tracer, GLECMA_Object * o);
/** @brief Makes an object of a brand: the ordinary layout of heap type
 *  `heap_type`, then `tail_bytes` (zeroed) after its inline slots. As
 *  ::glecma_object_new otherwise. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_alloc(GLECMA_Agent * agent, uint32_t type,
    const GRHEAP_Type * heap_type, size_t tail_bytes, GLECMA_Handle proto, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure);
/** @brief Whether a value is a property key: an index, a symbol or an atom
 *  of this agent. */
GLECMA_INTERNAL_API bool glecma_object_is_key(const GLECMA_Agent * agent, GLECMA_Value k);
/** @brief Whether a heap type is one of this engine's object brands. */
GLECMA_INTERNAL_API bool glecma_heap_type_is_object(const GRHEAP_Type * type);
#ifndef __cplusplus
/** @brief A brand's tail: the bytes after the inline slots. */
static inline void * glecma_object_tail(GLECMA_Object * o) {
  return &o->inline_slots[o->inline_capacity];
}
#endif

/* shape.c: the type table */
struct GRCORE_HostType;
/** @brief Registers or finds a type with its table and, for a host-defined
 *  one, its descriptor: the one registration path. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_type_register_entry(GLECMA_Agent * agent,
    const GLECMA_ObjectTypeIdentity * identity, const struct GLECMA_ObjectMethods * methods,
    const struct GRCORE_HostType * host, uint32_t * out_type, GLECMA_Failure * failure);
/** @brief A registered type past the ordinary one; NULL for the ordinary type
 *  or an ordinal not registered. */
GLECMA_INTERNAL_API const GLECMA_ObjectTypeEntry * glecma_object_type_entry(const GLECMA_Agent * agent,
    uint32_t type);

/* cell.c: cells of other kinds */
/** @brief A new valid cell of `kind`, in a new handle of the top scope. A GC
 *  point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_cell_new(GLECMA_Agent * agent, GLECMA_CellKind kind, GLECMA_Handle * out,
    GLECMA_Failure * failure);
/** @brief The cell of the own property `key` of the global object in
 *  `object`, made and registered when the object has none for it: a new valid
 *  cell of kind GLOBAL_BINDING in a new handle of the top scope. A GC point.
 *  A later define, delete or write of the property by any route invalidates
 *  it (object.c calls ::glecma_global_key_changed at each). */
GLECMA_INTERNAL_API GLECMA_Result glecma_global_property_cell(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Handle * out_cell, GLECMA_Failure * failure);
/** @brief Reports a change of the own property `key` of `object` to the
 *  cells that name it (a global binding's, a realm's own objects'): each is
 *  invalidated, counted against `store` (or the row of the cell's own kind
 *  for the same store), and unregistered. Plain C, no GC point; cheap when the object has
 *  none (one test of its info word). */
GLECMA_INTERNAL_API void glecma_global_key_changed(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_CellStore store);
/** @brief Reports a change of the object's prototype to the cells of a realm's own
 *  objects that name it (cells.def says which). Plain C, no GC point. */
GLECMA_INTERNAL_API void glecma_named_prototype_changed(GLECMA_Agent * agent, GLECMA_Value object);
/** @brief Whether the object has cells of named properties registered. */
GLECMA_INTERNAL_API bool glecma_object_has_global_cells(GLECMA_Value object);
/** @brief Invalidates a valid cell, counts it against `store` and reports
 *  it; an invalid one is passed over. Plain C: no GC point. */
GLECMA_INTERNAL_API void glecma_cell_invalidate(GLECMA_Agent * agent, GLECMA_Value cell, GLECMA_CellStore store);

/* function.c: the engine's own brands */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_native_function_heap_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_error_heap_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_arguments_heap_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_script_function_heap_type(void);

/* lazy.c */
/* A sloppy plain function's own `caller` and `arguments` (materializers.def); the argument is the function. */
GLECMA_INTERNAL_API GLECMA_Result glecma_materialize_function_caller(GLECMA_Agent * agent, GLECMA_Value argument,
    GLECMA_Handle out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_materialize_function_arguments(GLECMA_Agent * agent, GLECMA_Value argument,
    GLECMA_Handle out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_materialize_test_digits(GLECMA_Agent * agent, GLECMA_Value argument,
    GLECMA_Handle out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_materialize_test_large(GLECMA_Agent * agent, GLECMA_Value argument,
    GLECMA_Handle out, GLECMA_Failure * failure);

/* ---- Watches (watch.c) ---------------------------------------------------------------- */

/** @brief The watch bits of an ordinary object's word: its shape's and its
 *  elements'. */
GLECMA_INTERNAL_API uint32_t glecma_object_value_watch_bits(GLECMA_Value object);

/** @brief Gives the watch hook one access of a watched own property, if a
 *  hook is set. Plain C: neither allocates nor runs script. */
GLECMA_INTERNAL_API void glecma_watch_notify(GLECMA_Agent * agent, uint32_t access, GLECMA_Value object,
    GLECMA_Value key, GLECMA_Value before, GLECMA_Value after);

/** @brief The property `key` of `object` was deleted: its watches end, their
 *  rows leave the table. Neither allocates nor is a GC point. */
GLECMA_INTERNAL_API void glecma_watch_forget(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_OBJECT_INTERNAL_H */
