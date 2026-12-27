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
#include "compile/compile.h"
#include "bigint/bigint.h"
#include "builtins/builtins.h"
#include "call/call.h"
#include "collection/registry.h"
#include "core/core_internal.h"
#include "engine/engine.h"
#include "env/env.h"
#include "interp/convert.h"
#include "interp/coroutine.h"
#include "builtins/image.h"
#include "interp/async_waits.h"
#include "interp/jobs.h"
#include "interp/kernel.h"
#include "interp/seam.h"
#include "unit/records.h"
#include "unit/script.h"
#include "source/source_internal.h"
#include "heap/heap.h"
#include "string/str.h"
#include "key/key.h"
#include "object/function.h"
#include "object/host.h"
#include "object/array.h"
#include "object/islots.h"
#include "object/proxy.h"
#include "object/private.h"
#include "object/view_object.h"
#include "object/wrapper.h"
#include "buffer/block.h"
#include "object/object_internal.h"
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
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/request.h>

#include <ghoti.io/math/elementary.h>

#include <math.h>
#include <stdio.h>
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

typedef struct {
  uint32_t number;
  GLECMA_KernelInfo info;
} TestKernelRow;

/* Where a pending exception was thrown: its line, column and source offset, the unit record number of the unit that
 * threw it and the instruction offset there. */
typedef struct {
  bool set;
  GLECMA_Location at;
  uint32_t record, offset;
} ThrowSite;

typedef struct GLECMA_Interp GLECMA_Interp;
struct GLECMA_Interp {
  GRCORE_EngineId engine;
  GRCORE_RequestKind guest_kind; ///< An uncaught exception: unwind with GRCORE_ERR_GUEST.
  GRCORE_RequestKind limit_kind; ///< The engine's own limit: unwind with GRCORE_ERR_LIMIT.
  GRCORE_Port * port;
  bool keys_registered;
  bool dead_frames; ///< The last run ended by a poll's unwind verdict and left frames, which never run again.
  GLECMA_InterpStats stats;
  GLECMA_EngineReason reason;
  const char * unsupported_what; ///< What the last unsupported ending was for (a literal), or NULL.
  RoutineRow * routines;
  uint32_t routine_count, routine_capacity;
  ContinuationRow * continuations;
  uint32_t continuation_count, continuation_capacity;
  TestKernelRow * test_kernels; ///< Kernels a test registered (numbers from GLECMA_KERNEL_TEST_BASE).
  bool image_tried;             ///< The built-in image was read into this agent (or tried to be).
  bool draining;                ///< The run is past its script and runs the job queue: a job's value is no run result.
  bool script_threw;            ///< The script of the run that is draining ended with an exception, which the root
                                ///< `script_exception` holds: the run ends with it once the queue is empty.
  uint32_t test_kernel_count, test_kernel_capacity;
  uint32_t loop_depth; ///< Loops running now.
  bool unwinding; ///< A nested run ended unwound: the natives above it return, then the unwind goes on.
  bool scope_unwind; ///< That unwind was for one fuel scope alone: closing the scope ends it at the native that opened it.
  ThrowSite site;        ///< The pending exception's, unset again when a catch takes it.
  ThrowSite script_site; ///< The one of the exception `script_threw` tells of.
};

/* The dispatch step's top bit says the poll of the operation has been taken
 * and the run paused after it, so a resume continues past the poll instead of
 * taking it twice. Identity readers mask it. */
#define STEP_POLLED UINT32_C(0x80000000)
#define STEP_THROWING UINT32_C(0x40000000)
#define STEP_RESUMED UINT32_C(0x20000000) /* pushed by a resumption: the entry poll is owed */
/* The actions a tool put before the instruction (a break patch's poll and probe count; the instrumented dispatch's count
 * and step poll) are done: a resume, or a retry of the instruction, does not do them again. They live until the frame
 * moves to another instruction. */
#define STEP_BROKE UINT32_C(0x10000000)
#define STEP_HOOKED UINT32_C(0x08000000)
#define STEP_MASK UINT32_C(0x07ffffff)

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

/* A context can be destroyed with frames on its stack: those a poll's unwind verdict left, or a paused run's. Each holds its
 * unit. This key is registered after the stack is, so it is destroyed first. */
static void release_frames(GRCORE_Context * context, void * value) {
  (void)value;
  (void)grcore_unwind_all(grcore_context_stack(context), NULL);
}

/* A notify has ended an asynchronous wait. The request is spent here, before the tokens are taken: one that comes later posts
 * it again. */
static void async_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  GLECMA_Agent * agent = value;
  agent->polled = true;
  if (grcore_pollcall_pending(call, agent->async.kind)) {
    (void)grcore_context_clear_request(context, agent->async.kind);
    agent->async.due = true;
  }
}

static const GRCORE_Key async_key = GRCORE_KEY_INIT(
    .name = "lang-ecmascript asynchronous wait", .cardinality = GRCORE_CARDINALITY_ONE,
    .phase = GRCORE_PHASE_DECIDE, .destroy = NULL, .poll = async_poll, .snapshot_identity = NULL);
static const GRCORE_Key guest_key = GRCORE_KEY_INIT(
    .name = "lang-ecmascript uncaught exception", .cardinality = GRCORE_CARDINALITY_ONE,
    .phase = GRCORE_PHASE_DECIDE, .destroy = NULL, .poll = guest_poll, .snapshot_identity = NULL);
