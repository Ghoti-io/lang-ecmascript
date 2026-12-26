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
 * The function properties of the minimal intrinsics (src/builtins/builtins.def): each is a native function object whose
 * steps are either a C routine of builtins.c, which completes, throws or delegates the whole remainder before any effect,
 * or the entry of a built-in unit of the dialect (src/builtins/routines.js), which is reached as a delegate in the routine
 * form with the arguments (this, new.target, the callee, the row's data word, the argument list and the first three
 * arguments). Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_BUILTINS_BUILTINS_H
#define GHOTI_IO_GLECMA_SRC_BUILTINS_BUILTINS_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <stddef.h>
#include <stdint.h>

#include "agent/agent.h"
#include "object/function.h"
#include "object/methods.h"
#include "realm/realm.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The routine id of the built-in unit of row `index` is this plus `index`: above every delegate's id. */
#define GLECMA_BUILTIN_ROUTINE_BASE UINT32_C(0x10000)

/** @brief The three kinds of row of builtins.def. */
typedef enum { GLECMA_ROW_OBJECT, GLECMA_ROW_FUNCTION, GLECMA_ROW_VALUE } GLECMA_RowType;

/** @brief Who makes the object a GLECMA_OBJECT row names. */
typedef enum {
  GLECMA_MADE_REALM,    /**< realm creation, before the tables are walked */
  GLECMA_MADE_ORDINARY, /**< an ordinary object whose prototype is the row's `parent` */
  GLECMA_MADE_ARRAY,    /**< an Array exotic object */
  GLECMA_MADE_STRING,   /**< a String exotic object holding the empty string */
  GLECMA_MADE_FUNCTION  /**< a function row makes it */
} GLECMA_MadeBy;

/** @brief The role of a function row: the data property, or one half of an accessor. */
typedef enum { GLECMA_ROLE_DATA, GLECMA_ROLE_GETTER, GLECMA_ROLE_SETTER } GLECMA_Role;

/** @brief The kind of a function row. */
typedef enum { GLECMA_FKIND_UNIT, GLECMA_FKIND_CTOR, GLECMA_FKIND_DIRECT, GLECMA_FKIND_NATIVE,
  GLECMA_FKIND_KCTOR ///< A script-free kernel bound as a constructor (Proxy): [[Call]] throws, [[Construct]] runs it.
} GLECMA_FunctionKind;

/** @brief What a function row states of its effects. */
typedef enum { GLECMA_EFFECT_UNSTATED, GLECMA_EFFECT_YES, GLECMA_EFFECT_NO } GLECMA_Effect;

/** @brief The kind of the value of a value row. */
typedef enum {
  GLECMA_VK_NONE,
  GLECMA_VK_INTRINSIC,
  GLECMA_VK_STRING,
  GLECMA_VK_NUMBER,
  GLECMA_VK_UNDEFINED,
  GLECMA_VK_WELL_KNOWN,
  GLECMA_VK_GLOBAL_OBJECT,
  GLECMA_VK_CREATION_NUMBER,
  GLECMA_VK_NAMES, ///< a new object with no prototype and an own property, true, for each name of a list
  GLECMA_VK_THROWER ///< an accessor whose get and set are both %ThrowTypeError% (clause 10.2.4)
} GLECMA_ValueKind;

/** @brief The attribute bits of a row (a function's or a value's property). */
#define GLECMA_PROP_W 0x1u
#define GLECMA_PROP_E 0x2u
#define GLECMA_PROP_C 0x4u

/** @brief A layer-1 fast path: completes the call (`*taken` true) or declines (false) before anything observable. */
typedef GLECMA_Result (*GLECMA_FastPath)(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);

/** @brief A call of a built-in function answered where its layer-1 path needs nothing but the values: `this`, `argc`
 *  arguments, and no allocation, handle, throw or GC point. False, with nothing done, for every other callee and operand,
 *  and with slow paths only. The answer is the one the layer-1 path gives: both compute with the same functions. */
GLECMA_INTERNAL_API bool glecma_builtin_call_values(const GLECMA_Agent * agent, GLECMA_Value callee,
    GLECMA_Value this_value, const GLECMA_Value * args, uint32_t argc, GLECMA_Value * out);
