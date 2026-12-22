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
 * The instructions of the remaining expressions and statements, included by interp.c after the kernel instruction:
 * GetTemplateObject (clause 13.2.8.4) and CreateRestArray (clause 10.2.11). The iteration instructions (GetIterator,
 * IteratorStep, IteratorClose, ArraySpread, ForInPrepare, ForInNext) delegate whole to routines of the image
 * (src/builtins/routines.js) in step_frame, and the argument list of a spread call is the kernel args_from_array
 * (object_op).
 */

/* An array of the strings of one list of a template site: `present` is NULL for a list every string of which is a
 * value, else the entries that are undefined. The strings are frozen with the array by the caller. */
static GLECMA_Result template_list(Run * r, const GLECMA_UString * strings, const uint8_t * present, uint32_t count,
    GLECMA_Handle proto, GLECMA_Handle * out) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Result s = glecma_array_create(agent, 0, proto, out, NULL);
  for (uint32_t i = 0; s == GLECMA_OK && i < count; i++) {
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    if (present == NULL || present[i] != 0) {
      s = glecma_string_from_utf16(agent, strings[i].units, strings[i].length, &h, NULL);
    } else {
      s = glecma_handle_new(agent, GLECMA_UNDEFINED, &h, NULL);
    }
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    if (s == GLECMA_OK) {
      s = glecma_outcome_prepare(agent, &o, NULL);
    }
    if (s == GLECMA_OK) {
      s = glecma_array_append(agent, *out, h, false, &o, NULL);
    }
    if (s == GLECMA_OK && o.completion != GLECMA_DONE) {
      s = GLECMA_ERR_INTERNAL;
    }
  }
  return s;
}

static GLECMA_Result freeze_object(Run * r, GLECMA_Handle object) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result s = glecma_outcome_prepare(r->agent, &o, NULL);
  if (s == GLECMA_OK) {
    s = glecma_op_set_integrity_level(r->agent, object, GLECMA_INTEGRITY_FROZEN, &o, NULL);
  }
  return s == GLECMA_OK && o.completion != GLECMA_DONE ? GLECMA_ERR_INTERNAL : s;
}

/* GetTemplateObject (clause 13.2.8.4): the one frozen array of cooked strings, with the frozen array of raw strings
 * as its `raw`, that the evaluation record holds for the site. Made at the first use and kept in the record, so a
 * site gives the same object every time it is evaluated in one evaluation, and a second evaluation (an eval, a
 * dynamic function) of the same text, which has its own record, gives its own. */
static Flow template_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  uint32_t site_index = (uint32_t)in->operands[1];
  const GLECMA_TemplateSite * site = &r->unit->sites[site_index];
  GLECMA_Handle evaluation = GLECMA_NO_HANDLE, value = GLECMA_NO_HANDLE;
  bool found = false;
  s = frame_evaluation(r, &evaluation);
  if (s == GLECMA_OK) {
    s = glecma_evaluation_template(agent, evaluation, r->unit->ordinal, site_index, &value, &found, NULL);
  }
  if (s == GLECMA_OK && !found) {
    GLECMA_Handle proto = GLECMA_NO_HANDLE, raw = GLECMA_NO_HANDLE;
    s = realm_intrinsic(r, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &proto);
    if (s == GLECMA_OK) {
      s = template_list(r, site->raw, NULL, site->count, proto, &raw);
    }
    if (s == GLECMA_OK) {
      s = template_list(r, site->cooked, site->cooked_present, site->count, proto, &value);
    }
    if (s == GLECMA_OK) {
      s = define_named_data(r, value, "raw", raw, false, false, false);
    }
    if (s == GLECMA_OK) {
      s = freeze_object(r, raw);
    }
    if (s == GLECMA_OK) {
      s = freeze_object(r, value);
    }
    if (s == GLECMA_OK) {
      s = glecma_evaluation_set_template(agent, evaluation, r->unit->ordinal, site_index, r->unit->site_count, value,
          NULL);
    }
  }
  r->S = grcore_stack_slots(r->stack, r->frame);
  Performed p = s == GLECMA_OK ? P_DONE : P_REFUSED;
  return finish_op(r, in, pc, p, value, s, (uint32_t)in->operands[0], refusals_before);
}