static const GRCORE_Key limit_key = GRCORE_KEY_INIT(
    .name = "lang-ecmascript engine limit", .cardinality = GRCORE_CARDINALITY_ONE,
    .phase = GRCORE_PHASE_DECIDE, .destroy = release_frames, .poll = limit_poll, .snapshot_identity = NULL);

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
      c = grcore_context_request_kind(context, &async_key, &agent->async.kind);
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
    if (c == GRCORE_OK) {
      c = grcore_context_register(context, &async_key, agent);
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
  gcu_allocator_free(agent->allocator, interp->test_kernels);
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

const char * glecma_interp_unsupported_what(const GLECMA_Agent * agent) {
  return agent != NULL && agent->interp != NULL ? agent->interp->unsupported_what : NULL;
}

void glecma_interp_note_unsupported(GLECMA_Agent * agent, const char * what) {
  if (agent != NULL && agent->interp != NULL) {
    agent->interp->unsupported_what = what;
  }
}

GLECMA_EngineReason glecma_interp_reason(const GLECMA_Agent * agent) {
  return agent->interp != NULL ? agent->interp->reason : GLECMA_REASON_NONE;
}

GLECMA_Result glecma_interp_register_routine(GLECMA_Agent * agent, GLECMA_Handle realm, uint32_t routine,
    GLECMA_Unit * unit, GLECMA_Failure * failure) {
  // The engine is already registered when a run reads the image (the context refuses a registration while it
  // runs); a host that registers a routine first sets the engine up here.
  GLECMA_Result r = agent->interp != NULL && agent->interp->keys_registered ? GLECMA_OK
                                                                           : glecma_interp_setup(agent, failure);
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

GLECMA_Result glecma_interp_register_test_kernel(GLECMA_Agent * agent, uint32_t number, const GLECMA_KernelInfo * info,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_interp_setup(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Interp * interp = agent->interp;
  for (uint32_t i = 0; i < interp->test_kernel_count; i++) {
    if (interp->test_kernels[i].number == number) {
      interp->test_kernels[i].info = *info;
      return GLECMA_OK;
    }
  }
  if (interp->test_kernel_count == interp->test_kernel_capacity) {
    uint32_t capacity = interp->test_kernel_capacity != 0 ? interp->test_kernel_capacity * 2u : 4u;
    TestKernelRow * rows = gcu_allocator_realloc(agent->allocator, interp->test_kernels, capacity * sizeof(*rows));
    if (rows == NULL) {
      return glecma_agent_alloc_failed(agent->context, grcore_context_memory_refusals(agent->context), failure);
    }
    interp->test_kernels = rows;
    interp->test_kernel_capacity = capacity;
  }
  interp->test_kernels[interp->test_kernel_count].number = number;
  interp->test_kernels[interp->test_kernel_count].info = *info;
  interp->test_kernel_count++;
  return GLECMA_OK;
}

const GLECMA_KernelInfo * glecma_interp_test_kernel(const GLECMA_Agent * agent, uint32_t number) {
  const GLECMA_Interp * interp = agent->interp;
  for (uint32_t i = 0; interp != NULL && i < interp->test_kernel_count; i++) {
    if (interp->test_kernels[i].number == number) {
      return &interp->test_kernels[i].info;
    }
  }
  return NULL;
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
/* The bytes runtime-core adds to each frame it holds, ahead of the frame's slots (its frame header: a build
 * of runtime-core with another header is caught by Run.TheStackBytesCapCountsEveryByteTheCoreHolds). */
#define GLECMA_CORE_FRAME_HEADER_BYTES 72u

/* The realm a frame runs in, or undefined when the frame does not say: the [[Realm]] of the function it runs, or, for
 * a script's frame, the realm of its evaluation. A routine of the built-in image that is no built-in's own frame runs
 * in the realm of the frame below it. */
static GLECMA_Value frame_realm_word(const GLECMA_Agent * agent, const uint64_t * S) {
  const GLECMA_Value function = (GLECMA_Value)S[GLECMA_FRAME_FUNCTION];
  if (glecma_value_is_object(function)) {
    return glecma_function_realm_word(agent, function);
  }
  const GLECMA_Unit * unit = (const GLECMA_Unit *)(uintptr_t)S[GLECMA_FRAME_UNIT];
  return unit != NULL && unit->visibility == GLECMA_VISIBILITY_NONE
             ? glecma_evaluation_realm_word(agent, (GLECMA_Value)S[GLECMA_FRAME_EVALUATION])
             : GLECMA_UNDEFINED;
}

/* The current realm is that of the running code: after a frame leaves, the realm of the nearest frame below that
 * says one, or else the realm the host had current when it prepared the run. Nothing to do while the agent has one
 * realm. */
static void frame_realm_restore(GLECMA_Agent * agent, GRCORE_Stack * stack) {
  if (__builtin_expect(!glecma_realm_several(agent), 1)) {
    return;
  }
  GRCORE_FrameRef frame = grcore_stack_top(stack);
  for (size_t left = grcore_stack_frame_count(stack); left > 0; left--) {
    const uint64_t * S = grcore_stack_slots(stack, frame);
    if (S == NULL) {
      break;
    }
    const GLECMA_Value realm = frame_realm_word(agent, S);
    if (!glecma_value_is_undefined(realm)) {
      glecma_realm_switch(agent, realm);
      return;
    }
    frame = grcore_stack_caller(stack, frame);
  }
  glecma_realm_switch(agent, glecma_agent_root(agent, GLECMA_ROOT_ENTRY_REALM));
}

/* Frames were popped, by a return, an exception or an unwind: what they had made the agent's goes with them. That is the
 * realm, and the objects whose join they were (array_join_enter): each names its frame, so one whose frame is above the
 * stack's top is over, however it ended. */
static void frames_left(GLECMA_Agent * agent, GRCORE_Stack * stack) {
  GLECMA_Value joining = agent->roots[GLECMA_ROOT_JOINING];
  if (__builtin_expect(!glecma_value_is_undefined(joining), 0)) {
    const size_t top = grcore_stack_frame_count(stack) == 0 ? 0 : grcore_stack_top(stack).offset;
    while (!glecma_value_is_undefined(joining) && glecma_joining_frame(joining) > top) {
      joining = glecma_joining_outer(joining);
    }
    (void)glecma_agent_set_root(agent, GLECMA_ROOT_JOINING, joining);
  }
  frame_realm_restore(agent, stack);
}

/* Before the first frame of a run: the realm to come back to when its frames are gone. */
static void note_entry_realm(GLECMA_Agent * agent) {
  if (grcore_stack_frame_count(grcore_context_stack(agent->context)) == 0) {
    (void)glecma_agent_set_root(agent, GLECMA_ROOT_ENTRY_REALM, glecma_realm_current_word(agent));
  }
}

static GLECMA_Result push_frame(GLECMA_Agent * agent, GLECMA_Unit * unit, GLECMA_Handle function,
    GLECMA_Handle this_value, GLECMA_Handle new_target, GLECMA_Handle evaluation, GLECMA_Handle record,
    uint32_t number_without_record, GRCORE_FrameRef * out_frame, GLECMA_Failure * failure) {
  GRCORE_Stack * stack = grcore_context_stack(agent->context);
  // With more than one realm a script's frame says which realm it runs in, as a function's frame does through the
  // function, so that a frame above it that returns finds the realm again (frame_realm_restore).
  if (glecma_realm_several(agent) && function == GLECMA_NO_HANDLE && evaluation == GLECMA_NO_HANDLE &&
      unit->visibility == GLECMA_VISIBILITY_NONE) {
    GLECMA_Handle realm = GLECMA_NO_HANDLE;
    GLECMA_Result made = glecma_realm_current(agent, &realm, failure);
    if (made == GLECMA_OK && realm != GLECMA_NO_HANDLE) {
      made = glecma_evaluation_new(agent, realm, unit->identity, &evaluation, failure);
    }
    if (made != GLECMA_OK) {
      return made;
    }
  }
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
  GLECMA_Handle hs[GLECMA_FRAME_OPERATION] = {function, this_value, new_target, GLECMA_NO_HANDLE, evaluation, record,
      GLECMA_NO_HANDLE};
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
  if (__builtin_expect(glecma_realm_several(agent), 0)) {
    glecma_realm_switch(agent, frame_realm_word(agent, S));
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
  if (__builtin_expect(agent->seam != NULL, 0)) {
    glecma_seam_side_truncate(agent->seam, (uint32_t)grcore_stack_frame_count(stack) - 1u); // the frame's copy goes with it
  }
  (void)grcore_stack_pop(stack);
  frames_left(agent, stack);
}

static GLECMA_Result bad_prepare(GLECMA_Failure * failure, const char * why) {
  glecma_failure_set(failure, GLECMA_ERR_INVALID, why, NULL, NULL, 0, NULL);
  return GLECMA_ERR_INVALID;
}

/* Drops the frames of a run that ended unwound by a poll's verdict (glecma_agent_entry). */
static void drop_dead_frames(GLECMA_Agent * agent) {
  (void)grcore_unwind_all(grcore_context_stack(agent->context), NULL);
  frames_left(agent, grcore_context_stack(agent->context));
  agent->interp->dead_frames = false;
}

static GLECMA_Result prepare_check(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_interp_setup(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (agent->formatting_stack) {
    return bad_prepare(failure, "A stack formatter runs no script");
  }
  if (grcore_context_state(agent->context) == GRCORE_CONTEXT_RUNNING) {
    return bad_prepare(failure, "The context is running");
  }
  if (!glecma_value_is_undefined(glecma_agent_root(agent, GLECMA_ROOT_PENDING_EXCEPTION))) {
    return bad_prepare(failure, "A pending exception blocks the next run");
  }
  if (agent->interp->dead_frames) {
    drop_dead_frames(agent);
  }
  if (grcore_stack_frame_count(grcore_context_stack(agent->context)) != 0) {
    return bad_prepare(failure, "A run is already prepared or paused");
  }
  (void)grcore_context_clear_request(agent->context, agent->interp->guest_kind);
  (void)grcore_context_clear_request(agent->context, agent->interp->limit_kind);
  agent->interp->unwinding = false;
  agent->interp->scope_unwind = false;
  agent->interp->site.set = false;
  return GLECMA_OK;
}

/* The frame of a script unit's run, pushed on the current stack: what both entries below do once their own checks
 * have passed. */
static GLECMA_Result push_script_run(GLECMA_Agent * agent, GLECMA_Handle record, GLECMA_Handle this_value,
    GLECMA_Failure * failure);

GLECMA_Result glecma_run_prepare_script(GLECMA_Agent * agent, GLECMA_Handle record, GLECMA_Handle this_value,
    GLECMA_Failure * failure) {
  GLECMA_Result r = prepare_check(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  return push_script_run(agent, record, this_value, failure);
}

GLECMA_Result glecma_interp_push_foreign_call(GLECMA_Agent * agent, GLECMA_Handle record, GLECMA_Handle this_value,
    GLECMA_Failure * failure) {
  GRCORE_Stack * stack = grcore_context_stack(agent->context);
  if (agent->interp == NULL || grcore_context_state(agent->context) != GRCORE_CONTEXT_RUNNING ||
      grcore_activation_count(stack) == 0) {
    return bad_prepare(failure, "A foreign call is made from inside a boundary of a running context, after the engine's setup");
  }
  if (agent->formatting_stack) {
    return bad_prepare(failure, "A stack formatter runs no script");
  }
  return push_script_run(agent, record, this_value, failure);
}

static GLECMA_Result push_script_run(GLECMA_Agent * agent, GLECMA_Handle record, GLECMA_Handle this_value,
    GLECMA_Failure * failure) {
  GLECMA_Result r;
  GLECMA_UnitRecordView view;
  if (glecma_unit_record_view(agent, record, &view) != GLECMA_OK || view.unit == NULL) {
    return bad_prepare(failure, "Not a unit record that holds a unit");
  }
  /* A unit needs every feature it was compiled with from the realm it runs in. */
  {
    GLECMA_Handle realm = GLECMA_NO_HANDLE;
    r = glecma_realm_current(agent, &realm, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    const size_t held = view.unit->features.count < 16u ? view.unit->features.count : 16u;
    for (size_t i = 0; i < held; i++) {
      if (!glecma_realm_has_feature(agent, realm, view.unit->features.names[i])) {
        glecma_failure_set(failure, GLECMA_ERR_UNSUPPORTED, "The code unit needs a feature the realm lacks", NULL, NULL,
            0, view.unit->features.names[i]);
        return GLECMA_ERR_UNSUPPORTED;
      }
    }
  }
  if (view.unit->kind == GLECMA_UNITKIND_MODULE) {
    /* Linking and loading are not built: only a module that asks for no other can be run. */
    if (view.unit->module_request_count != 0) {
      glecma_failure_set(failure, GLECMA_ERR_UNSUPPORTED, "The module needs linking", NULL, NULL, 0, NULL);
      return GLECMA_ERR_UNSUPPORTED;
    }
    this_value = GLECMA_NO_HANDLE; /* a module's `this` is undefined (clause 9.1.1.5.3) */
  }
  GRCORE_FrameRef frame;
  glecma_agent_set_root(agent, GLECMA_ROOT_RUN_RESULT, GLECMA_UNDEFINED);
  agent->interp->draining = false;
  note_entry_realm(agent);
  return push_frame(agent, view.unit, GLECMA_NO_HANDLE, this_value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, record, 0, &frame,
      failure);
}

GLECMA_Result glecma_run_uncaught(GLECMA_Agent * agent, GLECMA_Handle * out_value, GLECMA_Failure * failure) {
  GLECMA_Value v = glecma_agent_root(agent, GLECMA_ROOT_PENDING_EXCEPTION);
  if (agent->interp == NULL || glecma_value_is_undefined(v)) {
    return bad_prepare(failure, "No uncaught exception is pending");
  }
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_handle_new(agent, v, &h, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (failure != NULL) {
    glecma_failure_set(failure, GLECMA_OK, "An uncaught exception ended the run", &agent->interp->site.at, NULL, 0, NULL);
    failure->result = (uint32_t)GRCORE_ERR_GUEST;
  }
  if (out_value != NULL) {
    *out_value = h;
  }
  return GLECMA_OK;
}

bool glecma_run_uncaught_site(const GLECMA_Agent * agent, uint32_t * out_record, uint32_t * out_offset) {
  if (agent->interp == NULL || !agent->interp->site.set ||
      glecma_value_is_undefined(glecma_agent_root(agent, GLECMA_ROOT_PENDING_EXCEPTION))) {
    return false;
  }
  *out_record = agent->interp->site.record;
  *out_offset = agent->interp->site.offset;
  return true;
}

GLECMA_Result glecma_run_clear_uncaught(GLECMA_Agent * agent) {
  return glecma_agent_set_root(agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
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

/* ---- A function's first call: its unit is made, its record numbered ----------------------------------- */

/* What the first call of a function came to. */
typedef struct {
  GLECMA_Unit * unit; ///< The function's unit (the record's, borrowed), or NULL when `cap` is set.
  uint32_t cap;       ///< A compiler cap the function met: a RangeError at this call.
  bool refused;       ///< The group's counting allocator refused: the instruction takes the allocation poll.
} FirstCall;

/* The compile's own poll: the engine's runtime poll with no work to charge (a compile charges no fuel), taken at
 * the compile's interval, so a terminate request stops a long compile. A pause arriving here is deferred to the next
 * guest poll; only an unwind ends the compile. */
static GLECMA_Result compile_poll(void * context) {
  return glecma_charge_and_poll((GLECMA_Agent *)context, 0);
}

uint64_t glecma_interp_native_headroom(const GLECMA_Agent * agent) {
  const uintptr_t limit = grcore_context_native_limit(agent->context);
  if (limit == 0) {
    return 0;
  }
  volatile char here = 0;
  const uintptr_t at = (uintptr_t)&here;
  return at > limit ? (uint64_t)(at - limit) : 1u; // 1: no room at all, which every check refuses
}

/* The bind point of a function: its unit record is bound (and numbered, when it is the first call) and, when the
 * record holds no unit yet, the unit is made from the constant the closure was made from (a unit already compiled
 * with its script is installed; an uncompiled one is compiled) and installed. Nothing changes when the compile is
 * refused memory or ended by a poll: the record stays as it was and the call is made again. */
static GLECMA_Result function_unit(GLECMA_Agent * agent, GLECMA_Handle function, bool polled, GLECMA_Handle * out_evaluation,
    GLECMA_Handle * out_record, FirstCall * fc, GLECMA_Failure * failure) {
  memset(fc, 0, sizeof(*fc));
  GLECMA_Result r = function_record(agent, function, out_evaluation, out_record, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_UnitRecordView view;
  if (glecma_unit_record_view(agent, *out_record, &view) != GLECMA_OK) {
    return GLECMA_ERR_INTERNAL;
  }
  if (view.unit != NULL) {
    fc->unit = view.unit;
    return GLECMA_OK;
  }
  GLECMA_Handle origin = GLECMA_NO_HANDLE;
  uint32_t index = UINT32_MAX;
  GLECMA_UnitRecordView parent_view;
  const GLECMA_Result found = glecma_script_function_origin(agent, function, &origin, &index);
  if (found == GLECMA_ERR_LIMIT || found == GLECMA_ERR_OOM) {
    return found; // a refusal is not a function with no code
  }
  if (found != GLECMA_OK || origin == GLECMA_NO_HANDLE ||
      glecma_unit_record_view(agent, origin, &parent_view) != GLECMA_OK || parent_view.unit == NULL ||
      index >= parent_view.unit->constant_count) {
    return GLECMA_ERR_UNSUPPORTED; // a record with no unit and no constant to make it from
  }
  GLECMA_Unit * parent = glecma_unit_retain(parent_view.unit); // the record could be flushed while the compile runs
  const GLECMA_Constant * k = &parent->constants[index];
  GLECMA_Unit * made = NULL;
  GRCORE_Group * group = grcore_context_group(agent->context);
  uint64_t group_refusals = grcore_group_memory_refusals(group);
  if (k->type == GLECMA_CONSTANT_UNIT) {
    made = glecma_unit_retain(k->u.unit);
  } else if (k->type == GLECMA_CONSTANT_UNCOMPILED) {
    if (k->u.uncompiled.compiler_cap != 0) {
      fc->cap = k->u.uncompiled.compiler_cap; // recorded by the eager mode
      glecma_unit_release(parent);
      return GLECMA_OK;
    }
    GLECMA_CompilePoll poll = {compile_poll, agent, 0, false};
    GLECMA_Failure cf = GLECMA_FAILURE_INIT;
    r = glecma_compile_function_within(parent, &k->u.uncompiled, grcore_group_allocator(group),
        glecma_interp_native_headroom(agent), polled ? &poll : NULL, &cf, &made);
    agent->interp->stats.function_compiles++;
    agent->interp->stats.compile_polls += poll.polls;
    if (r == GLECMA_ERR_LIMIT && !poll.aborted) {
      uint32_t cap = glecma_compiler_cap_of_limit(cf.limit);
      if (cap != GLECMA_CAP_NONE) {
        fc->cap = cap;
        glecma_unit_release(parent);
        return GLECMA_OK;
      }
      if (cf.reason != NULL && strcmp(cf.reason, "unsupported") == 0) {
        r = GLECMA_ERR_UNSUPPORTED;
        agent->interp->unsupported_what = cf.message; // the compiler's literal: the construct it has not built
      }
    }
    if (r != GLECMA_OK) {
      fc->refused = r == GLECMA_ERR_OOM && grcore_group_memory_refusals(group) != group_refusals;
      glecma_unit_release(parent);
      glecma_failure_set(failure, r, cf.message, NULL, cf.limit, 0, NULL);
      return r;
    }
  } else {
    glecma_unit_release(parent);
    return GLECMA_ERR_INTERNAL;
  }
  r = glecma_unit_record_install(agent, *out_record, made, failure);
  glecma_unit_release(made);
  glecma_unit_release(parent);
  if (r != GLECMA_OK) {
    fc->refused = grcore_group_memory_refusals(group) != group_refusals;
    return r;
  }
  if (glecma_unit_record_view(agent, *out_record, &view) != GLECMA_OK || view.unit == NULL) {
    return GLECMA_ERR_INTERNAL;
  }
  fc->unit = view.unit;
  return GLECMA_OK;
}

/* The this value a script function's frame is given: a sloppy function that reads `this` sees the global object
 * for undefined and null, and a wrapper object for a primitive (which arrive with the built-ins: until then such a
 * call is not run). An arrow function sees the `this` it captured, whatever it is called with. */
static GLECMA_Result frame_this(GLECMA_Agent * agent, const GLECMA_Unit * unit, GLECMA_Handle callee,
    GLECMA_Handle this_value, GLECMA_Handle * out_this, GLECMA_Handle * out_target) {
  GLECMA_Value fv = GLECMA_UNDEFINED, tv = GLECMA_UNDEFINED, cenv, cthis, cnt;
  *out_this = this_value;
  *out_target = GLECMA_NO_HANDLE;
  if (callee == GLECMA_NO_HANDLE || glecma_handle_get(agent, callee, &fv) != GLECMA_OK ||
      glecma_script_function_captures(agent, fv, &cenv, &cthis, &cnt) != GLECMA_OK) {
    return GLECMA_OK;
  }
  if (unit->kind == GLECMA_FNKIND_ARROW || unit->kind == GLECMA_FNKIND_ASYNC_ARROW || unit->kind == GLECMA_UNITKIND_EVAL) {
    GLECMA_Result s = glecma_handle_new(agent, cthis, out_this, NULL);
    if (s == GLECMA_OK) {
      // The first handle may have collected: the new target is read again from the function.
      (void)glecma_handle_get(agent, callee, &fv);
      s = glecma_script_function_captures(agent, fv, &cenv, &cthis, &cnt);
    }
    return s == GLECMA_OK ? glecma_handle_new(agent, cnt, out_target, NULL) : s;
  }
  if ((unit->flags & GLECMA_UNIT_STRICT) != 0 || (unit->flags & GLECMA_UNIT_NEEDS_THIS) == 0) {
    return GLECMA_OK;
  }
  if (this_value != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, this_value, &tv);
  }
  if (glecma_value_is_object(tv)) {
    return GLECMA_OK;
  }
  if (!glecma_value_is_undefined(tv) && !glecma_value_is_null(tv)) {
    return glecma_to_object_value(agent, this_value, out_this, NULL); // a primitive this is its wrapper (clause 10.2.1.2)
  }
  GLECMA_Handle realm, genv;
  GLECMA_Result s = glecma_realm_current(agent, &realm, NULL);
  if (s == GLECMA_OK) {
    s = glecma_realm_global_env(agent, realm, &genv, NULL);
  }
  return s == GLECMA_OK ? glecma_env_global_this_value(agent, genv, out_this, NULL) : s;
}

/* frame_this in the callee's realm (clause 10.2.1.2 takes the global this value and a wrapper's prototype from it):
 * the current realm is put back, for the frame's push makes the callee's current again. */
static GLECMA_Result frame_this_of(GLECMA_Agent * agent, const GLECMA_Unit * unit, GLECMA_Handle callee,
    GLECMA_Handle this_value, GLECMA_Handle * out_this, GLECMA_Handle * out_target) {
  if (__builtin_expect(!glecma_realm_several(agent), 1)) {
    return frame_this(agent, unit, callee, this_value, out_this, out_target);
  }
  GLECMA_Handle previous;
  GLECMA_Result s = glecma_handle_new(agent, glecma_realm_current_word(agent), &previous, NULL);
  if (s != GLECMA_OK) {
    return s;
  }
  GLECMA_Value function = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, callee, &function);
  glecma_realm_switch(agent, glecma_function_realm_word(agent, function));
  s = frame_this(agent, unit, callee, this_value, out_this, out_target);
  GLECMA_Value back = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, previous, &back);
  glecma_realm_switch(agent, back);
  return s;
}

/* The parameters and the rest of a script function's frame once it is pushed: the arguments (the parameter slots,
 * and the whole list in the slot after them for a function that can see `arguments`) and the environment the
 * closure captured. `args` is a slots array or no handle. Returns the argument count. */
/* The attached push path (execution-model.md, "Replacing and re-entering"): a frame of a function that may write its
 * parameters has its arguments copied to the debugger's side stack, where a restart finds the originals. The frame's
 * layout and size are the same attached and detached; nothing here touches the guest stack's accounting, and a copy
 * the debugger's budget refuses leaves a frame that reports not restartable. */
static void side_copy(GLECMA_Agent * agent, GRCORE_Stack * stack, const GLECMA_Unit * unit, const uint64_t * S,
    GLECMA_Handle args, uint32_t count) {
  const uint32_t depth = (uint32_t)grcore_stack_frame_count(stack) - 1u;
  glecma_seam_side_truncate(agent->seam, depth);
  if (unit->written_param_count == 0) {
    return;
  }
  GLECMA_Value array = GLECMA_UNDEFINED;
  const GLECMA_Value * words = NULL;
  if (count != 0 && args != GLECMA_NO_HANDLE && glecma_handle_get(agent, args, &array) == GLECMA_OK &&
      !glecma_value_is_undefined(array)) {
    uint32_t have = 0;
    words = glecma_slots_value_words(array, &have);
    count = have < count ? have : count;
  } else {
    count = 0;
  }
  (void)glecma_seam_side_push(agent, depth, (uint32_t)S[GLECMA_FRAME_NUMBER], words, count);
}

static uint32_t fill_frame(GLECMA_Agent * agent, uint64_t * S, const GLECMA_Unit * unit, GLECMA_Handle callee,
    GLECMA_Handle args) {
  GLECMA_Value array = GLECMA_UNDEFINED;
  uint32_t count = 0;
  if (args != GLECMA_NO_HANDLE && glecma_handle_get(agent, args, &array) == GLECMA_OK &&
      !glecma_value_is_undefined(array)) {
    const GLECMA_Value * words = glecma_slots_value_words(array, &count);
    for (uint32_t i = 0; i < count && i < unit->param_count; i++) {
      S[GLECMA_FRAME_HEADER_SLOTS + i] = words[i];
    }
    // A function that only keeps its arguments for `f.arguments` needs the list for the ones past its parameters.
    if (((unit->flags & GLECMA_UNIT_USES_ARGUMENTS) != 0 ||
            (count > unit->param_count && (unit->flags & GLECMA_UNIT_KEEPS_ARGUMENTS) != 0)) &&
        unit->param_count < unit->slot_count) {
      S[GLECMA_FRAME_HEADER_SLOTS + unit->param_count] = array;
    }
  }
  GLECMA_Value fv = GLECMA_UNDEFINED, cenv, cthis, cnt;
  if (callee != GLECMA_NO_HANDLE && glecma_handle_get(agent, callee, &fv) == GLECMA_OK &&
      glecma_script_function_captures(agent, fv, &cenv, &cthis, &cnt) == GLECMA_OK) {
    S[GLECMA_FRAME_ENVIRONMENT] = glecma_value_is_env(agent, cenv, NULL) ? cenv : GLECMA_UNDEFINED;
  }
  return count;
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
  FirstCall first;
  r = function_unit(agent, function, false, &evaluation, &record, &first, failure);
  GLECMA_UnitRecordView view;
  view.unit = first.unit;
  if (r == GLECMA_OK && first.cap != 0) {
    // A host call of a function that met a compiler cap has no run to raise the RangeError in.
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The function is over a compiler cap", NULL,
        glecma_compiler_cap_limit(first.cap), 0, NULL);
    r = GLECMA_ERR_LIMIT;
  }
  if (r == GLECMA_OK && view.unit == NULL) {
    r = bad_prepare(failure, "The function's unit record holds no unit");
  }
  GRCORE_FrameRef frame;
  GLECMA_Handle frame_this_value = this_value, frame_target = GLECMA_NO_HANDLE;
  if (r == GLECMA_OK) {
    note_entry_realm(agent);
    r = frame_this_of(agent, view.unit, function, this_value, &frame_this_value, &frame_target);
    if (r == GLECMA_ERR_UNSUPPORTED) {
      glecma_failure_set(failure, r, "A primitive this value needs its wrapper object", NULL, NULL, 0, NULL);
    }
  }
  if (r == GLECMA_OK) {
    glecma_agent_set_root(agent, GLECMA_ROOT_RUN_RESULT, GLECMA_UNDEFINED);
    r = push_frame(agent, view.unit, function, frame_this_value, frame_target, evaluation, record, 0, &frame, failure);
  }
  if (r == GLECMA_OK) {
    GRCORE_Stack * stack = grcore_context_stack(agent->context);
    uint64_t * S = grcore_stack_slots(stack, frame);
    uint32_t count = fill_frame(agent, S, view.unit, function, arguments);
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
  GLECMA_Handle construct_target; ///< Set by Construct for the one call it performs: the new target of its frame.
  const GLECMA_HostOperation * host_op; ///< Set by CallHostOperation for the one call it performs.
  bool tail_call;       ///< Set by a tail call for the one call it performs: its frame may be dropped.
  bool group_refused; ///< The cluster's limit refused a compile, or a kernel, its memory: the step is retried.
  uint64_t swept_at;  ///< The instructions executed when such a refusal last made the agent collect.
  uint32_t actions;     ///< The instrumented dispatch's actions this loop was started with (0: the normal dispatch).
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

/* The stream a frame of `unit` dispatches from: this context's copy when a patch made one, else the record's. */
static inline const uint8_t * stream_of(const GLECMA_Agent * agent, const GLECMA_Value record, const GLECMA_Unit * unit) {
  if (__builtin_expect(agent->seam != NULL, 0)) {
    const uint8_t * copy = glecma_seam_stream(agent->seam, unit);
    if (copy != NULL) {
      return copy;
    }
  }
  return glecma_unit_record_stream(agent, record, unit);
}

static void run_load(Run * r) {
  r->frame = grcore_stack_top(r->stack);
  r->S = grcore_stack_slots(r->stack, r->frame);
  r->unit = frame_unit(r->S);
  r->code = stream_of(r->agent, (GLECMA_Value)r->S[GLECMA_FRAME_UNIT_RECORD], r->unit);
  r->actions = glecma_seam_actions(r->agent->seam);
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

/* Records that the frame is at the instruction at `pc` in dispatch step `step`. The same instruction again (a retry, a
 * call about to be made, an entry poll taken) keeps the tool actions already done before it. */
static inline void save_op(Run * r, uint32_t pc, uint32_t step) {
  const uint64_t old = r->S[GLECMA_FRAME_OPERATION];
  if (__builtin_expect((old >> 32) & (STEP_BROKE | STEP_HOOKED), 0) && (uint32_t)old == pc) {
    step |= (uint32_t)(old >> 32) & (STEP_BROKE | STEP_HOOKED);
  }
  r->S[GLECMA_FRAME_OPERATION] = glecma_frame_operation(pc, step);
}

/* Records that the frame moves on to the instruction at `pc`, a different arrival: nothing is kept. */
static inline void save_next(Run * r, uint32_t pc) {
  r->S[GLECMA_FRAME_OPERATION] = glecma_frame_operation(pc, 0);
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
static Flow take_poll_flag(Run * r, GLECMA_PollKindTaken kind, uint32_t paused_flag) {
  flush_fuel(r);
  count_segments(r);
  r->in->stats.polls[kind]++;
  // The frame's identity is two raw words, read before the GC point: neither changes if the collection moves the
  // stack, so the slots are looked up once, after the poll (verdict_flow).
  const uint64_t number = r->S[GLECMA_FRAME_NUMBER];
  const uint32_t at = cur_pc(r);
  gc_point(r->agent, GRHEAP_GC_POINT_ENGINE_POLL);
  GRCORE_Verdict verdict = grcore_stack_poll(r->context, number, at);
  Flow f = verdict_flow(r, verdict);
  if (f == F_PAUSE) {
    r->S[GLECMA_FRAME_OPERATION] |= (uint64_t)paused_flag << 32;
  } else if (f == F_NEXT && __builtin_expect(r->agent->seam != NULL, 0)) {
    // A tool may have patched the stream or changed the dispatch mode at this poll: the loop goes on from the
    // stream and the mode it now has, so a patch armed at a stop takes effect in a frame already on the stack.
    r->code = stream_of(r->agent, (GLECMA_Value)r->S[GLECMA_FRAME_UNIT_RECORD], r->unit);
    if (glecma_seam_actions(r->agent->seam) != r->actions) {
      r->S[GLECMA_FRAME_OPERATION] |= (uint64_t)paused_flag << 32;
      return F_SWITCH;
    }
  }
  return f;
}

/* The run is unwinding. An unwind for one fuel scope alone (budget scopes, execution-model.md item 11) ends at the host
 * function that opened the scope, when it closes the scope: the frames the nested run pushed are gone and the host
 * function's C frame returned, so the run carries on from the native's own result. */
static bool unwinding_now(const Run * r) {
  GLECMA_Interp * in = r->in;
  if (in->unwinding && in->scope_unwind && grcore_context_fuel_scope_unwinding(r->context) == 0) {
    in->unwinding = false;
    in->scope_unwind = false;
  }
  return in->unwinding;
}

/* Records that the run is unwinding, and whether one fuel scope alone is the reason. */
static void mark_unwinding(GLECMA_Interp * in, const GRCORE_Context * context) {
  in->unwinding = true;
  in->scope_unwind = grcore_context_fuel_scope_unwinding(context) != 0;
}

static Flow take_poll(Run * r, GLECMA_PollKindTaken kind) {
  return take_poll_flag(r, kind, STEP_POLLED);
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
    mark_unwinding(in, agent->context);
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
    frames_left(r->agent, r->stack);
    mark_unwinding(r->in, r->context);
    return F_UNWIND;
  }
  (void)grcore_context_clear_request(r->context, r->in->guest_kind);
  (void)grcore_context_clear_request(r->context, r->in->limit_kind);
  // Dropping the frames ends the unwind of a fuel scope, and core would find none to report: they are left for whatever
  // comes next to drop, as a poll's unwind verdict leaves them (`dead_frames`).
  if (grcore_context_fuel_scope_unwinding(r->context) == 0) {
    (void)grcore_unwind_all(r->stack, NULL);
    frames_left(r->agent, r->stack);
  }
  r->in->unwinding = false;
  r->in->scope_unwind = false;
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
  const bool group_refused = r->group_refused;
  r->group_refused = false;
  if (refusals == refusals_before && !group_refused && result != GLECMA_ERR_OOM) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  if (refusals == refusals_before && !group_refused) {
    return end_out_of_memory(r);
  }
  flush_fuel(r);
  if (group_refused && refusals == refusals_before) {
    // The cluster's memory may be held by garbage of this agent's, regions above all. It is asked for once more after a
    // collection, and only then is the host told.
    const uint64_t executed = r->in->stats.instructions + r->instr;
    const bool again = r->swept_at != 0 && executed <= r->swept_at + 1u;
    r->swept_at = again ? 0 : executed;
    if (!again) {
      (void)grheap_collect(r->agent->heap);
      glecma_shared_blocks_sweep(r->agent);
      return F_SWITCH;
    }
  }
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
static bool truthy(const GLECMA_Agent * agent, GLECMA_Value v, bool * known) {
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
    return !glecma_value_is_htmldda(agent, v); // ToBoolean, Annex B.3.6: an [[IsHTMLDDA]] object is false
  }
  if (glecma_value_is_bigint(v)) {
    return glecma_bigint_value_sign(v) != 0;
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
static void restore_env(Run * r, uint32_t pc, uint32_t target);
static Flow throw_top(Run * r);
static Flow run_frames(Run * r);

/* The throw site of the exception now pending, recorded once where it is thrown: a throw that only carries it on
 * (a callee's exception delivered to its caller, a rethrow at the end of a finally) keeps the first site. */
static void note_throw_site(Run * r, uint32_t pc) {
  ThrowSite * site = &r->in->site;
  if (site->set) {
    return;
  }
  memset(site, 0, sizeof(*site));
  site->set = true;
  site->record = (uint32_t)r->S[GLECMA_FRAME_NUMBER];
  site->offset = pc;
  const GLECMA_Position * position = glecma_unit_position(r->unit, pc);
  if (position != NULL) {
    site->at.offset = (size_t)position->source_offset;
    site->at.line = position->line;
    site->at.column = position->column;
  }
}

static Flow begin_throw(Run * r, uint32_t pc) {
  note_throw_site(r, pc);
  save_op(r, pc, STEP_THROWING);
  Flow f = take_poll(r, GLECMA_POLLED_THROW);
  if (f != F_NEXT) {
    return f;
  }
  return throw_current(r);
}

static Flow next_job(Run * r);

/* The exception of a run's script, uncaught, is put aside while the jobs the script left run: clause 9.5 discards no job
 * for an abrupt completion. The jobs throw and catch exceptions of their own, so neither the pending slot nor its site
 * can hold it. */
static void hold_script_exception(Run * r) {
  GLECMA_Agent * agent = r->agent;
  (void)glecma_agent_set_root(agent, GLECMA_ROOT_SCRIPT_EXCEPTION, glecma_agent_root(agent, GLECMA_ROOT_PENDING_EXCEPTION));
  (void)glecma_agent_set_root(agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
  r->in->script_site = r->in->site;
  r->in->site.set = false;
  r->in->script_threw = true;
}

/* A run ended for good, or a new one begins: the exception put aside is nobody's result. */
static void drop_script_exception(GLECMA_Agent * agent) {
  if (agent->interp->script_threw) {
    agent->interp->script_threw = false;
    (void)glecma_agent_set_root(agent, GLECMA_ROOT_SCRIPT_EXCEPTION, GLECMA_UNDEFINED);
  }
}

/* The queue is empty: the run ends as its script did. */
static Flow end_drain(Run * r) {
  GLECMA_Agent * agent = r->agent;
  r->in->draining = false;
  if (!r->in->script_threw) {
    return F_END;
  }
  (void)glecma_agent_set_root(agent, GLECMA_ROOT_PENDING_EXCEPTION, glecma_agent_root(agent, GLECMA_ROOT_SCRIPT_EXCEPTION));
  r->in->site = r->in->script_site;
  drop_script_exception(agent);
  (void)grcore_port_post(r->in->port, r->in->guest_kind);
  (void)grcore_poll(r->context, (GRCORE_Location){NULL, 0}); // the script's frame is gone
  return end_unwound(r);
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
    if (h != NULL && h->kind != GLECMA_HANDLER_CATCH && h->kind != GLECMA_HANDLER_FINALLY) {
      // The compiler emits no handler of another kind: iteration closes through the routines it calls.
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    if (h != NULL) {
      // A catch handler takes the exception for good; a finally handler only holds it while its block runs, and its
      // rethrow carries the site on.
      if (h->kind == GLECMA_HANDLER_CATCH) {
        r->in->site.set = false;
      }
      restore_env(r, pc, h->target);
      SLOT(r, h->slot) = glecma_agent_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION);
      (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
      save_next(r, h->target);
      return F_SWITCH;
    }
    // The exception leaves this frame: a generator or an async function it belongs to is over.
    GLECMA_Coroutine * leaving = glecma_coroutine_of(r->agent, (GLECMA_Value)r->S[GLECMA_FRAME_COROUTINE]);
    if (leaving != NULL) {
      glecma_coroutine_finish(glecma_agent_heap(r->agent), leaving);
    }
    if (grcore_stack_frame_count(r->stack) <= r->base + 1) {
      if (r->nested) {
        pop_top(r);
        return F_THROWN;
      }
      if (r->in->draining) {
        // An exception that escapes a job ends that job alone (clause 9.5): the run's result is the script's, and the
        // drain goes on.
        (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
        r->in->site.set = false;
        flush_fuel(r);
        pop_top(r);
        return next_job(r);
      }
      if (glecma_job_queue_empty(r->agent)) {
        glecma_clear_kept_objects(r->agent);
        if (glecma_registry_scan(r->agent) != GLECMA_OK) {
          // The exception is the run's result all the same; the agent's next run looks for the cleanup jobs again.
          return end_guest(r);
        }
        if (glecma_job_queue_empty(r->agent)) {
          return end_guest(r);
        }
      }
      hold_script_exception(r);
      flush_fuel(r);
      pop_top(r);
      return next_job(r);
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
  P_UNWOUND,        ///< The run is unwinding (a nested loop ended unwound).
  P_LOST            ///< A tail call dropped its frame and could not push the callee's: the run ends in memory.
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

static Flow bigint_binary(Run * r, const GLECMA_Instruction * in, uint32_t pc, GLECMA_Value a, GLECMA_Value b,
    uint64_t refusals_before);
static Flow bigint_unary(Run * r, const GLECMA_Instruction * in, uint32_t pc, GLECMA_Value a, uint64_t refusals_before);
static Flow direct_eval_op(Run * r, const GLECMA_Instruction * in, uint32_t pc);
static Performed throw_row(Run * r, uint32_t code, const char * detail, GLECMA_Result * result);
static Performed throw_expr(Run * r, uint32_t code, GLECMA_Result * result);

/* The unit of a script function about to be called, made at its first call. True when it is ready; otherwise the
 * call came to `*p` with `*result` (a thrown RangeError for a compiler cap, a refused allocation the step is retried
 * after, an unwind a poll ended the compile with, or work not built). */
static bool call_unit(Run * r, GLECMA_Handle callee, GLECMA_Handle * evaluation, GLECMA_Handle * record,
    GLECMA_Unit ** unit, Performed * p, GLECMA_Result * result) {
  FirstCall first;
  r->group_refused = false;
  GLECMA_Result s = function_unit(r->agent, callee, true, evaluation, record, &first, NULL);
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (s != GLECMA_OK) {
    if (unwinding_now(r)) {
      *p = P_UNWOUND;
      return false;
    }
    r->group_refused = first.refused;
    *result = s;
    *p = P_REFUSED;
    return false;
  }
  if (first.cap != 0) {
    *p = throw_row(r, GLECMA_ERROR_CODE_CAP_BASE + first.cap, NULL, result);
    return false;
  }
  *unit = first.unit;
  return true;
}

/* Whether the frame on top can be dropped by a tail call: not a construct, whose result may be the object it made
 * (clause 10.2.2 steps 10 to 12). */
static bool tail_replaceable(const Run * r) {
  if (r->unit->kind == GLECMA_FNKIND_DERIVED_CONSTRUCTOR) {
    return false;
  }
  return !((r->unit->kind == GLECMA_FNKIND_FUNCTION || r->unit->kind == GLECMA_FNKIND_CONSTRUCTOR) &&
      glecma_value_is_object(r->S[GLECMA_FRAME_NEW_TARGET]));
}

/* A native function runs in its own realm, so that what it makes and throws is that realm's; `out_previous` is what
 * leave_native_realm puts back, and no handle while the agent has one realm. */
static GLECMA_Result enter_native_realm(GLECMA_Agent * agent, GLECMA_Value native, GLECMA_Handle * out_previous) {
  if (__builtin_expect(!glecma_realm_several(agent), 1)) {
    return GLECMA_OK;
  }
  const GLECMA_Value realm = glecma_function_realm_word(agent, native);
  GLECMA_Result s = glecma_handle_new(agent, glecma_realm_current_word(agent), out_previous, NULL);
  if (s == GLECMA_OK) {
    glecma_realm_switch(agent, realm); // no allocation since the word was read
  }
  return s;
}

static void leave_native_realm(GLECMA_Agent * agent, GLECMA_Handle previous) {
  GLECMA_Value realm = GLECMA_UNDEFINED;
  if (previous != GLECMA_NO_HANDLE && glecma_handle_get(agent, previous, &realm) == GLECMA_OK) {
    glecma_realm_switch(agent, realm);
  }
}

/* Performs a call (or a delegate the callee answered): a script function's frame is pushed above the caller,
 * a native runs inside its own activation record and its answer, a delegate included, is followed in turn;
 * a native's call request becomes a continuation record with the callee's frame above it. A routine is a
 * registered unit whose frame is pushed with the delegate's arguments. The caller's frame is left at
 * (pc, step) before anything is pushed or called. `out_requested` is set once a native has returned PENDING:
 * whatever its C code did is done. */
static Performed follow_call(Run * r, GLECMA_Handle callee, GLECMA_Handle this_value, GLECMA_Handle args,
    uint32_t routine, uint32_t step, GLECMA_Handle * out_value, GLECMA_Result * out_result, bool * out_requested) {
  GLECMA_Agent * agent = r->agent;
  // The host operation this call is, if CallHostOperation made it: the first pass only; what it delegates or
  // requests is called as any call is.
  const GLECMA_HostOperation * host_op = r->host_op;
  r->host_op = NULL;
  const bool tail = r->tail_call;
  r->tail_call = false;
  for (;;) {
    GLECMA_Unit * unit = NULL;
    GLECMA_Handle evaluation = GLECMA_NO_HANDLE, record = GLECMA_NO_HANDLE;
    GLECMA_Handle function = GLECMA_NO_HANDLE;
    uint32_t number = 0;
    if (routine != GLECMA_ROUTINE_NONE) {
      unit = routine_unit(r->in, routine, &number);
      if (unit == NULL && !r->in->image_tried) {
        // The built-in image is read into an agent the first time one of its routines is delegated.
        r->in->image_tried = true;
        GLECMA_Handle realm = GLECMA_NO_HANDLE;
        GLECMA_Result loaded = glecma_realm_current(agent, &realm, NULL);
        if (loaded == GLECMA_OK && realm != GLECMA_NO_HANDLE) {
          loaded = glecma_builtin_image_register(agent, realm, NULL);
        }
        if (loaded == GLECMA_OK) {
          unit = routine_unit(r->in, routine, &number);
        }
        r->S = grcore_stack_slots(r->stack, r->frame);
        if (loaded == GLECMA_ERR_LIMIT || loaded == GLECMA_ERR_OOM) {
          // A refused allocation is not an image that cannot be read: the step runs again (registering a routine again
          // replaces it), or the run ends with the memory unwind.
          r->in->image_tried = false;
          *out_result = loaded;
          return P_REFUSED;
        }
      }
      if (unit == NULL) {
        *out_result = GLECMA_ERR_INTERNAL; // every routine an operation delegates to is in the built-in image
        return P_REFUSED;
      }
      r->in->stats.delegates++;
    } else {
      GLECMA_Value cv = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, callee, &cv);
      uint32_t ordinal;
      const GLECMA_Result info = glecma_value_is_object(cv)
          ? glecma_script_function_info(agent, callee, &evaluation, &ordinal, NULL) : GLECMA_ERR_INVALID;
      if (info == GLECMA_ERR_LIMIT || info == GLECMA_ERR_OOM) {
        *out_result = info;
        return P_REFUSED;
      }
      if (info == GLECMA_OK) {
        Performed p;
        if (!call_unit(r, callee, &evaluation, &record, &unit, &p, out_result)) {
          return p;
        }
        function = callee;
      } else if (host_op == NULL && !glecma_is_callable(agent, cv)) {
        return throw_expr(r, GLECMA_ERROR_CODE_NOT_CALLABLE, out_result);
      } else {
        // A native: its own activation record, no conservative segment declared (it holds its values in
        // handles only, as every native of this engine does; an opaque native that holds raw values and
        // re-enters declares its segment at the re-entry).
        flush_fuel(r);
        GRCORE_ActivationRef act;
        // An opaque host operation holds raw words and may re-enter: its activation declares a segment of the C
        // stack and cannot pause. Everything else declares none (the statistic of C segments counts these).
        uintptr_t opaque_words[8] = {0};
        GRCORE_CSegment opaque_segment = {(uintptr_t)opaque_words, (uintptr_t)opaque_words + sizeof(opaque_words)};
        bool opaque = host_op != NULL && host_op->kind == GLECMA_HOST_OPERATION_OPAQUE;
        GRCORE_Result entered = grcore_activation_enter(r->stack, GRCORE_ACTIVATION_NATIVE, r->in->engine, opaque,
            opaque ? &opaque_segment : NULL, &act);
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
        if (s == GLECMA_OK && host_op != NULL) {
          s = host_op->entry.fn(agent, callee, this_value, args, &o, NULL);
          if (s == GLECMA_OK && host_op->kind == GLECMA_HOST_OPERATION_SCRIPT_FREE &&
              o.completion != GLECMA_DONE && o.completion != GLECMA_THREW) {
            s = GLECMA_ERR_INTERNAL; // a script-free operation that asks for script is the operation's defect
          }
          if (s == GLECMA_OK && host_op->kind != GLECMA_HOST_OPERATION_RESUMABLE && o.completion == GLECMA_PENDING) {
            s = GLECMA_ERR_INTERNAL; // only a resumable operation may answer PENDING
          }
        } else if (s == GLECMA_OK) {
          const GLECMA_Handle outer = agent->running_native;
          GLECMA_Value native = GLECMA_UNDEFINED;
          (void)glecma_handle_get(agent, callee, &native);
          agent->running_native = glecma_builtin_initial_name(agent, native) != NULL ? callee : GLECMA_NO_HANDLE;
          GLECMA_Handle previous = GLECMA_NO_HANDLE;
          s = enter_native_realm(agent, native, &previous);
          if (s == GLECMA_OK) {
            s = glecma_op_call(agent, callee, this_value, args, &o, NULL);
          }
          leave_native_realm(agent, previous);
          agent->running_native = outer;
        }
        r->S = grcore_stack_slots(r->stack, r->frame);
        bool pending = s == GLECMA_OK && o.completion == GLECMA_PENDING;
        (void)grcore_activation_leave(r->stack, act);
        if (unwinding_now(r)) {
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
          GLECMA_Value entered_word = GLECMA_UNDEFINED;
          (void)glecma_handle_get(agent, callee, &entered_word);
          // A built-in whose C code only enters its routine had done nothing yet; any other native may have.
          return (s == GLECMA_ERR_LIMIT || s == GLECMA_ERR_OOM) && !glecma_builtin_only_enters(agent, entered_word)
              ? P_NATIVE_REFUSED : P_REFUSED;
        }
        if (o.completion == GLECMA_THREW) {
          return P_THREW;
        }
        if (o.completion == GLECMA_DONE) {
          *out_value = o.value;
          return P_DONE_NATIVE;
        }
        if (pending) {
          *out_requested = true;
          s = take_request(r, step, &callee, &args);
          if (s == GLECMA_OK) {
            s = glecma_handle_new(agent, GLECMA_UNDEFINED, &this_value, NULL);
          }
          if (s != GLECMA_OK) {
            *out_result = s;
            return P_REFUSED;
          }
          routine = GLECMA_ROUTINE_NONE;
          host_op = NULL;
          continue;
        }
        host_op = NULL;
        callee = o.value;
        this_value = o.receiver;
        args = o.arguments;
        routine = o.routine;
        continue;
      }
    }
    // PrepareForTailCall (clause 15.10.3): the caller's frame is dropped when it is still the one on top (a resumable
    // native's continuation record keeps it) and its end needs nothing of it (a construct's result does). Every
    // callee this loop goes on to, through a bound function or a routine of the image, takes the place in turn.
    bool replace = false;
    uint64_t replaced_bytes = 0;
    uint32_t elided = 0;
    uint64_t tailed = 0;
    if (tail && grcore_stack_top(r->stack).offset == r->frame.offset && tail_replaceable(r)) {
      replace = true;
      replaced_bytes = GLECMA_CORE_FRAME_HEADER_BYTES + 8u * ((uint64_t)GLECMA_FRAME_HEADER_SLOTS + r->unit->slot_count);
      elided = glecma_frame_elided(r->S[GLECMA_FRAME_ARGUMENTS]);
      elided = elided < GLECMA_FRAME_ELIDED_MAX ? elided + 1u : elided;
      // A user frame that tail-calls is strict code's; a built-in's frame hands on what the frame it replaced said.
      tailed = r->unit->privileged == 0 ? GLECMA_FRAME_TAILED_BY_STRICT
                                        : r->S[GLECMA_FRAME_ARGUMENTS] & GLECMA_FRAME_TAILED_BY_STRICT;
    }
    // The engine's own caps on the guest stack come first, before runtime-core's depth budget is charged: a host
    // budget set below them ends the run with the budget's verdict, never with a RangeError the program could catch.
    if (grcore_stack_frame_count(r->stack) - (replace ? 1u : 0u) >= agent->options[GLECMA_OPTION_CALL_DEPTH]) {
      return throw_row(r, GLECMA_ERROR_CODE_CALL_DEPTH, NULL, out_result);
    }
    const uint64_t pushed_bytes =
        GLECMA_CORE_FRAME_HEADER_BYTES + 8u * ((uint64_t)GLECMA_FRAME_HEADER_SLOTS + unit->slot_count);
    if ((uint64_t)grcore_stack_bytes_used(r->stack) - replaced_bytes + pushed_bytes >
        agent->options[GLECMA_OPTION_STACK_BYTES]) {
      return throw_row(r, GLECMA_ERROR_CODE_STACK_BYTES, NULL, out_result);
    }
    // A class constructor has no [[Call]] (clause 10.2.1 step 2): only a construct, which gave the new target, runs it.
    if (function != GLECMA_NO_HANDLE && (unit->kind == GLECMA_FNKIND_CONSTRUCTOR ||
            unit->kind == GLECMA_FNKIND_DERIVED_CONSTRUCTOR) && r->construct_target == GLECMA_NO_HANDLE) {
      // The TypeError is of the class's realm: its context is made before the check refuses the call.
      const GLECMA_Value caller_realm = glecma_realm_current_word(agent);
      if (glecma_realm_several(agent)) {
        GLECMA_Value callee_value = GLECMA_UNDEFINED;
        (void)glecma_handle_get(agent, function, &callee_value);
        glecma_realm_switch(agent, glecma_function_realm_word(agent, callee_value));
      }
      const Performed thrown = throw_row(r, GLECMA_ERROR_CODE_CLASS_CONSTRUCTOR_CALL, NULL, out_result);
      glecma_realm_switch(agent, caller_realm);
      return thrown;
    }
    // Push the frame of `unit` above the caller.
    GRCORE_FrameRef frame;
    GLECMA_Handle frame_this_value = this_value, frame_target = r->construct_target;
    r->construct_target = GLECMA_NO_HANDLE;
    GLECMA_Result s = GLECMA_OK;
    if (function != GLECMA_NO_HANDLE) {
      GLECMA_Handle arrow_target;
      s = frame_this_of(agent, unit, function, this_value, &frame_this_value, &arrow_target);
      if (arrow_target != GLECMA_NO_HANDLE) {
        frame_target = arrow_target;
      }
    }
    if (s == GLECMA_OK && replace) {
      // Room for the new frame first, while a refusal still finds the old one to retry from: the push that follows
      // the pop then allocates nothing.
      GRCORE_Result room = grcore_stack_reserve(r->stack, (size_t)pushed_bytes);
      r->S = grcore_stack_slots(r->stack, r->frame);
      s = room == GRCORE_OK ? GLECMA_OK : glecma_result_from_grcore(room);
    }
    if (s == GLECMA_OK) {
      if (replace) {
        pop_frame(agent, r->stack, r->frame);
      }
      s = push_frame(agent, unit, function, frame_this_value, frame_target, evaluation, record, number, &frame, NULL);
      // The frame of a public built-in's routine runs the built-in function, which is the third word its arguments give
      // (the callee), so that a stack trace can name it and leave out an error's own constructor.
      if (s == GLECMA_OK && routine >= GLECMA_BUILTIN_ROUTINE_BASE &&
          unit->visibility == GLECMA_VISIBILITY_PUBLIC_BUILTIN) {
        GLECMA_Value native = GLECMA_UNDEFINED;
        (void)glecma_slots_get(agent, args, 2, &native);
        grcore_stack_slots(r->stack, frame)[GLECMA_FRAME_FUNCTION] = native;
        if (__builtin_expect(glecma_realm_several(agent), 0)) {
          glecma_realm_switch(agent, glecma_function_realm_word(agent, native));
        }
      }
      if (s != GLECMA_OK && replace) {
        return P_LOST;
      }
    }
    if (s != GLECMA_OK) {
      *out_result = s;
      return P_REFUSED;
    }
    uint64_t * S = grcore_stack_slots(r->stack, frame);
    uint32_t count = fill_frame(agent, S, unit, function, args);
    S[GLECMA_FRAME_ARGUMENTS] =
        glecma_frame_with_elided(glecma_frame_arguments(GLECMA_FRAME_SCRIPT, count), elided) | tailed;
    if (__builtin_expect(agent->seam != NULL, 0) && glecma_seam_attached(agent->seam)) {
      side_copy(agent, r->stack, unit, S, args, count);
    }
    return P_PUSHED;
  }
}

static Performed perform_call(Run * r, GLECMA_Handle callee, GLECMA_Handle this_value, GLECMA_Handle args,
    uint32_t routine, uint32_t step, GLECMA_Handle * out_value, GLECMA_Result * out_result) {
  bool requested = false;
  const Performed p = follow_call(r, callee, this_value, args, routine, step, out_value, out_result, &requested);
  if (p == P_REFUSED && requested && (*out_result == GLECMA_ERR_LIMIT || *out_result == GLECMA_ERR_OOM)) {
    // Whatever was refused in making the call the native asked for, a step run again would run the native again.
    return P_NATIVE_REFUSED;
  }
  return p;
}

static Flow do_return(Run * r, GLECMA_Value value);
static Flow leave_frame(Run * r, GLECMA_Value value);
static Flow await_suspend(Run * r, uint32_t pc, GLECMA_Value answer);
static Performed resume_coroutine(Run * r, uint32_t pc, GLECMA_Value object, uint32_t kind, GLECMA_Value value,
    GLECMA_Result * result);
static Performed throw_row(Run * r, uint32_t code, const char * detail, GLECMA_Result * result);
static Performed throw_expr(Run * r, uint32_t code, GLECMA_Result * result);

/* The finish of the instruction a frame waits at: `value` is what the callee returned (or a getter's value),
 * delivered at dispatch step `step`. The frame on top is the instruction's. The rebuilt-frame entry (RC-43)
 * ends here too. */
/* The instructions whose general path is a routine of the image that answers the instruction's result. */
static bool operator_result_opcode(uint32_t op) {
  return (op >= GLECMA_OP_Add && op <= GLECMA_OP_NotEqual) || op == GLECMA_OP_LessThanImm ||
         (op >= GLECMA_OP_Negate && op <= GLECMA_OP_Decrement) ||
         (op >= GLECMA_OP_ToNumber && op <= GLECMA_OP_ToPropertyKey) || op == GLECMA_OP_DeleteKeyed;
}

static Flow finish_at(Run * r, uint32_t step, GLECMA_Value value) {
  uint32_t pc = cur_pc(r);
  GLECMA_Instruction in;
  if (!glecma_decode(r->unit->bytes, r->unit->code_size, pc, &in) || step >= in.info->step_count) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  switch (in.opcode) {
  case GLECMA_OP_Call:
  case GLECMA_OP_CallWithThis:
  case GLECMA_OP_Construct:
  case GLECMA_OP_CallSpread:
  case GLECMA_OP_ConstructSpread:
  case GLECMA_OP_SuperCall:
  case GLECMA_OP_SuperCallSpread:
  case GLECMA_OP_GetNamed:
  case GLECMA_OP_GetKeyed:
  case GLECMA_OP_GetSuperNamed:
  case GLECMA_OP_GetSuperKeyed:
  case GLECMA_OP_GetPrivate:
  case GLECMA_OP_HasPrivate:
  case GLECMA_OP_LoadGlobal:
  case GLECMA_OP_LoadGlobalForTypeof:
  case GLECMA_OP_LoadEnv:
  case GLECMA_OP_LoadEnvChecked:
  case GLECMA_OP_LoadEnvRaw:
  case GLECMA_OP_IntrinsicToLength:
  case GLECMA_OP_IntrinsicToPropertyKey:
  case GLECMA_OP_IntrinsicToPrimitive:
  case GLECMA_OP_IntrinsicHasProperty:
  case GLECMA_OP_IntrinsicOwnKeys:
  case GLECMA_OP_IntrinsicCall:
  case GLECMA_OP_IntrinsicConstruct:
  case GLECMA_OP_IntrinsicConstructWithPrototype:
  case GLECMA_OP_IntrinsicInternalMethod:
  case GLECMA_OP_IntrinsicOrdinary:
  case GLECMA_OP_IntrinsicRoutine:
  case GLECMA_OP_IntrinsicResumeGenerator:
  case GLECMA_OP_IteratorDone:
  case GLECMA_OP_CallHostOperation:
    SLOT(r, in.operands[0]) = value;
    break;
  case GLECMA_OP_IntrinsicGetMethod: {
    // GetMethod (clause 7.3.11): the value a delegated [[Get]] answered, undefined or null for no method, and a
    // TypeError for anything that is not callable.
    GLECMA_Value v = value;
    if (glecma_value_is_undefined(v) || glecma_value_is_null(v)) {
      v = GLECMA_UNDEFINED;
    } else if (!glecma_is_callable(r->agent, v)) {
      GLECMA_Result s = glecma_scope_open(r->agent, NULL);
      GLECMA_Result result = GLECMA_OK;
      if (s != GLECMA_OK) {
        return end_out_of_memory(r);
      }
      Performed p = throw_expr(r, GLECMA_ERROR_CODE_NOT_CALLABLE, &result);
      (void)glecma_scope_close(r->agent);
      return p == P_THREW ? throw_top(r) : end_out_of_memory(r);
    }
    SLOT(r, in.operands[0]) = v;
    break;
  }
  case GLECMA_OP_SetSuperNamed:
  case GLECMA_OP_SetSuperKeyed:
    // The routine that did the [[Set]] answers whether it succeeded (a setter's call always does): in strict code a
    // refusal is a TypeError (clause 6.2.5.6 PutValue step 5.d).
    if ((r->unit->flags & GLECMA_UNIT_STRICT) != 0 && value == glecma_value_from_bool(false)) {
      GLECMA_Result s = glecma_scope_open(r->agent, NULL);
      GLECMA_Result result = GLECMA_OK;
      if (s != GLECMA_OK) {
        return end_out_of_memory(r);
      }
      Performed p = throw_expr(r, GLECMA_ERROR_CODE_CANNOT_ASSIGN_READ_ONLY, &result);
      (void)glecma_scope_close(r->agent);
      return p == P_THREW ? throw_top(r) : end_out_of_memory(r);
    }
    break;
  case GLECMA_OP_IntrinsicTailCall:
  case GLECMA_OP_TailCall:
  case GLECMA_OP_TailCallWithThis:
  case GLECMA_OP_TailCallSpread:
    r->instr++;
    return do_return(r, value); // the call's value is this unit's
  case GLECMA_OP_IntrinsicCreateDataPropertyOrThrow:
  case GLECMA_OP_IntrinsicDefinePropertyOrThrow:
  case GLECMA_OP_IntrinsicDeletePropertyOrThrow:
    break;
  case GLECMA_OP_CopyDataProperties:
  case GLECMA_OP_IteratorClose:
  case GLECMA_OP_ArraySpread:
    break;
  case GLECMA_OP_ResolveName:
  case GLECMA_OP_LoadName:
  case GLECMA_OP_LoadNameForTypeof:
  case GLECMA_OP_DeleteName:
  case GLECMA_OP_LoadResolved:
  case GLECMA_OP_DirectEval:
    SLOT(r, in.operands[0]) = value;
    break;
  case GLECMA_OP_StoreResolved:
    break;
  case GLECMA_OP_LoadNameForCall: {
    // The routine's answer is a pair, read by its word: a finish has no step to run again if a handle is refused.
    uint32_t length = 0;
    const GLECMA_Value * pair = glecma_slots_cell(r->agent, value) != NULL ? glecma_slots_value_words(value, &length) : NULL;
    if (pair == NULL || length != 2u) {
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    const GLECMA_Value function = pair[0], this_value = pair[1];
    SLOT(r, in.operands[0]) = function;
    SLOT(r, in.operands[1]) = this_value;
    break;
  }
  case GLECMA_OP_ForInPrepare:
    SLOT(r, in.operands[0]) = value;
    break;
  case GLECMA_OP_ForInNext:
    if (value == GLECMA_UNINITIALIZED) {
      // The routine answers the marker when no key is left: the instruction jumps.
      save_next(r, (uint32_t)((int64_t)pc + in.operands[2]));
      return F_NEXT;
    }
    SLOT(r, in.operands[0]) = value;
    break;
  case GLECMA_OP_Await:
    return await_suspend(r, pc, value);
  case GLECMA_OP_AsyncSettle: {
    // The routine settled the async function's promise and answered it: the function is over, and returns it.
    GLECMA_Coroutine * cell = glecma_coroutine_of(r->agent, (GLECMA_Value)r->S[GLECMA_FRAME_COROUTINE]);
    if (cell != NULL) {
      glecma_coroutine_finish(glecma_agent_heap(r->agent), cell);
    }
    return do_return(r, value);
  }
  case GLECMA_OP_GetAsyncIterator:
  case GLECMA_OP_GetIterator: {
    // The routine answers the iterator and its next method as a pair of words.
    uint32_t n = 0;
    const GLECMA_Value * words = glecma_slots_value_words(value, &n);
    if (words == NULL || n < 2) {
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    SLOT(r, in.operands[0]) = words[0];
    SLOT(r, in.operands[1]) = words[1];
    break;
  }
  case GLECMA_OP_IteratorStep:
    if (value == GLECMA_UNINITIALIZED) {
      // The routine answers the marker for a finished iterator: the instruction jumps. The instruction was counted
      // when it was dispatched.
      save_next(r, (uint32_t)((int64_t)pc + in.operands[3]));
      return F_NEXT;
    }
    SLOT(r, in.operands[0]) = value;
    break;
  case GLECMA_OP_DeleteNamed:
    // The [[Delete]] a delegate performed (a proxy's trap): strict code has thrown for a refusal, and its `delete` is
    // true (clause 13.5.1.2).
    SLOT(r, in.operands[0]) =
        (r->unit->flags & GLECMA_UNIT_STRICT) != 0 ? glecma_value_from_bool(true) : value;
    break;
  case GLECMA_OP_SetNamed:
  case GLECMA_OP_SetKeyed:
  case GLECMA_OP_SetPrivate:
  case GLECMA_OP_InitializeInstanceElements:
  case GLECMA_OP_DefineNamed:
  case GLECMA_OP_DefineKeyed:
  case GLECMA_OP_DefineMethod:
  case GLECMA_OP_StoreGlobal:
  case GLECMA_OP_CheckGlobalBinding:
  case GLECMA_OP_InitGlobal:
  case GLECMA_OP_StoreEnv:
  case GLECMA_OP_StoreEnvChecked:
  case GLECMA_OP_InitEnv:
  case GLECMA_OP_SetPrototype:
    break;
  default:
    if (operator_result_opcode(in.opcode)) {
      SLOT(r, in.operands[0]) = value;
      break;
    }
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  save_next(r, pc + in.length);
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
  if (unwinding_now(r)) {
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
  r.code = stream_of(agent, (GLECMA_Value)r.S[GLECMA_FRAME_UNIT_RECORD], r.unit);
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
  case P_LOST:
    return end_out_of_memory(r);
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

/* The job queue's drain (execution-model.md, "Suspendable frames and jobs"): when the bottom frame of a run has
 * returned or thrown, the oldest job is called as a new bottom frame, and the run ends, with the script's value or its
 * exception, when the queue is empty. A run that is ended for good (a limit, a termination) starts no job and leaves in
 * the queue those that have not begun; the agent's next run drains them. A job is a
 * callable and its arguments; the engine's own are native functions that delegate to a routine of the image, so a job's
 * frame is a script frame and nothing of C is held under it. A job that completes in C is done; an exception that
 * escapes a job is dropped (the engine's jobs catch their own, and the host's report of one is M5 s4's hook). */
static Flow next_job(Run * r) {
  GLECMA_Agent * agent = r->agent;
  for (;;) {
    glecma_clear_kept_objects(agent); // the script, or the job before this one, has ended
    if (glecma_async_waits_due(agent)) {
      glecma_async_waits_settle(agent); // queues jobs
    }
    if (glecma_job_queue_empty(agent)) {
      // The cleanup jobs come after every other (clause 9.9.4.1 leaves the time to the host).
      if (glecma_registry_scan(agent) != GLECMA_OK) {
        return end_out_of_memory(r);
      }
      if (glecma_job_queue_empty(agent)) {
        return end_drain(r);
      }
    }
    GLECMA_Result s = glecma_scope_open(agent, NULL);
    if (s != GLECMA_OK) {
      return end_out_of_memory(r);
    }
    // The job is taken once its handles exist, so a refusal loses none.
    GLECMA_Handle hjob = GLECMA_NO_HANDLE, hcb = GLECMA_NO_HANDLE, hargs = GLECMA_NO_HANDLE, hthis = GLECMA_NO_HANDLE;
    GLECMA_Handle * const all[] = {&hjob, &hcb, &hargs, &hthis};
    for (size_t i = 0; s == GLECMA_OK && i < sizeof(all) / sizeof(all[0]); i++) {
      s = glecma_handle_new(agent, GLECMA_UNDEFINED, all[i], NULL);
    }
    if (s != GLECMA_OK) {
      (void)glecma_scope_close(agent);
      return end_out_of_memory(r);
    }
    GLECMA_Value cb = GLECMA_UNDEFINED, args = GLECMA_UNDEFINED;
    (void)glecma_handle_set(agent, hjob, glecma_job_queue_take(agent));
    (void)glecma_slots_get(agent, hjob, GLECMA_JOB_CALLBACK, &cb);
    (void)glecma_slots_get(agent, hjob, GLECMA_JOB_ARGUMENTS, &args);
    (void)glecma_handle_set(agent, hcb, cb);
    (void)glecma_handle_set(agent, hargs, args);
    r->in->draining = true;
    GLECMA_Handle value = GLECMA_NO_HANDLE;
    GLECMA_Result result = GLECMA_OK;
    uint64_t refusals = grcore_context_memory_refusals(r->context);
    Performed p = perform_call(r, hcb, hthis, hargs, GLECMA_ROUTINE_NONE, 0, &value, &result);
    if (p == P_REFUSED && (result == GLECMA_ERR_OOM || grcore_context_memory_refusals(r->context) != refusals)) {
      GLECMA_Value job = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, hjob, &job);
      glecma_job_queue_put_back(agent, job); // it has not begun: the agent's next run starts it
    } else {
      (void)glecma_handle_get(agent, hcb, &cb);
      (void)glecma_handle_get(agent, hargs, &args);
      glecma_registry_job_begun(agent, cb, args);
    }
    (void)glecma_scope_close(agent);
    switch (p) {
    case P_PUSHED:
      return F_SWITCH;
    case P_DONE:
    case P_DONE_NATIVE:
      continue;
    case P_THREW:
      (void)glecma_agent_set_root(agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
      continue;
    case P_UNWOUND:
      return end_unwound(r);
    default:
      if (result == GLECMA_ERR_UNSUPPORTED) {
        return engine_limit(r, GLECMA_REASON_UNSUPPORTED);
      }
      if (result == GLECMA_ERR_OOM || grcore_context_memory_refusals(r->context) != refusals) {
        return end_out_of_memory(r);
      }
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
  }
}

static Flow do_return(Run * r, GLECMA_Value value) {
  r->instr++;
  // [[Construct]] of an ordinary function (clause 10.2.2 step 10): a result that is not an object is the new
  // object the call made.
  if ((r->unit->kind == GLECMA_FNKIND_FUNCTION || r->unit->kind == GLECMA_FNKIND_CONSTRUCTOR) &&
      glecma_value_is_object(r->S[GLECMA_FRAME_NEW_TARGET]) &&
      !glecma_value_is_object(value)) {
    value = r->S[GLECMA_FRAME_THIS];
  }
  if (r->unit->kind == GLECMA_FNKIND_DERIVED_CONSTRUCTOR && !glecma_value_is_object(value) &&
      grcore_stack_frame_count(r->stack) > r->base + 1) {
    // A derived constructor's result that is no object is an error of the construct, thrown once the body has ended:
    // the unbound `this` (clause 10.2.2 step 12.a) or a value that is neither an object nor undefined (step 10.b).
    const uint32_t code = value == GLECMA_UNINITIALIZED ? GLECMA_ERROR_CODE_THIS_BEFORE_SUPER : GLECMA_ERROR_CODE_DERIVED_RETURN;
    flush_fuel(r);
    pop_top(r);
    GLECMA_Result opened = glecma_scope_open(r->agent, NULL);
    GLECMA_Result result = GLECMA_OK;
    if (opened != GLECMA_OK) {
      return end_out_of_memory(r);
    }
    Performed p = throw_row(r, code, NULL, &result);
    (void)glecma_scope_close(r->agent);
    return p == P_THREW ? throw_top(r) : end_out_of_memory(r);
  }
  return leave_frame(r, value);
}

/* The frame on top leaves the stack with `value` for what is below it: a return, or a suspension. */
static Flow leave_frame(Run * r, GLECMA_Value value) {
  flush_fuel(r);
  if (grcore_stack_frame_count(r->stack) <= r->base + 1) {
    if (r->nested) {
      r->ret = value;
      pop_top(r);
      return F_END;
    }
    if (!r->in->draining) {
      (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_RUN_RESULT, value);
    }
    pop_top(r);
    return next_job(r);
  }
  pop_top(r);
  return deliver(r, GRCORE_CALLEE_RETURNED, value);
}

/* A step the compiler and the built-in image never make: the library's own invariant failed. */
static Flow invariant_failed(Run * r) {
  return engine_limit(r, GLECMA_REASON_INTERNAL);
}

static GLECMA_Value number_binary(uint32_t opcode, double x, double y);
static Flow binary_general(Run * r, const GLECMA_Instruction * in, uint32_t pc);
static bool long_text_equality(GLECMA_Value a, GLECMA_Value b);
static Flow long_text_equal(Run * r, const GLECMA_Instruction * in, uint32_t pc, GLECMA_Value a, GLECMA_Value b,
    uint64_t refusals_before);

static Flow arith(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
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
    if (glecma_value_is_string(a) && glecma_value_is_string(b) && long_text_equality(a, b)) {
      return long_text_equal(r, in, pc, a, b, grcore_context_memory_refusals(r->context));
    }
    bool eq = glecma_is_strictly_equal(a, b);
    SLOT(r, dst) = (eq != (in->opcode == GLECMA_OP_StrictNotEqual)) ? GLECMA_TRUE : GLECMA_FALSE;
    return F_NEXT;
  }
  if (!glecma_value_is_number(a) || !glecma_value_is_number(b)) {
    return binary_general(r, in, pc);
  }
  SLOT(r, dst) = number_binary(in->opcode, glecma_number_value(a), glecma_number_value(b));
  return F_NEXT;
}

static Performed throw_row(Run * r, uint32_t code, const char * detail, GLECMA_Result * result);
static Performed throw_expr(Run * r, uint32_t code, GLECMA_Result * result);
static Flow broken_step(Run * r);

/* The host operations of hooks.def by number, and how many operands each takes. */
#define GLECMA_HOOK(id, number, arity, operation) GLECMA_HOOK_##id = (number),
enum {
#include "interp/hooks.def"
  GLECMA_HOOK_COUNT
};
#undef GLECMA_HOOK
#define GLECMA_HOOK(id, number, arity, operation) [number] = (arity),
static const uint32_t hook_arity[] = {
#include "interp/hooks.def"
};
#undef GLECMA_HOOK
_Static_assert(sizeof(hook_arity) / sizeof(hook_arity[0]) == GLECMA_HOOK_COUNT, "the hooks are numbered in order");

/* The number of each kernel of kernels.def, for the instructions that run one directly. */
enum {
#define GLECMA_KERNEL(id, entry, class, unit, arity, effects, reads, writes) KERNEL_ID_##id,
#include "interp/kernels.def"
#undef GLECMA_KERNEL
  KERNEL_ID_COUNT
};
static Performed kernel_perform(Run * r, const GLECMA_KernelInfo * info, GLECMA_Handle * args, uint32_t argc,
    GLECMA_Handle * value, GLECMA_Result * result, GLECMA_KernelStatus * status);

/* One kernel run over values held in handles of the open scope: the kernel's answer in `*value`, how it ended in `p`.
 * An incremental kernel is given `undefined` for its progress, which begins the operation; when its first increment is
 * not all of it, `*more` is set and the value is the progress, for a routine of the image to go on with. */
static Performed value_kernel(Run * r, uint32_t id, const GLECMA_Value * vals, uint32_t n, GLECMA_Handle * value,
    bool * more, GLECMA_Result * result) {
  GLECMA_Handle args[4] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  for (uint32_t i = 0; i < n; i++) {
    GLECMA_Result s = glecma_handle_new(r->agent, vals[i], &args[i], NULL);
    if (s != GLECMA_OK) {
      *result = s;
      return P_REFUSED;
    }
  }
  GLECMA_KernelStatus status;
  const Performed p = kernel_perform(r, glecma_kernel_info(id), args, n, value, result, &status);
  if (more != NULL) {
    *more = p == P_DONE && status == GLECMA_KSTATUS_MORE;
  }
  return p;
}

static GLECMA_Value held(const Run * r, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(r->agent, h, &v);
  return v;
}

/* A long String that is to be a property key, made one before the instruction that needs it does anything: the slot is
 * given the String's atom, which no program can tell from the String, and the conversion then reads no text. Answers
 * whether the instruction goes on; with false `p` and `result` are what it came to. A scope is open. */
static bool key_slot_ready(Run * r, uint32_t slot, Performed * p, GLECMA_Result * result) {
  const GLECMA_Value v = SLOT(r, slot);
  if (!glecma_value_is_unkeyed_text(v)) {
    return true;
  }
  GLECMA_Handle atom = GLECMA_NO_HANDLE;
  *p = value_kernel(r, KERNEL_ID_string_to_key, &v, 1, &atom, NULL, result);
  if (*p == P_DONE) {
    SLOT(r, slot) = held(r, atom);
  }
  return *p == P_DONE;
}

/* ToNumber of two primitives, a long String's by its polled kernel. The words are read before the first conversion can
 * poll, which may move what they name, so both are held in handles of the open scope. A symbol or a BigInt throws. */
static Performed primitives_to_numbers(Run * r, const GLECMA_Value * vals, uint32_t n, double * out, GLECMA_Result * result) {
  GLECMA_Handle h[2] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  bool any_long = false;
  for (uint32_t i = 0; i < n; i++) {
    out[i] = 0.0;
    const GLECMA_ConvStatus st = glecma_fast_to_number(vals[i], &out[i]);
    if (st == GLECMA_CONV_TYPE_ERROR) {
      return throw_row(r, GLECMA_ERROR_CODE_SYMBOL_TO_NUMBER, NULL, result);
    }
    any_long = any_long || st == GLECMA_CONV_DECLINED;
  }
  for (uint32_t i = 0; any_long && i < n; i++) {
    *result = glecma_handle_new(r->agent, vals[i], &h[i], NULL);
    if (*result != GLECMA_OK) {
      return P_REFUSED;
    }
  }
  for (uint32_t i = 0; any_long && i < n; i++) {
    if (glecma_value_is_long_text(held(r, h[i]))) {
      GLECMA_Handle number = GLECMA_NO_HANDLE;
      GLECMA_KernelStatus status;
      const Performed p = kernel_perform(r, glecma_kernel_info(KERNEL_ID_string_to_number), &h[i], 1, &number, result, &status);
      if (p != P_DONE) {
        return p;
      }
      out[i] = glecma_number_value(held(r, number));
    }
  }
  return P_DONE;
}

/* The end of an instruction that ran in a handle scope: what `p` came to, written or concluded, and the
 * scope closed. `dst` is the slot the value lands in (UINT32_MAX for none). */
static Flow finish_op(Run * r, const GLECMA_Instruction * in, uint32_t pc, Performed p, GLECMA_Handle value,
    GLECMA_Result result, uint32_t dst, uint64_t refusals_before) {
  GLECMA_Agent * agent = r->agent;
  r->S = grcore_stack_slots(r->stack, r->frame);
  Flow f;
  if (p == P_DONE) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, value, &v);
    if (dst != UINT32_MAX) {
      SLOT(r, dst) = v;
    }
    save_next(r, pc + in->length);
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

static Performed intrinsic_delegate_routine(Run * r, uint32_t pc, uint32_t routine, const GLECMA_Handle * argv,
    uint32_t argc, GLECMA_Handle * value, GLECMA_Result * result);

/* An instruction whose operand needs script (an object to convert, a protocol to follow): its general path is a
 * routine of the image, given the operands and what the instruction adds, and the instruction finishes with the
 * routine's value in `dst` (UINT32_MAX for none). No scope is open when it is called. */
static Flow operator_delegate(Run * r, const GLECMA_Instruction * in, uint32_t pc, uint32_t routine,
    const GLECMA_Value * argv, uint32_t argc, uint32_t dst, uint64_t refusals_before) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle h[6] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE,
      GLECMA_NO_HANDLE};
  for (uint32_t i = 0; s == GLECMA_OK && i < argc; i++) {
    s = glecma_handle_new(agent, argv[i], &h[i], NULL);
  }
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_REFUSED;
  if (s == GLECMA_OK) {
    p = intrinsic_delegate_routine(r, pc, routine, h, argc, &value, &result);
  } else {
    result = s;
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
}

static GLECMA_Result realm_intrinsic(Run * r, GLECMA_Intrinsic which, GLECMA_Handle * out);

/* RegExpLiteral (clause 13.2.7.3): a new object each time, from the program the site made before when the record still has it.
 * The pattern and flags are the record's strings, so the same site gives the same words and the program is reused. The kernels
 * are the ones the RegExp constructor runs; no script runs, and a refusal runs the instruction again from its start. */
static Flow regexp_literal_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  const uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  const uint32_t site = (uint32_t)in->operands[3];
  GLECMA_Handle record = GLECMA_NO_HANDLE, pattern = GLECMA_NO_HANDLE, flags = GLECMA_NO_HANDLE, cached = GLECMA_NO_HANDLE,
                program = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE, legacy = GLECMA_NO_HANDLE, value = GLECMA_NO_HANDLE,
                ignored = GLECMA_NO_HANDLE;
  const bool recorded = !glecma_value_is_undefined((GLECMA_Value)r->S[GLECMA_FRAME_UNIT_RECORD]);
  s = glecma_handle_new(agent, r->S[GLECMA_FRAME_UNIT_RECORD], &record, NULL);
  GLECMA_Handle * const strings[2] = {&pattern, &flags};
  for (uint32_t i = 0; s == GLECMA_OK && i < 2; i++) {
    const uint32_t k = (uint32_t)in->operands[1u + i];
    s = recorded ? glecma_unit_record_string(agent, record, k, strings[i], NULL)
                 : glecma_string_from_utf16(agent, r->unit->constants[k].u.string.units, r->unit->constants[k].u.string.length,
                       strings[i], NULL);
  }
  if (s == GLECMA_OK) {
    r->S = grcore_stack_slots(r->stack, r->frame);
    s = glecma_handle_new(agent,
        glecma_unit_record_program(agent, (GLECMA_Value)r->S[GLECMA_FRAME_UNIT_RECORD], site), &cached, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, GLECMA_TRUE, &legacy, NULL);
  }
  GLECMA_Result result = s;
  Performed p = s == GLECMA_OK ? P_DONE : P_REFUSED;
  GLECMA_KernelStatus status = GLECMA_KSTATUS_DONE;
  if (p == P_DONE) {
    GLECMA_Handle args[3] = {pattern, flags, cached};
    p = kernel_perform(r, glecma_kernel_info(KERNEL_ID_regexp_compile), args, 3, &program, &result, &status);
  }
  if (p == P_DONE && recorded && held(r, program) != held(r, cached)) {
    GLECMA_Handle args[3] = {record, GLECMA_NO_HANDLE, program};
    result = glecma_handle_new(agent, glecma_number_from_int32((int32_t)site), &args[1], NULL);
    p = result == GLECMA_OK
        ? kernel_perform(r, glecma_kernel_info(KERNEL_ID_regexp_literal_keep), args, 3, &ignored, &result, &status) : P_REFUSED;
  }
  if (p == P_DONE) {
    result = realm_intrinsic(r, GLECMA_INTRINSIC_REG_EXP_PROTOTYPE, &proto);
    p = result == GLECMA_OK ? P_DONE : P_REFUSED;
  }
  if (p == P_DONE) {
    GLECMA_Handle args[2] = {proto, legacy};
    p = kernel_perform(r, glecma_kernel_info(KERNEL_ID_regexp_alloc), args, 2, &value, &result, &status);
  }
  if (p == P_DONE) {
    GLECMA_Handle args[4] = {value, pattern, flags, program};
    p = kernel_perform(r, glecma_kernel_info(KERNEL_ID_regexp_install), args, 4, &ignored, &result, &status);
  }
  r->S = grcore_stack_slots(r->stack, r->frame);
  return finish_op(r, in, pc, p, value, result, (uint32_t)in->operands[0], refusals_before);
}

/* The index the routines of the image give an operator: its place among the operators of its family. */
static uint32_t binary_index(uint32_t opcode) {
  switch (opcode) {
  case GLECMA_OP_Add: case GLECMA_OP_AddImm: return 0;
  case GLECMA_OP_Sub: case GLECMA_OP_SubImm: return 1;
  case GLECMA_OP_Mul: case GLECMA_OP_MulImm: return 2;
  case GLECMA_OP_Div: return 3;
  case GLECMA_OP_Mod: return 4;
  case GLECMA_OP_Exp: return 5;
  case GLECMA_OP_ShiftLeft: case GLECMA_OP_ShiftLeftImm: return 6;
  case GLECMA_OP_ShiftRight: case GLECMA_OP_ShiftRightImm: return 7;
  case GLECMA_OP_ShiftRightUnsigned: return 8;
  case GLECMA_OP_BitAnd: case GLECMA_OP_BitAndImm: return 9;
  case GLECMA_OP_BitOr: case GLECMA_OP_BitOrImm: return 10;
  case GLECMA_OP_LessThan: case GLECMA_OP_LessThanImm: return 0;
  case GLECMA_OP_GreaterThan: return 1;
  case GLECMA_OP_LessEqual: return 2;
  case GLECMA_OP_GreaterEqual: return 3;
  case GLECMA_OP_Negate: return 0;
  case GLECMA_OP_BitNot: return 1;
  case GLECMA_OP_Increment: return 2;
  case GLECMA_OP_Decrement: return 3;
  case GLECMA_OP_ToNumber: return 4;
  case GLECMA_OP_ToNumeric: return 5;
  default: return 11; // BitXor
  }
}

static bool names_length(const GLECMA_UString * name) {
  static const uint16_t units[6] = {'l', 'e', 'n', 'g', 't', 'h'};
  return name->length == 6 && memcmp(name->units, units, sizeof(units)) == 0;
}

/* The `length` of a typed array (clause 23.2.3.21) when nothing a read of it looks at has changed: the object has no property
 * of its own, its prototype is the running realm's of its type, and the cell of those prototypes stands. False with nothing
 * done for anything else. A scope is open. */
static bool typed_length(Run * r, GLECMA_Value object, GLECMA_Handle * value, GLECMA_Result * result) {
  GLECMA_Agent * agent = r->agent;
  if (agent->slow_paths_only || !glecma_value_is_typed_array(agent, object) || glecma_object_own_key_count(object) != 0) {
    return false;
  }
  const GLECMA_ElementKind kind = glecma_typed_array_kind(agent, object);
  const GLECMA_Witness w = glecma_witness_of_view(agent, object, GLECMA_LENGTH_SEQ_CST);
  GLECMA_Handle held = GLECMA_NO_HANDLE, realm = GLECMA_NO_HANDLE, cell = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
  *result = glecma_handle_new(agent, object, &held, NULL);
  if (*result == GLECMA_OK) {
    *result = glecma_realm_current(agent, &realm, NULL);
  }
  if (*result == GLECMA_OK) {
    *result = glecma_realm_typedarray_prototype_cell(agent, realm, &cell, NULL);
  }
  if (*result == GLECMA_OK) {
    *result = glecma_realm_intrinsic(agent, realm, glecma_kind_prototype(kind), &proto, NULL, NULL);
  }
  if (*result != GLECMA_OK) {
    return true;
  }
  GLECMA_Value object_now, cell_now, proto_now;
  (void)glecma_handle_get(agent, held, &object_now);
  (void)glecma_handle_get(agent, cell, &cell_now);
  (void)glecma_handle_get(agent, proto, &proto_now);
  if (!glecma_cell_value_valid(agent, cell_now) || glecma_object_prototype_word(object_now) != proto_now) {
    return false;
  }
  // An array that is out of bounds has the length 0.
  *result = glecma_handle_new(agent, glecma_number((double)w.length), value, NULL);
  return true;
}

/* The calls and the property operations: instructions that can allocate, throw
 * and run script. They run in a handle scope, hold no word across a GC point
 * and write their result only once nothing can fail. */
static Performed settle_outcome(Run * r, uint32_t pc, GLECMA_Result s, GLECMA_Outcome * o, GLECMA_Handle * value,
    GLECMA_Result * result);

/* An operation's answer as a word, in the handle its outcome was prepared with: a handle of its own could be refused, and
 * the step would then run the operation, which may have written or asked a host, a second time. */
static GLECMA_Result outcome_word(GLECMA_Agent * agent, GLECMA_Outcome * o, GLECMA_Value word, GLECMA_Handle * out) {
  *out = o->value;
  return glecma_done_value(agent, o, word, NULL);
}

/* The atom of one of the unit's names, in a new handle. The frame's unit record keeps it from the first use
 * (glecma_unit_record_name), so that a name is interned once and not at every access. */
static GLECMA_Result name_atom(Run * r, uint32_t name, GLECMA_Handle * out) {
  GLECMA_Agent * agent = r->agent;
  if (!agent->slow_paths_only) {
    const GLECMA_Value kept =
        glecma_unit_record_name(agent, (GLECMA_Value)r->S[GLECMA_FRAME_UNIT_RECORD], r->unit, name);
    if (!glecma_value_is_undefined(kept)) {
      return glecma_handle_new(agent, kept, out, NULL);
    }
  }
  const GLECMA_UString * n = &r->unit->names[name];
  const GLECMA_Result s = glecma_atom_from_utf16(agent, n->units, n->length, out, NULL);
  // Interning can collect, which may have moved the frame's slots and the record.
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (s == GLECMA_OK && !agent->slow_paths_only) {
    glecma_unit_record_keep_name(agent, (GLECMA_Value)r->S[GLECMA_FRAME_UNIT_RECORD], r->unit, name,
        glecma_hv(agent, *out));
  }
  return s;
}

/* The prototype a property of the primitive `v` is looked up on (clause 6.2.5.5), or undefined. */
static GLECMA_Value primitive_prototype(const GLECMA_Agent * agent, GLECMA_Value v) {
  GLECMA_Intrinsic which;
  if (glecma_value_is_string(v)) {
    which = GLECMA_INTRINSIC_STRING_PROTOTYPE;
  } else if (glecma_value_is_number(v)) {
    which = GLECMA_INTRINSIC_NUMBER_PROTOTYPE;
  } else if (glecma_value_is_boolean(v)) {
    which = GLECMA_INTRINSIC_BOOLEAN_PROTOTYPE;
  } else if (glecma_value_is_symbol(v)) {
    which = GLECMA_INTRINSIC_SYMBOL_PROTOTYPE;
  } else if (glecma_value_is_bigint(v)) {
    which = GLECMA_INTRINSIC_BIG_INT_PROTOTYPE;
  } else {
    return GLECMA_UNDEFINED; // undefined and null throw: the general path's
  }
  return glecma_realm_intrinsic_word(agent, glecma_realm_current_word(agent), which);
}

/* [[Get]] of a property of the primitive `base` (clause 6.2.5.5) into `o`, with no wrapper object: what ToObject makes
 * has no property of its own but a String's indices and `length` (clause 10.4.3), so those are answered from the string
 * and everything else is asked of the prototype with the primitive as the receiver. */
static GLECMA_Result primitive_get(GLECMA_Agent * agent, GLECMA_Handle base, GLECMA_Handle key, GLECMA_Outcome * o) {
  GLECMA_Value v = GLECMA_UNDEFINED, k = GLECMA_UNDEFINED;
  GLECMA_Result s = glecma_handle_get(agent, base, &v);
  if (s == GLECMA_OK) {
    s = glecma_handle_get(agent, key, &k);
  }
  if (s != GLECMA_OK) {
    return s;
  }
  if (glecma_value_is_string(v)) {
    const uint32_t length = glecma_string_value_length(v);
    if (glecma_key_is_index(k) && glecma_key_index(k) < (uint64_t)length) {
      const uint32_t i = (uint32_t)glecma_key_index(k);
      GLECMA_Handle unit = GLECMA_NO_HANDLE;
      s = glecma_string_substring(agent, base, i, i + 1u, &unit, NULL);
      GLECMA_Value made = GLECMA_UNDEFINED;
      if (s == GLECMA_OK) {
        s = glecma_handle_get(agent, unit, &made);
      }
      return s == GLECMA_OK ? glecma_done_value(agent, o, made, NULL) : s;
    }
    if (k == glecma_atom_peek_latin1(agent, (const uint8_t *)"length", 6)) {
      return glecma_done_value(agent, o, glecma_number((double)length), NULL);
    }
  }
  const GLECMA_Value prototype = primitive_prototype(agent, v);
  GLECMA_Handle held = GLECMA_NO_HANDLE;
  s = glecma_handle_new(agent, prototype, &held, NULL);
  return s == GLECMA_OK ? glecma_obj_get(agent, held, key, base, o, NULL) : s;
}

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
    GLECMA_Handle object_proto = GLECMA_NO_HANDLE;
    GLECMA_Handle realm;
    // A refusal is the step's, never an object with no prototype.
    s = glecma_realm_current(agent, &realm, NULL);
    if (s == GLECMA_OK && realm != GLECMA_NO_HANDLE) {
      bool populated = false;
      s = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &object_proto, &populated, NULL);
      if (!populated) {
        object_proto = GLECMA_NO_HANDLE;
      }
    }
    if (s == GLECMA_ERR_LIMIT || s == GLECMA_ERR_OOM) {
      result = s;
      p = P_REFUSED;
      break;
    }
    s = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, object_proto, &obj, NULL);
    if (s == GLECMA_OK) {
      GLECMA_Value v = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, obj, &v);
      r->S = grcore_stack_slots(r->stack, r->frame);
      SLOT(r, in->operands[0]) = v;
      save_next(r, pc + in->length);
      r->fuel += in->info->cost;
      r->instr++;
      (void)glecma_scope_close(agent);
      return F_NEXT;
    }
    result = s;
    p = P_REFUSED;
    break;
  }
  case GLECMA_OP_NewArray: {
    // ArrayCreate (clause 10.4.2.2) with %Array.prototype% of the current realm; the capacity operand is a hint.
    GLECMA_Handle arr, array_proto = GLECMA_NO_HANDLE, realm;
    // A refusal is the step's, never an object with no prototype.
    s = glecma_realm_current(agent, &realm, NULL);
    if (s == GLECMA_OK && realm != GLECMA_NO_HANDLE) {
      bool populated = false;
      s = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &array_proto, &populated, NULL);
      if (!populated) {
        array_proto = GLECMA_NO_HANDLE;
      }
    }
    if (s == GLECMA_ERR_LIMIT || s == GLECMA_ERR_OOM) {
      result = s;
      p = P_REFUSED;
      break;
    }
    s = glecma_array_create(agent, 0, array_proto, &arr, NULL);
    if (s == GLECMA_OK) {
      GLECMA_Value v = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, arr, &v);
      r->S = grcore_stack_slots(r->stack, r->frame);
      SLOT(r, in->operands[0]) = v;
      save_next(r, pc + in->length);
      r->fuel += in->info->cost;
      r->instr++;
      (void)glecma_scope_close(agent);
      return F_NEXT;
    }
    result = s;
    p = P_REFUSED;
    break;
  }
  case GLECMA_OP_ArrayPush:
  case GLECMA_OP_ArrayHole: {
    bool hole = in->opcode == GLECMA_OP_ArrayHole;
    s = glecma_handle_new(agent, SLOT(r, in->operands[0]), &h1, NULL);
    if (s == GLECMA_OK && !hole) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[1]), &h2, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_array_append(agent, h1, h2, hole, &o, NULL);
    }
    r->S = grcore_stack_slots(r->stack, r->frame);
    dst = UINT32_MAX;
    p = settle_outcome(r, pc, s, &o, &value, &result);
    break;
  }
  case GLECMA_OP_GetNamed:
  case GLECMA_OP_SetNamed: {
    bool get = in->opcode == GLECMA_OP_GetNamed;
    uint32_t base = (uint32_t)in->operands[get ? 1 : 0];
    uint32_t name = (uint32_t)in->operands[get ? 2 : 1];
    GLECMA_Value bv = SLOT(r, base);
    GLECMA_Handle primitive = GLECMA_NO_HANDLE; // the receiver of a read of a primitive's property
    if (get && names_length(&r->unit->names[name])) {
      // The `length` of a string primitive (clause 22.1.4.1) needs no wrapper object: the units are counted. That of a typed
      // array needs no call of its getter while the getter is the realm's own.
      const bool string = glecma_value_is_string(bv);
      if (string) {
        s = glecma_handle_new(agent, glecma_number((double)glecma_string_value_length(bv)), &value, NULL);
      }
      if (string || typed_length(r, bv, &value, &s)) {
        if (s == GLECMA_OK) {
          dst = (uint32_t)in->operands[0];
          p = P_DONE;
        } else {
          result = s;
          p = P_REFUSED;
        }
        break;
      }
      s = GLECMA_OK;
    }
    if (!glecma_value_is_object(bv)) {
      if (glecma_value_is_undefined(bv) || glecma_value_is_null(bv)) {
        p = throw_row(r, GLECMA_ERROR_CODE_NULL_TO_OBJECT, NULL, &result);
        dst = UINT32_MAX;
        break;
      }
    }
    s = glecma_handle_new(agent, bv, &h1, NULL);
    if (s == GLECMA_OK && !glecma_value_is_object(bv)) {
      primitive = h1;
      // A read needs no wrapper (primitive_get); a write sets on one, with the primitive as the receiver.
      s = get ? GLECMA_OK : glecma_to_object_value(agent, primitive, &h1, NULL);
    }
    if (s == GLECMA_OK) {
      s = name_atom(r, name, &key);
    }
    if (s == GLECMA_OK && !get) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[2]), &h2, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      // A write through a primitive (PutValue, clause 6.2.5.6) sets on its wrapper with the primitive as the receiver.
      s = primitive == GLECMA_NO_HANDLE
          ? (get ? glecma_op_get(agent, h1, key, &o, NULL)
                 : glecma_op_set(agent, h1, key, h2, (r->unit->flags & GLECMA_UNIT_STRICT) != 0, &o, NULL))
          : (get ? primitive_get(agent, primitive, key, &o)
                 : glecma_obj_set(agent, h1, key, h2, primitive, &o, NULL));
    }
    r->S = grcore_stack_slots(r->stack, r->frame);
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
      break;
    }
    dst = get ? (uint32_t)in->operands[0] : UINT32_MAX;
    if (!get && primitive != GLECMA_NO_HANDLE && o.completion == GLECMA_DONE && !o.boolean &&
        (r->unit->flags & GLECMA_UNIT_STRICT) != 0) {
      p = throw_row(r, GLECMA_ERROR_CODE_CANNOT_ASSIGN_READ_ONLY, NULL, &result);
    } else if (o.completion == GLECMA_THREW) {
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
  case GLECMA_OP_Construct:
  case GLECMA_OP_CallSpread:
  case GLECMA_OP_ConstructSpread:
  case GLECMA_OP_SuperCall:
  case GLECMA_OP_SuperCallSpread:
  case GLECMA_OP_TailCall:
  case GLECMA_OP_TailCallWithThis:
  case GLECMA_OP_TailCallSpread:
  case GLECMA_OP_IntrinsicConstruct:
  case GLECMA_OP_IntrinsicConstructWithPrototype: {
    // A tail call is the call without a destination, so its operands are one place earlier; what it answers is this
    // frame's result (finish_at), when its frame is not dropped first.
    // A spread call carries its arguments in an array the call collected (the kernel args_from_array reads it); the
    // others carry them in a range of slots. super(...) (clause 13.3.7.1) is a construct of the constructor's
    // [[Prototype]] with the frame's new target, whose arguments are the operands one place earlier (it has no callee).
    const bool super_call = in->opcode == GLECMA_OP_SuperCall || in->opcode == GLECMA_OP_SuperCallSpread;
    // The routines' construct (clause 7.3.14) has its arguments in an array and names its new target.
    const bool intrinsic = in->opcode == GLECMA_OP_IntrinsicConstruct ||
        in->opcode == GLECMA_OP_IntrinsicConstructWithPrototype;
    bool spread = in->opcode == GLECMA_OP_CallSpread || in->opcode == GLECMA_OP_ConstructSpread ||
        in->opcode == GLECMA_OP_SuperCallSpread || in->opcode == GLECMA_OP_TailCallSpread || intrinsic;
    const bool tail = in->opcode == GLECMA_OP_TailCall || in->opcode == GLECMA_OP_TailCallWithThis ||
        in->opcode == GLECMA_OP_TailCallSpread;
    const uint32_t shift = tail ? 1u : 0u;
    bool constructs = in->opcode == GLECMA_OP_Construct || in->opcode == GLECMA_OP_ConstructSpread || super_call ||
        intrinsic;
    uint32_t first = spread ? 0u : (uint32_t)in->operands[super_call ? 1u : 2u - shift];
    uint32_t count = spread ? 0u : (uint32_t)in->operands[super_call ? 2u : 3u - shift];
    bool with_this = in->opcode == GLECMA_OP_CallWithThis || in->opcode == GLECMA_OP_TailCallWithThis;
    if (with_this && count == 0) {
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    uint32_t argc = with_this ? count - 1 : count;
    GLECMA_Handle new_target = GLECMA_NO_HANDLE;
    if (super_call) {
      // GetSuperConstructor (clause 13.3.7.2): the [[Prototype]] of the active function, which an arrow function takes
      // from the function around it. It is no constructor, or null, a TypeError once the arguments are evaluated.
      GLECMA_Value fv = r->S[GLECMA_FRAME_FUNCTION], home = GLECMA_UNDEFINED, outer = GLECMA_UNDEFINED;
      if (glecma_script_function_home(agent, fv, &home, &outer) == GLECMA_OK && glecma_value_is_object(outer)) {
        fv = outer;
      }
      GLECMA_Handle active;
      s = glecma_handle_new(agent, fv, &active, NULL);
      if (s == GLECMA_OK) {
        s = glecma_object_get_prototype(agent, active, &h1, NULL);
      }
      if (s == GLECMA_OK) {
        s = glecma_handle_new(agent, r->S[GLECMA_FRAME_NEW_TARGET], &new_target, NULL);
      }
    } else {
      s = glecma_handle_new(agent, SLOT(r, in->operands[1u - shift]), &h1, NULL);
      if (s == GLECMA_OK && intrinsic) {
        s = glecma_handle_new(agent, SLOT(r, in->operands[3]), &new_target, NULL);
      }
    }
    if (s == GLECMA_OK) {
      GLECMA_Value tv = with_this ? SLOT(r, first)
          : in->opcode == GLECMA_OP_CallSpread || in->opcode == GLECMA_OP_TailCallSpread
          ? SLOT(r, in->operands[2u - shift])
          : GLECMA_UNDEFINED;
      s = glecma_handle_new(agent, tv, &h2, NULL);
    }
    if (s == GLECMA_OK && spread) {
      GLECMA_Handle source = GLECMA_NO_HANDLE;
      s = glecma_handle_new(agent, SLOT(r, in->opcode == GLECMA_OP_CallSpread ? in->operands[3]
                                          : super_call                            ? in->operands[1]
                                                                                  : in->operands[2]),
          &source, NULL);
      if (s == GLECMA_OK) {
        GLECMA_KernelStatus status;
        GLECMA_Result refused = GLECMA_OK;
        p = kernel_perform(r, glecma_kernel_info(KERNEL_ID_args_from_array), &source, 1, &args, &refused, &status);
        if (p != P_DONE) {
          result = refused;
          break;
        }
      }
    } else if (s == GLECMA_OK) {
      s = glecma_slots_new(agent, argc, &args, NULL);
    }
    if (s == GLECMA_OK && !spread) {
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
    if (constructs) {
      // [[Construct]] of an ordinary script function (clause 10.2.2): the new object takes its prototype from
      // the function's `prototype` property; the call runs with it as `this` and the function as new.target.
      if (new_target == GLECMA_NO_HANDLE) {
        new_target = h1;
      }
      GLECMA_Value cv = GLECMA_UNDEFINED;
      GLECMA_Handle callee_record, callee_eval;
      GLECMA_UnitRecordView view;
      GLECMA_Handle ignored_eval;
      uint32_t ignored_ordinal;
      (void)glecma_handle_get(agent, h1, &cv);
      s = glecma_value_is_object(cv) ? glecma_script_function_info(agent, h1, &ignored_eval, &ignored_ordinal, NULL)
                                     : GLECMA_ERR_INVALID;
      if (s == GLECMA_ERR_LIMIT || s == GLECMA_ERR_OOM) {
        result = s;
        p = P_REFUSED;
        goto constructed;
      }
      bool script = s == GLECMA_OK;
      s = GLECMA_OK;
      (void)glecma_handle_get(agent, h1, &cv);
      if (!glecma_value_is_object(cv) || (!script && !glecma_is_callable(agent, cv))) {
        p = throw_expr(r, GLECMA_ERROR_CODE_NOT_CONSTRUCTOR, &result);
        goto constructed;
      }
      if (!script) {
        // A built-in constructor, a bound function, a proxy or a host's object: its [[Construct]], or it is no
        // constructor.
        if (!glecma_is_constructor(agent, cv)) {
          p = throw_expr(r, GLECMA_ERROR_CODE_NOT_CONSTRUCTOR, &result);
          goto constructed;
        }
        GLECMA_Outcome co = GLECMA_OUTCOME_INIT;
        bool entered = false;
        s = glecma_outcome_prepare(agent, &co, NULL);
        if (s == GLECMA_OK) {
          GLECMA_Handle previous = GLECMA_NO_HANDLE;
          (void)glecma_handle_get(agent, h1, &cv);
          s = enter_native_realm(agent, cv, &previous);
          if (s == GLECMA_OK) {
            entered = true;
            s = glecma_obj_construct(agent, h1, args, new_target, &co, NULL);
          }
          leave_native_realm(agent, previous);
        }
        r->S = grcore_stack_slots(r->stack, r->frame);
        if (s != GLECMA_OK) {
          // A host's [[Construct]] is asked once, as its [[Call]] is: the step is not run again to ask it a second time.
          (void)glecma_handle_get(agent, h1, &cv);
          result = s;
          p = entered && (s == GLECMA_ERR_LIMIT || s == GLECMA_ERR_OOM) && glecma_value_is_host_object(agent, cv)
              ? P_NATIVE_REFUSED : P_REFUSED;
          goto constructed;
        }
        if (co.completion == GLECMA_THREW) {
          p = P_THREW;
        } else if (co.completion == GLECMA_DONE) {
          dst = (uint32_t)in->operands[0];
          value = co.value;
          p = P_DONE;
        } else {
          save_op(r, pc, 0);
          dst = (uint32_t)in->operands[0];
          p = perform_call(r, co.value, co.receiver, co.arguments, co.routine, 0, &value, &result);
        }
        goto constructed;
      }
      if (!call_unit(r, h1, &callee_eval, &callee_record, &view.unit, &p, &result)) {
        goto constructed; // its first call: a cap, a refusal or the end of a run
      }
      if (view.unit->kind == GLECMA_FNKIND_DERIVED_CONSTRUCTOR) {
        // A derived constructor makes no object: `super()` binds the object its parent made (clause 10.2.2 step 6).
        GLECMA_Handle none;
        s = glecma_handle_new(agent, GLECMA_UNDEFINED, &none, NULL);
        if (s != GLECMA_OK) {
          result = s;
          p = P_REFUSED;
          goto constructed;
        }
        h2 = none;
        r->construct_target = new_target;
        save_op(r, pc, 0);
        dst = (uint32_t)in->operands[0];
        p = perform_call(r, h1, h2, args, GLECMA_ROUTINE_NONE, 0, &value, &result);
        goto constructed;
      }
      if (view.unit->kind != GLECMA_FNKIND_FUNCTION && view.unit->kind != GLECMA_FNKIND_CONSTRUCTOR) {
        if (view.unit->kind == GLECMA_FNKIND_ARROW || view.unit->kind == GLECMA_FNKIND_ASYNC_ARROW ||
            view.unit->kind == GLECMA_FNKIND_METHOD || view.unit->kind == GLECMA_FNKIND_GETTER ||
            view.unit->kind == GLECMA_FNKIND_SETTER || view.unit->kind == GLECMA_FNKIND_GENERATOR ||
            view.unit->kind == GLECMA_FNKIND_ASYNC_FUNCTION || view.unit->kind == GLECMA_FNKIND_ASYNC_GENERATOR) {
          p = throw_expr(r, GLECMA_ERROR_CODE_NOT_CONSTRUCTOR, &result);
          goto constructed;
        }
        return broken_step(r); // a class is constructed by the branch above
      }
      GLECMA_Handle proto = GLECMA_NO_HANDLE, key, made;
      GLECMA_Outcome go = GLECMA_OUTCOME_INIT;
      if (in->opcode == GLECMA_OP_IntrinsicConstructWithPrototype) {
        // The routine that called read newTarget's `prototype`, or the intrinsic of its realm in place of one.
        s = glecma_handle_new(agent, SLOT(r, in->operands[4]), &proto, NULL);
      } else {
        s = glecma_key_from_latin1(agent, (const uint8_t *)"prototype", 9, &key, NULL);
        if (s == GLECMA_OK) {
          s = glecma_outcome_prepare(agent, &go, NULL);
        }
        if (s == GLECMA_OK) {
          s = glecma_op_get(agent, new_target, key, &go, NULL);
        }
        if (s == GLECMA_OK && go.completion != GLECMA_DONE) {
          // Reading it runs script (a proxy's trap, or an accessor on a bound function): a routine reads it once and
          // constructs with what it gave.
          GLECMA_Handle list;
          s = glecma_slots_new(agent, 3, &list, NULL);
          const GLECMA_Handle held[3] = {h1, args, new_target};
          for (uint32_t i = 0; s == GLECMA_OK && i < 3; i++) {
            GLECMA_Value v = GLECMA_UNDEFINED;
            (void)glecma_handle_get(agent, held[i], &v);
            s = glecma_slots_set(agent, list, i, v);
          }
          r->S = grcore_stack_slots(r->stack, r->frame);
          if (s != GLECMA_OK) {
            result = s;
            p = P_REFUSED;
            goto constructed;
          }
          save_op(r, pc, 0);
          dst = (uint32_t)in->operands[0];
          p = perform_call(r, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, list, GLECMA_ROUTINE_CONSTRUCT_FROM_TARGET, 0, &value,
              &result);
          goto constructed;
        }
        if (s == GLECMA_OK) {
          proto = go.value;
        }
      }
      GLECMA_Value pv = GLECMA_UNDEFINED;
      if (s == GLECMA_OK) {
        (void)glecma_handle_get(agent, proto, &pv);
        if (!glecma_value_is_object(pv)) {
          // GetPrototypeFromConstructor (clause 10.1.14 steps 3 and 4): the intrinsic of the new target's realm.
          GLECMA_Handle realm;
          bool populated = false, revoked = false;
          proto = GLECMA_NO_HANDLE;
          GLECMA_Value nt = GLECMA_UNDEFINED;
          (void)glecma_handle_get(agent, new_target, &nt);
          const GLECMA_Value home = glecma_get_function_realm(agent, nt, &revoked);
          if (revoked) {
            p = throw_row(r, GLECMA_ERROR_CODE_PROXY_REVOKED, NULL, &result);
            goto constructed;
          }
          s = glecma_handle_new(agent, home, &realm, NULL);
          if (s == GLECMA_OK) {
            s = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &proto, &populated, NULL);
          }
          if (!populated) {
            proto = GLECMA_NO_HANDLE;
          }
        }
      }
      if (s == GLECMA_OK) {
        s = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, &made, NULL);
      }
      r->S = grcore_stack_slots(r->stack, r->frame);
      if (s != GLECMA_OK) {
        result = s;
        p = P_REFUSED;
        goto constructed;
      }
      h2 = made;
      r->construct_target = new_target;
    }
    save_op(r, pc, 0);
    dst = tail ? UINT32_MAX : (uint32_t)in->operands[0];
    r->tail_call = tail;
    p = perform_call(r, h1, h2, args, GLECMA_ROUTINE_NONE, 0, &value, &result);
constructed:
    break;
  }
  default:
    (void)glecma_scope_close(agent);
    return invariant_failed(r);
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
}

/* ---- Milestone 3 story 3: scopes, bindings, globals, closures, constructors and the operators ------------- */

/* The same inside an instruction that opened a scope: the scope is closed. */
static Flow broken_step(Run * r) {
  (void)glecma_scope_close(r->agent);
  return invariant_failed(r);
}

static inline void refresh(Run * r) {
  r->S = grcore_stack_slots(r->stack, r->frame);
}

/* The atom of a name of the unit. */
/* A name as text for an error message; code units beyond ASCII read as '?'. */
static void name_text(const Run * r, uint32_t name, char * out, size_t capacity) {
  const GLECMA_UString * n = &r->unit->names[name];
  size_t i = 0;
  for (; i < n->length && i + 1 < capacity; i++) {
    out[i] = n->units[i] < 0x80 ? (char)n->units[i] : '?';
  }
  out[i] = '\0';
}

/* An error thrown by the engine: THREW with a new error of the stable code `code` (its row gives the kind and the
 * message; `detail` fills the row's %s). */
static Performed throw_row(Run * r, uint32_t code, const char * detail, GLECMA_Result * result) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result s = glecma_outcome_prepare(r->agent, &o, NULL);
  if (s == GLECMA_OK) {
    s = glecma_throw_code(r->agent, &o, code, detail, NULL);
  }
  *result = s;
  return s == GLECMA_OK ? P_THREW : P_REFUSED;
}

/* A string operation that was refused: past the longest string is a RangeError a program can catch, anything else a refusal the
 * step is retried or ended for. */
static Performed text_refused(Run * r, GLECMA_Result s, const GLECMA_Failure * failure, GLECMA_Result * result) {
  if (s == GLECMA_ERR_LIMIT && failure->limit != NULL && strcmp(failure->limit, "string_units") == 0) {
    return throw_row(r, GLECMA_ERROR_CODE_STRING_LENGTH, NULL, result);
  }
  *result = s;
  return P_REFUSED;
}

/* The source text of the expression a call or construct at `pc` is of, as far as the position table says: the
 * identifier or member chain at the instruction's source offset ("a.b[0].c"), which names what was not callable.
 * False when the unit has no source, the table has no entry, or the expression is not a plain chain. */
static bool expression_text(const Run * r, uint32_t pc, char * out, size_t capacity) {
  const GLECMA_Position * position = glecma_unit_position(r->unit, pc);
  if (position == NULL || r->unit->script == NULL) {
    return false;
  }
  const GLECMA_Source * source = glecma_script_source(r->unit->script);
  GLECMA_SourceCursor cursor;
  if (source == NULL || position->source_offset > glecma_source_units(source)) {
    return false;
  }
  glecma_source_cursor_start(&cursor, source);
  if (glecma_source_cursor_seek(&cursor, source, (size_t)position->source_offset) != GLECMA_OK) {
    return false;
  }
  size_t length = 0, brackets = 0;
  uint32_t c;
  bool skipped_new = false;
  while (length + 1 < capacity && glecma_source_cursor_next(&cursor, &c, NULL)) {
    bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$';
    if (c == '[') {
      brackets++;
    } else if (c == ']') {
      if (brackets == 0) {
        break;
      }
      brackets--;
    } else if (c == ' ' && length == 3 && !skipped_new && memcmp(out, "new", 3) == 0) {
      skipped_new = true; // `new X(...)`: the constructor is what is named
      length = 0;
      continue;
    } else if (brackets == 0 && !word && c != '.') {
      break;
    } else if (brackets > 0 && (c > 126 || c < ' ')) {
      return false;
    }
    if (c > 126) {
      return false;
    }
    out[length++] = (char)c;
  }
  out[length] = '\0';
  return length > 0 && brackets == 0 && out[length - 1] != '.';
}

/* An error that names the expression that failed: the row's %s is the source text of the call at the current
 * instruction when the position table gives one, and "the value" when it does not. */
static Performed throw_expr(Run * r, uint32_t code, GLECMA_Result * result) {
  char text[96];
  return throw_row(r, code, expression_text(r, cur_pc(r), text, sizeof(text)) ? text : NULL, result);
}

/* What an operation's outcome comes to: a value, a throw, or a call to perform. The instruction waits at its
 * own step before a delegated call. */
static Performed settle_outcome(Run * r, uint32_t pc, GLECMA_Result s, GLECMA_Outcome * o, GLECMA_Handle * value,
    GLECMA_Result * result) {
  if (s != GLECMA_OK) {
    *result = s;
    return P_REFUSED;
  }
  if (o->completion == GLECMA_THREW) {
    return P_THREW;
  }
  if (o->completion == GLECMA_DONE) {
    *value = o->value;
    return P_DONE;
  }
  save_op(r, pc, 0);
  return perform_call(r, o->value, o->receiver, o->arguments, o->routine, 0, value, result);
}

/* The environment `depth` hops out from the frame's, as a handle. */
static GLECMA_Result env_at(Run * r, uint32_t depth, GLECMA_Handle * out) {
  GLECMA_Value ev = r->S[GLECMA_FRAME_ENVIRONMENT];
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_handle_new(r->agent, ev, &h, NULL);
  for (uint32_t i = 0; i < depth && s == GLECMA_OK; i++) {
    GLECMA_Handle next = GLECMA_NO_HANDLE;
    s = glecma_env_outer(r->agent, h, &next, NULL);
    h = next;
  }
  *out = h;
  return s;
}

/* The count of environments the unit has made live at `pc`: the unit scopes with environment bindings whose
 * range holds it. A catch handler's environment is the throwing instruction's, less the difference. */
static uint32_t env_depth_at(const GLECMA_Unit * u, uint32_t pc) {
  uint32_t depth = 0;
  for (uint32_t i = 0; i < u->scope_count; i++) {
    const GLECMA_UnitScope * s = &u->scopes[i];
    if (pc < s->start || pc >= s->end) {
      continue;
    }
    if (s->kind == GLECMA_SCOPE_WITH) {
      depth++;
      continue;
    }
    for (uint32_t j = 0; j < s->binding_count; j++) {
      if (s->bindings[j].home == GLECMA_HOME_ENVIRONMENT) {
        depth++;
        break;
      }
    }
  }
  return depth;
}

/* Pops environments off the frame's until it holds the environment the handler at `target` expects. */
static void restore_env(Run * r, uint32_t pc, uint32_t target) {
  uint32_t from = env_depth_at(r->unit, pc), to = env_depth_at(r->unit, target);
  if (from <= to) {
    return;
  }
  // Words, not handles: a refusal here would leave the handler in the environment of the block that threw.
  GLECMA_Value env = r->S[GLECMA_FRAME_ENVIRONMENT];
  for (uint32_t i = to; i < from; i++) {
    env = glecma_env_outer_word(r->agent, env);
  }
  r->S[GLECMA_FRAME_ENVIRONMENT] = env;
}

/* The current realm's intrinsic, as a handle. */
static GLECMA_Result realm_intrinsic(Run * r, GLECMA_Intrinsic which, GLECMA_Handle * out) {
  GLECMA_Handle realm;
  GLECMA_Result s = glecma_realm_current(r->agent, &realm, NULL);
  if (s != GLECMA_OK) {
    return s;
  }
  bool populated = false;
  s = glecma_realm_intrinsic(r->agent, realm, which, out, &populated, NULL);
  if (s == GLECMA_OK && !populated) {
    *out = GLECMA_NO_HANDLE;
  }
  return s;
}

static GLECMA_Result global_env(Run * r, GLECMA_Handle * out) {
  GLECMA_Handle realm;
  GLECMA_Result s = glecma_realm_current(r->agent, &realm, NULL);
  return s == GLECMA_OK ? glecma_realm_global_env(r->agent, realm, out, NULL) : s;
}

/* A data property written by the engine on its own object. */
static GLECMA_Result define_data(Run * r, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle value, bool writable,
    bool enumerable, bool configurable) {
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      writable, enumerable, configurable, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  bool ok = false;
  return glecma_object_define_own_property(r->agent, object, key, &d, &ok, NULL);
}

static GLECMA_Result define_named_data(Run * r, GLECMA_Handle object, const char * name, GLECMA_Handle value,
    bool writable, bool enumerable, bool configurable) {
  GLECMA_Handle key;
  GLECMA_Result s = glecma_key_from_latin1(r->agent, (const uint8_t *)name, strlen(name), &key, NULL);
  return s == GLECMA_OK ? define_data(r, object, key, value, writable, enumerable, configurable) : s;
}

/* ---- Scopes -------------------------------------------------------------------------------------- */

/* The binding of the environment's slot `index` in the scope's table. */
static const GLECMA_Binding * scope_slot_binding(const GLECMA_UnitScope * s, uint32_t index) {
  for (uint32_t j = 0; j < s->binding_count; j++) {
    if (s->bindings[j].home == GLECMA_HOME_ENVIRONMENT && s->bindings[j].index == index) {
      return &s->bindings[j];
    }
  }
  return NULL;
}

/* PushScope: a new declarative environment, outside the frame's, holding the scope's environment bindings in
 * their table order. A var-like binding starts as undefined; a lexical one is uninitialized. */
static Performed push_scope(Run * r, const GLECMA_UnitScope * s, GLECMA_Result * result) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Handle outer = GLECMA_NO_HANDLE, env = GLECMA_NO_HANDLE;
  GLECMA_Value ev = r->S[GLECMA_FRAME_ENVIRONMENT];
  GLECMA_Result t = GLECMA_OK;
  if (glecma_value_is_env(agent, ev, NULL)) {
    t = glecma_handle_new(agent, ev, &outer, NULL);
  }
  if (t == GLECMA_OK) {
    t = glecma_env_new_declarative(agent, outer, &env, NULL);
  }
  if (t == GLECMA_OK) {
    glecma_env_set_marks(agent, env, s->kind == GLECMA_SCOPE_FUNCTION ? GLECMA_ENV_MARK_VAR
        : s->kind == GLECMA_SCOPE_CATCH ? GLECMA_ENV_MARK_CATCH : 0u);
  }
  uint32_t count = 0;
  for (uint32_t j = 0; j < s->binding_count; j++) {
    count += s->bindings[j].home == GLECMA_HOME_ENVIRONMENT ? 1u : 0u;
  }
  for (uint32_t k = 0; k < count && t == GLECMA_OK; k++) {
    // A scope for each: the list may be longer than one scope holds handles.
    t = glecma_scope_open(agent, NULL);
    if (t != GLECMA_OK) {
      break;
    }
    do {
      const GLECMA_Binding * b = scope_slot_binding(s, k);
      if (b == NULL) {
        t = GLECMA_ERR_INTERNAL;
        break;
      }
      GLECMA_Handle name;
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      t = name_atom(r, b->name, &name);
      if (t == GLECMA_OK) {
        t = glecma_outcome_prepare(agent, &o, NULL);
      }
      if (t != GLECMA_OK) {
        break;
      }
      bool lexical = b->kind == GLECMA_BKIND_LET || b->kind == GLECMA_BKIND_CONST || b->kind == GLECMA_BKIND_CLASS;
      if (b->kind == GLECMA_BKIND_CONST) {
        t = glecma_env_create_immutable_binding(agent, env, name, true, &o, NULL);
      } else if (b->kind == GLECMA_BKIND_FUNCTION_NAME) {
        t = glecma_env_create_immutable_binding(agent, env, name, false, &o, NULL);
      } else {
        t = glecma_env_create_mutable_binding(agent, env, name, false, &o, NULL);
      }
      if (t == GLECMA_OK && lexical) {
        glecma_env_mark_lexical(agent, env, name);
      }
      if (t == GLECMA_OK && !lexical && b->kind != GLECMA_BKIND_FUNCTION_NAME) {
        GLECMA_Handle undef;
        GLECMA_Outcome io = GLECMA_OUTCOME_INIT;
        t = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, NULL);
        if (t == GLECMA_OK) {
          t = glecma_outcome_prepare(agent, &io, NULL);
        }
        if (t == GLECMA_OK) {
          t = glecma_env_initialize_binding(agent, env, name, undef, &io, NULL);
        }
      }
    } while (0);
    (void)glecma_scope_close(agent);
  }
  if (t != GLECMA_OK) {
    *result = t;
    return P_REFUSED;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, env, &v);
  refresh(r);
  r->S[GLECMA_FRAME_ENVIRONMENT] = v;
  return P_DONE;
}

/* CopyScope: a copy of the innermost environment (its bindings and their values, the same outer), for the
 * next iteration of a `for (let ...)` loop whose closures captured the last. */
static Performed copy_scope(Run * r, GLECMA_Result * result) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Handle cur, outer, env;
  GLECMA_Result t = glecma_handle_new(agent, r->S[GLECMA_FRAME_ENVIRONMENT], &cur, NULL);
  if (t == GLECMA_OK) {
    t = glecma_env_outer(agent, cur, &outer, NULL);
  }
  if (t == GLECMA_OK) {
    t = glecma_env_new_declarative(agent, outer, &env, NULL);
  }
  uint32_t count = t == GLECMA_OK ? glecma_env_binding_count(agent, cur) : 0;
  for (uint32_t k = 0; k < count && t == GLECMA_OK; k++) {
    // A scope for each: the list may be longer than one scope holds handles.
    t = glecma_scope_open(agent, NULL);
    if (t != GLECMA_OK) {
      break;
    }
    do {
      GLECMA_Handle name;
      bool initialized = false;
      uint32_t flags = 0;
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      t = glecma_env_slot_name(agent, cur, k, &name, NULL);
      if (t == GLECMA_OK) {
        t = glecma_outcome_prepare(agent, &o, NULL);
      }
      if (t != GLECMA_OK) {
        break;
      }
      (void)glecma_env_slot_info(agent, cur, k, &initialized, &flags);
      if ((flags & GLECMA_BINDING_MUTABLE) != 0) {
        t = glecma_env_create_mutable_binding(agent, env, name, false, &o, NULL);
      } else {
        t = glecma_env_create_immutable_binding(agent, env, name, (flags & GLECMA_BINDING_STRICT) != 0, &o, NULL);
      }
      if (t == GLECMA_OK && initialized) {
        GLECMA_Outcome go = GLECMA_OUTCOME_INIT, io = GLECMA_OUTCOME_INIT;
        t = glecma_outcome_prepare(agent, &go, NULL);
        if (t == GLECMA_OK) {
          t = glecma_outcome_prepare(agent, &io, NULL);
        }
        if (t == GLECMA_OK) {
          t = glecma_env_slot_get(agent, cur, k, &go, NULL);
        }
        if (t == GLECMA_OK) {
          t = glecma_env_initialize_binding(agent, env, name, go.value, &io, NULL);
        }
      }
    } while (0);
    (void)glecma_scope_close(agent);
  }
  if (t != GLECMA_OK) {
    *result = t;
    return P_REFUSED;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, env, &v);
  refresh(r);
  r->S[GLECMA_FRAME_ENVIRONMENT] = v;
  return P_DONE;
}

static Performed pop_scope(Run * r, GLECMA_Result * result) {
  GLECMA_Handle cur, outer;
  GLECMA_Result t = glecma_handle_new(r->agent, r->S[GLECMA_FRAME_ENVIRONMENT], &cur, NULL);
  if (t == GLECMA_OK) {
    t = glecma_env_outer(r->agent, cur, &outer, NULL);
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (t == GLECMA_OK) {
    t = glecma_handle_get(r->agent, outer, &v);
  }
  if (t != GLECMA_OK) {
    *result = t;
    return P_REFUSED;
  }
  refresh(r);
  r->S[GLECMA_FRAME_ENVIRONMENT] = glecma_value_is_env(r->agent, v, NULL) ? v : GLECMA_UNDEFINED;
  return P_DONE;
}

/* ---- Globals ------------------------------------------------------------------------------------- */

/* GlobalDeclarationInstantiation (clause 16.1.7) of the script scope `s`: every refusal is found before any
 * binding is made. */
/* One binding's check in one of the three passes of GlobalDeclarationInstantiation, in the caller's handle scope. */
static Performed check_global_declaration(Run * r, const GLECMA_Binding * b, int pass, GLECMA_Handle genv,
    GLECMA_Result * result, bool * declined) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Result t;
  char text[160], name[96];
  bool lexical = b->kind == GLECMA_BKIND_LET || b->kind == GLECMA_BKIND_CONST || b->kind == GLECMA_BKIND_CLASS;
  bool is_function = b->kind == GLECMA_BKIND_FUNCTION;
  GLECMA_Handle atom;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  t = name_atom(r, b->name, &atom);
  if (t == GLECMA_OK) {
    t = glecma_outcome_prepare(agent, &o, NULL);
  }
  if (t != GLECMA_OK) {
    *result = t;
    return P_REFUSED;
  }
  name_text(r, b->name, name, sizeof(name));
  bool has = false;
  if (pass == 0) {
    // Every name: a lexical declaration of the same name is a SyntaxError.
    t = glecma_env_has_lexical_declaration(agent, genv, atom, &has, NULL);
    if (t != GLECMA_OK) {
      *result = t;
      return P_REFUSED;
    }
    if (has) {
      return throw_row(r, GLECMA_ERROR_CODE_ALREADY_DECLARED_NAMED, name, result);
    }
    if (lexical) {
      t = glecma_env_has_restricted_global_property(agent, genv, atom, &o, NULL);
      if (t != GLECMA_OK) {
        *result = t;
        return P_REFUSED;
      }
      if (o.completion != GLECMA_DONE) {
        *declined = true;
        return P_REFUSED;
      }
      if (o.boolean) {
        return throw_row(r, GLECMA_ERROR_CODE_ALREADY_DECLARED_NAMED, name, result);
      }
    }
  } else if (pass == 2) {
    t = is_function ? glecma_env_can_declare_global_function(agent, genv, atom, &o, NULL)
                    : glecma_env_can_declare_global_var(agent, genv, atom, &o, NULL);
    if (t != GLECMA_OK) {
      *result = t;
      return P_REFUSED;
    }
    if (o.completion != GLECMA_DONE) {
      *declined = true;
      return P_REFUSED;
    }
    if (!o.boolean) {
      snprintf(text, sizeof(text), "%s '%s'", is_function ? "function" : "variable", name);
      return throw_row(r, GLECMA_ERROR_CODE_CANNOT_DECLARE_GLOBAL, text, result);
    }
  }
  return P_DONE;
}

/* Creates one binding, in the caller's handle scope. */
static Performed make_global_declaration(Run * r, const GLECMA_Binding * b, GLECMA_Handle genv, GLECMA_Result * result,
    bool * declined) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Result t;
  GLECMA_Handle atom;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  t = name_atom(r, b->name, &atom);
  if (t == GLECMA_OK) {
    t = glecma_outcome_prepare(agent, &o, NULL);
  }
  if (t == GLECMA_OK) {
    switch (b->kind) {
    case GLECMA_BKIND_LET:
    case GLECMA_BKIND_CLASS:
      t = glecma_env_create_mutable_binding(agent, genv, atom, false, &o, NULL);
      break;
    case GLECMA_BKIND_CONST:
      t = glecma_env_create_immutable_binding(agent, genv, atom, true, &o, NULL);
      break;
    case GLECMA_BKIND_FUNCTION: {
      GLECMA_Handle undef;
      t = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, NULL);
      if (t == GLECMA_OK) {
        t = glecma_env_create_global_function_binding(agent, genv, atom, undef, r->unit->kind == GLECMA_UNITKIND_EVAL,
            &o, NULL);
      }
      break;
    }
    case GLECMA_BKIND_VAR:
      t = glecma_env_create_global_var_binding(agent, genv, atom, r->unit->kind == GLECMA_UNITKIND_EVAL, &o, NULL);
      break;
    default:
      break;
    }
  }
  if (t != GLECMA_OK) {
    *result = t;
    return P_REFUSED;
  }
  if (o.completion != GLECMA_DONE) {
    *declined = true;
    return P_REFUSED;
  }
  return P_DONE;
}

static Performed declare_globals(Run * r, const GLECMA_UnitScope * s, uint32_t pc, GLECMA_Result * result,
    bool * declined) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Handle genv;
  GLECMA_Result t = global_env(r, &genv);
  if (t != GLECMA_OK) {
    *result = t;
    return P_REFUSED;
  }
  (void)pc;
  // Passes 0 to 2 only check. Pass 3 makes the functions and vars, which a step run again makes again to the same end;
  // then every lexical binding at once or none, for a step run again would take its own for another script's. A script
  // may declare any number of names, so each one's handles are released before the next.
  uint32_t lexicals = 0;
  for (int pass = 0; pass < 4; pass++) {
    for (uint32_t j = 0; j < s->binding_count; j++) {
      const GLECMA_Binding * b = &s->bindings[j];
      bool lexical = b->kind == GLECMA_BKIND_LET || b->kind == GLECMA_BKIND_CONST || b->kind == GLECMA_BKIND_CLASS;
      bool var_like = b->kind == GLECMA_BKIND_VAR || b->kind == GLECMA_BKIND_FUNCTION;
      lexicals += pass == 0 && lexical ? 1u : 0u;
      if (pass == 0 ? !(lexical || var_like) : pass == 1 ? !lexical : !var_like) {
        continue;
      }
      t = glecma_scope_open(agent, NULL);
      if (t != GLECMA_OK) {
        *result = t;
        return P_REFUSED;
      }
      Performed p = pass < 3 ? check_global_declaration(r, b, pass, genv, result, declined)
                             : make_global_declaration(r, b, genv, result, declined);
      (void)glecma_scope_close(agent);
      if (p != P_DONE) {
        return p;
      }
    }
  }
  if (lexicals != 0) {
    GLECMA_Handle atoms;
    t = glecma_slots_new(agent, lexicals * 2u, &atoms, NULL);
    for (uint32_t j = 0, n = 0; t == GLECMA_OK && j < s->binding_count; j++) {
      const GLECMA_Binding * b = &s->bindings[j];
      if (b->kind != GLECMA_BKIND_LET && b->kind != GLECMA_BKIND_CONST && b->kind != GLECMA_BKIND_CLASS) {
        continue;
      }
      t = glecma_scope_open(agent, NULL);
      if (t == GLECMA_OK) {
        GLECMA_Handle atom;
        GLECMA_Value word = GLECMA_UNDEFINED;
        t = name_atom(r, b->name, &atom);
        if (t == GLECMA_OK) {
          (void)glecma_handle_get(agent, atom, &word);
          (void)glecma_slots_set(agent, atoms, n++, word);
          (void)glecma_slots_set(agent, atoms, n++, glecma_value_from_bool(b->kind == GLECMA_BKIND_CONST));
        }
        (void)glecma_scope_close(agent);
      }
    }
    if (t == GLECMA_OK) {
      t = glecma_env_create_lexical_bindings(agent, genv, atoms, NULL);
    }
    if (t != GLECMA_OK) {
      *result = t;
      return P_REFUSED;
    }
  }
  return P_DONE;
}

/* ---- Direct eval (clauses 19.2.1.1 and 19.2.1.3) ----------------------------------------------- */

/* Whether the value is this realm's %eval%; anything but GLECMA_OK is a refusal, with nothing done. */
static GLECMA_Result is_realm_eval(Run * r, uint32_t slot, bool * out) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return s;
  }
  GLECMA_Handle realm, eval = GLECMA_NO_HANDLE;
  bool populated = false;
  GLECMA_Value v = GLECMA_UNDEFINED;
  s = glecma_realm_current(agent, &realm, NULL);
  if (s == GLECMA_OK) {
    s = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_EVAL, &eval, &populated, NULL);
  }
  if (s == GLECMA_OK && populated) {
    s = glecma_handle_get(agent, eval, &v);
  }
  (void)glecma_scope_close(agent);
  refresh(r);
  *out = s == GLECMA_OK && populated && SLOT(r, slot) == v;
  return s;
}

