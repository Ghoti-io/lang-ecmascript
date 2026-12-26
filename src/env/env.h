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
 * Environment Records (clause 9.1) and PrivateEnvironment Records (clause
 * 9.2) as heap types, reachable both by name and by a slot index handed out
 * earlier. Never installed.
 *
 * **The five records.** Declarative, function, module, object and global
 * environments are five heap types, each a header (the outer environment and
 * the words its kind needs) and, for a record that holds bindings itself, a
 * binding table: a heap object of entries of four words (the name, the
 * value, the flags, and an auxiliary word) with a hash index over the names.
 * A function environment is a declarative one with `this` state, the
 * function object, NewTarget and the home object; a module environment is a
 * declarative one whose bindings may be indirect; an object environment holds
 * its binding object and the with flag; a global environment is the composite
 * of an object record, a declarative record and the global this value. The
 * 17th edition has no [[VarNames]] list, so the global record keeps none.
 *
 * **Slots.** A binding made by name has an index in its record, which never
 * changes while the binding exists: a table grows by copying its entries in
 * order, and a deleted binding's index is reused only by a later binding
 * (deletion is only of bindings made deletable, which are reached by name).
 * Code that resolved a name to an index once (M3 s3) reads and writes by it
 * with ::glecma_env_slot_get and its relatives; `eval` and `with` reach the
 * same bindings by name. Nothing in a record refers to a guest-stack slot.
 *
 * **The uninitialized binding** is the sentinel ::GLECMA_UNINITIALIZED, which
 * no script value equals. Reading one is a ReferenceError in every kind, and
 * the sentinel is never returned: a read that finds it throws.
 *
 * **Results.** Every operation answers with a ::GLECMA_Outcome (object/methods.h):
 * ::GLECMA_DONE with the answer (a boolean in `boolean`, a value in `value`;
 * the operations whose answer is unused answer true), ::GLECMA_THREW with
 * the thrown value in the agent's pending-exception slot, or, for the
 * operations that read or write the properties of an object (the object
 * record's, and the global record's through it), ::GLECMA_DELEGATE. A
 * delegate is returned in the routine form, before the step it stands for
 * has any effect, and names the routine that performs the remainder (listed
 * with its steps in documentation/design.md). The host-level refusals stay
 * results of their own (::GLECMA_ERR_LIMIT naming `environment_bindings`,
 * `object_properties` or `memory`, ::GLECMA_ERR_OOM, ::GLECMA_ERR_INVALID),
 * with nothing changed.
 *
 * **Names.** A binding's name is a String; it is held as the atom of its
 * code units, so two names are the same exactly when their words are equal.
 * A name that is not an atom yet is made one.
 */

#ifndef GHOTI_IO_GLECMA_SRC_ENV_ENV_H
#define GHOTI_IO_GLECMA_SRC_ENV_ENV_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/methods.h"

#include <ghoti.io/runtime-heap/type.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The five kinds of Environment Record. */
typedef enum {
  GLECMA_ENV_DECLARATIVE = 0,
  GLECMA_ENV_FUNCTION,
  GLECMA_ENV_MODULE,
  GLECMA_ENV_OBJECT,
  GLECMA_ENV_GLOBAL,
  GLECMA_ENV_KIND_COUNT
} GLECMA_EnvKind;

/** @brief A kind's stable name ("declarative", ...); NULL outside the list. */
GLECMA_INTERNAL_API const char * glecma_env_kind_name(GLECMA_EnvKind kind);

/** @brief The heap type of an environment of `kind`, and the private
 *  environment's, for the type gate and the tests (a binding table is a
 *  dictionary). */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_env_type(GLECMA_EnvKind kind);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_private_env_type(void);

/** @brief Whether a word is an Environment Record of this agent, and its
 *  kind. */
GLECMA_INTERNAL_API bool glecma_value_is_env(const GLECMA_Agent * agent, GLECMA_Value v, GLECMA_EnvKind * out_kind);

/** @brief Whether a word is a PrivateEnvironment Record of this agent. */
GLECMA_INTERNAL_API bool glecma_value_is_private_env(const GLECMA_Agent * agent, GLECMA_Value v);

/**
 * @brief What the routine ::GLECMA_ROUTINE_ENV_OP names: an operation of an
 *   object record or a global record, which is the one place an environment
 *   operation can delegate (a binding object may be exotic). The routine's
 *   seven arguments are (env, op, N, V, flag, stage, carry): `stage` counts the
 *   object operations the operation made before the one that delegated (each
 *   a read, or an effect already made), `flag` is `D`, `S` or the like, and
 *   `carry` the one value a later stage needs (the unscopables object; the
 *   boolean a stage found). The performer runs the remainder from the
 *   operation `stage` names, performing each object operation to completion,
 *   and its result is the operation's. The steps of each, by stage, are in
 *   documentation/design.md ("Environments").
 */
