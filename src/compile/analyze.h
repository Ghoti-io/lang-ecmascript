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
 * Scope analysis: the declarations, the resolution of every reference, which bindings a
 * nested function captures, and the scope summary of every function (free names, direct
 * `eval`, `with`, `arguments`, `this`, `new.target`, `super`), all computed from the
 * builder's declaration, reference and use events alone, never by walking a subtree. A
 * body the checking builder did not build yields the same events, so the same summary.
 */

#ifndef GHOTI_IO_GLECMA_SRC_COMPILE_ANALYZE_H
#define GHOTI_IO_GLECMA_SRC_COMPILE_ANALYZE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/allocator.h>
#include <ghoti.io/lang-ecmascript/core.h>
#include <ghoti.io/lang-ecmascript/tree.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GLECMA_NO_SYMBOL UINT32_MAX
#define GLECMA_NO_SCOPE UINT32_MAX
#define GLECMA_NO_DECL UINT32_MAX

/** The implicit `arguments` binding of a function that names it; not a ::GLECMA_BDECL_ value. */
#define GLECMA_ADECL_ARGUMENTS 100u

/** @name Flags of a declaration */
///@{
#define GLECMA_DF_CAPTURED 0x1u       ///< Read or written by a nested function, a `with` body or code `eval` could run.
#define GLECMA_DF_FUNCTION_VALUE 0x2u ///< Holds a function declaration's function at entry (a var-scoped binding).
#define GLECMA_DF_VAR_SCOPED 0x4u     ///< A var, a top-level function, a parameter or `arguments`: created at entry as undefined.
#define GLECMA_DF_BLOCK_FUNCTION 0x8u ///< A function declared in a block: lexical there, initialized when the block is entered.
#define GLECMA_DF_ANNEX_B 0x10u       ///< A block function that also assigns the var binding of the same name (B.3.2.1).
#define GLECMA_DF_ANNEX_B_VAR 0x20u   ///< A var binding made only for an Annex B function; absent in strict code.
#define GLECMA_DF_PARAM 0x40u         ///< Also a parameter.
#define GLECMA_DF_CATCH_PATTERN 0x100u ///< A catch parameter name bound by a pattern: a block function of the name is not hoisted past it (B.3.4).
#define GLECMA_DF_BLOCK_ONLY 0x200u    ///< A generator or an async function declared in a block: Annex B.3.2 is of plain functions, so no var goes with it.
#define GLECMA_DF_ASSIGNED 0x80u      ///< Written after its declaration (a reference with the write flag, or a second declaration).
///@}

/** @brief One binding. */
typedef struct GLECMA_Decl {
  uint32_t symbol;
  uint32_t kind;  ///< A GLECMA_BDECL_ value, or ::GLECMA_ADECL_ARGUMENTS.
  uint32_t scope; ///< The scope that holds the binding (a var's is the function's).
  uint32_t flags;
  size_t start;   ///< Where it was first declared.
} GLECMA_Decl;

/** @name Flags of a function-like scope's summary */
///@{
#define GLECMA_SF_EVAL 0x1u        ///< A direct `eval` in the function or in a function inside it.
#define GLECMA_SF_WITH 0x2u        ///< A `with` in the function or in a function inside it.
#define GLECMA_SF_ARGUMENTS 0x4u   ///< The function (or an arrow in it) names the implicit `arguments`.
#define GLECMA_SF_SUPER 0x8u       ///< `super.x` or `super()` in the function or an arrow in it.
#define GLECMA_SF_THIS 0x10u       ///< `this` in the function or an arrow in it.
#define GLECMA_SF_NEW_TARGET 0x20u ///< `new.target` in the function or an arrow in it.
#define GLECMA_SF_SUPER_CALL 0x40u ///< `super()` in the function or an arrow in it.
#define GLECMA_SF_IMPORT_META 0x80u
#define GLECMA_SF_DERIVED 0x100u   ///< A derived class's constructor: `this` is a binding, in its dead zone until `super()` returns.
///@}

/** @brief One scope, in the order the events entered them. */
typedef struct GLECMA_ScopeInfo {
  uint32_t kind;     ///< A GLECMA_BSCOPE_ value.
  uint32_t parent;   ///< ::GLECMA_NO_SCOPE for the root.
  uint32_t function; ///< The nearest function-like scope, this one when it is one.
  uint32_t var_scope; ///< The nearest scope that holds `var` declarations: function-like, or a function's own body scope.
  size_t start;
  size_t end;
  uint32_t flags;    ///< GLECMA_SF_ flags; meaningful on function-like scopes.
  uint32_t decl_first; ///< Into GLECMA_Analysis::decl_order.
  uint32_t decl_count;
  uint32_t free_first; ///< Into GLECMA_Analysis::free_names, sorted by symbol.
  uint32_t free_count;
  uint32_t child_functions; ///< Function-like scopes directly inside (through blocks).
  bool direct_eval; ///< A direct `eval` call's VariableEnvironment is this scope's (`var_scope` of the call).
} GLECMA_ScopeInfo;

typedef struct GLECMA_Analysis GLECMA_Analysis;

struct GLECMA_Analysis {
  const GLECMA_Allocator * allocator;
  uint32_t scope_count;
  GLECMA_ScopeInfo * scopes;
  uint32_t decl_count;
  GLECMA_Decl * decls;
  uint32_t * decl_order; ///< Declaration indices grouped by scope, in first-declared order.
  uint32_t free_total;
  uint32_t * free_names; ///< Symbols.
  uint32_t symbol_count;
  const uint16_t ** symbol_units;
  uint32_t * symbol_lengths;
  void * private_state; ///< The lookup tables.
};

/** @brief Whether a scope kind is a function-like one (a place with its own `this` and frame). */
bool glecma_scope_is_function_like(uint32_t kind);

/**
 * @brief Analyzes a tree's events.
 * @return ::GLECMA_OK; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_analyze(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator,
    GLECMA_Analysis ** out);

/** @brief A binding of the code around a function that is read again, as its constant resolved it. */
typedef struct GLECMA_OuterDecl {
  const uint16_t * units; ///< The name; must outlive the analysis.
  uint32_t length;
  uint32_t kind;          ///< A GLECMA_BDECL_ value, or ::GLECMA_ADECL_ARGUMENTS.
  uint32_t flags;         ///< GLECMA_DF_ flags.
} GLECMA_OuterDecl;

/**
 * @brief Analyzes the tree of one function read again from its source (the function re-parse goal).
 *
 * The tree's first scope is the one the re-parse reads the function in, standing for the code around it. Each
 * @p outer binding is declared there, in place of anything the read declared there itself (a declaration's own
 * name), so a name the function does not declare resolves to the binding its constant recorded.
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_analyze_function(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator,
    const GLECMA_OuterDecl * outer, uint32_t outer_count, GLECMA_Analysis ** out);

GLECMA_INTERNAL_API void glecma_analysis_destroy(GLECMA_Analysis * analysis);

/** @brief The symbol of a name, or ::GLECMA_NO_SYMBOL when no event named it. */
GLECMA_INTERNAL_API uint32_t glecma_analysis_symbol(const GLECMA_Analysis * analysis, const uint16_t * units,
    size_t length);

/** @brief The declaration of a symbol made directly in a scope, or ::GLECMA_NO_DECL. */
GLECMA_INTERNAL_API uint32_t glecma_analysis_find(const GLECMA_Analysis * analysis, uint32_t scope, uint32_t symbol);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_COMPILE_ANALYZE_H */