/* The VariableEnvironment of the code running over `env` (no handle: the global environment): the first environment a
 * function made for its variables, else the global environment. */
static GLECMA_Result variable_environment(Run * r, GLECMA_Handle env, GLECMA_Handle * out, bool * out_global) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Result s = GLECMA_OK;
  GLECMA_Value v = GLECMA_UNDEFINED;
  *out_global = false;
  while (s == GLECMA_OK && env != GLECMA_NO_HANDLE) {
    s = glecma_handle_get(agent, env, &v);
    if (s != GLECMA_OK || !glecma_value_is_env(agent, v, NULL)) {
      break;
    }
    if ((glecma_env_marks(agent, v) & GLECMA_ENV_MARK_VAR) != 0) {
      *out = env;
      return GLECMA_OK;
    }
    GLECMA_Handle outer = GLECMA_NO_HANDLE;
    s = glecma_env_outer(agent, env, &outer, NULL);
    env = outer;
  }
  *out_global = true;
  return s == GLECMA_OK ? global_env(r, out) : s;
}

/* Whether a declarative record holds the name, with the binding's flags. */
static GLECMA_Result holds_binding(Run * r, GLECMA_Handle env, GLECMA_Handle name, bool * out_found,
    uint32_t * out_flags) {
  uint32_t slot = 0;
  *out_flags = 0;
  GLECMA_Result s = glecma_env_find_slot(r->agent, env, name, out_found, &slot, NULL);
  if (s == GLECMA_OK && *out_found) {
    (void)glecma_env_slot_info(r->agent, env, slot, NULL, out_flags);
  }
  return s;
}

