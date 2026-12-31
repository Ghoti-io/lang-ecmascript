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
 * The verifier: the checks the interpreter then omits, run once over a unit
 * whose nested units are already sealed, and the liveness table it makes.
 *
 * The work is linear in the unit's size but for the liveness passes, which
 * repeat at most once per level of loop nesting (bounded by
 * ::GLECMA_UNIT_LOOP_DEPTH_MAX).
 *
 * What the verifier cannot see, and the interpreter therefore still checks: an
 * environment access's depth and index reach environments that other units
 * made.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "core/core_internal.h"
#include "key/key.h"
#include "object/methods.h"
#include "realm/realm.h"
#include "object/islots.h"
#include "unit/unit.h"

#include <string.h>

enum {
  ERROR_COUNT = 0
#define GLECMA_ERROR(id, constructor, message) +1
#include "unit/errors.def"
#undef GLECMA_ERROR
};

enum {
  INTERNAL_METHOD_COUNT = 0
#define GLECMA_IMETHOD(id, name, arity) +1
#include "interp/internal-ops.def"
#undef GLECMA_IMETHOD
};

enum {
  ORDINARY_OP_COUNT = 0
#define GLECMA_IORDINARY(id, name, arity) +1
#include "interp/internal-ops.def"
#undef GLECMA_IORDINARY
};

enum {
  BRAND_COUNT = 0
#define GLECMA_BRAND(id, name, story) +1
#include "object/brands.def"
#undef GLECMA_BRAND
};

static const char * const rule_names[GLECMA_VERIFY_RULE_COUNT] = {
    [GLECMA_VERIFY_OK] = "ok",
#define GLECMA_RULE(id, name) [GLECMA_VERIFY_##id] = name,
#include "unit/verify_rules.def"
#undef GLECMA_RULE
};

const char * glecma_verify_rule_name(GLECMA_VerifyRule rule) {
  return (unsigned)rule < GLECMA_VERIFY_RULE_COUNT ? rule_names[rule] : NULL;
}

#define NONE_AT UINT32_MAX

typedef struct {
  uint32_t start; /* The header instruction's offset. */
  uint32_t end;   /* One past the last back edge. */
} Loop;

typedef struct {
  GLECMA_Unit * u;
  const GLECMA_SealOptions * options;
  GLECMA_Limits limits;
  GLECMA_Failure * failure;
  uint32_t count;     /* Instructions. */
  uint32_t * offsets; /* The offset of each instruction. */
  uint32_t * index;   /* Of each byte: the instruction starting there, or NONE_AT. */
  uint32_t * raw_before; /* Raw slots below each slot number; slot_count + 1 entries. */
  uint32_t * loop_of;    /* Of each instruction: the innermost loop whose interior holds it. */
  Loop * loops;
  uint32_t loop_count;
  GLECMA_Result result;
} V;

/* ---- Failures ----------------------------------------------------------------------------- */

static bool failed(V * v, GLECMA_Result result, GLECMA_VerifyRule rule, uint32_t offset,
    const char * message, const char * limit, const char * feature) {
  v->result = result;
  if (v->options->verify != NULL) {
    v->options->verify->rule = rule;
    v->options->verify->offset = offset;
  }
  GLECMA_Location location = {offset, 0, 0};
  glecma_failure_set(v->failure, result, message, &location, limit, 0, feature);
  if (rule != GLECMA_VERIFY_OK) {
    glecma_failure_set_reason(v->failure, glecma_verify_rule_name(rule));
  }
  return false;
}

static bool refuse(V * v, GLECMA_VerifyRule rule, uint32_t offset) {
  return failed(v, GLECMA_ERR_CORRUPT, rule, offset, "The code unit breaks a rule of the format", NULL, NULL);
}

static bool unsupported(V * v, GLECMA_VerifyRule rule, const char * named) {
  return failed(v, GLECMA_ERR_UNSUPPORTED, rule, 0, "The code unit needs what this build does not have", NULL,
      named);
}

static bool over(V * v, const char * limit) {
  return failed(v, GLECMA_ERR_LIMIT, GLECMA_VERIFY_OK, 0, "A code unit is larger than a cap", limit, NULL);
}

static bool no_memory(V * v) {
  return failed(v, GLECMA_ERR_OOM, GLECMA_VERIFY_OK, 0, "No memory to verify a code unit", NULL, NULL);
}

/* ---- The header --------------------------------------------------------------------------- */

static bool declared(const GLECMA_Unit * u, uint32_t set) {
  for (uint32_t i = 0; i < u->set_count; i++) {
    if (u->sets[i].id == set) {
      return true;
    }
  }
  return false;
}

static bool check_sets(V * v) {
  const GLECMA_Unit * u = v->u;
  if (u->core_version != GLECMA_CORE_VERSION) {
    return unsupported(v, GLECMA_VERIFY_CORE_VERSION, "core");
  }
  static const struct {
    uint32_t id;
    uint32_t version;
    const char * name;
  } known[] = {
      {GLECMA_SET_PRIVILEGED, GLECMA_PRIVILEGED_VERSION, "privileged"},
      {GLECMA_SET_COVERAGE, GLECMA_COVERAGE_VERSION, "coverage"},
      {GLECMA_SET_DISPOSAL, GLECMA_DISPOSAL_VERSION, "disposal"},
  };
  for (uint32_t i = 0; i < u->set_count; i++) {
    size_t k = 0;
    while (k < sizeof(known) / sizeof(known[0]) && known[k].id != u->sets[i].id) {
      k++;
    }
    if (k == sizeof(known) / sizeof(known[0])) {
      return unsupported(v, GLECMA_VERIFY_SET, "an unknown set");
    }
    if (u->sets[i].version > known[k].version) {
      return unsupported(v, GLECMA_VERIFY_SET, known[k].name);
    }
    /* In ascending order, so that one unit has one header. */
    if (i != 0 && u->sets[i].id <= u->sets[i - 1u].id) {
      return refuse(v, GLECMA_VERIFY_SET, 0);
    }
  }
  const char * feature = glecma_feature_set_first_unbuilt(&u->features);
  if (feature != NULL) {
    return unsupported(v, GLECMA_VERIFY_FEATURE, feature);
  }
  return true;
}

static bool check_limits(V * v) {
  const GLECMA_Unit * u = v->u;
  if (u->code_size > v->limits.instruction_bytes) {
    return over(v, "instruction_bytes");
  }
  if (u->constant_count > v->limits.constants || u->name_count > v->limits.constants ||
      u->site_count > v->limits.constants || u->scope_count > v->limits.constants ||
      u->feedback_count > v->limits.constants) {
    return over(v, "constants");
  }
  if (u->slot_count > v->limits.slots) {
    return over(v, "slots");
  }
  if (u->handler_count > v->limits.handlers) {
    return over(v, "handlers");
  }
  return true;
}

