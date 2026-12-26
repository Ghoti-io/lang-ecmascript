/*
 * Copyright (C) 2026 by Corey Pennycuff
 *
 * This file is part of lang-ecmascript, part of Ghoti.io.
 *
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * lang-ecmascript is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation, version 3.
 *
 * This library is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 */

// Included by interp.c. The property and global-binding instructions on values (documentation/design.md, "The fast
// paths").
//
// Each function answers one instruction from storage, or answers false with nothing done, and the general path runs from
// the start. The rules they keep: the decision is made before any effect; no cell pointer is held across a GC point;
// nothing is taken when the agent is set to take the slow paths only; and what follows a taken instruction (the fuel, the
// poll, the report to a debugger) is the loop's own, the same for both paths. A doubt declines.

/* Each instruction's fast step is a function of its own: inlined into step_frame, their locals and saved registers
 * would be paid for by every instruction. */
#define FAST_OP __attribute__((noinline))

/* The atom an instruction names, or undefined when the unit record has not kept it, which the general path makes. */
static inline GLECMA_Value fast_name(Run * r, uint32_t name) {
  return glecma_unit_record_name(r->agent, (GLECMA_Value)r->S[GLECMA_FRAME_UNIT_RECORD], r->unit, name);
}

/* The property key of a register's value, where making it takes no allocation: an array index, a symbol, or an atom that
 * cannot be one. */
static inline bool fast_key(const GLECMA_Agent * agent, GLECMA_Value v, GLECMA_Value * key) {
  if (glecma_value_is_number(v)) {
    const double d = glecma_number_value(v);
    if (!(d >= 0.0 && d < 4294967295.0) || d != (double)(uint32_t)d) {
      return false;
    }
    *key = glecma_key_of_index((uint64_t)d);
    return true;
  }
  if (glecma_value_is_symbol(v)) {
    *key = v;
    return true;
  }
  if (!glecma_value_is_atom(agent, v) ||
      (glecma_string_value_length(v) != 0 && (uint32_t)glecma_string_value_unit_at(v, 0) - (uint32_t)'0' <= 9u)) {
    return false;
  }
  *key = v;
  return true;
}

static FAST_OP bool fast_get_named(Run * r, const GLECMA_Instruction * in) {
  GLECMA_Agent * agent = r->agent;
  if (agent->slow_paths_only) {
    return false;
  }
  const GLECMA_Value base = SLOT(r, in->operands[1]);
  const uint32_t name = (uint32_t)in->operands[2];
  GLECMA_Value value = GLECMA_UNDEFINED;
  if (glecma_value_is_string(base) && names_length(&r->unit->names[name])) {
    value = glecma_number((double)glecma_string_value_length(base)); // clause 22.1.4.1
  } else {
    const GLECMA_Value key = fast_name(r, name);
    if (glecma_value_is_undefined(key)) {
      return false;
    }
    GLECMA_Value object = base;
    if (glecma_value_is_object(base)) {
      if (!glecma_value_is_ordinary_object(agent, object)) {
        return false;
      }
    } else {
      // A string's own indices are not on its prototype, and an accessor found there would take the primitive as its
      // this value: fast_get declines an accessor.
      if (glecma_value_is_string(base) && !glecma_key_is_atom(key) && !glecma_key_is_symbol(key)) {
        return false;
      }
      object = primitive_prototype(agent, base);
      if (!glecma_value_is_object(object)) {
        return false;
      }
    }
    if (!glecma_object_fast_get(agent, object, key, &value)) {
      return false;
    }
  }
  SLOT(r, in->operands[0]) = value;
  return true;
}