/* Whether an environment between `env` and `var_env` (exclusive) binds the name: what a var of eval code may not be
 * hoisted past. Object environments hold no lexical declaration, and a Catch clause's is passed (Annex B.3.4). */
static GLECMA_Result bound_between(Run * r, GLECMA_Handle env, GLECMA_Handle var_env, GLECMA_Handle name,
    bool * out_bound) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Result s = GLECMA_OK;
  GLECMA_Value v = GLECMA_UNDEFINED, stop = GLECMA_UNDEFINED;
  *out_bound = false;
  (void)glecma_handle_get(agent, var_env, &stop);
  while (s == GLECMA_OK && env != GLECMA_NO_HANDLE && !*out_bound) {
    GLECMA_EnvKind kind = GLECMA_ENV_DECLARATIVE;
    s = glecma_handle_get(agent, env, &v);
    if (s != GLECMA_OK || v == stop || !glecma_value_is_env(agent, v, &kind)) {
      break;
    }
    if (kind != GLECMA_ENV_OBJECT && kind != GLECMA_ENV_GLOBAL && (glecma_env_marks(agent, v) & GLECMA_ENV_MARK_CATCH) == 0) {
      uint32_t flags = 0;
      s = holds_binding(r, env, name, out_bound, &flags);
    }
    GLECMA_Handle outer = GLECMA_NO_HANDLE;
    if (s == GLECMA_OK) {
      s = glecma_env_outer(agent, env, &outer, NULL);
    }
    env = outer;
  }
  return s;
}

