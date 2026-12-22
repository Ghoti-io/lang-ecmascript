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
 * The source identity: the SHA-256 of a script's, module's, eval's or
 * dynamic function's source with its goal and compile options. A code unit
 * and a bytecode cache name their source by it. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_UNIT_IDENTITY_H
#define GHOTI_IO_GLECMA_SRC_UNIT_IDENTITY_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/options.h>
#include <ghoti.io/lang-ecmascript/source.h>

#include "unit/unit.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The tool flag that omits the block-range table. */
#define GLECMA_TOOL_NO_BLOCK_RANGES 0x1u

/** @brief The compile options a source identity covers. */
typedef struct GLECMA_IdentityOptions {
  uint32_t goal;       ///< A ::GLECMA_PARSE_SCRIPT and the other goals.
  uint32_t context;    ///< The GLECMA_CONTEXT_ flags the code is compiled with: strictness among them.
  uint32_t kind;       ///< GLECMA_Source.dynamic_function: a dynamic function is not the script of the same text.
  uint32_t tool_flags; ///< GLECMA_TOOL_ bits.
  const GLECMA_FeatureSet * features; ///< Or NULL for none.
  uint32_t private_name_count;        ///< Names a direct eval sees.
  const GLECMA_PrivateName * private_names;
} GLECMA_IdentityOptions;

/**
 * @brief Writes the source identity: the same on every target, whatever the
 *   order of the feature set's names.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a NULL argument or a feature
 *   set that cannot be read; ::GLECMA_ERR_INTERNAL if the hash refuses.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_source_identity(const GLECMA_Source * source,
    const GLECMA_IdentityOptions * options, uint8_t out[GLECMA_IDENTITY_SIZE]);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLECMA_SRC_UNIT_IDENTITY_H