/* CreateRestArray (clause 10.2.11): the array of the arguments from the instruction's index on, by the kernel
 * rest_array over the argument list the call kept in the slot after the parameters. */
static Flow rest_op(Run * r, const GLECMA_Instruction * in, uint32_t pc) {
  GLECMA_Agent * agent = r->agent;
  uint64_t refusals_before = grcore_context_memory_refusals(r->context);
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle args[2] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  GLECMA_Value list = SLOT(r, r->unit->param_count);
  if (glecma_frame_argument_count(r->S[GLECMA_FRAME_ARGUMENTS]) == 0) {
    list = GLECMA_UNDEFINED;
  }
  s = glecma_handle_new(agent, list, &args[0], NULL);
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, glecma_number((double)in->operands[1]), &args[1], NULL);
  }
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  GLECMA_Result result = s;
  Performed p = s == GLECMA_OK ? P_DONE : P_REFUSED;
  if (s == GLECMA_OK) {
    GLECMA_KernelStatus status;
    p = kernel_perform(r, glecma_kernel_info(KERNEL_ID_rest_array), args, 2, &value, &result, &status);
  }
  return finish_op(r, in, pc, p, value, result, (uint32_t)in->operands[0], refusals_before);
}

/* ---- BigInt operators (clauses 6.1.6.2, 7.2.14 and 13.15.3) ----------------------------------------------------- */

/* One kernel run over values held in handles of the open scope: the kernel's answer in `*value`, how it ended in `p`.
 * An incremental kernel is given `undefined` for its progress, which begins the operation; when its first increment is
 * not all of it, `*more` is set and the value is the progress, for a routine of the image to go on with. */
static Performed big_kernel(Run * r, uint32_t id, const GLECMA_Value * vals, uint32_t n, GLECMA_Handle * value,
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

/* The order of a BigInt `x` against a BigInt or Number `y`: -1, 0, 1, or 2 for no order (a NaN). */
static Performed big_order(Run * r, GLECMA_Value x, GLECMA_Value y, int * order, GLECMA_Result * result) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Value args[2] = {x, y};
  Performed p = big_kernel(r, KERNEL_ID_bigint_compare, args, 2, &h, NULL, result);
  if (p == P_DONE) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(r->agent, h, &v);
    *order = glecma_value_is_number(v) ? (int)glecma_number_value(v) : 2;
  }
  return p;
}

static GLECMA_Value held(const Run * r, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(r->agent, h, &v);
  return v;
}

/* The order of two primitives one of which is a BigInt, by IsLessThan and IsLooselyEqual: a string against a BigInt
 * is read as a BigInt (no order when it is none), anything else as a Number. `*order` is -1, 0, 1 of the first against
 * the second, or 2. A string whose reading is not over leaves its progress in `*progress`, undefined otherwise. The
 * operands are in handles, because the reading allocates. */
static Performed big_primitive_order(Run * r, const GLECMA_Handle operands[2], int * order, GLECMA_Value * progress,
    GLECMA_Result * result) {
  Performed p = P_DONE;
  GLECMA_Handle h[2] = {operands[0], operands[1]};
  *order = 2;
  for (int i = 0; i < 2; i++) {
    const GLECMA_Value v = held(r, h[i]);
    if (glecma_value_is_bigint(v) || !glecma_value_is_bigint(held(r, h[1 - i]))) {
      continue;
    }
    if (glecma_value_is_string(v)) {
      // StringToBigInt (clause 7.1.14): the BigInt, or undefined for a string that is none.
      const GLECMA_Value args[2] = {v, GLECMA_UNDEFINED};
      bool more = false;
      p = big_kernel(r, KERNEL_ID_bigint_from_string, args, 2, &h[i], &more, result);
      if (p != P_DONE) {
        return p;
      }
      if (more) {
        *progress = held(r, h[i]);
        return P_DONE;
      }
      if (!glecma_value_is_bigint(held(r, h[i]))) {
        return P_DONE; /* no order */
      }
    } else {
      double d;
      if (glecma_fast_to_number(v, &d) != GLECMA_CONV_DONE) {
        return throw_row(r, GLECMA_ERROR_CODE_SYMBOL_TO_NUMBER, NULL, result);
      }
      *result = glecma_handle_new(r->agent, glecma_number(d), &h[i], NULL);
      if (*result != GLECMA_OK) {
        return P_REFUSED;
      }
    }
  }
  if (glecma_value_is_bigint(held(r, h[0]))) {
    p = big_order(r, held(r, h[0]), held(r, h[1]), order, result);
  } else {
    p = big_order(r, held(r, h[1]), held(r, h[0]), order, result);
    if (p == P_DONE && *order != 2) {
      *order = -*order;
    }
  }
  return p;
}