/* A deletable binding of undefined in a declarative VariableEnvironment, unless it has the name already. */
static GLECMA_Result declare_eval_binding(Run * r, GLECMA_Handle var_env, GLECMA_Handle name) {
  GLECMA_Agent * agent = r->agent;
  bool found = false;
  uint32_t flags = 0;
  GLECMA_Handle undef;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result s = holds_binding(r, var_env, name, &found, &flags);
  if (s != GLECMA_OK || found) {
    return s;
  }
  s = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, NULL);
  if (s == GLECMA_OK) {
    // The sloppy set of a missing name makes the deletable binding with its value in one step (clause 9.1.1.1.5
    // step 1.b): a refusal between a create and an initialize would leave it uninitialized, and found by the rerun.
    s = glecma_env_set_mutable_binding(agent, var_env, name, undef, false, &o, NULL);
  }
  return s;
}

/* Whether the scope declares a function (or, with `var_too`, anything by var or function) of the name. */
static bool declares_name(const GLECMA_UnitScope * s, uint32_t name, bool var_too) {
  for (uint32_t i = 0; i < s->binding_count; i++) {
    if (s->bindings[i].name == name && (s->bindings[i].kind == GLECMA_BKIND_FUNCTION ||
            (var_too && s->bindings[i].kind == GLECMA_BKIND_VAR))) {
      return true;
    }
  }
  return false;
}

/* The passes of EvalDeclarationInstantiation over the scope's var-scoped names, in the clause's order: the first
 * three only check, the rest make bindings. */
enum { EVAL_GLOBAL_LEXICAL, EVAL_HOISTING, EVAL_CAN_DECLARE, EVAL_ANNEX_B, EVAL_FUNCTIONS, EVAL_VARS, EVAL_PASSES };

/* One binding in one pass, in the caller's handle scope. */
static Performed eval_declaration(Run * r, const GLECMA_UnitScope * sc, const GLECMA_Binding * b, int pass,
    GLECMA_Handle lex_outer, GLECMA_Handle var_env, bool global, GLECMA_Result * result, bool * declined) {
  GLECMA_Agent * agent = r->agent;
  const bool is_function = b->kind == GLECMA_BKIND_FUNCTION;
  const bool is_var = b->kind == GLECMA_BKIND_VAR;
  const bool annex = b->kind == GLECMA_BKIND_ANNEX_B;
  const bool wanted = pass == EVAL_ANNEX_B ? annex
      : pass == EVAL_FUNCTIONS ? is_function
      : pass == EVAL_VARS ? is_var && !declares_name(sc, b->name, false)
      : is_function || (is_var && !declares_name(sc, b->name, false));
  if (!wanted || (pass == EVAL_GLOBAL_LEXICAL && !global)) {
    return P_DONE;
  }
  char name[96], text[160];
  name_text(r, b->name, name, sizeof(name));
  GLECMA_Handle atom;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result t = name_atom(r, b->name, &atom);
  if (t == GLECMA_OK) {
    t = glecma_outcome_prepare(agent, &o, NULL);
  }
  bool found = false;
  uint32_t flags = 0;
  if (t == GLECMA_OK) {
    switch (pass) {
    case EVAL_GLOBAL_LEXICAL:
      t = glecma_env_has_lexical_declaration(agent, var_env, atom, &found, NULL);
      if (t == GLECMA_OK && found) {
        return throw_row(r, GLECMA_ERROR_CODE_ALREADY_DECLARED_NAMED, name, result);
      }
      break;
    case EVAL_HOISTING:
      t = bound_between(r, lex_outer, var_env, atom, &found);
      if (t == GLECMA_OK && !found && !global) {
        /* The VariableEnvironment holds the function's own lexical declarations too. */
        t = holds_binding(r, var_env, atom, &found, &flags);
        found = found && (flags & GLECMA_BINDING_LEXICAL) != 0;
      }
      if (t == GLECMA_OK && found) {
        return throw_row(r, GLECMA_ERROR_CODE_ALREADY_DECLARED_NAMED, name, result);
      }
      break;
    case EVAL_CAN_DECLARE:
      if (global) {
        t = is_function ? glecma_env_can_declare_global_function(agent, var_env, atom, &o, NULL)
                        : glecma_env_can_declare_global_var(agent, var_env, atom, &o, NULL);
        if (t == GLECMA_OK && o.completion != GLECMA_DONE) {
          *declined = true;
          return P_REFUSED;
        }
        if (t == GLECMA_OK && !o.boolean) {
          snprintf(text, sizeof(text), "%s '%s'", is_function ? "function" : "variable", name);
          return throw_row(r, GLECMA_ERROR_CODE_CANNOT_DECLARE_GLOBAL, text, result);
        }
      }
      break;
    case EVAL_ANNEX_B: {
      t = bound_between(r, lex_outer, var_env, atom, &found);
      bool definable = true;
      if (t == GLECMA_OK && !found && !global) {
        t = holds_binding(r, var_env, atom, &found, &flags);
        found = found && (flags & GLECMA_BINDING_LEXICAL) != 0;
      } else if (t == GLECMA_OK && !found) {
        bool lexical = false;
        t = glecma_env_has_lexical_declaration(agent, var_env, atom, &lexical, NULL);
        if (t == GLECMA_OK && !lexical) {
          t = glecma_env_can_declare_global_var(agent, var_env, atom, &o, NULL);
          if (t == GLECMA_OK && o.completion != GLECMA_DONE) {
            *declined = true;
            return P_REFUSED;
          }
        }
        definable = !lexical && o.boolean;
      }
      if (t != GLECMA_OK) {
        break;
      }
      const bool copies = !found && definable;
      if (copies && !declares_name(sc, b->name, true)) {
        if (global) {
          t = glecma_outcome_prepare(agent, &o, NULL);
          if (t == GLECMA_OK) {
            t = glecma_env_create_global_var_binding(agent, var_env, atom, true, &o, NULL);
          }
          if (t == GLECMA_OK && o.completion != GLECMA_DONE) {
            *declined = true;
            return P_REFUSED;
          }
        } else {
          t = declare_eval_binding(r, var_env, atom);
        }
      }
      refresh(r);
      SLOT(r, b->index) = glecma_value_from_bool(copies);
      break;
    }
    default:
      if (!global) {
        t = declare_eval_binding(r, var_env, atom);
        break;
      }
      if (is_function) {
        GLECMA_Handle undef;
        t = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, NULL);
        if (t == GLECMA_OK) {
          t = glecma_env_create_global_function_binding(agent, var_env, atom, undef, true, &o, NULL);
        }
      } else {
        t = glecma_env_create_global_var_binding(agent, var_env, atom, true, &o, NULL);
      }
      if (t == GLECMA_OK && o.completion != GLECMA_DONE) {
        *declined = true;
        return P_REFUSED;
      }
      break;
    }
  }
  if (t != GLECMA_OK) {
    *result = t;
    return P_REFUSED;
  }
  return P_DONE;
}

/* EvalDeclarationInstantiation of sloppy eval code, whose lexical environment the frame's is. */
static Performed declare_eval(Run * r, const GLECMA_UnitScope * sc, GLECMA_Result * result, bool * declined) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Handle lex, lex_outer = GLECMA_NO_HANDLE, var_env = GLECMA_NO_HANDLE;
  bool global = false;
  GLECMA_Result t = glecma_handle_new(agent, r->S[GLECMA_FRAME_ENVIRONMENT], &lex, NULL);
  if (t == GLECMA_OK) {
    t = glecma_env_outer(agent, lex, &lex_outer, NULL);
  }
  if (t == GLECMA_OK) {
    t = variable_environment(r, lex_outer, &var_env, &global);
  }
  if (t != GLECMA_OK) {
    *result = t;
    return P_REFUSED;
  }
  for (int pass = 0; pass < EVAL_PASSES; pass++) {
    for (uint32_t j = 0; j < sc->binding_count; j++) {
      t = glecma_scope_open(agent, NULL);
      if (t != GLECMA_OK) {
        *result = t;
        return P_REFUSED;
      }
      Performed p = eval_declaration(r, sc, &sc->bindings[j], pass, lex_outer, var_env, global, result, declined);
      (void)glecma_scope_close(agent);
      refresh(r);
      if (p != P_DONE) {
        return p;
      }
    }
  }
  return P_DONE;
}

/* BindThisValue for a super() in eval code: the constructor's binding of `this` is in an environment around. */
static Performed bind_this_by_name(Run * r, uint32_t slot, GLECMA_Result * result) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Handle env, atom, value;
  GLECMA_Result t = glecma_handle_new(agent, r->S[GLECMA_FRAME_ENVIRONMENT], &env, NULL);
  if (t == GLECMA_OK) {
    t = glecma_string_from_latin1(agent, (const uint8_t *)"this", 4, &atom, NULL);
  }
  if (t == GLECMA_OK) {
    refresh(r);
    t = glecma_handle_new(agent, SLOT(r, slot), &value, NULL);
  }
  while (t == GLECMA_OK && env != GLECMA_NO_HANDLE) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    GLECMA_EnvKind kind = GLECMA_ENV_DECLARATIVE;
    t = glecma_handle_get(agent, env, &v);
    if (t != GLECMA_OK || !glecma_value_is_env(agent, v, &kind)) {
      break;
    }
    if (kind != GLECMA_ENV_OBJECT && kind != GLECMA_ENV_GLOBAL) {
      bool found = false, initialized = false;
      uint32_t at = 0;
      t = glecma_env_find_slot(agent, env, atom, &found, &at, NULL);
      if (t == GLECMA_OK && found) {
        (void)glecma_env_slot_info(agent, env, at, &initialized, NULL);
        if (initialized) {
          return throw_row(r, GLECMA_ERROR_CODE_SUPER_CALLED_TWICE, NULL, result);
        }
        GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
        t = glecma_outcome_prepare(agent, &o, NULL);
        if (t == GLECMA_OK) {
          t = glecma_env_initialize_binding(agent, env, atom, value, &o, NULL);
        }
        if (t == GLECMA_OK) {
          return P_DONE;
        }
        break;
      }
    }
    GLECMA_Handle outer = GLECMA_NO_HANDLE;
    if (t == GLECMA_OK) {
      t = glecma_env_outer(agent, env, &outer, NULL);
    }
    env = outer;
  }
  *result = t != GLECMA_OK ? t : GLECMA_ERR_INTERNAL;
  return P_REFUSED;
}

/* ---- Closures and calls ---------------------------------------------------------------------------- */

/* The frame's evaluation record, made when a script run has none: closures made by the run share it. */
static GLECMA_Result frame_evaluation(Run * r, GLECMA_Handle * out) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Value ev = r->S[GLECMA_FRAME_EVALUATION];
  if (!glecma_value_is_undefined(ev)) {
    return glecma_handle_new(agent, ev, out, NULL);
  }
  GLECMA_Handle realm;
  GLECMA_Result s = glecma_realm_current(agent, &realm, NULL);
  if (s == GLECMA_OK) {
    s = glecma_evaluation_new(agent, realm, r->unit->identity, out, NULL);
  }
  if (s == GLECMA_OK) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, *out, &v);
    refresh(r);
    r->S[GLECMA_FRAME_EVALUATION] = v;
  }
  return s;
}

/* A data property of an object just made, which cannot have it yet. */
static GLECMA_Result add_named(GLECMA_Agent * agent, GLECMA_Handle object, const char * name, GLECMA_Handle value,
    uint32_t attributes) {
  GLECMA_Handle key;
  bool ok = false;
  GLECMA_Result s = glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &key, NULL);
  if (s == GLECMA_OK) {
    s = glecma_object_add_data(agent, object, key, attributes, value, &ok, NULL);
  }
  return s == GLECMA_OK && !ok ? GLECMA_ERR_INTERNAL : s;
}

static GLECMA_Result define_legacy(GLECMA_Agent * agent, GLECMA_Handle function, const char * name,
    GLECMA_Materializer materializer) {
  GLECMA_Handle key;
  GLECMA_Result s = glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &key, NULL);
  bool ok = false;
  if (s == GLECMA_OK) {
    s = glecma_object_define_lazy(agent, function, key, 0u, materializer, GLECMA_UNDEFINED, &ok, NULL);
  }
  return s == GLECMA_OK && !ok ? GLECMA_ERR_INTERNAL : s;
}

/* CreateClosure: the function object of the nested unit constant `k`, with the environment (and, for an arrow
 * function, the `this` and new.target) of the frame; `length`, `name` and, for a plain function, `prototype`. */
static Performed create_closure(Run * r, uint32_t k, GLECMA_Handle * value, GLECMA_Result * result, bool * declined) {
  GLECMA_Agent * agent = r->agent;
  const GLECMA_Constant * c = &r->unit->constants[k];
  // What the closure needs of the function is in the constant, compiled or not: its unit record is bound, and
  // numbered, at its first call, in both compile modes.
  uint32_t ordinal, kind, formal_length, suspends;
  bool sloppy_plain; // A plain function of sloppy code, which has own `caller` and `arguments`.
  if (c->type == GLECMA_CONSTANT_UNIT) {
    sloppy_plain = (c->u.unit->flags & GLECMA_UNIT_KEEPS_ARGUMENTS) != 0;
    suspends = c->u.unit->flags & (GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC);
    ordinal = c->u.unit->ordinal;
    kind = c->u.unit->kind;
    formal_length = c->u.unit->formal_length;
  } else if (c->type == GLECMA_CONSTANT_UNCOMPILED) {
    suspends = c->u.uncompiled.suspends;
    ordinal = c->u.uncompiled.ordinal;
    kind = c->u.uncompiled.kind;
    formal_length = c->u.uncompiled.formal_length;
    sloppy_plain = r->unit->privileged == 0 && kind == GLECMA_FNKIND_FUNCTION && suspends == 0 &&
        (c->u.uncompiled.flags & GLECMA_CONTEXT_STRICT) == 0;
  } else {
    *declined = true;
    return P_REFUSED;
  }
  GLECMA_Handle evaluation, origin = GLECMA_NO_HANDLE, proto, fn, env, th, nt;
  GLECMA_Result t = frame_evaluation(r, &evaluation);
  if (t == GLECMA_OK) {
    refresh(r);
    if (!glecma_value_is_undefined(r->S[GLECMA_FRAME_UNIT_RECORD])) {
      t = glecma_handle_new(agent, r->S[GLECMA_FRAME_UNIT_RECORD], &origin, NULL);
    }
  }
  if (t == GLECMA_OK) {
    // A generator, async or async generator function inherits from the prototype of its sort (clause 27).
    t = realm_intrinsic(r, suspends == GLECMA_UNIT_GENERATOR ? GLECMA_INTRINSIC_GENERATOR_FUNCTION_PROTOTYPE
        : suspends == GLECMA_UNIT_ASYNC ? GLECMA_INTRINSIC_ASYNC_FUNCTION_PROTOTYPE
        : suspends != 0 ? GLECMA_INTRINSIC_ASYNC_GENERATOR_FUNCTION_PROTOTYPE : GLECMA_INTRINSIC_FUNCTION_PROTOTYPE,
        &proto);
  }
  if (t == GLECMA_OK) {
    t = glecma_script_function_new(agent, evaluation, ordinal, proto, &fn, NULL);
  }
  if (t == GLECMA_OK && origin != GLECMA_NO_HANDLE) {
    t = glecma_script_function_set_origin(agent, fn, origin, k);
  }
  bool arrow = kind == GLECMA_FNKIND_ARROW || kind == GLECMA_FNKIND_ASYNC_ARROW;
  env = th = nt = GLECMA_NO_HANDLE;
  refresh(r);
  if (t == GLECMA_OK && glecma_value_is_env(agent, r->S[GLECMA_FRAME_ENVIRONMENT], NULL)) {
    t = glecma_handle_new(agent, r->S[GLECMA_FRAME_ENVIRONMENT], &env, NULL);
  }
  if (t == GLECMA_OK && arrow) {
    t = glecma_handle_new(agent, r->S[GLECMA_FRAME_THIS], &th, NULL);
    if (t == GLECMA_OK) {
      t = glecma_handle_new(agent, r->S[GLECMA_FRAME_NEW_TARGET], &nt, NULL);
    }
  }
  if (t == GLECMA_OK) {
    t = glecma_script_function_set_captures(agent, fn, env, th, nt);
  }
  if (t == GLECMA_OK && arrow) {
    // An arrow function's `super` is its enclosing function's: the home object and the constructor it reads are that
    // function's, which is the creating frame's function, or the one it was itself taken from.
    GLECMA_Value cf = r->S[GLECMA_FRAME_FUNCTION], home = GLECMA_UNDEFINED, outer = GLECMA_UNDEFINED;
    if (glecma_value_is_object(cf) && glecma_script_function_home(agent, cf, &home, &outer) == GLECMA_OK) {
      GLECMA_Handle active;
      t = glecma_handle_new(agent, glecma_value_is_object(outer) ? outer : cf, &active, NULL);
      if (t == GLECMA_OK) {
        t = glecma_script_function_set_home(agent, fn, GLECMA_NO_HANDLE, active);
      }
    }
  }
  if (t == GLECMA_OK) {
    GLECMA_Handle len, name;
    t = glecma_handle_new(agent, glecma_number((double)formal_length), &len, NULL);
    if (t == GLECMA_OK) {
      t = add_named(agent, fn, "length", len, GLECMA_ATTR_CONFIGURABLE);
    }
    if (t == GLECMA_OK) {
      t = glecma_string_from_latin1(agent, (const uint8_t *)"", 0, &name, NULL);
    }
    if (t == GLECMA_OK) {
      t = add_named(agent, fn, "name", name, GLECMA_ATTR_CONFIGURABLE);
    }
  }
  if (t == GLECMA_OK && sloppy_plain) {
    // Own `arguments` and `caller`, before `prototype` as V8 orders them: data properties that are not writable,
    // enumerable or configurable, whose value is read from the running stack each time (object.c, materialize).
    t = define_legacy(agent, fn, "arguments", GLECMA_MATERIALIZER_FUNCTION_ARGUMENTS);
    if (t == GLECMA_OK) {
      t = define_legacy(agent, fn, "caller", GLECMA_MATERIALIZER_FUNCTION_CALLER);
    }
  }
  if (t == GLECMA_OK && kind == GLECMA_FNKIND_FUNCTION) {
    GLECMA_Handle object_proto, prototype;
    t = realm_intrinsic(r, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &object_proto);
    if (t == GLECMA_OK) {
      t = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, object_proto, &prototype, NULL);
    }
    if (t == GLECMA_OK) {
      t = add_named(agent, prototype, "constructor", fn, GLECMA_ATTR_WRITABLE | GLECMA_ATTR_CONFIGURABLE);
    }
    if (t == GLECMA_OK) {
      t = add_named(agent, fn, "prototype", prototype, GLECMA_ATTR_WRITABLE);
    }
  }
  if (t == GLECMA_OK && (suspends & GLECMA_UNIT_GENERATOR) != 0) {
    // A generator function's `prototype` (clauses 15.5.4 and 15.6.4) inherits from the generator prototype of its
    // kind and has no `constructor`.
    GLECMA_Handle generator_proto, prototype;
    t = realm_intrinsic(r, suspends == GLECMA_UNIT_GENERATOR ? GLECMA_INTRINSIC_GENERATOR_PROTOTYPE
        : GLECMA_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE, &generator_proto);
    if (t == GLECMA_OK) {
      t = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, generator_proto, &prototype, NULL);
    }
    if (t == GLECMA_OK) {
      t = add_named(agent, fn, "prototype", prototype, GLECMA_ATTR_WRITABLE);
    }
  }
  if (t != GLECMA_OK) {
    *result = t;
    return P_REFUSED;
  }
  *value = fn;
  return P_DONE;
}

/* ---- Operators ----------------------------------------------------------------------------------- */

/* The result of `a op b` for two numbers. */
static GLECMA_Value number_binary(uint32_t opcode, double x, double y) {
  double z;
  switch (opcode) {
  case GLECMA_OP_Add: case GLECMA_OP_AddImm: z = x + y; break;
  case GLECMA_OP_Sub: case GLECMA_OP_SubImm: z = x - y; break;
  case GLECMA_OP_Mul: case GLECMA_OP_MulImm: z = x * y; break;
  case GLECMA_OP_Div: z = x / y; break;
  case GLECMA_OP_Mod:
    // The sign of the dividend; fmod is exact and IEEE-defined (an infinite divisor leaves the dividend).
    z = (isinf(y) && !isinf(x)) ? x : fmod(x, y);
    break;
  case GLECMA_OP_Exp:
    z = glecma_number_exponentiate(x, y);
    break;
  case GLECMA_OP_BitAnd: case GLECMA_OP_BitAndImm: z = (double)(to_int32(x) & to_int32(y)); break;
  case GLECMA_OP_BitOr: case GLECMA_OP_BitOrImm: z = (double)(to_int32(x) | to_int32(y)); break;
  case GLECMA_OP_BitXor: z = (double)(to_int32(x) ^ to_int32(y)); break;
  case GLECMA_OP_ShiftLeft: case GLECMA_OP_ShiftLeftImm:
    z = (double)(int32_t)((uint32_t)to_int32(x) << ((uint32_t)to_int32(y) & 31u));
    break;
  case GLECMA_OP_ShiftRight: case GLECMA_OP_ShiftRightImm:
    z = (double)(to_int32(x) >> ((uint32_t)to_int32(y) & 31u));
    break;
  case GLECMA_OP_ShiftRightUnsigned:
    z = (double)((uint32_t)to_int32(x) >> ((uint32_t)to_int32(y) & 31u));
    break;
  case GLECMA_OP_LessThan: case GLECMA_OP_LessThanImm: return glecma_value_from_bool(x < y);
  case GLECMA_OP_GreaterThan: return glecma_value_from_bool(x > y);
  case GLECMA_OP_LessEqual: return glecma_value_from_bool(x <= y);
  case GLECMA_OP_GreaterEqual: return glecma_value_from_bool(x >= y);
  case GLECMA_OP_Equal: case GLECMA_OP_StrictEqual: return glecma_value_from_bool(x == y);
  case GLECMA_OP_NotEqual: case GLECMA_OP_StrictNotEqual: return glecma_value_from_bool(x != y);
  default: z = (double)NAN; break;
  }
  return glecma_number(z);
}

static bool is_relational(uint32_t opcode) {
  return opcode == GLECMA_OP_LessThan || opcode == GLECMA_OP_GreaterThan || opcode == GLECMA_OP_LessEqual ||
         opcode == GLECMA_OP_GreaterEqual || opcode == GLECMA_OP_LessThanImm;
}

/* What a relational instruction answers for operands in the order `c` (negative, zero or positive). */
static GLECMA_Value order_answers(uint32_t opcode, int c) {
  return glecma_value_from_bool((opcode == GLECMA_OP_LessThan || opcode == GLECMA_OP_LessThanImm) ? c < 0
          : opcode == GLECMA_OP_GreaterThan                                                       ? c > 0
          : opcode == GLECMA_OP_LessEqual                                                         ? c <= 0
                                                                                                  : c >= 0);
}

/* IsLooselyEqual (clause 7.2.14) for primitives; `*known` false for an operand that needs more (an object, a
 * BigInt). */
static bool loosely_equal(const GLECMA_Agent * agent, GLECMA_Value a, GLECMA_Value b, bool * known) {
  *known = true;
  bool an = glecma_value_is_undefined(a) || glecma_value_is_null(a);
  bool bn = glecma_value_is_undefined(b) || glecma_value_is_null(b);
  if (an || bn) {
    if (an && bn) {
      return true;
    }
    // Annex B.3.6: null and undefined are loosely equal to an object with [[IsHTMLDDA]], and to nothing else.
    return glecma_value_is_htmldda(agent, an ? b : a);
  }
  if (glecma_value_is_object(a) || glecma_value_is_object(b) || glecma_value_is_bigint(a) ||
      glecma_value_is_bigint(b)) {
    if (glecma_value_is_object(a) && glecma_value_is_object(b)) {
      return a == b;
    }
    *known = false;
    return false;
  }
  if (glecma_value_is_symbol(a) || glecma_value_is_symbol(b)) {
    return a == b;
  }
  if (glecma_value_is_string(a) && glecma_value_is_string(b)) {
    return glecma_string_value_equal(a, b);
  }
  double x, y;
  if (glecma_fast_to_number(a, &x) != GLECMA_CONV_DONE || glecma_fast_to_number(b, &y) != GLECMA_CONV_DONE) {
    *known = false;
    return false;
  }
  return x == y;
}

/* Whether an equality of two operands reads a long String: against another of its length, or (loosely) as a Number. */
static bool long_text_equality(GLECMA_Value a, GLECMA_Value b) {
  if (glecma_value_is_string(a) && glecma_value_is_string(b)) {
    return glecma_value_is_long_text(a) && glecma_string_value_length(a) == glecma_string_value_length(b) && a != b;
  }
  const GLECMA_Value other = glecma_value_is_string(a) ? b : a;
  return (glecma_value_is_long_text(a) || glecma_value_is_long_text(b)) &&
         (glecma_value_is_number(other) || glecma_value_is_boolean(other));
}

/* The equality of operands ::long_text_equality accepts, by the polled kernels. A strict one has two Strings. */
static Flow long_text_equal(Run * r, const GLECMA_Instruction * in, uint32_t pc, GLECMA_Value a, GLECMA_Value b,
    uint64_t refusals_before) {
  GLECMA_Result s = glecma_scope_open(r->agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  const GLECMA_Value vals[2] = {a, b};
  const bool negate = in->opcode == GLECMA_OP_NotEqual || in->opcode == GLECMA_OP_StrictNotEqual;
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  GLECMA_Result result = GLECMA_OK;
  bool equal = false;
  Performed p;
  if (glecma_value_is_string(a) && glecma_value_is_string(b)) {
    p = value_kernel(r, KERNEL_ID_string_equal, vals, 2, &value, NULL, &result);
    equal = p == P_DONE && held(r, value) == GLECMA_TRUE;
  } else {
    double d[2];
    p = primitives_to_numbers(r, vals, 2, d, &result);
    equal = p == P_DONE && d[0] == d[1];
  }
  if (p == P_DONE) {
    result = glecma_handle_new(r->agent, glecma_value_from_bool(equal != negate), &value, NULL);
    p = result == GLECMA_OK ? P_DONE : P_REFUSED;
  }
  return finish_op(r, in, pc, p, value, result, (uint32_t)in->operands[0], refusals_before);
}

/* The general case of a binary instruction: the operands are not both numbers. Strings concatenate and
 * compare; the other primitives convert; an object or a BigInt declines. */
static Flow binary_general(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Value a = SLOT(r, in->operands[1]), b;
  switch (in->opcode) {
  case GLECMA_OP_AddImm: case GLECMA_OP_SubImm: case GLECMA_OP_MulImm: case GLECMA_OP_BitAndImm:
  case GLECMA_OP_BitOrImm: case GLECMA_OP_ShiftLeftImm: case GLECMA_OP_ShiftRightImm: case GLECMA_OP_LessThanImm:
  case GLECMA_OP_StrictEqualImm:
    b = glecma_number((double)in->operands[2]);
    break;
  default:
    b = SLOT(r, in->operands[2]);
    break;
  }
  uint32_t dst = (uint32_t)in->operands[0];
  uint32_t op = in->opcode;
  if ((op == GLECMA_OP_Equal || op == GLECMA_OP_NotEqual) && (glecma_value_is_bigint(a) || glecma_value_is_bigint(b)) &&
      !glecma_value_is_object(a) && !glecma_value_is_object(b)) {
    return bigint_binary(r, in, pc, a, b, refusals_before);
  }
  if ((op == GLECMA_OP_Equal || op == GLECMA_OP_NotEqual) && long_text_equality(a, b)) {
    return long_text_equal(r, in, pc, a, b, refusals_before);
  }
  if (op == GLECMA_OP_Equal || op == GLECMA_OP_NotEqual) {
    bool known;
    bool eq = loosely_equal(agent, a, b, &known);
    if (!known) {
      GLECMA_Value av[3] = {a, b, glecma_value_from_bool(op == GLECMA_OP_NotEqual)};
      return operator_delegate(r, in, pc, GLECMA_ROUTINE_LOOSE_EQUALS, av, 3, dst, refusals_before);
    }
    SLOT(r, dst) = glecma_value_from_bool(eq == (op == GLECMA_OP_Equal));
    return F_NEXT;
  }
  GLECMA_Value pa, pb;
  if (glecma_fast_to_primitive(a, &pa) != GLECMA_CONV_DONE || glecma_fast_to_primitive(b, &pb) != GLECMA_CONV_DONE) {
    // ToPrimitive of an object can run script: the operator's general path is the image's.
    GLECMA_Value av[3] = {glecma_number((double)binary_index(op)), a, b};
    return operator_delegate(r, in, pc, is_relational(op) ? GLECMA_ROUTINE_RELATIONAL_OP : GLECMA_ROUTINE_BINARY_OP,
        av, 3, dst, refusals_before);
  }
  if (glecma_value_is_bigint(pa) || glecma_value_is_bigint(pb)) {
    return bigint_binary(r, in, pc, pa, pb, refusals_before);
  }
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  if ((op == GLECMA_OP_Add || op == GLECMA_OP_AddImm) && (glecma_value_is_string(pa) || glecma_value_is_string(pb))) {
    // Both operands are held in handles before anything allocates: a word read here is stale after a collection.
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    GLECMA_Handle ha, hb, sa, sb;
    GLECMA_ConvStatus st1 = GLECMA_CONV_DONE, st2 = GLECMA_CONV_DONE;
    s = glecma_handle_new(agent, pa, &ha, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, pb, &hb, NULL);
    }
    GLECMA_Value wa = GLECMA_UNDEFINED, wb = GLECMA_UNDEFINED;
    if (s == GLECMA_OK) {
      (void)glecma_handle_get(agent, ha, &wa);
      s = glecma_fast_to_string(agent, wa, &sa, &st1, NULL);
    }
    if (s == GLECMA_OK) {
      (void)glecma_handle_get(agent, hb, &wb);
      s = glecma_fast_to_string(agent, wb, &sb, &st2, NULL);
    }
    if (s == GLECMA_OK && (st1 == GLECMA_CONV_TYPE_ERROR || st2 == GLECMA_CONV_TYPE_ERROR)) {
      p = throw_row(r, GLECMA_ERROR_CODE_SYMBOL_TO_STRING, NULL, &result);
    } else if (s == GLECMA_OK && (glecma_value_is_long_text(held(r, sa)) || glecma_value_is_long_text(held(r, sb)))) {
      GLECMA_Handle args[2] = {sa, sb};
      GLECMA_KernelStatus status;
      p = kernel_perform(r, glecma_kernel_info(KERNEL_ID_string_concat), args, 2, &value, &result, &status);
    } else if (s == GLECMA_OK) {
      s = glecma_string_concat(agent, sa, sb, &value, &failure);
    }
    if (s != GLECMA_OK) {
      p = text_refused(r, s, &failure, &result);
    }
  } else if (is_relational(op) && glecma_value_is_long_text(pa) && glecma_value_is_long_text(pb)) {
    const GLECMA_Value vals[2] = {pa, pb};
    p = value_kernel(r, KERNEL_ID_string_compare, vals, 2, &value, NULL, &result);
    if (p == P_DONE) {
      const GLECMA_Value order = held(r, value);
      result = glecma_handle_new(agent, order_answers(op, (int)glecma_number_value(order)), &value, NULL);
      p = result == GLECMA_OK ? P_DONE : P_REFUSED;
    }
  } else if (is_relational(op) && glecma_value_is_string(pa) && glecma_value_is_string(pb)) {
    s = glecma_handle_new(agent, order_answers(op, glecma_string_value_compare(pa, pb)), &value, NULL);
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
    }
  } else {
    const GLECMA_Value vals[2] = {pa, pb};
    double d[2];
    p = primitives_to_numbers(r, vals, 2, d, &result);
    if (p == P_DONE) {
      s = glecma_handle_new(agent, number_binary(op, d[0], d[1]), &value, NULL);
      if (s != GLECMA_OK) {
        result = s;
        p = P_REFUSED;
      }
    }
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
}