/* A Module's record: only a Module unit has one, every index is of the unit, each entry has the members its kind has,
 * and a local name is a binding of the module's scope. */
static bool check_module(V * v) {
  const GLECMA_Unit * u = v->u;
  if (u->kind != GLECMA_UNITKIND_MODULE) {
    return (u->module_request_count | u->module_attribute_count | u->module_entry_count) == 0 ||
        refuse(v, GLECMA_VERIFY_MODULE, 0);
  }
  const uint32_t names = u->name_count, requests = u->module_request_count, attributes = u->module_attribute_count;
  for (uint32_t i = 0; i < requests; i++) {
    const GLECMA_ModuleRequest * m = &u->module_requests[i];
    if (m->specifier >= names || m->attribute_first > attributes ||
        m->attribute_count > attributes - m->attribute_first) {
      return refuse(v, GLECMA_VERIFY_MODULE, 0);
    }
  }
  for (uint32_t i = 0; i < attributes; i++) {
    if (u->module_attributes[i].key >= names || u->module_attributes[i].value >= names) {
      return refuse(v, GLECMA_VERIFY_MODULE, 0);
    }
  }
  const GLECMA_UnitScope * scope = NULL;
  for (uint32_t i = 0; i < u->scope_count; i++) {
    if (u->scopes[i].kind == GLECMA_SCOPE_MODULE) {
      scope = &u->scopes[i];
    }
  }
  /* One mark per name: a binding of the module's scope. */
  uint8_t * bound = u->allocator->calloc_fn(u->allocator->ctx, (size_t)names + 1u, 1u);
  if (bound == NULL) {
    v->result = GLECMA_ERR_OOM;
    glecma_failure_set(v->failure, GLECMA_ERR_OOM, "Out of memory verifying a module", NULL, NULL, 0, NULL);
    return false;
  }
  for (uint32_t i = 0; scope != NULL && i < scope->binding_count; i++) {
    if (scope->bindings[i].name < names) {
      bound[scope->bindings[i].name] = 1;
    }
  }
  bool ok = true;
  for (uint32_t i = 0; i < u->module_entry_count && ok; i++) {
    const GLECMA_ModuleEntry * e = &u->module_entries[i];
    const bool has_request = e->kind != GLECMA_MODULE_EXPORT_LOCAL;
    const bool has_name = e->kind != GLECMA_MODULE_IMPORT_NAMESPACE && e->kind != GLECMA_MODULE_EXPORT_STAR;
    const bool local_binding = e->kind == GLECMA_MODULE_IMPORT || e->kind == GLECMA_MODULE_IMPORT_NAMESPACE ||
        e->kind == GLECMA_MODULE_EXPORT_LOCAL;
    const bool has_local = local_binding || e->kind == GLECMA_MODULE_EXPORT_INDIRECT;
    ok = e->kind < GLECMA_MODULE_ENTRY_COUNT &&
        (has_request ? e->request < requests : e->request == GLECMA_NO_INDEX) &&
        (has_name ? e->name < names : e->name == GLECMA_NO_INDEX) &&
        (has_local ? e->local < names : e->local == GLECMA_NO_INDEX) && (!local_binding || bound[e->local] != 0);
  }
  u->allocator->free_fn(u->allocator->ctx, bound);
  return ok || refuse(v, GLECMA_VERIFY_MODULE, 0);
}

/* Whether the kind of a unit and its generator and async flags agree. */
static bool kind_flags_agree(uint32_t kind, uint32_t flags) {
  bool generator = (flags & GLECMA_UNIT_GENERATOR) != 0;
  bool async = (flags & GLECMA_UNIT_ASYNC) != 0;
  switch (kind) {
    case GLECMA_FNKIND_GENERATOR:
      return generator && !async;
    case GLECMA_FNKIND_ASYNC_FUNCTION:
    case GLECMA_FNKIND_ASYNC_ARROW:
      return !generator && async;
    case GLECMA_FNKIND_ASYNC_GENERATOR:
      return generator && async;
    case GLECMA_FNKIND_METHOD:
      return true;
    case GLECMA_UNITKIND_MODULE:
      return !generator && (flags & GLECMA_UNIT_MODULE_CODE) != 0 && (flags & GLECMA_UNIT_STRICT) != 0;
    case GLECMA_FNKIND_FUNCTION:
    case GLECMA_FNKIND_ARROW:
    case GLECMA_FNKIND_GETTER:
    case GLECMA_FNKIND_SETTER:
    case GLECMA_FNKIND_CONSTRUCTOR:
    case GLECMA_FNKIND_DERIVED_CONSTRUCTOR:
    case GLECMA_FNKIND_FIELD_INITIALIZER:
    case GLECMA_FNKIND_STATIC_BLOCK:
    case GLECMA_UNITKIND_SCRIPT:
    case GLECMA_UNITKIND_EVAL:
      return !generator && !async;
    default:
      return false;
  }
}

static bool check_header(V * v) {
  const GLECMA_Unit * u = v->u;
  if ((u->flags & ~GLECMA_UNIT_FLAGS_MASK) != 0 || !kind_flags_agree(u->kind, u->flags) || u->privileged > 1u ||
      (u->privileged != 0 ? u->visibility != GLECMA_VISIBILITY_PUBLIC_BUILTIN &&
                  u->visibility != GLECMA_VISIBILITY_PRIVATE_HELPER
                          : u->visibility != GLECMA_VISIBILITY_NONE) ||
      u->source_start > u->source_end) {
    return refuse(v, GLECMA_VERIFY_HEADER, 0);
  }
  /* A slot no instruction names is still read: the dump names its kind from a table. */
  for (uint32_t i = 0; i < u->feedback_count; i++) {
    if (u->feedback[i] == GLECMA_SITE_NONE || u->feedback[i] >= GLECMA_SITE_KIND_COUNT) {
      return refuse(v, GLECMA_VERIFY_FEEDBACK, 0);
    }
  }
  /* Only a plain function of sloppy code, which is never a built-in, keeps its arguments for `arguments`. */
  if ((u->flags & GLECMA_UNIT_KEEPS_ARGUMENTS) != 0 && (u->kind != GLECMA_FNKIND_FUNCTION || u->privileged != 0 ||
          (u->flags & (GLECMA_UNIT_STRICT | GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC)) != 0)) {
    return refuse(v, GLECMA_VERIFY_HEADER, 0);
  }
  /* The loader, not the bytes, says where a unit came from. */
  if ((u->privileged != 0 || declared(u, GLECMA_SET_PRIVILEGED)) &&
      (v->options->origin != GLECMA_ORIGIN_IMAGE || u->privileged == 0 || !declared(u, GLECMA_SET_PRIVILEGED))) {
    return refuse(v, GLECMA_VERIFY_PRIVILEGE, 0);
  }
  if (u->param_count > u->slot_count || u->formal_length > u->param_count) {
    return refuse(v, GLECMA_VERIFY_SLOTS, 0);
  }
  for (uint32_t i = 0; i < u->slot_count; i++) {
    if (u->slot_types[i] > GLECMA_SLOT_RAW || (i < u->param_count && u->slot_types[i] != GLECMA_SLOT_VALUE)) {
      return refuse(v, GLECMA_VERIFY_SLOTS, 0);
    }
  }
  for (uint32_t i = 0; i < u->written_param_count; i++) {
    if (u->written_params[i] >= u->param_count || (i != 0 && u->written_params[i] <= u->written_params[i - 1u])) {
      return refuse(v, GLECMA_VERIFY_RESTART, 0);
    }
  }
  return true;
}

