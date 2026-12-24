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
 * What a WeakRef keeps in its internal slot (documentation/design.md, "Weak references"): a cell that holds [[WeakRefTarget]] weakly.
 * Never installed.
 */

#ifndef GHOTI_IO_GLECMA_COLLECTION_WEAK_REF_H
#define GHOTI_IO_GLECMA_COLLECTION_WEAK_REF_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/type.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief A WeakRef's cell. */
typedef struct GLECMA_WeakRef {
  GLECMA_Value target; ///< Held weakly, and read by ::glecma_weak_ref_read alone; 0 when the target has died.
  uint64_t kept_turn;  ///< The agent's turn when the target was last added to its kept objects; 0: never.
} GLECMA_WeakRef;

/** @brief The cell's heap type. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_weak_ref_type(void);

/** @brief A new cell for a target. */
GLECMA_INTERNAL_API GLECMA_Result glecma_weak_ref_new(GLECMA_Agent * agent, GLECMA_Handle target, GLECMA_Handle * out_ref,
    GLECMA_Failure * failure);

/**
 * @brief Puts the target in `out`, or undefined when it has died, and AddToKeptObjects (clause 9.11): it stays alive until the kept
 *   objects are cleared. Each cell is in that list once at most.
 * @return ::GLECMA_OK, or a refusal for memory; `out` then still holds the target.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_weak_ref_read(GLECMA_Agent * agent, GLECMA_Handle ref, GLECMA_Handle out,
    GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_COLLECTION_WEAK_REF_H */