/** @brief Whether the value is an %ArrayIteratorPrototype%.next, of any realm. */
GLECMA_INTERNAL_API bool glecma_builtin_is_array_iterator_next(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief Whether the value is `Array.prototype.push` itself. */
GLECMA_INTERNAL_API bool glecma_builtin_is_array_push(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief Whether spreading `iterable` is reading its elements from storage: a dense plain array whose `@@iterator` and the
 *  iterator's `next` are the built-in ones. `*out_length` is its length, within what one step may copy. */
GLECMA_INTERNAL_API bool glecma_builtin_spread_is_plain(const GLECMA_Agent * agent, GLECMA_Value iterable,
    uint32_t * out_length);
/** @brief Counts a call ::glecma_builtin_call_values answered among those the layer-1 paths took. */
GLECMA_INTERNAL_API void glecma_builtins_count_fast(GLECMA_Agent * agent);

/** @brief One row of a property table (builtins.def documents the fields). Fields a kind does not use are zero or NULL. */
typedef struct {
  GLECMA_RowType type;
  const char * group_id;
  const char * row_id;   /**< an object's intrinsic name or a function row's id */
  GLECMA_MadeBy made;    /**< object rows */
  uint16_t owner;        /**< the intrinsic whose table the row is in (an object row's own intrinsic) */
  uint16_t parent;       /**< object rows: the prototype's intrinsic */
  const char * key;
  uint8_t attrs;
  /* function rows */
  GLECMA_Role role;
  GLECMA_FunctionKind kind;
  const char * name;
  uint32_t length;
  const char * routine;
  uint16_t slot;
  uint32_t data;
  const char * fast_name;
  GLECMA_Effect effect_free;
  /* value rows */
  GLECMA_ValueKind vkind;
  uint16_t vintrinsic;
  const char * vstring;
  double vnumber;
  uint8_t vwell_known;
  /* both */
  const char * build_option;
  const char * feature;
} GLECMA_PropertyRow;

/** @brief The [[InitialName]] of a built-in function of the tables, or NULL for any other value. */
GLECMA_INTERNAL_API const char * glecma_builtin_initial_name(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief Whether the value is a built-in that a refusal leaves with nothing done, so that the call may be made again: its C code
 *  does no more than answer the delegate of its routine, or is a kernel. */
GLECMA_INTERNAL_API bool glecma_builtin_only_enters(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief Whether the value is the built-in function, of any realm, that a collection's constructor adds with: `which` is 0 for
 *  Map.prototype.set, 1 for Set.prototype.add, 2 for WeakMap.prototype.set and 3 for WeakSet.prototype.add. */
GLECMA_INTERNAL_API bool glecma_builtin_is_adder(const GLECMA_Agent * agent, GLECMA_Value v, uint32_t which);

/** @brief The name a stack trace gives a built-in function: the object it is a method of, without `.prototype`, a dot and
 *  the name it was made with (`Array.map`); the name alone for a global function. False for anything else. */
GLECMA_INTERNAL_API bool glecma_builtin_qualified_name(const GLECMA_Agent * agent, GLECMA_Value v, char * out,
    size_t size);

/** @brief The production tables: every row of builtins.def, in order. */
extern const GLECMA_PropertyRow glecma_builtin_rows[];
extern const size_t glecma_builtin_row_count;

/** @brief The property key of a row's `key`: "@@name" is the well-known symbol Symbol.name. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtin_key(GLECMA_Agent * agent, const char * key, GLECMA_Handle * out,
    GLECMA_Failure * failure);

/** @brief Walks `count` rows, a table of the caller's, into `realm`: the generic loader behind glecma_builtins_install.
 *  `entries` has one native entry per function row, in the rows' order; `build_options` is a NULL-terminated list of the
 *  options the build has. A row whose build_option the build lacks, or whose feature the realm's feature set lacks, is
 *  not installed. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtins_install_rows(GLECMA_Agent * agent, GLECMA_Handle realm,
    const GLECMA_PropertyRow * rows, size_t count, const GLECMA_Native * entries, const char * const * build_options,
    GLECMA_Failure * failure);

/** @brief How many calls the agent's layer-1 fast paths have completed (a test's proof that one engaged). */
GLECMA_INTERNAL_API uint64_t glecma_builtins_fast_taken(const GLECMA_Agent * agent);

/** @brief The rows of builtins.def that are functions. */
GLECMA_INTERNAL_API uint32_t glecma_builtin_count(void);

/** @brief The name of the public function of the image that row `index` is, or NULL for a row that is a C routine. */
GLECMA_INTERNAL_API const char * glecma_builtin_unit_name(uint32_t index);

/** @brief Registers the rows' native entries under the engine's own ids, so that a heap image holding a built-in names
 *  it. The agent's attach does it; idempotent. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtins_natives_register(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief Makes the functions of the rows and defines them on the realm's intrinsics and global object, with the
 *  global value properties (`globalThis`, `undefined`, `NaN`, `Infinity`) and the Error prototypes' `name` and `message`.
 *  Realm creation calls it once the realm's ordinary intrinsics exist. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtins_install(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Failure * failure);

/** @brief [[Construct]] of a built-in constructor (clause 10.3.2): the delegate that runs its unit with the new target. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtin_construct(GLECMA_Agent * agent, GLECMA_Handle callee,
    GLECMA_Handle arguments, GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief BoundFunctionCreate (clause 10.4.1.3): a function that calls `target` with `bound_this` and the words of
 *  `list` from index `skip` on ahead of its own arguments, whose prototype is `proto` (a handle holding an object or
 *  null). It has no "length" or "name" yet: the caller defines them. A handle in the top scope; a GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_bound_function_create(GLECMA_Agent * agent, GLECMA_Handle target,
    GLECMA_Handle bound_this, GLECMA_Handle list, uint32_t skip, GLECMA_Handle proto, GLECMA_Handle * out_function,
    GLECMA_Failure * failure);

/** @brief A revocation function of `proxy` (clause 28.2.2.1): anonymous, of length 0. A handle in the top scope;
 *  a GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtin_revoker_new(GLECMA_Agent * agent, GLECMA_Handle proxy,
    GLECMA_Handle * out_function, GLECMA_Failure * failure);

/** @brief A new function over the built-in whose routine is named `routine` in builtins.def (one a row of owner HIDDEN
 *  holds, which is installed nowhere): a job, a resolving function. The function's own values are set by the caller
 *  (internal slots). A handle in the top scope; a GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtin_function_new(GLECMA_Agent * agent, const char * routine,
    GLECMA_Handle proto, GLECMA_Handle * out_function, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_BUILTINS_BUILTINS_H */