typedef enum {
  GLECMA_ENV_OP_OBJ_HAS = 0,       ///< Object record HasBinding: 0 HasProperty, 1 Get(@@unscopables), 2 Get(unscopables, N).
  GLECMA_ENV_OP_OBJ_SET,           ///< SetMutableBinding (and InitializeBinding): 0 HasProperty, 1 Set.
  GLECMA_ENV_OP_OBJ_GET,           ///< GetBindingValue: 0 HasProperty, 1 Get.
  GLECMA_ENV_OP_OBJ_DELETE,        ///< DeleteBinding: 0 [[Delete]].
  GLECMA_ENV_OP_OBJ_CREATE_MUTABLE, ///< CreateMutableBinding: 0 DefinePropertyOrThrow.
  GLECMA_ENV_OP_GLOBAL_DELETE,     ///< Global DeleteBinding: 0 HasOwnProperty, 1 [[Delete]].
  GLECMA_ENV_OP_GLOBAL_HAS_RESTRICTED, ///< HasRestrictedGlobalProperty: 0 [[GetOwnProperty]].
  GLECMA_ENV_OP_GLOBAL_CAN_VAR,    ///< CanDeclareGlobalVar: 0 HasOwnProperty, 1 IsExtensible.
  GLECMA_ENV_OP_GLOBAL_CAN_FUNCTION, ///< CanDeclareGlobalFunction: 0 [[GetOwnProperty]], 1 IsExtensible.
  GLECMA_ENV_OP_GLOBAL_CREATE_VAR, ///< CreateGlobalVarBinding: 0 HasOwnProperty, 1 IsExtensible, 2 DefinePropertyOrThrow, 3 HasProperty, 4 Set.
  GLECMA_ENV_OP_GLOBAL_CREATE_FUNCTION, ///< CreateGlobalFunctionBinding: 0 [[GetOwnProperty]], 1 DefinePropertyOrThrow, 2 Set.
  GLECMA_ENV_OP_COUNT
} GLECMA_EnvOp;

/** @brief The binding object of an object record, or of a global record's
 *  object record, in a new handle, and whether it is a `with` record. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_binding_object(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle * out_object, bool * out_with, GLECMA_Failure * failure);

/* ---- Making records (clause 9.1.2) ---------------------------------------------------- */

/**
 * @brief NewDeclarativeEnvironment (clause 9.1.2.2): an environment with no
 *   bindings whose outer is the environment in `outer`, or null for
 *   ::GLECMA_NO_HANDLE or a handle holding null. A handle in the top scope.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for an outer that is neither an
 *   environment nor null, or no open scope; ::GLECMA_ERR_LIMIT naming
 *   `handles` or `memory`; ::GLECMA_ERR_OOM. A refusal changes nothing.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_new_declarative(GLECMA_Agent * agent, GLECMA_Handle outer,
    GLECMA_Handle * out_env, GLECMA_Failure * failure);

/**
 * @brief NewFunctionEnvironment (clause 9.1.2.4): for the invocation of
 *   `function` with `new_target` (::GLECMA_NO_HANDLE for undefined). The
 *   `this` status is lexical for an arrow function (`lexical_this`) and
 *   uninitialized otherwise. `home` is the function's [[HomeObject]], or no
 *   handle for undefined (it is fixed at the function's creation, so the
 *   record keeps it for HasSuperBinding and GetSuperBase).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_new_function(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle new_target, bool lexical_this, GLECMA_Handle home, GLECMA_Handle outer, GLECMA_Handle * out_env,
    GLECMA_Failure * failure);

/** @brief NewModuleEnvironment (clause 9.1.2.6). */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_new_module(GLECMA_Agent * agent, GLECMA_Handle outer,
    GLECMA_Handle * out_env, GLECMA_Failure * failure);

