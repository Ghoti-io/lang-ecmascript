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
#include "interp/seam.h"
#include "object/methods.h"
#include "unit/frame.h"
#include "unit/records.h"
#include "unit/unit.h"

#include <ghoti.io/runtime-core/a/call_request.h>
#include <ghoti.io/runtime-core/a/continuation.h>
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
  uint64_t polls[8];         ///< By ::GLECMA_PollKindTaken (the enum's count is below this).
  uint64_t instructions;     ///< Executed to completion.
  uint64_t fuel_charged;     ///< Fuel flushed to the context.
  uint64_t frames_pushed;
  uint64_t delegates;        ///< Delegates delivered by the loop.
  uint64_t native_calls;
  uint64_t max_c_segments;   ///< The most declared conservative C segments seen at a poll.
  uint64_t c_segments_total; ///< Their sum over every poll.
  uint64_t activations_native;  ///< Activation records opened for a native call.
  uint64_t activations_reentry; ///< Activation records opened for a re-entry.
  uint64_t boundary_frames;     ///< Continuation records pushed for a native that returned PENDING.
  uint64_t continuations_run;   ///< Continuations run (returned or raised).
  uint64_t step_finishes;       ///< Step-finish records (RC-43) delivered.
  uint64_t runtime_polls;       ///< Charge-and-poll calls.
  uint64_t deferred_pauses;     ///< Of them, those that left a pause owed to the next guest poll.
  uint64_t allocation_retries;  ///< Steps retried after an allocation poll.
  uint64_t function_compiles;   ///< Functions compiled on their first call (a refused or ended attempt counts).
  uint64_t compile_polls;       ///< Polls the compiles took: zero-work runtime polls at the compile interval.
  uint64_t loop_depth_max;      ///< The most loops running at once: 1 for a run, one more per nested re-entry.
  uint32_t unsupported_opcode;  ///< The opcode at which the last run ended with the unsupported reason; UINT32_MAX if not known.
  uint32_t unsupported_offset;  ///< Its offset in its unit.
} GLECMA_InterpStats;

/** @brief The kinds of poll the loop takes, the index of ::GLECMA_InterpStats::polls. */
typedef enum GLECMA_PollKindTaken {
  GLECMA_POLLED_ENTRY = 0,
  GLECMA_POLLED_BACKEDGE,
  GLECMA_POLLED_THROW,
  GLECMA_POLLED_ALLOCATION,
  GLECMA_POLLED_RUNTIME,
  GLECMA_POLLED_BREAK,  ///< The poll of a break patch (execution-model.md, "Patching a code unit").
  GLECMA_POLLED_STEP,   ///< The step poll of the instrumented dispatch.
  GLECMA_POLLED_COUNT
} GLECMA_PollKindTaken;
/* GLECMA_InterpStats::polls holds every kind of poll. */
typedef char glecma_poll_kinds_fit_the_statistic[GLECMA_POLLED_COUNT <= 8 ? 1 : -1];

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
/** @brief What the last run that ended with the unsupported reason lacked: the construct the compiler has not built, or
 *  the instruction the interpreter declined; NULL when none. A literal, valid for the life of the library. */
GLECMA_INTERNAL_API const char * glecma_interp_unsupported_what(const GLECMA_Agent * agent);

/** @brief The native stack left below this call, as the context's limit word has it; 0 when the context has none. */
GLECMA_INTERNAL_API uint64_t glecma_interp_native_headroom(const GLECMA_Agent * agent);

/** @brief Names what a native that ended the run as unsupported lacked, for the test host's record of the pair:
 *  a literal valid for the life of the library. */
GLECMA_INTERNAL_API void glecma_interp_note_unsupported(GLECMA_Agent * agent, const char * what);

/**
 * @brief Registers a unit as the self-hosted routine a delegate in the routine form names. The unit's
 *   parameters are the routine's arguments; its return value is the operation's final value. The unit's
 *   record is bound (and numbered) in `realm`, so the routine's frames carry a record number in their
 *   poll identity as any frame does. Story 3a's image replaces the table; until then the test host
 *   fills it.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_register_routine(GLECMA_Agent * agent, GLECMA_Handle realm,
    uint32_t routine, GLECMA_Unit * unit, GLECMA_Failure * failure);

struct GLECMA_KernelInfo;

/** @brief Registers a test kernel on the agent (see ::glecma_kernel_register_test). */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_register_test_kernel(GLECMA_Agent * agent, uint32_t number,
    const struct GLECMA_KernelInfo * info, GLECMA_Failure * failure);

