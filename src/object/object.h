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
 * Ordinary objects and their named properties: shapes, transitions, slot
 * storage, attributes and the dictionary form, the location record, validity
 * cells and the invalidation report, the two watch bits, and the lazy data
 * slot. Never installed.
 *
 * **An object** is a heap cell under the Object tag. It names its shape, its
 * out-of-line named store (or, in the dictionary form, its dictionary), its
 * element store (undefined with no element; read and written only by the
 * element layer, `object/elements.c`, which `make check-elements` holds) and, when
 * it is used as a prototype, its prototype info; then a fixed run of inline
 * slots. Its identity, and any hash of it, is the heap's stable ID.
 *
 * **A shape** maps keys to slots and attributes, in insertion order, and
 * carries the prototype, the object's type (by its ordinal in the agent's
 * type table, never a descriptor address), the extensibility flag and the two
 * watch bits. A shape another object can hold is never changed: every change
 * is a transition to another shape, which a parent holds weakly (in a weak
 * array of the heap, read only through the weak-read entry) and a child holds
 * its parent strongly. A dictionary shape belongs to one object and is
 * changed in place; its properties live in the object's dictionary, an
 * insertion-ordered hash table. Each object type has its own root shape,
 * reached from the agent record.
 *
 * **Every function here takes and returns handles.** A function that
 * allocates is a GC point; the raw words a caller held before it are stale
 * after it. A refusal (`GLECMA_ERR_OOM`, or `GLECMA_ERR_LIMIT` naming
 * `memory` or `object_properties`) changes nothing: the object, its shape,
 * its key order and the caller's scope are as they were.
 *
 * These are the storage operations the ordinary internal methods are built
 * from. They complete in C: a getter or setter found is returned, never
 * called, and nothing here runs script (AD-23).
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_OBJECT_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_OBJECT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "core/work.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/type.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Attributes and kinds ---------------------------------------------------- */

/** @brief The attribute bits of a property. */
#define GLECMA_ATTR_WRITABLE 0x1u
#define GLECMA_ATTR_ENUMERABLE 0x2u
#define GLECMA_ATTR_CONFIGURABLE 0x4u
#define GLECMA_ATTR_ALL 0x7u

/** @brief The kinds of a property slot: the property-kind switch. */
typedef enum {
  GLECMA_PROP_DATA = 0,     ///< The slot holds the value.
  GLECMA_PROP_ACCESSOR = 1, ///< The slot holds the accessor pair.
  GLECMA_PROP_LAZY = 2,     ///< A data property not yet made: the slot holds
                            ///< the materializer's argument word.
} GLECMA_PropKind;

/** @brief The two watch bits, on a shape and on a key. */
#define GLECMA_WATCH_WRITE 0x1u
#define GLECMA_WATCH_READ 0x2u

/** @brief The integrity levels (clause 7.3.15). */
typedef enum {
  GLECMA_INTEGRITY_SEALED = 1,
  GLECMA_INTEGRITY_FROZEN = 2,
} GLECMA_IntegrityLevel;

/* ---- Object types --------------------------------------------------------------- */

/**
 * @brief An object type's identity: the whole tuple of contract 13.1. Two
 *   registrations of one tuple are one type; any difference is another type,
 *   with its own root shape, so two types never share a shape.
 */
typedef struct {
  uint64_t registry_id;
  uint64_t registry_generation;
  const char * name; ///< Copied at registration.
  uint32_t version;
} GLECMA_ObjectTypeIdentity;

/** @brief The ordinal of the ordinary object type in every agent. */
#define GLECMA_OBJECT_TYPE_ORDINARY 0u

/**
 * @brief Registers an object type in the agent's type table, or finds the one
 *   registered with the same identity, and gives its ordinal. The type gets
 *   its own root shape when its first object is made. The registry that
 *   seals the table is the host API's; this is the engine's entry, and the
 *   one a registry calls.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a NULL argument or name;
 *   ::GLECMA_ERR_LIMIT naming `memory`; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_type_register(GLECMA_Agent * agent,
    const GLECMA_ObjectTypeIdentity * identity, uint32_t * out_type, GLECMA_Failure * failure);

/** @brief The number of object types the agent has registered (the ordinary
 *  type included). */
GLECMA_INTERNAL_API uint32_t glecma_object_type_count(const GLECMA_Agent * agent);

/* ---- The thresholds -------------------------------------------------------------- */

/** @brief The storage thresholds. Each has a measured default
 *  (documentation/design.md) and a test instrument that sets it, so that every
 *  sequence a test runs can run in both forms. */
typedef struct {
  uint32_t dictionary_properties; ///< A shape with more properties than this is not made: the object becomes a dictionary.
  uint32_t transition_fanout;     ///< A shape with this many live transitions makes no more: the object becomes a dictionary.
  uint32_t inline_slots;          ///< Inline slots of an object made from now on.
} GLECMA_ShapeThresholds;