/* ---- The instructions --------------------------------------------------------------------- */

static bool is_start(const V * v, int64_t offset) {
  return offset >= 0 && offset < (int64_t)v->u->code_size && v->index[offset] != NONE_AT;
}

/* A boundary that may also be the end of the instructions. */
static bool is_boundary(const V * v, uint32_t offset) {
  return offset == v->u->code_size || is_start(v, offset);
}

static bool get(const V * v, uint32_t i, GLECMA_Instruction * in) {
  return glecma_decode(v->u->bytes, v->u->code_size, v->offsets[i], in);
}

static bool decode_all(V * v) {
  GLECMA_Unit * u = v->u;
  if (u->code_size == 0) {
    return refuse(v, GLECMA_VERIFY_ENTRY, 0);
  }
  v->offsets = glecma_unit_alloc(u, u->code_size, sizeof(*v->offsets));
  v->index = glecma_unit_alloc(u, u->code_size, sizeof(*v->index));
  if (v->offsets == NULL || v->index == NULL) {
    return no_memory(v);
  }
  for (uint32_t i = 0; i < u->code_size; i++) {
    v->index[i] = NONE_AT;
  }
  GLECMA_Instruction in;
  uint32_t flow = GLECMA_FLOW_NEXT;
  uint32_t at = 0;
  for (; at < u->code_size; at += in.length) {
    if (!glecma_decode(u->bytes, u->code_size, at, &in)) {
      return refuse(v, GLECMA_VERIFY_DECODE, at);
    }
    if (in.opcode == GLECMA_OP_Break) {
      return refuse(v, GLECMA_VERIFY_BREAK, at);
    }
    if (in.info->set == GLECMA_SET_PRIVILEGED && u->privileged == 0) {
      return refuse(v, GLECMA_VERIFY_PRIVILEGE, at);
    }
    if ((in.opcode == GLECMA_OP_Entry) != (at == 0)) {
      return refuse(v, GLECMA_VERIFY_ENTRY, at);
    }
    v->index[at] = v->count;
    v->offsets[v->count++] = at;
    flow = in.info->flow;
  }
  if (flow != GLECMA_FLOW_END && flow != GLECMA_FLOW_JUMP) {
    return refuse(v, GLECMA_VERIFY_FALL_OFF, v->offsets[v->count - 1u]);
  }
  return true;
}

/* The greatest value of a FLAGS or ID operand, per instruction. */
int64_t glecma_unit_small_limit(uint32_t opcode, uint32_t operand) {
  switch (opcode) {
    case GLECMA_OP_DefineMethod:
      return 7; /* The method kind (method, get, set) and enumerable. */
    case GLECMA_OP_SetFunctionName:
    case GLECMA_OP_IntrinsicToPrimitive:
    case GLECMA_OP_IntrinsicResumeGenerator:
      return 2;
    case GLECMA_OP_IteratorClose:
    case GLECMA_OP_CheckHeritage:
    case GLECMA_OP_DirectEval:
      return 1;
    case GLECMA_OP_IntrinsicDefinePropertyOrThrow:
      return 63; /* Writable, enumerable, configurable and which are present. */
    case GLECMA_OP_IntrinsicHasBrand:
      return BRAND_COUNT - 1;
    case GLECMA_OP_IntrinsicGetSlot:
      return operand == 2 ? GLECMA_ISLOT_BRAND : 255; /* the brands, and the internal slots' brand beyond them */
    case GLECMA_OP_IntrinsicSetSlot:
      return operand == 1 ? GLECMA_ISLOT_BRAND : 255;
    case GLECMA_OP_IntrinsicGet:
      return GLECMA_INTRINSIC_COUNT - 1;
    case GLECMA_OP_IntrinsicWellKnown:
      return GLECMA_WELL_KNOWN_COUNT - 1;
    case GLECMA_OP_IntrinsicInternalMethod:
      return INTERNAL_METHOD_COUNT - 1;
    case GLECMA_OP_IntrinsicOrdinary:
      return ORDINARY_OP_COUNT - 1;
    case GLECMA_OP_IntrinsicRoutine:
      return GLECMA_ROUTINE_COUNT - 1;
    default:
      return 65535; /* Host operations, kernels and hooks: their lists' ids. */
  }
}

static bool constant_is(const GLECMA_Unit * u, int64_t index, uint32_t types) {
  return index >= 0 && index < (int64_t)u->constant_count && ((types >> u->constants[index].type) & 1u) != 0;
}

#define TYPE(t) (1u << GLECMA_CONSTANT_##t)