/** @brief The test kernel of a number on the agent, or NULL. */
GLECMA_INTERNAL_API const struct GLECMA_KernelInfo * glecma_interp_test_kernel(const GLECMA_Agent * agent,
    uint32_t number);

/**
 * @brief Prepares a run of the unit a record holds: pushes the bottom frame
 *   (`this` as given, ::GLECMA_NO_HANDLE for undefined; no function) on the
 *   idle stack.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a record with no unit, a
 *   running context or a pending exception; ::GLECMA_ERR_LIMIT naming the
 *   stack's limit, ::GLECMA_ERR_OOM.
 */
/**
 * @brief The internal entry the public foreign call (`glecma_call_foreign`, milestone 5) will wrap: from inside a
 *   boundary a foreign engine opened into this one (`grcore_boundary_enter` with this engine as the callee), pushes the
 *   frame of the script `record` runs, on the stack above the boundary, so that this engine's loop (`glecma_agent_entry`)
 *   runs it as the foreign engine's callee. The loop may be paused and resumed in it, and a limit unwinds through the
 *   boundary. The boundary is the caller's to leave, once the frames above it are gone.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID when the context is not running inside a boundary or `record` holds no unit.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_push_foreign_call(GLECMA_Agent * agent, GLECMA_Handle record,
    GLECMA_Handle this_value, GLECMA_Failure * failure);

GLECMA_INTERNAL_API GLECMA_Result glecma_run_prepare_script(GLECMA_Agent * agent, GLECMA_Handle record,
    GLECMA_Handle this_value, GLECMA_Failure * failure);

/**
 * @brief The finish of the instruction a frame waits at, for a frame whose callee has already returned
 *   (a frame rebuilt at that dispatch step): delivers `value` at dispatch step `step` and leaves the
 *   frame at the next instruction. The loop's own return from a callee uses the same function. A
 *   rebuilt frame normally goes through runtime-core's step-finish record instead (RC-43: see
 *   ::glecma_interp_finish_pending), which keeps the delivery across a pause.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_finish(GLECMA_Agent * agent, GRCORE_FrameRef frame,
    uint32_t step, GLECMA_Value value);

/**
 * @brief Names the dispatch step a rebuilt frame finishes and the value it finishes with, as a
 *   step-finish record above the frame (runtime-core's `grcore_continuation_push_delivered`): the next
 *   dispatch of the context finds the record, delivers the value to the instruction's finish at
 *   `step` exactly once, and goes on. `raised` delivers `value` as an exception at the operation.
 *   `frame` must be the top frame.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_finish_pending(GLECMA_Agent * agent, GRCORE_FrameRef frame,
    uint32_t step, GLECMA_Value value, bool raised, GLECMA_Failure * failure);

/**
 * @brief The uncaught exception of a run that ended with runtime-core's `GRCORE_ERR_GUEST`: the thrown value in a
 *   new handle of the top scope, and, when `failure` is not NULL, the failure record of the run.
 *
 * No result is appended to ::GLECMA_Result for an uncaught exception. `grcore_run` and `grcore_resume` answer
 * `GRCORE_ERR_GUEST`, the thrown value stays in the agent's pending-exception root (the agent is the engine's keyed
 * per-context state), and this call reads it. The record's `result` is the number of `GRCORE_ERR_GUEST` (a number,
 * not a ::GLECMA_Result: both enums have a nine, and a variable of one never holds the other), its `message` says
 * so, and its `location` is the throw site: the line, column and source offset of the instruction that threw (a
 * callee's exception delivered to its caller, and a rethrow at the end of a finally, keep the first site).
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for no pending exception.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_run_uncaught(GLECMA_Agent * agent, GLECMA_Handle * out_value,
    GLECMA_Failure * failure);

/** @brief The throw site of the uncaught exception as its unit record's number and its instruction offset in that
 *  unit; false when no exception is pending. */
GLECMA_INTERNAL_API bool glecma_run_uncaught_site(const GLECMA_Agent * agent, uint32_t * out_record,
    uint32_t * out_offset);