#define GLECMA_SHAPE_DICTIONARY_PROPERTIES 128u
#define GLECMA_SHAPE_TRANSITION_FANOUT 64u
#define GLECMA_OBJECT_INLINE_SLOTS 4u
/** @brief The most inline slots an object can have. */
#define GLECMA_OBJECT_INLINE_SLOTS_MAX 64u

/** @brief The element thresholds: the going-sparse rule. A plain element
 *  stays in a vector while the vector would be at most the larger of
 *  `dense_min` words and `sparse_ratio` times the elements present. */
typedef struct {
  uint32_t dense_min;    ///< A vector this short is always allowed.
  uint32_t sparse_ratio; ///< Words of vector allowed per element present.
} GLECMA_ElementThresholds;

#define GLECMA_ELEMENTS_DENSE_MIN 16u
#define GLECMA_ELEMENTS_SPARSE_RATIO 4u

GLECMA_INTERNAL_API void glecma_agent_shape_thresholds(const GLECMA_Agent * agent, GLECMA_ShapeThresholds * out);
/** @brief The test instrument. ::GLECMA_ERR_INVALID for inline slots above the
 *  most. */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_set_shape_thresholds(GLECMA_Agent * agent,
    const GLECMA_ShapeThresholds * thresholds);
GLECMA_INTERNAL_API void glecma_agent_element_thresholds(const GLECMA_Agent * agent, GLECMA_ElementThresholds * out);
/** @brief The test instrument for the element thresholds. */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_set_element_thresholds(GLECMA_Agent * agent,
    const GLECMA_ElementThresholds * thresholds);

/* ---- The internal hooks table ----------------------------------------------------------- */

/**
 * @brief One access of a watched own property, as the watch hook is given it.
 *   The words are valid for the call alone: the hook allocates nothing, so
 *   none of them moves while it runs.
 */
typedef struct {
  uint32_t access;   ///< ::GLECMA_WATCH_WRITE or ::GLECMA_WATCH_READ.
  uint32_t reserved; ///< Zero.
  GLECMA_Value object;
  GLECMA_Value key;
  /** A write: the data value before it, or ::GLECMA_ABSENT when the property
   *  was an accessor (or, deleted, a lazy value never made). A read: the data value read, or ::GLECMA_ABSENT for an
   *  accessor (whose getter the hook sees no call of). */
  GLECMA_Value before;
  /** A write: the data value after it, or ::GLECMA_ABSENT when the property
   *  is an accessor now or was deleted. A read: as `before`. */
  GLECMA_Value after;
} GLECMA_WatchAccess;

/**
 * @brief The agent's internal hooks: rows of plain C the engine calls, each
 *   with its own user word, in a size-first table laid out as the host hooks
 *   table will be (a row is added at the end). A row runs no script, does not
 *   poll, allocates nothing in the heap and is not a GC point (AD-23).
 */
typedef struct {
  uint32_t size; ///< sizeof(GLECMA_InternalHooks) as the caller knows it.
  /** The invalidation report: given each validity cell a store invalidated,
   *  once per cell. NULL drops the report. */
  void (*invalidated)(void * user, GLECMA_Agent * agent, GLECMA_Value cell);
  void * invalidated_user;
  /** HostEnsureCanAddPrivateElement (clause 7.3.29), asked by PrivateFieldAdd
   *  and PrivateMethodOrAccessorAdd about a host object whose type has not
   *  refused (the clause allows a refusal of a host-defined exotic object
   *  only, so no other object is asked about): given the realm of the
   *  running code (undefined until realms exist) and then the object; false
   *  refuses, which is a TypeError with the object unchanged. It must answer
   *  the same for the same object every time. NULL allows every object. */
  bool (*can_add_private_element)(void * user, GLECMA_Agent * agent, GLECMA_Value realm, GLECMA_Value object);
  void * can_add_private_element_user;
  /** The watch hook: given each access of a watched own property of its
   *  kind, once per access, after the access is known to succeed (see "The
   *  watches" in documentation/design.md for the routes). It cannot change
   *  the access. NULL drops it; the watches stay set. */
  void (*watch)(void * user, GLECMA_Agent * agent, const GLECMA_WatchAccess * access);
  void * watch_user;
  /** HostEnqueuePromiseJob (clause 9.5.5): given each promise job, once, with
   *  the realm it is to run for (undefined where the clause gives it none).
   *  The hook replaces the queue and its policy, never the drain: the run's
   *  drain runs what the engine's queue holds, and a hook that wants a job run
   *  there, now or later, gives it back with ::glecma_job_queue_push
   *  (interp/jobs.h). A job it holds is its own to keep alive. NULL is the
   *  engine's queue, first in, first out. */
  void (*enqueue_promise_job)(void * user, GLECMA_Agent * agent, GLECMA_Value job, GLECMA_Value realm);
  void * enqueue_promise_job_user;
  /** HostMakeJobCallback (clause 9.5.2): given a function when it is passed
   *  to what will schedule it (at `then`, not when the reaction is enqueued),
   *  answers the [[HostDefined]] value kept with it, a number or a value the
   *  host keeps alive. NULL answers undefined, the edition's empty. */
  GLECMA_Value (*make_job_callback)(void * user, GLECMA_Agent * agent, GLECMA_Value callback);
  void * make_job_callback_user;
  /** HostCallJobCallback (clause 9.5.3) as two notifications around the call
   *  the engine makes, each given the [[HostDefined]] value: before it, and
   *  after it has returned or thrown. No C frame of the host stays under the
   *  job. The pair stays open across a pause inside the call; a run that ends
   *  inside it for good (a limit, a termination) sends no second one. */
  void (*job_callback_enter)(void * user, GLECMA_Agent * agent, GLECMA_Value host_defined);
  void * job_callback_enter_user;
  void (*job_callback_leave)(void * user, GLECMA_Agent * agent, GLECMA_Value host_defined);
  void * job_callback_leave_user;
  /** HostPromiseRejectionTracker (clause 27.2.1.9): given a promise rejected
   *  with no handler (`handled` false), or one so rejected that is given its
   *  first handler (`handled` true), and the realm the promise was made in. */
  void (*promise_rejection)(void * user, GLECMA_Agent * agent, GLECMA_Value promise, bool handled, GLECMA_Value realm);
  void * promise_rejection_user;
  /** HostEnqueueFinalizationRegistryCleanupJob (clause 9.9.4.1): given the cleanup job of a registry some of whose targets have died, once
   *  until that job has begun, with the realm of the registry. As `enqueue_promise_job` in all else. NULL is the engine's queue, which
   *  is looked at for these when it holds no other job. */
  void (*enqueue_cleanup_job)(void * user, GLECMA_Agent * agent, GLECMA_Value job, GLECMA_Value realm);
  void * enqueue_cleanup_job_user;
} GLECMA_InternalHooks;