/* GetKeyed of an object that is not a typed array, or of a primitive by a key that is not one of a string's own. */
static FAST_OP bool fast_get_keyed(Run * r, const GLECMA_Instruction * in) {
  GLECMA_Agent * agent = r->agent;
  if (agent->slow_paths_only) {
    return false;
  }
  const GLECMA_Value base = SLOT(r, in->operands[1]);
  GLECMA_Value key = GLECMA_UNDEFINED, value = GLECMA_UNDEFINED, object = base;
  if (!fast_key(agent, SLOT(r, in->operands[2]), &key)) {
    return false;
  }
  if (glecma_value_is_object(base)) {
    if (!glecma_value_is_ordinary_object(agent, object)) {
      return false;
    }
  } else {
    if (glecma_value_is_string(base) && !glecma_key_is_symbol(key)) {
      return false; // an index or "length" is the string's own
    }
    object = primitive_prototype(agent, base);
    if (!glecma_value_is_object(object)) {
      return false;
    }
  }
  if (!glecma_object_fast_get(agent, object, key, &value)) {
    return false;
  }
  SLOT(r, in->operands[0]) = value;
  return true;
}

/* A store to a property of an object: the value of an own writable data property, or a property that neither the object
 * nor its chain has. `*flow` is the loop's when the store was refused. */
static bool fast_store(Run * r, uint32_t pc, GLECMA_Value object, GLECMA_Value key, GLECMA_Value value, Flow * flow) {
  GLECMA_Agent * agent = r->agent;
  if (!glecma_value_is_ordinary_object(agent, object)) {
    return false;
  }
  if (glecma_object_fast_set(agent, object, key, value, object)) {
    return true;
  }
  const uint64_t refusals = grcore_context_memory_refusals(r->context);
  bool taken = false;
  const GLECMA_Result added = glecma_object_fast_add(agent, object, key, value, &taken);
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (added != GLECMA_OK) {
    // Nothing is done. A refusal for memory runs the step again after the grant, as every allocating step does; anything
    // else (a cap on the elements) is the general path's to report.
    if (grcore_context_memory_refusals(r->context) == refusals && added != GLECMA_ERR_OOM) {
      return false;
    }
    save_op(r, pc, 0);
    *flow = allocation_refused(r, added, refusals);
    return true;
  }
  return taken;
}

static FAST_OP bool fast_set_named(Run * r, const GLECMA_Instruction * in, uint32_t pc, Flow * flow) {
  if (r->agent->slow_paths_only) {
    return false;
  }
  const GLECMA_Value key = fast_name(r, (uint32_t)in->operands[1]);
  return !glecma_value_is_undefined(key) &&
      fast_store(r, pc, SLOT(r, in->operands[0]), key, SLOT(r, in->operands[2]), flow);
}

static FAST_OP bool fast_set_keyed(Run * r, const GLECMA_Instruction * in, uint32_t pc, Flow * flow) {
  if (r->agent->slow_paths_only) {
    return false;
  }
  GLECMA_Value key = GLECMA_UNDEFINED;
  return fast_key(r->agent, SLOT(r, in->operands[1]), &key) &&
      fast_store(r, pc, SLOT(r, in->operands[0]), key, SLOT(r, in->operands[2]), flow);
}

/* The running realm's global environment. */
static inline GLECMA_Value fast_global_env(const GLECMA_Agent * agent) {
  return glecma_realm_global_env_word(agent, glecma_realm_current_word(agent));
}

static FAST_OP bool fast_load_global(Run * r, const GLECMA_Instruction * in) {
  const GLECMA_Value key = fast_name(r, (uint32_t)in->operands[1]);
  GLECMA_Value value = GLECMA_UNDEFINED;
  if (glecma_value_is_undefined(key) ||
      !glecma_env_fast_global_load(r->agent, fast_global_env(r->agent), key, &value)) {
    return false;
  }
  SLOT(r, in->operands[0]) = value;
  return true;
}

static FAST_OP bool fast_store_global(Run * r, const GLECMA_Instruction * in) {
  const GLECMA_Value key = fast_name(r, (uint32_t)in->operands[0]);
  return !glecma_value_is_undefined(key) &&
      glecma_env_fast_global_store(r->agent, fast_global_env(r->agent), key, SLOT(r, in->operands[1]));
}