static bool check_operands(V * v, const GLECMA_Instruction * in) {
  const GLECMA_Unit * u = v->u;
  for (uint32_t i = 0; i < in->info->operand_count; i++) {
    int64_t x = in->operands[i];
    GLECMA_OperandKind kind = in->info->operands[i];
    bool ok = true;
    GLECMA_VerifyRule rule = GLECMA_VERIFY_TABLE_OPERAND;
    switch (kind) {
      case GLECMA_OPERAND_R:
      case GLECMA_OPERAND_W:
      case GLECMA_OPERAND_RW:
        rule = GLECMA_VERIFY_SLOT_OPERAND;
        ok = x < u->slot_count && u->slot_types[x] == GLECMA_SLOT_VALUE;
        break;
      case GLECMA_OPERAND_RAW_R:
      case GLECMA_OPERAND_RAW_W:
        rule = GLECMA_VERIFY_SLOT_OPERAND;
        ok = x < u->slot_count && u->slot_types[x] == GLECMA_SLOT_RAW;
        break;
      case GLECMA_OPERAND_RANGE: {
        rule = GLECMA_VERIFY_SLOT_OPERAND;
        /* The count is the operand after it. */
        int64_t n = in->operands[i + 1u];
        ok = x <= u->slot_count && n <= (int64_t)u->slot_count - x && v->raw_before[x + n] == v->raw_before[x];
        break;
      }
      case GLECMA_OPERAND_COUNT:
        break;
      case GLECMA_OPERAND_IMM:
        rule = GLECMA_VERIFY_SMALL_OPERAND;
        ok = x >= 0 || (in->opcode != GLECMA_OP_NewArray && in->opcode != GLECMA_OP_CreateRestArray);
        break;
      case GLECMA_OPERAND_FLAGS:
      case GLECMA_OPERAND_ID:
        rule = GLECMA_VERIFY_SMALL_OPERAND;
        ok = x <= glecma_unit_small_limit(in->opcode, i);
        break;
      case GLECMA_OPERAND_ERRCODE:
        rule = GLECMA_VERIFY_SMALL_OPERAND;
        ok = x < ERROR_COUNT;
        break;
      case GLECMA_OPERAND_DEPTH:
      case GLECMA_OPERAND_ENV_R:
      case GLECMA_OPERAND_ENV_W:
      case GLECMA_OPERAND_ENV_RW:
        break;
      case GLECMA_OPERAND_NAME:
      case GLECMA_OPERAND_PRIVNAME:
        ok = x < u->name_count;
        break;
      case GLECMA_OPERAND_SCOPE:
        ok = x < u->scope_count;
        break;
      case GLECMA_OPERAND_SITE:
        ok = x < u->site_count;
        break;
      case GLECMA_OPERAND_KVALUE:
        rule = GLECMA_VERIFY_CONSTANT_OPERAND;
        ok = constant_is(u, x, TYPE(NUMBER) | TYPE(BIGINT) | TYPE(STRING));
        break;
      case GLECMA_OPERAND_KSTRING:
        rule = GLECMA_VERIFY_CONSTANT_OPERAND;
        ok = constant_is(u, x, TYPE(STRING));
        break;
      case GLECMA_OPERAND_KCLOSURE:
        rule = GLECMA_VERIFY_CONSTANT_OPERAND;
        ok = constant_is(u, x, TYPE(UNIT) | TYPE(UNCOMPILED));
        break;
      case GLECMA_OPERAND_KUNIT:
        rule = GLECMA_VERIFY_CONSTANT_OPERAND;
        ok = constant_is(u, x, TYPE(UNIT));
        break;
      case GLECMA_OPERAND_KTABLE:
        rule = GLECMA_VERIFY_CONSTANT_OPERAND;
        ok = constant_is(u, x, TYPE(TABLE));
        break;
      case GLECMA_OPERAND_FB:
        rule = GLECMA_VERIFY_FEEDBACK;
        ok = x < u->feedback_count && u->feedback[x] == in->info->site;
        break;
      case GLECMA_OPERAND_JUMP: {
        int64_t target = (int64_t)in->offset + x;
        rule = GLECMA_VERIFY_JUMP_TARGET;
        ok = is_start(v, target);
        if (ok && (target <= (int64_t)in->offset) != (in->info->poll == GLECMA_POLL_BACKEDGE)) {
          return refuse(v, GLECMA_VERIFY_BACKWARD_JUMP, in->offset);
        }
        break;
      }
      case GLECMA_OPERAND_NONE:
      case GLECMA_OPERAND_KIND_COUNT:
        ok = false;
        break;
    }
    if (!ok) {
      return refuse(v, rule, in->offset);
    }
  }
  if (in->info->flow == GLECMA_FLOW_SWITCH) {
    const GLECMA_Constant * k = &u->constants[in->operands[1]];
    for (uint32_t i = 0; i < k->u.table.count; i++) {
      if (!is_start(v, k->u.table.targets[i]) || k->u.table.targets[i] <= in->offset) {
        return refuse(v, GLECMA_VERIFY_JUMP_TARGET, in->offset);
      }
    }
  }
  return true;
}

static bool check_suspension(V * v, const GLECMA_Instruction * in) {
  uint32_t flags = v->u->flags;
  switch (in->opcode) {
    case GLECMA_OP_InitialYield:
    case GLECMA_OP_Yield:
    case GLECMA_OP_GeneratorReturn:
      return (flags & GLECMA_UNIT_GENERATOR) != 0 || refuse(v, GLECMA_VERIFY_SUSPENSION, in->offset);
    case GLECMA_OP_Await:
      return (flags & GLECMA_UNIT_ASYNC) != 0 || refuse(v, GLECMA_VERIFY_SUSPENSION, in->offset);
    case GLECMA_OP_AsyncSettle:
      return (flags & (GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC)) == GLECMA_UNIT_ASYNC ||
          refuse(v, GLECMA_VERIFY_SUSPENSION, in->offset);
    case GLECMA_OP_ImportMeta:
      return (flags & GLECMA_UNIT_MODULE_CODE) != 0 || refuse(v, GLECMA_VERIFY_SUSPENSION, in->offset);
    case GLECMA_OP_TailCall:
    case GLECMA_OP_TailCallWithThis:
    case GLECMA_OP_TailCallSpread:
    case GLECMA_OP_IntrinsicTailCall:
      /* Tail position (clause 15.10.1): strict code, not a generator or an
       * async function, and no protected range around it. */
      if ((flags & GLECMA_UNIT_STRICT) == 0 || (flags & (GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC)) != 0 ||
          glecma_unit_handler(v->u, in->offset) != NULL) {
        return refuse(v, GLECMA_VERIFY_TAIL_CALL, in->offset);
      }
      return true;
    default:
      return true;
  }
}

static bool check_instructions(V * v) {
  GLECMA_Unit * u = v->u;
  v->raw_before = glecma_unit_alloc(u, (size_t)u->slot_count + 1u, sizeof(*v->raw_before));
  if (v->raw_before == NULL) {
    return no_memory(v);
  }
  for (uint32_t i = 0; i < u->slot_count; i++) {
    v->raw_before[i + 1u] = v->raw_before[i] + (u->slot_types[i] == GLECMA_SLOT_RAW);
  }
  uint32_t poll = 0;
  for (uint32_t i = 0; i < v->count; i++) {
    GLECMA_Instruction in;
    (void)get(v, i, &in);
    if (!check_operands(v, &in) || !check_suspension(v, &in)) {
      return false;
    }
    if (in.info->poll != GLECMA_POLL_NONE) {
      if (poll >= u->poll_count || u->polls[poll] != in.offset) {
        return refuse(v, GLECMA_VERIFY_POLL_TABLE, in.offset);
      }
      poll++;
    }
  }
  if (poll != u->poll_count) {
    return refuse(v, GLECMA_VERIFY_POLL_TABLE, u->polls[poll]);
  }
  return true;
}