/** @brief Replaces the agent's internal hooks (copied). ::GLECMA_ERR_INVALID
 *  for a NULL table or a size smaller than the first row's end. */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_set_internal_hooks(GLECMA_Agent * agent,
    const GLECMA_InternalHooks * hooks);

/* ---- Making objects ------------------------------------------------------------------------- */

/** @brief The heap types of the object model, for the type gate and the tests. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_object_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_shape_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_property_table_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_transition_table_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_named_store_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_dictionary_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_accessor_pair_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_proto_info_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_cell_dependents_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_validity_cell_type(void);

/**
 * @brief OrdinaryObjectCreate (clause 10.1.12) for an object of a registered
 *   type: a new extensible object with no properties whose prototype is the
 *   object in `proto`, or null for ::GLECMA_NO_HANDLE or a handle holding
 *   null.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a type not registered, a
 *   prototype that is neither an object nor null, or no open scope;
 *   ::GLECMA_ERR_LIMIT naming `handles` or `memory`; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_new(GLECMA_Agent * agent, uint32_t type, GLECMA_Handle proto,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief Whether a word is an object of this engine's ordinary layout. */
GLECMA_INTERNAL_API bool glecma_value_is_ordinary_object(const GLECMA_Agent * agent, GLECMA_Value v);

/* ---- Descriptors ---------------------------------------------------------------------------- */

/** @brief Which fields of a ::GLECMA_PropertyDescriptor are present. */
#define GLECMA_DESC_VALUE 0x01u
#define GLECMA_DESC_WRITABLE 0x02u
#define GLECMA_DESC_GET 0x04u
#define GLECMA_DESC_SET 0x08u
#define GLECMA_DESC_ENUMERABLE 0x10u
#define GLECMA_DESC_CONFIGURABLE 0x20u

/**
 * @brief A Property Descriptor (clause 6.2.6) as a C struct: the fields
 *   present, the three booleans, and the three values as handles (unused
 *   ones ::GLECMA_NO_HANDLE).
 */
typedef struct {
  uint32_t fields;
  bool writable;
  bool enumerable;
  bool configurable;
  GLECMA_Handle value;
  GLECMA_Handle get;
  GLECMA_Handle set;
} GLECMA_PropertyDescriptor;

/** @brief The descriptor with no field. Every local descriptor starts as this one or as a complete one: a function that
 *  prepares or fills a descriptor clears and reuses each handle in it that is valid, and leftover bytes of the stack can
 *  be the handle of something else. `make check-initialized` refuses a declaration without an initializer. */
#define GLECMA_PROPERTY_DESCRIPTOR_INIT \
  {0u, false, false, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE}

/* ---- The operations ------------------------------------------------------------------------- */