/* A call of a compiled function whose frame can be filled from the caller's slots: no argument array, no handle. */
static bool fast_call_script(Run * r, const GLECMA_Instruction * in, uint32_t pc, GLECMA_Value callee,
    GLECMA_Value this_value, uint32_t first, uint32_t argc, Flow * flow) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Value evaluation = GLECMA_UNDEFINED, environment = GLECMA_UNDEFINED, captured_this = GLECMA_UNDEFINED,
               captured_target = GLECMA_UNDEFINED;
  uint32_t ordinal = 0, number = 0;
  if (!glecma_script_function_parts(agent, callee, &evaluation, &ordinal)) {
    return false;
  }
  const GLECMA_Unit * unit = NULL;
  const GLECMA_Value record = glecma_unit_record_peek(agent, evaluation, ordinal, &unit, &number);
  // A function not called before has no record or no unit yet: the general path makes them.
  if (unit == NULL ||
      (unit->kind != GLECMA_FNKIND_FUNCTION && unit->kind != GLECMA_FNKIND_ARROW &&
          unit->kind != GLECMA_FNKIND_METHOD && unit->kind != GLECMA_FNKIND_GETTER &&
          unit->kind != GLECMA_FNKIND_SETTER) ||
      (unit->flags & GLECMA_UNIT_USES_ARGUMENTS) != 0 ||
      (argc > unit->param_count && (unit->flags & GLECMA_UNIT_KEEPS_ARGUMENTS) != 0)) {
    return false;
  }
  if (unit->kind != GLECMA_FNKIND_ARROW && (unit->flags & GLECMA_UNIT_STRICT) == 0 &&
      (unit->flags & GLECMA_UNIT_NEEDS_THIS) != 0 && !glecma_value_is_object(this_value)) {
    return false; // the global this value, or a wrapper
  }
  // The engine's caps on the guest stack, whose RangeError the general path raises.
  const uint64_t pushed_bytes =
      GLECMA_CORE_FRAME_HEADER_BYTES + 8u * ((uint64_t)GLECMA_FRAME_HEADER_SLOTS + unit->slot_count);
  if (grcore_stack_frame_count(r->stack) >= agent->options[GLECMA_OPTION_CALL_DEPTH] ||
      (uint64_t)grcore_stack_bytes_used(r->stack) + pushed_bytes > agent->options[GLECMA_OPTION_STACK_BYTES]) {
    return false;
  }
  const uint64_t refusals = grcore_context_memory_refusals(r->context);
  const GRCORE_FrameRef caller = r->frame;
  save_op(r, pc, 0);
  GRCORE_FrameRef frame;
  const GRCORE_Result pushed = grcore_stack_push(r->stack, r->in->engine,
      (size_t)GLECMA_FRAME_HEADER_SLOTS + unit->slot_count, &frame);
  if (pushed != GRCORE_OK) {
    r->S = grcore_stack_slots(r->stack, caller);
    const GLECMA_Result mapped = glecma_result_from_grcore(pushed);
    *flow = mapped == GLECMA_ERR_LIMIT || mapped == GLECMA_ERR_OOM ? allocation_refused(r, mapped, refusals)
                                                                  : engine_limit(r, GLECMA_REASON_INTERNAL);
    return true;
  }
  r->in->stats.frames_pushed++;
  uint64_t * S = grcore_stack_slots(r->stack, frame);
  for (uint32_t i = 0; i < GLECMA_FRAME_HEADER_SLOTS; i++) {
    S[i] = GLECMA_UNDEFINED; // the frame is whole before the point below, which may look at it
  }
  S[GLECMA_FRAME_OPERATION] = glecma_frame_operation(0, 0);
  S[GLECMA_FRAME_ARGUMENTS] = glecma_frame_arguments(GLECMA_FRAME_SCRIPT, 0);
  S[GLECMA_FRAME_NUMBER] = number;
  S[GLECMA_FRAME_UNIT] = (uint64_t)(uintptr_t)glecma_unit_retain((GLECMA_Unit *)unit);
  for (uint32_t i = 0; i < unit->slot_count; i++) {
    S[GLECMA_FRAME_HEADER_SLOTS + i] = unit->slot_types[i] == GLECMA_SLOT_VALUE ? GLECMA_UNDEFINED : 0;
  }
  // Every word of the callee's header is read from the caller's frame now, before anything can move what it names.
  const uint64_t * from = grcore_stack_slots(r->stack, caller);
  const uint64_t * operands = from + GLECMA_FRAME_HEADER_SLOTS;
  callee = operands[in->operands[1]];
  const bool with_this = in->opcode == GLECMA_OP_CallWithThis;
  this_value = with_this ? operands[first] : GLECMA_UNDEFINED;
  (void)glecma_script_function_parts(agent, callee, &evaluation, &ordinal);
  S[GLECMA_FRAME_FUNCTION] = callee;
  S[GLECMA_FRAME_EVALUATION] = evaluation;
  S[GLECMA_FRAME_UNIT_RECORD] = record;
  (void)glecma_script_function_captures(agent, callee, &environment, &captured_this, &captured_target);
  const bool arrow = unit->kind == GLECMA_FNKIND_ARROW;
  S[GLECMA_FRAME_THIS] = arrow ? captured_this : this_value;
  S[GLECMA_FRAME_NEW_TARGET] = arrow ? captured_target : GLECMA_UNDEFINED;
  S[GLECMA_FRAME_ENVIRONMENT] = glecma_value_is_env(agent, environment, NULL) ? environment : GLECMA_UNDEFINED;
  for (uint32_t i = 0; i < argc && i < unit->param_count; i++) {
    S[GLECMA_FRAME_HEADER_SLOTS + i] = operands[first + (with_this ? 1u : 0u) + i];
  }
  S[GLECMA_FRAME_ARGUMENTS] = glecma_frame_arguments(GLECMA_FRAME_SCRIPT, argc);
  gc_point(agent, GRHEAP_GC_POINT_FRAME_PUSH);
  r->fuel += in->info->cost;
  r->instr++;
  flush_fuel(r);
  *flow = F_SWITCH; // the caller waits at its step; the callee's frame is on top
  return true;
}

