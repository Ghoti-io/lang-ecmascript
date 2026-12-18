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
 * The interpreter: verified bytecode on runtime-core's guest-stack frames.
 * Never installed.
 *
 * **One loop per run.** Each script call pushes one frame (unit/frame.h);
 * the loop never recurses in C for a script call, and no engine code
 * re-enters it. An instruction that must run script returns the call form of
 * the three-way result (or a routine's), the loop pushes the callee's frame
 * and, when it returns, delivers its value to the instruction's finish at the
 * recorded dispatch step. A paused context is guest frames only.
 *
 * **A run** is `grcore_run(context, glecma_agent_entry, agent, &outcome)`
 * after one of the prepare calls pushed the bottom frame on the idle stack:
 * the frame is the request. The produced value is in the agent's run result
 * slot; an uncaught exception unwinds the run with `GRCORE_ERR_GUEST` and
 * stays in the pending-exception slot.
 */

#ifndef GHOTI_IO_GLECMA_SRC_INTERP_INTERP_H
#define GHOTI_IO_GLECMA_SRC_INTERP_INTERP_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "unit/frame.h"
#include "unit/records.h"
#include "unit/unit.h"

#include <ghoti.io/runtime-core/b/run.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The engine reasons a limit unwind carries (the engine's own; core
 *  records only that a limit unwound the run). */
typedef enum GLECMA_EngineReason {
  GLECMA_REASON_NONE = 0,
  GLECMA_REASON_UNSUPPORTED, ///< Work not built yet: never public, never catchable.
  GLECMA_REASON_INTERNAL,    ///< A host-level refusal that is not memory.
  GLECMA_REASON_COUNT
} GLECMA_EngineReason;

/** @brief What the interpreter has counted: for the gates and the harness. */
typedef struct GLECMA_InterpStats {
  uint64_t polls[6];         ///< By ::GLECMA_PollKindTaken.
  uint64_t instructions;     ///< Executed to completion.
  uint64_t fuel_charged;     ///< Fuel flushed to the context.
  uint64_t frames_pushed;
  uint64_t delegates;        ///< Delegates delivered by the loop.
  uint64_t native_calls;
  uint64_t max_c_segments;   ///< The most declared conservative C segments seen at a poll.
  uint64_t c_segments_total; ///< Their sum over every poll.
} GLECMA_InterpStats;

/** @brief The kinds of poll the loop takes, the index of ::GLECMA_InterpStats::polls. */
typedef enum GLECMA_PollKindTaken {
  GLECMA_POLLED_ENTRY = 0,
  GLECMA_POLLED_BACKEDGE,
  GLECMA_POLLED_THROW,
  GLECMA_POLLED_ALLOCATION,
  GLECMA_POLLED_RUNTIME,
  GLECMA_POLLED_COUNT
} GLECMA_PollKindTaken;

/** @brief Registers the engine with the context, its two request keys and the
 *  port that posts them; idempotent. Refused while the context runs. */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_setup(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief Frees what the interpreter holds (the agent's destructor calls it). */
GLECMA_INTERNAL_API void glecma_interp_release(GLECMA_Agent * agent);

/** @brief The engine's id in the agent's context; 0 before setup. */
GLECMA_INTERNAL_API GRCORE_EngineId glecma_interp_engine(const GLECMA_Agent * agent);

/** @brief The interpreter's counters; all zero before setup. */
GLECMA_INTERNAL_API GLECMA_InterpStats glecma_interp_stats(const GLECMA_Agent * agent);

/** @brief The reason the last limit unwind of the engine's own recorded. */
GLECMA_INTERNAL_API GLECMA_EngineReason glecma_interp_reason(const GLECMA_Agent * agent);

/**
 * @brief Registers a unit as the self-hosted routine a delegate in the
 *   routine form names. The unit's parameters are the routine's arguments; its
 *   return value is the operation's final value. Story 3a's image replaces
 *   the table; until then the test host fills it.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_register_routine(GLECMA_Agent * agent, uint32_t routine,
    GLECMA_Unit * unit, GLECMA_Failure * failure);

/**
 * @brief Prepares a run of the unit a record holds: pushes the bottom frame
 *   (`this` as given, ::GLECMA_NO_HANDLE for undefined; no function) on the
 *   idle stack.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a record with no unit, a
 *   running context or a pending exception; ::GLECMA_ERR_LIMIT naming the
 *   stack's limit, ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_run_prepare_script(GLECMA_Agent * agent, GLECMA_Handle record,
    GLECMA_Handle this_value, GLECMA_Failure * failure);

/**
 * @brief Prepares a call of a script function: the bottom frame, with the
 *   arguments of the slot array (or none for ::GLECMA_NO_HANDLE).
 */
/** @brief The finish of the instruction a frame waits at (its dispatch step 1): delivers `value`
 *  as the callee's answer and leaves the frame at the next instruction. For a frame rebuilt at that
 *  step, as for the loop's own return from a callee. */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_finish(GLECMA_Agent * agent, GRCORE_FrameRef frame,
    GLECMA_Value value);

GLECMA_INTERNAL_API GLECMA_Result glecma_run_prepare_call(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle this_value, GLECMA_Handle arguments, GLECMA_Failure * failure);

/** @brief The engine's entry function for `grcore_run`; `state` is the agent. */
GLECMA_INTERNAL_API GRCORE_Step glecma_agent_entry(GRCORE_Context * context, void * state);

/** @brief The name the interpreter gives a frame of anonymous code. */
#define GLECMA_ANONYMOUS_CODE_NAME "<anonymous>"

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_INTERP_INTERP_H */