/**
 * @brief OrdinaryGetOwnProperty (clause 10.1.5.1): a complete descriptor in
 *   handles of the top scope, or `*out_found` false. A lazy data property is
 *   made first, and reported as the data property it is.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT or ::GLECMA_ERR_OOM when making a
 *   lazy value or a handle was refused (nothing changed: the property is
 *   still lazy); ::GLECMA_ERR_INVALID for a handle that is not an ordinary
 *   object or a key.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, bool * out_found, GLECMA_PropertyDescriptor * out_desc, GLECMA_Failure * failure);

/**
 * @brief OrdinaryDefineOwnProperty (clause 10.1.6.1) with
 *   ValidateAndApplyPropertyDescriptor (clause 10.1.6.3): `*out_ok` false
 *   when the descriptor is incompatible with the property or the object is
 *   not extensible, with nothing changed.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `object_properties` for a
 *   new property past the cap, or `memory`; ::GLECMA_ERR_OOM;
 *   ::GLECMA_ERR_INVALID. A refusal changes nothing.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, const GLECMA_PropertyDescriptor * desc, bool * out_ok, GLECMA_Failure * failure);

/** @brief OrdinaryDelete (clause 10.1.10.1): `*out_ok` false for a
 *  non-configurable property. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_delete(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, bool * out_ok, GLECMA_Failure * failure);

/** @brief OrdinaryHasProperty (clause 10.1.7.1), walking the chain. Never
 *  allocates. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_has_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, bool * out_has, GLECMA_Failure * failure);

/** @brief The result of ::glecma_object_get: a value, or a getter to call
 *  with the receiver (never called here). */
typedef struct {
  bool getter;          ///< `handle` holds a getter to call with the receiver.
  GLECMA_Handle handle; ///< The value, or the getter.
} GLECMA_GetResult;

/** @brief OrdinaryGet (clause 10.1.8.1): the value found on the object or its
 *  chain (undefined when absent, or for an accessor with no getter), or the
 *  getter. A lazy value found is made. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle receiver, GLECMA_GetResult * out, GLECMA_Failure * failure);

/** @brief The result of ::glecma_object_set: done with true or false, or a
 *  setter to call with the receiver and the value (never called here; the
 *  operation's answer is then true). */
typedef struct {
  bool setter;
  bool ok;              ///< When not a setter.
  GLECMA_Handle handle; ///< The setter.
} GLECMA_SetResult;

/** @brief OrdinarySet (clause 10.1.9.1) with OrdinarySetWithOwnDescriptor
 *  (clause 10.1.9.2). `receiver` may hold any value; a receiver that is not
 *  an object refuses. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle value, GLECMA_Handle receiver, GLECMA_SetResult * out, GLECMA_Failure * failure);

/** @brief OrdinaryOwnPropertyKeys (clause 10.1.11.1): a slot array, in a
 *  handle of the top scope, of the keys: array indices ascending, then
 *  strings (an integer index above the array-index range among them) in
 *  creation order, then symbols in creation order. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_own_keys(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle * out_keys, GLECMA_Failure * failure);

/** @brief ::glecma_object_own_keys in parts that report their work. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_own_keys_polled(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle * out_keys, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/** @brief As ::glecma_object_own_keys_polled, after the first `length` integer indices, which an exotic object has beside its
 *  storage (clauses 10.4.3.3 and 10.4.5.8). Their sum with the object's own keys fits in 32 bits. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_own_keys_after_polled(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t length,
    GLECMA_Handle * out_keys, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/** @brief The integer index past the array indices (2^32 - 1 to 2^53 - 1), a named property of the object, that is the
 *  lowest in `from` to `to`, or the highest with `backward`. False when there is none, or `poll` stopped the walk. */
GLECMA_INTERNAL_API bool glecma_object_seek_integer_name(GLECMA_Agent * agent, GLECMA_Handle object, uint64_t from,
    uint64_t to, bool backward, uint64_t * out, GLECMA_WorkPoll * poll);

/** @brief How many keys ::glecma_object_own_keys lists. */
GLECMA_INTERNAL_API uint32_t glecma_object_own_key_count(GLECMA_Value object);

/** @brief OrdinaryGetPrototypeOf (clause 10.1.1.1): the prototype, or null. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_get_prototype(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle * out_proto, GLECMA_Failure * failure);

/** @brief The same for an object word, as the word its shape holds: no handle is made and nothing allocates, so a walk of
 *  a long chain can take it at each object. */
GLECMA_INTERNAL_API GLECMA_Value glecma_object_prototype_word(GLECMA_Value object);

/** @brief OrdinarySetPrototypeOf (clause 10.1.2.1): `*out_ok` false for a
 *  non-extensible object (unless the prototype is unchanged) or a cycle.
 *  `proto` holds an object or null. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_set_prototype(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle proto, bool * out_ok, GLECMA_Failure * failure);

/** @brief OrdinaryIsExtensible (clause 10.1.3.1). */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_is_extensible(GLECMA_Agent * agent, GLECMA_Handle object,
    bool * out_extensible, GLECMA_Failure * failure);

