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
 * The interpreter's loop, its frames, polls, fuel and the run entry. See
 * interp.h and documentation/design.md ("The interpreter").
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/interp.h"

#include "agent/agent_internal.h"
#include "call/call.h"
#include "core/core_internal.h"
#include "engine/engine.h"
#include "heap/heap.h"
#include "string/str.h"
#include "key/key.h"
#include "object/function.h"
#include "object/methods.h"
#include "realm/realm.h"
#include "value/equal.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/a/activation.h>
#include <ghoti.io/runtime-core/a/call_request.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-core/a/continuation.h>
#include <ghoti.io/runtime-core/a/stack.h>
#include <ghoti.io/runtime-core/a/unwind.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/request.h>

#include <math.h>
#include <string.h>

/* ---- The interpreter's state in the agent --------------------------------------------------- */

typedef struct {
  uint32_t routine;
  GLECMA_Unit * unit;
  uint32_t number; ///< The unit record number the routine's frames carry in their poll identity.
} RoutineRow;

typedef struct {
  uint64_t callback;
  GLECMA_ContinuationFn fn;
} ContinuationRow;

typedef struct GLECMA_Interp GLECMA_Interp;
struct GLECMA_Interp {
  GRCORE_EngineId engine;
  GRCORE_RequestKind guest_kind; ///< An uncaught exception: unwind with GRCORE_ERR_GUEST.
  GRCORE_RequestKind limit_kind; ///< The engine's own limit: unwind with GRCORE_ERR_LIMIT.
  GRCORE_Port * port;
  bool keys_registered;
  GLECMA_InterpStats stats;
  GLECMA_EngineReason reason;
  RoutineRow * routines;
  uint32_t routine_count, routine_capacity;
  ContinuationRow * continuations;
  uint32_t continuation_count, continuation_capacity;
  uint32_t loop_depth; ///< Loops running now.
  bool unwinding; ///< A nested run ended unwound: the natives above it return, then the unwind goes on.
};

/* The dispatch step's top bit says the poll of the operation has been taken
 * and the run paused after it, so a resume continues past the poll instead of
 * taking it twice. Identity readers mask it. */
#define STEP_POLLED UINT32_C(0x80000000)
#define STEP_THROWING UINT32_C(0x40000000)
#define STEP_MASK UINT32_C(0x3fffffff)

/* ---- The two request keys ------------------------------------------------------------------- */

static void unwind_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call, GRCORE_RequestKind kind,
    GRCORE_Result result) {
  (void)context;
  (void)value;
  if (grcore_pollcall_pending(call, kind)) {
    (void)grcore_pollcall_vote(call, GRCORE_VERDICT_UNWIND);
    (void)grcore_pollcall_set_unwind_result(call, result);
  }
}

static void guest_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  GLECMA_Agent * agent = value;
  unwind_poll(context, value, call, agent->interp->guest_kind, GRCORE_ERR_GUEST);
}

static void limit_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  GLECMA_Agent * agent = value;
  unwind_poll(context, value, call, agent->interp->limit_kind, GRCORE_ERR_LIMIT);
}

static const GRCORE_Key guest_key = GRCORE_KEY_INIT(
    .name = "lang-ecmascript uncaught exception", .cardinality = GRCORE_CARDINALITY_ONE,
    .phase = GRCORE_PHASE_DECIDE, .destroy = NULL, .poll = guest_poll, .snapshot_identity = NULL);
static const GRCORE_Key limit_key = GRCORE_KEY_INIT(
    .name = "lang-ecmascript engine limit", .cardinality = GRCORE_CARDINALITY_ONE,
    .phase = GRCORE_PHASE_DECIDE, .destroy = NULL, .poll = limit_poll, .snapshot_identity = NULL);

GLECMA_Result glecma_interp_setup(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  GRCORE_Context * context = agent->context;
  if (agent->interp == NULL) {
    GLECMA_Interp * interp = gcu_allocator_calloc(agent->allocator, 1, sizeof(*interp));
    if (interp == NULL) {
      return glecma_agent_alloc_failed(context, grcore_context_memory_refusals(context), failure);
    }
    agent->interp = interp;
  }
  GLECMA_Interp * interp = agent->interp;
  GLECMA_Result r = glecma_engine_register_checked(context, failure, &interp->engine);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!interp->keys_registered) {
    GRCORE_Result c = grcore_context_request_kind(context, &guest_key, &interp->guest_kind);
    if (c == GRCORE_OK) {
      c = grcore_context_request_kind(context, &limit_key, &interp->limit_kind);
    }
    if (c == GRCORE_OK) {
      c = grcore_context_port(context, &interp->port);
    }
    if (c == GRCORE_OK) {
      c = grcore_context_register(context, &guest_key, agent);
    }
    if (c == GRCORE_OK) {
      c = grcore_context_register(context, &limit_key, agent);
    }
    if (c != GRCORE_OK) {
      GLECMA_Result mapped = glecma_result_from_grcore(c);
      glecma_failure_set(failure, mapped, "The interpreter's request keys were refused", NULL, NULL, 0, NULL);
      return mapped;
    }
    interp->keys_registered = true;
  }
  return GLECMA_OK;
}

void glecma_interp_release(GLECMA_Agent * agent) {
  GLECMA_Interp * interp = agent->interp;
  if (interp == NULL) {
    return;
  }
  if (interp->port != NULL) {
    grcore_port_release(interp->port);
  }
  for (uint32_t i = 0; i < interp->routine_count; i++) {
    glecma_unit_release(interp->routines[i].unit);
  }
  gcu_allocator_free(agent->allocator, interp->routines);
  gcu_allocator_free(agent->allocator, interp->continuations);
  gcu_allocator_free(agent->allocator, interp);
  agent->interp = NULL;
}

GRCORE_EngineId glecma_interp_engine(const GLECMA_Agent * agent) {
  return agent->interp != NULL ? agent->interp->engine : 0;
}

GLECMA_InterpStats glecma_interp_stats(const GLECMA_Agent * agent) {
  GLECMA_InterpStats zero;
  memset(&zero, 0, sizeof(zero));
  return agent->interp != NULL ? agent->interp->stats : zero;
}

GLECMA_EngineReason glecma_interp_reason(const GLECMA_Agent * agent) {
  return agent->interp != NULL ? agent->interp->reason : GLECMA_REASON_NONE;
}