/* ---- The tables --------------------------------------------------------------------------- */

static bool check_handlers(V * v) {
  GLECMA_Unit * u = v->u;
  for (uint32_t i = 0; i < u->handler_count; i++) {
    const GLECMA_Handler * h = &u->handlers[i];
    if (h->kind == GLECMA_HANDLER_DISPOSAL || h->flags != 0) {
      return refuse(v, GLECMA_VERIFY_HANDLER_RESERVED, h->start);
    }
    if (h->kind < GLECMA_HANDLER_CATCH || h->kind > GLECMA_HANDLER_ITERATOR_CLOSE || h->start >= h->end ||
        !is_start(v, h->start) || !is_boundary(v, h->end) || !is_start(v, h->target) || h->target < h->end ||
        h->slot >= u->slot_count || u->slot_types[h->slot] != GLECMA_SLOT_VALUE) {
      return refuse(v, GLECMA_VERIFY_HANDLERS, h->start);
    }
    if (i != 0) {
      const GLECMA_Handler * p = &u->handlers[i - 1u];
      if (h->start < p->start || (h->start == p->start && h->end > p->end)) {
        return refuse(v, GLECMA_VERIFY_HANDLERS, h->start);
      }
    }
  }
  /* Properly nested: the ranges open at a start all hold the new one. */
  uint32_t * open = glecma_unit_alloc(u, u->handler_count, sizeof(*open));
  if (open == NULL) {
    return no_memory(v);
  }
  uint32_t depth = 0;
  bool ok = true;
  for (uint32_t i = 0; ok && i < u->handler_count; i++) {
    const GLECMA_Handler * h = &u->handlers[i];
    while (depth != 0 && u->handlers[open[depth - 1u]].end <= h->start) {
      depth--;
    }
    if (depth != 0 && h->end > u->handlers[open[depth - 1u]].end) {
      ok = refuse(v, GLECMA_VERIFY_HANDLERS, h->start);
    }
    open[depth++] = i;
  }
  u->allocator->free_fn(u->allocator->ctx, open);
  return ok;
}

/* Whether an edge from `source` into the instruction at `target` enters a loop
 * other than at its header. */
static bool enters_interior(const V * v, uint32_t source, uint32_t source_end, uint32_t target) {
  uint32_t l = v->loop_of[v->index[target]];
  return l != NONE_AT && (source < v->loops[l].start || source_end > v->loops[l].end);
}

/* Loops are the ranges from a back edge's target to the last back edge to it.
 * They nest, and are entered only at their headers, so a single reverse pass
 * per level of nesting settles the liveness. */
static bool check_loops(V * v) {
  GLECMA_Unit * u = v->u;
  uint32_t * end_at = glecma_unit_alloc(u, v->count, sizeof(*end_at)); /* Of a header instruction. */
  uint32_t * stack = glecma_unit_alloc(u, GLECMA_UNIT_LOOP_DEPTH_MAX + 1u, sizeof(*stack));
  v->loop_of = glecma_unit_alloc(u, v->count, sizeof(*v->loop_of));
  v->loops = glecma_unit_alloc(u, u->poll_count, sizeof(*v->loops));
  bool ok = end_at != NULL && stack != NULL && v->loop_of != NULL && v->loops != NULL;
  if (!ok) {
    (void)no_memory(v);
  }
  GLECMA_Instruction in;
  for (uint32_t i = 1; ok && i < u->poll_count; i++) {
    (void)glecma_decode(u->bytes, u->code_size, u->polls[i], &in);
    uint32_t header = v->index[(int64_t)in.offset + in.operands[0]];
    end_at[header] = in.offset + in.length; /* The polls ascend, so the last wins. */
  }
  uint32_t depth = 0;
  for (uint32_t i = 0; ok && i < v->count; i++) {
    uint32_t at = v->offsets[i];
    while (depth != 0 && v->loops[stack[depth - 1u]].end <= at) {
      depth--;
    }
    v->loop_of[i] = depth != 0 ? stack[depth - 1u] : NONE_AT;
    if (end_at[i] == 0) {
      continue;
    }
    if ((depth != 0 && end_at[i] > v->loops[stack[depth - 1u]].end) || depth == GLECMA_UNIT_LOOP_DEPTH_MAX) {
      ok = refuse(v, GLECMA_VERIFY_LOOPS, at);
      break;
    }
    v->loops[v->loop_count].start = at;
    v->loops[v->loop_count].end = end_at[i];
    stack[depth++] = v->loop_count++;
  }
  for (uint32_t i = 0; ok && i < v->count; i++) {
    (void)get(v, i, &in);
    uint32_t after = in.offset + in.length;
    if ((in.info->flow == GLECMA_FLOW_JUMP || in.info->flow == GLECMA_FLOW_BRANCH) &&
        in.info->poll != GLECMA_POLL_BACKEDGE) {
      for (uint32_t k = 0; k < in.info->operand_count; k++) {
        if (in.info->operands[k] == GLECMA_OPERAND_JUMP &&
            enters_interior(v, in.offset, after, (uint32_t)((int64_t)in.offset + in.operands[k]))) {
          ok = refuse(v, GLECMA_VERIFY_LOOPS, in.offset);
        }
      }
    }
    else if (in.info->flow == GLECMA_FLOW_SWITCH) {
      const GLECMA_Constant * table = &u->constants[in.operands[1]];
      for (uint32_t k = 0; ok && k < table->u.table.count; k++) {
        if (enters_interior(v, in.offset, after, table->u.table.targets[k])) {
          ok = refuse(v, GLECMA_VERIFY_LOOPS, in.offset);
        }
      }
    }
  }
  for (uint32_t i = 0; ok && i < u->handler_count; i++) {
    const GLECMA_Handler * h = &u->handlers[i];
    if (enters_interior(v, h->start, h->end, h->target)) {
      ok = refuse(v, GLECMA_VERIFY_LOOPS, h->start);
    }
  }
  u->allocator->free_fn(u->allocator->ctx, end_at);
  u->allocator->free_fn(u->allocator->ctx, stack);
  return ok;
}