/** @brief OrdinaryPreventExtensions (clause 10.1.4.1); always true. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_prevent_extensions(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Failure * failure);

/** @brief SetIntegrityLevel (clause 7.3.15) of an ordinary object; it always
 *  succeeds when not refused. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_set_integrity(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_IntegrityLevel level, GLECMA_Failure * failure);

/** @brief TestIntegrityLevel (clause 7.3.16). Never allocates. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_test_integrity(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_IntegrityLevel level, bool * out_result, GLECMA_Failure * failure);

/* ---- The location record ----------------------------------------------------------------- */

/**
 * @brief Where a lookup found a property: the holder (the object or one on its
 *   chain), the holder's shape at the lookup, the slot, its attributes and
 *   kind. The record names the shape by a traced reference word, kept in a
 *   handle; it stays valid exactly as long as that shape is the holder's.
 *
 *   A record is **issued** only for what a cache may keep: never for a
 *   dictionary-form holder (whose shape changes in place), a holder whose
 *   shape carries either watch bit, or a lazy slot not yet made. `issued`
 *   false with `found` true means the property exists and every access to it
 *   goes through the operations above.
 */
typedef struct {
  bool found;
  bool issued;
  uint8_t attributes;
  uint8_t kind;         ///< ::GLECMA_PropKind.
  uint32_t slot;
  GLECMA_Handle holder; ///< When issued.
  GLECMA_Handle shape;  ///< When issued.
} GLECMA_PropertyLocation;

/** @brief Looks `key` up on the object and its chain. Never allocates (the
 *  record's two handles are made in the top scope). */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_lookup(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_PropertyLocation * out, GLECMA_Failure * failure);

/** @brief Whether an issued record is still valid: its holder's shape is the
 *  shape it names. */
GLECMA_INTERNAL_API bool glecma_location_valid(const GLECMA_Agent * agent, const GLECMA_PropertyLocation * location);

/**
 * @brief The fast load: through an issued, valid record, the data value or
 *   the accessor's getter, with no lookup. Declines (`*out_taken` false) a
 *   record not issued or no longer valid, and any holder whose shape carries
 *   a watch bit or is a dictionary's.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_location_load(GLECMA_Agent * agent, const GLECMA_PropertyLocation * location,
    bool * out_taken, GLECMA_Handle * out_value, GLECMA_Failure * failure);

/** @brief The fast store into a writable data slot through a record; declines
 *  as ::glecma_location_load, and for a slot that is not writable data. */
GLECMA_INTERNAL_API GLECMA_Result glecma_location_store(GLECMA_Agent * agent, const GLECMA_PropertyLocation * location,
    GLECMA_Handle value, bool * out_taken);

/* ---- The fast paths of [[Get]], [[Set]] and [[HasProperty]] ------------------------------ */

/**
 * @brief OrdinaryGet where it needs no handle: the value of a data property
 *   found on `object` or up its chain, or undefined at the chain's end.
 *   False, with nothing done, when the answer is anything else's work: an
 *   accessor, a lazy slot, a watched element, a shape with either watch bit,
 *   an object asked whose [[GetOwnProperty]] or [[GetPrototypeOf]] is not the
 *   Ordinary one, a parent whose [[Get]] is not, or an agent set to take the
 *   slow paths only. The words are an object of this agent and a property
 *   key, already checked. No allocation and no GC point.
 */
GLECMA_INTERNAL_API bool glecma_object_fast_get(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value * out_value);

/** @brief As ::glecma_object_fast_get for OrdinaryHasProperty (whose parents'
 *  [[HasProperty]] is the Ordinary one): an accessor and a lazy slot are
 *  properties like any other. */
GLECMA_INTERNAL_API bool glecma_object_fast_has(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    bool * out_has);

/**
 * @brief OrdinarySet where it needs no handle: a store to an existing own
 *   writable data property of the receiver, which is `object` itself, with the
 *   global binding report that store makes. False, with nothing changed, for
 *   everything else: another receiver, a property not own, not writable, an
 *   accessor or lazy, a watched element or a shape with either watch bit, or
 *   an object whose [[GetOwnProperty]] or [[DefineOwnProperty]] is not the
 *   Ordinary one (an array's elements are stored to; its `length` is not), or an agent set to take the slow paths only. No allocation
 *   and no GC point.
 */
GLECMA_INTERNAL_API bool glecma_object_fast_set(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value value, GLECMA_Value receiver);

/** @brief Makes the fast paths decline everything (or not), so that a test can
 *  run the same operations by the slow paths and compare. */
/** @brief The fast path of Object.prototype.hasOwnProperty: whether `object` (an object word) has the own property `key`
 *  (a key word), for an object whose [[GetOwnProperty]] is the Ordinary one and whose shape is not watched. False when it
 *  declines (nothing done, nothing observable); always false with slow paths only. */
GLECMA_INTERNAL_API bool glecma_object_fast_has_own(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    bool * out_has);

/** @brief The value of an own data property that nothing watches, and whether it is writable, read from storage; false for
 *  any other. */
