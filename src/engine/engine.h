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
 * The exact-version check an engine makes when it registers with a context.
 * Never installed.
 *
 * runtime-core's engine-facing interface (the headers under `a/`) and the
 * formats it shares with runtime-heap (the collector descriptors) are `free`:
 * a consumer requires the exact version it was built against. The engine
 * records what it was built against, reads what is loaded, and refuses to
 * register on a difference, naming the library, with nothing registered.
 */

#ifndef GHOTI_IO_GLECMA_SRC_ENGINE_ENGINE_H
#define GHOTI_IO_GLECMA_SRC_ENGINE_ENGINE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/core.h>
#include <ghoti.io/lang-ecmascript/engine.h>

#include <ghoti.io/runtime-core/a/debug.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The versions an engine claims to have been built against. */
typedef struct GLECMA_BuiltAgainst {
  unsigned core_version;      ///< runtime-core's packed version number.
  unsigned heap_version;      ///< runtime-heap's packed version number.
  uint32_t collector_format;  ///< The collector descriptors' format version both share.
} GLECMA_BuiltAgainst;

/** @brief The engine's answers to the shared debugger model (engine/debug.c); the descriptor names it. */
extern const GRCORE_DebugInterface glecma_engine_debug;

/** @brief What this build of the engine was compiled against. */
GLECMA_INTERNAL_API GLECMA_BuiltAgainst glecma_built_against(void);

/**
 * @brief Checks `claimed` against the libraries loaded for `context`.
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_UNSUPPORTED when a loaded library is not
 *   the version claimed. The failure record's `message` names the library
 *   ("runtime-core", "runtime-heap" or "runtime-core/runtime-heap shared
 *   formats") and its `reason` is "dependency_version".
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_engine_check_versions(const GRCORE_Context * context,
    const GLECMA_BuiltAgainst * claimed, GLECMA_Failure * failure);

/**
 * @brief ::glecma_engine_register against an explicit claim: the test seam
 *   that plants a mismatch. Registers nothing when the check refuses.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_engine_register_against(GRCORE_Context * context,
    const GLECMA_BuiltAgainst * claimed, GLECMA_Failure * failure, GRCORE_EngineId * out_id);

/**
 * @brief ::glecma_engine_register with the failure record the public call has
 *   no parameter for.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_engine_register_checked(GRCORE_Context * context,
    GLECMA_Failure * failure, GRCORE_EngineId * out_id);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_ENGINE_ENGINE_H */
