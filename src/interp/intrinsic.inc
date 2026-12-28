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
 * The privileged set, included by interp.c: the Intrinsic family, CallHostOperation and the generic internal-method
 * instruction (documentation/design.md, "The internal dialect"). Each instruction does at most one delegating
 * dispatch step: it completes, throws or delegates whole, and a delegate's answer is the instruction's value. The
 * privileged units come only from the built-in image (the verifier refuses them in any other unit), so this code
 * never sees an operand a page chose.
 */

/* The hint of IntrinsicToPrimitive, as the routine receives it: 0 default, 1 number, 2 string. */

/* A routine delegated by an instruction: the arguments are put in a slot array and the routine's frame is pushed,
 * with the instruction waiting at its dispatch step. */
static Performed intrinsic_delegate_routine(Run * r, uint32_t pc, uint32_t routine, const GLECMA_Handle * argv,
    uint32_t argc, GLECMA_Handle * value, GLECMA_Result * result) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Handle args = GLECMA_NO_HANDLE, undef = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_slots_new(agent, argc, &args, NULL);
  for (uint32_t i = 0; s == GLECMA_OK && i < argc; i++) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, argv[i], &v);
    s = glecma_slots_set(agent, args, i, v);
  }
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, NULL);
  }
  r->S = grcore_stack_slots(r->stack, r->frame);
  if (s != GLECMA_OK) {
    *result = s;
    return P_REFUSED;
  }
  save_op(r, pc, 0);
  return perform_call(r, undef, undef, args, routine, 0, value, result);
}

/* ToLength of a number (clause 7.1.20 steps 2 to 4). */
static double to_length_of(double d) {
  if (d != d || d <= 0.0) {
    return 0.0;
  }
  d = trunc(d);
  return d > 9007199254740991.0 ? 9007199254740991.0 : d;
}

/* Whether `v` is an object of the brand `brand` (an index into brands.def). */
static bool has_brand(const GLECMA_Agent * agent, GLECMA_Value v, uint32_t brand) {
  if (!glecma_value_is_object(v)) {
    return false;
  }
  const GRHEAP_Type * t = glecma_type_of(agent, glecma_value_cell(v));
  switch (brand) {
  case 1: return t == glecma_native_function_heap_type();
  case 2: return t == glecma_error_heap_type();
  case 3: return t == glecma_script_function_heap_type();
  case 4: return t == glecma_arguments_heap_type();
  case 5: return glecma_value_is_host_object(agent, v);
  case 6: return false; // a foreign reference is no object to script
  default:
    return !has_brand(agent, v, 1) && !has_brand(agent, v, 2) && !has_brand(agent, v, 3) &&
           !has_brand(agent, v, 4) && !has_brand(agent, v, 5);
  }
}

/* %CallHook(number, ...): a host operation of interp/hooks.def, or the edition's default when the agent has no hook for
 * it. The hook is plain C that allocates nothing, so the words it is given hold for the call. */
static GLECMA_Value call_hook(GLECMA_Agent * agent, uint32_t hook, const GLECMA_Value * v) {
  const GLECMA_InternalHooks * h = &agent->hooks;
  switch (hook) {
  case GLECMA_HOOK_MAKE_JOB_CALLBACK:
    return h->make_job_callback != NULL ? h->make_job_callback(h->make_job_callback_user, agent, v[0]) : GLECMA_UNDEFINED;
  case GLECMA_HOOK_JOB_CALLBACK_ENTER:
    if (h->job_callback_enter != NULL) {
      h->job_callback_enter(h->job_callback_enter_user, agent, v[0]);
    }
    break;
  case GLECMA_HOOK_JOB_CALLBACK_LEAVE:
    if (h->job_callback_leave != NULL) {
      h->job_callback_leave(h->job_callback_leave_user, agent, v[0]);
    }
    break;
  case GLECMA_HOOK_PROMISE_REJECTION_TRACKER:
    if (h->promise_rejection != NULL) {
      GLECMA_Value realm = GLECMA_UNDEFINED;
      (void)glecma_islot_get(agent, v[0], GLECMA_ISLOT_PROMISE_REALM, &realm);
      h->promise_rejection(h->promise_rejection_user, agent, v[0], glecma_number_value(v[1]) != 0.0, realm);
    }
    break;
  default:
    break;
  }
  return GLECMA_UNDEFINED;
}