/* `array.push(value)` onto a plain array: the element added where nothing stands in the way, and `length` with it. False
 * with nothing done otherwise; a refused allocation is the step's, which runs again after the grant. */
static FAST_OP bool fast_push(Run * r, const GLECMA_Instruction * in, uint32_t pc, GLECMA_Value array, GLECMA_Value value,
    Flow * flow) {
  GLECMA_Agent * agent = r->agent;
  uint32_t length = 0;
  if (!glecma_array_pushes_plainly(agent, array, &length)) {
    return false;
  }
  const uint64_t refusals = grcore_context_memory_refusals(r->context);
  bool taken = false;
  const GLECMA_Result added = glecma_object_fast_add(agent, array, glecma_key_of_index(length), value, &taken);
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (added != GLECMA_OK) {
    if (grcore_context_memory_refusals(r->context) == refusals && added != GLECMA_ERR_OOM) {
      return false;
    }
    save_op(r, pc, 0);
    *flow = allocation_refused(r, added, refusals);
    return true;
  }
  if (!taken) {
    return false;
  }
  save_op(r, pc, 0);
  r->in->stats.native_calls++;
  r->in->stats.activations_native++;
  glecma_builtins_count_fast(agent);
  r->fuel += in->info->cost;
  r->instr++;
  *flow = charge_and_poll(r, 1); // a native's fixed cost
  if (*flow == F_NEXT) {
    SLOT(r, in->operands[0]) = glecma_number((double)length + 1.0);
    save_next(r, pc + in->length);
  }
  return true;
}