/** @brief Ends the uncaught state the host has read: the pending exception is dropped, so the next run may be
 *  prepared. Preparing a run while the exception is pending is refused with ::GLECMA_ERR_INVALID. */
GLECMA_INTERNAL_API GLECMA_Result glecma_run_clear_uncaught(GLECMA_Agent * agent);

/**
 * @brief Prepares a call of a script function: the bottom frame, with the
 *   arguments of the slot array (or none for ::GLECMA_NO_HANDLE).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_run_prepare_call(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle this_value, GLECMA_Handle arguments, GLECMA_Failure * failure);

/* ---- Resumable natives: boundary frames and continuation delivery ---------------------------- */

/**
 * @brief What a continuation is given: the status of the callee it waited for, the value it
 *   returned or the exception it raised, and the values the native saved when it returned
 *   ::GLECMA_PENDING. The handles are in a scope the loop opened for the continuation.
 */
typedef struct GLECMA_Resume {
  uint64_t callback;       ///< The callback id the native registered.
  uint32_t continuation;   ///< The continuation index the native named.
  uint32_t step;           ///< The dispatch step of the operation that called the native.
  GRCORE_CalleeStatus status; ///< ::GRCORE_CALLEE_RETURNED or ::GRCORE_CALLEE_RAISED.
  GLECMA_Handle delivered; ///< The callee's value, or the exception it raised.
  GLECMA_Handle saved;     ///< A slot array of the saved values (undefined for none).
  uint32_t saved_count;
} GLECMA_Resume;

/** @brief A continuation: answers as a native does (DONE, THREW, or PENDING again). It is run
 *  once. After ::GRCORE_CALLEE_RAISED, an answer of DONE handles the exception and THREW raises
 *  one (the same or another) at the operation. */