GLECMA_Result glecma_interp_register_routine(GLECMA_Agent * agent, GLECMA_Handle realm, uint32_t routine,
    GLECMA_Unit * unit, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_interp_setup(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Interp * interp = agent->interp;
  if (unit == NULL || unit->code == NULL || routine == 0) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A routine needs an id and a sealed unit", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  // The routine's frames carry a unit record number like any frame's: the record is bound in the
  // given realm (its unit table is where the numbers are made) and holds the unit.
  GLECMA_Handle record = GLECMA_NO_HANDLE;
  GLECMA_UnitRecordView view;
  r = glecma_unit_record_bind(agent, realm, unit->identity, unit->ordinal, &record, failure);
  if (r == GLECMA_OK && (glecma_unit_record_view(agent, record, &view) != GLECMA_OK || view.unit == NULL)) {
    r = glecma_unit_record_install(agent, record, unit, failure);
  }
  if (r == GLECMA_OK && glecma_unit_record_view(agent, record, &view) != GLECMA_OK) {
    r = GLECMA_ERR_INTERNAL;
  }
  if (r != GLECMA_OK) {
    return r;
  }
  for (uint32_t i = 0; i < interp->routine_count; i++) {
    if (interp->routines[i].routine == routine) {
      GLECMA_Unit * old = interp->routines[i].unit;
      interp->routines[i].unit = glecma_unit_retain(unit);
      interp->routines[i].number = view.number;
      glecma_unit_release(old);
      return GLECMA_OK;
    }
  }
  if (interp->routine_count == interp->routine_capacity) {
    uint32_t capacity = interp->routine_capacity != 0 ? interp->routine_capacity * 2u : 8u;
    RoutineRow * rows = gcu_allocator_realloc(agent->allocator, interp->routines, capacity * sizeof(*rows));
    if (rows == NULL) {
      return glecma_agent_alloc_failed(agent->context, grcore_context_memory_refusals(agent->context), failure);
    }
    interp->routines = rows;
    interp->routine_capacity = capacity;
  }
  interp->routines[interp->routine_count].routine = routine;
  interp->routines[interp->routine_count].unit = glecma_unit_retain(unit);
  interp->routines[interp->routine_count].number = view.number;
  interp->routine_count++;
  return GLECMA_OK;
}

/* A declared GC point (RH-17): every raw reference held is invalid afterwards,
 * which the loop honors by holding values in handles and frame slots only and
 * re-reading its frame pointer. */
static void gc_point(GLECMA_Agent * agent, GRHEAP_GcPointKind kind) {
  (void)grheap_gc_point(agent->heap, kind);
}

/* ---- Frames --------------------------------------------------------------------------------- */

static inline uint64_t * frame_slots(GRCORE_Stack * stack, GRCORE_FrameRef frame) {
  return grcore_stack_slots(stack, frame);
}

static inline GLECMA_Unit * frame_unit(const uint64_t * S) {
  return (GLECMA_Unit *)(uintptr_t)S[GLECMA_FRAME_UNIT];
}

/* Pushes a frame for `unit` and fills its header. The values come from handles
 * (a push is a GC point, so none is held as a word across it); a NULL unit's
 * references are undefined. On success the frame's unit reference is counted. */
static GLECMA_Result push_frame(GLECMA_Agent * agent, GLECMA_Unit * unit, GLECMA_Handle function,
    GLECMA_Handle this_value, GLECMA_Handle new_target, GLECMA_Handle evaluation, GLECMA_Handle record,
    uint32_t number_without_record, GRCORE_FrameRef * out_frame, GLECMA_Failure * failure) {
  GRCORE_Stack * stack = grcore_context_stack(agent->context);
  GRCORE_FrameRef frame;
  uint32_t number = number_without_record;
  {
    GLECMA_UnitRecordView view;
    if (record != GLECMA_NO_HANDLE && glecma_unit_record_view(agent, record, &view) == GLECMA_OK) {
      number = view.number;
    }
  }
  GRCORE_Result pushed = grcore_stack_push(stack, agent->interp->engine,
      (size_t)GLECMA_FRAME_HEADER_SLOTS + unit->slot_count, &frame);
  if (pushed != GRCORE_OK) {
    GLECMA_Result mapped = glecma_result_from_grcore(pushed);
    glecma_failure_set(failure, mapped, "A frame could not be pushed", NULL, pushed == GRCORE_ERR_LIMIT ? "guest_depth" : NULL,
        0, NULL);
    return mapped;
  }
  agent->interp->stats.frames_pushed++;
  gc_point(agent, GRHEAP_GC_POINT_FRAME_PUSH);
  uint64_t * S = grcore_stack_slots(stack, frame);
  GLECMA_Value v = GLECMA_UNDEFINED;
  GLECMA_Handle hs[GLECMA_FRAME_OPERATION] = {function, this_value, new_target, GLECMA_NO_HANDLE, evaluation, record};
  for (uint32_t i = 0; i < GLECMA_FRAME_OPERATION; i++) {
    v = GLECMA_UNDEFINED;
    if (hs[i] != GLECMA_NO_HANDLE) {
      (void)glecma_handle_get(agent, hs[i], &v);
    }
    S[i] = v;
  }
  S[GLECMA_FRAME_OPERATION] = glecma_frame_operation(0, 0);
  S[GLECMA_FRAME_ARGUMENTS] = glecma_frame_arguments(GLECMA_FRAME_SCRIPT, 0);
  S[GLECMA_FRAME_NUMBER] = number;
  S[GLECMA_FRAME_UNIT] = (uint64_t)(uintptr_t)glecma_unit_retain(unit);
  for (uint32_t i = 0; i < unit->slot_count; i++) {
    S[GLECMA_FRAME_HEADER_SLOTS + i] = unit->slot_types[i] == GLECMA_SLOT_VALUE ? GLECMA_UNDEFINED : 0;
  }
  *out_frame = frame;
  return GLECMA_OK;
}

/* Releases a frame's hold on its unit and pops it, for a frame that leaves
 * by returning or by an exception the engine propagates. The unwinder's
 * descriptor callback does the same for a frame it abandons. */
static void pop_frame(GLECMA_Agent * agent, GRCORE_Stack * stack, GRCORE_FrameRef frame) {
  uint64_t * S = grcore_stack_slots(stack, frame);
  GLECMA_Unit * unit = S != NULL ? frame_unit(S) : NULL;
  S[GLECMA_FRAME_UNIT] = 0;
  glecma_unit_release(unit);
  (void)agent;
  (void)grcore_stack_pop(stack);
}

static GLECMA_Result bad_prepare(GLECMA_Failure * failure, const char * why) {
  glecma_failure_set(failure, GLECMA_ERR_INVALID, why, NULL, NULL, 0, NULL);
  return GLECMA_ERR_INVALID;
}

static GLECMA_Result prepare_check(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_interp_setup(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (grcore_context_state(agent->context) == GRCORE_CONTEXT_RUNNING) {
    return bad_prepare(failure, "The context is running");
  }
  if (!glecma_value_is_undefined(glecma_agent_root(agent, GLECMA_ROOT_PENDING_EXCEPTION))) {
    return bad_prepare(failure, "A pending exception blocks the next run");
  }
  if (grcore_stack_frame_count(grcore_context_stack(agent->context)) != 0) {
    return bad_prepare(failure, "A run is already prepared or paused");
  }
  (void)grcore_context_clear_request(agent->context, agent->interp->guest_kind);
  (void)grcore_context_clear_request(agent->context, agent->interp->limit_kind);
  agent->interp->unwinding = false;
  return GLECMA_OK;
}

GLECMA_Result glecma_run_prepare_script(GLECMA_Agent * agent, GLECMA_Handle record, GLECMA_Handle this_value,
    GLECMA_Failure * failure) {
  GLECMA_Result r = prepare_check(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_UnitRecordView view;
  if (glecma_unit_record_view(agent, record, &view) != GLECMA_OK || view.unit == NULL) {
    return bad_prepare(failure, "Not a unit record that holds a unit");
  }
  GRCORE_FrameRef frame;
  glecma_agent_set_root(agent, GLECMA_ROOT_RUN_RESULT, GLECMA_UNDEFINED);
  return push_frame(agent, view.unit, GLECMA_NO_HANDLE, this_value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, record, 0, &frame,
      failure);
}

/* The record of a script function: its evaluation names the realm and the
 * source, its ordinal the unit. Made at the bind point when the realm has none. */
static GLECMA_Result function_record(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle * out_evaluation,
    GLECMA_Handle * out_record, GLECMA_Failure * failure) {
  GLECMA_Handle evaluation = GLECMA_NO_HANDLE, realm = GLECMA_NO_HANDLE;
  uint32_t ordinal = 0;
  uint8_t identity[GLECMA_IDENTITY_SIZE];
  GLECMA_Result r = glecma_script_function_info(agent, function, &evaluation, &ordinal, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_evaluation_info(agent, evaluation, &realm, identity, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_unit_record_bind(agent, realm, identity, ordinal, out_record, failure);
  *out_evaluation = evaluation;
  return r;
}

GLECMA_Result glecma_run_prepare_call(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Failure * failure) {
  GLECMA_Result r = prepare_check(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle evaluation, record;
  r = function_record(agent, function, &evaluation, &record, failure);
  GLECMA_UnitRecordView view;
  if (r == GLECMA_OK && (glecma_unit_record_view(agent, record, &view) != GLECMA_OK || view.unit == NULL)) {
    r = bad_prepare(failure, "The function's unit record holds no unit");
  }
  GRCORE_FrameRef frame;
  if (r == GLECMA_OK) {
    glecma_agent_set_root(agent, GLECMA_ROOT_RUN_RESULT, GLECMA_UNDEFINED);
    r = push_frame(agent, view.unit, function, this_value, GLECMA_NO_HANDLE, evaluation, record, 0, &frame, failure);
  }
  if (r == GLECMA_OK) {
    GRCORE_Stack * stack = grcore_context_stack(agent->context);
    uint64_t * S = grcore_stack_slots(stack, frame);
    uint32_t count = 0;
    GLECMA_Value array = GLECMA_UNDEFINED;
    if (arguments != GLECMA_NO_HANDLE && glecma_handle_get(agent, arguments, &array) == GLECMA_OK &&
        !glecma_value_is_undefined(array)) {
      const GLECMA_Value * words = glecma_slots_value_words(array, &count);
      for (uint32_t i = 0; i < count && i < view.unit->param_count; i++) {
        S[GLECMA_FRAME_HEADER_SLOTS + i] = words[i];
      }
    }
    S[GLECMA_FRAME_ARGUMENTS] = glecma_frame_arguments(GLECMA_FRAME_SCRIPT, count);
  }
  (void)glecma_scope_close(agent);
  return r;
}


/* ---- The loop's state ----------------------------------------------------------------------- */

typedef struct {
  GLECMA_Agent * agent;
  GRCORE_Context * context;
  GRCORE_Stack * stack;
  GLECMA_Interp * in;
  GRCORE_FrameRef frame;
  uint64_t * S;
  GLECMA_Unit * unit;
  const uint8_t * code; ///< The stream dispatch reads: the unit record's, or the unit's own bytes.
  uint64_t fuel;        ///< Accumulated, not yet flushed.
  uint64_t instr;       ///< Instructions executed, not yet added to the statistics.
  size_t base;          ///< Frames below the bottom frame of this loop (0 for the run's own).
  bool nested;          ///< A re-entry's loop: it ends when its bottom frame returns or throws.
  GRCORE_ActivationRef activation; ///< A nested loop's REENTRY record.
  GLECMA_Value ret;     ///< A nested loop: the value its bottom frame returned.
} Run;

#define SLOT(r, i) ((r)->S[GLECMA_FRAME_HEADER_SLOTS + (i)])

typedef enum {
  F_NEXT,    ///< The instruction completed; the frame's offset names the next one.
  F_SWITCH,  ///< The top frame changed (a call, a return, a catch): reload.
  F_PAUSE,   ///< The context pauses; the frame says where.
  F_UNWIND,  ///< The run ends unwound (the verdict or the reason is already posted).
  F_END,     ///< The bottom frame returned: the loop is finished.
  F_THROWN   ///< A nested loop: an exception left its bottom frame (it is in the pending slot).
} Flow;

static void run_load(Run * r) {
  r->frame = grcore_stack_top(r->stack);
  r->S = grcore_stack_slots(r->stack, r->frame);
  r->unit = frame_unit(r->S);
  r->code = glecma_unit_record_stream(r->agent, (GLECMA_Value)r->S[GLECMA_FRAME_UNIT_RECORD], r->unit);
}

static void run_init(Run * r, GLECMA_Agent * agent) {
  memset(r, 0, sizeof(*r));
  r->agent = agent;
  r->context = agent->context;
  r->stack = grcore_context_stack(agent->context);
  r->in = agent->interp;
}

static void flush_fuel(Run * r) {
  if (r->fuel != 0) {
    r->in->stats.fuel_charged += r->fuel;
    (void)grcore_context_charge_fuel(r->context, r->fuel);
    r->fuel = 0;
  }
  if (r->instr != 0) {
    r->in->stats.instructions += r->instr;
    r->instr = 0;
  }
}

static inline void save_op(Run * r, uint32_t pc, uint32_t step) {
  r->S[GLECMA_FRAME_OPERATION] = glecma_frame_operation(pc, step);
}

static inline uint32_t cur_pc(const Run * r) {
  return glecma_frame_operation_offset(r->S[GLECMA_FRAME_OPERATION]);
}

static bool top_is_record(const Run * r) {
  GRCORE_FrameKind kind;
  return grcore_stack_frame_kind(r->stack, grcore_stack_top(r->stack), &kind) == GRCORE_OK &&
      kind == GRCORE_FRAME_BOUNDARY;
}

/* Counts the declared C segments of the activation records at a poll: the statistic that
 * story 3a gates. It reads records through core's abstraction and assumes no one native stack. */
static void count_segments(Run * r) {
  size_t n = grcore_activation_count(r->stack);
  uint64_t declared = 0;
  for (size_t i = 0; i < n; i++) {
    GRCORE_ActivationInfo info;
    if (grcore_activation_at(r->stack, i, &info) == GRCORE_OK && info.segment_lo != 0) {
      declared++;
    }
  }
  r->in->stats.c_segments_total += declared;
  if (declared > r->in->stats.max_c_segments) {
    r->in->stats.max_c_segments = declared;
  }
}

static Flow verdict_flow(Run * r, GRCORE_Verdict verdict) {
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (verdict == GRCORE_VERDICT_PAUSE) {
    return F_PAUSE;
  }
  return verdict == GRCORE_VERDICT_UNWIND ? F_UNWIND : F_NEXT;
}

/* One poll of the script frame on top: flushes fuel, counts and asks core
 * with the identity of the frame (record number, the operation's offset; the
 * step is the header's). A pause marks the step so a resume goes on past the
 * poll instead of taking it twice. */
static Flow take_poll(Run * r, GLECMA_PollKindTaken kind) {
  flush_fuel(r);
  count_segments(r);
  r->in->stats.polls[kind]++;
  gc_point(r->agent, GRHEAP_GC_POINT_ENGINE_POLL);
  r->S = grcore_stack_slots(r->stack, r->frame);
  GRCORE_Verdict verdict = grcore_stack_poll(r->context, (uint64_t)r->S[GLECMA_FRAME_NUMBER], cur_pc(r));
  Flow f = verdict_flow(r, verdict);
  if (f == F_PAUSE) {
    r->S[GLECMA_FRAME_OPERATION] |= (uint64_t)STEP_POLLED << 32;
  }
  return f;
}

GLECMA_Result glecma_charge_and_poll(GLECMA_Agent * agent, uint64_t work) {
  GLECMA_Interp * in = agent->interp;
  GRCORE_Location where = {NULL, 0};
  in->stats.polls[GLECMA_POLLED_RUNTIME]++;
  in->stats.runtime_polls++;
  GRCORE_Result res = grcore_runtime_poll(agent->context, work, where);
  if (grcore_context_pause_deferred(agent->context)) {
    in->stats.deferred_pauses++;
  }
  if (res != GRCORE_OK) {
    in->unwinding = true;
    return GLECMA_ERR_LIMIT;
  }
  return GLECMA_OK;
}

/* The loop's use of the wrapper, after work it cannot leave (a native). A pause arriving
 * there is deferred by core to the next poll of a guest frame (RC-4), never turned into
 * a limit unwind; only an unwind result comes back as one. */
static Flow charge_and_poll(Run * r, uint64_t work) {
  flush_fuel(r);
  GLECMA_Result res = glecma_charge_and_poll(r->agent, work);
  r->S = grcore_stack_slots(r->stack, r->frame);
  return res == GLECMA_OK ? F_NEXT : F_UNWIND;
}

/* ---- Ending a run ----------------------------------------------------------------------------- */

/* A nested loop unwinds to its own activation, so the native's C frame below it returns
 * first; the outer loop sees `unwinding` and unwinds the rest. */
static Flow end_unwound(Run * r) {
  flush_fuel(r);
  if (r->nested) {
    (void)grcore_unwind_to_activation(r->stack, r->activation, NULL);
    r->in->unwinding = true;
    return F_UNWIND;
  }
  (void)grcore_context_clear_request(r->context, r->in->guest_kind);
  (void)grcore_context_clear_request(r->context, r->in->limit_kind);
  (void)grcore_unwind_all(r->stack, NULL);
  r->in->unwinding = false;
  return F_UNWIND;
}

/* The engine's own limit (a request of the engine's kind, which the limit key
 * turns into the limit unwind, with the reason recorded for the host). */
static Flow engine_limit(Run * r, GLECMA_EngineReason reason) {
  r->in->reason = reason;
  (void)grcore_port_post(r->in->port, r->in->limit_kind);
  flush_fuel(r);
  if (r->stack != NULL && grcore_stack_frame_count(r->stack) != 0 && !top_is_record(r)) {
    r->S = grcore_stack_slots(r->stack, grcore_stack_top(r->stack));
    (void)grcore_stack_poll(r->context, (uint64_t)r->S[GLECMA_FRAME_NUMBER], cur_pc(r));
  }
  else {
    (void)grcore_poll(r->context, (GRCORE_Location){NULL, 0});
  }
  return end_unwound(r);
}

/* Memory is never catchable: the run ends with core's out-of-memory unwind. */
static Flow end_out_of_memory(Run * r) {
  flush_fuel(r);
  (void)grcore_context_unwind_out_of_memory(r->context);
  return end_unwound(r);
}

/* A host-visible uncaught exception: the pending-exception slot keeps the
 * value, the run unwinds with GRCORE_ERR_GUEST. */
static Flow end_guest(Run * r) {
  (void)grcore_port_post(r->in->port, r->in->guest_kind);
  flush_fuel(r);
  (void)grcore_stack_poll(r->context, (uint64_t)r->S[GLECMA_FRAME_NUMBER], cur_pc(r));
  return end_unwound(r);
}

/* A step's allocation was refused: its frame is exactly at the step's start,
 * so the allocation poll lets the host raise the budget and the step retries. */
static Flow allocation_refused(Run * r, GLECMA_Result result, uint64_t refusals_before) {
  uint64_t refusals = grcore_context_memory_refusals(r->context);
  if (refusals == refusals_before && result != GLECMA_ERR_OOM) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  if (refusals == refusals_before) {
    return end_out_of_memory(r);
  }
  flush_fuel(r);
  count_segments(r);
  r->in->stats.polls[GLECMA_POLLED_ALLOCATION]++;
  GRCORE_Location where = {NULL, 0};
  GRCORE_Verdict verdict = grcore_allocation_poll(r->context, where);
  Flow f = verdict_flow(r, verdict);
  if (f == F_PAUSE) {
    r->in->stats.allocation_retries++;
  }
  return f == F_NEXT ? F_SWITCH : f; // the instruction runs again from its start
}

/* ---- Numbers ---------------------------------------------------------------------------------- */

static int32_t to_int32(double d) {
  if (!isfinite(d)) {
    return 0;
  }
  double m = fmod(trunc(d), 4294967296.0);
  if (m < 0) {
    m += 4294967296.0;
  }
  return (int32_t)(uint32_t)m;
}

/* The loop answers what it can answer without the conversions of story 3:
 * `known` false means the operand wants one. */
static bool truthy(GLECMA_Value v, bool * known) {
  *known = true;
  if (glecma_value_is_undefined(v) || glecma_value_is_null(v)) {
    return false;
  }
  if (glecma_value_is_boolean(v)) {
    return v == GLECMA_TRUE;
  }
  if (glecma_value_is_number(v)) {
    double d = glecma_number_value(v);
    return !(d == 0 || isnan(d));
  }
  if (glecma_value_is_string(v)) {
    return glecma_string_value_length(v) != 0;
  }
  if (glecma_value_is_symbol(v)) {
    return true;
  }
  if (glecma_value_is_object(v)) {
    return true;
  }
  *known = false;
  return false;
}

/* ---- Delivery and throwing -------------------------------------------------------------------- */

static Flow deliver(Run * r, GRCORE_CalleeStatus status, GLECMA_Value word);

static void pop_top(Run * r) {
  pop_frame(r->agent, r->stack, r->frame);
}

/* A throw point: the poll first (it can pause; the throw continues on resume),
 * then the handler search. The exception is already in the pending slot. */
static Flow throw_current(Run * r);
static Flow throw_top(Run * r);
static Flow run_frames(Run * r);

static Flow begin_throw(Run * r, uint32_t pc) {
  save_op(r, pc, STEP_THROWING);
  Flow f = take_poll(r, GLECMA_POLLED_THROW);
  if (f != F_NEXT) {
    return f;
  }
  return throw_current(r);
}

/* Finds the handler for the pending exception, popping frames that have none. A continuation
 * record the exception reaches is delivered the exception (as an error status, once). Entered
 * with the frame whose instruction threw on top. */
static Flow throw_current(Run * r) {
  for (;;) {
    if (top_is_record(r)) {
      GLECMA_Value exception = glecma_agent_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION);
      (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
      return deliver(r, GRCORE_CALLEE_RAISED, exception);
    }
    run_load(r);
    uint32_t pc = cur_pc(r);
    const GLECMA_Handler * h = glecma_unit_handler(r->unit, pc);
    if (h != NULL && h->kind != GLECMA_HANDLER_CATCH) {
      // A finally or an iterator-close handler needs the completion machinery of story 4 (try/finally)
      // and story 5 (iterator closing); the nearest enclosing catch may still catch.
      return engine_limit(r, GLECMA_REASON_UNSUPPORTED);
    }
    if (h != NULL) {
      SLOT(r, h->slot) = glecma_agent_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION);
      (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
      save_op(r, h->target, 0);
      return F_SWITCH;
    }
    if (grcore_stack_frame_count(r->stack) <= r->base + 1) {
      if (r->nested) {
        pop_top(r);
        return F_THROWN;
      }
      return end_guest(r);
    }
    pop_top(r);
  }
}

/* ---- The continuations of resumable natives -------------------------------------------------- */

GLECMA_Result glecma_interp_register_continuation(GLECMA_Agent * agent, uint64_t callback, GLECMA_ContinuationFn fn,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_interp_setup(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Interp * interp = agent->interp;
  if (fn == NULL || callback == 0 || callback == GRCORE_CONTINUATION_STEP_FINISH) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A continuation needs a function and a callback id", NULL, NULL, 0,
        NULL);
    return GLECMA_ERR_INVALID;
  }
  for (uint32_t i = 0; i < interp->continuation_count; i++) {
    if (interp->continuations[i].callback == callback) {
      interp->continuations[i].fn = fn;
      return GLECMA_OK;
    }
  }
  if (interp->continuation_count == interp->continuation_capacity) {
    uint32_t capacity = interp->continuation_capacity != 0 ? interp->continuation_capacity * 2u : 8u;
    ContinuationRow * rows = gcu_allocator_realloc(agent->allocator, interp->continuations, capacity * sizeof(*rows));
    if (rows == NULL) {
      return glecma_agent_alloc_failed(agent->context, grcore_context_memory_refusals(agent->context), failure);
    }
    interp->continuations = rows;
    interp->continuation_capacity = capacity;
  }
  interp->continuations[interp->continuation_count].callback = callback;
  interp->continuations[interp->continuation_count].fn = fn;
  interp->continuation_count++;
  return GLECMA_OK;
}

static GLECMA_ContinuationFn continuation_fn(const GLECMA_Interp * in, uint64_t callback) {
  for (uint32_t i = 0; i < in->continuation_count; i++) {
    if (in->continuations[i].callback == callback) {
      return in->continuations[i].fn;
    }
  }
  return NULL;
}

#define REQUEST_ARGS_MAX 32u
#define SAVED_MAX 32u

GLECMA_Result glecma_interp_request_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle arguments,
    uint64_t callback, uint32_t continuation, GLECMA_Handle saved, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Interp * in = agent->interp;
  if (in == NULL || out == NULL || callback == 0 || callback == GRCORE_CONTINUATION_STEP_FINISH) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "Not a request an engine can make", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value cv = GLECMA_UNDEFINED, av = GLECMA_UNDEFINED, sv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, callee, &cv);
  if (arguments != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, arguments, &av);
  }
  if (saved != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, saved, &sv);
  }
  uint32_t argc = 0, savedc = 0;
  const GLECMA_Value * args = glecma_value_is_undefined(av) ? NULL : glecma_slots_value_words(av, &argc);
  const GLECMA_Value * values = glecma_value_is_undefined(sv) ? NULL : glecma_slots_value_words(sv, &savedc);
  if (argc > REQUEST_ARGS_MAX || savedc > SAVED_MAX) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A request holds at most 32 arguments and 32 saved values", NULL,
        NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  GRCORE_CallRequest request = {.callee_engine = in->engine, .callee = cv, .args = args, .arg_count = argc,
      .callback = callback, .continuation = continuation, .saved = values, .saved_count = savedc};
  GRCORE_Result made = grcore_call_request(grcore_context_stack(agent->context), &request);
  if (made != GRCORE_OK) {
    GLECMA_Result mapped = glecma_result_from_grcore(made);
    glecma_failure_set(failure, mapped, "The call request was refused", NULL, NULL, 0, NULL);
    return mapped;
  }
  out->completion = GLECMA_PENDING;
  return GLECMA_OK;
}

/* ---- Calls ------------------------------------------------------------------------------------ */

typedef enum {
  P_PUSHED,         ///< A callee's frame is on top; the caller waits at its step.
  P_DONE,           ///< The operation completed in C with a value.
  P_DONE_NATIVE,    ///< The same, from a native (which is charged its fixed cost and polls).
  P_THREW,          ///< The exception is in the pending slot.
  P_REFUSED,        ///< An allocation of the engine's own was refused (or another failure; see the result).
  P_NATIVE_REFUSED, ///< An allocation refused inside a host function's C frame: the run ends in memory.
  P_UNWOUND         ///< The run is unwinding (a nested loop ended unwound).
} Performed;

static GLECMA_Unit * routine_unit(const GLECMA_Interp * in, uint32_t routine, uint32_t * out_number) {
  for (uint32_t i = 0; i < in->routine_count; i++) {
    if (in->routines[i].routine == routine) {
      *out_number = in->routines[i].number;
      return in->routines[i].unit;
    }
  }
  return NULL;
}

/* A native made a call request and returned PENDING: takes it. Core pushes the continuation record above
 * the frame the native was called from; the callee and its arguments come back as a handle and a slot array,
 * for the loop to perform as any other call. */
static GLECMA_Result take_request(Run * r, uint32_t step, GLECMA_Handle * out_callee, GLECMA_Handle * out_args) {
  GLECMA_Agent * agent = r->agent;
  GRCORE_CallTarget target;
  if (!grcore_call_request_pending(r->stack) || grcore_call_request_peek(r->stack, &target) != GRCORE_OK) {
    return GLECMA_ERR_INTERNAL;
  }
  GLECMA_Result s = GLECMA_ERR_UNSUPPORTED; // another engine's callee: the foreign seam is story 9's
  if (target.callee_engine == r->in->engine && target.arg_count <= REQUEST_ARGS_MAX) {
    s = glecma_handle_new(agent, (GLECMA_Value)target.callee, out_callee, NULL);
    if (s == GLECMA_OK) {
      s = target.arg_count == 0 ? glecma_handle_new(agent, GLECMA_UNDEFINED, out_args, NULL)
                                : glecma_slots_new(agent, (uint32_t)target.arg_count, out_args, NULL);
    }
  }
  uint64_t words[REQUEST_ARGS_MAX];
  GRCORE_FrameRef record;
  if (s == GLECMA_OK) {
    GRCORE_Result taken = grcore_call_request_take(r->stack, step, words, REQUEST_ARGS_MAX, &record);
    if (taken != GRCORE_OK) {
      s = glecma_result_from_grcore(taken);
    }
  }
  if (s != GLECMA_OK) {
    if (grcore_call_request_pending(r->stack)) {
      (void)grcore_call_request_drop(r->stack);
    }
    return s;
  }
  r->in->stats.boundary_frames++;
  for (size_t i = 0; i < target.arg_count; i++) {
    (void)glecma_slots_set(agent, *out_args, (uint32_t)i, (GLECMA_Value)words[i]);
  }
  gc_point(agent, GRHEAP_GC_POINT_FRAME_PUSH);
  r->S = grcore_stack_slots(r->stack, r->frame);
  return GLECMA_OK;
}

/* Performs a call (or a delegate the callee answered): a script function's frame is pushed above the caller,
 * a native runs inside its own activation record and its answer, a delegate included, is followed in turn;
 * a native's call request becomes a continuation record with the callee's frame above it. A routine is a
 * registered unit whose frame is pushed with the delegate's arguments. The caller's frame is left at
 * (pc, step) before anything is pushed or called. */
static Performed perform_call(Run * r, GLECMA_Handle callee, GLECMA_Handle this_value, GLECMA_Handle args,
    uint32_t routine, uint32_t step, GLECMA_Handle * out_value, GLECMA_Result * out_result) {
  GLECMA_Agent * agent = r->agent;
  for (;;) {
    GLECMA_Unit * unit = NULL;
    GLECMA_Handle evaluation = GLECMA_NO_HANDLE, record = GLECMA_NO_HANDLE;
    GLECMA_Handle function = GLECMA_NO_HANDLE;
    uint32_t number = 0;
    if (routine != GLECMA_ROUTINE_NONE) {
      unit = routine_unit(r->in, routine, &number);
      if (unit == NULL) {
        *out_result = GLECMA_ERR_UNSUPPORTED;
        return P_REFUSED;
      }
      r->in->stats.delegates++;
    } else {
      GLECMA_Value cv = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, callee, &cv);
      uint32_t ordinal;
      if (glecma_value_is_object(cv) &&
          glecma_script_function_info(agent, callee, &evaluation, &ordinal, NULL) == GLECMA_OK) {
        GLECMA_Result s = function_record(agent, callee, &evaluation, &record, NULL);
        GLECMA_UnitRecordView view;
        if (s == GLECMA_OK && (glecma_unit_record_view(agent, record, &view) != GLECMA_OK || view.unit == NULL)) {
          s = GLECMA_ERR_UNSUPPORTED; // not compiled yet: story 3b
        }
        if (s != GLECMA_OK) {
          *out_result = s;
          return P_REFUSED;
        }
        unit = view.unit;
        function = callee;
      } else if (!glecma_is_callable(agent, cv)) {
        GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
        GLECMA_Result s = glecma_outcome_prepare(agent, &o, NULL);
        if (s == GLECMA_OK) {
          s = glecma_throw_type_error(agent, &o, "not a function", NULL);
        }
        *out_result = s;
        return s == GLECMA_OK ? P_THREW : P_REFUSED;
      } else {
        // A native: its own activation record, no conservative segment declared (it holds its values in
        // handles only, as every native of this engine does; an opaque native that holds raw values and
        // re-enters declares its segment at the re-entry).
        flush_fuel(r);
        GRCORE_ActivationRef act;
        GRCORE_Result entered =
            grcore_activation_enter(r->stack, GRCORE_ACTIVATION_NATIVE, r->in->engine, false, NULL, &act);
        if (entered != GRCORE_OK) {
          *out_result = glecma_result_from_grcore(entered);
          return P_REFUSED;
        }
        r->in->stats.native_calls++;
        r->in->stats.activations_native++;
        GRCORE_FrameRef top = grcore_stack_top(r->stack);
        if (!r->nested) {
          // A record on top refuses: it keeps its own position. A re-entry's native is already inside one.
          (void)grcore_stack_callback_begin(r->stack, top, step);
        }
        gc_point(agent, GRHEAP_GC_POINT_NESTED_ACTIVATION);
        gc_point(agent, GRHEAP_GC_POINT_CALL_OUT);
        GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
        GLECMA_Result s = glecma_outcome_prepare(agent, &o, NULL);
        if (s == GLECMA_OK) {
          s = glecma_op_call(agent, callee, this_value, args, &o, NULL);
        }
        r->S = grcore_stack_slots(r->stack, r->frame);
        bool pending = s == GLECMA_OK && o.completion == GLECMA_PENDING;
        (void)grcore_activation_leave(r->stack, act);
        if (r->in->unwinding) {
          // A terminate or budget unwind never crosses a native's C frame: whatever the native
          // returned, the unwind goes on when it has.
          if (grcore_call_request_pending(r->stack)) {
            (void)grcore_call_request_drop(r->stack);
          }
          return P_UNWOUND;
        }
        if (!pending) {
          if (grcore_call_request_pending(r->stack)) {
            (void)grcore_call_request_drop(r->stack); // a request with no PENDING is the native's defect
            *out_result = GLECMA_ERR_INTERNAL;
            return P_REFUSED;
          }
          if (!r->nested) {
            (void)grcore_stack_callback_end(r->stack, top);
          }
        }
        if (s != GLECMA_OK) {
          *out_result = s;
          return (s == GLECMA_ERR_LIMIT || s == GLECMA_ERR_OOM) ? P_NATIVE_REFUSED : P_REFUSED;
        }
        if (o.completion == GLECMA_THREW) {
          return P_THREW;
        }
        if (o.completion == GLECMA_DONE) {
          *out_value = o.value;
          return P_DONE_NATIVE;
        }
        if (pending) {
          s = take_request(r, step, &callee, &args);
          if (s != GLECMA_OK) {
            *out_result = s;
            return (s == GLECMA_ERR_LIMIT || s == GLECMA_ERR_OOM) ? P_REFUSED : P_REFUSED;
          }
          s = glecma_handle_new(agent, GLECMA_UNDEFINED, &this_value, NULL);
          if (s != GLECMA_OK) {
            *out_result = s;
            return P_REFUSED;
          }
          routine = GLECMA_ROUTINE_NONE;
          continue;
        }
        callee = o.value;
        this_value = o.receiver;
        args = o.arguments;
        routine = o.routine;
        continue;
      }
    }
    // Push the frame of `unit` above the caller.
    GRCORE_FrameRef frame;
    GLECMA_Result s = push_frame(agent, unit, function, this_value, GLECMA_NO_HANDLE, evaluation, record, number,
        &frame, NULL);
    if (s != GLECMA_OK) {
      *out_result = s;
      return P_REFUSED;
    }
    uint64_t * S = grcore_stack_slots(r->stack, frame);
    GLECMA_Value array = GLECMA_UNDEFINED;
    uint32_t count = 0;
    if (args != GLECMA_NO_HANDLE && glecma_handle_get(agent, args, &array) == GLECMA_OK &&
        !glecma_value_is_undefined(array)) {
      const GLECMA_Value * words = glecma_slots_value_words(array, &count);
      for (uint32_t i = 0; i < count && i < unit->param_count; i++) {
        S[GLECMA_FRAME_HEADER_SLOTS + i] = words[i];
      }
    }
    S[GLECMA_FRAME_ARGUMENTS] = glecma_frame_arguments(GLECMA_FRAME_SCRIPT, count);
    return P_PUSHED;
  }
}