GLECMA_INTERNAL_API bool glecma_object_own_data(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value * out_value, bool * out_writable);
/** @brief Stores to a property ::glecma_object_own_data answered for, found writable: an array's `length`, whose steps the
 *  caller has done. Not a GC point. */
GLECMA_INTERNAL_API void glecma_object_store_own_data(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value value);
/** @brief What a definition of [[Value]] alone does to an own writable data property, in storage: the store and every
 *  report of it, a watch's included. Nothing in it can be refused, so it can be the second half of a change whose first
 *  half is done. Not a GC point. */
GLECMA_INTERNAL_API void glecma_object_redefine_own_data(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value value);

/** @brief Whether Set(O, k, v, true) of an index O has no own element of and that no object on its chain has is exactly
 *  "add the element to O": O is extensible and, with every object on its chain, answers [[GetOwnProperty]], [[Set]] and
 *  [[GetPrototypeOf]] the Ordinary way, none has an indexed property and no shape is watched. Reads storage only. */
GLECMA_INTERNAL_API bool glecma_object_fast_append_ok(const GLECMA_Agent * agent, GLECMA_Value array);

/** @brief As ::glecma_object_fast_get for HasProperty followed by Get of one key, saying whether it was found (a name
 *  that resolves to nothing is a different answer from one that holds undefined). */
GLECMA_INTERNAL_API bool glecma_object_fast_lookup(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value * out_value, bool * out_found);

/**
 * @brief Set(O, key, value) of a property neither O nor anything on its chain has, where that is exactly "define it on
 *   O": a new named property or element, and an array's length following. `*out_taken` false with nothing done for
 *   everything else. A GC point (the one allocation precedes the one effect); a refusal is returned with nothing done.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_fast_add(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value key,
    GLECMA_Value value, bool * out_taken);

/** @brief Whether `array` is a plain array with no indexed property anywhere on its chain, so that a read of an index it
 *  has no element at is `undefined` and a walk of its elements meets no other object's. */
GLECMA_INTERNAL_API bool glecma_object_fast_dense(const GLECMA_Agent * agent, GLECMA_Value array);
/** @brief Whether an object's own keys and their enumerability are what its storage says. */
GLECMA_INTERNAL_API bool glecma_object_fast_keys_ok(const GLECMA_Agent * agent, GLECMA_Value object);
/** @brief Whether the object has an own property `key` that is enumerable, read from storage. */
GLECMA_INTERNAL_API bool glecma_object_own_is_enumerable(const GLECMA_Agent * agent, GLECMA_Value object,
    GLECMA_Value key);

GLECMA_INTERNAL_API void glecma_agent_set_slow_paths_only(GLECMA_Agent * agent, bool slow_only);

/* ---- Validity cells ------------------------------------------------------------------------- */

/** @brief The named cells, one per row of cells.def. */
typedef enum {
#define GLECMA_CELL(id, name, fact) GLECMA_CELL_##id,
#define GLECMA_CELL_STORE(cell, id, name, test)
#include "object/cells.def"
#undef GLECMA_CELL
#undef GLECMA_CELL_STORE
  GLECMA_CELL_COUNT
} GLECMA_CellKind;

/** @brief The stores that invalidate a named cell, one per store row of
 *  cells.def. */
typedef enum {
#define GLECMA_CELL(id, name, fact)
#define GLECMA_CELL_STORE(cell, id, name, test) GLECMA_CELL_STORE_##cell##_##id,
#include "object/cells.def"
#undef GLECMA_CELL
#undef GLECMA_CELL_STORE
  GLECMA_CELL_STORE_COUNT
} GLECMA_CellStore;

/** @brief A cell's name, a store's name, its cell, and the test a row names. */
GLECMA_INTERNAL_API const char * glecma_cell_name(GLECMA_CellKind kind);
GLECMA_INTERNAL_API const char * glecma_cell_store_name(GLECMA_CellStore store);
GLECMA_INTERNAL_API GLECMA_CellKind glecma_cell_store_cell(GLECMA_CellStore store);
GLECMA_INTERNAL_API const char * glecma_cell_store_test(GLECMA_CellStore store);

/** @brief How many times, in the process, each store has invalidated a valid
 *  cell: what the suite reads to fail a store a row names that no test
 *  performs. */
GLECMA_INTERNAL_API uint64_t glecma_cell_store_count(GLECMA_CellStore store);

/** @brief Whether a cell word names a valid cell; false for anything that is
 *  not a cell. */
GLECMA_INTERNAL_API bool glecma_cell_value_valid(const GLECMA_Agent * agent, GLECMA_Value cell);

/** @brief A cell word's kind; ::GLECMA_CELL_COUNT for anything that is not a
 *  cell. */
GLECMA_INTERNAL_API GLECMA_CellKind glecma_cell_value_kind(const GLECMA_Agent * agent, GLECMA_Value cell);