/* A binary instruction with a BigInt among its primitive operands (the objects have been converted already). */
static Flow bigint_binary(Run * r, const GLECMA_Instruction * in, uint32_t pc, GLECMA_Value a, GLECMA_Value b,
    uint64_t refusals_before) {
  GLECMA_Agent * agent = r->agent;
  uint32_t op = in->opcode, dst = (uint32_t)in->operands[0];
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  int order = 2;
  // An operation whose first increment was not all of it is finished by a routine of the image, which loops: which
  // routine, and the progress it goes on from.
  uint32_t routine = GLECMA_ROUTINE_NONE;
  GLECMA_Value progress = GLECMA_UNDEFINED;
  bool more = false;
  // The operands again, in handles: a kernel that allocates may move them.
  GLECMA_Handle operands[2] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  s = glecma_handle_new(agent, a, &operands[0], NULL);
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, b, &operands[1], NULL);
  }
  if (s != GLECMA_OK) {
    return finish_op(r, in, pc, P_REFUSED, value, s, dst, refusals_before);
  }
  if ((op == GLECMA_OP_Add || op == GLECMA_OP_AddImm) && (glecma_value_is_string(a) || glecma_value_is_string(b))) {
    // String concatenation: a BigInt's text is its decimal digits.
    GLECMA_Handle text[2] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    for (int i = 0; i < 2 && p == P_DONE; i++) {
      const GLECMA_Value v = held(r, operands[i]);
      if (glecma_value_is_bigint(v)) {
        GLECMA_Value args[3] = {v, glecma_number(10.0), GLECMA_UNDEFINED};
        p = big_kernel(r, KERNEL_ID_bigint_to_string, args, 3, &text[i], &more, &result);
        if (more) {
          routine = GLECMA_ROUTINE_BIGINT_CONCAT;
          (void)glecma_handle_get(agent, text[i], &progress);
          break;
        }
      } else {
        GLECMA_ConvStatus st = GLECMA_CONV_DONE;
        s = glecma_fast_to_string(agent, v, &text[i], &st, NULL);
        if (s != GLECMA_OK) {
          p = P_REFUSED;
          result = s;
        } else if (st != GLECMA_CONV_DONE) {
          p = throw_row(r, GLECMA_ERROR_CODE_SYMBOL_TO_STRING, NULL, &result);
        }
      }
    }
    if (p == P_DONE && !more) {
      s = glecma_string_concat(agent, text[0], text[1], &value, NULL);
      if (s != GLECMA_OK) {
        p = P_REFUSED;
        result = s;
      }
    }
  } else if (op == GLECMA_OP_Equal || op == GLECMA_OP_NotEqual) {
    bool eq = false;
    if (glecma_value_is_undefined(a) || glecma_value_is_null(a) || glecma_value_is_undefined(b) ||
        glecma_value_is_null(b) || glecma_value_is_symbol(a) || glecma_value_is_symbol(b)) {
      eq = false;
    } else if (glecma_value_is_bigint(a) && glecma_value_is_bigint(b)) {
      eq = glecma_bigint_value_equal(a, b);
    } else {
      p = big_primitive_order(r, operands, &order, &progress, &result);
      eq = order == 0;
    }
    if (p == P_DONE) {
      s = glecma_handle_new(agent, glecma_value_from_bool(eq == (op == GLECMA_OP_Equal)), &value, NULL);
    }
  } else if (is_relational(op)) {
    p = big_primitive_order(r, operands, &order, &progress, &result);
    if (p == P_DONE) {
      bool answer = order != 2 && ((op == GLECMA_OP_LessThan || op == GLECMA_OP_LessThanImm) ? order < 0
                                   : op == GLECMA_OP_GreaterThan                              ? order > 0
                                   : op == GLECMA_OP_LessEqual                                ? order <= 0
                                                                                              : order >= 0);
      s = glecma_handle_new(agent, glecma_value_from_bool(answer), &value, NULL);
    }
  } else {
    // An arithmetic or bitwise operator: ToNumeric of each (a symbol throws), and the two must both be BigInts.
    GLECMA_Value v[2] = {a, b};
    bool big[2];
    for (int i = 0; i < 2 && p == P_DONE; i++) {
      big[i] = glecma_value_is_bigint(v[i]);
      double d;
      if (!big[i] && glecma_fast_to_number(v[i], &d) != GLECMA_CONV_DONE) {
        p = throw_row(r, GLECMA_ERROR_CODE_SYMBOL_TO_NUMBER, NULL, &result);
      }
    }
    if (p == P_DONE && !(big[0] && big[1])) {
      p = throw_row(r, GLECMA_ERROR_CODE_BIGINT_MIXED_TYPES, NULL, &result);
    } else if (p == P_DONE && op == GLECMA_OP_ShiftRightUnsigned) {
      p = throw_row(r, GLECMA_ERROR_CODE_BIGINT_UNSIGNED_SHIFT, NULL, &result);
    } else if (p == P_DONE) {
      const uint32_t index = binary_index(op);
      GLECMA_Value args[4] = {glecma_number((double)index), a, b, GLECMA_UNDEFINED};
      if (index >= 2u && index <= 5u) { // * / % **
        p = big_kernel(r, KERNEL_ID_bigint_arith, args, 4, &value, &more, &result);
        if (more) {
          routine = GLECMA_ROUTINE_BIGINT_CONTINUE;
          (void)glecma_handle_get(agent, value, &progress);
        }
      } else {
        p = big_kernel(r, KERNEL_ID_bigint_linear, args, 3, &value, NULL, &result);
      }
    }
  }
  if (p == P_DONE && s == GLECMA_OK && !glecma_value_is_undefined(progress)) {
    uint32_t index = op == GLECMA_OP_Equal ? 4u : op == GLECMA_OP_NotEqual ? 5u : binary_index(op);
    const GLECMA_Value argv[4] = {glecma_number((double)index), held(r, operands[0]), held(r, operands[1]), progress};
    if (routine == GLECMA_ROUTINE_NONE) {
      routine = GLECMA_ROUTINE_BIGINT_COMPARE_STRING;
    }
    (void)glecma_scope_close(agent);
    return operator_delegate(r, in, pc, routine, argv, 4, dst, refusals_before);
  }
  if (p == P_DONE && s != GLECMA_OK) {
    p = P_REFUSED;
    result = s;
  }
  return finish_op(r, in, pc, p, value, result, dst, refusals_before);
}