/* The finish of the instruction a frame waits at: `value` is what the callee returned (or a getter's value),
 * delivered at dispatch step `step`. The frame on top is the instruction's. The rebuilt-frame entry (RC-43)
 * ends here too. */
static Flow finish_at(Run * r, uint32_t step, GLECMA_Value value) {
  uint32_t pc = cur_pc(r);
  GLECMA_Instruction in;
  if (!glecma_decode(r->code, r->unit->code_size, pc, &in) || step >= in.info->step_count) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  switch (in.opcode) {
  case GLECMA_OP_Call:
  case GLECMA_OP_CallWithThis:
  case GLECMA_OP_Construct:
  case GLECMA_OP_GetNamed:
    SLOT(r, in.operands[0]) = value;
    break;
  case GLECMA_OP_SetNamed:
    break;
  default:
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  save_op(r, pc + in.length, 0);
  return F_NEXT;
}

static Flow conclude(Run * r, uint32_t pc, Performed p, GLECMA_Handle value, GLECMA_Result result,
    uint64_t refusals_before);

/* A continuation record's callee returned or raised (`status`, `word`): the continuation runs, with the saved
 * values, exactly once; what it answers is delivered to the frame below as any operation's answer. */
static Flow run_continuation(Run * r, const GRCORE_Continuation * read, const uint64_t * vals,
    GRCORE_CalleeStatus status, uint64_t word) {
  GLECMA_Agent * agent = r->agent;
  r->in->stats.continuations_run++;
  GLECMA_ContinuationFn fn = continuation_fn(r->in, read->callback);
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  size_t count = read->value_count < SAVED_MAX ? read->value_count : SAVED_MAX;
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return end_out_of_memory(r);
  }
  // The words copied out are not roots: handles first (not a GC point), then the array.
  GLECMA_Handle delivered = GLECMA_NO_HANDLE, saved = GLECMA_NO_HANDLE, hs[SAVED_MAX];
  s = glecma_handle_new(agent, (GLECMA_Value)word, &delivered, NULL);
  for (size_t i = 0; i < count && s == GLECMA_OK; i++) {
    s = glecma_handle_new(agent, (GLECMA_Value)vals[i], &hs[i], NULL);
  }
  if (s == GLECMA_OK) {
    s = count == 0 ? glecma_handle_new(agent, GLECMA_UNDEFINED, &saved, NULL)
                   : glecma_slots_new(agent, (uint32_t)count, &saved, NULL);
  }
  for (size_t i = 0; i < count && s == GLECMA_OK; i++) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, hs[i], &v);
    s = glecma_slots_set(agent, saved, (uint32_t)i, v);
  }
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (s == GLECMA_OK) {
    s = glecma_outcome_prepare(agent, &o, NULL);
  }
  Flow f;
  if (s == GLECMA_OK && fn == NULL) {
    s = GLECMA_ERR_INTERNAL;
  }
  if (s == GLECMA_OK) {
    GLECMA_Resume resume = {read->callback, (uint32_t)read->continuation, read->step, status, delivered, saved,
        (uint32_t)count};
    flush_fuel(r);
    gc_point(agent, GRHEAP_GC_POINT_CALL_OUT);
    s = fn(agent, &resume, &o, NULL);
  }
  GRCORE_FrameRef below = grcore_stack_top(r->stack);
  bool below_is_frame = !top_is_record(r);
  if (s == GLECMA_OK && o.completion != GLECMA_PENDING && below_is_frame) {
    (void)grcore_stack_callback_end(r->stack, below);
  }
  if (r->in->unwinding) {
    (void)glecma_scope_close(agent);
    return F_UNWIND;
  }
  if (s != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    if (s == GLECMA_ERR_LIMIT || s == GLECMA_ERR_OOM) {
      return end_out_of_memory(r); // inside a host function's C frame: no retry, never catchable
    }
    return engine_limit(r, s == GLECMA_ERR_UNSUPPORTED ? GLECMA_REASON_UNSUPPORTED : GLECMA_REASON_INTERNAL);
  }
  switch (o.completion) {
  case GLECMA_DONE: {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, o.value, &v);
    (void)glecma_scope_close(agent);
    f = deliver(r, GRCORE_CALLEE_RETURNED, v);
    break;
  }
  case GLECMA_THREW:
    (void)glecma_scope_close(agent);
    f = throw_top(r);
    break;
  case GLECMA_PENDING: {
    // Another request: its record goes above the frame below, and the callee on top of it.
    GLECMA_Handle callee, args, this_value;
    s = take_request(r, 0, &callee, &args);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, GLECMA_UNDEFINED, &this_value, NULL);
    }
    GLECMA_Handle value = GLECMA_NO_HANDLE;
    Performed p = P_REFUSED;
    if (s == GLECMA_OK) {
      p = perform_call(r, callee, this_value, args, GLECMA_ROUTINE_NONE, 0, &value, &s);
    }
    f = conclude(r, UINT32_MAX, p, value, s, refusals_before);
    (void)glecma_scope_close(agent);
    break;
  }
  default:
    (void)glecma_scope_close(agent);
    f = engine_limit(r, GLECMA_REASON_INTERNAL); // a continuation does not delegate
    break;
  }
  return f;
}

