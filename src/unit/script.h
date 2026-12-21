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
 * The script record: what a script keeps so that its functions can be compiled when they are first called, after
 * the tree of the script is gone. It holds one reference to the counted, immutable source, the limits and the
 * feature set the script was read with, and the source's identity. Every unit made from the script holds a counted
 * reference to the record, so the source lives as long as any of them does and no longer, and a function is read
 * again from the source with no copy of it. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_UNIT_SCRIPT_H
#define GHOTI_IO_GLECMA_SRC_UNIT_SCRIPT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/allocator.h>
#include <ghoti.io/lang-ecmascript/core.h>
#include <ghoti.io/lang-ecmascript/limits.h>
#include <ghoti.io/lang-ecmascript/options.h>
#include <ghoti.io/lang-ecmascript/source.h>

#include "unit/unit.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Makes a script record with one reference, holding one reference to `source`.
 *
 * @param limits The limits the script's functions are read and compiled under, copied; NULL for the defaults.
 * @param features The feature set of the first parse, copied; NULL for none.
 * @return ::GLECMA_OK; ::GLECMA_ERR_OOM; ::GLECMA_ERR_INVALID.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_script_new(const GLECMA_Source * source, const GLECMA_Limits * limits,
    const GLECMA_FeatureSet * features, const uint8_t identity[GLECMA_IDENTITY_SIZE],
    const GLECMA_Allocator * allocator, GLECMA_Script ** out, GLECMA_Failure * failure);

/** @brief Adds a reference; any thread. */
GLECMA_INTERNAL_API GLECMA_Script * glecma_script_retain(GLECMA_Script * script);
/** @brief Drops a reference; the last one releases the source. Any thread. NULL is a no-op. */
GLECMA_INTERNAL_API void glecma_script_release(GLECMA_Script * script);
/** @brief The references the record has. */
GLECMA_INTERNAL_API size_t glecma_script_refcount(const GLECMA_Script * script);

/** @brief The source the record keeps (borrowed). */
GLECMA_INTERNAL_API GLECMA_Source * glecma_script_source(const GLECMA_Script * script);
/** @brief The limits the record was made with. */
GLECMA_INTERNAL_API const GLECMA_Limits * glecma_script_limits(const GLECMA_Script * script);
/** @brief The feature set of the first parse. */
GLECMA_INTERNAL_API const GLECMA_FeatureSet * glecma_script_features(const GLECMA_Script * script);
/** @brief The script's id, given when it was made and never reused; never 0. */
GLECMA_INTERNAL_API uint64_t glecma_script_id(const GLECMA_Script * script);
/** @brief Marks the record as that of eval code or of a dynamic function; only while one thread holds it. */
GLECMA_INTERNAL_API void glecma_script_set_from_eval(GLECMA_Script * script);
/** @brief Whether the record is that of eval code or of a dynamic function. */
GLECMA_INTERNAL_API bool glecma_script_from_eval(const GLECMA_Script * script);
/** @brief The source's identity. */
GLECMA_INTERNAL_API const uint8_t * glecma_script_identity(const GLECMA_Script * script);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_UNIT_SCRIPT_H */
