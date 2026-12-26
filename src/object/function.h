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
 * The engine's own object brands that are not ordinary: the native function
 * and the error object. Never installed.
 *
 * **A native function** is a built-in function object (clause 10.3) whose
 * steps are C: an object of the ordinary layout whose tail holds its
 * validity cell and its entry, a pointer to a ::GLECMA_Native. The entry is
 * that one field, read at every call by the call seam (`src/call/`), which
 * keeps no copy; swapping it invalidates the function's NATIVE_ENTRY cell and
 * reports it (cells.def). Nothing here calls an entry.
 *
 * **An error object** is minimal until story 7's intrinsics: an object with
 * [[ErrorData]] (its brand), the kind it was made as, and a "message" own
 * data property when made with a message (clause 20.5.1.1, step 3).
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_FUNCTION_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_FUNCTION_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/methods.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief A native's steps: called by the call seam with the function, the
 *   this value and a slot array of the arguments (undefined for none), with a
 *   prepared outcome. It answers as an internal method does: DONE with the
 *   return value, THREW, or DELEGATE.
 */
typedef GLECMA_Result (*GLECMA_NativeFn)(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief A native entry: its steps and the "name" and "length" its
 *  functions get. Must outlive every function that holds it. */
typedef struct GLECMA_Native {
  uint32_t size; ///< sizeof(GLECMA_Native).
  uint32_t length;
  const char * name; ///< Latin-1.
  GLECMA_NativeFn fn;
} GLECMA_Native;

/**
 * @brief Registers a native entry under an id the host chooses, so that a heap
 *   image can name the entry and a restore find it again: an image holds no
 *   address (the entry is a pointer into the host's own image, which differs
 *   from one process to the next).
 *
 * An id is non-zero and names one entry for the life of the agent; the entry
 * has one id. Registering the same id with the same entry again is a no-op.
 * A function made over an entry that has no id is made and works, and a heap
 * image that holds it is refused.
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a NULL agent or entry, an entry
 *   that is not complete, a zero id, an id with another entry or an entry with
 *   another id (nothing changes); ::GLECMA_ERR_LIMIT naming `memory`;
 *   ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_native_register(GLECMA_Agent * agent, uint32_t id,
    const GLECMA_Native * entry, GLECMA_Failure * failure);

/** @brief Registers the native function and error object types (ordinals 1
 *  and 2); the agent's attach does it, and it is idempotent. */
GLECMA_INTERNAL_API GLECMA_Result glecma_function_types_register(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief The ids with this bit set are the engine's own: its entries (such as
 *  the realm's %Function.prototype%) are registered under them when an agent
 *  attaches, so that an image of a heap that holds them names them, and a host
 *  registering an id with the bit set is refused. */
#define GLECMA_NATIVE_ID_ENGINE UINT32_C(0x80000000)

/** @brief Registers an entry of the engine's own under
 *  `GLECMA_NATIVE_ID_ENGINE | index` (index non-zero and below the bit); as
 *  ::glecma_native_register otherwise. */
GLECMA_INTERNAL_API GLECMA_Result glecma_native_register_engine(GLECMA_Agent * agent, uint32_t index,
    const GLECMA_Native * entry, GLECMA_Failure * failure);

/** @brief The entry registered under an id; NULL for an id never registered
 *  (and for zero). */
GLECMA_INTERNAL_API const GLECMA_Native * glecma_native_by_id(const GLECMA_Agent * agent, uint32_t id);

/** @brief The id an entry was registered under; zero for an entry never
 *  registered (and for NULL). */
GLECMA_INTERNAL_API uint32_t glecma_native_id_of(const GLECMA_Agent * agent, const GLECMA_Native * entry);

/**
 * @brief CreateBuiltinFunction (clause 10.3.4) for a native entry: a native
 *   function whose prototype is the object in `proto` (null for none; the
 *   realm's %Function.prototype% from story 7), with "length" and then
 *   "name" (each non-writable, non-enumerable, configurable), and a valid
 *   NATIVE_ENTRY cell. A handle in the top scope.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_native_function_new(GLECMA_Agent * agent, const GLECMA_Native * entry,
    GLECMA_Handle proto, GLECMA_Handle * out_function, GLECMA_Failure * failure);

/** @brief As ::glecma_native_function_new for a built-in constructor: the function also has [[Construct]], which the
 *  built-ins' own routine answers (src/builtins/builtins.h). */
GLECMA_INTERNAL_API GLECMA_Result glecma_native_constructor_new(GLECMA_Agent * agent, const GLECMA_Native * entry,
    GLECMA_Handle proto, GLECMA_Handle * out_function, GLECMA_Failure * failure);

/** @brief Whether a value is a native function of this agent. */
GLECMA_INTERNAL_API bool glecma_value_is_native_function(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief Whether `v` is a function of bytecode (::glecma_script_function_new). Its [[Call]] is the interpreter's:
 *  ::glecma_obj_call answers it as a call-form delegate. */
GLECMA_INTERNAL_API bool glecma_value_is_script_function(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief A function's [[Realm]] as a word: a script function's evaluation's, a native function's own; undefined for
 *  anything else and for a native made while no realm was current. Plain C. GetFunctionRealm (clause 7.3.24), which
 *  also looks through bound functions and proxies, is glecma_get_function_realm (builtins/builtins.h). */
GLECMA_INTERNAL_API GLECMA_Value glecma_function_realm_word(const GLECMA_Agent * agent, GLECMA_Value function);

/** @brief Gives a native function just made, which no script has seen, another [[Realm]] than the one current when it was
 *  made (CreateBuiltinFunction's `realm` argument, clause 10.3.4). Plain C. */
GLECMA_INTERNAL_API void glecma_native_function_set_realm(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle realm);

/** @brief GetFunctionRealm (clause 7.3.24) of a callable: through bound functions and proxies to the function's own
 *  [[Realm]], else the current realm. `out_revoked` is set for a revoked proxy on the way, where the caller throws a
 *  TypeError. Plain C. */
GLECMA_INTERNAL_API GLECMA_Value glecma_get_function_realm(const GLECMA_Agent * agent, GLECMA_Value function,
    bool * out_revoked);

/** @brief The entry a native function's field holds now; NULL for anything
 *  else. */
GLECMA_INTERNAL_API const GLECMA_Native * glecma_native_entry(const GLECMA_Agent * agent, GLECMA_Value function);

/**
 * @brief Stores a new entry in the function's field, then invalidates its
 *   NATIVE_ENTRY cell and reports it through the invalidation hook (store
 *   ENTRY_SWAPPED). Not a GC point.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a handle that is not a
 *   native function or a NULL entry (nothing changed).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_native_swap_entry(GLECMA_Agent * agent, GLECMA_Handle function,
    const GLECMA_Native * entry, GLECMA_Failure * failure);

/** @brief The function's valid NATIVE_ENTRY cell, a new one when the last
 *  was invalidated; a handle in the top scope. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_native_cell(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle * out_cell, GLECMA_Failure * failure);

/** @brief The native error kinds (clause 20.5.5) and Error itself. */
/**
 * @brief A function of bytecode: an ordinary object holding its evaluation
 *   record and its ordinal, and no reference to a code unit; its code is
 *   reached through the unit record of its realm (unit/records.h). Calling one
 *   waits for the interpreter. A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_script_function_new(GLECMA_Agent * agent, GLECMA_Handle evaluation,
    uint32_t ordinal, GLECMA_Handle proto, GLECMA_Handle * out_function, GLECMA_Failure * failure);

/** @brief Records where a closure was made: the unit record of the code around it and the constant it was made from,
 *  for the first call to find what to compile. */
GLECMA_INTERNAL_API GLECMA_Result glecma_script_function_set_origin(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle record, uint32_t index);
/** @brief The origin of a closure: a new handle to the record (no handle when it has none) and the constant's index. */
GLECMA_INTERNAL_API GLECMA_Result glecma_script_function_origin(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle * out_record, uint32_t * out_index);

/**
 * @brief Whether a value is a constructor (clause 7.2.4): a script function made from a plain function or a class
 *   constructor (its kind is in the constant it was made from, which is known before its first call), or an object
 *   whose own [[Construct]] says so. Takes handles in the top scope for a script function.
 */
GLECMA_INTERNAL_API bool glecma_value_is_constructor(GLECMA_Agent * agent, GLECMA_Value v);

/** @brief A script function's evaluation record, in a new handle, and ordinal. */
GLECMA_INTERNAL_API GLECMA_Result glecma_script_function_info(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle * out_evaluation, uint32_t * out_ordinal, GLECMA_Failure * failure);

/** @brief Registers the mapped arguments object's type (clause 10.4.4), last of the engine's own types. */
GLECMA_INTERNAL_API GLECMA_Result glecma_arguments_type_register(GLECMA_Agent * agent, GLECMA_Failure * failure);
/**
 * @brief A mapped arguments object: indices 0 to `count` - 1 are mapped to the slots of the same number of
 *   `environment` where `mapped[i]` is true. The caller defines the values, `length` and `callee` as it does for an
 *   unmapped object. A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_mapped_arguments_new(GLECMA_Agent * agent, GLECMA_Handle environment,
    uint32_t count, const bool * mapped, GLECMA_Handle proto, GLECMA_Handle * out_object, GLECMA_Failure * failure);

/** @brief Records what a closure captured: the environment it was made in and, for an arrow function, the
 *  `this` and new.target it sees. Each may be ::GLECMA_NO_HANDLE (undefined). */
GLECMA_INTERNAL_API GLECMA_Result glecma_script_function_set_captures(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle environment, GLECMA_Handle this_value, GLECMA_Handle new_target);
/** @brief A script function's evaluation record and ordinal, as words; false for any other value. Plain C. */
GLECMA_INTERNAL_API bool glecma_script_function_parts(const GLECMA_Agent * agent, GLECMA_Value function,
    GLECMA_Value * out_evaluation, uint32_t * out_ordinal);

/** @brief The captures of a script function, as words (no GC point; use before the next one). */
GLECMA_INTERNAL_API GLECMA_Result glecma_script_function_captures(GLECMA_Agent * agent, GLECMA_Value function,
    GLECMA_Value * out_environment, GLECMA_Value * out_this, GLECMA_Value * out_new_target);

/** @brief Records a function's [[HomeObject]] (clause 10.2), and for an arrow function the enclosing function that is
 *  not an arrow, whose home object and constructor the arrow's `super` uses. Each may be ::GLECMA_NO_HANDLE. */
GLECMA_INTERNAL_API GLECMA_Result glecma_script_function_set_home(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle home, GLECMA_Handle outer);
/** @brief The home object and the enclosing function of a script function, as words (no GC point). */
GLECMA_INTERNAL_API GLECMA_Result glecma_script_function_home(GLECMA_Agent * agent, GLECMA_Value function,
    GLECMA_Value * out_home, GLECMA_Value * out_outer);

typedef enum {
  GLECMA_ERROR_PLAIN = 0,
  GLECMA_ERROR_EVAL,
  GLECMA_ERROR_RANGE,
  GLECMA_ERROR_REFERENCE,
  GLECMA_ERROR_SYNTAX,
  GLECMA_ERROR_TYPE,
  GLECMA_ERROR_URI,
  GLECMA_ERROR_KIND_COUNT
} GLECMA_ErrorKind;

/** @brief An error object of `kind` whose prototype is the object in `proto` (no handle for none) and that has no
 *  properties yet: what the Error constructors make once they have read the prototype from the new target. */
GLECMA_INTERNAL_API GLECMA_Result glecma_error_create(GLECMA_Agent * agent, GLECMA_ErrorKind kind, GLECMA_Handle proto,
    GLECMA_Handle * out_error, GLECMA_Failure * failure);

/**
 * @brief An error object of `kind` with a null prototype (the realm's
 *   prototypes arrive with story 7) and, when `message` is not NULL, a
 *   "message" property holding it (writable, non-enumerable, configurable).
 *   A handle in the top scope; a GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_error_new(GLECMA_Agent * agent, GLECMA_ErrorKind kind, const char * message,
    GLECMA_Handle * out_error, GLECMA_Failure * failure);

/**
 * @brief The stable codes of the errors the engine raises by itself, which a host can tell apart from a program's
 *   own: the rows of object/error-codes.def, each GLECMA_ERROR_CODE_<id>. A code is never reused and never
 *   renumbered. The code is held in the error object's internal slot, where a script cannot reach or change it.
 *
 * A compiler cap met by one function is a RangeError at that function's first call, with the code of the cap:
 * the code is ::GLECMA_ERROR_CODE_CAP_BASE plus the cap's number (::GLECMA_CompilerCap).
 */
typedef enum GLECMA_ErrorCode {
  GLECMA_ERROR_CODE_NONE = 0,
  GLECMA_ERROR_CODE_CAP_BASE = 0x100,
#define GLECMA_ECODE(id, number, kind, message) GLECMA_ERROR_CODE_##id = number,
#include "object/error-codes.def"
#undef GLECMA_ECODE
} GLECMA_ErrorCode;

/** @brief The row of a code: its kind and its message format. False for a code with no row (and for NONE). A row
 *  of kind ANY (the host's) answers GLECMA_ERROR_KIND_COUNT. */
GLECMA_INTERNAL_API bool glecma_error_code_row(uint32_t code, GLECMA_ErrorKind * out_kind, const char ** out_format);
/** @brief The number of rows of the table, and the code of row `index`. */
GLECMA_INTERNAL_API uint32_t glecma_error_code_count(void);
GLECMA_INTERNAL_API uint32_t glecma_error_code_at(uint32_t index);
/** @brief The code of the by-name error `index` of unit/errors.def, which an intrinsic instruction raises. */
GLECMA_INTERNAL_API uint32_t glecma_error_code_of_name(uint32_t index);

/** @brief THREW a new error carrying the stable code `code`: its kind and its message from the code's row, the
 *  row's %s filled with `detail` (the failing expression's text; NULL says "the value"). The one way the
 *  engine's own sources raise an error. A GC point; refused, it is the operation's refusal. */
GLECMA_INTERNAL_API GLECMA_Result glecma_throw_code(GLECMA_Agent * agent, GLECMA_Outcome * out, uint32_t code,
    const char * detail, GLECMA_Failure * failure);

/** @brief THREW a new error of `kind` (the realm's prototype for it, once the agent has a current realm) with
 *  `message`, which a host's native gives: it carries ::GLECMA_ERROR_CODE_HOST_RAISED. The engine's own sources
 *  use ::glecma_throw_code. */
GLECMA_INTERNAL_API GLECMA_Result glecma_throw_error(GLECMA_Agent * agent, GLECMA_Outcome * out,
    GLECMA_ErrorKind kind, const char * message, GLECMA_Failure * failure);
/** @brief The stable code of an error the engine raised itself (::GLECMA_ErrorCode), or 0: none, or not an error. */
GLECMA_INTERNAL_API uint32_t glecma_error_code(const GLECMA_Agent * agent, GLECMA_Value v);
/** @brief Keeps a structured stack trace (object/error_stack.h) on an error object; nothing for what is none. */
GLECMA_INTERNAL_API void glecma_error_set_trace(GLECMA_Agent * agent, GLECMA_Handle error, GLECMA_Handle trace);
/** @brief The trace an error object keeps, or ::GLECMA_NO_HANDLE: none, or not an error. */
GLECMA_INTERNAL_API GLECMA_Result glecma_error_trace(GLECMA_Agent * agent, GLECMA_Handle error, GLECMA_Handle * out,
    GLECMA_Failure * failure);
/** @brief Gives an error object a stable code. */
GLECMA_INTERNAL_API GLECMA_Result glecma_error_set_code(GLECMA_Agent * agent, GLECMA_Handle error, uint32_t code);
/** @brief Whether a value is an error object (has [[ErrorData]]), and its
 *  kind. */
GLECMA_INTERNAL_API bool glecma_error_kind(const GLECMA_Agent * agent, GLECMA_Value v, GLECMA_ErrorKind * out_kind);

/**
 * @brief The source text of a function with no source of its own, a built-in of the image or a native: the
 *   NativeFunction form of the specification, `function <name>() { [native code] }`, for the string `name` (the
 *   empty string for none). The name is the function's own `name`; the text never shows the image's source.
 *   A handle in the top scope; a GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_native_function_to_string(GLECMA_Agent * agent, GLECMA_Handle name,
    GLECMA_Handle * out_text, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_FUNCTION_H */