/* Delivers an answer to what waits for it: the instruction of the script frame on top (its finish, at the
 * step the frame records), or a continuation record on top (the native's continuation runs). A raised
 * answer is an exception at the operation, or the continuation's error status. */
static Flow deliver(Run * r, GRCORE_CalleeStatus status, GLECMA_Value word) {
  for (;;) {
    if (!top_is_record(r)) {
      run_load(r);
      if (status == GRCORE_CALLEE_RAISED) {
        (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION, word);
        return begin_throw(r, cur_pc(r));
      }
      return finish_at(r, glecma_frame_operation_step(r->S[GLECMA_FRAME_OPERATION]) & STEP_MASK, word);
    }
    GRCORE_Continuation read;
    uint64_t vals[SAVED_MAX];
    GRCORE_FrameRef below;
    GRCORE_Result done = grcore_continuation_finish(r->stack, status, word, &read, vals, SAVED_MAX, &below);
    if (done != GRCORE_OK) {
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    r->frame = below;
    r->S = grcore_stack_slots(r->stack, below);
    if (!top_is_record(r)) {
      run_load(r);
    }
    return run_continuation(r, &read, vals, status, word);
  }
}

/* A record found on top at dispatch (not delivered by this loop's own return): a step-finish record (RC-43)
 * finishes the step it names with the value it carries; a delivered continuation record runs its continuation. */
static Flow run_record(Run * r) {
  GRCORE_FrameRef top = grcore_stack_top(r->stack);
  GRCORE_Continuation read;
  uint64_t vals[SAVED_MAX];
  if (grcore_continuation_read(r->stack, top, &read) != GRCORE_OK || read.status == GRCORE_CALLEE_RUNNING ||
      read.value_count > SAVED_MAX) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  for (size_t i = 0; i < read.value_count; i++) {
    (void)grcore_continuation_value(r->stack, top, i, &vals[i]);
  }
  uint64_t word = read.delivered;
  GRCORE_FrameRef below;
  if (grcore_continuation_resume(r->stack, top, &below) != GRCORE_OK) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  r->frame = below;
  r->S = grcore_stack_slots(r->stack, below);
  if (read.callback == GRCORE_CONTINUATION_STEP_FINISH) {
    r->in->stats.step_finishes++;
    run_load(r);
    if (read.status == GRCORE_CALLEE_RAISED) {
      (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION, (GLECMA_Value)word);
      return begin_throw(r, cur_pc(r));
    }
    return finish_at(r, read.step, (GLECMA_Value)word);
  }
  if (!top_is_record(r)) {
    run_load(r);
  }
  return run_continuation(r, &read, vals, read.status, word);
}

GLECMA_Result glecma_interp_finish(GLECMA_Agent * agent, GRCORE_FrameRef frame, uint32_t step, GLECMA_Value value) {
  Run r;
  run_init(&r, agent);
  r.frame = frame;
  r.S = grcore_stack_slots(r.stack, frame);
  r.unit = frame_unit(r.S);
  r.code = glecma_unit_record_stream(agent, (GLECMA_Value)r.S[GLECMA_FRAME_UNIT_RECORD], r.unit);
  return finish_at(&r, step, value) == F_NEXT ? GLECMA_OK : GLECMA_ERR_INVALID;
}

GLECMA_Result glecma_interp_finish_pending(GLECMA_Agent * agent, GRCORE_FrameRef frame, uint32_t step,
    GLECMA_Value value, bool raised, GLECMA_Failure * failure) {
  GRCORE_Stack * stack = grcore_context_stack(agent->context);
  if (agent->interp == NULL || grcore_stack_top(stack).offset != frame.offset) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "The frame is not the top frame of an engine's stack", NULL, NULL, 0,
        NULL);
    return GLECMA_ERR_INVALID;
  }
  GRCORE_FrameRef record;
  GRCORE_Result pushed = grcore_continuation_push_delivered(stack, agent->interp->engine, step,
      raised ? GRCORE_CALLEE_RAISED : GRCORE_CALLEE_RETURNED, value, NULL, 0, &record);
  if (pushed != GRCORE_OK) {
    GLECMA_Result mapped = glecma_result_from_grcore(pushed);
    glecma_failure_set(failure, mapped, "The step-finish record could not be pushed", NULL, NULL, 0, NULL);
    return mapped;
  }
  return GLECMA_OK;
}