/* A call of a built-in whose layer-1 path needs nothing but the values. */
static bool fast_call_native(Run * r, const GLECMA_Instruction * in, uint32_t pc, GLECMA_Value callee,
    GLECMA_Value this_value, uint32_t first, uint32_t argc, Flow * flow) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Value value = GLECMA_UNDEFINED;
  const uint32_t from = GLECMA_FRAME_HEADER_SLOTS + first + (in->opcode == GLECMA_OP_CallWithThis ? 1u : 0u);
  if (argc == 1u && glecma_builtin_is_array_push(agent, callee)) {
    return fast_push(r, in, pc, this_value, r->S[from], flow);
  }
  if (!glecma_builtin_call_values(agent, callee, this_value, r->S + from, argc, &value)) {
    return false;
  }
  save_op(r, pc, 0);
  r->in->stats.native_calls++;
  r->in->stats.activations_native++;
  glecma_builtins_count_fast(agent);
  r->fuel += in->info->cost;
  r->instr++;
  *flow = charge_and_poll(r, 1); // a native's fixed cost
  if (*flow == F_NEXT) {
    SLOT(r, in->operands[0]) = value; // a number or undefined, which no collection moves
    save_next(r, pc + in->length);
  }
  return true;
}

/* Call and CallWithThis. True with `*flow` the loop's when taken. */
static FAST_OP bool fast_call(Run * r, const GLECMA_Instruction * in, uint32_t pc, Flow * flow) {
  GLECMA_Agent * agent = r->agent;
  const bool with_this = in->opcode == GLECMA_OP_CallWithThis;
  const uint32_t first = (uint32_t)in->operands[2], count = (uint32_t)in->operands[3];
  if (agent->slow_paths_only || (with_this && count == 0u) || glecma_realm_several(agent) || r->host_op != NULL ||
      r->construct_target != GLECMA_NO_HANDLE || r->tail_call ||
      (agent->seam != NULL && glecma_seam_attached(agent->seam))) {
    return false;
  }
  const uint32_t argc = with_this ? count - 1u : count;
  const GLECMA_Value callee = SLOT(r, in->operands[1]);
  const GLECMA_Value this_value = with_this ? SLOT(r, first) : GLECMA_UNDEFINED;
  return fast_call_script(r, in, pc, callee, this_value, first, argc, flow) ||
      fast_call_native(r, in, pc, callee, this_value, first, argc, flow);
}

/* IteratorStep of an array's own values iterator, its `next` the built-in one: the element and the index, with no call
 * and no result object. Nothing can see the difference but the guest stack's caps, which the routine's frames would
 * have counted against. `*next` is where the instruction jumps when the iterator is done. */
static FAST_OP bool fast_iterator_step(Run * r, const GLECMA_Instruction * in, uint32_t pc, uint32_t * next) {
  GLECMA_Agent * agent = r->agent;
  if (agent->slow_paths_only || glecma_realm_several(agent) ||
      (agent->seam != NULL && glecma_seam_attached(agent->seam)) ||
      !glecma_builtin_is_array_iterator_next(agent, SLOT(r, in->operands[2]))) {
    return false;
  }
  const GLECMA_Value iterator = SLOT(r, in->operands[1]);
  GLECMA_Value array = GLECMA_UNDEFINED, kind = GLECMA_UNDEFINED, index = GLECMA_UNDEFINED, value = GLECMA_UNDEFINED;
  if (!glecma_islot_get(agent, iterator, GLECMA_ISLOT_ITERATED_OBJECT, &array) ||
      !glecma_islot_get(agent, iterator, GLECMA_ISLOT_ITERATOR_KIND, &kind) ||
      !glecma_islot_get(agent, iterator, GLECMA_ISLOT_ITERATOR_NEXT_INDEX, &index) ||
      !glecma_value_is_number(kind) || glecma_number_value(kind) != 1.0 || !glecma_value_is_number(index)) {
    return false;
  }
  const double at = glecma_number_value(index);
  bool done = at < 0.0;
  if (!done) {
    if (at >= 4294967295.0 || !glecma_array_fast_at(agent, array, (uint32_t)at, &value, &done)) {
      return false;
    }
    glecma_islot_replace(agent, iterator, GLECMA_ISLOT_ITERATOR_NEXT_INDEX,
        glecma_number(done ? -1.0 : at + 1.0));
  }
  r->in->stats.native_calls++;
  r->in->stats.activations_native++;
  glecma_builtins_count_fast(agent);
  if (done) {
    *next = (uint32_t)((int64_t)pc + in->operands[3]);
  } else {
    SLOT(r, in->operands[0]) = value;
  }
  return true;
}

