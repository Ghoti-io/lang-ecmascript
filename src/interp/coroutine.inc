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

/*
 * The suspension instructions, included by interp.c (documentation/design.md, "Suspendable frames and jobs").
 *
 * A frame suspends by saving itself into its cell (interp/coroutine.h) and leaving the stack as a return does: what it
 * delivers goes to whatever is below it, the caller of the first segment or the built-in routine that resumed it. A
 * resume pushes a frame with the saved words above that routine, writes the value and the kind of the resumption
 * into the suspension instruction's two destinations, and goes on at the next instruction after the unit's entry poll.
 * No C frame is held across a suspension and the cell holds no code address.
 */

/* The kinds a resumption comes with: what IntrinsicResumeGenerator names and a Yield's second destination reads. */
#define RESUME_NEXT 0u
#define RESUME_RETURN 1u
#define RESUME_THROW 2u

/* The cell of the frame on top, or NULL. */
static GLECMA_Coroutine * frame_coroutine(const Run * r) {
  return glecma_coroutine_of(r->agent, (GLECMA_Value)r->S[GLECMA_FRAME_COROUTINE]);
}

/*
 * Gives the frame on top a cell, owned by a new ordinary object with the prototype in `proto` (no handle for null),
 * which names it in [[Coroutine]]. A frame that has one keeps it. A GC point; a refusal leaves the frame as it was,
 * so the step is retried.
 */
static GLECMA_Result coroutine_attach(Run * r, GLECMA_Handle proto, GLECMA_Handle * out_owner) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Handle owner = GLECMA_NO_HANDLE, cell = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, &owner, NULL);
  if (s == GLECMA_OK) {
    s = glecma_coroutine_new(agent, r->unit, owner, &cell, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_islot_set(agent, owner, GLECMA_ISLOT_COROUTINE, cell, NULL);
  }
  refresh(r);
  if (s != GLECMA_OK) {
    return s;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, cell, &v);
  r->S[GLECMA_FRAME_COROUTINE] = v;
  if (out_owner != NULL) {
    *out_owner = owner;
  }
  return GLECMA_OK;
}

/* InitialYield (clause 27.5.3.1): the generator object is made, with the function's "prototype" (a data property, so
 * reading it runs nothing), the frame is saved before its body, and the object is what the call answers. A generator
 * of the built-in dialect has no function: its object is an iterator helper (clause 27.1.2). */
static Flow initial_yield(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle proto = GLECMA_NO_HANDLE, function = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE;
  GLECMA_Handle owner = GLECMA_NO_HANDLE;
  if (glecma_value_is_object(r->S[GLECMA_FRAME_FUNCTION])) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    s = glecma_handle_new(agent, r->S[GLECMA_FRAME_FUNCTION], &function, NULL);
    if (s == GLECMA_OK) {
      s = glecma_key_from_latin1(agent, (const uint8_t *)"prototype", 9, &key, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_op_get(agent, function, key, &o, NULL);
    }
    if (s == GLECMA_OK && o.completion == GLECMA_DONE) {
      GLECMA_Value pv = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, o.value, &pv);
      if (glecma_value_is_object(pv)) {
        proto = o.value;
      }
    }
  }
  if (s == GLECMA_OK && proto == GLECMA_NO_HANDLE) {
    refresh(r);
    s = realm_intrinsic(r, r->unit->privileged != 0 ? GLECMA_INTRINSIC_ITERATOR_HELPER_PROTOTYPE
        : (r->unit->flags & GLECMA_UNIT_ASYNC) != 0 ? GLECMA_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE
        : GLECMA_INTRINSIC_GENERATOR_PROTOTYPE, &proto);
  }
  refresh(r);
  if (s == GLECMA_OK) {
    s = coroutine_attach(r, proto, &owner);
  }
  if (s != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    save_op(r, pc, 0);
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Value result = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, owner, &result);
  (void)glecma_scope_close(agent);
  r->fuel += in->info->cost;
  r->instr++;
  save_op(r, pc, 0);
  glecma_coroutine_save(agent, frame_coroutine(r), r->S, GLECMA_COROUTINE_START);
  return leave_frame(r, result);
}

/* Yield: the frame is saved and the value is delivered to the routine that resumed it, as it is (an iterator result
 * object the body made, or yield*'s inner result). Nothing is allocated. */
static Flow yield_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Coroutine * cell = frame_coroutine(r);
  if (cell == NULL) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  GLECMA_Value value = SLOT(r, in->operands[2]);
  r->fuel += in->info->cost;
  r->instr++;
  save_op(r, pc, 0);
  glecma_coroutine_save(r->agent, cell, r->S, GLECMA_COROUTINE_YIELD);
  return leave_frame(r, value);
}

/* GeneratorReturn: the computation is over, and the value is the call's (the iterator result of a generator, the bare
 * value of an async generator, whose driver makes the result). */
static Flow generator_return(Run * r, const GLECMA_Instruction * in) {
  GLECMA_Coroutine * cell = frame_coroutine(r);
  if (cell == NULL) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  GLECMA_Value value = SLOT(r, in->operands[0]);
  glecma_coroutine_finish(glecma_agent_heap(r->agent), cell);
  r->fuel += in->info->cost;
  return do_return(r, value);
}

