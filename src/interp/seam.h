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
 * What a context keeps for a tool (a debugger, a coverage tool) and for no one else: the per-context copy of a code
 * unit's stream that a patch changes, the dispatch mode and the counts its actions keep, and the debugger-owned side
 * stack that makes a restart exact. M3 builds the mechanisms and no tool (execution-model.md, "Patching a code unit",
 * "Replacing and re-entering"); a test stands in for the tool. Never installed.
 *
 * Every state here belongs to one agent and is touched by the thread that owns its context, so none of it locks.
 * An agent that is never patched, never instrumented and never attached holds a NULL pointer to all of it, and the
 * loop pays one load of that pointer when a frame is loaded.
 */

#ifndef GHOTI_IO_GLECMA_SRC_INTERP_SEAM_H
#define GHOTI_IO_GLECMA_SRC_INTERP_SEAM_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "unit/unit.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The agent's tool state. Opaque. */
typedef struct GLECMA_Seam GLECMA_Seam;

/* ---- Patches ------------------------------------------------------------------------------- */

/** @brief The two patch kinds. A site may hold both. */
typedef enum GLECMA_PatchKind {
  GLECMA_PATCH_BREAK = 1u, ///< A user breakpoint: the Break poll, and a stop. Refused in a privileged unit.
  GLECMA_PATCH_PROBE = 2u, ///< The engine's own: a tool action (a hit counted), never a stop. Any instruction of any unit.
} GLECMA_PatchKind;

/**
 * @brief Places a patch of `kind` over the instruction at `offset` of the unit `record` holds, in this context's copy
 *   of the unit's stream (made at the first patch; the shared stream is never written). A record of any realm that
 *   holds the same unit reads the same copy.
 *
 * @return ::GLECMA_OK (a patch already there is not an error); ::GLECMA_ERR_INVALID for a record with no unit, an
 *   offset that starts no instruction, or a break patch in a privileged unit; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_patch_set(GLECMA_Agent * agent, GLECMA_Handle record, uint32_t offset,
    GLECMA_PatchKind kind, GLECMA_Failure * failure);

/** @brief Removes a patch of `kind`; the copy is freed with the last patch. ::GLECMA_ERR_INVALID for none there. */
GLECMA_INTERNAL_API GLECMA_Result glecma_patch_clear(GLECMA_Agent * agent, GLECMA_Handle record, uint32_t offset,
    GLECMA_PatchKind kind, GLECMA_Failure * failure);

/** @brief The patched sites of the record's unit in this context. */
GLECMA_INTERNAL_API uint32_t glecma_patch_count(const GLECMA_Agent * agent, GLECMA_Handle record);

/** @brief The record's unit's private copy of its stream, or NULL while it has none. */
GLECMA_INTERNAL_API const uint8_t * glecma_patch_copy(const GLECMA_Agent * agent, GLECMA_Handle record);

/** @brief How many times execution reached the probe patch at `offset`; 0 for none. */
GLECMA_INTERNAL_API uint64_t glecma_patch_probe_hits(const GLECMA_Agent * agent, GLECMA_Handle record, uint32_t offset);

/** @brief The copy of `unit`'s stream, or NULL (the loop's frame load). */
GLECMA_INTERNAL_API const uint8_t * glecma_seam_stream(const GLECMA_Seam * seam, const GLECMA_Unit * unit);

/** @brief The patch kinds at `offset` of `unit` (a ::GLECMA_PatchKind mask). */
GLECMA_INTERNAL_API uint32_t glecma_seam_kinds(const GLECMA_Seam * seam, const GLECMA_Unit * unit, uint32_t offset);

/** @brief Counts a probe hit at `offset` of `unit`. */
GLECMA_INTERNAL_API void glecma_seam_probe_hit(GLECMA_Seam * seam, const GLECMA_Unit * unit, uint32_t offset);

/* ---- The dispatch mode --------------------------------------------------------------------- */

/** @brief The actions of the instrumented dispatch; none armed is the normal dispatch. */
typedef enum GLECMA_DispatchAction {
  GLECMA_ACTION_STEP_POLL = 1u, ///< A poll at each breakable location (the stepping dispatch).
  GLECMA_ACTION_COUNT = 2u,     ///< A count at each block leader (coverage).
} GLECMA_DispatchAction;

/**
 * @brief Arms `actions` (a mask; 0 selects the normal dispatch) for the context. The mode takes effect before the
 *   next instruction: from a poll the loop is in, at its end; at a stop, when the run resumes.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_dispatch_set_actions(GLECMA_Agent * agent, uint32_t actions,
    GLECMA_Failure * failure);

/** @brief The armed actions. */
GLECMA_INTERNAL_API uint32_t glecma_dispatch_actions(const GLECMA_Agent * agent);

/** @brief The times the count action reached the block leader at `offset` of the unit record number `record`. */
GLECMA_INTERNAL_API uint64_t glecma_dispatch_block_count(const GLECMA_Agent * agent, uint32_t record, uint32_t offset);

/** @brief The actions armed, read by the loop; 0 without a seam. */
GLECMA_INTERNAL_API uint32_t glecma_seam_actions(const GLECMA_Seam * seam);

