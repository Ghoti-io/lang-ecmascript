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
} RoutineRow;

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

GLECMA_Result glecma_interp_register_routine(GLECMA_Agent * agent, uint32_t routine, GLECMA_Unit * unit,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_interp_setup(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Interp * interp = agent->interp;
  if (unit == NULL || unit->code == NULL || routine == 0) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A routine needs an id and a sealed unit", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  for (uint32_t i = 0; i < interp->routine_count; i++) {
    if (interp->routines[i].routine == routine) {
      GLECMA_Unit * old = interp->routines[i].unit;
      interp->routines[i].unit = glecma_unit_retain(unit);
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
    GRCORE_FrameRef * out_frame, GLECMA_Failure * failure) {
  GRCORE_Stack * stack = grcore_context_stack(agent->context);
  GRCORE_FrameRef frame;
  uint32_t number = 0;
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
  return push_frame(agent, view.unit, GLECMA_NO_HANDLE, this_value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, record, &frame,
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
    r = push_frame(agent, view.unit, function, this_value, GLECMA_NO_HANDLE, evaluation, record, &frame, failure);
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
  uint64_t fuel; ///< Accumulated, not yet flushed.
} Run;

#define SLOT(r, i) ((r)->S[GLECMA_FRAME_HEADER_SLOTS + (i)])

typedef enum {
  F_NEXT,    ///< The instruction completed; the frame's offset names the next one.
  F_SWITCH,  ///< The top frame changed (a call, a return, a catch): reload.
  F_PAUSE,   ///< The context pauses; the frame says where.
  F_UNWIND,  ///< The run ends unwound (the verdict or the reason is already posted).
  F_END      ///< The bottom frame returned: the run is finished.
} Flow;

static void run_load(Run * r) {
  r->frame = grcore_stack_top(r->stack);
  r->S = grcore_stack_slots(r->stack, r->frame);
  r->unit = frame_unit(r->S);
}

static void flush_fuel(Run * r) {
  if (r->fuel != 0) {
    r->in->stats.fuel_charged += r->fuel;
    (void)grcore_context_charge_fuel(r->context, r->fuel);
    r->fuel = 0;
  }
}

static inline void save_op(Run * r, uint32_t pc, uint32_t step) {
  r->S[GLECMA_FRAME_OPERATION] = glecma_frame_operation(pc, step);
}

static inline uint32_t cur_pc(const Run * r) {
  return glecma_frame_operation_offset(r->S[GLECMA_FRAME_OPERATION]);
}

/* Counts the declared C segments of the activation records at a poll. */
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

/* The charge-and-poll wrapper over the runtime poll, for the work of a C
 * routine the loop called (a native, a conversion). A pause arriving here is
 * deferred by core to the next guest-frame poll (RC-4), never turned into a
 * limit unwind; only an unwind result comes back as one. */
static Flow charge_and_poll(Run * r, uint64_t work) {
  GRCORE_Location where = {NULL, 0};
  r->in->stats.polls[GLECMA_POLLED_RUNTIME]++;
  GRCORE_Result res = grcore_runtime_poll(r->context, work, where);
  r->S = grcore_stack_slots(r->stack, r->frame);
  return res == GRCORE_OK ? F_NEXT : F_UNWIND;
}

/* ---- Ending a run ----------------------------------------------------------------------------- */

static Flow end_unwound(Run * r) {
  flush_fuel(r);
  (void)grcore_context_clear_request(r->context, r->in->guest_kind);
  (void)grcore_context_clear_request(r->context, r->in->limit_kind);
  (void)grcore_unwind_all(r->stack, NULL);
  return F_UNWIND;
}

/* The engine's own limit (a request of the engine's kind, which the limit key
 * turns into the limit unwind, with the reason recorded for the host). */
static Flow engine_limit(Run * r, GLECMA_EngineReason reason) {
  r->in->reason = reason;
  (void)grcore_port_post(r->in->port, r->in->limit_kind);
  flush_fuel(r);
  (void)grcore_stack_poll(r->context, (uint64_t)r->S[GLECMA_FRAME_NUMBER], cur_pc(r));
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

/* The loop answers what it can answer without the conversions of story 3a:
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

/* ---- Throwing --------------------------------------------------------------------------------- */

static void pop_top(Run * r) {
  pop_frame(r->agent, r->stack, r->frame);
}

/* Finds the handler for the pending exception, popping frames that have none.
 * Entered with the frame whose instruction threw on top. */
static Flow throw_current(Run * r) {
  for (;;) {
    run_load(r);
    uint32_t pc = cur_pc(r);
    const GLECMA_Handler * h = glecma_unit_handler(r->unit, pc);
    while (h != NULL && h->kind != GLECMA_HANDLER_CATCH) {
      // A finally or an iterator-close handler needs the completion machinery
      // of story 3b; the nearest enclosing catch may still catch.
      return engine_limit(r, GLECMA_REASON_UNSUPPORTED);
    }
    if (h != NULL) {
      SLOT(r, h->slot) = glecma_agent_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION);
      (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
      save_op(r, h->target, 0);
      return F_SWITCH;
    }
    if (grcore_stack_frame_count(r->stack) <= 1) {
      return end_guest(r);
    }
    pop_top(r);
  }
}

/* A throw point: the poll first (it can pause; the throw continues on resume),
 * then the handler search. The exception is already in its slot. */
static Flow begin_throw(Run * r, uint32_t pc) {
  save_op(r, pc, STEP_THROWING);
  Flow f = take_poll(r, GLECMA_POLLED_THROW);
  if (f != F_NEXT) {
    return f;
  }
  return throw_current(r);
}

/* ---- Calls ------------------------------------------------------------------------------------ */

typedef enum { P_PUSHED, P_DONE, P_THREW, P_REFUSED } Performed;

static GLECMA_Unit * routine_unit(const GLECMA_Interp * in, uint32_t routine) {
  for (uint32_t i = 0; i < in->routine_count; i++) {
    if (in->routines[i].routine == routine) {
      return in->routines[i].unit;
    }
  }
  return NULL;
}

/* Performs a call (or a delegate the callee answered): a script function's
 * frame is pushed above the caller, a native runs inside its own activation
 * record and its answer, a delegate included, is followed in turn. A routine
 * is a registered unit whose frame is pushed with the delegate's arguments.
 * The caller's frame is left at (pc, step 1) before anything is pushed. */
static Performed perform_call(Run * r, GLECMA_Handle callee, GLECMA_Handle this_value, GLECMA_Handle args,
    uint32_t routine, GLECMA_Handle * out_value, GLECMA_Result * out_result) {
  GLECMA_Agent * agent = r->agent;
  for (;;) {
    GLECMA_Unit * unit = NULL;
    GLECMA_Handle evaluation = GLECMA_NO_HANDLE, record = GLECMA_NO_HANDLE;
    GLECMA_Handle function = GLECMA_NO_HANDLE;
    if (routine != GLECMA_ROUTINE_NONE) {
      unit = routine_unit(r->in, routine);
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
        // A native: its own activation record, no conservative segment declared.
        GRCORE_ActivationRef act;
        GRCORE_Result entered =
            grcore_activation_enter(r->stack, GRCORE_ACTIVATION_NATIVE, r->in->engine, false, NULL, &act);
        if (entered != GRCORE_OK) {
          *out_result = glecma_result_from_grcore(entered);
          return P_REFUSED;
        }
        r->in->stats.native_calls++;
        gc_point(agent, GRHEAP_GC_POINT_NESTED_ACTIVATION);
        gc_point(agent, GRHEAP_GC_POINT_CALL_OUT);
        GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
        GLECMA_Result s = glecma_outcome_prepare(agent, &o, NULL);
        if (s == GLECMA_OK) {
          s = glecma_op_call(agent, callee, this_value, args, &o, NULL);
        }
        (void)grcore_activation_leave(r->stack, act);
        if (s != GLECMA_OK) {
          *out_result = s;
          return P_REFUSED;
        }
        if (o.completion == GLECMA_THREW) {
          return P_THREW;
        }
        if (o.completion == GLECMA_DONE) {
          *out_value = o.value;
          return P_DONE;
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
    GLECMA_Result s = push_frame(agent, unit, function, this_value, GLECMA_NO_HANDLE, evaluation, record, &frame, NULL);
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

/* Applies an answer of the callee-performing step to the instruction at `pc`
 * whose result goes to value slot `dst` (or none, when `dst` is UINT32_MAX). */
static Flow conclude_call(Run * r, uint32_t pc, uint32_t length, uint32_t dst, Performed p, GLECMA_Handle value,
    GLECMA_Result result, uint64_t refusals_before) {
  switch (p) {
  case P_PUSHED:
    // The caller waits at step 1 of its instruction; the callee's frame is on top.
    r->in->stats.instructions++;
    return F_SWITCH;
  case P_DONE: {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(r->agent, value, &v);
    r->S = grcore_stack_slots(r->stack, r->frame);
    if (dst != UINT32_MAX) {
      SLOT(r, dst) = v;
    }
    save_op(r, pc + length, 0);
    r->in->stats.instructions++;
    return charge_and_poll(r, 1);
  }
  case P_THREW:
    r->S = grcore_stack_slots(r->stack, r->frame);
    return begin_throw(r, pc);
  case P_REFUSED:
  default:
    r->S = grcore_stack_slots(r->stack, r->frame);
    if (result == GLECMA_ERR_UNSUPPORTED) {
      return engine_limit(r, GLECMA_REASON_UNSUPPORTED);
    }
    if (result == GLECMA_ERR_LIMIT || result == GLECMA_ERR_OOM) {
      save_op(r, pc, 0);
      return allocation_refused(r, result, refusals_before);
    }
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
}

/* The finish of an instruction that ran a callee: `value` is what the callee
 * returned (or a getter's value), delivered at the recorded dispatch step. The
 * rebuilt-frame entry (RC-43) calls this too. */
GLECMA_Result glecma_interp_finish(GLECMA_Agent * agent, GRCORE_FrameRef frame, GLECMA_Value value);

static Flow finish_at(Run * r, GLECMA_Value value) {
  uint32_t pc = cur_pc(r);
  GLECMA_Instruction in;
  if (!glecma_decode(r->unit->bytes, r->unit->code_size, pc, &in)) {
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

GLECMA_Result glecma_interp_finish(GLECMA_Agent * agent, GRCORE_FrameRef frame, GLECMA_Value value) {
  Run r;
  memset(&r, 0, sizeof(r));
  r.agent = agent;
  r.context = agent->context;
  r.stack = grcore_context_stack(agent->context);
  r.in = agent->interp;
  r.frame = frame;
  r.S = grcore_stack_slots(r.stack, frame);
  r.unit = frame_unit(r.S);
  return finish_at(&r, value) == F_NEXT ? GLECMA_OK : GLECMA_ERR_INVALID;
}

/* ---- One instruction ---------------------------------------------------------------------------- */

static Flow do_return(Run * r, GLECMA_Value value) {
  flush_fuel(r);
  r->in->stats.instructions++;
  if (grcore_stack_frame_count(r->stack) <= 1) {
    (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_RUN_RESULT, value);
    pop_top(r);
    return F_END;
  }
  pop_top(r);
  run_load(r);
  return finish_at(r, value);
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
    b = glecma_number((double)in->operands[2]);
    break;
  default:
    b = SLOT(r, in->operands[2]);
    break;
  }
  uint32_t dst = (uint32_t)in->operands[0];
  if (in->opcode == GLECMA_OP_StrictEqual || in->opcode == GLECMA_OP_StrictNotEqual ||
      in->opcode == GLECMA_OP_StrictEqualImm) {
    bool eq = glecma_is_strictly_equal(a, b);
    SLOT(r, dst) = (eq != (in->opcode == GLECMA_OP_StrictNotEqual)) ? GLECMA_TRUE : GLECMA_FALSE;
    return F_NEXT;
  }
  if (!glecma_value_is_number(a) || !glecma_value_is_number(b)) {
    return unsupported(r); // conversions arrive with story 3a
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
      SLOT(r, in->operands[0]) = v;
      save_op(r, pc + in->length, 0);
      r->fuel += in->info->cost;
      r->in->stats.instructions++;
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
      return unsupported(r); // primitive receivers arrive with story 3a's conversions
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
      if (get) {
        value = o.value;
        p = P_DONE;
      } else {
        GLECMA_Handle none = o.value;
        value = none;
        p = P_DONE;
        dst = UINT32_MAX;
      }
    } else {
      // A delegate (a getter or setter, or a routine): the instruction waits at step 1.
      save_op(r, pc, 1);
      p = perform_call(r, o.value, o.receiver, o.arguments, o.routine, &value, &result);
    }
    break;
  }
  case GLECMA_OP_Call:
  case GLECMA_OP_CallWithThis:
  case GLECMA_OP_Construct: {
    if (in->opcode == GLECMA_OP_Construct) {
      (void)glecma_scope_close(agent);
      return unsupported(r); // [[Construct]] arrives with the function story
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
    save_op(r, pc, 1);
    dst = (uint32_t)in->operands[0];
    p = perform_call(r, h1, h2, args, GLECMA_ROUTINE_NONE, &value, &result);
    break;
  }
  default:
    (void)glecma_scope_close(agent);
    return unsupported(r);
  }
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (p == P_PUSHED) {
    r->fuel += in->info->cost;
    flush_fuel(r); // the run leaves this frame
  } else if (p == P_DONE) {
    r->fuel += in->info->cost;
  } else {
    save_op(r, pc, 0);
  }
  Flow f = conclude_call(r, pc, in->length, dst, p, value, result, refusals_before);
  (void)glecma_scope_close(agent);
  return f;
}

/* Executes the instruction the top frame is at, or continues what a pause
 * interrupted. */
static Flow step_frame(Run * r) {
  uint64_t op = r->S[GLECMA_FRAME_OPERATION];
  uint32_t pc = glecma_frame_operation_offset(op);
  uint32_t stp = glecma_frame_operation_step(op);
  bool polled = (stp & STEP_POLLED) != 0;
  if ((stp & STEP_THROWING) != 0) {
    if (!polled) {
      return begin_throw(r, pc);
    }
    save_op(r, pc, STEP_THROWING);
    return throw_current(r);
  }
  if ((stp & STEP_MASK) != 0) {
    // A frame at a delivery step with no callee above it: only a rebuilt frame
    // has one, and it is finished through glecma_interp_finish.
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  GLECMA_Instruction in;
  if (!glecma_decode(r->unit->bytes, r->unit->code_size, pc, &in)) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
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
      return unsupported(r); // strings and BigInts need the heap: story 3a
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
    r->in->stats.instructions++;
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
  r->in->stats.instructions++;
  save_op(r, next, 0);
  return F_NEXT;
}

GRCORE_Step glecma_agent_entry(GRCORE_Context * context, void * state) {
  GLECMA_Agent * agent = state;
  Run r;
  memset(&r, 0, sizeof(r));
  r.agent = agent;
  r.context = context;
  r.stack = grcore_context_stack(context);
  r.in = agent->interp;
  if (r.in == NULL || grcore_stack_frame_count(r.stack) == 0) {
    return GRCORE_STEP_FINISHED;
  }
  for (;;) {
    run_load(&r);
    Flow f = step_frame(&r);
    switch (f) {
    case F_NEXT:
    case F_SWITCH:
      break;
    case F_PAUSE:
      flush_fuel(&r);
      return GRCORE_STEP_PAUSED;
    case F_UNWIND:
      flush_fuel(&r);
      return GRCORE_STEP_UNWOUND;
    case F_END:
      flush_fuel(&r);
      return GRCORE_STEP_FINISHED;
    }
  }
}