/* The unary operators and the conversions: LogicalNot, TypeOf, Negate, BitNot, Increment, Decrement, ToNumber,
 * ToNumeric, ToString, ToPropertyKey. */
/* The result of the `typeof` operator. `language` is false for the built-in dialect's `typeof`, which is the edition's
 * Type(v) test: Annex B.3.6 changes the operator and nothing else, so an [[IsHTMLDDA]] object is "undefined" to a
 * program and an object to a built-in. */
static const char * typeof_name_for(const Run * r, GLECMA_Value v, bool language) {
  if (glecma_value_is_undefined(v)) {
    return "undefined";
  }
  if (glecma_value_is_null(v)) {
    return "object";
  }
  if (glecma_value_is_boolean(v)) {
    return "boolean";
  }
  if (glecma_value_is_number(v)) {
    return "number";
  }
  if (glecma_value_is_string(v)) {
    return "string";
  }
  if (glecma_value_is_symbol(v)) {
    return "symbol";
  }
  if (glecma_value_is_bigint(v)) {
    return "bigint";
  }
  if (language && glecma_value_is_htmldda(r->agent, v)) {
    return "undefined";
  }
  return glecma_is_callable(r->agent, v) ? "function" : "object";
}

static const char * typeof_name(const Run * r, GLECMA_Value v) {
  return typeof_name_for(r, v, true);
}

/* The unary operators over a value that needs no conversion, done on the registers: no handle scope, so the
 * instruction cannot be refused memory or a handle. False, with nothing done, for anything else (a string, an object, a
 * BigInt, a value `truthy` cannot judge), which takes `unary_op` from its beginning. */
static inline bool unary_fast(Run * r, const GLECMA_Instruction * in) {
  if (r->agent->slow_paths_only) {
    return false;
  }
  const GLECMA_Value a = SLOT(r, in->operands[1]);
  const uint32_t dst = (uint32_t)in->operands[0];
  const uint32_t op = in->opcode;
  if (op == GLECMA_OP_LogicalNot) {
    bool known;
    const bool t = truthy(r->agent, a, &known);
    if (!known) {
      return false;
    }
    SLOT(r, dst) = glecma_value_from_bool(!t);
    return true;
  }
  if (op == GLECMA_OP_TypeOf || op == GLECMA_OP_ToString || op == GLECMA_OP_ToPropertyKey ||
      !glecma_value_is_number(a)) {
    return false;
  }
  if (glecma_value_is_int32(a)) {
    const int32_t x = glecma_value_int32(a);
    int32_t z = x;
    switch (op) {
    case GLECMA_OP_Negate:
      if (x == 0 || x == INT32_MIN) {
        goto number; // -0, and 2^31
      }
      z = -x;
      break;
    case GLECMA_OP_BitNot: z = ~x; break;
    case GLECMA_OP_Increment:
      if (x == INT32_MAX) {
        goto number;
      }
      z = x + 1;
      break;
    case GLECMA_OP_Decrement:
      if (x == INT32_MIN) {
        goto number;
      }
      z = x - 1;
      break;
    default: break; // ToNumber, ToNumeric
    }
    SLOT(r, dst) = glecma_value_tagged(GLECMA_TAG_INT32, (uint32_t)z);
    return true;
  }
number:;
  const double x = glecma_number_value(a);
  double z = x;
  switch (op) {
  case GLECMA_OP_Negate: z = -x; break;
  case GLECMA_OP_BitNot: z = (double)(~to_int32(x)); break;
  case GLECMA_OP_Increment: z = x + 1.0; break;
  case GLECMA_OP_Decrement: z = x - 1.0; break;
  default: break;
  }
  SLOT(r, dst) = glecma_number(z);
  return true;
}

static Flow unary_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Value a = SLOT(r, in->operands[1]);
  uint32_t dst = (uint32_t)in->operands[0];
  uint32_t op = in->opcode;
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  if (glecma_value_is_bigint(a) && op != GLECMA_OP_TypeOf && op != GLECMA_OP_ToString && op != GLECMA_OP_ToPropertyKey &&
      op != GLECMA_OP_LogicalNot) {
    (void)glecma_scope_close(agent);
    return bigint_unary(r, in, pc, a, refusals_before);
  }
  switch (op) {
  case GLECMA_OP_TypeOf: {
    const char * name = typeof_name(r, a);
    s = glecma_string_from_latin1(agent, (const uint8_t *)name, strlen(name), &value, NULL);
    break;
  }
  case GLECMA_OP_ToString: {
    GLECMA_ConvStatus st;
    s = glecma_fast_to_string(agent, a, &value, &st, NULL);
    if (s == GLECMA_OK && st == GLECMA_CONV_DECLINED) {
      (void)glecma_scope_close(agent);
      return operator_delegate(r, in, pc, GLECMA_ROUTINE_TO_STRING, &a, 1, dst, refusals_before);
    }
    if (s == GLECMA_OK && st == GLECMA_CONV_TYPE_ERROR) {
      p = throw_row(r, GLECMA_ERROR_CODE_SYMBOL_TO_STRING, NULL, &result);
    }
    break;
  }
  case GLECMA_OP_ToPropertyKey: {
    GLECMA_ConvStatus st;
    GLECMA_Handle key;
    if (!key_slot_ready(r, (uint32_t)in->operands[1], &p, &result)) {
      break;
    }
    a = SLOT(r, in->operands[1]);
    s = glecma_fast_to_property_key(agent, a, &key, &st, NULL);
    if (s == GLECMA_OK && st == GLECMA_CONV_DECLINED) {
      (void)glecma_scope_close(agent);
      return operator_delegate(r, in, pc, GLECMA_ROUTINE_TO_PROPERTY_KEY, &a, 1, dst, refusals_before);
    }
    if (s == GLECMA_OK && st == GLECMA_CONV_DONE) {
      // A key of a string or an index is carried in its own word, as a string or a Number: the slot holds
      // the primitive the key stands for, which every later key read converts again for nothing.
      GLECMA_Value kv = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, key, &kv);
      GLECMA_Value fresh = SLOT(r, in->operands[1]);
      s = glecma_handle_new(agent, glecma_value_is_symbol(fresh) || glecma_value_is_string(fresh) ? fresh : kv,
          &value, NULL);
    }
    break;
  }
  case GLECMA_OP_LogicalNot: {
    bool known;
    bool t = truthy(agent, a, &known);
    if (!known) {
      return broken_step(r);
    }
    s = glecma_handle_new(agent, glecma_value_from_bool(!t), &value, NULL);
    break;
  }
  default: {
    double x;
    GLECMA_Value pa;
    if (glecma_fast_to_primitive(a, &pa) != GLECMA_CONV_DONE) {
      GLECMA_Value av[2] = {glecma_number((double)binary_index(op)), a};
      (void)glecma_scope_close(agent);
      return operator_delegate(r, in, pc, GLECMA_ROUTINE_UNARY_OP, av, 2, dst, refusals_before);
    }
    p = primitives_to_numbers(r, &pa, 1, &x, &result);
    if (p != P_DONE) {
      break;
    }
    double z = x;
    switch (op) {
    case GLECMA_OP_Negate: z = -x; break;
    case GLECMA_OP_BitNot: z = (double)(~to_int32(x)); break;
    case GLECMA_OP_Increment: z = x + 1.0; break;
    case GLECMA_OP_Decrement: z = x - 1.0; break;
    default: break; // ToNumber, ToNumeric
    }
    s = glecma_handle_new(agent, glecma_number(z), &value, NULL);
    break;
  }
  }
  if (s != GLECMA_OK) {
    result = s;
    p = P_REFUSED;
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
}

/* ---- Property operations on keyed names and the object-literal definitions ------------------------------ */

/* The object a property operation acts on, in a handle: an object; a primitive receiver declines (its wrapper
 * objects arrive with the built-ins). */
static bool receiver_object(GLECMA_Value v) {
  return glecma_value_is_object(v);
}

/* GetKeyed or SetKeyed of an element of a typed array by a Number, before the Number is made a property key: an index past
 * the array indices would become an atom. False with nothing done for anything else: an index not valid now, a value whose
 * conversion runs script or throws. A scope is open. */
static bool typed_element(Run * r, bool get, GLECMA_Value object, GLECMA_Value key, GLECMA_Value stored,
    GLECMA_Handle * value, Performed * p, GLECMA_Result * result) {
  GLECMA_Agent * agent = r->agent;
  if (agent->slow_paths_only || !glecma_value_is_number(key) || !glecma_value_is_typed_array(agent, object)) {
    return false;
  }
  const double d = glecma_number_value(key);
  const double length = (double)glecma_witness_of_view(agent, object, GLECMA_LENGTH_UNORDERED).length;
  if (!(d >= 0.0 && d < length) || d != (double)(uint64_t)d) {
    return false;
  }
  *p = P_DONE;
  if (get) {
    *result = glecma_typed_array_get(agent, object, (uint64_t)d, value, NULL);
    if (*result != GLECMA_OK) {
      *p = P_REFUSED;
    }
    return true;
  }
  GLECMA_Value converted;
  if (!glecma_element_convert(glecma_typed_array_kind(agent, object), stored, &converted)) {
    return false;
  }
  glecma_typed_array_set(agent, object, (uint64_t)d, converted);
  return true;
}

/* Puts the property key a register holds in the list of those a rest pattern leaves out. The routine compares the list with
 * the keys an object has, where an index is a Number; ToPropertyKey leaves a String as it is, "1" too, so it is made the
 * key it names here. */
static GLECMA_Result exclude_key(Run * r, uint32_t slot, GLECMA_Handle list, uint32_t at) {
  GLECMA_Agent * agent = r->agent;
  if (!glecma_value_is_string(SLOT(r, slot)) || glecma_value_is_long_text(SLOT(r, slot))) {
    return glecma_slots_set(agent, list, at, SLOT(r, slot)); // no index has a long text
  }
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return s;
  }
  GLECMA_Handle text = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE;
  s = glecma_handle_new(agent, SLOT(r, slot), &text, NULL);
  if (s == GLECMA_OK) {
    s = glecma_key_from_string(agent, text, &key, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_slots_set(agent, list, at, held(r, key));
  }
  (void)glecma_scope_close(agent);
  return s;
}

static Flow property_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  uint32_t op = in->opcode;
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle base = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE, v = GLECMA_NO_HANDLE, value = GLECMA_NO_HANDLE;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  uint32_t dst = UINT32_MAX;
  bool strict = (r->unit->flags & GLECMA_UNIT_STRICT) != 0;
  switch (op) {
  case GLECMA_OP_RequireObjectCoercible: {
    // RequireObjectCoercible (clause 7.2.1): a compound assignment or an update checks its base before it converts the
    // key, so that a null base is a TypeError whatever the key's conversion does.
    GLECMA_Value bv = SLOT(r, in->operands[0]);
    if (glecma_value_is_undefined(bv) || glecma_value_is_null(bv)) {
      p = throw_row(r, GLECMA_ERROR_CODE_NULL_TO_OBJECT, NULL, &result);
    }
    break;
  }
  case GLECMA_OP_GetKeyed:
  case GLECMA_OP_SetKeyed:
  case GLECMA_OP_DefineKeyed:
  case GLECMA_OP_DeleteKeyed: {
    // Operands: Get (W, obj, key), Set (obj, key, value), Define (obj, key, value), Delete (W, obj, key).
    bool has_dst = op == GLECMA_OP_GetKeyed || op == GLECMA_OP_DeleteKeyed;
    if (!key_slot_ready(r, (uint32_t)in->operands[has_dst ? 2 : 1], &p, &result)) {
      break;
    }
    GLECMA_Value bv = SLOT(r, in->operands[has_dst ? 1 : 0]);
    GLECMA_Value kv = SLOT(r, in->operands[has_dst ? 2 : 1]);
    GLECMA_Handle primitive = GLECMA_NO_HANDLE; // the receiver of a read of a primitive's property
    if ((op == GLECMA_OP_GetKeyed || op == GLECMA_OP_SetKeyed) &&
        typed_element(r, op == GLECMA_OP_GetKeyed, bv, kv, op == GLECMA_OP_SetKeyed ? SLOT(r, in->operands[2]) : GLECMA_UNDEFINED,
            &value, &p, &result)) {
      dst = op == GLECMA_OP_GetKeyed ? (uint32_t)in->operands[0] : UINT32_MAX;
      break;
    }
    if (!receiver_object(bv)) {
      if (op == GLECMA_OP_DefineKeyed && !glecma_value_is_undefined(bv) && !glecma_value_is_null(bv)) {
        return broken_step(r); // no program defines a property on a primitive
      }
      if (glecma_value_is_undefined(bv) || glecma_value_is_null(bv)) {
        p = throw_row(r, GLECMA_ERROR_CODE_NULL_TO_OBJECT, NULL, &result);
        dst = UINT32_MAX;
        break;
      }
    }
    GLECMA_ConvStatus st = GLECMA_CONV_DONE;
    GLECMA_Handle hk;
    // Both operands are held in handles before anything allocates: a collection moves what a plain value names.
    s = glecma_handle_new(agent, bv, &base, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, kv, &hk, NULL);
    }
    if (s == GLECMA_OK && !receiver_object(bv)) {
      // Clause 6.2.5.5: the property is looked up on the wrapper object with the primitive as the receiver.
      primitive = base;
      s = op == GLECMA_OP_GetKeyed ? GLECMA_OK : glecma_to_object_value(agent, primitive, &base, NULL);
    }
    if (s == GLECMA_OK) {
      (void)glecma_handle_get(agent, hk, &kv);
      s = glecma_fast_to_property_key(agent, kv, &key, &st, NULL);
    }
    if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
      // An object key: the key is converted, then the operation done, by the image's routine.
      (void)glecma_scope_close(agent);
      GLECMA_Value av[4] = {SLOT(r, in->operands[has_dst ? 1 : 0]), SLOT(r, in->operands[has_dst ? 2 : 1]),
          op == GLECMA_OP_SetKeyed || op == GLECMA_OP_DefineKeyed ? SLOT(r, in->operands[2]) : GLECMA_UNDEFINED,
          glecma_value_from_bool(strict)};
      uint32_t routine = op == GLECMA_OP_GetKeyed      ? GLECMA_ROUTINE_KEYED_GET
                         : op == GLECMA_OP_SetKeyed    ? GLECMA_ROUTINE_KEYED_SET
                         : op == GLECMA_OP_DefineKeyed ? GLECMA_ROUTINE_KEYED_DEFINE
                                                       : GLECMA_ROUTINE_KEYED_DELETE;
      GLECMA_Value args3[3] = {av[0], av[1], op == GLECMA_OP_DeleteKeyed ? av[3] : av[2]};
      return operator_delegate(r, in, pc, routine, op == GLECMA_OP_SetKeyed ? av : args3,
          op == GLECMA_OP_SetKeyed ? 4u : op == GLECMA_OP_GetKeyed ? 2u : 3u,
          has_dst ? (uint32_t)in->operands[0] : UINT32_MAX, refusals_before);
    }
    if (s == GLECMA_OK && (op == GLECMA_OP_SetKeyed || op == GLECMA_OP_DefineKeyed)) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[2]), &v, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      switch (op) {
      case GLECMA_OP_GetKeyed:
        s = primitive != GLECMA_NO_HANDLE ? primitive_get(agent, primitive, key, &o)
                                          : glecma_op_get(agent, base, key, &o, NULL);
        break;
      case GLECMA_OP_SetKeyed:
        s = primitive != GLECMA_NO_HANDLE ? glecma_obj_set(agent, base, key, v, primitive, &o, NULL)
                                          : glecma_op_set(agent, base, key, v, strict, &o, NULL);
        break;
      case GLECMA_OP_DefineKeyed: s = glecma_op_create_data_property_or_throw(agent, base, key, v, &o, NULL); break;
      default: s = strict ? glecma_op_delete_property_or_throw(agent, base, key, &o, NULL)
                          : glecma_obj_delete(agent, base, key, &o, NULL);
        break;
      }
    }
    refresh(r);
    dst = has_dst ? (uint32_t)in->operands[0] : UINT32_MAX;
    if (op == GLECMA_OP_DeleteKeyed && s == GLECMA_OK && o.completion == GLECMA_DONE) {
      s = outcome_word(agent, &o, glecma_value_from_bool(strict ? true : o.boolean), &value);
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      result = s;
      break;
    }
    if (op == GLECMA_OP_SetKeyed && primitive != GLECMA_NO_HANDLE && strict && s == GLECMA_OK &&
        o.completion == GLECMA_DONE && !o.boolean) {
      p = throw_row(r, GLECMA_ERROR_CODE_CANNOT_ASSIGN_READ_ONLY, NULL, &result);
      break;
    }
    p = settle_outcome(r, pc, s, &o, &value, &result);
    break;
  }
  case GLECMA_OP_DefineNamed:
  case GLECMA_OP_DeleteNamed: {
    bool del = op == GLECMA_OP_DeleteNamed;
    GLECMA_Value bv = SLOT(r, in->operands[del ? 1 : 0]);
    uint32_t name = (uint32_t)in->operands[del ? 2 : 1];
    if (glecma_value_is_undefined(bv) || glecma_value_is_null(bv)) {
      p = throw_row(r, GLECMA_ERROR_CODE_NULL_TO_OBJECT, NULL, &result); // ToObject of the base (clause 6.2.5.5)
      break;
    }
    if (!receiver_object(bv) && !del) {
      return broken_step(r); // no program defines a property on a primitive
    }
    s = glecma_handle_new(agent, bv, &base, NULL);
    if (s == GLECMA_OK && !receiver_object(bv)) {
      s = glecma_to_object_value(agent, base, &base, NULL);
    }
    if (s == GLECMA_OK) {
      s = name_atom(r, name, &key);
    }
    if (s == GLECMA_OK && !del) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[2]), &v, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      s = del ? (strict ? glecma_op_delete_property_or_throw(agent, base, key, &o, NULL)
                        : glecma_obj_delete(agent, base, key, &o, NULL))
              : glecma_op_create_data_property_or_throw(agent, base, key, v, &o, NULL);
    }
    refresh(r);
    dst = del ? (uint32_t)in->operands[0] : UINT32_MAX;
    if (del && s == GLECMA_OK && o.completion == GLECMA_DONE) {
      s = outcome_word(agent, &o, glecma_value_from_bool(strict ? true : o.boolean), &value);
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      result = s;
      break;
    }
    p = settle_outcome(r, pc, s, &o, &value, &result);
    break;
  }
  case GLECMA_OP_In: {
    GLECMA_Value bv = SLOT(r, in->operands[2]);
    if (!glecma_value_is_object(bv)) {
      p = throw_row(r, GLECMA_ERROR_CODE_IN_NON_OBJECT, NULL, &result);
      break;
    }
    if (!key_slot_ready(r, (uint32_t)in->operands[1], &p, &result)) {
      break;
    }
    bv = SLOT(r, in->operands[2]);
    GLECMA_ConvStatus st = GLECMA_CONV_DONE;
    s = glecma_handle_new(agent, bv, &base, NULL);
    if (s == GLECMA_OK) {
      s = glecma_fast_to_property_key(agent, SLOT(r, in->operands[1]), &key, &st, NULL);
    }
    if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
      (void)glecma_scope_close(agent);
      GLECMA_Value av[2] = {SLOT(r, in->operands[1]), SLOT(r, in->operands[2])};
      return operator_delegate(r, in, pc, GLECMA_ROUTINE_IN_OPERATOR, av, 2, (uint32_t)in->operands[0],
          refusals_before);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_op_has_property(agent, base, key, &o, NULL);
    }
    refresh(r);
    dst = (uint32_t)in->operands[0];
    if (s == GLECMA_OK && o.completion == GLECMA_DONE) {
      s = outcome_word(agent, &o, glecma_value_from_bool(o.boolean), &value);
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      result = s;
      break;
    }
    p = settle_outcome(r, pc, s, &o, &value, &result);
    break;
  }
  case GLECMA_OP_SetPrototype: {
    // `__proto__: v` in an object literal: an object or null sets the prototype, anything else is ignored.
    GLECMA_Value pv = SLOT(r, in->operands[1]);
    if (glecma_value_is_object(pv) || glecma_value_is_null(pv)) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[0]), &base, NULL);
      if (s == GLECMA_OK) {
        s = glecma_handle_new(agent, SLOT(r, in->operands[1]), &v, NULL);
      }
      if (s == GLECMA_OK) {
        s = glecma_outcome_prepare(agent, &o, NULL);
      }
      if (s == GLECMA_OK) {
        s = glecma_obj_set_prototype_of(agent, base, v, &o, NULL);
      }
      refresh(r);
      p = settle_outcome(r, pc, s, &o, &value, &result);
    }
    break;
  }
  case GLECMA_OP_CopyDataProperties: {
    // (target R, source R, excluded RANGE, COUNT): the routine lists the source's keys and reads each.
    (void)glecma_scope_close(agent);
    uint32_t first = (uint32_t)in->operands[2], count = (uint32_t)in->operands[3];
    GLECMA_Handle excluded = GLECMA_NO_HANDLE;
    GLECMA_Result es = GLECMA_OK;
    if (count > 0) {
      GLECMA_Result os = glecma_scope_open(agent, NULL);
      if (os != GLECMA_OK) {
        return allocation_refused(r, os, refusals_before);
      }
      es = glecma_slots_new(agent, count, &excluded, NULL);
      for (uint32_t i = 0; es == GLECMA_OK && i < count; i++) {
        es = exclude_key(r, first + i, excluded, i);
      }
      if (es != GLECMA_OK) {
        (void)glecma_scope_close(agent);
        return allocation_refused(r, es, refusals_before);
      }
      GLECMA_Value ev = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, excluded, &ev);
      GLECMA_Value av[3] = {SLOT(r, in->operands[0]), SLOT(r, in->operands[1]), ev};
      (void)glecma_scope_close(agent);
      return operator_delegate(r, in, pc, GLECMA_ROUTINE_COPY_DATA_PROPERTIES, av, 3, UINT32_MAX, refusals_before);
    }
    GLECMA_Value av[3] = {SLOT(r, in->operands[0]), SLOT(r, in->operands[1]), GLECMA_UNDEFINED};
    return operator_delegate(r, in, pc, GLECMA_ROUTINE_COPY_DATA_PROPERTIES, av, 3, UINT32_MAX, refusals_before);
  }
  default:
    return broken_step(r);
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
}

/* DefineMethod and SetFunctionName: the name a function takes from a key (clause 10.2.9) and the property an
 * object literal's method, getter or setter defines (clause 10.2.8). */
static GLECMA_Result name_concat(Run * r, GLECMA_Handle a, GLECMA_Handle b, GLECMA_Handle * out, GLECMA_Failure * failure,
    Performed * p, GLECMA_Result * result) {
  if (!glecma_value_is_long_text(held(r, a)) && !glecma_value_is_long_text(held(r, b))) {
    return glecma_string_concat(r->agent, a, b, out, failure);
  }
  GLECMA_Handle args[2] = {a, b};
  GLECMA_KernelStatus status;
  *p = kernel_perform(r, glecma_kernel_info(KERNEL_ID_string_concat), args, 2, out, result, &status);
  return GLECMA_OK;
}

/* `p` is other than P_DONE when a long name's kernel ended the instruction, and `result` is then what it came to. */
static GLECMA_Result function_name_from_key(Run * r, GLECMA_Handle key, const char * prefix, GLECMA_Handle * out,
    GLECMA_Failure * failure, Performed * p, GLECMA_Result * result) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Value kv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, key, &kv);
  GLECMA_Handle base;
  GLECMA_Result s;
  if (glecma_value_is_symbol(kv)) {
    // The name of a Symbol is "[description]", or "" for a symbol with none.
    const GLECMA_Value description = glecma_symbol_value_description(kv);
    if (glecma_value_is_undefined(description)) {
      s = glecma_string_from_latin1(agent, (const uint8_t *)"", 0, &base, NULL);
    } else {
      GLECMA_Handle text = GLECMA_NO_HANDLE, open = GLECMA_NO_HANDLE, close = GLECMA_NO_HANDLE;
      s = glecma_handle_new(agent, description, &text, NULL);
      if (s == GLECMA_OK) {
        s = glecma_string_from_latin1(agent, (const uint8_t *)"[", 1, &open, NULL);
      }
      if (s == GLECMA_OK) {
        s = glecma_string_from_latin1(agent, (const uint8_t *)"]", 1, &close, NULL);
      }
      if (s == GLECMA_OK) {
        s = name_concat(r, open, text, &open, failure, p, result);
      }
      if (s == GLECMA_OK && *p == P_DONE) {
        s = name_concat(r, open, close, &base, failure, p, result);
      }
    }
  } else {
    s = glecma_key_to_string(agent, key, &base, NULL);
  }
  if (s != GLECMA_OK || *p != P_DONE || prefix == NULL) {
    *out = base;
    return s;
  }
  GLECMA_Handle pre;
  s = glecma_string_from_latin1(agent, (const uint8_t *)prefix, strlen(prefix), &pre, NULL);
  if (s == GLECMA_OK) {
    s = name_concat(r, pre, base, out, failure, p, result);
  }
  return s;
}

static Flow function_property_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Handle obj = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE, name = GLECMA_NO_HANDLE;
  if (!key_slot_ready(r, (uint32_t)in->operands[1], &p, &result)) {
    return finish_op(r, in, pc, p, GLECMA_NO_HANDLE, result, UINT32_MAX, refusals_before);
  }
  if (in->opcode == GLECMA_OP_SetFunctionName) {
    // (function R, key R, flags): the key is a string or a symbol; the flags are 0 (no prefix).
    GLECMA_ConvStatus st = GLECMA_CONV_DONE;
    s = glecma_handle_new(agent, SLOT(r, in->operands[0]), &fn, NULL);
    if (s == GLECMA_OK) {
      s = glecma_fast_to_property_key(agent, SLOT(r, in->operands[1]), &key, &st, NULL);
    }
    if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
      return broken_step(r);
    }
    if (s == GLECMA_OK) {
      const uint64_t prefix = in->operands[2]; // 1 getter, 2 setter (a private accessor's function)
      s = function_name_from_key(r, key, prefix == 1 ? "get " : prefix == 2 ? "set " : NULL, &name, &failure, &p, &result);
    }
    if (s == GLECMA_OK && p == P_DONE) {
      s = define_named_data(r, fn, "name", name, false, false, true);
    }
  } else {
    // DefineMethod (object R, key R, function R, flags): kind 0 method, 1 getter, 2 setter; bit 2 enumerable.
    uint32_t flags = (uint32_t)in->operands[3];
    uint32_t kind = flags & 3u;
    bool enumerable = (flags & 4u) != 0;
    GLECMA_ConvStatus st = GLECMA_CONV_DONE;
    s = glecma_handle_new(agent, SLOT(r, in->operands[0]), &obj, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[2]), &fn, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_fast_to_property_key(agent, SLOT(r, in->operands[1]), &key, &st, NULL);
    }
    if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
      return broken_step(r);
    }
    if (s == GLECMA_OK) {
      s = function_name_from_key(r, key, kind == 1 ? "get " : kind == 2 ? "set " : NULL, &name, &failure, &p, &result);
    }
    if (s == GLECMA_OK && p != P_DONE) {
      return finish_op(r, in, pc, p, GLECMA_NO_HANDLE, result, UINT32_MAX, refusals_before);
    }
    if (s == GLECMA_OK) {
      s = define_named_data(r, fn, "name", name, false, false, true);
    }
    if (s == GLECMA_OK) {
      // The method's [[HomeObject]] is the object it is defined on (clause 10.2.8 step 3), which `super.x` reads.
      s = glecma_script_function_set_home(agent, fn, obj, GLECMA_NO_HANDLE);
    }
    if (s == GLECMA_OK) {
      GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
      s = glecma_desc_prepare(agent, &d, NULL);
      if (s == GLECMA_OK) {
        d.enumerable = enumerable;
        d.configurable = true;
        d.fields = GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
        if (kind == 0) {
          d.fields |= GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE;
          d.writable = true;
          d.value = fn;
        } else if (kind == 1) {
          d.fields |= GLECMA_DESC_GET;
          d.get = fn;
        } else {
          d.fields |= GLECMA_DESC_SET;
          d.set = fn;
        }
        GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
        s = glecma_outcome_prepare(agent, &o, NULL);
        if (s == GLECMA_OK) {
          s = glecma_op_define_property_or_throw(agent, obj, key, &d, &o, NULL);
        }
        refresh(r);
        GLECMA_Handle ignored = GLECMA_NO_HANDLE;
        p = settle_outcome(r, pc, s, &o, &ignored, &result);
        s = GLECMA_OK;
      }
    }
  }
  if (s != GLECMA_OK) {
    p = text_refused(r, s, &failure, &result);
  }
  return finish_op(r, in, pc, p, GLECMA_NO_HANDLE, result, UINT32_MAX, refusals_before);
}

/* ---- The story-3 instructions that run in a scope ---------------------------------------------------- */

/* EnterWith (clause 14.11.2): ToObject of the value, and an object environment of it, with the with flag, outside
 * the frame's. */
static Performed enter_with(Run * r, GLECMA_Value v, GLECMA_Result * result) {
  GLECMA_Agent * agent = r->agent;
  if (glecma_value_is_undefined(v) || glecma_value_is_null(v)) {
    return throw_row(r, GLECMA_ERROR_CODE_NULL_TO_OBJECT, NULL, result);
  }
  GLECMA_Handle object = GLECMA_NO_HANDLE, outer = GLECMA_NO_HANDLE, env = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_handle_new(agent, v, &object, NULL);
  if (s == GLECMA_OK && !glecma_value_is_object(v)) {
    s = glecma_to_object_value(agent, object, &object, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_value_is_env(agent, r->S[GLECMA_FRAME_ENVIRONMENT], NULL)
        ? glecma_handle_new(agent, r->S[GLECMA_FRAME_ENVIRONMENT], &outer, NULL)
        : global_env(r, &outer);
  }
  if (s == GLECMA_OK) {
    s = glecma_env_new_object(agent, object, true, outer, &env, NULL);
  }
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (s == GLECMA_OK) {
    GLECMA_Value made = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, env, &made);
    r->S[GLECMA_FRAME_ENVIRONMENT] = made;
    return P_DONE;
  }
  *result = s;
  return P_REFUSED;
}

/* A reference resolved by name at run time: the routine of the image does the whole operation (clause 9.4.2). */
static Flow name_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  uint32_t op, name, base = UINT32_MAX, value = UINT32_MAX;
  switch (in->opcode) {
  case GLECMA_OP_ResolveName: op = 0; name = 1; break;
  case GLECMA_OP_LoadName: op = 1; name = 1; break;
  case GLECMA_OP_LoadNameForTypeof: op = 2; name = 1; break;
  case GLECMA_OP_DeleteName: op = 3; name = 1; break;
  case GLECMA_OP_LoadResolved: op = 4; name = 2; base = (uint32_t)in->operands[1]; break;
  case GLECMA_OP_StoreResolved: op = 5; name = 1; base = (uint32_t)in->operands[0]; value = (uint32_t)in->operands[2]; break;
  default: op = 6; name = 2; break;
  }
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle h[5] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  s = name_atom(r, (uint32_t)in->operands[name], &h[1]);
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (s == GLECMA_OK) {
    if (base != UINT32_MAX) {
      s = glecma_handle_new(agent, SLOT(r, base), &h[0], NULL);
    } else if (glecma_value_is_env(agent, r->S[GLECMA_FRAME_ENVIRONMENT], NULL)) {
      s = glecma_handle_new(agent, r->S[GLECMA_FRAME_ENVIRONMENT], &h[0], NULL);
    } else {
      s = global_env(r, &h[0]);
    }
  }
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, glecma_number((double)op), &h[2], NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, value != UINT32_MAX ? SLOT(r, value) : GLECMA_UNDEFINED, &h[3], NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, (r->unit->flags & GLECMA_UNIT_STRICT) != 0 ? GLECMA_TRUE : GLECMA_FALSE, &h[4], NULL);
  }
  GLECMA_Handle out = GLECMA_NO_HANDLE;
  GLECMA_Result result = s;
  Performed p = P_REFUSED;
  if (s == GLECMA_OK) {
    r->S = grcore_stack_slots(r->stack, r->frame);
    save_op(r, pc, 0);
    p = intrinsic_delegate_routine(r, pc, GLECMA_ROUTINE_NAME, h, 5, &out, &result);
  }
  return finish_op(r, in, pc, p, out, result, UINT32_MAX, refusals_before);
}

/* The [[HomeObject]] of the active function: an arrow function's is the one of the function around it. */
static GLECMA_Value active_home_object(const Run * r) {
  GLECMA_Value home = GLECMA_UNDEFINED, outer = GLECMA_UNDEFINED;
  if (glecma_script_function_home(r->agent, r->S[GLECMA_FRAME_FUNCTION], &home, &outer) == GLECMA_OK && glecma_value_is_object(outer) &&
      glecma_script_function_home(r->agent, outer, &home, &outer) != GLECMA_OK) {
    home = GLECMA_UNDEFINED;
  }
  return home;
}