/** @brief Counts the arrival at a block leader. False when memory for the row was refused. */
GLECMA_INTERNAL_API bool glecma_seam_count_block(GLECMA_Agent * agent, uint32_t record, uint32_t offset);

/* ---- The side stack and exact restart ----------------------------------------------------- */

/** @brief Why a frame cannot be restarted, or ::GLECMA_RESTART_OK. */
typedef enum GLECMA_RestartAnswer {
  GLECMA_RESTART_OK = 0,
  GLECMA_RESTART_NOT_A_SCRIPT_FRAME, ///< A native or a boundary frame, or not a frame.
  GLECMA_RESTART_COROUTINE,          ///< The frame of a generator or async function: its progress lives in its object.
  GLECMA_RESTART_BELOW_OPAQUE_HOST,  ///< An opaque host frame (a nested activation) is above it.
  GLECMA_RESTART_NO_COPY,            ///< It may write its parameters and no copy was taken: pushed before the attach, or refused.
  GLECMA_RESTART_FRAMES_ABOVE_NOT_SCRIPT, ///< A frame above it is no script frame, so it cannot be dropped.
} GLECMA_RestartAnswer;

/**
 * @brief Selects the attached push path for the context: from now on the frame push of a function that may write
 *   its parameters copies its arguments to the side stack, which holds at most `budget_bytes` (a test's stand-in for
 *   the debugger's budget). A push the budget refuses is made and is not restartable.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_sidestack_attach(GLECMA_Agent * agent, uint64_t budget_bytes,
    GLECMA_Failure * failure);

/** @brief Selects the detached path: the copies are dropped and nothing is copied. */
GLECMA_INTERNAL_API void glecma_sidestack_detach(GLECMA_Agent * agent);

/** @brief Whether the attached push path is selected. */
GLECMA_INTERNAL_API bool glecma_sidestack_attached(const GLECMA_Agent * agent);

/** @brief Bytes the side stack holds, and the copies refused for the budget. */
GLECMA_INTERNAL_API uint64_t glecma_sidestack_bytes(const GLECMA_Agent * agent);
GLECMA_INTERNAL_API uint64_t glecma_sidestack_refused(const GLECMA_Agent * agent);
/** @brief Copies taken since the attach. */
GLECMA_INTERNAL_API uint64_t glecma_sidestack_copies(const GLECMA_Agent * agent);

/** @brief Whether the seam is attached (the loop's test at a frame push). */
GLECMA_INTERNAL_API bool glecma_seam_attached(const GLECMA_Seam * seam);

/** @brief Drops every entry at depth `depth` or above (the frame push at `depth` replaces them). */
GLECMA_INTERNAL_API void glecma_seam_side_truncate(GLECMA_Seam * seam, uint32_t depth);

/**
 * @brief Records the `count` argument values of the frame at `depth` whose unit record number is `record`.
 * @return false (nothing recorded, the refusal counted) when the budget or memory refuses.
 */
GLECMA_INTERNAL_API bool glecma_seam_side_push(GLECMA_Agent * agent, uint32_t depth, uint32_t record,
    const GLECMA_Value * values, uint32_t count);

/** @brief The copy for the frame at `depth` of record number `record`: its values and count; false for none. */
GLECMA_INTERNAL_API bool glecma_seam_side_find(const GLECMA_Seam * seam, uint32_t depth, uint32_t record,
    const GLECMA_Value ** values, uint32_t * count);

/** @brief Frees all of it (the agent's destructor). */
GLECMA_INTERNAL_API void glecma_seam_release(GLECMA_Agent * agent);

/* ---- What the descriptor's debugger calls read (engine/debug.c) --------------------------------- */

/** @brief Registers `name` as a source whose tree of units begins at `unit` (a counted reference is taken). The same
 *  name again replaces the unit. The descriptor's breakable_locations answers for a registered name. */
GLECMA_INTERNAL_API GLECMA_Result glecma_debug_source_add(GLECMA_Agent * agent, const char * name, GLECMA_Unit * unit,
    GLECMA_Failure * failure);
GLECMA_INTERNAL_API const GLECMA_Unit * glecma_debug_source_find(const GLECMA_Agent * agent, const char * name);

/** @brief Asks for the function of unit record `record_number` to be stepped over as library code, or not. */
GLECMA_INTERNAL_API GLECMA_Result glecma_debug_blackbox_set(GLECMA_Agent * agent, uint64_t record_number, bool on,
    GLECMA_Failure * failure);
GLECMA_INTERNAL_API bool glecma_debug_blackboxed(const GLECMA_Agent * agent, uint64_t record_number);

/** @brief Marks the frame the next push will make (`frame_index`, from the bottom of the guest stack) as the outermost
 *  frame of a debugger evaluation, until the matching leave. Marks nest. */
GLECMA_INTERNAL_API GLECMA_Result glecma_debug_evaluation_enter(GLECMA_Agent * agent, uint32_t frame_index,
    GLECMA_Failure * failure);
GLECMA_INTERNAL_API void glecma_debug_evaluation_leave(GLECMA_Agent * agent);
GLECMA_INTERNAL_API bool glecma_debug_evaluation_boundary(const GLECMA_Agent * agent, uint32_t frame_index);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_INTERP_SEAM_H */