static Flow intrinsic_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Handle h1 = GLECMA_NO_HANDLE, h2 = GLECMA_NO_HANDLE, h3 = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE;
  GLECMA_Handle value = GLECMA_NO_HANDLE, args = GLECMA_NO_HANDLE;
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  uint32_t dst = (uint32_t)in->operands[0];
  const uint32_t op = in->opcode;
  switch (op) {
  case GLECMA_OP_IntrinsicGet:
  case GLECMA_OP_IntrinsicCurrentRealm:
  case GLECMA_OP_IntrinsicFunctionRealm: {
    GLECMA_Handle realm = GLECMA_NO_HANDLE;
    s = glecma_realm_current(agent, &realm, NULL);
    if (s == GLECMA_OK && realm == GLECMA_NO_HANDLE) {
      s = GLECMA_ERR_INTERNAL; // the host runs nothing outside a realm
    }
    if (s == GLECMA_OK && op == GLECMA_OP_IntrinsicGet) {
      bool populated = false;
      s = glecma_realm_intrinsic(agent, realm, (GLECMA_Intrinsic)in->operands[1], &value, &populated, NULL);
      if (s == GLECMA_OK && !populated) {
        return broken_step(r); // every intrinsic the dialect names is filled when the realm is made
      }
    } else if (s == GLECMA_OK && op == GLECMA_OP_IntrinsicFunctionRealm) {
      // GetFunctionRealm (clause 7.3.24).
      bool revoked = false;
      const GLECMA_Value home = glecma_get_function_realm(agent, SLOT(r, in->operands[1]), &revoked);
      if (revoked) {
        p = throw_row(r, GLECMA_ERROR_CODE_PROXY_REVOKED, NULL, &result);
        break;
      }
      s = glecma_handle_new(agent, home, &value, NULL);
    } else {
      value = realm;
    }
    break;
  }
  case GLECMA_OP_IntrinsicWellKnown:
    s = glecma_symbol_well_known(agent, (GLECMA_WellKnown)in->operands[1], &value, NULL);
    break;
  case GLECMA_OP_IntrinsicTypeOf: {
    // Type(v) of the edition, as a string: the dialect's `typeof`, which Annex B.3.6 does not touch.
    const char * name = typeof_name_for(r, SLOT(r, in->operands[1]), false);
    s = glecma_string_from_latin1(agent, (const uint8_t *)name, strlen(name), &value, NULL);
    break;
  }
  case GLECMA_OP_IntrinsicIsArray: {
    // IsArray(v), clause 7.2.2.
    bool revoked = false;
    const bool array = glecma_is_array(agent, SLOT(r, in->operands[1]), &revoked);
    if (revoked) {
      p = throw_row(r, GLECMA_ERROR_CODE_PROXY_REVOKED, NULL, &result);
      break;
    }
    s = glecma_handle_new(agent, glecma_value_from_bool(array), &value, NULL);
    break;
  }
  case GLECMA_OP_IntrinsicHasBrand: {
    bool has = has_brand(agent, SLOT(r, in->operands[1]), (uint32_t)in->operands[2]);
    s = glecma_handle_new(agent, glecma_value_from_bool(has), &value, NULL);
    break;
  }
  case GLECMA_OP_IntrinsicGetSlot:
  case GLECMA_OP_IntrinsicSetSlot: {
    bool get = op == GLECMA_OP_IntrinsicGetSlot;
    GLECMA_Value ov = SLOT(r, in->operands[get ? 1 : 0]);
    uint32_t brand = (uint32_t)in->operands[get ? 2 : 1], slot = (uint32_t)in->operands[get ? 3 : 2];
    dst = get ? dst : UINT32_MAX;
    if (brand == GLECMA_ISLOT_BRAND) {
      // The internal slots of the built-ins that have no layout of their own (object/islots.h): any object may hold
      // one; an object that has not set it reads undefined, and a slot is never set to undefined.
      if (!glecma_value_is_object(ov)) {
        p = throw_row(r, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL, &result);
        break;
      }
      if (get) {
        GLECMA_Value out = GLECMA_UNDEFINED;
        (void)glecma_islot_get(agent, ov, slot, &out);
        s = glecma_handle_new(agent, out, &value, NULL);
      } else {
        s = glecma_handle_new(agent, ov, &h1, NULL);
        if (s == GLECMA_OK) {
          s = glecma_handle_new(agent, SLOT(r, in->operands[3]), &h2, NULL);
        }
        if (s == GLECMA_OK) {
          s = glecma_islot_set(agent, h1, slot, h2, NULL);
        }
        value = h1;
      }
      break;
    }
    if (!has_brand(agent, ov, brand)) {
      p = throw_row(r, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL, &result);
      break;
    }
    if (brand == 5) { // a host object: its value slots
      GLECMA_Value out = GLECMA_UNDEFINED;
      if (get) {
        s = glecma_host_object_slot_get(agent, ov, slot, &out);
        if (s == GLECMA_OK) {
          s = glecma_handle_new(agent, out, &value, NULL);
        }
      } else {
        s = glecma_handle_new(agent, ov, &h1, NULL);
        if (s == GLECMA_OK) {
          s = glecma_host_object_slot_set(agent, h1, slot, SLOT(r, in->operands[3]));
        }
        value = h1;
      }
      if (s == GLECMA_ERR_INVALID) {
        p = throw_row(r, GLECMA_ERROR_CODE_NO_INTERNAL_SLOT, NULL, &result);
        s = GLECMA_OK;
      }
    } else if (brand == 2 && get && slot == 0) { // an error: [[ErrorData]], its kind
      GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
      (void)glecma_error_kind(agent, ov, &kind);
      s = glecma_handle_new(agent, glecma_number((double)kind), &value, NULL);
    } else {
      p = throw_row(r, GLECMA_ERROR_CODE_NO_INTERNAL_SLOT, NULL, &result);
    }
    break;
  }
  case GLECMA_OP_IntrinsicThrow: {
    enum {
      NAMED_ERRORS = 0
#define GLECMA_ERROR(id, ctor, msg) +1
#include "unit/errors.def"
#undef GLECMA_ERROR
    };
    uint32_t code = (uint32_t)in->operands[0];
    if (code >= NAMED_ERRORS) {
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    dst = UINT32_MAX;
    p = throw_row(r, glecma_error_code_of_name(code), NULL, &result);
    break;
  }
  case GLECMA_OP_IntrinsicToObject: {
    GLECMA_Value v = SLOT(r, in->operands[1]);
    if (glecma_value_is_undefined(v) || glecma_value_is_null(v)) {
      p = throw_row(r, GLECMA_ERROR_CODE_NULL_TO_OBJECT, NULL, &result);
    } else {
      s = glecma_handle_new(agent, v, &value, NULL);
      if (s == GLECMA_OK && !glecma_value_is_object(v)) {
        s = glecma_to_object_value(agent, value, &value, NULL);
      }
    }
    break;
  }
  case GLECMA_OP_IntrinsicToLength: {
    GLECMA_Value v = SLOT(r, in->operands[1]);
    double d = 0.0;
    if (glecma_value_is_object(v)) {
      s = glecma_handle_new(agent, v, &h1, NULL);
      if (s == GLECMA_OK) {
        p = intrinsic_delegate_routine(r, pc, GLECMA_ROUTINE_TO_LENGTH, &h1, 1, &value, &result);
      } else {
        p = P_REFUSED;
        result = s;
      }
      break;
    }
    if (glecma_value_is_symbol(v) || glecma_value_is_bigint(v)) {
      p = throw_row(r, GLECMA_ERROR_CODE_SYMBOL_OR_BIGINT_TO_NUMBER, NULL, &result);
      break;
    }
    p = primitives_to_numbers(r, &v, 1, &d, &result);
    if (p != P_DONE) {
      break;
    }
    s = glecma_handle_new(agent, glecma_number(to_length_of(d)), &value, NULL);
    break;
  }
  case GLECMA_OP_IntrinsicToPropertyKey: {
    if (!key_slot_ready(r, (uint32_t)in->operands[1], &p, &result)) {
      break;
    }
    GLECMA_Value v = SLOT(r, in->operands[1]);
    GLECMA_ConvStatus st = GLECMA_CONV_DONE;
    s = glecma_fast_to_property_key(agent, v, &value, &st, NULL);
    if (s == GLECMA_OK && st == GLECMA_CONV_DECLINED) {
      s = glecma_handle_new(agent, v, &h1, NULL);
      if (s == GLECMA_OK) {
        p = intrinsic_delegate_routine(r, pc, GLECMA_ROUTINE_TO_PROPERTY_KEY, &h1, 1, &value, &result);
      }
    } else if (s == GLECMA_OK && st == GLECMA_CONV_TYPE_ERROR) {
      p = throw_row(r, GLECMA_ERROR_CODE_NOT_A_PROPERTY_KEY, NULL, &result);
    }
    break;
  }
  case GLECMA_OP_IntrinsicToPrimitive: {
    GLECMA_Value v = SLOT(r, in->operands[1]), prim = GLECMA_UNDEFINED;
    if (glecma_fast_to_primitive(v, &prim) == GLECMA_CONV_DONE) {
      s = glecma_handle_new(agent, prim, &value, NULL);
      break;
    }
    s = glecma_handle_new(agent, v, &h1, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, glecma_number((double)in->operands[2]), &h2, NULL);
    }
    if (s == GLECMA_OK) {
      GLECMA_Handle argv[2] = {h1, h2};
      p = intrinsic_delegate_routine(r, pc, GLECMA_ROUTINE_TO_PRIMITIVE, argv, 2, &value, &result);
    }
    break;
  }
  case GLECMA_OP_IntrinsicGetMethod:
  case GLECMA_OP_IntrinsicHasProperty:
  case GLECMA_OP_IntrinsicCreateDataPropertyOrThrow:
  case GLECMA_OP_IntrinsicDeletePropertyOrThrow:
  case GLECMA_OP_IntrinsicDefinePropertyOrThrow: {
    bool w = op == GLECMA_OP_IntrinsicGetMethod || op == GLECMA_OP_IntrinsicHasProperty;
    uint32_t obj = (uint32_t)in->operands[w ? 1 : 0], k = (uint32_t)in->operands[w ? 2 : 1];
    if (!w) {
      dst = UINT32_MAX;
    }
    if (!key_slot_ready(r, k, &p, &result)) {
      break;
    }
    GLECMA_Value ov = SLOT(r, obj);
    GLECMA_Handle primitive = GLECMA_NO_HANDLE; // GetV of a primitive: the receiver of the read
    if (!glecma_value_is_object(ov)) {
      if (op != GLECMA_OP_IntrinsicGetMethod) {
        p = throw_row(r, GLECMA_ERROR_CODE_NOT_AN_OBJECT, NULL, &result);
        break;
      }
      if (glecma_value_is_undefined(ov) || glecma_value_is_null(ov)) {
        p = throw_row(r, GLECMA_ERROR_CODE_NULL_TO_OBJECT, NULL, &result); // GetV's ToObject (clause 7.3.3)
        break;
      }
    }
    GLECMA_ConvStatus st = GLECMA_CONV_DONE;
    s = glecma_handle_new(agent, ov, &h1, NULL);
    if (s == GLECMA_OK && !glecma_value_is_object(ov)) {
      primitive = h1;
      s = glecma_to_object_value(agent, primitive, &h1, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_fast_to_property_key(agent, SLOT(r, k), &key, &st, NULL);
    }
    if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
      // The dialect converts a key with IntrinsicToPropertyKey first; an object here is the dialect's own bug.
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      switch (op) {
      case GLECMA_OP_IntrinsicGetMethod:
        s = primitive != GLECMA_NO_HANDLE ? glecma_obj_get(agent, h1, key, primitive, &o, NULL)
                                          : glecma_op_get(agent, h1, key, &o, NULL);
        break;
      case GLECMA_OP_IntrinsicHasProperty: s = glecma_op_has_property(agent, h1, key, &o, NULL); break;
      case GLECMA_OP_IntrinsicDeletePropertyOrThrow:
        s = glecma_op_delete_property_or_throw(agent, h1, key, &o, NULL);
        break;
      case GLECMA_OP_IntrinsicCreateDataPropertyOrThrow:
        s = glecma_handle_new(agent, SLOT(r, in->operands[2]), &h2, NULL);
        if (s == GLECMA_OK) {
          s = glecma_op_create_data_property_or_throw(agent, h1, key, h2, &o, NULL);
        }
        break;
      default: { // DefinePropertyOrThrow (O, P, V, flags): a data descriptor; flags 0-2 values, 3-5 which are present
        GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
        s = glecma_handle_new(agent, SLOT(r, in->operands[2]), &h2, NULL);
        if (s == GLECMA_OK) {
          s = glecma_desc_prepare(agent, &d, NULL);
        }
        if (s == GLECMA_OK) {
          uint32_t f = (uint32_t)in->operands[3];
          d.fields = GLECMA_DESC_VALUE | ((f & 8u) != 0 ? GLECMA_DESC_WRITABLE : 0u) |
                     ((f & 16u) != 0 ? GLECMA_DESC_ENUMERABLE : 0u) | ((f & 32u) != 0 ? GLECMA_DESC_CONFIGURABLE : 0u);
          d.writable = (f & 1u) != 0;
          d.enumerable = (f & 2u) != 0;
          d.configurable = (f & 4u) != 0;
          d.value = h2;
          s = glecma_op_define_property_or_throw(agent, h1, key, &d, &o, NULL);
        }
        break;
      }
      }
    }
    refresh(r);
    if (s == GLECMA_OK && o.completion == GLECMA_DONE && op == GLECMA_OP_IntrinsicHasProperty) {
      s = outcome_word(agent, &o, glecma_value_from_bool(o.boolean), &value);
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      result = s;
      break;
    }
    if (s == GLECMA_OK && o.completion == GLECMA_DONE && !w) {
      s = outcome_word(agent, &o, GLECMA_UNDEFINED, &value);
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      result = s;
      break;
    }
    p = settle_outcome(r, pc, s, &o, &value, &result);
    if (p == P_DONE && op == GLECMA_OP_IntrinsicGetMethod) {
      GLECMA_Value mv = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, value, &mv);
      if (glecma_value_is_undefined(mv) || glecma_value_is_null(mv)) {
        (void)glecma_handle_set(agent, value, GLECMA_UNDEFINED);
      } else if (!glecma_is_callable(agent, mv)) {
        p = throw_expr(r, GLECMA_ERROR_CODE_NOT_CALLABLE, &result);
      }
    }
    break;
  }
  case GLECMA_OP_IntrinsicOwnKeys: {
    GLECMA_Value ov = SLOT(r, in->operands[1]);
    if (!glecma_value_is_object(ov)) {
      p = throw_row(r, GLECMA_ERROR_CODE_NOT_AN_OBJECT, NULL, &result);
      break;
    }
    if (glecma_value_has_many_keys(agent, ov)) {
      p = value_kernel(r, KERNEL_ID_own_property_keys, &ov, 1, &value, NULL, &result);
      break;
    }
    s = glecma_handle_new(agent, ov, &h1, NULL);
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_obj_own_property_keys(agent, h1, &o, NULL);
    }
    refresh(r);
    p = settle_outcome(r, pc, s, &o, &value, &result);
    break;
  }
  case GLECMA_OP_IntrinsicCall:
  case GLECMA_OP_IntrinsicTailCall: {
    bool tail = op == GLECMA_OP_IntrinsicTailCall;
    uint32_t callee_slot = (uint32_t)in->operands[tail ? 0 : 1];
    uint32_t first = (uint32_t)in->operands[tail ? 1 : 2], count = (uint32_t)in->operands[tail ? 2 : 3];
    if (tail) {
      dst = UINT32_MAX;
    }
    if (count == 0) {
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    GLECMA_Value cv = SLOT(r, callee_slot);
    if (!glecma_is_callable(agent, cv)) {
      p = throw_expr(r, GLECMA_ERROR_CODE_NOT_CALLABLE, &result);
      break;
    }
    uint32_t argc = count - 1u;
    s = glecma_handle_new(agent, cv, &h1, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, SLOT(r, first), &h2, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_slots_new(agent, argc, &args, NULL);
    }
    for (uint32_t i = 0; s == GLECMA_OK && i < argc; i++) {
      s = glecma_slots_set(agent, args, i, SLOT(r, first + 1u + i));
    }
    refresh(r);
    if (s != GLECMA_OK) {
      result = s;
      p = P_REFUSED;
      break;
    }
    save_op(r, pc, 0);
    r->tail_call = tail;
    p = perform_call(r, h1, h2, args, GLECMA_ROUTINE_NONE, 0, &value, &result);
    break;
  }
  case GLECMA_OP_IntrinsicEnqueueJob: {
    dst = UINT32_MAX;
    // (callee, args RANGE, COUNT): the job's function, then the realm the job is for (undefined for none), then the
    // function's arguments.
    uint32_t first = (uint32_t)in->operands[1], count = (uint32_t)in->operands[2];
    s = glecma_handle_new(agent, SLOT(r, in->operands[0]), &h1, NULL);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, count == 0 ? GLECMA_UNDEFINED : SLOT(r, first), &h2, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_slots_new(agent, count == 0 ? 0 : count - 1, &args, NULL);
    }
    for (uint32_t i = 1; s == GLECMA_OK && i < count; i++) {
      s = glecma_slots_set(agent, args, i - 1, SLOT(r, first + i));
    }
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_job_enqueue(agent, h1, args, h2); // last: a step refused after it would queue the job again
    }
    refresh(r);
    result = s;
    p = s == GLECMA_OK ? P_DONE : P_REFUSED;
    break;
  }
  case GLECMA_OP_IntrinsicCallHook: {
    // The handle is made first, so that a refusal of it runs the instruction again with the hook not yet called.
    uint32_t hook = (uint32_t)in->operands[1], count = (uint32_t)in->operands[3];
    s = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, NULL);
    if (s == GLECMA_OK && hook < GLECMA_HOOK_COUNT && count == hook_arity[hook]) {
      (void)glecma_handle_set(agent, value, call_hook(agent, hook, &SLOT(r, in->operands[2])));
    }
    break;
  }
  case GLECMA_OP_IntrinsicRoutine: {
    // A routine of the image by id, the arguments from the range: the delegate of a routine that another routine
    // finishes with.
    uint32_t routine = (uint32_t)in->operands[1], first = (uint32_t)in->operands[2], count = (uint32_t)in->operands[3];
    if (count > 8 || routine == 0 || routine >= GLECMA_ROUTINE_COUNT) {
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    GLECMA_Handle argv[8];
    for (uint32_t i = 0; s == GLECMA_OK && i < count; i++) {
      s = glecma_handle_new(agent, SLOT(r, first + i), &argv[i], NULL);
    }
    if (s == GLECMA_OK) {
      p = intrinsic_delegate_routine(r, pc, routine, argv, count, &value, &result);
    }
    break;
  }
  case GLECMA_OP_CallHostOperation: {
    // (dst, operation, receiver, args RANGE, COUNT): a host type's operation that is no internal method. The
    // receiver is a host object; the operation is the type's table entry of that number, and is called as a native
    // is, with its kind deciding what it may answer (opaque, resumable or script-free).
    GLECMA_Value rv = SLOT(r, in->operands[2]);
    uint32_t operation = (uint32_t)in->operands[1], first = (uint32_t)in->operands[3],
             count = (uint32_t)in->operands[4];
    if (!glecma_value_is_host_object(agent, rv)) {
      p = throw_row(r, GLECMA_ERROR_CODE_NOT_A_HOST_OBJECT, NULL, &result);
      break;
    }
    const GLECMA_HostTable * table = glecma_host_type_table(glecma_host_object_type(agent, rv));
    if (table == NULL || operation >= table->operation_count) {
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    GLECMA_Handle receiver = GLECMA_NO_HANDLE, args = GLECMA_NO_HANDLE;
    s = glecma_handle_new(agent, rv, &receiver, NULL);
    if (s == GLECMA_OK) {
      s = glecma_slots_new(agent, count, &args, NULL);
    }
    for (uint32_t i = 0; i < count && s == GLECMA_OK; i++) {
      s = glecma_slots_set(agent, args, i, SLOT(r, first + i));
    }
    if (s == GLECMA_OK) {
      save_op(r, pc, 0);
      r->host_op = &table->operations[operation];
      p = perform_call(r, receiver, receiver, args, GLECMA_ROUTINE_NONE, 0, &value, &result);
    }
    break;
  }
  case GLECMA_OP_IntrinsicResumeGenerator:
    p = resume_coroutine(r, pc, SLOT(r, in->operands[1]), (uint32_t)in->operands[2], SLOT(r, in->operands[3]), &result);
    break;
  default:
    (void)h3;
    (void)glecma_scope_close(agent);
    return invariant_failed(r);
  }
  if (s != GLECMA_OK && p == P_DONE) {
    result = s;
    p = P_REFUSED;
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
}

/* ---- The internal methods and the ordinary operations of the routines (src/interp/internal-ops.def) ------- */

typedef struct InternalOpRow {
  const char * name;
  uint32_t arity;
} InternalOpRow;

static const InternalOpRow internal_method_rows[] = {
#define GLECMA_IMETHOD(id, name, arity) {name, arity},
#include "interp/internal-ops.def"
#undef GLECMA_IMETHOD
};

static const InternalOpRow ordinary_op_rows[] = {
#define GLECMA_IORDINARY(id, name, arity) {name, arity},
#include "interp/internal-ops.def"
#undef GLECMA_IORDINARY
};

enum {
#define GLECMA_IMETHOD(id, name, arity) IM_##id,
#include "interp/internal-ops.def"
#undef GLECMA_IMETHOD
  IM_COUNT
};

enum {
#define GLECMA_IORDINARY(id, name, arity) IO_##id,
#include "interp/internal-ops.def"
#undef GLECMA_IORDINARY
  IO_COUNT
};

/* A descriptor an engine routine passes as an object (own data properties, no prototype), read back without
 * running script: undefined is no descriptor. */
static GLECMA_Result desc_from_object(GLECMA_Agent * agent, GLECMA_Handle hv, bool * found, GLECMA_PropertyDescriptor * d) {
  // The argument comes as a handle: a raw word read before an earlier allocation of the same instruction (the
  // first descriptor's reading allocates) would be stale after a collection that moves objects.
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, hv, &v);
  static const struct {
    const char * name;
    uint32_t bit;
  } fields[] = {{"value", GLECMA_DESC_VALUE}, {"writable", GLECMA_DESC_WRITABLE}, {"get", GLECMA_DESC_GET},
      {"set", GLECMA_DESC_SET}, {"enumerable", GLECMA_DESC_ENUMERABLE}, {"configurable", GLECMA_DESC_CONFIGURABLE}};
  memset(d, 0, sizeof(*d));
  d->value = d->get = d->set = GLECMA_NO_HANDLE;
  *found = !glecma_value_is_undefined(v);
  if (!*found) {
    return GLECMA_OK;
  }
  GLECMA_Handle object = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_handle_new(agent, v, &object, NULL);
  for (size_t i = 0; s == GLECMA_OK && i < sizeof(fields) / sizeof(fields[0]); i++) {
    GLECMA_Handle key = GLECMA_NO_HANDLE;
    s = glecma_key_from_latin1(agent, (const uint8_t *)fields[i].name, strlen(fields[i].name), &key, NULL);
    bool has = false;
    GLECMA_PropertyDescriptor field = GLECMA_PROPERTY_DESCRIPTOR_INIT;
    memset(&field, 0, sizeof(field));
    if (s == GLECMA_OK) {
      s = glecma_object_get_own_property(agent, object, key, &has, &field, NULL);
    }
    if (s != GLECMA_OK || !has) {
      continue;
    }
    GLECMA_Value w = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, field.value, &w);
    d->fields |= fields[i].bit;
    switch (fields[i].bit) {
    case GLECMA_DESC_VALUE: d->value = field.value; break;
    case GLECMA_DESC_GET: d->get = field.value; break;
    case GLECMA_DESC_SET: d->set = field.value; break;
    case GLECMA_DESC_WRITABLE: d->writable = w == GLECMA_TRUE; break;
    case GLECMA_DESC_ENUMERABLE: d->enumerable = w == GLECMA_TRUE; break;
    default: d->configurable = w == GLECMA_TRUE; break;
    }
  }
  return s;
}

