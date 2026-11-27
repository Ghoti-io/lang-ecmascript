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
 * Declarations shared between the library's modules. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_CORE_CORE_INTERNAL_H
#define GHOTI_IO_GLECMA_SRC_CORE_CORE_INTERNAL_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/core.h>
#include <ghoti.io/lang-ecmascript/limits.h>
#include <ghoti.io/lang-ecmascript/options.h>
#include <ghoti.io/runtime-core/core.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Bytes of the `size` and `reserved` members of a size-first struct. */
#define GLECMA_LIMITS_HEADER_SIZE 8u
#define GLECMA_FAILURE_HEADER_SIZE 8u
#define GLECMA_PARSE_OPTIONS_HEADER_SIZE 8u
#define GLECMA_EVAL_CONTEXT_HEADER_SIZE 8u
#define GLECMA_FUNCTION_CONTEXT_HEADER_SIZE 8u

/**
 * @brief Converts a runtime-core result into this library's.
 *
 * The shared nine have the same meaning in both vocabularies and convert one
 * to one. ::GRCORE_ERR_GUEST, and any value runtime-core adds later, has no
 * counterpart yet, so it becomes ::GLECMA_ERR_INTERNAL: reaching it means a
 * call returned something its contract did not list, which is this library's
 * defect to find, not a result to pass on as if it were understood.
 *
 * @param result A runtime-core result.
 * @return The corresponding result.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_result_from_grcore(GRCORE_Result result);

/**
 * @brief Resolves a caller's limits against the defaults.
 *
 * @param limits The caller's limits, or NULL for the defaults.
 * @param out Receives every member: the caller's where its `size` covers
 *   them, the default elsewhere.
 * @return false when @p limits has a `size` below the header (the caller
 *   must report ::GLECMA_ERR_INVALID).
 */
GLECMA_INTERNAL_API bool glecma_limits_resolve(const GLECMA_Limits * limits,
    GLECMA_Limits * out);

/**
 * @brief Resolves a caller's parse options against the defaults.
 *
 * @param options The caller's options, or NULL for the defaults.
 * @param out_limits Receives the resolved limits (the options' limits where
 *   they are present, the defaults elsewhere).
 * @param out_features Receives the options' feature set, or NULL for none.
 * @return false when @p options or its limits have a `size` below the header
 *   (the caller must report ::GLECMA_ERR_INVALID).
 */
GLECMA_INTERNAL_API bool glecma_parse_options_resolve(
    const GLECMA_ParseOptions * options, GLECMA_Limits * out_limits,
    const GLECMA_FeatureSet ** out_features);

/**
 * @brief Reads the goal and context of a caller's parse options.
 *
 * A member beyond the caller's declared size takes its default (a Script, no
 * context flags).
 *
 * @param options The caller's options, or NULL for the defaults.
 * @param out_goal Receives the goal.
 * @param out_context Receives the context flags.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a `size` below the header, a
 *   goal that is not one, or a context bit that is not defined.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_parse_options_goal(
    const GLECMA_ParseOptions * options, uint32_t * out_goal,
    uint32_t * out_context);

/**
 * @brief Reads the goal, the context flags and the eval context of a caller's
 *   parse options as given, without checking them.
 *
 * For the entries that serve a goal of their own and decide what a goal or a
 * context means for them. A member beyond the caller's declared size is its
 * default.
 */
GLECMA_INTERNAL_API void glecma_parse_options_raw(
    const GLECMA_ParseOptions * options, uint32_t * out_goal,
    uint32_t * out_context, const GLECMA_EvalContext ** out_eval);

/**
 * @brief Reads and validates the eval context of a caller's parse options.
 *
 * @param options The caller's options, or NULL.
 * @param goal The goal, already read.
 * @param out_context Receives a context with every member filled (the caller's
 *   where its `size` covers them, the global context elsewhere), `size` set to
 *   the library's struct; its names point into the caller's array.
 * @return ::GLECMA_OK (also when the options carry no context); the
 *   ::GLECMA_ERR_INVALID of a context a goal other than direct eval was given,
 *   of a `size` below the header, a flag that is not defined, a flag without
 *   the flag it implies, or a name that is empty or has no units.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_parse_options_eval(
    const GLECMA_ParseOptions * options, uint32_t goal,
    GLECMA_EvalContext * out_context);

/**
 * @brief Whether context flags are consistent: only bits of @p mask, and each
 *   flag with the flag it implies.
 */
GLECMA_INTERNAL_API bool glecma_context_flags_valid(uint32_t flags,
    uint32_t mask);

/**
 * @brief Whether private names are usable: units present and a length.
 */
GLECMA_INTERNAL_API bool glecma_private_names_valid(
    const GLECMA_PrivateName * names, uint32_t count);

/**
 * @brief Whether this build defines a feature.
 *
 * Looks the name up in the registry, `src/core/features.def`. The registry
 * is empty, so this is false for every name.
 *
 * @param name A feature name.
 * @return true when the build defines it.
 */
GLECMA_INTERNAL_API bool glecma_feature_built(const char * name);

/**
 * @brief Whether two feature sets name the same features, in any order.
 *
 * A NULL set is the empty one, and a set is read as the library reads one
 * everywhere: no further than its `size` has room for.
 */
GLECMA_INTERNAL_API bool glecma_feature_set_same(const GLECMA_FeatureSet * a,
    const GLECMA_FeatureSet * b);

/**
 * @brief The first feature of a set that the build lacks.
 *
 * @param features The set, or NULL.
 * @return The name (stored in the set), or NULL when the set is empty or
 *   every name in it is defined.
 */
GLECMA_INTERNAL_API const char * glecma_feature_set_first_unbuilt(
    const GLECMA_FeatureSet * features);

/**
 * @brief Writes a failure record.
 *
 * Writes `result` always, and every other member that lies wholly within the
 * caller's `size`, with zero, NULL or empty for what does not apply. The
 * caller must have checked that `size` covers the header.
 *
 * @param failure The record, or NULL (which does nothing).
 * @param result The result.
 * @param message A static message, or NULL.
 * @param location The location, or NULL for all zero.
 * @param limit A static limit name, or NULL.
 * @param rule A GLECMA_Rule value, or 0.
 * @param feature A feature name to copy, or NULL.
 */
GLECMA_INTERNAL_API void glecma_failure_set(GLECMA_Failure * failure,
    GLECMA_Result result, const char * message,
    const GLECMA_Location * location, const char * limit, uint32_t rule,
    const char * feature);

/**
 * @brief Writes the failure record's `reason`, after ::glecma_failure_set has
 *   written the rest; nothing when the caller's `size` does not reach it.
 * @param failure The record, or NULL (which does nothing).
 * @param reason A static reason name, or NULL.
 */
GLECMA_INTERNAL_API void glecma_failure_set_reason(GLECMA_Failure * failure,
    const char * reason);

/**
 * @brief The static message for a rule code.
 *
 * @param rule A rule code.
 * @return The message; a generic one for a code outside the enum.
 */
GLECMA_INTERNAL_API const char * glecma_rule_message(uint32_t rule);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLECMA_SRC_CORE_CORE_INTERNAL_H
