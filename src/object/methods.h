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
 * The essential internal methods through a per-type method table, the
 * three-way result, and the operations of clause 7.3 and the descriptor
 * operations of clause 6.2.6 built on them. Never installed.
 *
 * **The three-way result.** An internal method and an abstract operation
 * answer with a ::GLECMA_Outcome: ::GLECMA_DONE with the answer,
 * ::GLECMA_THREW with the thrown value in the agent's pending-exception root
 * slot, or ::GLECMA_DELEGATE. A delegate names what must run before the
 * operation can finish, and is returned before any observable effect: in its
 * call form a callee, a receiver and arguments, the callee's result being the
 * operation's final value; in its routine form a routine id and its
 * arguments, the routine performing the whole remainder. No function here
 * calls a function value's code or re-enters anything (AD-23); the call seam
 * (the interpreter, from M3 s2; a test driver before it) performs a delegate.
 * The host-level refusals stay results of their own (::GLECMA_ERR_OOM,
 * ::GLECMA_ERR_LIMIT, ::GLECMA_ERR_INVALID), with nothing changed.
 *
 * **Answers that are not one value.** A method that answers a boolean sets
 * `boolean`; one that answers a value sets `value`. [[GetOwnProperty]]
 * answers `boolean` (found) and its descriptor. When a delegate stands for a
 * method that answers a descriptor, the final value is the object
 * FromPropertyDescriptor makes, or undefined; for [[OwnPropertyKeys]], a slot
 * array of the keys (the engine's list). A routine's descriptor argument is
 * such an object too.
 *
 * **Where an answer is written.** An outcome carries three handles,
 * `value`, `receiver` and `arguments`, made in the caller's top scope by
 * ::glecma_outcome_prepare (every dispatcher and entry calls it; it makes
 * only the handles not already valid). An entry writes its answer through
 * them, so it may open and close scopes of its own, and must leave the scope
 * stack as it found it. A descriptor output is prepared the same way
 * (::glecma_desc_prepare): its three handles hold undefined when unused.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_METHODS_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_METHODS_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/object.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- The three-way result ------------------------------------------------------- */

typedef enum {
  GLECMA_DONE = 0,     ///< Completed in C, with the answer.
  GLECMA_THREW = 1,    ///< Threw; the value is in the pending-exception root slot.
  GLECMA_DELEGATE = 2, ///< Delegated the remainder (see the file notes).
  GLECMA_PENDING = 3,  ///< A resumable native only: it made a call request (interp/interp.h) and returned at once.
} GLECMA_Completion;

/**
 * @brief The routine ids a delegate in the routine form names: each stands
 *   for the remainder of one operation, listed with its steps in
 *   documentation/design.md. ::GLECMA_ROUTINE_NONE is the call form. The
 *   interpreter's own list of routines takes this one over; until then a
 *   test-only table (tests/driver.h) carries its columns: id, name, arity,
 *   and the C routines that may return it.
 */
typedef enum {
  GLECMA_ROUTINE_NONE = 0,
  GLECMA_ROUTINE_CALL_SETTER,                  ///< (setter, receiver, value): call, discard, answer true.
  GLECMA_ROUTINE_ORDINARY_GET,                 ///< (O, P, Receiver): OrdinaryGet from its first step.
  GLECMA_ROUTINE_ORDINARY_GET_PARENT,          ///< (O, P, Receiver): OrdinaryGet from "Let parent be".
  GLECMA_ROUTINE_ORDINARY_HAS,                 ///< (O, P): OrdinaryHasProperty from its first step.
  GLECMA_ROUTINE_ORDINARY_HAS_PARENT,          ///< (O, P): OrdinaryHasProperty from "Let parent be".
  GLECMA_ROUTINE_ORDINARY_SET,                 ///< (O, P, V, Receiver): OrdinarySet from its first step.
  GLECMA_ROUTINE_ORDINARY_SET_PARENT,          ///< (O, P, V, Receiver): OrdinarySetWithOwnDescriptor step 1.a.
  GLECMA_ROUTINE_SET_RECEIVER,                 ///< (Receiver, P, V): OrdinarySetWithOwnDescriptor from step 2.c.
  GLECMA_ROUTINE_ORDINARY_DEFINE,              ///< (O, P, Desc): OrdinaryDefineOwnProperty from its first step.
  GLECMA_ROUTINE_ORDINARY_DEFINE_EXTENSIBLE,   ///< (O, P, Desc, current): from "Let extensible be".
  GLECMA_ROUTINE_ORDINARY_DELETE,              ///< (O, P): OrdinaryDelete from its first step.
  GLECMA_ROUTINE_SET_OR_THROW,                 ///< (O, P, V): Set with Throw true.
  GLECMA_ROUTINE_CREATE_DATA_PROPERTY_OR_THROW, ///< (O, P, V).
  GLECMA_ROUTINE_DEFINE_PROPERTY_OR_THROW,     ///< (O, P, Desc).
  GLECMA_ROUTINE_DELETE_PROPERTY_OR_THROW,     ///< (O, P).
  GLECMA_ROUTINE_HAS_OWN_PROPERTY,             ///< (O, P).
  GLECMA_ROUTINE_SET_INTEGRITY_LEVEL,          ///< (O, level): from its first step.
  GLECMA_ROUTINE_SET_INTEGRITY_LEVEL_KEYS,     ///< (O, level): from "Let keys be".
  GLECMA_ROUTINE_SET_INTEGRITY_LEVEL_AT,       ///< (O, level, keys, i, step): from key i.
  GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL,         ///< (O, level): from its first step.
  GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL_KEYS,    ///< (O, level): from "Let keys be".
  GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL_AT,      ///< (O, level, keys, i): from key i.
  GLECMA_ROUTINE_ENV_OP,                       ///< (env, op, N, V, flag, stage, carry): an object or global environment's operation, from the object operation `stage` names (src/env/env.h).
  GLECMA_ROUTINE_COUNT
} GLECMA_Routine;

/** @brief A routine id's name; NULL outside the list. */
GLECMA_INTERNAL_API const char * glecma_routine_name(uint32_t routine);

/** @brief SET_INTEGRITY_LEVEL_AT's `step`: where key i resumes. */
#define GLECMA_INTEGRITY_STEP_READ 0u     ///< From the key's [[GetOwnProperty]] (frozen) or its define (sealed).
#define GLECMA_INTEGRITY_STEP_DATA 1u     ///< Frozen: define { [[Configurable]]: false, [[Writable]]: false }.
#define GLECMA_INTEGRITY_STEP_ACCESSOR 2u ///< Frozen: define { [[Configurable]]: false }.

/** @brief An internal method's or an operation's answer. Zero-initialise
 *  one (::GLECMA_OUTCOME_INIT); the callee prepares it. */
typedef struct {
  GLECMA_Completion completion;
  uint32_t routine;        ///< DELEGATE: the routine, or ::GLECMA_ROUTINE_NONE for the call form.
  bool boolean;            ///< DONE: the answer of a method that answers a boolean.
  GLECMA_Handle value;     ///< DONE: the answer of one that answers a value. DELEGATE, call form: the callee.
  GLECMA_Handle receiver;  ///< DELEGATE, call form: the this value.
  GLECMA_Handle arguments; ///< DELEGATE: a slot array of the arguments, or undefined for none.
} GLECMA_Outcome;

#define GLECMA_OUTCOME_INIT {GLECMA_DONE, 0u, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE}

/** @brief Makes, in the top scope, each of the outcome's three handles that
 *  is not a valid handle, holding undefined; resets the completion to DONE.
 *  A refusal (::GLECMA_ERR_LIMIT naming `handles`) leaves the scope as it
 *  was. */
GLECMA_INTERNAL_API GLECMA_Result glecma_outcome_prepare(GLECMA_Agent * agent, GLECMA_Outcome * out,
    GLECMA_Failure * failure);

/** @brief As ::glecma_outcome_prepare, for a descriptor's three handles;
 *  the fields are cleared. */
GLECMA_INTERNAL_API GLECMA_Result glecma_desc_prepare(GLECMA_Agent * agent, GLECMA_PropertyDescriptor * desc,
    GLECMA_Failure * failure);

/* ---- The method table --------------------------------------------------------------- */

typedef GLECMA_Result (*GLECMA_GetPrototypeOfFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_SetPrototypeOfFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle proto,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_IsExtensibleFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_PreventExtensionsFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_GetOwnPropertyFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_DefineOwnPropertyFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_HasPropertyFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_GetFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_SetFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle value, GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_DeleteFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_OwnPropertyKeysFn)(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure);
/** `arguments` is a slot array, or ::GLECMA_NO_HANDLE for none. */
typedef GLECMA_Result (*GLECMA_CallFn)(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure);
typedef GLECMA_Result (*GLECMA_ConstructFn)(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle arguments,
    GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * failure);

/**
 * @brief An object type's method table: the eleven essential internal
 *   methods (clause 6.1.7.2, table 4) and [[Call]] and [[Construct]] (table
 *   5). Size-first, so an entry is added at the end. A registered table has
 *   every essential entry set (::glecma_methods_fill sets the unset ones to
 *   the Ordinary methods); an unset [[Call]] means not callable, an unset
 *   [[Construct]] not a constructor.
 */
typedef struct GLECMA_ObjectMethods {
  uint32_t size; ///< sizeof(GLECMA_ObjectMethods) as the table's author knew it.
  uint32_t reserved;
  GLECMA_GetPrototypeOfFn get_prototype_of;
  GLECMA_SetPrototypeOfFn set_prototype_of;
  GLECMA_IsExtensibleFn is_extensible;
  GLECMA_PreventExtensionsFn prevent_extensions;
  GLECMA_GetOwnPropertyFn get_own_property;
  GLECMA_DefineOwnPropertyFn define_own_property;
  GLECMA_HasPropertyFn has_property;
  GLECMA_GetFn get;
  GLECMA_SetFn set;
  GLECMA_DeleteFn delete_property;
  GLECMA_OwnPropertyKeysFn own_property_keys;
  GLECMA_CallFn call;
  GLECMA_ConstructFn construct;
} GLECMA_ObjectMethods;

/** @brief The ordinary object's table: every essential entry Ordinary, no
 *  [[Call]], no [[Construct]]. */
GLECMA_INTERNAL_API const GLECMA_ObjectMethods * glecma_ordinary_methods(void);

/**
 * @brief Sets every unset entry of the eleven essential internal methods to
 *   the engine's Ordinary method. [[Call]] and [[Construct]] are left as
 *   they are. It is the one fill a registration performs: the test-only
 *   registrations call it, and the host type registry will.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for NULL or a `size` other
 *   than this build's (the table is neither read nor written past its
 *   author's end).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_methods_fill(GLECMA_ObjectMethods * table);

/**
 * @brief Registers an object type with its method table (as
 *   ::glecma_object_type_register, which registers with the ordinary table).
 *   The table must outlive the agent and have every essential entry set.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for an unset essential entry or
 *   an identity already registered with another table; as
 *   ::glecma_object_type_register.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_type_register_methods(GLECMA_Agent * agent,
    const GLECMA_ObjectTypeIdentity * identity, const GLECMA_ObjectMethods * methods, uint32_t * out_type,
    GLECMA_Failure * failure);

/** @brief The method table of an object of this engine; NULL for anything
 *  else. */
GLECMA_INTERNAL_API const GLECMA_ObjectMethods * glecma_methods_of(const GLECMA_Agent * agent, GLECMA_Value object);

/** @brief IsCallable (clause 7.2.3) and IsConstructor (clause 7.2.4). */
GLECMA_INTERNAL_API bool glecma_is_callable(const GLECMA_Agent * agent, GLECMA_Value v);
GLECMA_INTERNAL_API bool glecma_is_constructor(const GLECMA_Agent * agent, GLECMA_Value v);

/* ---- Dispatch: O.[[Method]](...) -------------------------------------------------------- */

/**
 * @brief Each calls the object's own entry; where that entry is the Ordinary
 *   [[Get]], [[Set]] or [[HasProperty]], the answer may come from the fast
 *   path first (object/object.h). ::GLECMA_ERR_INVALID for an
 *   object that is not this engine's, a key that is not a property key, or a
 *   NULL output. [[Call]] and [[Construct]] are dispatched by the call seam
 *   (call/call.h), never from the object model.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_get_prototype_of(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_set_prototype_of(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle proto, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_is_extensible(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_prevent_extensions(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_has_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle value, GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_delete(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_obj_own_property_keys(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/* ---- The Ordinary methods (clause 10.1), for an exotic type's unchanged cases ---------- */

GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_get_prototype_of(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_set_prototype_of(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle proto, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_is_extensible(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_prevent_extensions(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_has_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle value, GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_delete_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Outcome * out, GLECMA_Failure * failure);

/**
 * @brief ValidateAndApplyPropertyDescriptor (clause 10.1.6.3) with a current
 *   descriptor a type's [[GetOwnProperty]] reported (NULL for undefined) and
 *   its extensibility: validated against them, applied to the object's
 *   storage. What ORDINARY_DEFINE_EXTENSIBLE's performer finishes with.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_validate_and_apply(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, bool extensible, const GLECMA_PropertyDescriptor * desc,
    const GLECMA_PropertyDescriptor * current, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief OrdinaryDelete's step 3.a: removes the own property from the
 *  object's storage whatever its attributes, once the object's
 *  [[GetOwnProperty]] reported it configurable; nothing for a key the
 *  storage lacks. What ORDINARY_DELETE's performer finishes with. */
GLECMA_INTERNAL_API GLECMA_Result glecma_object_remove_own_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Failure * failure);

/** @brief OrdinarySetWithOwnDescriptor (clause 10.1.9.2) from step 2.b, the
 *  own descriptor having been a writable data one: what SET_RECEIVER's
 *  performer resumes. */
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_set_receiver(GLECMA_Agent * agent, GLECMA_Handle key,
    GLECMA_Handle value, GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_ordinary_own_property_keys(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/* ---- Making outcomes -------------------------------------------------------------------- */

/** @brief DONE with a boolean. Never fails. */
GLECMA_INTERNAL_API GLECMA_Result glecma_done_boolean(GLECMA_Outcome * out, bool answer, GLECMA_Failure * failure);
/** @brief DONE with the value, written through the outcome's handle. */
GLECMA_INTERNAL_API GLECMA_Result glecma_done_value(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Value value,
    GLECMA_Failure * failure);
/** @brief DELEGATE in the call form: the callee, the receiver, and a slot
 *  array of the `n` arguments (undefined for none). A GC point when n > 0. */
GLECMA_INTERNAL_API GLECMA_Result glecma_delegate_call(GLECMA_Agent * agent, GLECMA_Outcome * out,
    GLECMA_Handle callee, GLECMA_Handle receiver, uint32_t n, const GLECMA_Handle * arguments,
    GLECMA_Failure * failure);
/**
 * @brief DELEGATE in the routine form: a slot array of `n` arguments, each
 *   the word in `handles[i]`, or `immediates[i]` (a word that is no
 *   reference: a Number, a Boolean, undefined) where the handle is
 *   ::GLECMA_NO_HANDLE. A GC point; a refusal leaves the scope as it was.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_delegate_routine(GLECMA_Agent * agent, GLECMA_Outcome * out,
    GLECMA_Routine routine, uint32_t n, const GLECMA_Handle * handles, const GLECMA_Value * immediates,
    GLECMA_Failure * failure);
/** @brief THREW with `value` placed in the pending-exception slot. Not a GC
 *  point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_threw(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Value value,
    GLECMA_Failure * failure);
/** @brief THREW a new TypeError with `message`. Its allocation is a GC point;
 *  refused, it is the operation's refusal. */
GLECMA_INTERNAL_API GLECMA_Result glecma_throw_type_error(GLECMA_Agent * agent, GLECMA_Outcome * out,
    const char * message, GLECMA_Failure * failure);

/* ---- Operations on objects (clause 7.3) ---------------------------------------------------- */

/** @brief Get (clause 7.3.2): O.[[Get]](P, O). */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure);
/** @brief Set (clause 7.3.4): with `throw_on_false`, a false answer is a
 *  TypeError, and a delegating [[Set]] delegates SET_OR_THROW. */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle value, bool throw_on_false, GLECMA_Outcome * out, GLECMA_Failure * failure);
/** @brief CreateDataProperty (clause 7.3.5). */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_create_data_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure);
/** @brief CreateDataPropertyOrThrow (clause 7.3.6). */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_create_data_property_or_throw(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure);
/** @brief DefinePropertyOrThrow (clause 7.3.8). */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_define_property_or_throw(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure);
/** @brief DeletePropertyOrThrow (clause 7.3.9). */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_delete_property_or_throw(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Outcome * out, GLECMA_Failure * failure);
/** @brief HasProperty (clause 7.3.11). */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_has_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Outcome * out, GLECMA_Failure * failure);
/** @brief HasOwnProperty (clause 7.3.12). */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_has_own_property(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle key, GLECMA_Outcome * out, GLECMA_Failure * failure);
/** @brief SetIntegrityLevel (clause 7.3.15). */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_set_integrity_level(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_IntegrityLevel level, GLECMA_Outcome * out, GLECMA_Failure * failure);
/** @brief TestIntegrityLevel (clause 7.3.16). */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_test_integrity_level(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_IntegrityLevel level, GLECMA_Outcome * out, GLECMA_Failure * failure);
/**
 * @brief The remainder of SetIntegrityLevel and TestIntegrityLevel from key
 *   `index` of `keys` (a slot array) at `step` (SET_INTEGRITY_LEVEL_AT's;
 *   TEST ignores it): what the routines resume, and what the operations
 *   themselves run once the keys are known.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_op_set_integrity_level_from(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_IntegrityLevel level, GLECMA_Handle keys, uint32_t index, uint32_t step, GLECMA_Outcome * out,
    GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_op_test_integrity_level_from(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_IntegrityLevel level, GLECMA_Handle keys, uint32_t index, GLECMA_Outcome * out, GLECMA_Failure * failure);

/* ---- Descriptors (clause 6.2.6) ---------------------------------------------------------------- */

/** @brief IsAccessorDescriptor, IsDataDescriptor, IsGenericDescriptor
 *  (clauses 6.2.6.1 to 6.2.6.3). */
GLECMA_INTERNAL_API bool glecma_desc_is_accessor(const GLECMA_PropertyDescriptor * desc);
GLECMA_INTERNAL_API bool glecma_desc_is_data(const GLECMA_PropertyDescriptor * desc);
GLECMA_INTERNAL_API bool glecma_desc_is_generic(const GLECMA_PropertyDescriptor * desc);

/**
 * @brief FromPropertyDescriptor (clause 6.2.6.4): an ordinary object whose
 *   prototype is `proto` (the realm's %Object.prototype% from story 7; null
 *   before it) with a data property per field, in the clause's order. A
 *   handle in the top scope.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_from_property_descriptor(GLECMA_Agent * agent,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Handle proto, GLECMA_Handle * out_object,
    GLECMA_Failure * failure);

/**
 * @brief The field logic of ToPropertyDescriptor (clause 6.2.6.5, steps 13
 *   to 16) on a descriptor whose fields were read: a getter or setter that is
 *   neither callable nor undefined, or accessor fields with data fields, is a
 *   TypeError. Reading the fields from an object runs script, and is M3 s3's
 *   fast path and M3 s3a's routine.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_to_property_descriptor_fields(GLECMA_Agent * agent,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief CompletePropertyDescriptor (clause 6.2.6.6), in place; the value,
 *  getter and setter it adds are ::GLECMA_NO_HANDLE, which reads as
 *  undefined. */
GLECMA_INTERNAL_API void glecma_complete_property_descriptor(GLECMA_PropertyDescriptor * desc);

/**
 * @brief IsCompatiblePropertyDescriptor (clause 10.1.6.2):
 *   ValidateAndApplyPropertyDescriptor with no object. `current` NULL is
 *   undefined. Exported for Proxy's invariants (M4 s3). Never allocates.
 */
GLECMA_INTERNAL_API bool glecma_is_compatible_property_descriptor(const GLECMA_Agent * agent, bool extensible,
    const GLECMA_PropertyDescriptor * desc, const GLECMA_PropertyDescriptor * current);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_METHODS_H */