/* Await: an async function that has not suspended gets its cell here; the routine resolves the value to a promise,
 * registers the two reactions that resume the frame and answers the async function's own promise, which the finish
 * of the instruction delivers as the frame is saved. Everything that can throw or allocate is in the routine or
 * before it, so the finish cannot fail. */
static Flow await_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  if (frame_coroutine(r) == NULL) {
    GLECMA_Result s = glecma_scope_open(agent, NULL);
    if (s == GLECMA_OK) {
      s = coroutine_attach(r, GLECMA_NO_HANDLE, NULL);
      (void)glecma_scope_close(agent);
    }
    if (s != GLECMA_OK) {
      save_op(r, pc, 0);
      return allocation_refused(r, s, refusals_before);
    }
  }
  GLECMA_Value av[2] = {frame_coroutine(r)->owner, SLOT(r, in->operands[2])};
  return operator_delegate(r, in, pc, GLECMA_ROUTINE_ASYNC_AWAIT, av, 2, UINT32_MAX, refusals_before);
}

/* The finish of an Await: the routine has answered (the async function's promise); the frame is saved and leaves. */
static Flow await_suspend(Run * r, uint32_t pc, GLECMA_Value answer) {
  GLECMA_Coroutine * cell = frame_coroutine(r);
  if (cell == NULL) {
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  save_op(r, pc, 0);
  glecma_coroutine_save(r->agent, cell, r->S, GLECMA_COROUTINE_AWAIT);
  return leave_frame(r, answer);
}

/*
 * GeneratorResume (clause 27.5.3.3) and AsyncBlockStart's later segments: the frame of the computation `object` names
 * is pushed above the routine's, which waits at its instruction for what the frame yields, returns or throws. The
 * caller's frame is left at (pc, 0). The computation is suspended: the dialect has checked it.
 */
static Performed resume_coroutine(Run * r, uint32_t pc, GLECMA_Value object, uint32_t kind, GLECMA_Value value,
    GLECMA_Result * result) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Value cv = GLECMA_UNDEFINED;
  GLECMA_Coroutine * cell = glecma_islot_get(agent, object, GLECMA_ISLOT_COROUTINE, &cv) ? glecma_coroutine_of(agent, cv)
      : NULL;
  if (cell == NULL || cell->unit == NULL || cell->state == GLECMA_COROUTINE_RUNNING ||
      cell->state == GLECMA_COROUTINE_DONE || kind > RESUME_THROW) {
    *result = GLECMA_ERR_INTERNAL;
    return P_REFUSED;
  }
  save_op(r, pc, 0);
  if (grcore_stack_frame_count(r->stack) >= agent->options[GLECMA_OPTION_CALL_DEPTH]) {
    return throw_row(r, GLECMA_ERROR_CODE_CALL_DEPTH, NULL, result);
  }
  if ((uint64_t)grcore_stack_bytes_used(r->stack) + GLECMA_CORE_FRAME_HEADER_BYTES + 8u * (uint64_t)cell->count >
      agent->options[GLECMA_OPTION_STACK_BYTES]) {
    return throw_row(r, GLECMA_ERROR_CODE_STACK_BYTES, NULL, result);
  }
  GRCORE_FrameRef frame;
  GRCORE_Result pushed = grcore_stack_push(r->stack, r->in->engine, cell->count, &frame);
  if (pushed != GRCORE_OK) {
    *result = glecma_result_from_grcore(pushed);
    return P_REFUSED;
  }
  r->in->stats.frames_pushed++;
  uint64_t * S = grcore_stack_slots(r->stack, frame);
  for (uint32_t i = 0; i < cell->count; i++) {
    S[i] = glecma_coroutine_words(cell)[i];
  }
  GLECMA_Unit * unit = glecma_unit_retain(cell->unit);
  S[GLECMA_FRAME_UNIT] = (uint64_t)(uintptr_t)unit;
  S[GLECMA_FRAME_COROUTINE] = cv;
  cell->state = GLECMA_COROUTINE_RUNNING;
  if (__builtin_expect(glecma_realm_several(agent), 0)) {
    glecma_realm_switch(agent, frame_realm_word(agent, S));
  }
  uint32_t at = glecma_frame_operation_offset(S[GLECMA_FRAME_OPERATION]);
  GLECMA_Instruction in;
  if (!glecma_decode(unit->bytes, unit->code_size, at, &in)) {
    *result = GLECMA_ERR_INTERNAL;
    return P_REFUSED;
  }
  if (in.opcode == GLECMA_OP_Yield || in.opcode == GLECMA_OP_Await) {
    S[GLECMA_FRAME_HEADER_SLOTS + in.operands[0]] = value;
    S[GLECMA_FRAME_HEADER_SLOTS + in.operands[1]] = in.opcode == GLECMA_OP_Yield ? glecma_number((double)kind)
        : glecma_value_from_bool(kind == RESUME_THROW);
  }
  S[GLECMA_FRAME_OPERATION] = glecma_frame_operation(at + in.length, STEP_RESUMED);
  gc_point(agent, GRHEAP_GC_POINT_FRAME_PUSH);
  return P_PUSHED;
}