static bool check_scopes(V * v) {
  const GLECMA_Unit * u = v->u;
  for (uint32_t i = 0; i < u->scope_count; i++) {
    const GLECMA_UnitScope * s = &u->scopes[i];
    if (s->kind == GLECMA_SCOPE_DISPOSABLE) {
      return refuse(v, GLECMA_VERIFY_SCOPE_RESERVED, s->start);
    }
    if (s->kind < GLECMA_SCOPE_BLOCK || s->kind > GLECMA_SCOPE_CLASS || s->start > s->end ||
        !is_boundary(v, s->start) || !is_boundary(v, s->end) ||
        (s->parent != GLECMA_NO_INDEX &&
            (s->parent >= i || s->start < u->scopes[s->parent].start || s->end > u->scopes[s->parent].end))) {
      return refuse(v, GLECMA_VERIFY_SCOPES, s->start);
    }
    for (uint32_t j = 0; j < s->binding_count; j++) {
      const GLECMA_Binding * b = &s->bindings[j];
      bool home = b->home == GLECMA_HOME_SLOT
          ? b->index < u->slot_count && u->slot_types[b->index] == GLECMA_SLOT_VALUE
          : b->home == GLECMA_HOME_ENVIRONMENT && b->index < s->binding_count;
      if (b->name >= u->name_count || b->tdz > 1u || !home) {
        return refuse(v, GLECMA_VERIFY_SCOPES, s->start);
      }
      if (b->kind >= GLECMA_BKIND_COUNT || (b->kind == GLECMA_BKIND_ANNEX_B && b->home != GLECMA_HOME_SLOT)) {
        return refuse(v, GLECMA_VERIFY_SCOPES, s->start);
      }
    }
  }
  return true;
}

static bool check_positions(V * v) {
  const GLECMA_Unit * u = v->u;
  if (u->position_count == 0 || u->positions[0].offset != 0) {
    return refuse(v, GLECMA_VERIFY_POSITIONS, 0);
  }
  for (uint32_t i = 0; i < u->position_count; i++) {
    const GLECMA_Position * p = &u->positions[i];
    if (!is_start(v, p->offset) || (i != 0 && p->offset <= u->positions[i - 1u].offset) || p->line == 0 ||
        p->kind >= GLECMA_LOCATION_KIND_COUNT) {
      return refuse(v, GLECMA_VERIFY_POSITIONS, p->offset);
    }
    if (p->kind == GLECMA_LOCATION_NONE) {
      continue;
    }
    /* A privileged unit has no breakable location. */
    bool ok = u->privileged == 0;
    GLECMA_Instruction in;
    (void)glecma_decode(u->bytes, u->code_size, p->offset, &in);
    switch (p->kind) {
      case GLECMA_LOCATION_CALL:
        ok = ok && in.info->breakable == GLECMA_OPBREAK_CALL;
        break;
      case GLECMA_LOCATION_RETURN:
        ok = ok && in.info->breakable == GLECMA_OPBREAK_RETURN;
        break;
      case GLECMA_LOCATION_RESUMPTION:
        ok = ok && in.info->breakable == GLECMA_OPBREAK_RESUMPTION;
        break;
      case GLECMA_LOCATION_DEBUGGER:
        ok = ok && in.info->breakable == GLECMA_OPBREAK_DEBUGGER;
        break;
      default:
        break;
    }
    if (!ok) {
      return refuse(v, GLECMA_VERIFY_BREAKABLE, p->offset);
    }
  }
  return true;
}

static bool check_blocks(V * v) {
  const GLECMA_Unit * u = v->u;
  if (u->block_count != 0 && !declared(u, GLECMA_SET_COVERAGE)) {
    return refuse(v, GLECMA_VERIFY_BLOCK_RANGES, 0);
  }
  for (uint32_t i = 0; i < u->block_count; i++) {
    const GLECMA_BlockRange * b = &u->blocks[i];
    if (!is_start(v, b->offset) || (i != 0 && b->offset <= u->blocks[i - 1u].offset) ||
        b->counter >= u->counter_count || b->start > b->end || b->start < u->source_start ||
        b->end > u->source_end) {
      return refuse(v, GLECMA_VERIFY_BLOCK_RANGES, b->offset);
    }
  }
  return true;
}

static bool names_in_range(const GLECMA_Unit * u, const uint32_t * names, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) {
    if (names[i] >= u->name_count) {
      return false;
    }
  }
  return true;
}

static bool free_in_range(const GLECMA_Unit * u, const GLECMA_FreeBinding * free, uint32_t count) {
  if (count != 0 && free == NULL) {
    return false;
  }
  for (uint32_t i = 0; i < count; i++) {
    if (free[i].name >= u->name_count || free[i].home > GLECMA_FREE_GLOBAL || free[i].kind >= GLECMA_BKIND_COUNT ||
        free[i].check > 1u || free[i].reserved != 0) {
      return false;
    }
  }
  return true;
}

static bool check_uncompiled(V * v, const GLECMA_Uncompiled * f) {
  const GLECMA_Unit * u = v->u;
  bool declaration = (f->flags & GLECMA_FNCTX_DECLARATION) != 0;
  uint32_t context = f->flags & ~(GLECMA_FNCTX_DECLARATION | GLECMA_UNCOMPILED_DYNAMIC);
  if (f->start > f->end || f->start < u->source_start || f->end > u->source_end ||
      f->kind < GLECMA_FNKIND_FUNCTION || f->kind >= GLECMA_FNKIND_COUNT ||
      !glecma_context_flags_valid(context, GLECMA_CONTEXT_FUNCTION_MASK) ||
      (declaration && f->kind > GLECMA_FNKIND_ASYNC_GENERATOR) || (f->summary & ~GLECMA_SUMMARY_MASK) != 0 ||
      (f->suspends & ~(GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC)) != 0 || !kind_flags_agree(f->kind, f->suspends) ||
      !names_in_range(u, f->private_names, f->private_name_count) ||
      !free_in_range(u, f->free, f->free_count) || f->compiler_cap >= GLECMA_CAP_COUNT || f->ordinal <= u->ordinal ||
      (u->level != 0 && f->level != u->level + 1u)) {
    return refuse(v, GLECMA_VERIFY_UNCOMPILED, 0);
  }
  return true;
}

