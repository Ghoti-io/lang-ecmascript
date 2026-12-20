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
 * The compile entry: a tree to a tree of sealed code units. See compile.c and documentation/design.md,
 * "The compiler".
 */

#ifndef GHOTI_IO_GLECMA_SRC_COMPILE_COMPILE_H
#define GHOTI_IO_GLECMA_SRC_COMPILE_COMPILE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/allocator.h>
#include <ghoti.io/lang-ecmascript/core.h>
#include <ghoti.io/lang-ecmascript/limits.h>
#include <ghoti.io/lang-ecmascript/options.h>
#include <ghoti.io/lang-ecmascript/tree.h>

#include "unit/unit.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Compiles a Script's tree and every function in it.
 *
 * Takes no context: it reads the tree and writes units from @p allocator. A feature set that names a feature this
 * build lacks is refused before any work, compiling nothing. The compiler's own recursion is bounded by
 * `native_stack_bytes` of @p limits.
 *
 * The unit tree: the root is the script's unit and each function's unit is a constant of its parent's, every one
 * sealed (so verified) with one reference each; ::glecma_unit_release the root to free them all.
 *
 * @param tree A tree parsed as a Script.
 * @param allocator NULL for the default; it must outlive the units.
 * @param features NULL for the empty set; the unit header records it.
 * @param limits NULL for the defaults.
 * @param failure Receives the reason for a refusal; may be NULL.
 * @param out Receives the root unit, only on success.
 * @return ::GLECMA_OK; ::GLECMA_ERR_UNSUPPORTED naming a feature this build lacks (the failure's `feature`);
 *   ::GLECMA_ERR_LIMIT naming `native_stack_bytes`, or, naming no limit and with the reason `unsupported`, a
 *   construct no story has lowered yet (the message names it: work not built, as the interpreter's stub is, and
 *   removed with the stories that lower the constructs); ::GLECMA_ERR_OOM; ::GLECMA_ERR_INVALID.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_compile(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator,
    const GLECMA_FeatureSet * features, const GLECMA_Limits * limits, GLECMA_Failure * failure, GLECMA_Unit ** out);

/**
 * @name Compile modes
 *
 * When a function in a script is compiled. In the lazy mode (what ::glecma_compile does) the script's unit holds
 * an uncompiled-function constant for each function written in it, and the function is compiled when it is first
 * called, from its source range (::glecma_compile_function). In the eager mode every function is compiled with
 * the script, which is what a test asks for to compare the two: the units, the results, the fuel, the record
 * numbers and the polls must agree. A function that meets a compiler cap is, in the eager mode, left as an
 * uncompiled constant with the cap recorded (::GLECMA_Uncompiled::compiler_cap), and does not fail the script.
 */
///@{
#define GLECMA_COMPILE_LAZY 0u
#define GLECMA_COMPILE_EAGER 1u
///@}

/**
 * @brief The hook a compile polls through: the engine's runtime poll at its interval.
 *
 * The compile counts work (a source unit read again, a tree node compiled) and calls `poll` each time the count
 * passes ::GLECMA_COMPILE_POLL_INTERVAL, with no work to charge: it charges no fuel. A result other than
 * ::GLECMA_OK ends the compile, which returns ::GLECMA_ERR_LIMIT with `aborted` set, nothing changed.
 */
typedef struct GLECMA_CompilePoll {
  GLECMA_Result (*poll)(void * context);
  void * context;
  uint64_t polls;  ///< Polls taken, for the tests.
  bool aborted;    ///< The hook asked for the end.
} GLECMA_CompilePoll;

#define GLECMA_COMPILE_POLL_INTERVAL 4096u

/** @brief ::glecma_compile in a mode; the script's own polls are not hooked (the first read has no hook). */
GLECMA_INTERNAL_API GLECMA_Result glecma_compile_mode(const GLECMA_Tree * tree, uint32_t mode,
    const GLECMA_Allocator * allocator, const GLECMA_FeatureSet * features, const GLECMA_Limits * limits,
    GLECMA_Failure * failure, GLECMA_Unit ** out);

/**
 * @brief Compiles one function of a script from its uncompiled constant: reads it again from the script's source
 *   (::glecma_parse_function) with exactly the constant's fields, and compiles it.
 *
 * Nothing is read of the unit that holds the constant but its name table, its feature set, its identity and its
 * script record. The new unit is sealed, with the constant's ordinal and level, and holds a reference to the same
 * script record. Its own functions are uncompiled constants.
 *
 * @param parent The unit that holds the constant; must outlive the call.
 * @param constant An ::GLECMA_CONSTANT_UNCOMPILED constant of `parent`.
 * @param allocator Allocator for the tree, the scratch storage and the unit; NULL for the default.
 * @param poll The hook, or NULL.
 * @param failure Receives the reason for a refusal; may be NULL.
 * @param out Receives the unit, only on success.
 * @return ::GLECMA_OK; ::GLECMA_ERR_OOM, with nothing changed; ::GLECMA_ERR_LIMIT naming a cap (the failure's
 *   `limit`: see ::glecma_compiler_cap_of_limit), or `native_stack_bytes`, or, naming none and with the reason
 *   `unsupported`, a construct no story has lowered yet, or, with `poll->aborted`, the poll's end;
 *   ::GLECMA_ERR_INVALID; ::GLECMA_ERR_INTERNAL.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_compile_function(const GLECMA_Unit * parent,
    const GLECMA_Uncompiled * constant, const GLECMA_Allocator * allocator, GLECMA_CompilePoll * poll,
    GLECMA_Failure * failure, GLECMA_Unit ** out);

/** @brief ::glecma_compile_function where the caller runs on a native stack of its own: `native_stack_bytes`, when not
 * zero, is what that stack has left, and takes the place of the script's limit for the re-read and the compile. */
GLECMA_INTERNAL_API GLECMA_Result glecma_compile_function_within(const GLECMA_Unit * parent,
    const GLECMA_Uncompiled * constant, const GLECMA_Allocator * allocator, uint64_t native_stack_bytes,
    GLECMA_CompilePoll * poll, GLECMA_Failure * failure, GLECMA_Unit ** out);

/**
 * @brief Compiles the built-in dialect: a Script parsed with ::GLECMA_PARSE_INTERNAL_BUILTIN, whose top-level
 *   functions are the image's routines, each a unit of the privileged set, with no feature set, no locations
 *   and the origin of the image. `%Name(arguments)` is one privileged instruction or one kernel call.
 *
 * ::glecma_mkimage's one caller (tools/mkimage.c) and the tests that show what the mode refuses are the only
 * others: the result is a root unit with a privileged function unit for each top-level function, in order, so
 * the function's unit is the root's constant at the same position. A function whose name begins with an
 * underscore is a private helper; the others are public built-ins. A routine has no function, so a name it
 * does not declare, a nested function or a closure is refused (::GLECMA_ERR_INVALID, the message naming it).
 * A tree parsed outside the built-in mode holds no intrinsic name, so ::glecma_compile never reaches this.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_compile_builtin(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator,
    const GLECMA_Limits * limits, GLECMA_Failure * failure, GLECMA_Unit ** out);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_COMPILE_COMPILE_H */