static Flow internal_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Handle value = GLECMA_NO_HANDLE, a[5] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE,
      GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  GLECMA_Value w[5] = {0, 0, 0, 0, 0};
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  const uint32_t dst = (uint32_t)in->operands[0];
  const bool dispatched = in->opcode == GLECMA_OP_IntrinsicInternalMethod;
  const uint32_t id = (uint32_t)in->operands[1], first = (uint32_t)in->operands[2], count = (uint32_t)in->operands[3];
  const uint32_t rows = dispatched ? (uint32_t)(sizeof(internal_method_rows) / sizeof(internal_method_rows[0]))
                                   : (uint32_t)(sizeof(ordinary_op_rows) / sizeof(ordinary_op_rows[0]));
  const InternalOpRow * row = id < rows ? (dispatched ? &internal_method_rows[id] : &ordinary_op_rows[id]) : NULL;
  if (row == NULL || row->arity != count || count > 5) {
    (void)glecma_scope_close(agent);
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
  // The key of an operation that has one is its second operand.
  if (count > 1 && (dispatched ? id != IM_SET_PROTOTYPE_OF : id == IO_VALIDATE_AND_APPLY || id == IO_REMOVE_OWN_PROPERTY) &&
      !key_slot_ready(r, first + 1u, &p, &result)) {
    goto finish;
  }
  for (uint32_t i = 0; s == GLECMA_OK && i < count; i++) {
    w[i] = SLOT(r, first + i);
    s = glecma_handle_new(agent, w[i], &a[i], NULL);
  }
  GLECMA_ConvStatus st = GLECMA_CONV_DONE;
  GLECMA_Handle key = GLECMA_NO_HANDLE;
  if (s == GLECMA_OK && dispatched) {
    if (!glecma_value_is_object(w[0])) {
      p = throw_row(r, GLECMA_ERROR_CODE_NOT_AN_OBJECT, NULL, &result);
      goto finish;
    }
    if (count > 1 && (id == IM_GET_OWN_PROPERTY || id == IM_DEFINE_OWN_PROPERTY || id == IM_HAS_PROPERTY ||
                         id == IM_GET || id == IM_SET || id == IM_DELETE)) {
      s = glecma_fast_to_property_key(agent, w[1], &key, &st, NULL);
      if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
        (void)glecma_scope_close(agent);
        return engine_limit(r, GLECMA_REASON_INTERNAL); // the dialect converts a key first
      }
    }
  }
  if (s != GLECMA_OK) {
    goto finish;
  }
  if (dispatched && id == IM_OWN_PROPERTY_KEYS && glecma_value_has_many_keys(agent, w[0])) {
    p = value_kernel(r, KERNEL_ID_own_property_keys, &w[0], 1, &value, NULL, &result);
    goto finish;
  }
  if (dispatched) {
    s = glecma_outcome_prepare(agent, &o, NULL);
    GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
    memset(&d, 0, sizeof(d));
    d.value = d.get = d.set = GLECMA_NO_HANDLE;
    bool found = false;
    if (s == GLECMA_OK) {
      switch (id) {
      case IM_GET_PROTOTYPE_OF: s = glecma_obj_get_prototype_of(agent, a[0], &o, NULL); break;
      case IM_SET_PROTOTYPE_OF: s = glecma_obj_set_prototype_of(agent, a[0], a[1], &o, NULL); break;
      case IM_IS_EXTENSIBLE: s = glecma_obj_is_extensible(agent, a[0], &o, NULL); break;
      case IM_PREVENT_EXTENSIONS: s = glecma_obj_prevent_extensions(agent, a[0], &o, NULL); break;
      case IM_GET_OWN_PROPERTY: s = glecma_obj_get_own_property(agent, a[0], key, &d, &o, NULL); break;
      case IM_DEFINE_OWN_PROPERTY:
        s = desc_from_object(agent, a[2], &found, &d);
        if (s == GLECMA_OK) {
          s = glecma_obj_define_own_property(agent, a[0], key, &d, &o, NULL);
        }
        break;
      case IM_HAS_PROPERTY: s = glecma_obj_has_property(agent, a[0], key, &o, NULL); break;
      case IM_GET: s = glecma_obj_get(agent, a[0], key, a[2], &o, NULL); break;
      case IM_SET: s = glecma_obj_set(agent, a[0], key, a[2], a[3], &o, NULL); break;
      case IM_DELETE: s = glecma_obj_delete(agent, a[0], key, &o, NULL); break;
      default: s = glecma_obj_own_property_keys(agent, a[0], &o, NULL); break;
      }
    }
    refresh(r);
    if (s == GLECMA_OK && o.completion == GLECMA_DONE && id != IM_GET_PROTOTYPE_OF && id != IM_GET &&
        id != IM_OWN_PROPERTY_KEYS) {
      if (id == IM_GET_OWN_PROPERTY) {
        // The descriptor an ordinary [[GetOwnProperty]] found, as the object a routine reads.
        s = glecma_from_property_descriptor(agent, o.boolean ? &d : NULL, GLECMA_NO_HANDLE, &value, NULL);
      } else {
        s = outcome_word(agent, &o, glecma_value_from_bool(o.boolean), &value);
      }
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      result = s;
      goto finish;
    }
    p = settle_outcome(r, pc, s, &o, &value, &result);
    goto finish;
  }
  switch (id) {
  case IO_VALIDATE_AND_APPLY: {
    // (O, P, extensible, descriptor, current descriptor or undefined)
    GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT, current = GLECMA_PROPERTY_DESCRIPTOR_INIT;
    bool has_d = false, has_current = false;
    s = glecma_fast_to_property_key(agent, w[1], &key, &st, NULL);
    if (s == GLECMA_OK && st == GLECMA_CONV_DONE) {
      s = desc_from_object(agent, a[3], &has_d, &d);
    }
    if (s == GLECMA_OK && st == GLECMA_CONV_DONE) {
      s = desc_from_object(agent, a[4], &has_current, &current);
    }
    if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_validate_and_apply(agent, a[0], key, w[2] == GLECMA_TRUE, &d, has_current ? &current : NULL, &o,
          NULL);
    }
    refresh(r);
    if (s == GLECMA_OK && o.completion == GLECMA_DONE) {
      s = outcome_word(agent, &o, glecma_value_from_bool(o.boolean), &value);
      result = s;
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
    } else {
      p = settle_outcome(r, pc, s, &o, &value, &result);
    }
    break;
  }
  case IO_REMOVE_OWN_PROPERTY:
    s = glecma_fast_to_property_key(agent, w[1], &key, &st, NULL);
    if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, NULL); // first: nothing is refused once it is removed
    }
    if (s == GLECMA_OK) {
      s = glecma_object_remove_own_property(agent, a[0], key, NULL);
    }
    break;
  case IO_LIST_LENGTH: {
    uint32_t n = 0;
    s = glecma_slots_length(agent, a[0], &n);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, glecma_number((double)n), &value, NULL);
    }
    break;
  }
  case IO_LIST_GET: {
    GLECMA_Value v = GLECMA_UNDEFINED;
    s = glecma_slots_get(agent, a[0], (uint32_t)glecma_number_value(w[1]), &v);
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, v, &value, NULL);
    }
    break;
  }
  case IO_LIST_PAIR: {
    // (first, second): a two-element list, for a routine that answers two values (the iterator and its next).
    s = glecma_slots_new(agent, 2, &value, NULL);
    for (uint32_t i = 0; i < 2 && s == GLECMA_OK; i++) {
      GLECMA_Value v = GLECMA_UNDEFINED; // from the handle: the array's allocation may have moved the object
      (void)glecma_handle_get(agent, a[i], &v);
      s = glecma_slots_set(agent, value, i, v);
    }
    break;
  }
  case IO_REALM_INTRINSIC: {
    // (newTarget, intrinsic): GetPrototypeFromConstructor's fallback (clause 10.1.14 steps 3 and 4).
    bool revoked = false;
    const GLECMA_Value realm = glecma_get_function_realm(agent, w[0], &revoked);
    if (revoked) {
      p = throw_row(r, GLECMA_ERROR_CODE_PROXY_REVOKED, NULL, &result);
      break;
    }
    s = glecma_handle_new(agent, glecma_realm_counterpart(agent, w[1], realm), &value, NULL);
    break;
  }
  case IO_PROXY_TARGET:
    s = glecma_handle_new(agent, glecma_proxy_target(agent, w[0]), &value, NULL);
    break;
  case IO_PROXY_HANDLER:
    s = glecma_handle_new(agent, glecma_proxy_handler(agent, w[0]), &value, NULL);
    break;
  case IO_IS_COMPATIBLE_DESCRIPTOR: {
    // IsCompatiblePropertyDescriptor (clause 10.1.6.2): (extensible, descriptor, current or undefined).
    GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT, current = GLECMA_PROPERTY_DESCRIPTOR_INIT;
    bool has_d = false, has_current = false;
    s = desc_from_object(agent, a[1], &has_d, &d);
    if (s == GLECMA_OK) {
      s = desc_from_object(agent, a[2], &has_current, &current);
    }
    if (s == GLECMA_OK) {
      const bool ok = glecma_is_compatible_property_descriptor(agent, w[0] == GLECMA_TRUE, &d,
          has_current ? &current : NULL);
      s = glecma_handle_new(agent, glecma_value_from_bool(ok), &value, NULL);
    }
    break;
  }
  case IO_IS_CONSTRUCTOR: {
    const bool is = glecma_value_is_constructor(agent, w[0]);
    s = glecma_handle_new(agent, glecma_value_from_bool(is), &value, NULL);
    break;
  }
  case IO_KEY_LIST:
    // (length): an engine's list of property keys, to be filled in by ListSet before anything reads it.
    s = glecma_slots_new(agent, (uint32_t)glecma_number_value(w[0]), &value, NULL);
    break;
  case IO_LIST_SET: {
    // (list, index, key): the key is a string or a symbol, and is made the property key it stands for.
    s = glecma_fast_to_property_key(agent, w[2], &key, &st, NULL);
    if (s == GLECMA_OK && st != GLECMA_CONV_DONE) {
      s = GLECMA_ERR_INTERNAL; // the dialect converts a key first
    }
    if (s == GLECMA_OK) {
      s = glecma_slots_set(agent, a[0], (uint32_t)glecma_number_value(w[1]), held(r, key));
    }
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, NULL);
    }
    break;
  }
  case IO_UNINITIALIZED:
    // The marker an iterator step answers for a finished iterator: no script value is it.
    s = glecma_handle_new(agent, GLECMA_UNINITIALIZED, &value, NULL);
    break;
  case IO_DESCRIPTOR: {
    // (value, get, set, flags): flags bits 0-2 are the values of writable, enumerable, configurable; bits 3-5
    // say which of them are present; 6, 7 and 8 say that the value, the getter and the setter are.
    uint32_t f = (uint32_t)glecma_number_value(w[3]);
    GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
    memset(&d, 0, sizeof(d));
    d.value = a[0];
    d.get = a[1];
    d.set = a[2];
    d.writable = (f & 1u) != 0;
    d.enumerable = (f & 2u) != 0;
    d.configurable = (f & 4u) != 0;
    d.fields = ((f & 8u) != 0 ? GLECMA_DESC_WRITABLE : 0u) | ((f & 16u) != 0 ? GLECMA_DESC_ENUMERABLE : 0u) |
               ((f & 32u) != 0 ? GLECMA_DESC_CONFIGURABLE : 0u) | ((f & 64u) != 0 ? GLECMA_DESC_VALUE : 0u) |
               ((f & 128u) != 0 ? GLECMA_DESC_GET : 0u) | ((f & 256u) != 0 ? GLECMA_DESC_SET : 0u);
    s = glecma_from_property_descriptor(agent, &d, GLECMA_NO_HANDLE, &value, NULL);
    break;
  }
  case IO_IS_ORDINARY_OBJECT:
    s = glecma_handle_new(agent, glecma_value_from_bool(glecma_value_is_ordinary_object(agent, w[0])), &value, NULL);
    break;
  case IO_ENV_BINDING_OBJECT:
  case IO_ENV_IS_WITH: {
    GLECMA_Handle object = GLECMA_NO_HANDLE;
    bool with = false;
    s = glecma_env_binding_object(agent, a[0], &object, &with, NULL);
    if (s == GLECMA_OK) {
      if (id == IO_ENV_BINDING_OBJECT) {
        value = object;
      } else {
        s = glecma_handle_new(agent, glecma_value_from_bool(with), &value, NULL);
      }
    }
    break;
  }
  case IO_ENV_KIND: {
    GLECMA_EnvKind kind = GLECMA_ENV_DECLARATIVE;
    if (!glecma_value_is_env(agent, w[0], &kind)) {
      s = GLECMA_ERR_INVALID;
      break;
    }
    s = glecma_handle_new(agent, glecma_number((double)kind), &value, NULL);
    break;
  }
  case IO_ENV_OUTER: {
    // A function's outermost environment has no [[OuterEnv]] in this engine: the global environment is what follows.
    GLECMA_EnvKind kind = GLECMA_ENV_DECLARATIVE;
    GLECMA_Value v = GLECMA_UNDEFINED;
    s = glecma_env_outer(agent, a[0], &value, NULL);
    if (s == GLECMA_OK && value != GLECMA_NO_HANDLE) {
      (void)glecma_handle_get(agent, value, &v);
    }
    if (s == GLECMA_OK && !glecma_value_is_env(agent, v, NULL)) {
      if (glecma_value_is_env(agent, w[0], &kind) && kind == GLECMA_ENV_GLOBAL) {
        s = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, NULL);
      } else {
        s = global_env(r, &value);
      }
    }
    break;
  }
  case IO_ENV_HAS_LOCAL:
  case IO_ENV_GET:
  case IO_ENV_SET:
  case IO_ENV_DELETE: {
    // The declarative part of a record: none of these reaches a binding object, so none delegates.
    GLECMA_EnvKind kind = GLECMA_ENV_DECLARATIVE;
    if (!glecma_value_is_env(agent, w[0], &kind) || kind == GLECMA_ENV_OBJECT) {
      s = GLECMA_ERR_INVALID;
      break;
    }
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    s = glecma_outcome_prepare(agent, &o, NULL);
    if (s != GLECMA_OK) {
      break;
    }
    if (id == IO_ENV_HAS_LOCAL) {
      if (kind == GLECMA_ENV_GLOBAL) {
        bool has = false;
        s = glecma_env_has_lexical_declaration(agent, a[0], a[1], &has, NULL);
        o.completion = GLECMA_DONE;
        o.boolean = has;
      } else {
        s = glecma_env_has_binding(agent, a[0], a[1], &o, NULL);
      }
    } else if (id == IO_ENV_GET) {
      s = glecma_env_get_binding_value(agent, a[0], a[1], w[2] == GLECMA_TRUE, &o, NULL);
    } else if (id == IO_ENV_SET) {
      s = glecma_env_set_mutable_binding(agent, a[0], a[1], a[2], w[3] == GLECMA_TRUE, &o, NULL);
    } else {
      s = glecma_env_delete_binding(agent, a[0], a[1], &o, NULL);
    }
    refresh(r);
    if (s == GLECMA_OK && o.completion == GLECMA_DONE && id != IO_ENV_GET) {
      // Run again after the binding has gone, a delete would find none.
      s = outcome_word(agent, &o, glecma_value_from_bool(o.boolean), &value);
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      result = s;
      goto finish;
    }
    p = settle_outcome(r, pc, s, &o, &value, &result);
    goto finish;
  }
  case IO_ENV_GLOBAL_OBJECT: {
    GLECMA_Handle genv;
    bool with = false;
    s = global_env(r, &genv);
    if (s == GLECMA_OK) {
      s = glecma_env_binding_object(agent, genv, &value, &with, NULL);
    }
    break;
  }
  default:
    (void)glecma_scope_close(agent);
    return engine_limit(r, GLECMA_REASON_INTERNAL);
  }
finish:
  if (s != GLECMA_OK && p == P_DONE) {
    result = s;
    p = P_REFUSED;
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
}