/* A unary instruction on a BigInt: minus, bitwise not, increment and decrement by the kernel; ToNumeric is the value
 * itself and ToNumber is a TypeError (clause 7.1.4). */
static Flow bigint_unary(Run * r, const GLECMA_Instruction * in, uint32_t pc, GLECMA_Value a, uint64_t refusals_before) {
  GLECMA_Agent * agent = r->agent;
  GLECMA_Result s = glecma_scope_open(agent, NULL);
  if (s != GLECMA_OK) {
    return allocation_refused(r, s, refusals_before);
  }
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  GLECMA_Result result = GLECMA_OK;
  Performed p = P_DONE;
  if (in->opcode == GLECMA_OP_ToNumeric) {
    s = glecma_handle_new(agent, a, &value, NULL);
    if (s != GLECMA_OK) {
      p = P_REFUSED;
      result = s;
    }
  } else if (in->opcode == GLECMA_OP_ToNumber) {
    p = throw_row(r, GLECMA_ERROR_CODE_SYMBOL_OR_BIGINT_TO_NUMBER, NULL, &result);
  } else {
    GLECMA_Value args[2] = {glecma_number((double)binary_index(in->opcode)), a};
    p = big_kernel(r, KERNEL_ID_bigint_unary, args, 2, &value, NULL, &result);
  }
  return finish_op(r, in, pc, p, value, result, (uint32_t)in->operands[0], refusals_before);
}