/* ---- Ending an operation ---------------------------------------------------------------------- */

/* The pending exception goes to the frame on top: a script frame's throw point, or a record's continuation. */
static Flow throw_top(Run * r) {
  if (top_is_record(r)) {
    GLECMA_Value exception = glecma_agent_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION);
    (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
    return deliver(r, GRCORE_CALLEE_RAISED, exception);
  }
  run_load(r);
  return begin_throw(r, cur_pc(r));
}

/* What a performed call came to. `pc` names the instruction (UINT32_MAX when the call was a continuation's,
 * which has no step to retry). */
static Flow conclude(Run * r, uint32_t pc, Performed p, GLECMA_Handle value, GLECMA_Result result,
    uint64_t refusals_before) {
  switch (p) {
  case P_PUSHED:
    return F_SWITCH; // the caller waits at its step; the callee's frame is on top
  case P_DONE:
  case P_DONE_NATIVE: {
    Flow f = charge_and_poll(r, 1); // a native's fixed cost; a pause owed is taken at the next guest poll
    if (f != F_NEXT) {
      return f;
    }
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(r->agent, value, &v);
    return deliver(r, GRCORE_CALLEE_RETURNED, v);
  }
  case P_THREW:
    return throw_top(r);
  case P_UNWOUND:
    return end_unwound(r);
  case P_NATIVE_REFUSED:
    if (grcore_context_memory_refusals(r->context) != refusals_before || result == GLECMA_ERR_OOM) {
      return end_out_of_memory(r); // inside a host function's C frame: no retry, never catchable
    }
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  case P_REFUSED:
  default:
    if (!top_is_record(r)) {
      r->S = grcore_stack_slots(r->stack, grcore_stack_top(r->stack));
    }
    if (result == GLECMA_ERR_UNSUPPORTED) {
      return engine_limit(r, GLECMA_REASON_UNSUPPORTED);
    }
    if (result == GLECMA_ERR_LIMIT || result == GLECMA_ERR_OOM) {
      if (pc == UINT32_MAX || top_is_record(r)) {
        // No step to start again from (a continuation's, or a callee pushed above a record).
        if (grcore_context_memory_refusals(r->context) != refusals_before || result == GLECMA_ERR_OOM) {
          return end_out_of_memory(r);
        }
        return engine_limit(r, GLECMA_REASON_INTERNAL);
      }
      save_op(r, pc, 0);
      return allocation_refused(r, result, refusals_before);
    }
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
}

/* ---- One instruction ---------------------------------------------------------------------------- */

static Flow do_return(Run * r, GLECMA_Value value) {
  r->instr++;
  flush_fuel(r);
  if (grcore_stack_frame_count(r->stack) <= r->base + 1) {
    if (r->nested) {
      r->ret = value;
    } else {
      (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_RUN_RESULT, value);
    }
    pop_top(r);
    return F_END;
  }
  pop_top(r);
  return deliver(r, GRCORE_CALLEE_RETURNED, value);
}

static Flow unsupported(Run * r) {
  return engine_limit(r, GLECMA_REASON_UNSUPPORTED);
}

static Flow arith(Run * r, const GLECMA_Instruction * in) {
  GLECMA_Value a = SLOT(r, in->operands[1]);
  GLECMA_Value b;
  switch (in->opcode) {
  case GLECMA_OP_AddImm:
  case GLECMA_OP_SubImm:
  case GLECMA_OP_MulImm:
  case GLECMA_OP_BitAndImm:
  case GLECMA_OP_BitOrImm:
  case GLECMA_OP_ShiftLeftImm:
  case GLECMA_OP_ShiftRightImm:
  case GLECMA_OP_LessThanImm:
  case GLECMA_OP_StrictEqualImm:
    // An immediate is an int32 whenever the form is in use, which an int32 operand shows.
    b = glecma_value_is_int32(a) ? glecma_value_tagged(GLECMA_TAG_INT32, (uint32_t)(int32_t)in->operands[2])
                                 : glecma_number((double)in->operands[2]);
    break;
  default:
    b = SLOT(r, in->operands[2]);
    break;
  }
  uint32_t dst = (uint32_t)in->operands[0];
  if (glecma_value_is_int32(a) && glecma_value_is_int32(b)) {
    // Two int32 words: exact in 64 bits, and the result is one again when it fits (zero has no sign here,
    // so no case needs a -0).
    int64_t x = glecma_value_int32(a), y = glecma_value_int32(b), z64;
    switch (in->opcode) {
    case GLECMA_OP_Add: case GLECMA_OP_AddImm: z64 = x + y; break;
    case GLECMA_OP_Sub: case GLECMA_OP_SubImm: z64 = x - y; break;
    case GLECMA_OP_LessThan: case GLECMA_OP_LessThanImm:
      SLOT(r, dst) = x < y ? GLECMA_TRUE : GLECMA_FALSE;
      return F_NEXT;
    case GLECMA_OP_StrictEqual: case GLECMA_OP_StrictEqualImm: case GLECMA_OP_Equal:
      SLOT(r, dst) = x == y ? GLECMA_TRUE : GLECMA_FALSE;
      return F_NEXT;
    default:
      goto general;
    }
    if (z64 >= INT32_MIN && z64 <= INT32_MAX) {
      SLOT(r, dst) = glecma_value_tagged(GLECMA_TAG_INT32, (uint32_t)(int32_t)z64);
      return F_NEXT;
    }
  }
general:
  if (in->opcode == GLECMA_OP_StrictEqual || in->opcode == GLECMA_OP_StrictNotEqual ||
      in->opcode == GLECMA_OP_StrictEqualImm) {
    bool eq = glecma_is_strictly_equal(a, b);
    SLOT(r, dst) = (eq != (in->opcode == GLECMA_OP_StrictNotEqual)) ? GLECMA_TRUE : GLECMA_FALSE;
    return F_NEXT;
  }
  if (!glecma_value_is_number(a) || !glecma_value_is_number(b)) {
    return unsupported(r); // conversions arrive with story 3
  }
  double x = glecma_number_value(a), y = glecma_number_value(b), z;
  switch (in->opcode) {
  case GLECMA_OP_Add: case GLECMA_OP_AddImm: z = x + y; break;
  case GLECMA_OP_Sub: case GLECMA_OP_SubImm: z = x - y; break;
  case GLECMA_OP_Mul: case GLECMA_OP_MulImm: z = x * y; break;
  case GLECMA_OP_Div: z = x / y; break;
  case GLECMA_OP_Mod: z = fmod(x, y); break;
  case GLECMA_OP_BitAnd: case GLECMA_OP_BitAndImm: z = (double)(to_int32(x) & to_int32(y)); break;
  case GLECMA_OP_BitOr: case GLECMA_OP_BitOrImm: z = (double)(to_int32(x) | to_int32(y)); break;
  case GLECMA_OP_BitXor: z = (double)(to_int32(x) ^ to_int32(y)); break;
  case GLECMA_OP_ShiftLeft: case GLECMA_OP_ShiftLeftImm:
    z = (double)(int32_t)((uint32_t)to_int32(x) << ((uint32_t)to_int32(y) & 31u));
    break;
  case GLECMA_OP_ShiftRight: case GLECMA_OP_ShiftRightImm:
    z = (double)(to_int32(x) >> ((uint32_t)to_int32(y) & 31u));
    break;
  case GLECMA_OP_LessThan: case GLECMA_OP_LessThanImm:
    SLOT(r, dst) = x < y ? GLECMA_TRUE : GLECMA_FALSE;
    return F_NEXT;
  case GLECMA_OP_GreaterThan:
    SLOT(r, dst) = x > y ? GLECMA_TRUE : GLECMA_FALSE;
    return F_NEXT;
  case GLECMA_OP_LessEqual:
    SLOT(r, dst) = x <= y ? GLECMA_TRUE : GLECMA_FALSE;
    return F_NEXT;
  case GLECMA_OP_GreaterEqual:
    SLOT(r, dst) = x >= y ? GLECMA_TRUE : GLECMA_FALSE;
    return F_NEXT;
  case GLECMA_OP_Equal:
    SLOT(r, dst) = x == y ? GLECMA_TRUE : GLECMA_FALSE;
    return F_NEXT;
  case GLECMA_OP_NotEqual:
    SLOT(r, dst) = x != y ? GLECMA_TRUE : GLECMA_FALSE;
    return F_NEXT;
  default:
    return unsupported(r);
  }
  SLOT(r, dst) = glecma_number(z);
  return F_NEXT;
}

/* The calls and the property operations: instructions that can allocate, throw
 * and run script. They run in a handle scope, hold no word across a GC point
 * and write their result only once nothing can fail. */
static Flow object_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle h1 = GLECMA_NO_HANDLE, h2 = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE, args = GLECMA_NO_HANDLE;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  Performed p = P_DONE;
  GLECMA_Result result = GLECMA_OK;
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  uint32_t dst = UINT32_MAX;
  switch (in->opcode) {
  case GLECMA_OP_NewObject: {
    GLECMA_Handle obj;
    s = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &obj, NULL);
    if (s == GLECMA_OK) {
      GLECMA_Value v = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, obj, &v);
      r->S = grcore_stack_slots(r->stack, r->frame);
      SLOT(r, in->operands[0]) = v;
      save_op(r, pc + in->length, 0);
      r->fuel += in->info->cost;
      r->instr++;
      (void)glecma_scope_close(agent);
      return F_NEXT;
    }
    result = s;
    p = P_REFUSED;
    break;
  }
  case GLECMA_OP_GetNamed:
  case GLECMA_OP_SetNamed: {
    bool get = in->opcode == GLECMA_OP_GetNamed;
    uint32_t base = (uint32_t)in->operands[get ? 1 : 0];
    uint32_t name = (uint32_t)in->operands[get ? 2 : 1];
    GLECMA_Value bv = SLOT(r, base);
    if (!glecma_value_is_object(bv)) {
      (void)glecma_scope_close(agent);
      return unsupported(r); // primitive receivers arrive with story 3's conversions
    }
    s = glecma_handle_new(agent, bv, &h1, NULL);
    if (s == GLECMA_OK) {
      const GLECMA_UString * n = &r->unit->names[name];
      s = glecma_atom_from_utf16(agent, n->units, n->length, &key, NULL);
    }
    if (s == GLECMA_OK && !get) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[2]), &h2, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      s = get ? glecma_op_get(agent, h1, key, &o, NULL) : glecma_op_set(agent, h1, key, h2, true, &o, NULL);
    }
    r->S = grcore_stack_slots(r->stack, r->frame);
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
      break;
    }
    dst = get ? (uint32_t)in->operands[0] : UINT32_MAX;
    if (o.completion == GLECMA_THREW) {
      p = P_THREW;
    } else if (o.completion == GLECMA_DONE) {
      value = o.value;
      p = P_DONE;
    } else {
      // A delegate (a getter or setter, or a routine): the instruction waits at the step of its invocation.
      save_op(r, pc, 0);
      p = perform_call(r, o.value, o.receiver, o.arguments, o.routine, 0, &value, &result);
    }
    break;
  }
  case GLECMA_OP_Call:
  case GLECMA_OP_CallWithThis:
  case GLECMA_OP_Construct: {
    if (in->opcode == GLECMA_OP_Construct) {
      (void)glecma_scope_close(agent);
      return unsupported(r); // [[Construct]] arrives with the function stories (3 and 6)
    }
    uint32_t first = (uint32_t)in->operands[2], count = (uint32_t)in->operands[3];
    bool with_this = in->opcode == GLECMA_OP_CallWithThis;
    if (with_this && count == 0) {
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    uint32_t argc = with_this ? count - 1 : count;
    s = glecma_handle_new(agent, SLOT(r, in->operands[1]), &h1, NULL);
    if (s == GLECMA_OK) {
      GLECMA_Value tv = with_this ? SLOT(r, first) : GLECMA_UNDEFINED;
      s = glecma_handle_new(agent, tv, &h2, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_slots_new(agent, argc, &args, NULL);
    }
    if (s == GLECMA_OK) {
      for (uint32_t i = 0; i < argc && s == GLECMA_OK; i++) {
        s = glecma_slots_set(agent, args, i, SLOT(r, first + (with_this ? 1u : 0u) + i));
      }
    }
    r->S = grcore_stack_slots(r->stack, r->frame);
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
      break;
    }
    save_op(r, pc, 0);
    dst = (uint32_t)in->operands[0];
    p = perform_call(r, h1, h2, args, GLECMA_ROUTINE_NONE, 0, &value, &result);
    break;
  }
  default:
    (void)glecma_scope_close(agent);
    return unsupported(r);
  }
  r->S = grcore_stack_slots(r->stack, r->frame);
  Flow f;
  if (p == P_DONE) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, value, &v);
    if (dst != UINT32_MAX) {
      SLOT(r, dst) = v;
    }
    save_op(r, pc + in->length, 0);
    r->fuel += in->info->cost;
    r->instr++;
    f = F_NEXT;
  } else {
    if (p == P_PUSHED || p == P_DONE_NATIVE) {
      r->fuel += in->info->cost;
      r->instr++;
    }
    if (p == P_PUSHED) {
      flush_fuel(r); // the run leaves this frame
    }
    if (p == P_THREW || p == P_REFUSED || p == P_NATIVE_REFUSED) {
      r->S = grcore_stack_slots(r->stack, r->frame);
      if (!top_is_record(r)) {
        save_op(r, pc, 0);
      }
    }
    f = conclude(r, pc, p, value, result, refusals_before);
  }
  (void)glecma_scope_close(agent);
  return f;
}