/* `n` elements of `source` (a plain array) onto `target`, whose length is `to`. */
static GLECMA_Result append_elements(GLECMA_Agent * agent, GLECMA_Handle target, uint32_t to, GLECMA_Handle source,
    uint32_t n) {
  GLECMA_Handle item = GLECMA_NO_HANDLE;
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &item, NULL);
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &out, NULL);
  }
  for (uint32_t i = 0; r == GLECMA_OK && i < n;) {
    uint32_t done = 0;
    r = glecma_array_append_run(agent, target, to + i, source, i, GLECMA_NO_HANDLE, n - i, n - i, &done, NULL);
    if (r != GLECMA_OK || done != 0) {
      i += done;
      continue;
    }
    GLECMA_Value a = GLECMA_UNDEFINED, element = GLECMA_UNDEFINED;
    bool past_end = false;
    (void)glecma_handle_get(agent, source, &a);
    (void)glecma_array_fast_at(agent, a, i, &element, &past_end);
    r = glecma_handle_set(agent, item, element);
    if (r == GLECMA_OK) {
      r = glecma_array_append(agent, target, item, false, &out, NULL);
      i++;
    }
  }
  return r;
}

/* `[...array]` of a dense array whose iteration protocol is untouched: the elements are copied with no iterator and no
 * result objects. As with for-of's step, nothing sees the difference but the guest stack's caps. A refusal takes back
 * what was added, so the step runs again from its start. */
static FAST_OP bool fast_spread(Run * r, const GLECMA_Instruction * in, uint32_t pc, Flow * flow) {
  GLECMA_Agent * agent = r->agent;
  uint32_t n = 0, to = 0;
  if (agent->slow_paths_only || glecma_realm_several(agent) ||
      (agent->seam != NULL && glecma_seam_attached(agent->seam)) ||
      !glecma_builtin_spread_is_plain(agent, SLOT(r, in->operands[1]), &n) ||
      !glecma_object_fast_dense(agent, SLOT(r, in->operands[0]))) {
    return false;
  }
  to = glecma_array_length_now(agent, SLOT(r, in->operands[0]));
  const uint64_t refusals = grcore_context_memory_refusals(r->context);
  GLECMA_Handle target = GLECMA_NO_HANDLE, source = GLECMA_NO_HANDLE;
  GLECMA_Result added = glecma_scope_open(agent, NULL);
  if (added == GLECMA_OK) {
    added = glecma_handle_new(agent, SLOT(r, in->operands[0]), &target, NULL);
    if (added == GLECMA_OK) {
      added = glecma_handle_new(agent, SLOT(r, in->operands[1]), &source, NULL);
    }
    if (added == GLECMA_OK) {
      added = append_elements(agent, target, to, source, n);
      if (added != GLECMA_OK) {
        glecma_array_drop_appended(agent, target, to);
      }
    }
    (void)glecma_scope_close(agent);
  }
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (added != GLECMA_OK) {
    if (grcore_context_memory_refusals(r->context) == refusals && added != GLECMA_ERR_OOM) {
      return false;
    }
    save_op(r, pc, 0);
    *flow = allocation_refused(r, added, refusals);
    return true;
  }
  glecma_builtins_count_fast(agent);
  return true;
}