/**
 * @brief The prototype-chain cell of an object used as a prototype: valid
 *   while nothing on the chain from the object upward changes in a way a
 *   lookup through it could see. The object's current cell, or a new one,
 *   registered with every object above it. A handle in the top scope, or
 *   ::GLECMA_NO_HANDLE when the chain cannot be cached: a dictionary-form
 *   object, or a shape with a watch bit, on it.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `handles` or `memory`;
 *   ::GLECMA_ERR_OOM (the object keeps the cell it had).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_chain_cell(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle * out_cell, GLECMA_Failure * failure);

/**
 * @brief A cell valid while none of the `n` objects has an indexed property
 *   (an element: an array-index key), registered with each of them, which an
 *   element added to any of them by any route invalidates. Story 7 binds it
 *   to each realm's `%Object.prototype%` and `%Array.prototype%`; until then
 *   a test names the objects. A handle in the top scope, or
 *   ::GLECMA_NO_HANDLE when one of them has an element now.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a NULL argument, no object,
 *   or a handle that is not an ordinary object; ::GLECMA_ERR_LIMIT naming
 *   `handles` or `memory`; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_no_indexed_cell(GLECMA_Agent * agent, const GLECMA_Handle * objects,
    uint32_t n, GLECMA_Handle * out_cell, GLECMA_Failure * failure);

/**
 * @brief Registers a cell of a realm's own objects (::glecma_cell_new of a
 *   kind that names properties: the iterator prototypes' and the Promise
 *   group's) under one property key of one object, whether the object has the
 *   property or not. A change of that property by any route invalidates the
 *   cell, and so does, for the kinds that say so, a change of the object's
 *   prototype.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT; ::GLECMA_ERR_OOM (a cell nobody
 *   holds may stay registered, which is harmless).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_name_cell(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Handle cell, GLECMA_Failure * failure);

/* ---- The watch bits -------------------------------------------------------------------------- */

/**
 * @brief Moves the object to the variant of its shape whose key carries
 *   exactly the watch bits `bits` (::GLECMA_WATCH_WRITE, ::GLECMA_WATCH_READ):
 *   a transition, so every other object that shares the shape is untouched,
 *   and the shape carries a bit while any key does. `*out_found` false when
 *   the object has no own property `key`. The bits alone: ::glecma_watch_set
 *   and ::glecma_watch_clear, which count the watch, are built on it.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_set_watch_bits(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, uint32_t bits, bool * out_found, GLECMA_Failure * failure);

/** @brief The watch bits on the object's shape. */
GLECMA_INTERNAL_API uint32_t glecma_object_watch_bits(const GLECMA_Agent * agent, GLECMA_Handle object);

/* ---- Watches ------------------------------------------------------------------------------ */

/**
 * @brief Sets a watch of kind `access` (::GLECMA_WATCH_WRITE or
 *   ::GLECMA_WATCH_READ, one of them) on the own property `key` of the
 *   ordinary object `object`: the property's watch bit, and a row of the
 *   agent's table of watches, which holds the object by a traced reference.
 *   `*out_found` false, nothing set, when the object has no own property
 *   `key`. Setting a watch already set changes nothing. One past the
 *   `watches` option is ::GLECMA_ERR_LIMIT naming it; a refusal changes
 *   nothing that can be seen. A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_watch_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    uint32_t access, bool * out_found, GLECMA_Failure * failure);

/**
 * @brief Clears the watch of kind `access` on `key` of `object`: the row, and
 *   the bit when the property is still there. `*out_cleared` false when no
 *   such watch was set. A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_watch_clear(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    uint32_t access, bool * out_cleared, GLECMA_Failure * failure);

/** @brief The watches set in the agent, write and read alike: what the
 *  `watches` option bounds. A watch ends with its property, deleted. */
GLECMA_INTERNAL_API uint64_t glecma_watch_count(const GLECMA_Agent * agent);

/* ---- Lazy data slots ----------------------------------------------------------------------- */

/** @brief The registered materializers, one per row of materializers.def. */
typedef enum {
#define GLECMA_MATERIALIZER(id, name, fn) GLECMA_MATERIALIZER_##id,
#include "object/materializers.def"
#undef GLECMA_MATERIALIZER
  GLECMA_MATERIALIZER_COUNT
} GLECMA_Materializer;

/** @brief A materializer: engine C code that makes a lazy slot's value from
 *  its argument word into the handle `out`. It runs no script and calls no
 *  internal method that could; it may allocate, and a refusal is returned. */
typedef GLECMA_Result (*GLECMA_MaterializeFn)(GLECMA_Agent * agent, GLECMA_Value argument, GLECMA_Handle out,
    GLECMA_Failure * failure);

/** @brief A materializer's name and function, by id; NULL outside the list.
 *  An image names a materializer by its id. */
GLECMA_INTERNAL_API const char * glecma_materializer_name(GLECMA_Materializer id);
GLECMA_INTERNAL_API GLECMA_MaterializeFn glecma_materializer_fn(GLECMA_Materializer id);