/* Reads the instruction at `pc` of a verified stream without the bounds a generic decode checks. */
static inline void decode_fast(const uint8_t * bytes, uint32_t pc, GLECMA_Instruction * out) {
  const uint8_t * p = bytes + pc;
  uint32_t scale = 1u;
  uint32_t op = *p++;
  if (op >= GLECMA_PREFIX_WIDE) {
    scale = op == GLECMA_PREFIX_WIDE ? 2u : 4u;
    op = *p++;
  }
  const GLECMA_OpInfo * info = glecma_op_table_entry(op);
  out->opcode = op;
  out->offset = pc;
  out->scale = scale;
  out->info = info;
  uint32_t count = info->operand_count;
  if (scale == 1u) {
    // The narrow form, nearly all of any stream: a byte for each operand and two for a jump's.
    for (uint32_t i = 0; i < count; i++) {
      uint8_t kind = info->operands[i];
      if (kind == GLECMA_OPERAND_JUMP) {
        out->operands[i] = (int64_t)(int16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
        p += 2;
      } else if (kind == GLECMA_OPERAND_IMM) {
        out->operands[i] = (int64_t)(int8_t)p[0];
        p += 1;
      } else {
        out->operands[i] = (int64_t)p[0];
        p += 1;
      }
    }
    out->length = (uint32_t)(p - (bytes + pc));
    return;
  }
  for (uint32_t i = 0; i < count; i++) {
    uint8_t kind = info->operands[i];
    uint32_t width = kind == GLECMA_OPERAND_JUMP ? 4u : scale;
    int64_t v;
    bool is_signed = kind == GLECMA_OPERAND_IMM || kind == GLECMA_OPERAND_JUMP;
    if (width == 2u) {
      uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
      v = is_signed ? (int64_t)(int16_t)u : (int64_t)u;
    } else {
      uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
      v = is_signed ? (int64_t)(int32_t)u : (int64_t)u;
    }
    out->operands[i] = v;
    p += width;
  }
  out->length = (uint32_t)(p - (bytes + pc));
}

/* Executes the instruction the top frame is at, or continues what a pause
 * interrupted. */
static Flow step_frame(Run * r) {
  uint64_t op = r->S[GLECMA_FRAME_OPERATION];
  uint32_t pc = glecma_frame_operation_offset(op);
  uint32_t stp = glecma_frame_operation_step(op);
  bool polled = (stp & STEP_POLLED) != 0;
  if (stp != 0) {
    if ((stp & STEP_THROWING) != 0) {
      if (!polled) {
        return begin_throw(r, pc);
      }
      save_op(r, pc, STEP_THROWING);
      return throw_current(r);
    }
    if ((stp & STEP_MASK) != 0) {
      // A frame at a later dispatch step with nothing above it to finish it: a rebuilt frame names its
      // step with a step-finish record (RC-43), which the dispatch consumes before it gets here.
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
  }
  GLECMA_Instruction in;
  decode_fast(r->code, pc, &in);
  const GLECMA_OpInfo * info = in.info;
  if (info->poll == GLECMA_POLL_ENTRY || info->poll == GLECMA_POLL_BACKEDGE) {
    if (!polled) {
      Flow f = take_poll(r, info->poll == GLECMA_POLL_ENTRY ? GLECMA_POLLED_ENTRY : GLECMA_POLLED_BACKEDGE);
      if (f != F_NEXT) {
        return f;
      }
    }
    save_op(r, pc, 0);
  }
  uint32_t next = pc + in.length;
  switch (in.opcode) {
  case GLECMA_OP_Entry:
    break;
  case GLECMA_OP_Mov:
    SLOT(r, in.operands[0]) = SLOT(r, in.operands[1]);
    break;
  case GLECMA_OP_LoadUndefined: SLOT(r, in.operands[0]) = GLECMA_UNDEFINED; break;
  case GLECMA_OP_LoadNull: SLOT(r, in.operands[0]) = GLECMA_NULL; break;
  case GLECMA_OP_LoadTrue: SLOT(r, in.operands[0]) = GLECMA_TRUE; break;
  case GLECMA_OP_LoadFalse: SLOT(r, in.operands[0]) = GLECMA_FALSE; break;
  case GLECMA_OP_LoadInt: SLOT(r, in.operands[0]) = glecma_number((double)in.operands[1]); break;
  case GLECMA_OP_LoadThis: SLOT(r, in.operands[0]) = r->S[GLECMA_FRAME_THIS]; break;
  case GLECMA_OP_LoadConst: {
    const GLECMA_Constant * k = &r->unit->constants[in.operands[1]];
    if (k->type != GLECMA_CONSTANT_NUMBER) {
      return unsupported(r); // strings and BigInts need the heap: story 3
    }
    double d;
    memcpy(&d, &k->u.number_bits, sizeof(d));
    SLOT(r, in.operands[0]) = glecma_number(d);
    break;
  }
  case GLECMA_OP_Jump:
  case GLECMA_OP_JumpLoop:
    next = (uint32_t)((int64_t)pc + in.operands[0]);
    break;
  case GLECMA_OP_JumpIfTrue:
  case GLECMA_OP_JumpIfFalse: {
    bool known;
    bool t = truthy(SLOT(r, in.operands[0]), &known);
    if (!known) {
      return unsupported(r);
    }
    if (t == (in.opcode == GLECMA_OP_JumpIfTrue)) {
      next = (uint32_t)((int64_t)pc + in.operands[2]);
    }
    break;
  }
  case GLECMA_OP_JumpIfNullish:
  case GLECMA_OP_JumpIfNotNullish: {
    GLECMA_Value v = SLOT(r, in.operands[0]);
    bool nullish = glecma_value_is_undefined(v) || glecma_value_is_null(v);
    if (nullish == (in.opcode == GLECMA_OP_JumpIfNullish)) {
      next = (uint32_t)((int64_t)pc + in.operands[2]);
    }
    break;
  }
  case GLECMA_OP_JumpIfUndefined:
  case GLECMA_OP_JumpIfNotUndefined: {
    bool u = glecma_value_is_undefined(SLOT(r, in.operands[0]));
    if (u == (in.opcode == GLECMA_OP_JumpIfUndefined)) {
      next = (uint32_t)((int64_t)pc + in.operands[2]);
    }
    break;
  }
  case GLECMA_OP_Return:
    r->fuel += info->cost;
    return do_return(r, SLOT(r, in.operands[0]));
  case GLECMA_OP_Throw:
  case GLECMA_OP_Rethrow:
    r->fuel += info->cost;
    (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION, SLOT(r, in.operands[0]));
    r->instr++;
    return begin_throw(r, pc);
  case GLECMA_OP_Add: case GLECMA_OP_Sub: case GLECMA_OP_Mul: case GLECMA_OP_Div: case GLECMA_OP_Mod:
  case GLECMA_OP_ShiftLeft: case GLECMA_OP_ShiftRight: case GLECMA_OP_BitAnd: case GLECMA_OP_BitOr:
  case GLECMA_OP_BitXor: case GLECMA_OP_AddImm: case GLECMA_OP_SubImm: case GLECMA_OP_MulImm:
  case GLECMA_OP_BitAndImm: case GLECMA_OP_BitOrImm: case GLECMA_OP_ShiftLeftImm: case GLECMA_OP_ShiftRightImm:
  case GLECMA_OP_LessThan: case GLECMA_OP_GreaterThan: case GLECMA_OP_LessEqual: case GLECMA_OP_GreaterEqual:
  case GLECMA_OP_Equal: case GLECMA_OP_NotEqual: case GLECMA_OP_StrictEqual: case GLECMA_OP_StrictNotEqual:
  case GLECMA_OP_LessThanImm: case GLECMA_OP_StrictEqualImm: {
    Flow f = arith(r, &in);
    if (f != F_NEXT) {
      return f;
    }
    break;
  }
  case GLECMA_OP_NewObject:
  case GLECMA_OP_GetNamed:
  case GLECMA_OP_SetNamed:
  case GLECMA_OP_Call:
  case GLECMA_OP_CallWithThis:
  case GLECMA_OP_Construct:
    return object_op(r, &in, pc);
  default:
    return unsupported(r);
  }
  r->fuel += info->cost;
  r->instr++;
  save_op(r, next, 0);
  return F_NEXT;
}

/* The top script frame's instructions, one after another, until the run leaves the frame. */
static Flow exec_frame(Run * r) {
  for (;;) {
    Flow f = step_frame(r);
    if (f != F_NEXT) {
      return f;
    }
  }
}

/* The loop: the top frame is a script frame (its instructions run) or a continuation record (the record's
 * delivery runs); everything that changes the top frame comes back here. */
static Flow run_frames_inner(Run * r);

static Flow run_frames(Run * r) {
  GLECMA_Interp * in = r->in;
  in->loop_depth++;
  if (in->loop_depth > in->stats.loop_depth_max) {
    in->stats.loop_depth_max = in->loop_depth;
  }
  Flow f = run_frames_inner(r);
  in->loop_depth--;
  return f;
}

static Flow run_frames_inner(Run * r) {
  for (;;) {
    Flow f;
    if (top_is_record(r)) {
      f = run_record(r);
    } else {
      run_load(r);
      f = exec_frame(r);
    }
    if (f != F_SWITCH && f != F_NEXT) {
      return f;
    }
  }
}

GRCORE_Step glecma_agent_entry(GRCORE_Context * context, void * state) {
  GLECMA_Agent * agent = state;
  Run r;
  run_init(&r, agent);
  r.context = context;
  if (r.in == NULL || grcore_stack_frame_count(r.stack) == 0) {
    return GRCORE_STEP_FINISHED;
  }
  Flow f = run_frames(&r);
  flush_fuel(&r);
  switch (f) {
  case F_PAUSE:
    return GRCORE_STEP_PAUSED;
  case F_END:
    return GRCORE_STEP_FINISHED;
  default:
    return GRCORE_STEP_UNWOUND;
  }
}

/* ---- Re-entry --------------------------------------------------------------------------------- */

GLECMA_Result glecma_interp_reenter(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, const void * segment_lo, const void * segment_hi, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Interp * in = agent->interp;
  if (in == NULL || out == NULL || grcore_context_state(agent->context) != GRCORE_CONTEXT_RUNNING ||
      grcore_stack_frame_count(grcore_context_stack(agent->context)) == 0) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A re-entry is made by a native a run called", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  Run r;
  run_init(&r, agent);
  GRCORE_CSegment segment = {(uintptr_t)segment_lo, (uintptr_t)segment_hi};
  GRCORE_Result entered = grcore_activation_enter(r.stack, GRCORE_ACTIVATION_REENTRY, in->engine, true,
      segment_lo != NULL ? &segment : NULL, &r.activation);
  if (entered != GRCORE_OK) {
    GLECMA_Result mapped = glecma_result_from_grcore(entered);
    glecma_failure_set(failure, mapped, "The re-entry's activation record was refused", NULL, NULL, 0, NULL);
    return mapped;
  }
  in->stats.activations_reentry++;
  gc_point(agent, GRHEAP_GC_POINT_NESTED_ACTIVATION);
  r.nested = true;
  r.base = grcore_stack_frame_count(r.stack);
  r.frame = grcore_stack_top(r.stack);
  r.S = grcore_stack_slots(r.stack, r.frame);
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  GLECMA_Result result = GLECMA_OK;
  uint64_t refusals_before = grcore_context_memory_refusals(r.context);
  Performed p = perform_call(&r, callee, this_value, arguments, GLECMA_ROUTINE_NONE, 0, &value, &result);
  Flow f = F_END;
  GLECMA_Result answer = GLECMA_OK;
  out->completion = GLECMA_DONE;
  switch (p) {
  case P_PUSHED:
    f = run_frames(&r);
    break;
  case P_DONE:
  case P_DONE_NATIVE:
    out->value = value;
    r.ret = GLECMA_UNDEFINED;
    f = F_END;
    p = P_DONE;
    break;
  case P_THREW:
    out->completion = GLECMA_THREW;
    f = F_THROWN;
    break;
  case P_UNWOUND:
    f = F_UNWIND;
    break;
  default:
    answer = (result == GLECMA_ERR_LIMIT || result == GLECMA_ERR_OOM) ? result : GLECMA_ERR_INTERNAL;
    if (answer == GLECMA_ERR_INTERNAL && result == GLECMA_ERR_UNSUPPORTED) {
      answer = GLECMA_ERR_UNSUPPORTED;
    }
    (void)refusals_before;
    f = F_END;
    p = P_REFUSED;
    break;
  }
  flush_fuel(&r);
  if (f == F_UNWIND || f == F_PAUSE) {
    (void)grcore_unwind_to_activation(r.stack, r.activation, NULL);
    in->unwinding = true;
    answer = GLECMA_ERR_LIMIT;
  } else if (f == F_THROWN) {
    out->completion = GLECMA_THREW;
  } else if (f == F_END && p != P_DONE && p != P_REFUSED) {
    GLECMA_Result s = glecma_handle_new(agent, r.ret, &out->value, failure);
    if (s != GLECMA_OK) {
      answer = s;
    }
  }
  (void)grcore_activation_leave(r.stack, r.activation);
  return answer;
}
