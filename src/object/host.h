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
 * Host-defined objects and the foreign reference. Never installed.
 *
 * **The descriptor** is runtime-core's engine-neutral `GRCORE_HostType`
 * followed by this engine's table, ::GLECMA_HostTable, found where
 * `grcore_host_type_table` says (the header's `size` bytes past it), never at
 * a member offset. The table states its own size, this engine's flags and
 * the method table: the eleven essential internal methods, and [[Call]] and
 * [[Construct]] when the type is callable or a constructor (unset means
 * neither). ::glecma_host_type_fill sets every unset essential entry to the
 * Ordinary method; it is the one fill there is, and the registration calls
 * it.
 *
 * **A host object** is an object of the ordinary layout (its shape, named
 * properties, elements and prototype, as any object has) whose tail holds the
 * descriptor pointer and the word of its instance: runtime-heap's host
 * instance of the type, which holds the declared value slots, strong and
 * traced by the heap with this engine's codec, and the raw bytes, which
 * nothing traces. No host code traces anything: there is no host trace
 * callback. A store into a slot is a barrier store. Under the heap's GC
 * torture an instance carries a canary after its raw bytes, and every
 * marking trace checks it and scans the bytes for a word that names a live
 * object, counting each finding (`host_canary_violations`,
 * `host_stray_words`) and aborting under verify-abort. The instance is not
 * an object to script: only its host object is.
 *
 * **When a method is asked again.** A step that is refused memory runs again
 * from its start once the host has raised the budget, so what a host method
 * did in the first try must be known:
 *
 * - A method that answers ::GLECMA_ERR_LIMIT for memory or ::GLECMA_ERR_OOM
 *   has changed nothing, and is asked again.
 * - A method that reads ([[GetPrototypeOf]], [[IsExtensible]],
 *   [[GetOwnProperty]], [[HasProperty]], [[Get]], [[OwnPropertyKeys]]), and
 *   any method that answers a delegate, may be asked again although it
 *   answered: it has no effect that being asked twice would double.
 * - A method that writes ([[Set]], [[DefineOwnProperty]], [[Delete]],
 *   [[SetPrototypeOf]], [[PreventExtensions]]) and answered true, or threw, is
 *   not asked again for the same step. One that answered false has changed
 *   nothing and may be asked again, because the TypeError the answer becomes
 *   can itself be refused.
 * - [[Call]], [[Construct]] and an operation of the type are entered once. A
 *   refusal in one, or in what the engine does with its answer, ends the run.
 *
 * One step asks more than one writing method: the declarations of a script
 * whose global object is a host object. Refused part of the way, it defines
 * the script's functions and vars again, each to the same value.
 *
 * **Not here.** Weak slots (a type that lists any is refused here), the
 * registries and their seal, finalizers' scheduling and the raw bytes'
 * images belong to the host API that registers descriptors; a type with a
 * finalizer is accepted and the heap runs it as its header says.
 *
 * **The foreign reference** is an object of this engine whose heap type is
 * made with another engine's codec and has one slot, holding one of that
 * engine's value words: how an object of this engine keeps an object of
 * another engine's alive. Its heap type is made with
 * ::GLECMA_FOREIGN_REF_TYPE. It can be held in any slot, property or
 * element, and script never sees it: it is not an object any operation of
 * the model accepts, and it is created and read only with its heap type.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_HOST_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_HOST_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/function.h"
#include "object/methods.h"

#include <ghoti.io/runtime-core/b/hosttype.h>
#include <ghoti.io/runtime-heap/type.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- The descriptor ----------------------------------------------------------------- */

/** @brief ::GLECMA_HostTable::flags: PrivateFieldAdd and
 *  PrivateMethodOrAccessorAdd refuse to add a private element to an
 *  instance (a TypeError, the object unchanged). */
#define GLECMA_HOST_REFUSES_PRIVATE 0x1u

/** @brief ::GLECMA_HostTable::flags: the type's instances have the [[IsHTMLDDA]] internal slot of Annex B.3.6: typeof
 *  gives "undefined", ToBoolean false, and IsLooselyEqual is true against null and undefined (::glecma_value_is_htmldda).
 *  Every other operation treats such an object as the ordinary object it is. The test host's `$262.IsHTMLDDA` is the
 *  one holder until the host API exposes this as the descriptor's flag. */
#define GLECMA_HOST_IS_HTMLDDA 0x2u

/** @brief Every flag this version knows; any other bit is refused. */
#define GLECMA_HOST_FLAGS_KNOWN (GLECMA_HOST_REFUSES_PRIVATE | GLECMA_HOST_IS_HTMLDDA)

/**
 * @brief How a host operation (a host type's operation that is no internal method, reached by the instruction
 *   CallHostOperation) behaves, as any host function does (contract 12.1).
 */
typedef enum {
  GLECMA_HOST_OPERATION_SCRIPT_FREE = 0, ///< Completes or throws; calls no script and never returns PENDING.
  GLECMA_HOST_OPERATION_RESUMABLE = 1,   ///< May answer PENDING: a request for a guest call, then a continuation.
  GLECMA_HOST_OPERATION_OPAQUE = 2       ///< Holds raw words and may re-enter: its activation declares a C segment.
} GLECMA_HostOperationKind;

/** @brief One operation of a host type: its steps (called with the receiver as the callee and the this value) and
 *  how it behaves. The operation id an instruction names is its index in the table. */
typedef struct {
  GLECMA_Native entry;
  uint32_t kind; ///< ::GLECMA_HostOperationKind.
  uint32_t reserved;
} GLECMA_HostOperation;

/** @brief This engine's table, after the engine-neutral header. */
typedef struct {
  size_t table_size; ///< sizeof(GLECMA_HostTable) as the host compiled it.
  uint32_t flags;    ///< ::GLECMA_HOST_REFUSES_PRIVATE.
  uint32_t reserved; ///< Zero.
  GLECMA_ObjectMethods methods;
  const GLECMA_HostOperation * operations; ///< The type's operations, or NULL for none.
  uint32_t operation_count;
  uint32_t reserved_operations; ///< Zero.
} GLECMA_HostTable;

/** @brief A descriptor as a host lays it out. */
typedef struct {
  GRCORE_HostType header;
  GLECMA_HostTable table;
} GLECMA_HostType;

/**
 * @brief This engine's table of a descriptor, or NULL when the header is
 *   refused by `grcore_host_type_check` or its table is not this build's
 *   (its `table_size`, its method table's `size`, a flag not known, a
 *   reserved word not zero).
 */
GLECMA_INTERNAL_API GLECMA_HostTable * glecma_host_type_table(const GRCORE_HostType * type);

/**
 * @brief Sets every unset essential internal-method entry of the
 *   descriptor's table to the Ordinary method (::glecma_methods_fill).
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a descriptor
 *   ::glecma_host_type_table refuses.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_host_type_fill(GRCORE_HostType * type);

/**
 * @brief Registers a host type with the agent and its heap, or finds the one
 *   registered, and gives its object type ordinal: the entry a registry
 *   calls, and the one the tests call directly. It fills the table (::glecma_host_type_fill),
 *   registers the header with the heap, and registers an object type of the
 *   header's name and version whose method table is the descriptor's.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for NULL, a descriptor
 *   ::glecma_host_type_table refuses, a type with weak slots, a name and
 *   version registered with another descriptor; the heap's refusals.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_host_type_register(GLECMA_Agent * agent, GRCORE_HostType * type,
    uint32_t * out_type, GLECMA_Failure * failure);

/* ---- Host objects ---------------------------------------------------------------------- */

/**
 * @brief Makes an instance of a registered host type: every slot undefined,
 *   every raw byte zero, the prototype `proto` (no handle: null). Two GC
 *   points.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a type that is not a host
 *   type; as ::glecma_alloc.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_host_object_new(GLECMA_Agent * agent, uint32_t type, GLECMA_Handle proto,
    GLECMA_Handle * out_object, GLECMA_Failure * failure);

/** @brief Whether a value is a host object. */
GLECMA_INTERNAL_API bool glecma_value_is_host_object(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief Whether a value is an object with the [[IsHTMLDDA]] internal slot (Annex B.3.6): a host object whose type's
 *  table has ::GLECMA_HOST_IS_HTMLDDA. False for every primitive and every other object; no allocation, no script. The
 *  one definition typeof, ToBoolean and IsLooselyEqual share, in the interpreter, the environment code and the
 *  conversions alike. */
GLECMA_INTERNAL_API bool glecma_value_is_htmldda(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief A host object's descriptor; NULL for any other value. */
GLECMA_INTERNAL_API const GRCORE_HostType * glecma_host_object_type(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief Reads value slot `index`. ::GLECMA_ERR_INVALID for a value that is
 *  not a host object or an index past its slots. */
GLECMA_INTERNAL_API GLECMA_Result glecma_host_object_slot_get(const GLECMA_Agent * agent, GLECMA_Value object,
    uint32_t index, GLECMA_Value * out_value);

/** @brief Writes value slot `index` with the heap's barrier. As
 *  ::glecma_host_object_slot_get. */
GLECMA_INTERNAL_API GLECMA_Result glecma_host_object_slot_set(GLECMA_Agent * agent, GLECMA_Handle object,
    uint32_t index, GLECMA_Value value);

/** @brief A host object's raw bytes and their count; NULL for any other
 *  value. Valid until the next GC point. */
GLECMA_INTERNAL_API void * glecma_host_object_bytes(const GLECMA_Agent * agent, GLECMA_Value object,
    size_t * out_count);

/** @brief The heap type of the instances of host-defined types, with or without a finalizer. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_host_instance_heap_type(bool finalized);
/** @brief The engine's heap type of host objects. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_host_object_heap_type(void);

/** @brief Whether a heap type is one of this engine's host-instance types:
 *  the objects a host object's tail names, never seen by script. */
GLECMA_INTERNAL_API bool glecma_heap_type_is_host_instance(const GRHEAP_Type * type);

/* ---- The foreign reference -------------------------------------------------------------- */

/** @brief A foreign reference's payload: one word of the other engine. */
typedef struct {
  uint64_t word;
} GLECMA_ForeignRef;

/** @brief The trace of every foreign reference: its word, with the type's
 *  codec (the other engine's). */
GLECMA_INTERNAL_API void glecma_foreign_ref_trace(GRHEAP_Tracer * tracer, void * payload);

/** @brief The image hooks of every foreign reference: a word and nothing that
 *  names the host, so both write and read nothing (the word is re-encoded by
 *  the heap's codec, the type's own, like any traced slot). */
GLECMA_INTERNAL_API GRHEAP_Result glecma_foreign_ref_snapshot(GRCORE_Context * context, void * payload,
    GRHEAP_ImageWriter * writer);
GLECMA_INTERNAL_API GRHEAP_Result glecma_foreign_ref_restore(GRCORE_Context * context, void * payload,
    GRHEAP_ImageReader * reader, void * user);

/**
 * @brief The initialiser of a foreign reference's heap type, for the other
 *   engine's codec: `static const GRHEAP_Type t = GLECMA_FOREIGN_REF_TYPE("name", &codec);`.
 *   The type must outlive the heap, as every heap type does, and its name be
 *   unique in it.
 */
#define GLECMA_FOREIGN_REF_TYPE(name, codec)                                                                          \
  GRHEAP_TYPE_INIT_CODEC(name, sizeof(GLECMA_ForeignRef), glecma_foreign_ref_trace, NULL, NULL, glecma_foreign_ref_snapshot, glecma_foreign_ref_restore, codec)

/**
 * @brief Makes a foreign reference of heap type `type` holding `word`, one
 *   of the other engine's value words. A GC point; `word` must be reachable
 *   from a root the other engine reports until this returns.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a type not made with
 *   ::GLECMA_FOREIGN_REF_TYPE or with no codec; as ::glecma_alloc.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_foreign_ref_new(GLECMA_Agent * agent, const GRHEAP_Type * type,
    uint64_t word, GLECMA_Handle * out_ref, GLECMA_Failure * failure);

/** @brief The word a foreign reference holds, read through its heap type:
 *  false for a value that is not a foreign reference of `type`. */
GLECMA_INTERNAL_API bool glecma_foreign_ref_get(const GLECMA_Agent * agent, GLECMA_Value ref,
    const GRHEAP_Type * type, uint64_t * out_word);

/** @brief Rewrites the word, with the heap's barrier. As ::glecma_foreign_ref_get. */
GLECMA_INTERNAL_API bool glecma_foreign_ref_set(GLECMA_Agent * agent, GLECMA_Value ref, const GRHEAP_Type * type,
    uint64_t word);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_HOST_H */