static Flow story3_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle value = GLECMA_NO_HANDLE, env = GLECMA_NO_HANDLE, atom = GLECMA_NO_HANDLE, v = GLECMA_NO_HANDLE;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  uint32_t dst = UINT32_MAX;
  bool strict = (r->unit->flags & GLECMA_UNIT_STRICT) != 0;
  switch (in->opcode) {
  case GLECMA_OP_PushScope:
    p = push_scope(r, &r->unit->scopes[in->operands[0]], &result);
    break;
  case GLECMA_OP_PopScope:
    p = pop_scope(r, &result);
    break;
  case GLECMA_OP_CopyScope:
    p = copy_scope(r, &result);
    break;
  case GLECMA_OP_EnterWith:
    p = enter_with(r, SLOT(r, in->operands[1]), &result);
    break;
  case GLECMA_OP_CheckTdz: {
    if (SLOT(r, in->operands[0]) == GLECMA_UNINITIALIZED) {
      char name[96];
      name_text(r, (uint32_t)in->operands[1], name, sizeof(name));
      p = throw_row(r, GLECMA_ERROR_CODE_BEFORE_INITIALIZATION, name, &result);
    }
    break;
  }
  case GLECMA_OP_CheckHeritage: {
    // ClassDefinitionEvaluation steps 8 and 9 (clause 15.7.14): mode 0, the value of `extends` is null or a constructor;
    // mode 1, its `prototype` is an object or null.
    GLECMA_Value hv = SLOT(r, in->operands[0]);
    bool ok = glecma_value_is_null(hv) || (in->operands[1] == 0 ? glecma_value_is_constructor(r->agent, hv) : glecma_value_is_object(hv));
    if (!ok) {
      p = throw_row(r, in->operands[1] == 0 ? GLECMA_ERROR_CODE_HERITAGE_NOT_CONSTRUCTOR
                                           : GLECMA_ERROR_CODE_HERITAGE_BAD_PROTOTYPE, NULL, &result);
    }
    break;
  }
  case GLECMA_OP_BindThis:
    // BindThisValue (clause 9.1.1.3.1) after super(): the binding must still be in its dead zone.
    if (SLOT(r, in->operands[0]) != GLECMA_UNINITIALIZED) {
      p = throw_row(r, GLECMA_ERROR_CODE_SUPER_CALLED_TWICE, NULL, &result);
    }
    break;
  case GLECMA_OP_DerivedReturn: {
    // The value a derived constructor returns (clause 10.2.2 step 10): an object is the result, undefined is the binding
    // of `this` (the dead zone's marker while it is unbound), and any other value is kept, which is the TypeError. Nothing
    // is thrown here: the errors belong to the construct, after the body, so that no handler of the body sees them
    // (do_return).
    GLECMA_Value rv = SLOT(r, in->operands[1]);
    dst = (uint32_t)in->operands[0];
    s = glecma_handle_new(agent, glecma_value_is_undefined(rv) ? SLOT(r, in->operands[2]) : rv, &value, NULL);
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
    }
    break;
  }
  case GLECMA_OP_NewPrivateName: {
    // A private name is an identity made for each evaluation of a class (clause 15.7.14 step 6.a), described by its text.
    const GLECMA_UString * n = &r->unit->names[in->operands[1]];
    s = glecma_string_from_utf16(agent, n->units, n->length, &v, NULL);
    if (s == GLECMA_OK) {
      s = glecma_private_name_new(agent, v, &value, NULL);
    }
    dst = (uint32_t)in->operands[0];
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
    }
    break;
  }
  case GLECMA_OP_GetPrivate:
  case GLECMA_OP_SetPrivate:
  case GLECMA_OP_HasPrivate:
  case GLECMA_OP_AddPrivateField:
  case GLECMA_OP_AddPrivateMethod:
  case GLECMA_OP_AddPrivateAccessor:
  case GLECMA_OP_IntrinsicAddPrivateField:
  case GLECMA_OP_IntrinsicAddPrivateMethod:
  case GLECMA_OP_IntrinsicAddPrivateAccessor: {
    // The private element operations (clauses 7.3.26 to 7.3.31): Get (W, object, name), Set (object, name, value),
    // Has (W, object, name), Add (object, name, value) and AddAccessor (object, name, getter, setter).
    uint32_t op = in->opcode;
    op = op == GLECMA_OP_IntrinsicAddPrivateField ? (uint32_t)GLECMA_OP_AddPrivateField
        : op == GLECMA_OP_IntrinsicAddPrivateMethod ? (uint32_t)GLECMA_OP_AddPrivateMethod
        : op == GLECMA_OP_IntrinsicAddPrivateAccessor ? (uint32_t)GLECMA_OP_AddPrivateAccessor : op;
    const bool dst_first = op == GLECMA_OP_GetPrivate || op == GLECMA_OP_HasPrivate;
    const uint32_t at = dst_first ? 1u : 0u;
    GLECMA_Value ov = SLOT(r, in->operands[at]);
    if (!glecma_value_is_object(ov)) {
      // `#x in 1` is the `in` operator's TypeError; a private element of a primitive is no element (the wrapper has none).
      p = throw_row(r, op == GLECMA_OP_HasPrivate ? GLECMA_ERROR_CODE_IN_NON_OBJECT : GLECMA_ERROR_CODE_PRIVATE_MISSING,
          NULL, &result);
      break;
    }
    GLECMA_Handle obj, name;
    GLECMA_Handle a = GLECMA_NO_HANDLE, b = GLECMA_NO_HANDLE;
    s = glecma_handle_new(agent, ov, &obj, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[at + 1u]), &name, NULL);
    }
    if (s == GLECMA_OK && (op == GLECMA_OP_SetPrivate || op == GLECMA_OP_AddPrivateField || op == GLECMA_OP_AddPrivateMethod ||
                              op == GLECMA_OP_AddPrivateAccessor)) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[at + 2u]), &a, NULL);
    }
    if (s == GLECMA_OK && op == GLECMA_OP_AddPrivateAccessor) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[at + 3u]), &b, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      switch (op) {
      case GLECMA_OP_GetPrivate: s = glecma_private_get(agent, obj, name, &o, NULL); break;
      case GLECMA_OP_SetPrivate: s = glecma_private_set(agent, obj, name, a, &o, NULL); break;
      case GLECMA_OP_HasPrivate: {
        GLECMA_PrivateElement e;
        GLECMA_Value nv = GLECMA_UNDEFINED;
        (void)glecma_handle_get(agent, name, &nv);
        s = glecma_handle_new(agent, glecma_value_from_bool(glecma_private_element_find(agent, ov, nv, &e)), &value, NULL);
        break;
      }
      case GLECMA_OP_AddPrivateField:
        s = glecma_private_field_add(agent, GLECMA_NO_HANDLE, obj, name, a, &o, NULL);
        break;
      case GLECMA_OP_AddPrivateMethod:
        s = glecma_private_method_or_accessor_add(agent, GLECMA_NO_HANDLE, obj, name, GLECMA_PRIVATE_METHOD, a,
            GLECMA_NO_HANDLE, &o, NULL);
        break;
      default:
        s = glecma_private_method_or_accessor_add(agent, GLECMA_NO_HANDLE, obj, name, GLECMA_PRIVATE_ACCESSOR, a, b, &o, NULL);
        break;
      }
    }
    dst = dst_first ? (uint32_t)in->operands[0] : UINT32_MAX;
    if (op == GLECMA_OP_HasPrivate) {
      if (s != GLECMA_OK) {
        result = s;
        p = P_REFUSED;
      }
    } else {
      p = settle_outcome(r, pc, s, &o, &value, &result);
    }
    break;
  }
  case GLECMA_OP_SetHomeObject: {
    // A function made apart from DefineMethod (a private method) gets its home object here.
    GLECMA_Handle fn, home;
    s = glecma_handle_new(agent, SLOT(r, in->operands[0]), &fn, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[1]), &home, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_script_function_set_home(agent, fn, home, GLECMA_NO_HANDLE);
    }
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
    }
    break;
  }
  case GLECMA_OP_SetInstanceElements: {
    GLECMA_Handle fn, list;
    s = glecma_handle_new(agent, SLOT(r, in->operands[0]), &fn, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[1]), &list, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_islot_set(agent, fn, GLECMA_ISLOT_CLASS_ELEMENTS, list, NULL);
    }
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
    }
    break;
  }
  case GLECMA_OP_InitializeInstanceElements: {
    // The active function is the class constructor (an arrow function in a derived constructor, which calls super(), takes
    // the one it was made in); its list of elements, when it has one, is the routine's.
    GLECMA_Value fv = r->S[GLECMA_FRAME_FUNCTION], hv = GLECMA_UNDEFINED, ov = GLECMA_UNDEFINED, list = GLECMA_UNDEFINED;
    if (glecma_script_function_home(agent, fv, &hv, &ov) == GLECMA_OK && glecma_value_is_object(ov)) {
      fv = ov;
    }
    if (glecma_islot_get(agent, fv, GLECMA_ISLOT_CLASS_ELEMENTS, &list) && glecma_value_is_object(list)) {
      (void)glecma_scope_close(agent);
      GLECMA_Value av[2] = {SLOT(r, in->operands[0]), list};
      return operator_delegate(r, in, pc, GLECMA_ROUTINE_INITIALIZE_INSTANCE_ELEMENTS, av, 2, UINT32_MAX, refusals_before);
    }
    break;
  }
  case GLECMA_OP_GetSuperNamed:
  case GLECMA_OP_GetSuperKeyed:
  case GLECMA_OP_SetSuperNamed:
  case GLECMA_OP_SetSuperKeyed: {
    // A super reference (clauses 13.3.7.1, 6.2.5.5 and 6.2.5.6): the property is looked up on the base GetSuperBase read,
    // with `this` as the receiver, so that a getter or a setter found there sees it.
    const bool get = in->opcode == GLECMA_OP_GetSuperNamed || in->opcode == GLECMA_OP_GetSuperKeyed;
    const bool keyed = in->opcode == GLECMA_OP_GetSuperKeyed || in->opcode == GLECMA_OP_SetSuperKeyed;
    const uint32_t at = get ? 1 : 0; // `this`, the base and the key are together
    if (keyed && !key_slot_ready(r, (uint32_t)in->operands[at + 2], &p, &result)) {
      break;
    }
    if (!glecma_value_is_object(SLOT(r, in->operands[at + 1]))) {
      p = throw_row(r, GLECMA_ERROR_CODE_NULL_TO_OBJECT, NULL, &result); // a null prototype: ToObject of the base
      break;
    }
    GLECMA_Handle base, recv, key = GLECMA_NO_HANDLE;
    s = glecma_handle_new(agent, SLOT(r, in->operands[at + 1]), &base, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[at]), &recv, NULL);
    }
    if (s == GLECMA_OK) {
      if (keyed) {
        GLECMA_ConvStatus st = GLECMA_CONV_DONE;
        s = glecma_fast_to_property_key(agent, SLOT(r, in->operands[at + 2]), &key, &st, NULL);
        if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
          (void)glecma_scope_close(agent);
          return engine_limit(r, GLECMA_REASON_INTERNAL); // the compiler converts the key first
        }
      } else {
        s = name_atom(r, (uint32_t)in->operands[at + 2], &key);
      }
    }
    if (s == GLECMA_OK && !get) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[3]), &v, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      s = get ? glecma_obj_get(agent, base, key, recv, &o, NULL) : glecma_obj_set(agent, base, key, v, recv, &o, NULL);
    }
    refresh(r);
    dst = get ? (uint32_t)in->operands[0] : UINT32_MAX;
    if (s == GLECMA_OK && !get && o.completion == GLECMA_DONE && !o.boolean && strict) {
      p = throw_row(r, GLECMA_ERROR_CODE_CANNOT_ASSIGN_READ_ONLY, NULL, &result);
      break;
    }
    p = settle_outcome(r, pc, s, &o, &value, &result);
    break;
  }
  case GLECMA_OP_ThrowError: {
    // The instruction's code is the index of unit/errors.def, whose first five rows are the five the compiler
    // raises by name: each takes the name of the binding it concerns.
    char name[96];
    uint32_t code = (uint32_t)in->operands[0];
    name_text(r, (uint32_t)in->operands[1], name, sizeof(name));
    p = throw_row(r, glecma_error_code_of_name(code), name, &result);
    break;
  }
  case GLECMA_OP_LoadEnv:
  case GLECMA_OP_LoadEnvChecked:
  case GLECMA_OP_LoadEnvRaw:
  case GLECMA_OP_StoreEnv:
  case GLECMA_OP_StoreEnvChecked:
  case GLECMA_OP_InitEnv: {
    bool load = in->opcode == GLECMA_OP_LoadEnv || in->opcode == GLECMA_OP_LoadEnvChecked ||
        in->opcode == GLECMA_OP_LoadEnvRaw;
    uint32_t depth = (uint32_t)in->operands[load ? 1 : 0], index = (uint32_t)in->operands[load ? 2 : 1];
    s = env_at(r, depth, &env);
    if (s == GLECMA_OK && in->opcode == GLECMA_OP_LoadEnvRaw) {
      // The binding as it is, in its dead zone or not (what a derived constructor asks of its `this`).
      bool initialized = true;
      if (!glecma_env_slot_info(agent, env, index, &initialized, NULL)) {
        s = GLECMA_ERR_INTERNAL;
      }
      if (s == GLECMA_OK && !initialized) {
        SLOT(r, in->operands[0]) = GLECMA_UNINITIALIZED;
        break;
      }
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK && load) {
      s = glecma_env_slot_get(agent, env, index, &o, NULL);
      dst = (uint32_t)in->operands[0];
    } else if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[2]), &v, NULL);
      bool initialized = true;
      if (s == GLECMA_OK && in->opcode == GLECMA_OP_InitEnv) {
        (void)glecma_env_slot_info(agent, env, index, &initialized, NULL);
      }
      if (s == GLECMA_OK) {
        s = initialized ? glecma_env_slot_set(agent, env, index, v, true, &o, NULL)
                        : glecma_env_slot_initialize(agent, env, index, v, &o, NULL);
      }
    }
    refresh(r);
    p = settle_outcome(r, pc, s, &o, &value, &result);
    break;
  }
  case GLECMA_OP_DeclareEval: {
    bool declined = false;
    p = declare_eval(r, &r->unit->scopes[in->operands[0]], &result, &declined);
    if (declined) {
      return broken_step(r);
    }
    break;
  }
  case GLECMA_OP_VarEnv: {
    GLECMA_Handle current = GLECMA_NO_HANDLE;
    bool global = false;
    if (glecma_value_is_env(agent, r->S[GLECMA_FRAME_ENVIRONMENT], NULL)) {
      s = glecma_handle_new(agent, r->S[GLECMA_FRAME_ENVIRONMENT], &current, NULL);
    }
    if (s == GLECMA_OK) {
      s = variable_environment(r, current, &value, &global);
    }
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
      break;
    }
    dst = (uint32_t)in->operands[0];
    break;
  }
  case GLECMA_OP_BindThisByName:
    p = bind_this_by_name(r, (uint32_t)in->operands[0], &result);
    break;
  case GLECMA_OP_DeclareGlobals: {
    bool declined = false;
    p = declare_globals(r, &r->unit->scopes[in->operands[0]], pc, &result, &declined);
    if (declined) {
      return broken_step(r);
    }
    break;
  }
  case GLECMA_OP_LoadGlobal:
  case GLECMA_OP_LoadGlobalForTypeof:
  case GLECMA_OP_StoreGlobal:
  case GLECMA_OP_CheckGlobalBinding:
  case GLECMA_OP_InitGlobal:
  case GLECMA_OP_DeleteGlobal: {
    bool load = in->opcode == GLECMA_OP_LoadGlobal || in->opcode == GLECMA_OP_LoadGlobalForTypeof;
    bool del = in->opcode == GLECMA_OP_DeleteGlobal;
    uint32_t name = (uint32_t)in->operands[(load || del || in->opcode == GLECMA_OP_CheckGlobalBinding) ? 1 : 0];
    s = global_env(r, &env);
    if (s == GLECMA_OK) {
      s = name_atom(r, name, &atom);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK && (in->opcode == GLECMA_OP_StoreGlobal || in->opcode == GLECMA_OP_InitGlobal)) {
      s = glecma_handle_new(agent, SLOT(r, in->operands[1]), &v, NULL);
    }
    if (s == GLECMA_OK) {
      if (in->opcode == GLECMA_OP_LoadGlobalForTypeof) {
        s = glecma_env_has_binding(agent, env, atom, &o, NULL);
        if (s == GLECMA_OK && o.completion == GLECMA_DONE) {
          if (!o.boolean) {
            s = outcome_word(agent, &o, GLECMA_UNDEFINED, &value);
            dst = (uint32_t)in->operands[0];
            p = s == GLECMA_OK ? P_DONE : P_REFUSED;
            result = s;
            break;
          }
          s = glecma_outcome_prepare(agent, &o, NULL);
          if (s == GLECMA_OK) {
            s = glecma_env_get_binding_value(agent, env, atom, false, &o, NULL);
          }
        } else if (s == GLECMA_OK) {
          return broken_step(r);
        }
      } else if (in->opcode == GLECMA_OP_LoadGlobal) {
        // GetValue of an unresolvable reference is a ReferenceError in sloppy code too: the binding value is read
        // as a strict read, which throws where the object record has no such property.
        s = glecma_env_get_binding_value(agent, env, atom, true, &o, NULL);
        if (s == GLECMA_OK && o.completion == GLECMA_THREW &&
            glecma_error_code(agent, glecma_agent_root(agent, GLECMA_ROOT_PENDING_EXCEPTION)) ==
                GLECMA_ERROR_CODE_BINDING_MISSING) {
          // The error the environment raised names no binding; the one a read raises names it.
          (void)glecma_agent_set_root(agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
          char text[96];
          name_text(r, name, text, sizeof(text));
          s = glecma_throw_code(agent, &o, GLECMA_ERROR_CODE_NOT_DEFINED, text, NULL);
        }
      } else if (in->opcode == GLECMA_OP_CheckGlobalBinding) {
        s = glecma_env_has_binding(agent, env, atom, &o, NULL);
        if (s == GLECMA_OK && o.completion == GLECMA_DONE) {
          s = outcome_word(agent, &o, glecma_value_from_bool(o.boolean), &value);
          p = s == GLECMA_OK ? P_DONE : P_REFUSED;
          result = s;
          dst = (uint32_t)in->operands[0];
          break;
        } else if (s == GLECMA_OK) {
          return broken_step(r);
        }
      } else if (in->opcode == GLECMA_OP_StoreGlobal) {
        s = glecma_env_set_mutable_binding(agent, env, atom, v, strict, &o, NULL);
      } else if (in->opcode == GLECMA_OP_InitGlobal) {
        s = glecma_env_initialize_binding(agent, env, atom, v, &o, NULL);
      } else {
        s = glecma_env_delete_binding(agent, env, atom, &o, NULL);
      }
    }
    refresh(r);
    dst = (load || del) ? (uint32_t)in->operands[0] : UINT32_MAX;
    if (del && s == GLECMA_OK && o.completion == GLECMA_DONE) {
      s = outcome_word(agent, &o, glecma_value_from_bool(o.boolean), &value);
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      result = s;
      break;
    }
    p = settle_outcome(r, pc, s, &o, &value, &result);
    break;
  }
  case GLECMA_OP_CreateClosure: {
    bool declined = false;
    dst = (uint32_t)in->operands[0];
    p = create_closure(r, (uint32_t)in->operands[1], &value, &result, &declined);
    if (declined) {
      return broken_step(r);
    }
    break;
  }
  case GLECMA_OP_CreateClass: {
    // ClassDefinitionEvaluation steps 14 to 20 (clause 15.7.14): the constructor from the constant, its `name`, then
    // the prototype object (with `constructor`) and F's own `prototype`, in the order the clause defines them.
    bool declined = false;
    dst = (uint32_t)in->operands[0];
    p = create_closure(r, (uint32_t)in->operands[1], &value, &result, &declined);
    if (declined) {
      return broken_step(r);
    }
    if (p != P_DONE) {
      break;
    }
    const uint32_t base = (uint32_t)in->operands[2];
    if (!key_slot_ready(r, base + 2u, &p, &result)) {
      break;
    }
    GLECMA_Handle parent = GLECMA_NO_HANDLE, super_ctor = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE, name = GLECMA_NO_HANDLE,
        proto = GLECMA_NO_HANDLE;
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    GLECMA_ConvStatus st = GLECMA_CONV_DONE;
    GLECMA_Value pv = SLOT(r, base);
    if (glecma_value_is_undefined(pv)) {
      s = realm_intrinsic(r, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &parent);
    } else if (!glecma_value_is_null(pv)) {
      s = glecma_handle_new(agent, pv, &parent, NULL);
    }
    if (s == GLECMA_OK && !glecma_value_is_undefined(SLOT(r, base + 1u))) {
      s = glecma_handle_new(agent, SLOT(r, base + 1u), &super_ctor, NULL);
      if (s == GLECMA_OK) {
        bool changed = false;
        s = glecma_object_set_prototype(agent, value, super_ctor, &changed, NULL);
      }
    }
    if (s == GLECMA_OK) {
      s = glecma_fast_to_property_key(agent, SLOT(r, base + 2u), &key, &st, NULL);
    }
    if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
      return broken_step(r);
    }
    if (s == GLECMA_OK) {
      s = function_name_from_key(r, key, NULL, &name, &failure, &p, &result);
    }
    if (s == GLECMA_OK && p != P_DONE) {
      break;
    }
    if (s == GLECMA_OK) {
      s = define_named_data(r, value, "name", name, false, false, true);
    }
    if (s == GLECMA_OK) {
      s = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, parent, &proto, NULL);
    }
    if (s == GLECMA_OK) {
      s = define_named_data(r, proto, "constructor", value, true, false, true);
    }
    if (s == GLECMA_OK) {
      s = define_named_data(r, value, "prototype", proto, false, false, false);
    }
    if (s == GLECMA_OK) {
      s = glecma_script_function_set_home(agent, value, proto, GLECMA_NO_HANDLE);
    }
    r->S = grcore_stack_slots(r->stack, r->frame);
    if (s != GLECMA_OK) {
      p = text_refused(r, s, &failure, &result);
    }
    break;
  }
  case GLECMA_OP_LoadConst: {
    uint32_t k = (uint32_t)in->operands[1];
    const GLECMA_Constant * c = &r->unit->constants[k];
    dst = (uint32_t)in->operands[0];
    if (c->type == GLECMA_CONSTANT_STRING) {
      GLECMA_Value rv = r->S[GLECMA_FRAME_UNIT_RECORD];
      if (!glecma_value_is_undefined(rv)) {
        GLECMA_Handle record;
        s = glecma_handle_new(agent, rv, &record, NULL);
        if (s == GLECMA_OK) {
          s = glecma_unit_record_string(agent, record, k, &value, NULL);
        }
      } else {
        s = glecma_string_from_utf16(agent, c->u.string.units, c->u.string.length, &value, NULL);
      }
    } else if (c->type == GLECMA_CONSTANT_BIGINT) {
      s = glecma_bigint_from_limbs(agent, c->u.bigint.negative != 0, c->u.bigint.words, c->u.bigint.count, &value,
          NULL);
    } else {
      return broken_step(r);
    }
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
    }
    break;
  }
  case GLECMA_OP_CreateUnmappedArguments:
  case GLECMA_OP_CreateMappedArguments: {
    // An arguments object of the function's actual arguments (clauses 10.4.4.6 and 10.4.4.7): the argument list is
    // in the slot after the parameters. A mapped object aliases the parameters, which live in the first slots of
    // the function's environment. An unmapped object's `callee` is the accessor %ThrowTypeError% is both halves of.
    // Both have an @@iterator that is %Array.prototype.values%.
    bool mapped_object = in->opcode == GLECMA_OP_CreateMappedArguments;
    uint32_t count = glecma_frame_argument_count(r->S[GLECMA_FRAME_ARGUMENTS]);
    uint32_t mapped_count = count < r->unit->param_count ? count : r->unit->param_count;
    bool few[256];
    bool * mapped = few;
    GLECMA_Handle object_proto, obj, num;
    dst = (uint32_t)in->operands[0];
    if (mapped_object && mapped_count > 256) {
      mapped = gcu_allocator_malloc(agent->allocator, mapped_count * sizeof(*mapped));
      if (mapped == NULL) {
        (void)glecma_scope_close(agent);
        return end_out_of_memory(r);
      }
    }
    s = realm_intrinsic(r, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &object_proto);
    if (s == GLECMA_OK && mapped_object) {
      GLECMA_Handle fenv;
      s = env_at(r, 0, &fenv);
      for (uint32_t i = 0; i < mapped_count && s == GLECMA_OK; i++) {
        // A scope for each: the list may be longer than one scope holds handles.
        s = glecma_scope_open(agent, NULL);
        if (s != GLECMA_OK) {
          break;
        }
        do {
          // A parameter name repeated later in the list names an earlier position that is not mapped; the
          // compiler gave that position a hidden name, which begins with a zero unit.
          GLECMA_Handle name;
          GLECMA_Value nv = GLECMA_UNDEFINED;
          s = glecma_env_slot_name(agent, fenv, i, &name, NULL);
          if (s == GLECMA_OK) {
            (void)glecma_handle_get(agent, name, &nv);
            mapped[i] = !(glecma_string_value_length(nv) > 0 && glecma_string_value_unit_at(nv, 0) == 0);
          }
        } while (0);
        (void)glecma_scope_close(agent);
      }
      if (s == GLECMA_OK) {
        s = glecma_mapped_arguments_new(agent, fenv, mapped_count, mapped, object_proto, &obj, NULL);
      }
      if (mapped != few) {
        gcu_allocator_free(agent->allocator, mapped);
      }
    } else if (s == GLECMA_OK) {
      s = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, object_proto, &obj, NULL);
    }
    for (uint32_t i = 0; i < count && s == GLECMA_OK; i++) {
      // A scope for each argument: a call may give far more arguments than one scope holds handles.
      GLECMA_Handle key, element;
      uint32_t have = 0;
      s = glecma_scope_open(agent, NULL);
      if (s != GLECMA_OK) {
        break;
      }
      refresh(r);
      const GLECMA_Value * words = glecma_slots_value_words(SLOT(r, r->unit->param_count), &have);
      s = glecma_key_from_uint64(agent, i, &key, NULL);
      if (s == GLECMA_OK) {
        s = glecma_handle_new(agent, i < have ? words[i] : GLECMA_UNDEFINED, &element, NULL);
      }
      if (s == GLECMA_OK) {
        s = define_data(r, obj, key, element, true, true, true);
      }
      (void)glecma_scope_close(agent);
    }
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, glecma_number((double)count), &num, NULL);
    }
    if (s == GLECMA_OK) {
      s = define_named_data(r, obj, "length", num, true, false, true);
    }
    if (s == GLECMA_OK) {
      GLECMA_Handle realm;
      s = glecma_realm_current(agent, &realm, NULL);
      if (s == GLECMA_OK) {
        s = glecma_interp_define_arguments_iterator(agent, realm, obj);
      }
    }
    if (s == GLECMA_OK && mapped_object) {
      GLECMA_Handle callee;
      refresh(r);
      s = glecma_handle_new(agent, r->S[GLECMA_FRAME_FUNCTION], &callee, NULL);
      if (s == GLECMA_OK) {
        s = define_named_data(r, obj, "callee", callee, true, false, true);
      }
    } else if (s == GLECMA_OK) {
      GLECMA_Handle thrower, key;
      // The mark Object.prototype.toString knows an arguments object by (clause 20.1.3.6 step 7): an unmapped one is
      // an ordinary object otherwise.
      GLECMA_Handle mark;
      s = glecma_handle_new(agent, GLECMA_TRUE, &mark, NULL);
      if (s == GLECMA_OK) {
        s = glecma_islot_set(agent, obj, GLECMA_ISLOT_PARAMETER_MAP, mark, NULL);
      }
      if (s == GLECMA_OK) {
        s = realm_intrinsic(r, GLECMA_INTRINSIC_THROW_TYPE_ERROR, &thrower);
      }
      if (s == GLECMA_OK) {
        s = glecma_key_from_latin1(agent, (const uint8_t *)"callee", 6, &key, NULL);
      }
      if (s == GLECMA_OK) {
        GLECMA_PropertyDescriptor d = {GLECMA_DESC_GET | GLECMA_DESC_SET | GLECMA_DESC_ENUMERABLE |
                                           GLECMA_DESC_CONFIGURABLE,
            false, false, false, GLECMA_NO_HANDLE, thrower, thrower};
        bool ok = false;
        s = glecma_object_define_own_property(agent, obj, key, &d, &ok, NULL);
        if (s == GLECMA_OK && !ok) {
          s = GLECMA_ERR_INTERNAL;
        }
      }
    }
    value = obj;
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
    }
    break;
  }
  default:
    return broken_step(r);
  }
  if (p == P_REFUSED && result == GLECMA_OK) {
    result = s != GLECMA_OK ? s : GLECMA_ERR_INTERNAL;
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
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
#include "interp/intrinsic.inc"

/* KernelCall (status RAW_W, result W, kernel ID, args RANGE, COUNT): script-free work the kernel list names. The
 * operands go to the kernel in handles, the status lands in the raw slot as a plain number and the result in the
 * value slot; a refusal for memory is the allocation poll's retry of the whole instruction, nothing written. */
#define KERNEL_ARGS_MAX 8u

/* Runs a kernel over operands already in handles, and what it answered as an instruction's end: the value in `*value`
 * (an undefined handle for a kernel that answers none), the refusal in `*result`. The fuel the run has not flushed is
 * flushed first, so the kernel's polls charge what the instruction has used. */
static Performed kernel_perform(Run * r, const GLECMA_KernelInfo * info, GLECMA_Handle * args, uint32_t argc,
    GLECMA_Handle * value, GLECMA_Result * result, GLECMA_KernelStatus * status) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_KernelCall call = {agent, args, argc, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
  flush_fuel(r);
  const GRCORE_Group * group = grcore_context_group(agent->context);
  const uint64_t group_refusals = grcore_group_memory_refusals(group);
  *status = info->fn(&call);
  *value = call.result;
  Performed p = P_DONE;
  switch (*status) {
  case GLECMA_KSTATUS_DONE:
  case GLECMA_KSTATUS_MORE:
  case GLECMA_KSTATUS_NOT_APPLICABLE:
    if (*value == GLECMA_NO_HANDLE) {
      const GLECMA_Result made = glecma_handle_new(agent, GLECMA_UNDEFINED, value, NULL);
      if (made != GLECMA_OK) {
        p = P_REFUSED;
        *result = made;
      }
    }
    break;
  case GLECMA_KSTATUS_THREW:
    p = P_THREW;
    break;
  case GLECMA_KSTATUS_RETRY_MEMORY:
    p = P_REFUSED;
    *result = call.failure;
    // Another agent's refusal may be counted here too. Then a refusal that was the machine's is tried once more.
    r->group_refused = grcore_group_memory_refusals(group) != group_refusals;
    break;
  case GLECMA_KSTATUS_UNWIND:
    p = P_UNWOUND;
    break;
  default:
    p = P_REFUSED;
    *result = GLECMA_ERR_INTERNAL;
    break;
  }
  r->S = grcore_stack_slots(r->stack, r->frame);
  return p;
}

/* DirectEval: PerformEval with strictCaller and direct true (clause 19.2.1.1), the callee being this realm's %eval%. A
 * String is read, compiled and run as a function of this frame's environment, `this` and new.target; anything else is
 * the result. */
static Flow direct_eval_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle args[6] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE,
      GLECMA_NO_HANDLE};
  GLECMA_Handle value = GLECMA_NO_HANDLE, list = GLECMA_NO_HANDLE, active = GLECMA_NO_HANDLE, none = GLECMA_NO_HANDLE;
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  GLECMA_KernelStatus status = GLECMA_KSTATUS_DONE;
  uint32_t dst = (uint32_t)in->operands[0];
  GLECMA_Value x = SLOT(r, in->operands[1]);
  s = glecma_handle_new(agent, x, &args[0], NULL);
  if (s == GLECMA_OK && (in->operands[3] & 1) != 0) {
    /* A spread call's argument list: its first element, or undefined. */
    GLECMA_Handle array = args[0];
    p = kernel_perform(r, glecma_kernel_info(KERNEL_ID_args_from_array), &array, 1, &list, &result, &status);
    if (p != P_DONE) {
      return finish_op(r, in, pc, p, value, result, UINT32_MAX, refusals_before);
    }
    x = GLECMA_UNDEFINED;
    uint32_t length = 0;
    s = glecma_slots_length(agent, list, &length);
    if (s == GLECMA_OK && length != 0) {
      s = glecma_slots_get(agent, list, 0, &x);
    }
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, x, &args[0], NULL);
    }
  }
  if (s == GLECMA_OK) {
    (void)glecma_handle_get(agent, args[0], &x);
    if (!glecma_value_is_string(x)) {
      return finish_op(r, in, pc, P_DONE, args[0], GLECMA_OK, dst, refusals_before);
    }
  }
  const GLECMA_UString * site = &r->unit->constants[in->operands[2]].u.string;
  bool field_initializer = false;
  if (s == GLECMA_OK) {
    s = glecma_string_from_utf16(agent, site->units, site->length, &args[1], NULL);
  }
  refresh(r);
  if (s == GLECMA_OK) {
    s = glecma_value_is_env(agent, r->S[GLECMA_FRAME_ENVIRONMENT], NULL)
        ? glecma_handle_new(agent, r->S[GLECMA_FRAME_ENVIRONMENT], &args[2], NULL)
        : glecma_handle_new(agent, GLECMA_UNDEFINED, &args[2], NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, r->S[GLECMA_FRAME_THIS], &args[3], NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, r->S[GLECMA_FRAME_NEW_TARGET], &args[4], NULL);
  }
  if (s == GLECMA_OK) {
    /* The function whose `super` and `arguments` the code reads: an arrow's or an eval's is the one around it. */
    GLECMA_Value cf = r->S[GLECMA_FRAME_FUNCTION], home = GLECMA_UNDEFINED, outer = GLECMA_UNDEFINED;
    if (glecma_value_is_object(cf) && glecma_script_function_home(agent, cf, &home, &outer) == GLECMA_OK) {
      s = glecma_handle_new(agent, glecma_value_is_object(outer) ? outer : cf, &active, NULL);
    }
  }
  if (s == GLECMA_OK && active != GLECMA_NO_HANDLE && site->length != 0 &&
      (site->units[0] & GLECMA_CONTEXT_FIELD_INITIALIZER) != 0) {
    GLECMA_Handle evaluation, record;
    GLECMA_Unit * unit = NULL;
    if (!call_unit(r, active, &evaluation, &record, &unit, &p, &result)) {
      return finish_op(r, in, pc, p, value, result, UINT32_MAX, refusals_before);
    }
    field_initializer = unit->kind == GLECMA_FNKIND_FIELD_INITIALIZER;
  }
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, glecma_value_from_bool(field_initializer), &args[5], NULL);
  }
  if (s != GLECMA_OK) {
    return finish_op(r, in, pc, P_REFUSED, value, s, UINT32_MAX, refusals_before);
  }
  refresh(r);
  save_op(r, pc, 0);
  GLECMA_Handle function = GLECMA_NO_HANDLE;
  p = kernel_perform(r, glecma_kernel_info(KERNEL_ID_direct_eval_source), args, 6, &function, &result, &status);
  if (p == P_DONE) {
    s = active != GLECMA_NO_HANDLE
        ? glecma_script_function_set_home(agent, function, GLECMA_NO_HANDLE, active)
        : GLECMA_OK;
    if (s == GLECMA_OK) {
      s = glecma_slots_new(agent, 0, &list, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, GLECMA_UNDEFINED, &none, NULL);
    }
    if (s != GLECMA_OK) {
      p = P_REFUSED;
      result = s;
    } else {
      refresh(r);
      r->tail_call = false;
      p = perform_call(r, function, none, list, GLECMA_ROUTINE_NONE, 0, &value, &result);
    }
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
}