static bool check_constants(V * v) {
  GLECMA_Unit * u = v->u;
  u->depth = 1;
  for (uint32_t i = 0; i < u->constant_count; i++) {
    const GLECMA_Constant * k = &u->constants[i];
    // A text range belongs to a function constant, encloses that function and lies in this unit's own range.
    if (k->text_start != 0 || k->text_end != 0) {
      uint64_t start = 0, end = 0;
      if (k->type == GLECMA_CONSTANT_UNCOMPILED) {
        start = k->u.uncompiled.start;
        end = k->u.uncompiled.end;
      } else if (k->type == GLECMA_CONSTANT_UNIT && k->u.unit != NULL) {
        start = k->u.unit->source_start;
        end = k->u.unit->source_end;
      } else {
        return refuse(v, GLECMA_VERIFY_CONSTANTS, 0);
      }
      if (k->text_start > start || end > k->text_end || k->text_start < u->source_start || k->text_end > u->source_end) {
        return refuse(v, GLECMA_VERIFY_NESTED, 0);
      }
    }
    switch (k->type) {
      case GLECMA_CONSTANT_NUMBER:
      case GLECMA_CONSTANT_STRING:
        break;
      case GLECMA_CONSTANT_BIGINT:
        if (k->u.bigint.negative > 1u || (k->u.bigint.count == 0 && k->u.bigint.negative != 0) ||
            (k->u.bigint.count != 0 && k->u.bigint.words[k->u.bigint.count - 1u] == 0)) {
          return refuse(v, GLECMA_VERIFY_CONSTANTS, 0);
        }
        break;
      case GLECMA_CONSTANT_TABLE:
        for (uint32_t t = 0; t < k->u.table.count; t++) {
          if (!is_start(v, k->u.table.targets[t])) {
            return refuse(v, GLECMA_VERIFY_JUMP_TARGET, 0);
          }
        }
        break;
      case GLECMA_CONSTANT_UNCOMPILED:
        if (!check_uncompiled(v, &k->u.uncompiled)) {
          return false;
        }
        break;
      case GLECMA_CONSTANT_UNIT: {
        const GLECMA_Unit * c = k->u.unit;
        if (c == NULL || c->code == NULL || c->privileged != u->privileged ||
            memcmp(c->identity, u->identity, sizeof(u->identity)) != 0 || c->ordinal <= u->ordinal ||
            c->source_start < u->source_start || c->source_end > u->source_end) {
          return refuse(v, GLECMA_VERIFY_NESTED, 0);
        }
        if (c->depth >= v->limits.function_depth) {
          return over(v, "function_depth");
        }
        if (c->depth + 1u > u->depth) {
          u->depth = c->depth + 1u;
        }
        break;
      }
      default:
        return refuse(v, GLECMA_VERIFY_CONSTANTS, 0);
    }
  }
  return true;
}

/* ---- Liveness ----------------------------------------------------------------------------- */

static void set_bit(uint64_t * s, int64_t i) {
  s[i >> 6] |= UINT64_C(1) << (i & 63);
}

static void clear_bit(uint64_t * s, int64_t i) {
  s[i >> 6] &= ~(UINT64_C(1) << (i & 63));
}

static void unite(uint64_t * to, const uint64_t * from, uint32_t words) {
  for (uint32_t w = 0; w < words; w++) {
    to[w] |= from[w];
  }
}

/* The block whose first instruction is at `offset`. */
static uint32_t block_at(const GLECMA_Unit * u, uint32_t offset) {
  uint32_t lo = 0, hi = u->block_total;
  while (hi - lo > 1u) {
    uint32_t mid = lo + (hi - lo) / 2u;
    if (u->block_starts[mid] <= offset) {
      lo = mid;
    }
    else {
      hi = mid;
    }
  }
  return lo;
}

static void uses(const GLECMA_Instruction * in, uint64_t * live) {
  for (uint32_t i = 0; i < in->info->operand_count; i++) {
    switch (in->info->operands[i]) {
      case GLECMA_OPERAND_R:
      case GLECMA_OPERAND_RW:
      case GLECMA_OPERAND_RAW_R:
        set_bit(live, in->operands[i]);
        break;
      case GLECMA_OPERAND_RANGE:
        for (int64_t k = 0; k < in->operands[i + 1u]; k++) {
          set_bit(live, in->operands[i] + k);
        }
        break;
      default:
        break;
    }
  }
}

static void defs(const GLECMA_Instruction * in, uint64_t * live) {
  for (uint32_t i = 0; i < in->info->operand_count; i++) {
    if (in->info->operands[i] == GLECMA_OPERAND_W || in->info->operands[i] == GLECMA_OPERAND_RAW_W) {
      clear_bit(live, in->operands[i]);
    }
  }
}

/* What is live on entry to `in`, given in `live` what is live on entry to the
 * instruction after it (nothing, when it cannot fall through). */
static void transfer(const GLECMA_Unit * u, const GLECMA_Instruction * in, uint64_t * live) {
  uint32_t words = u->live_words;
  /* A conditional instruction writes its slot only when it falls through. */
  defs(in, live);
  if (in->info->flow == GLECMA_FLOW_JUMP || in->info->flow == GLECMA_FLOW_BRANCH) {
    for (uint32_t i = 0; i < in->info->operand_count; i++) {
      if (in->info->operands[i] == GLECMA_OPERAND_JUMP) {
        uint32_t target = (uint32_t)((int64_t)in->offset + in->operands[i]);
        unite(live, u->live_in + (size_t)block_at(u, target) * words, words);
      }
    }
  }
  else if (in->info->flow == GLECMA_FLOW_SWITCH) {
    const GLECMA_Constant * table = &u->constants[in->operands[1]];
    for (uint32_t i = 0; i < table->u.table.count; i++) {
      unite(live, u->live_in + (size_t)block_at(u, table->u.table.targets[i]) * words, words);
    }
  }
  uses(in, live);
  /* A throw leaves before the writes, and the handler receives the exception
   * in its own slot. */
  if ((in->info->effects & GLECMA_EFFECT_THROW) != 0) {
    const GLECMA_Handler * h = glecma_unit_handler(u, in->offset);
    if (h != NULL) {
      const uint64_t * from = u->live_in + (size_t)block_at(u, h->target) * words;
      for (uint32_t w = 0; w < words; w++) {
        uint64_t bits = from[w];
        if (w == h->slot >> 6) {
          bits &= ~(UINT64_C(1) << (h->slot & 63u));
        }
        live[w] |= bits;
      }
    }
  }
}

/* The offsets of the instructions of block `b`; returns how many. */
static uint32_t block_instructions(const GLECMA_Unit * u, uint32_t b, uint32_t * offsets) {
  uint32_t end = b + 1u < u->block_total ? u->block_starts[b + 1u] : u->code_size;
  uint32_t n = 0;
  GLECMA_Instruction in;
  for (uint32_t at = u->block_starts[b]; at < end; at += in.length) {
    (void)glecma_decode(u->bytes, u->code_size, at, &in);
    offsets[n++] = at;
  }
  return n;
}

/* Walks block `b` backward from its end to the instruction at `stop`, leaving
 * in `live` what is live on entry there. */