/** @brief NewObjectEnvironment (clause 9.1.2.3): `binding_object` must hold an
 *  object. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_new_object(GLECMA_Agent * agent, GLECMA_Handle binding_object,
    bool is_with, GLECMA_Handle outer, GLECMA_Handle * out_env, GLECMA_Failure * failure);

/** @brief NewGlobalEnvironment (clause 9.1.2.5): an object record on
 *  `global_object`, an empty declarative record, `this_value` (an object) as
 *  the global this value, and a null outer. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_new_global(GLECMA_Agent * agent, GLECMA_Handle global_object,
    GLECMA_Handle this_value, GLECMA_Handle * out_env, GLECMA_Failure * failure);

/** @name Marks of an environment record, which EvalDeclarationInstantiation reads (clause 19.2.1.3). */
///@{
#define GLECMA_ENV_MARK_VAR 0x1u   ///< A function's VariableEnvironment: where a sloppy direct eval's variables go.
#define GLECMA_ENV_MARK_CATCH 0x2u ///< A Catch clause's environment, which a `var` of the same name passes (Annex B.3.4).
///@}

/** @brief Sets an environment record's marks. */
GLECMA_INTERNAL_API void glecma_env_set_marks(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t marks);

/** @brief The marks of the environment record `v`; 0 for anything else. */
GLECMA_INTERNAL_API uint32_t glecma_env_marks(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief Marks the binding `name` of a declarative-like record as a `let`, `const` or `class` declaration's
 *  (::GLECMA_BINDING_LEXICAL); nothing when the record has no such binding. */
GLECMA_INTERNAL_API void glecma_env_mark_lexical(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name);

/** @brief The [[OuterEnv]] of the environment `env`, as a word read now; undefined when it is none. Nothing is refused. */
GLECMA_INTERNAL_API GLECMA_Value glecma_env_outer_word(const GLECMA_Agent * agent, GLECMA_Value env);

/** @brief The environment's [[OuterEnv]] (null for none), in a new handle. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_outer(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out_outer,
    GLECMA_Failure * failure);

/* ---- The operations common to every kind -------------------------------------------------- */

/** @brief HasBinding (clauses 9.1.1.1.1, 9.1.1.2.1, 9.1.1.4.1): `boolean`. The
 *  object record's may throw or delegate. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_has_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief CreateMutableBinding (clauses 9.1.1.1.2, 9.1.1.2.2, 9.1.1.4.2): an
 *  uninitialized mutable binding, deletable when `deletable`. A name the record
 *  already has is ::GLECMA_ERR_INVALID for a declarative-like record (the
 *  clause asserts it) and a TypeError for the global record. Answers true. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_create_mutable_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, bool deletable, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief Creates every lexical binding named in `names`, a slot array of (atom, whether it is a const) pairs, or none
 *  of them: a refusal changes nothing. No name may be bound already. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_create_lexical_bindings(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle names, GLECMA_Failure * failure);

/** @brief CreateImmutableBinding (clauses 9.1.1.1.3, 9.1.1.4.3): an
 *  uninitialized immutable binding, strict when `strict`. The object record's
 *  is never used by the specification: ::GLECMA_ERR_INVALID. Answers true. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_create_immutable_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, bool strict, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief InitializeBinding (clauses 9.1.1.1.4, 9.1.1.2.4, 9.1.1.4.4). The
 *  clause asserts an uninitialized binding exists; a record that has none
 *  for `name`, or whose binding is initialized, is ::GLECMA_ERR_INVALID. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_initialize_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief SetMutableBinding (clauses 9.1.1.1.5, 9.1.1.2.5, 9.1.1.4.5):
 *  answers true. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_set_mutable_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, GLECMA_Handle value, bool strict, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief GetBindingValue (clauses 9.1.1.1.6, 9.1.1.2.6, 9.1.1.4.6, 9.1.1.5.1):
 *  `value`. A declarative-like record that has no binding for `name` is
 *  ::GLECMA_ERR_INVALID (the clause asserts one). */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_get_binding_value(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, bool strict, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief DeleteBinding (clauses 9.1.1.1.7, 9.1.1.2.7, 9.1.1.4.7): `boolean`.
 *  A module record's is never used by the specification:
 *  ::GLECMA_ERR_INVALID. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_delete_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief HasThisBinding (clauses 9.1.1.1.8, 9.1.1.2.8, 9.1.1.3.2, 9.1.1.4.8,
 *  9.1.1.5.3): `boolean`. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_has_this_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief HasSuperBinding (clauses 9.1.1.1.9, 9.1.1.2.9, 9.1.1.3.3,
 *  9.1.1.4.9): `boolean`. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_has_super_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief WithBaseObject (clauses 9.1.1.1.10, 9.1.1.2.10, 9.1.1.4.10):
 *  `value`, the binding object of a with record or undefined. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_with_base_object(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief GetThisBinding (clauses 9.1.1.3.4, 9.1.1.4.11, 9.1.1.5.4): `value`.
 *  A declarative or object record's is never used: ::GLECMA_ERR_INVALID. A
 *  function record whose this is lexical is ::GLECMA_ERR_INVALID (the clause
 *  asserts otherwise). */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_get_this_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/* ---- Function environments (clause 9.1.1.3) -------------------------------------------- */

/** @brief BindThisValue (clause 9.1.1.3.1): answers true; a ReferenceError
 *  when already initialized; ::GLECMA_ERR_INVALID for a lexical this. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_bind_this_value(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief GetSuperBase (clause 9.1.1.3.5): `value`, the home object's
 *  prototype or undefined. The home object's [[GetPrototypeOf]] may delegate
 *  (a routine of the object model's). */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_get_super_base(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief The function record's function object, NewTarget and home object,
 *  each in a new handle (undefined when none). */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_function_object(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle * out_function, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_env_new_target(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle * out_new_target, GLECMA_Failure * failure);

/** @brief The [[ThisBindingStatus]] of a function record. */
typedef enum {
  GLECMA_THIS_LEXICAL = 0,
  GLECMA_THIS_INITIALIZED = 1,
  GLECMA_THIS_UNINITIALIZED = 2
} GLECMA_ThisStatus;
GLECMA_INTERNAL_API GLECMA_ThisStatus glecma_env_this_status(const GLECMA_Agent * agent, GLECMA_Handle env);

/* ---- Module environments (clause 9.1.1.5) ---------------------------------------------- */

/**
 * @brief CreateImportBinding (clause 9.1.1.5.5): an initialized immutable
 *   indirect binding of `name` to the binding `target_name` of the module
 *   environment `target` (or no handle when the exporting module's
 *   environment does not exist yet: a read then is a ReferenceError). With a target, it must have a
 *   direct binding for `target_name`, whose slot the import resolves to, so a
 *   read follows the target's live slot.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a record that is not a module
 *   record, a name it already has, or a target that is not a module record
 *   with a direct binding of that name; ::GLECMA_ERR_LIMIT naming
 *   `environment_bindings`.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_create_import_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, GLECMA_Handle target, GLECMA_Handle target_name, GLECMA_Failure * failure);

/* ---- Global environments (clause 9.1.1.4) ------------------------------------------------ */

/** @brief The global record's object record, declarative record and global this
 *  value, each in a new handle. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_global_object_record(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle * out_record, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_env_global_declarative_record(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle * out_record, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_env_global_this_value(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle * out_this, GLECMA_Failure * failure);

/** @brief HasLexicalDeclaration (clause 9.1.1.4.12): the declarative record's
 *  HasBinding, which cannot throw or delegate. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_has_lexical_declaration(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, bool * out_has, GLECMA_Failure * failure);

/** @brief HasRestrictedGlobalProperty (clause 9.1.1.4.13): `boolean`. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_has_restricted_global_property(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief CanDeclareGlobalVar (clause 9.1.1.4.14): `boolean`. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_can_declare_global_var(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief CanDeclareGlobalFunction (clause 9.1.1.4.15): `boolean`. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_can_declare_global_function(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief CreateGlobalVarBinding (clause 9.1.1.4.16): answers true. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_create_global_var_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, bool deletable, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief CreateGlobalFunctionBinding (clause 9.1.1.4.17): answers true. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_create_global_function_binding(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, GLECMA_Handle value, bool deletable, GLECMA_Outcome * out, GLECMA_Failure * failure);

/* ---- Slots: bindings reached by a resolved index ------------------------------------------ */

/** @brief The live bindings of a declarative, function, module or global
 *  record's table (the global record's is its declarative record's), and the
 *  indexes in use: an index is below this count plus the deleted ones. */
GLECMA_INTERNAL_API uint32_t glecma_env_binding_count(const GLECMA_Agent * agent, GLECMA_Handle env);

/**
 * @brief The index of the binding `name` of a declarative, function or module
 *   record (a global record's declarative record), or `*out_found` false.
 *   Never fails for a name that is an atom; another string is made the atom of
 *   its units first.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_find_slot(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    bool * out_found, uint32_t * out_slot, GLECMA_Failure * failure);

/** @brief The name of the binding at `slot` (an atom, in a new handle);
 *  ::GLECMA_ERR_INVALID for an index that holds no binding. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_slot_name(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t slot,
    GLECMA_Handle * out_name, GLECMA_Failure * failure);

/** @brief GetBindingValue by index (a ReferenceError for an uninitialized
 *  binding, an indirect binding followed to its target's slot): `value`. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_slot_get(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t slot,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief InitializeBinding by index. */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_slot_initialize(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t slot,
    GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief SetMutableBinding by index, for a binding that exists (steps 2 to 5
 *  of the clause). */
GLECMA_INTERNAL_API GLECMA_Result glecma_env_slot_set(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t slot,
    GLECMA_Handle value, bool strict, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief Whether the binding at `slot` exists and is initialized, and its
 *  flags: for the inspection a debugger makes without running anything. */
#define GLECMA_BINDING_MUTABLE 0x1u
#define GLECMA_BINDING_STRICT 0x2u
#define GLECMA_BINDING_DELETABLE 0x4u
#define GLECMA_BINDING_LEXICAL 0x10u ///< A lexical declaration's: a sloppy eval may not declare a var over it.
#define GLECMA_BINDING_INDIRECT 0x8u
GLECMA_INTERNAL_API bool glecma_env_slot_info(const GLECMA_Agent * agent, GLECMA_Handle env, uint32_t slot,
    bool * out_initialized, uint32_t * out_flags);

/** @brief The environments' count of `environment_bindings` refusals is the
 *  option's; the table's capacity now, for the tests of growth. */
GLECMA_INTERNAL_API uint32_t glecma_env_table_capacity(const GLECMA_Agent * agent, GLECMA_Handle env);

/* ---- The validity cell of a global binding ---------------------------------------------- */

/**
 * @brief A cell valid while the global binding `name` has not been
 *   reassigned (cells.def, GLOBAL_BINDING): for a binding of the declarative
 *   record, until SetMutableBinding changes it after its initialization or
 *   DeleteBinding removes it; for a binding of the object record (an own
 *   data property of the global object), until the property is defined,
 *   deleted or written by any route. The initialization of a declarative
 *   binding does not invalidate it. `*out_cell` is a handle in the top
 *   scope, or no handle when the name has no binding that can carry one (none
 *   at all, or an accessor property).
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `handles` or `memory`;
 *   ::GLECMA_ERR_OOM; ::GLECMA_ERR_INVALID for an environment that is not a
 *   global record.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_global_binding_cell(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle name, GLECMA_Handle * out_cell, GLECMA_Failure * failure);

/* ---- PrivateEnvironment Records (clause 9.2) -------------------------------------------- */

/** @brief NewPrivateEnvironment (clause 9.2.1.1): an empty record whose outer
 *  is `outer` (a private environment, or no handle for null). */
GLECMA_INTERNAL_API GLECMA_Result glecma_private_env_new(GLECMA_Agent * agent, GLECMA_Handle outer,
    GLECMA_Handle * out_env, GLECMA_Failure * failure);

/** @brief Adds a private name to the record's [[Names]] (the class definition
 *  evaluation step that makes them). ::GLECMA_ERR_INVALID for a value that is
 *  not a private name, or a description the record already has. */
GLECMA_INTERNAL_API GLECMA_Result glecma_private_env_add(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Failure * failure);

/** @brief ResolvePrivateIdentifier (clause 9.2.1.2): the private name whose
 *  description is `identifier` in the record or the nearest outer one that has
 *  it, in a new handle; ::GLECMA_ERR_INVALID when none does (an early error
 *  prevents it). */
GLECMA_INTERNAL_API GLECMA_Result glecma_private_env_resolve(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle identifier, GLECMA_Handle * out_name, GLECMA_Failure * failure);

/** @brief The record's outer, and how many names it holds. */
GLECMA_INTERNAL_API GLECMA_Result glecma_private_env_outer(GLECMA_Agent * agent, GLECMA_Handle env,
    GLECMA_Handle * out_outer, GLECMA_Failure * failure);
GLECMA_INTERNAL_API uint32_t glecma_private_env_count(const GLECMA_Agent * agent, GLECMA_Handle env);

/** @brief What a read of the binding `atom` of the global environment `env` (clause 9.1.1.4) answers where no handle, no
 *  script and no throw is needed: an initialized lexical binding, or a data property the global object or its chain has.
 *  False with nothing done for anything else, and with slow paths only. No allocation and no GC point. */
GLECMA_INTERNAL_API bool glecma_env_fast_global_load(const GLECMA_Agent * agent, GLECMA_Value env, GLECMA_Value atom,
    GLECMA_Value * out_value);

/** @brief As ::glecma_env_fast_global_load for an assignment: a mutable, initialized lexical binding, or an own writable
 *  data property of the global object. */
GLECMA_INTERNAL_API bool glecma_env_fast_global_store(GLECMA_Agent * agent, GLECMA_Value env, GLECMA_Value atom,
    GLECMA_Value value);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_ENV_ENV_H */