static Flow kernel_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  const GLECMA_KernelInfo * info = glecma_kernel_lookup(agent, (uint32_t)in->operands[2]);
  uint32_t argc = (uint32_t)in->operands[4];
  if (info == NULL || info->fn == NULL || argc != info->arity || argc > KERNEL_ARGS_MAX) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle args[KERNEL_ARGS_MAX];
  for (uint32_t i = 0; i < argc && s == GLECMA_OK; i++) {
    s = glecma_handle_new(agent, SLOT(r, in->operands[3] + i), &args[i], NULL);
  }
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  GLECMA_KernelStatus status = GLECMA_KSTATUS_DONE;
  if (s != GLECMA_OK) {
    p = P_REFUSED;
    result = s;
  } else {
    p = kernel_perform(r, info, args, argc, &value, &result, &status);
  }
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (p == P_DONE) {
    SLOT(r, in->operands[0]) = (GLECMA_Value)status;
  }
  return finish_op(r, in, pc, p, value, result, (uint32_t)in->operands[1], refusals_before);
}

#include "interp/story5.inc"
#include "interp/coroutine.inc"
#include "interp/fastops.inc"

/* The actions a break patch puts before the instruction it overwrote: the probe patch's count, the break patch's
 * poll. They are done once for an arrival, and the instruction then runs from the shared stream. */
static Flow break_hooks(Run * r, uint32_t pc, uint32_t stp) {
  if ((stp & STEP_BROKE) == 0) {
    const uint32_t kinds = glecma_seam_kinds(r->agent->seam, r->unit, pc);
    if ((kinds & GLECMA_PATCH_PROBE) != 0) {
      glecma_seam_probe_hit(r->agent->seam, r->unit, pc);
    }
    if ((kinds & GLECMA_PATCH_BREAK) != 0) {
      Flow f = take_poll_flag(r, GLECMA_POLLED_BREAK, STEP_BROKE);
      if (f != F_NEXT) {
        return f;
      }
    }
    r->S[GLECMA_FRAME_OPERATION] |= (uint64_t)STEP_BROKE << 32;
  }
  return F_NEXT;
}

static Flow step_frame(Run * r) {
  const uint8_t * code = r->code;
again:;
  uint64_t op = r->S[GLECMA_FRAME_OPERATION];
  uint32_t pc = glecma_frame_operation_offset(op);
  uint32_t stp = glecma_frame_operation_step(op);
  bool polled = (stp & STEP_POLLED) != 0;
  if ((stp & STEP_RESUMED) != 0) {
    // A resumption passes the unit's entry poll, at the instruction it goes on with.
    if (!polled) {
      Flow f = take_poll(r, GLECMA_POLLED_ENTRY);
      if (f != F_NEXT) {
        return f;
      }
    }
    save_op(r, pc, 0);
    stp = 0;
    polled = false;
  }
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
  decode_fast(code, pc, &in);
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
  case GLECMA_OP_Break: {
    // A break instruction patched over the start of an instruction in this context's copy of the stream: the tool's
    // actions first, then the instruction the patch overwrote, read from the shared stream.
    Flow f = break_hooks(r, pc, stp);
    if (f != F_NEXT) {
      return f;
    }
    code = r->unit->bytes;
    goto again;
  }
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
      return story3_op(r, &in, pc); // a string or a BigInt is a heap object
    }
    double d;
    memcpy(&d, &k->u.number_bits, sizeof(d));
    SLOT(r, in.operands[0]) = glecma_number(d);
    break;
  }
  case GLECMA_OP_LoadUninitialized: SLOT(r, in.operands[0]) = GLECMA_UNINITIALIZED; break;
  case GLECMA_OP_LoadNewTarget: SLOT(r, in.operands[0]) = r->S[GLECMA_FRAME_NEW_TARGET]; break;
  case GLECMA_OP_LoadCallee: SLOT(r, in.operands[0]) = r->S[GLECMA_FRAME_FUNCTION]; break;
  case GLECMA_OP_LoadHomeObject: SLOT(r, in.operands[0]) = active_home_object(r); break;
  case GLECMA_OP_GetSuperBase: {
    const GLECMA_Value home = active_home_object(r);
    if (!glecma_value_is_object(home)) {
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    SLOT(r, in.operands[0]) = glecma_object_prototype_word(home);
    break;
  }
  case GLECMA_OP_Debugger:
    break; // no debugger is attached to this loop: the instruction is the place a later one stops
  case GLECMA_OP_Jump:
  case GLECMA_OP_JumpLoop:
    next = (uint32_t)((int64_t)pc + in.operands[0]);
    break;
  case GLECMA_OP_JumpIfTrue:
  case GLECMA_OP_JumpIfFalse: {
    bool known;
    bool t = truthy(r->agent, SLOT(r, in.operands[0]), &known);
    if (!known) {
      return invariant_failed(r);
    }
    if (t == (in.opcode == GLECMA_OP_JumpIfTrue)) {
      next = (uint32_t)((int64_t)pc + in.operands[2]);
    }
    break;
  }
  case GLECMA_OP_JumpIfNotEval: {
    const uint64_t refusals = grcore_context_memory_refusals(r->context);
    bool eval = false;
    const GLECMA_Result asked = is_realm_eval(r, (uint32_t)in.operands[0], &eval);
    if (asked != GLECMA_OK) {
      save_op(r, pc, 0);
      return allocation_refused(r, asked, refusals);
    }
    if (!eval) {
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
  case GLECMA_OP_Switch: {
    // A table of forward offsets indexed by a raw slot; an index past the table falls through.
    const GLECMA_Constant * table = &r->unit->constants[in.operands[1]];
    uint64_t index = SLOT(r, in.operands[0]);
    if (index < table->u.table.count) {
      next = table->u.table.targets[index];
    }
    break;
  }
  case GLECMA_OP_KernelCall:
    return kernel_op(r, &in, pc);
  case GLECMA_OP_Return:
    r->fuel += info->cost;
    return do_return(r, SLOT(r, in.operands[0]));
  case GLECMA_OP_Throw:
  case GLECMA_OP_Rethrow:
    // A throw point, not work: the poll in begin_throw is the instruction's whole cost, so no fuel is charged. A
    // throw statement starts a new site; a rethrow carries the exception's own.
    if (in.opcode == GLECMA_OP_Throw) {
      r->in->site.set = false;
    }
    (void)glecma_agent_set_root(r->agent, GLECMA_ROOT_PENDING_EXCEPTION, SLOT(r, in.operands[0]));
    r->instr++;
    return begin_throw(r, pc);
  case GLECMA_OP_Add: case GLECMA_OP_Sub: case GLECMA_OP_Mul: case GLECMA_OP_Div: case GLECMA_OP_Mod:
  case GLECMA_OP_ShiftLeft: case GLECMA_OP_ShiftRight: case GLECMA_OP_BitAnd: case GLECMA_OP_BitOr:
  case GLECMA_OP_BitXor: case GLECMA_OP_AddImm: case GLECMA_OP_SubImm: case GLECMA_OP_MulImm:
  case GLECMA_OP_BitAndImm: case GLECMA_OP_BitOrImm: case GLECMA_OP_ShiftLeftImm: case GLECMA_OP_ShiftRightImm:
  case GLECMA_OP_Exp: case GLECMA_OP_ShiftRightUnsigned:
  case GLECMA_OP_LessThan: case GLECMA_OP_GreaterThan: case GLECMA_OP_LessEqual: case GLECMA_OP_GreaterEqual:
  case GLECMA_OP_Equal: case GLECMA_OP_NotEqual: case GLECMA_OP_StrictEqual: case GLECMA_OP_StrictNotEqual:
  case GLECMA_OP_LessThanImm: case GLECMA_OP_StrictEqualImm: {
    Flow f = arith(r, &in, pc);
    if (f != F_NEXT) {
      return f;
    }
    break;
  }
  case GLECMA_OP_GetNamed:
    if (fast_get_named(r, &in)) {
      break;
    }
    return object_op(r, &in, pc);
  case GLECMA_OP_SetNamed: {
    Flow f = F_NEXT;
    if (!fast_set_named(r, &in, pc, &f)) {
      return object_op(r, &in, pc);
    }
    if (f != F_NEXT) {
      return f;
    }
    break;
  }
  case GLECMA_OP_NewObject:
  case GLECMA_OP_NewArray:
  case GLECMA_OP_ArrayPush:
  case GLECMA_OP_ArrayHole:
    return object_op(r, &in, pc);
  case GLECMA_OP_Call:
  case GLECMA_OP_CallWithThis: {
    Flow f = F_NEXT;
    if (!fast_call(r, &in, pc, &f)) {
      return object_op(r, &in, pc);
    }
    return f;
  }
  case GLECMA_OP_Construct:
  case GLECMA_OP_CallSpread:
  case GLECMA_OP_ConstructSpread:
  case GLECMA_OP_SuperCall:
  case GLECMA_OP_SuperCallSpread:
  case GLECMA_OP_TailCall:
  case GLECMA_OP_TailCallWithThis:
  case GLECMA_OP_TailCallSpread:
  case GLECMA_OP_IntrinsicConstruct:
  case GLECMA_OP_IntrinsicConstructWithPrototype:
    return object_op(r, &in, pc);
  case GLECMA_OP_PushScope: case GLECMA_OP_PopScope: case GLECMA_OP_CopyScope: case GLECMA_OP_CheckTdz:
  case GLECMA_OP_BindThis: case GLECMA_OP_DerivedReturn: case GLECMA_OP_CheckHeritage:
  case GLECMA_OP_GetSuperNamed: case GLECMA_OP_GetSuperKeyed: case GLECMA_OP_SetSuperNamed: case GLECMA_OP_SetSuperKeyed:
  case GLECMA_OP_NewPrivateName: case GLECMA_OP_GetPrivate: case GLECMA_OP_SetPrivate: case GLECMA_OP_HasPrivate:
  case GLECMA_OP_AddPrivateField: case GLECMA_OP_AddPrivateMethod: case GLECMA_OP_AddPrivateAccessor:
  case GLECMA_OP_IntrinsicAddPrivateField: case GLECMA_OP_IntrinsicAddPrivateMethod: case GLECMA_OP_IntrinsicAddPrivateAccessor:
  case GLECMA_OP_SetHomeObject: case GLECMA_OP_SetInstanceElements: case GLECMA_OP_InitializeInstanceElements:
  case GLECMA_OP_ThrowError: case GLECMA_OP_LoadEnv: case GLECMA_OP_LoadEnvChecked: case GLECMA_OP_LoadEnvRaw: case GLECMA_OP_StoreEnv:
  case GLECMA_OP_StoreEnvChecked: case GLECMA_OP_InitEnv: case GLECMA_OP_DeclareGlobals:
  case GLECMA_OP_CheckGlobalBinding:
  case GLECMA_OP_InitGlobal: case GLECMA_OP_DeleteGlobal: case GLECMA_OP_CreateClosure: case GLECMA_OP_CreateClass:
  case GLECMA_OP_CreateUnmappedArguments: case GLECMA_OP_CreateMappedArguments:
  case GLECMA_OP_EnterWith: case GLECMA_OP_DeclareEval: case GLECMA_OP_VarEnv: case GLECMA_OP_BindThisByName:
    return story3_op(r, &in, pc);
  case GLECMA_OP_LoadGlobal: case GLECMA_OP_LoadGlobalForTypeof:
    if (fast_load_global(r, &in)) {
      break;
    }
    return story3_op(r, &in, pc);
  case GLECMA_OP_StoreGlobal:
    if (fast_store_global(r, &in)) {
      break;
    }
    return story3_op(r, &in, pc);
  case GLECMA_OP_DirectEval:
    return direct_eval_op(r, &in, pc);
  case GLECMA_OP_ResolveName: case GLECMA_OP_LoadName: case GLECMA_OP_LoadNameForTypeof: case GLECMA_OP_DeleteName:
  case GLECMA_OP_LoadResolved: case GLECMA_OP_StoreResolved: case GLECMA_OP_LoadNameForCall:
    return name_op(r, &in, pc);
  case GLECMA_OP_LogicalNot: case GLECMA_OP_TypeOf: case GLECMA_OP_Negate: case GLECMA_OP_BitNot:
  case GLECMA_OP_Increment: case GLECMA_OP_Decrement: case GLECMA_OP_ToNumber: case GLECMA_OP_ToNumeric:
  case GLECMA_OP_ToString: case GLECMA_OP_ToPropertyKey:
    if (unary_fast(r, &in)) {
      break;
    }
    return unary_op(r, &in, pc);
  case GLECMA_OP_GetKeyed:
    if (fast_get_keyed(r, &in)) {
      break;
    }
    return property_op(r, &in, pc);
  case GLECMA_OP_SetKeyed: {
    Flow f = F_NEXT;
    if (!fast_set_keyed(r, &in, pc, &f)) {
      return property_op(r, &in, pc);
    }
    if (f != F_NEXT) {
      return f;
    }
    break;
  }
  case GLECMA_OP_RequireObjectCoercible:
  case GLECMA_OP_DefineKeyed: case GLECMA_OP_DeleteKeyed:
  case GLECMA_OP_DefineNamed: case GLECMA_OP_DeleteNamed: case GLECMA_OP_In: case GLECMA_OP_SetPrototype:
  case GLECMA_OP_CopyDataProperties:
    return property_op(r, &in, pc);
  case GLECMA_OP_InstanceOf: {
    // InstanceofOperator (clause 13.10.2): @@hasInstance and the prototype chain are script-visible, so the image's
    // routine does it all.
    GLECMA_Value av[2] = {SLOT(r, in.operands[1]), SLOT(r, in.operands[2])};
    return operator_delegate(r, &in, pc, GLECMA_ROUTINE_INSTANCE_OF, av, 2, (uint32_t)in.operands[0],
        grcore_context_memory_refusals(r->context));
  }
  case GLECMA_OP_GetIterator: {
    GLECMA_Value av[1] = {SLOT(r, in.operands[2])};
    return operator_delegate(r, &in, pc, GLECMA_ROUTINE_GET_ITERATOR, av, 1, UINT32_MAX,
        grcore_context_memory_refusals(r->context));
  }
  case GLECMA_OP_ArraySpread: {
    Flow f = F_NEXT;
    if (fast_spread(r, &in, pc, &f)) {
      if (f != F_NEXT) {
        return f;
      }
      break;
    }
    GLECMA_Value av[2] = {SLOT(r, in.operands[0]), SLOT(r, in.operands[1])};
    return operator_delegate(r, &in, pc, GLECMA_ROUTINE_ARRAY_SPREAD, av, 2, UINT32_MAX,
        grcore_context_memory_refusals(r->context));
  }
  case GLECMA_OP_ForInPrepare: {
    GLECMA_Value av[1] = {SLOT(r, in.operands[1])};
    return operator_delegate(r, &in, pc, GLECMA_ROUTINE_FOR_IN_PREPARE, av, 1, UINT32_MAX,
        grcore_context_memory_refusals(r->context));
  }
  case GLECMA_OP_ForInNext: {
    GLECMA_Value av[1] = {SLOT(r, in.operands[1])};
    return operator_delegate(r, &in, pc, GLECMA_ROUTINE_FOR_IN_NEXT, av, 1, UINT32_MAX,
        grcore_context_memory_refusals(r->context));
  }
  case GLECMA_OP_GetTemplateObject:
    return template_op(r, &in, pc);
  case GLECMA_OP_RegExpLiteral:
    return regexp_literal_op(r, &in, pc);
  case GLECMA_OP_CreateRestArray:
    return rest_op(r, &in, pc);
  case GLECMA_OP_IteratorStep: {
    if (fast_iterator_step(r, &in, pc, &next)) {
      break;
    }
    GLECMA_Value av[2] = {SLOT(r, in.operands[1]), SLOT(r, in.operands[2])};
    return operator_delegate(r, &in, pc, GLECMA_ROUTINE_ITERATOR_STEP, av, 2, UINT32_MAX,
        grcore_context_memory_refusals(r->context));
  }
  case GLECMA_OP_IteratorClose: {
    GLECMA_Value av[2] = {SLOT(r, in.operands[0]), glecma_number((double)in.operands[1])};
    return operator_delegate(r, &in, pc, GLECMA_ROUTINE_ITERATOR_CLOSE, av, 2, UINT32_MAX,
        grcore_context_memory_refusals(r->context));
  }
  case GLECMA_OP_DefineMethod: case GLECMA_OP_SetFunctionName:
    return function_property_op(r, &in, pc);
  case GLECMA_OP_InitialYield:
    return initial_yield(r, &in, pc);
  case GLECMA_OP_Yield:
    return yield_op(r, &in, pc);
  case GLECMA_OP_GeneratorReturn:
    return generator_return(r, &in);
  case GLECMA_OP_Await:
    return await_op(r, &in, pc);
  case GLECMA_OP_AsyncSettle: {
    GLECMA_Coroutine * cell = glecma_coroutine_of(r->agent, (GLECMA_Value)r->S[GLECMA_FRAME_COROUTINE]);
    GLECMA_Value av[3] = {cell != NULL ? cell->owner : GLECMA_UNDEFINED, SLOT(r, in.operands[0]),
        glecma_number((double)in.operands[1])};
    return operator_delegate(r, &in, pc, GLECMA_ROUTINE_ASYNC_SETTLE, av, 3, UINT32_MAX,
        grcore_context_memory_refusals(r->context));
  }
  case GLECMA_OP_GetAsyncIterator: {
    GLECMA_Value av[1] = {SLOT(r, in.operands[2])};
    return operator_delegate(r, &in, pc, GLECMA_ROUTINE_GET_ASYNC_ITERATOR, av, 1, UINT32_MAX,
        grcore_context_memory_refusals(r->context));
  }
  case GLECMA_OP_IteratorDone: {
    GLECMA_Value av[2] = {SLOT(r, in.operands[1]), glecma_number((double)in.operands[2])};
    return operator_delegate(r, &in, pc, GLECMA_ROUTINE_ITERATOR_DONE, av, 2, UINT32_MAX,
        grcore_context_memory_refusals(r->context));
  }
  default:
    if ((in.opcode >= GLECMA_OP_IntrinsicToObject && in.opcode <= GLECMA_OP_IntrinsicThrow &&
           in.opcode != GLECMA_OP_IntrinsicConstruct) ||
        in.opcode == GLECMA_OP_IntrinsicWellKnown || in.opcode == GLECMA_OP_IntrinsicRoutine ||
        in.opcode == GLECMA_OP_CallHostOperation || in.opcode == GLECMA_OP_IntrinsicResumeGenerator ||
        in.opcode == GLECMA_OP_IntrinsicTypeOf || in.opcode == GLECMA_OP_IntrinsicIsArray) {
      return intrinsic_op(r, &in, pc);
    }
    if (in.opcode == GLECMA_OP_IntrinsicInternalMethod || in.opcode == GLECMA_OP_IntrinsicOrdinary) {
      return internal_op(r, &in, pc);
    }
    return invariant_failed(r);
  }
  r->fuel += info->cost;
  r->instr++;
  save_next(r, next);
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

/* The instrumented dispatch: before each instruction, the actions armed for the context, at the offsets they name: a
 * count at each block leader of the unit's block-range table, a step poll at each breakable location of its position
 * table. They are done once for an arrival (STEP_HOOKED) and change nothing the instruction does: the result and the
 * fuel are those of the normal dispatch. */
static Flow instrument_before(Run * r) {
  const uint64_t op = r->S[GLECMA_FRAME_OPERATION];
  const uint32_t stp = glecma_frame_operation_step(op);
  if ((stp & (STEP_HOOKED | STEP_THROWING | STEP_MASK)) != 0) {
    return F_NEXT;
  }
  const uint32_t pc = glecma_frame_operation_offset(op);
  const GLECMA_Unit * unit = r->unit;
  if ((r->actions & GLECMA_ACTION_COUNT) != 0 && unit->block_count != 0) {
    uint32_t lo = 0, hi = unit->block_count;
    while (lo < hi) {
      uint32_t mid = lo + (hi - lo) / 2u;
      if (unit->blocks[mid].offset < pc) {
        lo = mid + 1u;
      } else {
        hi = mid;
      }
    }
    if (lo < unit->block_count && unit->blocks[lo].offset == pc &&
        !glecma_seam_count_block(r->agent, (uint32_t)r->S[GLECMA_FRAME_NUMBER], pc)) {
      return end_out_of_memory(r);
    }
  }
  if ((r->actions & GLECMA_ACTION_STEP_POLL) != 0) {
    const GLECMA_Position * position = glecma_unit_position(unit, pc);
    if (position != NULL && position->offset == pc && position->kind != GLECMA_LOCATION_NONE) {
      Flow f = take_poll_flag(r, GLECMA_POLLED_STEP, STEP_HOOKED);
      if (f != F_NEXT) {
        return f;
      }
    }
  }
  r->S[GLECMA_FRAME_OPERATION] |= (uint64_t)STEP_HOOKED << 32;
  return F_NEXT;
}

static Flow exec_frame_instrumented(Run * r) {
  for (;;) {
    Flow f = instrument_before(r);
    if (f == F_NEXT) {
      f = step_frame(r);
    }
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
      f = r->actions != 0 ? exec_frame_instrumented(r) : exec_frame(r);
    }
    if (f != F_SWITCH && f != F_NEXT) {
      return f;
    }
  }
}

/* How a run leaves its entry function: what the loop ended with, as core's step. */
static GRCORE_Step end_entry(Run * r, Flow f) {
  GLECMA_Agent * agent = r->agent;
  flush_fuel(r);
  if (__builtin_expect(agent->seam != NULL, 0) && f != F_PAUSE) {
    glecma_seam_side_truncate(agent->seam, 0); // the run is over and no frame is left to restart
  }
  switch (f) {
  case F_PAUSE:
    return GRCORE_STEP_PAUSED;
  case F_END:
    return GRCORE_STEP_FINISHED;
  default:
    // A poll's unwind verdict (a terminate request, a budget) left the frames where they were. The run is over: they are
    // dropped by whatever comes next, the next prepare or a run made without one. They are not dropped here, because
    // dropping them inside the run ends a fuel scope's unwind, and core then finds no unwind to report.
    r->in->dead_frames = grcore_stack_frame_count(r->stack) != 0;
    agent->waiting = false; // core took the place in the queue back
    drop_script_exception(agent); // a limit ended the drain (its own end has taken the exception)
    if (grcore_context_unwind_result(r->context) != GRCORE_ERR_GUEST) {
      // The exception a throw was carrying when the limit came is not the run's result, and would block the next run.
      (void)glecma_agent_set_root(agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
      r->in->site.set = false;
    }
    return GRCORE_STEP_UNWOUND;
  }
}

/* The thread is inside `agent`'s run from here to run_thread_leave (agent_internal.h, glecma_running_agent), if it owns
 * the context. The value it returns is what was there before, a run of another agent around this one, which the
 * entry holds in a variable whose cleanup is run_thread_leave: every return of the entry puts it back. */
static const GLECMA_Agent * run_thread_enter(const GLECMA_Agent * agent, const GRCORE_Context * context) {
  const GLECMA_Agent * outer = glecma_running_agent;
  glecma_running_agent = grcore_context_is_owner(context) && context == agent->context ? agent : NULL;
  return outer;
}

static void run_thread_leave(const GLECMA_Agent ** outer) {
  glecma_running_agent = *outer;
}

#define RUN_THREAD(agent, context)                                                                          \
  const GLECMA_Agent * outer_run __attribute__((cleanup(run_thread_leave))) = run_thread_enter(agent, context)

GRCORE_Step glecma_agent_entry(GRCORE_Context * context, void * state) {
  GLECMA_Agent * agent = state;
  RUN_THREAD(agent, context);
  Run r;
  run_init(&r, agent);
  r.context = context;
  if (r.in == NULL || grcore_stack_frame_count(r.stack) == 0) {
    return GRCORE_STEP_FINISHED;
  }
  if (__builtin_expect(r.in->dead_frames, 0)) {
    drop_dead_frames(agent); // the frames of a run that ended unwound never run again
    return GRCORE_STEP_FINISHED;
  }
  return end_entry(&r, run_frames(&r));
}

/* ---- The pump ---------------------------------------------------------------------------------- */

GLECMA_Result glecma_pump_prepare(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  const GLECMA_Result r = prepare_check(agent, failure);
  if (r == GLECMA_OK) {
    note_entry_realm(agent);
    agent->polled = false;
  }
  return r;
}

GRCORE_Step glecma_agent_pump(GRCORE_Context * context, void * state) {
  GLECMA_Pump * pump = state;
  RUN_THREAD(pump->agent, context);
  Run r;
  run_init(&r, pump->agent);
  r.context = context;
  for (;;) {
    // The jobs come first, for nothing wakes a wait on account of a job that is queued already. A run that paused in one goes on
    // with it.
    Flow f = grcore_stack_frame_count(r.stack) != 0 ? F_SWITCH : next_job(&r);
    if (f == F_SWITCH) {
      f = run_frames(&r);
    }
    if (f != F_END) {
      return end_entry(&r, f);
    }
    flush_fuel(&r);
    if (!pump->host_waits && glecma_async_waits_count(pump->agent) == 0) {
      pump->end = GLECMA_PUMP_IDLE;
      return end_entry(&r, F_END);
    }
    if (pump->host_waits && pump->agent->polled) {
      pump->end = GLECMA_PUMP_WOKEN; // the poll that met the request was a job's, and nothing would wake the wait
      return end_entry(&r, F_END);
    }
    // Both times are asked for after the drain, since a job may have begun a wait.
    const int64_t wait_until = glecma_async_waits_deadline(pump->agent);
    const int64_t until = pump->until_ns < wait_until ? pump->until_ns : wait_until;
    uint64_t left = GRCORE_UNLIMITED;
    bool out_of_time = false;
    if (until != INT64_MAX) {
      const int64_t now = glecma_agent_now(pump->agent);
      out_of_time = now >= pump->until_ns;
      if (now >= until && !out_of_time) {
        continue; // an asynchronous wait's time is up: the drain settles it
      }
      left = out_of_time ? 0 : (uint64_t)(until - now); // 0 still looks at the requests, or a host that never waits never hears of one
    }
    bool woken = false;
    if (grcore_context_wait(context, left, &woken) != GRCORE_OK) {
      return end_entry(&r, end_out_of_memory(&r)); // the port could not be made: the only refusal in a run
    }
    if (woken) {
      r.in->stats.polls[GLECMA_POLLED_RUNTIME]++;
      switch (grcore_poll(context, (GRCORE_Location){NULL, 0})) {
      case GRCORE_VERDICT_PAUSE:
        return end_entry(&r, F_PAUSE);
      case GRCORE_VERDICT_UNWIND:
        return end_entry(&r, end_unwound(&r));
      default:
        break;
      }
      if (!pump->host_waits) {
        continue; // it was for an asynchronous wait
      }
      pump->end = GLECMA_PUMP_WOKEN; // whatever the request was for, the host looks: it may have come for two reasons
      return end_entry(&r, F_END);
    }
    if (out_of_time) {
      pump->end = GLECMA_PUMP_LIMIT;
      return end_entry(&r, F_END);
    }
  }
}

/* ---- Restarting a frame ------------------------------------------------------------------------ */

static bool frame_index(const GRCORE_Stack * stack, GRCORE_FrameRef frame, size_t * out) {
  GRCORE_FrameRef f = grcore_stack_top(stack);
  for (size_t i = grcore_stack_frame_count(stack); i > 0; i--) {
    if (f.offset == frame.offset) {
      *out = i - 1u;
      return true;
    }
    f = grcore_stack_caller(stack, f);
  }
  return false;
}

static bool is_script_frame(const GRCORE_Stack * stack, GRCORE_FrameRef frame) {
  GRCORE_FrameKind kind;
  uint64_t arguments = 0;
  return grcore_stack_frame_kind(stack, frame, &kind) == GRCORE_OK && kind == GRCORE_FRAME_GUEST &&
      grcore_stack_slot_get(stack, frame, GLECMA_FRAME_ARGUMENTS, &arguments) == GRCORE_OK &&
      glecma_frame_kind(arguments) == GLECMA_FRAME_SCRIPT;
}

GLECMA_RestartAnswer glecma_interp_restartable(GLECMA_Agent * agent, GRCORE_FrameRef frame) {
  GRCORE_Stack * stack = grcore_context_stack(agent->context);
  size_t index = 0;
  if (!is_script_frame(stack, frame) || !frame_index(stack, frame, &index)) {
    return GLECMA_RESTART_NOT_A_SCRIPT_FRAME;
  }
  uint64_t * S = grcore_stack_slots(stack, frame);
  const GLECMA_Unit * unit = frame_unit(S);
  if (unit == NULL) {
    return GLECMA_RESTART_NOT_A_SCRIPT_FRAME;
  }
  if (glecma_value_is_object((GLECMA_Value)S[GLECMA_FRAME_COROUTINE])) {
    return GLECMA_RESTART_COROUTINE;
  }
  // An opaque host frame is a nested activation that began with this frame already on the stack.
  for (size_t i = 0, n = grcore_activation_count(stack); i < n; i++) {
    GRCORE_ActivationInfo info;
    if (grcore_activation_at(stack, i, &info) == GRCORE_OK && info.nested && index < info.base_frame_count) {
      return GLECMA_RESTART_BELOW_OPAQUE_HOST;
    }
  }
  if (unit->written_param_count != 0) {
    const GLECMA_Value * values;
    uint32_t count;
    if (!glecma_seam_side_find(agent->seam, (uint32_t)index, (uint32_t)S[GLECMA_FRAME_NUMBER], &values, &count)) {
      return GLECMA_RESTART_NO_COPY;
    }
  }
  // The frames above it are dropped by the restart, and a frame that is no script frame cannot be.
  GRCORE_FrameRef above = grcore_stack_top(stack);
  for (size_t i = grcore_stack_frame_count(stack); i > index + 1u; i--) {
    if (!is_script_frame(stack, above)) {
      return GLECMA_RESTART_FRAMES_ABOVE_NOT_SCRIPT;
    }
    above = grcore_stack_caller(stack, above);
  }
  return GLECMA_RESTART_OK;
}

GLECMA_Result glecma_interp_restart(GLECMA_Agent * agent, GRCORE_FrameRef frame, GLECMA_Failure * failure) {
  GLECMA_RestartAnswer answer = glecma_interp_restartable(agent, frame);
  if (answer != GLECMA_RESTART_OK) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "The frame is not restartable", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  GRCORE_Stack * stack = grcore_context_stack(agent->context);
  size_t index = 0;
  (void)frame_index(stack, frame, &index);
  GLECMA_Result s = glecma_scope_open(agent, failure);
  if (s != GLECMA_OK) {
    return s;
  }
  uint64_t * S = grcore_stack_slots(stack, frame);
  const GLECMA_Unit * unit = frame_unit(S);
  GLECMA_Handle array = GLECMA_NO_HANDLE;
  // The arguments, from the copy when the function may have written them. The array of an arguments object is made
  // first (a GC point), before anything of the frame is changed.
  if (unit->written_param_count != 0) {
    const GLECMA_Value * values;
    uint32_t count;
    (void)glecma_seam_side_find(agent->seam, (uint32_t)index, (uint32_t)S[GLECMA_FRAME_NUMBER], &values, &count);
    if ((unit->flags & (GLECMA_UNIT_USES_ARGUMENTS | GLECMA_UNIT_KEEPS_ARGUMENTS)) != 0) {
      s = glecma_slots_new(agent, count, &array, failure);
      for (uint32_t i = 0; s == GLECMA_OK && i < count; i++) {
        s = glecma_slots_set(agent, array, i, values[i]);
      }
      if (s != GLECMA_OK) {
        (void)glecma_scope_close(agent);
        return s;
      }
      S = grcore_stack_slots(stack, frame);
    }
  }
  while (grcore_stack_frame_count(stack) > index + 1u) {
    pop_frame(agent, stack, grcore_stack_top(stack));
  }
  S = grcore_stack_slots(stack, frame);
  const GLECMA_Value * values = NULL;
  uint32_t count = 0;
  const bool copied = unit->written_param_count != 0 &&
      glecma_seam_side_find(agent->seam, (uint32_t)index, (uint32_t)S[GLECMA_FRAME_NUMBER], &values, &count);
  for (uint32_t i = 0; i < unit->slot_count; i++) {
    if (i < unit->param_count && unit->written_param_count == 0) {
      continue; // nothing the body could write: the parameters are still the arguments
    }
    if (i == unit->param_count && unit->written_param_count == 0 &&
        (unit->flags & (GLECMA_UNIT_USES_ARGUMENTS | GLECMA_UNIT_KEEPS_ARGUMENTS)) != 0) {
      continue; // the argument list, which the body cannot write either
    }
    S[GLECMA_FRAME_HEADER_SLOTS + i] = unit->slot_types[i] == GLECMA_SLOT_VALUE ? GLECMA_UNDEFINED : 0;
    if (i < unit->param_count && copied && i < count) {
      S[GLECMA_FRAME_HEADER_SLOTS + i] = values[i];
    }
  }
  if (array != GLECMA_NO_HANDLE &&
      (unit->flags & (GLECMA_UNIT_USES_ARGUMENTS | GLECMA_UNIT_KEEPS_ARGUMENTS)) != 0 &&
      unit->param_count < unit->slot_count) {
    GLECMA_Value a = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, array, &a);
    S[GLECMA_FRAME_HEADER_SLOTS + unit->param_count] = a;
  }
  GLECMA_Value fv = S[GLECMA_FRAME_FUNCTION], cenv, cthis, cnt;
  S[GLECMA_FRAME_ENVIRONMENT] = GLECMA_UNDEFINED;
  if (glecma_value_is_object(fv) && glecma_script_function_captures(agent, fv, &cenv, &cthis, &cnt) == GLECMA_OK) {
    S[GLECMA_FRAME_ENVIRONMENT] = glecma_value_is_env(agent, cenv, NULL) ? cenv : GLECMA_UNDEFINED;
  }
  S[GLECMA_FRAME_OPERATION] = glecma_frame_operation(0, 0);
  (void)glecma_scope_close(agent);
  return GLECMA_OK;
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
    frames_left(r.agent, r.stack);
    mark_unwinding(in, agent->context);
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