/**
 * @brief Adds a data property the object does not have, as CreateDataProperty of an engine-made object with chosen
 *   attributes: what a [[DefineOwnProperty]] of a full data descriptor would do, without the descriptor. For an object
 *   the engine has just made, whose type has the Ordinary algorithm. `*out_ok` false when the key exists or the object
 *   is not extensible (nothing changed). A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_add_data(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, uint32_t attributes, GLECMA_Handle value, bool * out_ok, GLECMA_Failure * failure);

/**
 * @brief Adds a lazy data property: a new own property `key` with
 *   `attributes`, whose value the materializer makes from `argument` on first
 *   touch. `*out_ok` false when the key exists or the object is not
 *   extensible (nothing changed). `argument` is a value word that is not a
 *   reference (a Number, a Boolean, undefined or null).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_define_lazy(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, uint32_t attributes, GLECMA_Materializer materializer, GLECMA_Value argument, bool * out_ok,
    GLECMA_Failure * failure);

/* ---- What a test reads ------------------------------------------------------------------- */

/** @brief An own property as storage holds it, without making a lazy value:
 *  for the differential's comparison. `*out_value` is the data value, the
 *  accessor pair, or the lazy argument word. */
typedef struct {
  bool found;
  uint8_t attributes;
  uint8_t kind;
  uint8_t watch;
  uint32_t materializer;
} GLECMA_OwnPeek;
GLECMA_INTERNAL_API GLECMA_OwnPeek glecma_object_peek(const GLECMA_Agent * agent, GLECMA_Value object,
    GLECMA_Value key, GLECMA_Value * out_value);

/** @brief Whether the value is an object whose own properties are all in its storage and are read there with nothing else asked: of the
 *  ordinary type, watched by nothing, with no private element or internal slot, in an agent that takes fast paths. */
GLECMA_INTERNAL_API bool glecma_object_is_plain(const GLECMA_Agent * agent, GLECMA_Value v);
/** @brief Whether the object's elements, `*out_count` of them, are at the first indices, with none missing. */
GLECMA_INTERNAL_API bool glecma_object_elements_packed(GLECMA_Value object, uint32_t * out_count);
/** @brief The own property at an array index, as ::glecma_object_peek. */
GLECMA_INTERNAL_API GLECMA_OwnPeek glecma_object_element_at(const GLECMA_Agent * agent, GLECMA_Value object, uint32_t i,
    GLECMA_Value * out_value);
/** @brief The places of an object's named properties in storage, which are in the order the properties were made, and the one at `i`:
 *  its key and, as ::glecma_object_peek, its value. Not found for a place a deletion left. Not a GC point. */
GLECMA_INTERNAL_API uint32_t glecma_object_named_places(GLECMA_Value object);
GLECMA_INTERNAL_API GLECMA_OwnPeek glecma_object_named_at(GLECMA_Value object, uint32_t i, GLECMA_Value * out_key,
    GLECMA_Value * out_value);

/** @brief The object's shape word, whether it is a dictionary, and its
 *  property count. */
GLECMA_INTERNAL_API GLECMA_Value glecma_object_shape_value(GLECMA_Value object);
GLECMA_INTERNAL_API bool glecma_object_is_dictionary(GLECMA_Value object);
GLECMA_INTERNAL_API uint32_t glecma_object_property_count(GLECMA_Value object);

/** @brief The getter and setter of an accessor pair word. */
GLECMA_INTERNAL_API GLECMA_Value glecma_accessor_pair_get(GLECMA_Value pair);
GLECMA_INTERNAL_API GLECMA_Value glecma_accessor_pair_set(GLECMA_Value pair);

/** @brief The type ordinal, prototype and flags a shape word holds. */
GLECMA_INTERNAL_API uint32_t glecma_shape_value_type(GLECMA_Value shape);
GLECMA_INTERNAL_API GLECMA_Value glecma_shape_value_root(const GLECMA_Agent * agent, uint32_t type);

/** @brief What the shape tree costs: the live children a shape's transition
 *  table holds (its count, which the heap's cleared report keeps) and its
 *  slots. */
GLECMA_INTERNAL_API void glecma_shape_transition_stats(const GLECMA_Agent * agent, GLECMA_Value shape,
    uint32_t * out_live, uint32_t * out_capacity);

/** @brief The live children of a shape's transition table counted slot by
 *  slot through the weak-read entry: what the count the table keeps from the
 *  heap's cleared report (::glecma_shape_transition_stats) must equal. */
GLECMA_INTERNAL_API uint32_t glecma_shape_transition_count_by_read(const GLECMA_Agent * agent, GLECMA_Value shape);

/** @brief How many shapes the agent has made, and how many dictionary
 *  objects. */
GLECMA_INTERNAL_API uint64_t glecma_agent_shapes_made(const GLECMA_Agent * agent);
GLECMA_INTERNAL_API uint64_t glecma_agent_dictionaries_made(const GLECMA_Agent * agent);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_OBJECT_H */
