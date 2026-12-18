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

/* The ErrorKind of a constructor's name in errors.def. */
static GLECMA_ErrorKind error_kind_of(const char * ctor) {
  static const struct {
    const char * name;
    GLECMA_ErrorKind kind;
  } names[] = {{"Error", GLECMA_ERROR_PLAIN}, {"EvalError", GLECMA_ERROR_EVAL}, {"RangeError", GLECMA_ERROR_RANGE},
      {"ReferenceError", GLECMA_ERROR_REFERENCE}, {"SyntaxError", GLECMA_ERROR_SYNTAX},
      {"TypeError", GLECMA_ERROR_TYPE}, {"URIError", GLECMA_ERROR_URI}};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (strcmp(names[i].name, ctor) == 0) {
      return names[i].kind;
    }
  }
  return GLECMA_ERROR_PLAIN;
}

/* Whether `v` is an object of the brand `brand` (an index into brands.def). */
static bool has_brand(const GLECMA_Agent * agent, GLECMA_Value v, uint32_t brand) {
  if (!glecma_value_is_object(v)) {
    return false;
  }
  const GRHEAP_Type * t = grheap_type_of(agent->heap, glecma_value_cell(v));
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

/* The slots of a job: [callback, arguments, next]; the queue root is [head, tail]. */
static GLECMA_Result enqueue_job(Run * r, GLECMA_Handle callback, GLECMA_Handle args) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Handle job = GLECMA_NO_HANDLE, queue = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_slots_new(agent, 3, &job, NULL);
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (s == GLECMA_OK) {
    (void)glecma_handle_get(agent, callback, &v);
    s = glecma_slots_set(agent, job, 0, v);
  }
  if (s == GLECMA_OK) {
    (void)glecma_handle_get(agent, args, &v);
    s = glecma_slots_set(agent, job, 1, v);
  }
  GLECMA_Value q = glecma_agent_root(agent, GLECMA_ROOT_JOB_QUEUE);
  if (s == GLECMA_OK && glecma_value_is_undefined(q)) {
    s = glecma_slots_new(agent, 2, &queue, NULL);
    if (s == GLECMA_OK) {
      (void)glecma_handle_get(agent, job, &v);
      s = glecma_slots_set(agent, queue, 0, v);
      if (s == GLECMA_OK) {
        s = glecma_slots_set(agent, queue, 1, v);
      }
    }
    if (s == GLECMA_OK) {
      (void)glecma_handle_get(agent, queue, &v);
      s = glecma_agent_set_root(agent, GLECMA_ROOT_JOB_QUEUE, v);
    }
  } else if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, q, &queue, NULL);
    GLECMA_Value tail = GLECMA_UNDEFINED, jv = GLECMA_UNDEFINED;
    if (s == GLECMA_OK) {
      (void)glecma_slots_get(agent, queue, 1, &tail);
      (void)glecma_handle_get(agent, job, &jv);
      GLECMA_Handle t = GLECMA_NO_HANDLE;
      s = glecma_handle_new(agent, tail, &t, NULL);
      if (s == GLECMA_OK) {
        s = glecma_slots_set(agent, t, 2, jv);
      }
      if (s == GLECMA_OK) {
        s = glecma_slots_set(agent, queue, 1, jv);
      }
    }
  }
  return s;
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
        return decline(r); // a built-in a later milestone fills: the dialect names it before it exists
      }
    } else {
      value = realm; // a function carries no realm of its own yet: its realm is the current one
    }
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
    if (!has_brand(agent, ov, brand)) {
      p = throw_kind(r, GLECMA_ERROR_TYPE, "incompatible receiver", &result);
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
        p = throw_kind(r, GLECMA_ERROR_TYPE, "no such internal slot", &result);
        s = GLECMA_OK;
      }
    } else if (brand == 2 && get && slot == 0) { // an error: [[ErrorData]], its kind
      GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
      (void)glecma_error_kind(agent, ov, &kind);
      s = glecma_handle_new(agent, glecma_number((double)kind), &value, NULL);
    } else {
      p = throw_kind(r, GLECMA_ERROR_TYPE, "no such internal slot", &result);
    }
    break;
  }
  case GLECMA_OP_IntrinsicThrow: {
    static const struct {
      const char * ctor;
      const char * message;
    } table[] = {
#define GLECMA_ERROR(id, ctor, msg) {ctor, msg},
#include "unit/errors.def"
#undef GLECMA_ERROR
    };
    uint32_t code = (uint32_t)in->operands[0];
    if (code >= sizeof(table) / sizeof(table[0])) {
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    dst = UINT32_MAX;
    p = throw_kind(r, error_kind_of(table[code].ctor), table[code].message, &result);
    break;
  }
  case GLECMA_OP_IntrinsicToObject: {
    GLECMA_Value v = SLOT(r, in->operands[1]);
    if (glecma_value_is_undefined(v) || glecma_value_is_null(v)) {
      p = throw_kind(r, GLECMA_ERROR_TYPE, "Cannot convert undefined or null to object", &result);
    } else if (!glecma_value_is_object(v)) {
      return decline(r); // a wrapper object for a primitive: the built-in wrappers arrive with the constructors
    } else {
      s = glecma_handle_new(agent, v, &value, NULL);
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
    GLECMA_ConvStatus st = glecma_fast_to_number(v, &d);
    if (st != GLECMA_CONV_DONE) {
      p = throw_kind(r, GLECMA_ERROR_TYPE, "Cannot convert a Symbol or BigInt value to a number", &result);
      break;
    }
    s = glecma_handle_new(agent, glecma_number(to_length_of(d)), &value, NULL);
    break;
  }
  case GLECMA_OP_IntrinsicToPropertyKey: {
    GLECMA_Value v = SLOT(r, in->operands[1]);
    GLECMA_ConvStatus st = GLECMA_CONV_DONE;
    s = glecma_fast_to_property_key(agent, v, &value, &st, NULL);
    if (s == GLECMA_OK && st == GLECMA_CONV_DECLINED) {
      s = glecma_handle_new(agent, v, &h1, NULL);
      if (s == GLECMA_OK) {
        p = intrinsic_delegate_routine(r, pc, GLECMA_ROUTINE_TO_PROPERTY_KEY, &h1, 1, &value, &result);
      }
    } else if (s == GLECMA_OK && st == GLECMA_CONV_TYPE_ERROR) {
      p = throw_kind(r, GLECMA_ERROR_TYPE, "Cannot convert to a property key", &result);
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
    GLECMA_Value ov = SLOT(r, obj);
    if (!glecma_value_is_object(ov)) {
      if (op == GLECMA_OP_IntrinsicGetMethod) {
        return decline(r); // GetV of a primitive reads its wrapper's prototype
      }
      p = throw_kind(r, GLECMA_ERROR_TYPE, "not an object", &result);
      break;
    }
    GLECMA_ConvStatus st = GLECMA_CONV_DONE;
    s = glecma_handle_new(agent, ov, &h1, NULL);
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
      case GLECMA_OP_IntrinsicGetMethod: s = glecma_op_get(agent, h1, key, &o, NULL); break;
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
        GLECMA_PropertyDescriptor d;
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
      s = glecma_handle_new(agent, glecma_value_from_bool(o.boolean), &value, NULL);
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      result = s;
      break;
    }
    if (s == GLECMA_OK && o.completion == GLECMA_DONE && !w) {
      s = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, NULL);
      p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      result = s;
      break;
    }
    p = settle_outcome(r, pc, s, &o, &value, &result);
    if (p == P_DONE && op == GLECMA_OP_IntrinsicGetMethod) {
      GLECMA_Value mv = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, value, &mv);
      if (glecma_value_is_undefined(mv) || glecma_value_is_null(mv)) {
        s = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, NULL);
        result = s;
        p = s == GLECMA_OK ? P_DONE : P_REFUSED;
      } else if (!glecma_is_callable(agent, mv)) {
        p = throw_kind(r, GLECMA_ERROR_TYPE, "not a function", &result);
      }
    }
    break;
  }
  case GLECMA_OP_IntrinsicOwnKeys: {
    GLECMA_Value ov = SLOT(r, in->operands[1]);
    if (!glecma_value_is_object(ov)) {
      p = throw_kind(r, GLECMA_ERROR_TYPE, "not an object", &result);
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
      p = throw_kind(r, GLECMA_ERROR_TYPE, "not a function", &result);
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
    p = perform_call(r, h1, h2, args, GLECMA_ROUTINE_NONE, 0, &value, &result);
    break;
  }
  case GLECMA_OP_IntrinsicEnqueueJob: {
    dst = UINT32_MAX;
    uint32_t first = (uint32_t)in->operands[1], count = (uint32_t)in->operands[2];
    if (count == 0) {
      (void)glecma_scope_close(agent);
      return engine_limit(r, GLECMA_REASON_INTERNAL);
    }
    s = glecma_handle_new(agent, SLOT(r, first), &h1, NULL);
    if (s == GLECMA_OK) {
      s = glecma_slots_new(agent, count - 1u, &args, NULL);
    }
    for (uint32_t i = 0; s == GLECMA_OK && i + 1u < count; i++) {
      s = glecma_slots_set(agent, args, i, SLOT(r, first + 1u + i));
    }
    if (s == GLECMA_OK) {
      s = enqueue_job(r, h1, args);
    }
    if (s == GLECMA_OK) {
      s = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, NULL);
    }
    refresh(r);
    result = s;
    p = s == GLECMA_OK ? P_DONE : P_REFUSED;
    break;
  }
  case GLECMA_OP_IntrinsicCallHook: {
    // A host hook the host registered by id; none is registered until the host API's registration exists, and
    // an absent hook answers undefined.
    s = glecma_handle_new(agent, GLECMA_UNDEFINED, &value, NULL);
    break;
  }
  default:
    // IntrinsicConstruct and IntrinsicResumeGenerator: a constructor call with an explicit new target and a
    // generator's resumption belong to the constructors' and generators' stories.
    (void)h3;
    (void)glecma_scope_close(agent);
    return unsupported(r);
  }
  if (s != GLECMA_OK && p == P_DONE) {
    result = s;
    p = P_REFUSED;
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
}