typedef GLECMA_Result (*GLECMA_ContinuationFn)(GLECMA_Agent * agent, const GLECMA_Resume * resume,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/** @brief Registers a continuation under a callback id (non-zero, not
 *  ::GRCORE_CONTINUATION_STEP_FINISH); the same id and function again is a no-op. */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_register_continuation(GLECMA_Agent * agent, uint64_t callback,
    GLECMA_ContinuationFn fn, GLECMA_Failure * failure);

/**
 * @brief A resumable native's request for a guest call: it asks for `callee` (a script function or a
 *   native) to be called with the slot array `arguments` and for the continuation `callback` /
 *   `continuation` to be run with the result and the values of the slot array `saved`; it answers
 *   with `out` set to ::GLECMA_PENDING and returns at once, touching nothing else. A callee that is
 *   not callable fails the call as a TypeError.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_request_call(GLECMA_Agent * agent, GLECMA_Handle callee,
    GLECMA_Handle arguments, uint64_t callback, uint32_t continuation, GLECMA_Handle saved, GLECMA_Outcome * out,
    GLECMA_Failure * failure);

/* ---- Work the loop cannot leave: the charge-and-poll wrapper, and re-entry --------------------- */

/**
 * @brief The one charge-and-poll wrapper over `grcore_runtime_poll`, for work proportional to data in
 *   a kernel, a helper or a native: charges `work` fuel units and polls. A pause verdict is deferred
 *   to the next poll of a guest frame (RC-4) and never returns here; only an unwind does.
 * @return ::GLECMA_OK to go on; ::GLECMA_ERR_LIMIT when the run is unwinding (the caller returns it
 *   to the loop at once, touching nothing more).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_charge_and_poll(GLECMA_Agent * agent, uint64_t work);

/**
 * @brief An opaque native calling back into script (a re-entry): opens a nested activation that
 *   declares the C segment `[segment_lo, segment_hi)` the caller's raw values may live in (both NULL
 *   for none), runs `callee` to completion in a loop of its own and closes the activation. The
 *   nested run draws on the parent's budgets and cannot pause to the host: a pause verdict inside it
 *   unwinds the run. `out` is DONE with the value, or THREW.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT when the run is unwinding (nothing more may be done).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_reenter(GLECMA_Agent * agent, GLECMA_Handle callee,
    GLECMA_Handle this_value, GLECMA_Handle arguments, const void * segment_lo, const void * segment_hi,
    GLECMA_Outcome * out, GLECMA_Failure * failure);

/**
 * @brief Whether the frame can be restarted exactly (execution-model.md, "Replacing and re-entering"): re-entered
 *   at its start with the arguments it was called with, or ::GLECMA_RESTART_OK's reason not to.
 */
GLECMA_INTERNAL_API GLECMA_RestartAnswer glecma_interp_restartable(GLECMA_Agent * agent, GRCORE_FrameRef frame);

/**
 * @brief Restarts the frame: the frames above it are dropped, its slots are what a fresh call makes (a function that
 *   may write its parameters gets the originals from the side stack), its environment is the function's captured one
 *   and its operation is the first instruction. For a paused context.
 * @return ::GLECMA_ERR_INVALID for a frame that is not restartable; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_restart(GLECMA_Agent * agent, GRCORE_FrameRef frame,
    GLECMA_Failure * failure);

/**
 * @brief What the own `caller` of a sloppy plain function answers now (documentation/design.md, "`caller` and
 *   `arguments`"): the function whose frame is below the function's topmost frame, or null. Null when the function is
 *   not on the stack, when nothing but top-level code is below it, when the caller is strict code, a public built-in
 *   that does not only forward the call, or a tail call left no frame for it. Never a built-in or a private helper.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_function_caller(GLECMA_Agent * agent, GLECMA_Value function,
    GLECMA_Handle out);

/** @brief What the own `arguments` of a sloppy plain function answers now: a new, unmapped copy of the arguments of
 *  its topmost frame, or null when it is not on the stack. A parameter the frame holds reads as it is now. */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_function_arguments(GLECMA_Agent * agent, GLECMA_Value function,
    GLECMA_Handle out);

/** @brief Defines the @@iterator of an arguments object: %Array.prototype.values% of the realm, whatever the program has
 *  made of `Array.prototype` since (clauses 10.4.4.6 step 7 and 10.4.4.7 step 20). A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_interp_define_arguments_iterator(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle object);

/** @brief The engine's entry function for `grcore_run`; `state` is the agent. */
GLECMA_INTERNAL_API GRCORE_Step glecma_agent_entry(GRCORE_Context * context, void * state);

/* ---- The pump ------------------------------------------------------------------------------- */

/** @brief Why a pump ended. */
typedef enum {
  GLECMA_PUMP_IDLE,  ///< No job and no asynchronous wait is left, and the host waits for nothing.
  GLECMA_PUMP_WOKEN, ///< A request came and its handlers let the run go on: the host looks for what it waits for.
  GLECMA_PUMP_LIMIT  ///< The host's time has come.
} GLECMA_PumpEnd;

/**
 * @brief One pump of an agent: the `state` of ::glecma_agent_pump. It must live until the run has ended.
 */
typedef struct {
  GLECMA_Agent * agent;
  /** The host has something to wait for (mail, a timer): then the pump waits when no job is left. Without it the pump waits
   *  while an asynchronous wait of the agent's is not settled, which may be for ever: `until_ns` bounds that. */
  bool host_waits;
  /** When to come back to the host at the latest, on the clock of ::glecma_agent_now; INT64_MAX for no such time. */
  int64_t until_ns;
  GLECMA_PumpEnd end; ///< Written when the run finishes.
} GLECMA_Pump;

/** @brief Before a run of ::glecma_agent_pump, as the prepare calls are before one of ::glecma_agent_entry. The jobs' realm
 *  is their own; between them the realm current now is.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a running or paused context, or a pending exception. */
GLECMA_INTERNAL_API GLECMA_Result glecma_pump_prepare(GLECMA_Agent * agent, GLECMA_Failure * failure);

/**
 * @brief The entry function for `grcore_run` of an agent with no script to run: runs the jobs that are queued, then waits
 *   for a request or the host's time. `state` is a ::GLECMA_Pump.
 *
 * It returns to the host for whatever is the host's: a timer or a message is run as a script or a call of its own, and then
 * the host pumps again. A host wakes the pump by posting a request kind of its own, whose handler clears it; that may happen inside
 * a job, and then the pump returns when the jobs are done.
 *
 * **A pause.** The poll after a wait has no guest frame. A handler that votes to pause there pauses the run with an empty
 * stack; resuming goes on with the pump.
 */
GLECMA_INTERNAL_API GRCORE_Step glecma_agent_pump(GRCORE_Context * context, void * state);

/** @brief The name the interpreter gives a frame of anonymous code. */
#define GLECMA_ANONYMOUS_CODE_NAME "<anonymous>"

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_INTERP_INTERP_H */
