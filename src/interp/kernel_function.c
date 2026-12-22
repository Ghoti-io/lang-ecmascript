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
 * The kernels of Function.prototype.toString and the dynamic function constructors (documentation/design.md,
 * "Kernels"): the source text of a closure, read from the script its code was compiled from.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/coroutine.h"
#include "object/islots.h"
#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "builtins/builtins.h"
#include "object/function.h"
#include "object/islots.h"
#include "compile/compile.h"
#include "core/core_internal.h"
#include "env/env.h"
#include "interp/interp.h"
#include "object/methods.h"
#include "realm/realm.h"
#include "source/source_internal.h"
#include "string/str.h"
#include "unit/records.h"
#include "unit/script.h"

#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/lang-ecmascript/goals.h>
#include <ghoti.io/lang-ecmascript/options.h>
#include <ghoti.io/lang-ecmascript/tree.h>

#include <string.h>

/* function_to_string(f): Function.prototype.toString (clause 20.2.3.5). A script function or class answers its source
 * text; a built-in, a bound function, a host function and anything else callable answers the NativeFunction form.
 * Not callable is a TypeError. */
GLECMA_KernelStatus glecma_kernel_function_to_string(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (call->argc != 1 || glecma_handle_get(agent, call->args[0], &v) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_is_callable(agent, v)) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    if (glecma_outcome_prepare(agent, &o, NULL) == GLECMA_OK &&
        glecma_throw_code(agent, &o, GLECMA_ERROR_CODE_NOT_CALLABLE, "Function.prototype.toString", NULL) == GLECMA_OK) {
      return GLECMA_KSTATUS_THREW;
    }
    call->failure = GLECMA_ERR_OOM;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  // A function of script code answers the characters of its source range, as the program wrote them.
  do {
    GLECMA_Handle origin = GLECMA_NO_HANDLE;
    uint32_t index = UINT32_MAX;
    GLECMA_UnitRecordView view;
    if (!glecma_value_is_script_function(agent, v) ||
        glecma_script_function_origin(agent, call->args[0], &origin, &index) != GLECMA_OK || origin == GLECMA_NO_HANDLE ||
        glecma_unit_record_view(agent, origin, &view) != GLECMA_OK || view.unit == NULL ||
        index >= view.unit->constant_count) {
        break;
    }
    const GLECMA_Unit * parent = view.unit;
    const GLECMA_Constant * k = &parent->constants[index];
    uint64_t start = 0, end = 0;
    if (k->type == GLECMA_CONSTANT_UNIT) {
      start = k->u.unit->source_start;
      end = k->u.unit->source_end;
    } else if (k->type == GLECMA_CONSTANT_UNCOMPILED) {
      start = k->u.uncompiled.start;
      end = k->u.uncompiled.end;
    } else {
        break;
    }
    if (k->text_end != 0) {
      start = k->text_start;
      end = k->text_end;
    }
    const GLECMA_Source * source = parent->script != NULL ? glecma_script_source(parent->script) : NULL;
    GLECMA_SourceCursor cursor;
    if (source == NULL || start > end || end > source->units || glecma_source_cursor_seek(&cursor, source, (size_t)start) != GLECMA_OK) {
        break;
    }
    size_t capacity = (size_t)(end - start) * 2u + 2u; // a code point is at most two UTF-16 units
    uint16_t * units = gcu_allocator_malloc(agent->allocator, capacity * sizeof(uint16_t));
    if (units == NULL) {
      call->failure = GLECMA_ERR_OOM;
      return GLECMA_KSTATUS_RETRY_MEMORY;
    }
    size_t n = 0;
    uint32_t cp;
    GLECMA_KernelStatus status = GLECMA_KSTATUS_RETRY_MEMORY;
    while (cursor.offset < end && glecma_source_cursor_next(&cursor, &cp, NULL)) {
      if (cp >= 0x10000u) {
        cp -= 0x10000u;
        units[n++] = (uint16_t)(0xD800u + (cp >> 10));
        units[n++] = (uint16_t)(0xDC00u + (cp & 0x3FFu));
      } else {
        units[n++] = (uint16_t)cp;
      }
    }
    if (!glecma_kernel_work(call, (uint64_t)n)) {
      status = GLECMA_KSTATUS_UNWIND;
    } else {
      GLECMA_Failure f = GLECMA_FAILURE_INIT;
      call->failure = glecma_string_from_utf16(agent, units, n, &call->result, &f);
      status = call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
    }
    gcu_allocator_free(agent->allocator, units);
    return status;
  } while (false);
  // A built-in shows its [[InitialName]]; a bound or a host function shows none, its name being any String.
  GLECMA_Handle name = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  (void)glecma_handle_get(agent, call->args[0], &v);
  const char * initial = glecma_builtin_initial_name(agent, v);
  call->failure = GLECMA_OK;
  if (initial != NULL) {
    call->failure = glecma_string_from_latin1(agent, (const uint8_t *)initial, strlen(initial), &name, &f);
  }
  if (call->failure == GLECMA_OK) {
    call->failure = glecma_native_function_to_string(agent, name, &call->result, &f);
  }
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* bound_function_create(target, this, args, proto): BoundFunctionCreate (clause 10.4.1.3) for Function.prototype.bind,
 * the arguments being the list the built-in was called with, the first of them the bound this. Total over operands:
 * anything but a function target answers `undefined`. */
GLECMA_KernelStatus glecma_kernel_bound_function_create(GLECMA_KernelCall * call) {
  GLECMA_Value t = GLECMA_UNDEFINED;
  if (call->argc != 4 || glecma_handle_get(call->agent, call->args[0], &t) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_is_callable(call->agent, t)) {
    call->failure = glecma_handle_new(call->agent, GLECMA_UNDEFINED, &call->result, NULL);
    return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
  }
  call->failure = glecma_bound_function_create(call->agent, call->args[0], call->args[1], call->args[2], 1u,
      call->args[3], &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* ---- Dynamic code ---------------------------------------------------------------------------------------- */

/* The UTF-16 units of a string value, in memory the agent's allocator made; NULL when it refused. */
static uint16_t * string_units(GLECMA_Agent * agent, GLECMA_Value v, size_t * n) {
  uint32_t length = glecma_string_value_length(v);
  uint16_t * units = gcu_allocator_malloc(agent->allocator, (length != 0 ? length : 1u) * sizeof(uint16_t));
  if (units != NULL) {
    for (uint32_t i = 0; i < length; i++) {
      units[i] = glecma_string_value_unit_at(v, i);
    }
  }
  *n = length;
  return units;
}

/* Whether the text is past the cap on a source, which is known, and refused, before any of it is read. */
static bool too_long(GLECMA_Value v, const GLECMA_Limits * limits, GLECMA_Failure * f) {
  if (glecma_string_value_length(v) <= limits->source_units) {
    return false;
  }
  glecma_failure_set(f, GLECMA_ERR_LIMIT, "source is longer than the source_units limit", NULL, "source_units", 0, NULL);
  return true;
}

/* A refusal of a syntax error: the exception is the program's. */
static GLECMA_KernelStatus throw_syntax(GLECMA_KernelCall * call, const char * message) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (glecma_outcome_prepare(call->agent, &o, NULL) == GLECMA_OK &&
      glecma_throw_code(call->agent, &o, GLECMA_ERROR_CODE_DYNAMIC_SYNTAX, message != NULL ? message : "invalid code",
          NULL) == GLECMA_OK) {
    return GLECMA_KSTATUS_THREW;
  }
  call->failure = GLECMA_ERR_OOM;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

/* A syntax message the failure holds, as plain text the error row prints. */
static GLECMA_KernelStatus refuse_compile(GLECMA_KernelCall * call, GLECMA_Result r, const GLECMA_Failure * f) {
  if (r == GLECMA_ERR_SYNTAX) {
    return throw_syntax(call, f->message);
  }
  if (r == GLECMA_ERR_LIMIT && f->reason != NULL && strcmp(f->reason, "unsupported") == 0) {
    glecma_interp_note_unsupported(call->agent, f->message);
    call->failure = GLECMA_ERR_UNSUPPORTED;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  if (r == GLECMA_ERR_LIMIT && f->limit != NULL && glecma_compiler_cap_of_limit(f->limit) != GLECMA_CAP_NONE) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    if (glecma_outcome_prepare(call->agent, &o, NULL) == GLECMA_OK &&
        glecma_throw_code(call->agent, &o, GLECMA_ERROR_CODE_CAP_BASE + glecma_compiler_cap_of_limit(f->limit), NULL,
            NULL) == GLECMA_OK) {
      return GLECMA_KSTATUS_THREW;
    }
  }
  call->failure = r == GLECMA_OK ? GLECMA_ERR_INTERNAL : r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

/* The closure that runs a unit made at run time, in the current realm: its own evaluation record, over `env`,
 * `this_value` and `new_target`. A second eval of the same text in the same context finds the unit record of the
 * first. */
static GLECMA_Result closure_of_code(GLECMA_Agent * agent, GLECMA_Unit * unit, GLECMA_Handle env,
    GLECMA_Handle this_value, GLECMA_Handle new_target, GLECMA_Handle * out) {
  GLECMA_Handle realm = GLECMA_NO_HANDLE, record = GLECMA_NO_HANDLE, evaluation = GLECMA_NO_HANDLE,
                proto = GLECMA_NO_HANDLE;
  GLECMA_UnitRecordView view;
  GLECMA_Result r = glecma_realm_current(agent, &realm, NULL);
  if (r == GLECMA_OK) {
    r = glecma_unit_record_bind(agent, realm, unit->identity, unit->ordinal, &record, NULL);
  }
  if (r == GLECMA_OK && glecma_unit_record_view(agent, record, &view) == GLECMA_OK && view.unit == NULL) {
    r = glecma_unit_record_install(agent, record, unit, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_evaluation_new(agent, realm, unit->identity, &evaluation, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &proto, NULL, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_script_function_new(agent, evaluation, unit->ordinal, proto, out, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_script_function_set_captures(agent, *out, env, this_value, new_target);
  }
  return r;
}

/* The limits text compiled at run time is read and compiled under: the agent's caps (the defaults, or the host's from
 * glecma_engine_set_run_time_limits), with the native stack that is left, and no more of it than a host's cap says. */
static GLECMA_Limits run_time_limits(GLECMA_Agent * agent) {
  GLECMA_Limits limits = agent->run_limits;
  const uint64_t headroom = glecma_interp_native_headroom(agent);
  if (headroom != 0 && (!agent->run_limits_set || headroom < limits.native_stack_bytes)) {
    limits.native_stack_bytes = headroom;
  }
  return limits;
}

/* The feature set of the current realm, which text compiled at run time is read and compiled under. */
static GLECMA_FeatureSet run_time_features(GLECMA_Agent * agent) {
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  GLECMA_FeatureSet features = GLECMA_FEATURE_SET_INIT;
  if (glecma_realm_current(agent, &realm, NULL) == GLECMA_OK) {
    glecma_realm_features(agent, realm, &features);
  }
  return features;
}

/* compile_source(kind, a, b): the code of a string as a function that runs it, in the current realm. Kind 0 is indirect
 * eval code (clause 19.2.1.1): `a` is the code, read as a Script of the eval goal; kind 1 and above is
 * CreateDynamicFunction (clause 20.2.1.1.1) for the function kind GLECMA_DYNFN_* that is one less: `a` is the
 * parameters' text and `b` the body, each read alone and then the function they make, which is the completion of a
 * script of its own text in parentheses. The closure it answers is of the script's top unit; it takes the global
 * object as its `this` and runs in the global environment; calling it runs the code and answers the completion value
 * (eval) or the function (Function). A SyntaxError is thrown for text that is no code. Total over operands: anything
 * but those answers `undefined`. */
GLECMA_KernelStatus glecma_kernel_compile_source(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value kv = GLECMA_UNDEFINED, av = GLECMA_UNDEFINED, bv = GLECMA_UNDEFINED;
  if (call->argc != 3 || glecma_handle_get(agent, call->args[0], &kv) != GLECMA_OK ||
      glecma_handle_get(agent, call->args[1], &av) != GLECMA_OK ||
      glecma_handle_get(agent, call->args[2], &bv) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const double kind = glecma_value_is_number(kv) ? glecma_number_value(kv) : 0.0;
  bool function = kind >= 1.0 && kind <= 1.0 + (double)GLECMA_DYNFN_ASYNC_GENERATOR;
  if (!glecma_value_is_string(av) || (function && !glecma_value_is_string(bv))) {
    call->failure = glecma_handle_new(agent, GLECMA_UNDEFINED, &call->result, NULL);
    return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
  }
  GLECMA_KernelStatus status = GLECMA_KSTATUS_RETRY_MEMORY;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Source *first = NULL, *second = NULL, *wrapped = NULL;
  GLECMA_Tree *dynamic = NULL, *tree = NULL;
  GLECMA_Unit * unit = NULL;
  uint16_t *units_a = NULL, *units_b = NULL, *wrapper = NULL;
  // What the text is read and compiled under: the agent's caps, with no more native stack than is left, out of the
  // context's counting allocator, so that a refusal by the budget is told from a true failure of the allocator.
  const GLECMA_Limits limits = run_time_limits(agent);
  const GLECMA_Allocator * allocator = grcore_group_allocator(grcore_context_group(agent->context));
  size_t na = 0, nb = 0;
  if (too_long(av, &limits, &f) || (function && too_long(bv, &limits, &f))) {
    return refuse_compile(call, GLECMA_ERR_LIMIT, &f);
  }
  units_a = string_units(agent, av, &na);
  if (function) {
    units_b = string_units(agent, bv, &nb);
  }
  if (units_a == NULL || (function && units_b == NULL)) {
    call->failure = GLECMA_ERR_OOM;
    goto done;
  }
  if (!glecma_kernel_work(call, (uint64_t)(na + nb))) {
    status = GLECMA_KSTATUS_UNWIND;
    goto done;
  }
  GLECMA_Result r = glecma_source_create_utf16(units_a, na, &limits, allocator, &f, &first);
  if (r != GLECMA_OK) {
    status = refuse_compile(call, r, &f);
    goto done;
  }
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  options.limits = &limits;
  const GLECMA_FeatureSet features = run_time_features(agent);
  options.features = &features;
  if (function) {
    r = glecma_source_create_utf16(units_b, nb, &limits, allocator, &f, &second);
    GLECMA_DynamicFunction df = GLECMA_DYNAMIC_FUNCTION_INIT;
    df.kind = (uint32_t)kind - 1u;
    df.parameters = first;
    df.body = second;
    if (r == GLECMA_OK) {
      r = glecma_parse_dynamic_function(&df, &options, allocator, &f, &dynamic);
    }
    if (r != GLECMA_OK) {
      status = refuse_compile(call, r, &f);
      goto done;
    }
    // The assembled text, in parentheses: a Script whose completion value is the function.
    const GLECMA_Source * text = glecma_tree_source(dynamic);
    wrapper = gcu_allocator_malloc(agent->allocator, (text->units * 2u + 2u) * sizeof(uint16_t));
    if (wrapper == NULL) {
      call->failure = GLECMA_ERR_OOM;
      goto done;
    }
    size_t n = 0;
    wrapper[n++] = '(';
    GLECMA_SourceCursor cursor;
    glecma_source_cursor_start(&cursor, text);
    uint32_t cp;
    while (glecma_source_cursor_next(&cursor, &cp, NULL)) {
      if (cp >= 0x10000u) {
        cp -= 0x10000u;
        wrapper[n++] = (uint16_t)(0xD800u + (cp >> 10));
        wrapper[n++] = (uint16_t)(0xDC00u + (cp & 0x3FFu));
      } else {
        wrapper[n++] = (uint16_t)cp;
      }
    }
    wrapper[n++] = ')';
    r = glecma_source_create_utf16(wrapper, n, &limits, allocator, &f, &wrapped);
    if (r == GLECMA_OK) {
      wrapped->dynamic_function = (uint32_t)kind;
    }
    options.goal = GLECMA_PARSE_SCRIPT;
  } else {
    wrapped = first;
    first = NULL;
    options.goal = GLECMA_PARSE_INDIRECT_EVAL;
  }
  if (r == GLECMA_OK) {
    r = glecma_parse(wrapped, &options, allocator, &f, &tree);
  }
  if (r == GLECMA_OK) {
    r = glecma_compile(tree, allocator, &features, &limits, &f, &unit);
  }
  if (r != GLECMA_OK) {
    status = refuse_compile(call, r, &f);
    goto done;
  }
  GLECMA_Handle global = GLECMA_NO_HANDLE, realm = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
  r = glecma_realm_current(agent, &realm, NULL);
  if (r == GLECMA_OK) {
    r = glecma_realm_global_object(agent, realm, &global, NULL);
  }
  if (r == GLECMA_OK) {
    r = closure_of_code(agent, unit, GLECMA_NO_HANDLE, global, GLECMA_NO_HANDLE, &fn);
  }
  if (r != GLECMA_OK) {
    call->failure = r;
    goto done;
  }
  call->result = fn;
  status = GLECMA_KSTATUS_DONE;
done:
  glecma_unit_release(unit);
  glecma_tree_destroy(tree);
  glecma_tree_destroy(dynamic);
  glecma_source_release(wrapped);
  glecma_source_release(second);
  glecma_source_release(first);
  gcu_allocator_free(agent->allocator, wrapper);
  gcu_allocator_free(agent->allocator, units_b);
  gcu_allocator_free(agent->allocator, units_a);
  return status;
}

/* direct_eval_source(x, site, env, this, new_target, field_initializer): the closure that runs the String `x` as a
 * direct eval's code (clause 19.2.1.1): read as a Script of the direct eval goal in the context and with the private
 * names `site` carries (the DirectEval instruction's string constant), compiled, over the caller's environment, `this`
 * and new.target. `field_initializer` is false when the function the eval is in is no class field initializer, so that
 * `arguments` is a name (PerformEval step 6). A SyntaxError is thrown for text that is no such code. Total over
 * operands: an `x` or a `site` that is no String answers `undefined`. */
GLECMA_KernelStatus glecma_kernel_direct_eval_source(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value v[6];
  if (call->argc != 6) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  for (uint32_t i = 0; i < 6; i++) {
    if (glecma_handle_get(agent, call->args[i], &v[i]) != GLECMA_OK) {
      return GLECMA_KSTATUS_NOT_APPLICABLE;
    }
  }
  if (!glecma_value_is_string(v[0]) || !glecma_value_is_string(v[1]) || glecma_string_value_length(v[1]) == 0) {
    call->failure = glecma_handle_new(agent, GLECMA_UNDEFINED, &call->result, NULL);
    return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
  }
  GLECMA_KernelStatus status = GLECMA_KSTATUS_RETRY_MEMORY;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Source * source = NULL;
  GLECMA_Tree * tree = NULL;
  GLECMA_Unit * unit = NULL;
  uint16_t *units = NULL, *site = NULL;
  GLECMA_PrivateName * names = NULL;
  const GLECMA_Limits limits = run_time_limits(agent);
  const GLECMA_Allocator * allocator = grcore_group_allocator(grcore_context_group(agent->context));
  size_t n = 0, site_length = 0;
  if (too_long(v[0], &limits, &f)) {
    return refuse_compile(call, GLECMA_ERR_LIMIT, &f);
  }
  units = string_units(agent, v[0], &n);
  site = string_units(agent, v[1], &site_length);
  if (units == NULL || site == NULL) {
    call->failure = GLECMA_ERR_OOM;
    goto done;
  }
  if (!glecma_kernel_work(call, (uint64_t)n)) {
    status = GLECMA_KSTATUS_UNWIND;
    goto done;
  }
  GLECMA_Result r = glecma_source_create_utf16(units, n, &limits, allocator, &f, &source);
  if (r != GLECMA_OK) {
    status = refuse_compile(call, r, &f);
    goto done;
  }
  // The private names: each after the flags, ended by U+0000.
  uint32_t count = 0;
  for (size_t i = 1; i < site_length; i++) {
    count += site[i] == 0 ? 1u : 0u;
  }
  if (count != 0) {
    names = gcu_allocator_calloc(agent->allocator, count, sizeof(*names));
    if (names == NULL) {
      call->failure = GLECMA_ERR_OOM;
      goto done;
    }
    uint32_t k = 0;
    for (size_t i = 1, start = 1; i < site_length; i++) {
      if (site[i] == 0) {
        names[k].units = site + start;
        names[k].length = (uint32_t)(i - start);
        k++;
        start = i + 1u;
      }
    }
  }
  GLECMA_EvalContext context = GLECMA_EVAL_CONTEXT_INIT;
  uint32_t flags = site[0] & GLECMA_CONTEXT_EVAL_MASK;
  if (v[5] == GLECMA_FALSE) {
    flags &= ~(uint32_t)GLECMA_CONTEXT_FIELD_INITIALIZER;
  }
  context.flags = glecma_context_flags_valid(flags, GLECMA_CONTEXT_EVAL_MASK) ? flags : GLECMA_CONTEXT_STRICT;
  context.private_name_count = count;
  context.private_names = names;
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  options.limits = &limits;
  const GLECMA_FeatureSet features = run_time_features(agent);
  options.features = &features;
  options.goal = GLECMA_PARSE_DIRECT_EVAL;
  options.eval_context = &context;
  r = glecma_parse(source, &options, allocator, &f, &tree);
  if (r == GLECMA_OK) {
    r = glecma_compile(tree, allocator, &features, &limits, &f, &unit);
  }
  if (r != GLECMA_OK) {
    status = refuse_compile(call, r, &f);
    goto done;
  }
  GLECMA_Handle fn = GLECMA_NO_HANDLE;
  r = closure_of_code(agent, unit, glecma_value_is_env(agent, v[2], NULL) ? call->args[2] : GLECMA_NO_HANDLE,
      call->args[3], call->args[4], &fn);
  if (r != GLECMA_OK) {
    call->failure = r;
    goto done;
  }
  call->result = fn;
  status = GLECMA_KSTATUS_DONE;
done:
  glecma_unit_release(unit);
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  gcu_allocator_free(agent->allocator, names);
  gcu_allocator_free(agent->allocator, site);
  gcu_allocator_free(agent->allocator, units);
  return status;
}

/* hidden_function(name, a, b, c, realm): a function over the built-in routine `name` (builtins.def, a row no object
 * holds), its three values in slots of its own (CAPTURE_0 to CAPTURE_2): a job, a resolving function or another
 * function of the Promise machinery, which the dialect cannot write as closures. It is a function of the realm given,
 * and of the current one when that is no realm. Total over operands: a name that is no routine of the image answers
 * `undefined`. */
GLECMA_KernelStatus glecma_kernel_hidden_function(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value nv = GLECMA_UNDEFINED;
  char name[64];
  if (call->argc != 5 || glecma_handle_get(agent, call->args[0], &nv) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  uint32_t n = glecma_value_is_string(nv) ? glecma_string_value_length(nv) : 64u;
  if (n >= sizeof(name)) {
    call->failure = glecma_handle_new(agent, GLECMA_UNDEFINED, &call->result, NULL);
    return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
  }
  for (uint32_t i = 0; i < n; i++) {
    name[i] = (char)glecma_string_value_unit_at(nv, i);
  }
  name[n] = '\0';
  GLECMA_Handle realm = call->args[4], proto = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
  GLECMA_Value rv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, realm, &rv);
  GLECMA_Result r = glecma_value_is_realm(agent, rv) ? GLECMA_OK : glecma_realm_current(agent, &realm, NULL);
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &proto, NULL, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_builtin_function_new(agent, name, proto, &fn, NULL);
  }
  if (r == GLECMA_OK) {
    glecma_native_function_set_realm(agent, fn, realm);
  }
  if (r == GLECMA_ERR_INVALID) {
    call->failure = glecma_handle_new(agent, GLECMA_UNDEFINED, &call->result, NULL);
    return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
  }
  static const uint32_t slots[3] = {GLECMA_ISLOT_CAPTURE_0, GLECMA_ISLOT_CAPTURE_1, GLECMA_ISLOT_CAPTURE_2};
  for (uint32_t i = 0; r == GLECMA_OK && i < 3; i++) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, call->args[1 + i], &v);
    if (!glecma_value_is_undefined(v)) {
      r = glecma_islot_set(agent, fn, slots[i], call->args[1 + i], NULL);
    }
  }
  if (r != GLECMA_OK) {
    call->failure = r;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  call->result = fn;
  return GLECMA_KSTATUS_DONE;
}

/* bound_unwrap(function, arguments, newTarget): what calling or constructing the bound function `function` comes to
 * (clauses 10.4.1.1 and 10.4.1.2), the whole chain of binds at once: a slot array of the target that is not bound, the
 * bound this the last step gives it, the new target (each bound function it names becomes that one's target) and the
 * argument list, the innermost bound arguments first and the call's own last. No step of the chain is observable, so
 * unwinding it here takes no frame and no handle for each bind; the walk is linear and polled. Total: a function that
 * is not bound is its own target. */
GLECMA_KernelStatus glecma_kernel_bound_unwrap(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value fv = GLECMA_UNDEFINED, av = GLECMA_UNDEFINED;
  if (call->argc != 3 || glecma_handle_get(agent, call->args[0], &fv) != GLECMA_OK ||
      glecma_handle_get(agent, call->args[1], &av) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  uint32_t na = 0;
  if (glecma_slots_length(agent, call->args[1], &na) != GLECMA_OK) {
    na = 0; // not a slot array: a call with no arguments of its own, and nothing is read from it
  }
  GLECMA_Handle current = GLECMA_NO_HANDLE, bthis = GLECMA_NO_HANDLE, target_nt = GLECMA_NO_HANDLE;
  GLECMA_Handle list = GLECMA_NO_HANDLE, out = GLECMA_NO_HANDLE;
  GLECMA_Value nt = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, call->args[2], &nt);
  GLECMA_Result r = glecma_handle_new(agent, fv, &current, NULL);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &bthis, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, nt, &target_nt, NULL);
  }
  if (r != GLECMA_OK) {
    call->failure = r;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  // The first walk finds the target and counts the arguments; nothing allocates during either walk.
  uint64_t total = na;
  for (;;) {
    GLECMA_Value target = GLECMA_UNDEFINED, v = GLECMA_UNDEFINED, args = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, current, &fv);
    if (!glecma_value_is_object(fv) || !glecma_islot_get(agent, fv, GLECMA_ISLOT_BOUND_TARGET, &target) ||
        glecma_value_is_undefined(target)) {
      break;
    }
    uint32_t nb = 0;
    if (glecma_islot_get(agent, fv, GLECMA_ISLOT_BOUND_ARGUMENTS, &args) && glecma_value_is_object(args)) {
      (void)glecma_slots_value_words(args, &nb);
    }
    total += nb;
    (void)glecma_islot_get(agent, fv, GLECMA_ISLOT_BOUND_THIS, &v);
    (void)glecma_handle_set(agent, bthis, v);
    (void)glecma_handle_get(agent, target_nt, &nt);
    if (nt == fv) {
      (void)glecma_handle_set(agent, target_nt, target);
    }
    (void)glecma_handle_set(agent, current, target);
    if (!glecma_kernel_work(call, 1u + nb)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  if (total > UINT32_MAX / 2u) {
    total = UINT32_MAX / 2u; // no heap holds as many: the allocation below is refused
  }
  r = glecma_slots_new(agent, (uint32_t)total, &list, NULL);
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, 4, &out, NULL);
  }
  if (r != GLECMA_OK) {
    call->failure = r;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  uint32_t at = (uint32_t)total - na;
  for (uint32_t i = 0; i < na; i++) {
    (void)glecma_handle_get(agent, call->args[1], &av);
    (void)glecma_slots_set(agent, list, at + i, glecma_slots_value_words(av, &na)[i]);
  }
  (void)glecma_handle_get(agent, call->args[0], &fv);
  (void)glecma_handle_set(agent, current, fv);
  for (;;) {
    GLECMA_Value target = GLECMA_UNDEFINED, args = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, current, &fv);
    if (!glecma_value_is_object(fv) || !glecma_islot_get(agent, fv, GLECMA_ISLOT_BOUND_TARGET, &target) ||
        glecma_value_is_undefined(target)) {
      break;
    }
    uint32_t nb = 0;
    if (glecma_islot_get(agent, fv, GLECMA_ISLOT_BOUND_ARGUMENTS, &args) && glecma_value_is_object(args)) {
      const GLECMA_Value * words = glecma_slots_value_words(args, &nb);
      at -= nb;
      for (uint32_t i = 0; i < nb; i++) {
        (void)glecma_slots_set(agent, list, at + i, words[i]);
      }
    }
    (void)glecma_handle_set(agent, current, target);
    if (!glecma_kernel_work(call, 1u + nb)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  const GLECMA_Handle parts[4] = {current, bthis, target_nt, list};
  for (uint32_t i = 0; i < 4; i++) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, parts[i], &v);
    (void)glecma_slots_set(agent, out, i, v);
  }
  call->result = out;
  return GLECMA_KSTATUS_DONE;
}

/* coroutine_state(object, brand): the state of the generator `object` is (interp/coroutine.h), brand 1 a generator,
 * 2 an async generator and 3 an iterator helper; -1 for anything else, which is what their methods refuse. Brand 0 is any
 * computation, an async function's too. */
GLECMA_KernelStatus glecma_kernel_coroutine_state(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value object = GLECMA_UNDEFINED, brand = GLECMA_UNDEFINED, cv = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(agent, call->args[0], &object) != GLECMA_OK ||
      glecma_handle_get(agent, call->args[1], &brand) != GLECMA_OK || !glecma_value_is_number(brand)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  double state = -1;
  const uint32_t flags = glecma_number_value(brand) == 2.0 ? GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC
      : glecma_number_value(brand) == 3.0 ? GLECMA_UNIT_GENERATOR | GLECMA_COROUTINE_HELPER
      : GLECMA_UNIT_GENERATOR;
  if (glecma_value_is_object(object) && glecma_islot_get(agent, object, GLECMA_ISLOT_COROUTINE, &cv)) {
    const GLECMA_Coroutine * cell = glecma_coroutine_of(agent, cv);
    if (cell != NULL && (cell->flags == flags || glecma_number_value(brand) == 0.0)) {
      state = (double)cell->state;
    }
  }
  call->failure = glecma_handle_new(agent, glecma_number(state), &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* coroutine_close(object): a suspended generator is completed without its frame running (clauses 27.5.3.4 and
 * 27.6.3.3, a return or a throw before the start); one that is running or completed is left as it is. */
GLECMA_KernelStatus glecma_kernel_coroutine_close(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value object = GLECMA_UNDEFINED, cv = GLECMA_UNDEFINED;
  if (call->argc != 1 || glecma_handle_get(agent, call->args[0], &object) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (glecma_value_is_object(object) && glecma_islot_get(agent, object, GLECMA_ISLOT_COROUTINE, &cv)) {
    GLECMA_Coroutine * cell = glecma_coroutine_of(agent, cv);
    if (cell != NULL && cell->state != GLECMA_COROUTINE_RUNNING) {
      glecma_coroutine_finish(glecma_agent_heap(agent), cell);
    }
  }
  call->failure = glecma_handle_new(agent, GLECMA_UNDEFINED, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}