static void walk_block(const GLECMA_Unit * u, uint32_t b, const uint32_t * offsets, uint32_t n, uint32_t stop,
    uint64_t * live) {
  GLECMA_Instruction in;
  memset(live, 0, (size_t)u->live_words * sizeof(*live));
  (void)glecma_decode(u->bytes, u->code_size, offsets[n - 1u], &in);
  if (b + 1u < u->block_total && in.info->flow != GLECMA_FLOW_END && in.info->flow != GLECMA_FLOW_JUMP) {
    unite(live, u->live_in + (size_t)(b + 1u) * u->live_words, u->live_words);
  }
  for (uint32_t i = n; i > 0; i--) {
    (void)glecma_decode(u->bytes, u->code_size, offsets[i - 1u], &in);
    transfer(u, &in, live);
    if (offsets[i - 1u] == stop) {
      break;
    }
  }
}

static bool make_liveness(V * v) {
  GLECMA_Unit * u = v->u;
  /* A block begins at the entry, at every target, after every instruction that
   * does not only fall through, and where a protected range begins or ends. */
  uint8_t * leader = glecma_unit_alloc(u, (size_t)u->code_size + 1u, 1);
  if (leader == NULL) {
    return no_memory(v);
  }
  leader[0] = 1;
  GLECMA_Instruction in;
  for (uint32_t i = 0; i < v->count; i++) {
    (void)get(v, i, &in);
    if (in.info->flow != GLECMA_FLOW_NEXT) {
      leader[in.offset + in.length] = 1;
      for (uint32_t k = 0; k < in.info->operand_count; k++) {
        if (in.info->operands[k] == GLECMA_OPERAND_JUMP) {
          leader[(int64_t)in.offset + in.operands[k]] = 1;
        }
      }
    }
    if (in.info->flow == GLECMA_FLOW_SWITCH) {
      const GLECMA_Constant * table = &u->constants[in.operands[1]];
      for (uint32_t k = 0; k < table->u.table.count; k++) {
        leader[table->u.table.targets[k]] = 1;
      }
    }
  }
  for (uint32_t i = 0; i < u->handler_count; i++) {
    leader[u->handlers[i].start] = 1;
    leader[u->handlers[i].end] = 1;
    leader[u->handlers[i].target] = 1;
  }
  uint32_t total = 0;
  for (uint32_t i = 0; i < u->code_size; i++) {
    total += leader[i];
  }
  uint32_t words = (u->slot_count + 63u) / 64u;
  /* The table's words are bounded by the cap on a unit's size. */
  if ((uint64_t)total * words > v->limits.instruction_bytes) {
    u->allocator->free_fn(u->allocator->ctx, leader);
    return over(v, "instruction_bytes");
  }
  u->block_starts = glecma_unit_alloc(u, total, sizeof(*u->block_starts));
  u->live_in = glecma_unit_alloc(u, (size_t)total * words, sizeof(*u->live_in));
  uint32_t * offsets = glecma_unit_alloc(u, v->count, sizeof(*offsets));
  uint64_t * live = glecma_unit_alloc(u, words, sizeof(*live));
  bool ok = u->block_starts != NULL && u->live_in != NULL && offsets != NULL && live != NULL;
  if (ok) {
    u->live_words = words;
    for (uint32_t i = 0; i < u->code_size; i++) {
      if (leader[i] != 0) {
        u->block_starts[u->block_total++] = i;
      }
    }
    /* Every edge but a back edge goes forward, so one reverse pass settles all
     * that does not pass through one, and each further pass one more level. */
    for (bool changed = true; changed;) {
      changed = false;
      for (uint32_t b = u->block_total; b > 0; b--) {
        uint32_t n = block_instructions(u, b - 1u, offsets);
        walk_block(u, b - 1u, offsets, n, offsets[0], live);
        uint64_t * into = u->live_in + (size_t)(b - 1u) * words;
        if (words != 0 && memcmp(into, live, (size_t)words * sizeof(*live)) != 0) {
          memcpy(into, live, (size_t)words * sizeof(*live));
          changed = true;
        }
      }
    }
  }
  u->allocator->free_fn(u->allocator->ctx, leader);
  u->allocator->free_fn(u->allocator->ctx, offsets);
  u->allocator->free_fn(u->allocator->ctx, live);
  return ok || no_memory(v);
}

bool glecma_unit_live_at(const GLECMA_Unit * unit, uint32_t offset, uint64_t * out) {
  if (unit == NULL || out == NULL || !glecma_unit_resume_point_valid(unit, offset, 0)) {
    return false;
  }
  uint32_t b = block_at(unit, offset);
  uint32_t end = b + 1u < unit->block_total ? unit->block_starts[b + 1u] : unit->code_size;
  uint32_t * offsets = unit->allocator->calloc_fn(unit->allocator->ctx, end - unit->block_starts[b], sizeof(*offsets));
  if (offsets == NULL) {
    return false;
  }
  uint32_t n = block_instructions(unit, b, offsets);
  walk_block(unit, b, offsets, n, offset, out);
  unit->allocator->free_fn(unit->allocator->ctx, offsets);
  return true;
}

/* ---- The whole ---------------------------------------------------------------------------- */

GLECMA_Result glecma_unit_verify(GLECMA_Unit * unit, const GLECMA_SealOptions * options,
    GLECMA_Failure * failure) {
  V v;
  memset(&v, 0, sizeof(v));
  v.u = unit;
  v.options = options;
  v.failure = failure;
  v.result = GLECMA_OK;
  if (options->verify != NULL) {
    options->verify->rule = GLECMA_VERIFY_OK;
    options->verify->offset = 0;
  }
  if (!glecma_limits_resolve(options->limits, &v.limits)) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "Limits with a size below their header", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  const GLECMA_Allocator * a = unit->allocator;
  a->free_fn(a->ctx, unit->block_starts);
  a->free_fn(a->ctx, unit->live_in);
  unit->block_starts = NULL;
  unit->live_in = NULL;
  unit->block_total = 0;
  if (check_sets(&v) && check_limits(&v) && check_header(&v) && decode_all(&v) && check_handlers(&v) &&
      check_constants(&v) && check_instructions(&v) && check_loops(&v) && check_scopes(&v) &&
      check_positions(&v) && check_blocks(&v) && check_module(&v) && make_liveness(&v)) {
    glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  }
  a->free_fn(a->ctx, v.offsets);
  a->free_fn(a->ctx, v.index);
  a->free_fn(a->ctx, v.raw_before);
  a->free_fn(a->ctx, v.loop_of);
  a->free_fn(a->ctx, v.loops);
  return v.result;
}
