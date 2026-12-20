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
 * The code unit's memory, its instructions' encoding and the reads of a
 * sealed unit.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "core/core_internal.h"
#include "unit/script.h"
#include "unit/unit.h"

#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/runtime-core/core.h>

#include <string.h>

/* ---- Memory ------------------------------------------------------------------------------- */

void * glecma_unit_alloc(GLECMA_Unit * unit, size_t count, size_t size) {
  return unit->allocator->calloc_fn(unit->allocator->ctx, count == 0 ? 1 : count, size);
}

static void unit_free(GLECMA_Unit * unit, void * p) {
  if (p != NULL) {
    unit->allocator->free_fn(unit->allocator->ctx, p);
  }
}

/* The next element of a growing array, zeroed; NULL for no memory. */
static void * grow(GLECMA_Unit * unit, void ** array, uint32_t * count, uint32_t * capacity, size_t size) {
  if (*count == *capacity) {
    if (*capacity > UINT32_MAX / 2u) {
      return NULL;
    }
    uint32_t next = *capacity == 0 ? 4u : *capacity * 2u;
    if ((size_t)next > SIZE_MAX / size) {
      return NULL;
    }
    void * p = unit->allocator->realloc_fn(unit->allocator->ctx, *array, (size_t)next * size);
    if (p == NULL) {
      return NULL;
    }
    *array = p;
    *capacity = next;
  }
  unsigned char * at = (unsigned char *)*array + (size_t)*count * size;
  memset(at, 0, size);
  (*count)++;
  return at;
}

#define ADD(fn, type, array, count, capacity)                                        \
  type * fn(GLECMA_Unit * unit) {                                                    \
    void * base = unit->array;                                                       \
    type * p = grow(unit, &base, &unit->count, &unit->capacity, sizeof(*unit->array)); \
    unit->array = base;                                                              \
    return p;                                                                        \
  }

ADD(glecma_unit_add_constant, GLECMA_Constant, constants, constant_count, constant_capacity)
ADD(glecma_unit_add_name, GLECMA_UString, names, name_count, name_capacity)
ADD(glecma_unit_add_site, GLECMA_TemplateSite, sites, site_count, site_capacity)
ADD(glecma_unit_add_scope, GLECMA_UnitScope, scopes, scope_count, scope_capacity)
ADD(glecma_unit_add_handler, GLECMA_Handler, handlers, handler_count, handler_capacity)
ADD(glecma_unit_add_position, GLECMA_Position, positions, position_count, position_capacity)
ADD(glecma_unit_add_poll, uint32_t, polls, poll_count, poll_capacity)
ADD(glecma_unit_add_block_range, GLECMA_BlockRange, blocks, block_count, block_capacity)
ADD(glecma_unit_add_module_request, GLECMA_ModuleRequest, module_requests, module_request_count,
    module_request_capacity)
ADD(glecma_unit_add_module_attribute, GLECMA_ModuleAttribute, module_attributes, module_attribute_count,
    module_attribute_capacity)
ADD(glecma_unit_add_module_entry, GLECMA_ModuleEntry, module_entries, module_entry_count, module_entry_capacity)

GLECMA_Result glecma_unit_add_feedback(GLECMA_Unit * unit, GLECMA_SiteKind site) {
  void * base = unit->feedback;
  uint8_t * p = grow(unit, &base, &unit->feedback_count, &unit->feedback_capacity, 1);
  unit->feedback = base;
  if (p == NULL) {
    return GLECMA_ERR_OOM;
  }
  *p = (uint8_t)site;
  return GLECMA_OK;
}

GLECMA_Result glecma_unit_add_set(GLECMA_Unit * unit, uint32_t id, uint32_t version) {
  if (unit->set_count >= sizeof(unit->sets) / sizeof(unit->sets[0])) {
    return GLECMA_ERR_INVALID;
  }
  unit->sets[unit->set_count].id = id;
  unit->sets[unit->set_count].version = version;
  unit->set_count++;
  return GLECMA_OK;
}

GLECMA_Result glecma_unit_set_slots(GLECMA_Unit * unit, uint32_t count) {
  uint8_t * p = glecma_unit_alloc(unit, count, 1);
  if (p == NULL) {
    return GLECMA_ERR_OOM;
  }
  unit_free(unit, unit->slot_types);
  unit->slot_types = p;
  unit->slot_count = count;
  return GLECMA_OK;
}

GLECMA_Result glecma_unit_string(GLECMA_Unit * unit, GLECMA_UString * out, const uint16_t * units,
    size_t length) {
  if (length > UINT32_MAX) {
    return GLECMA_ERR_INVALID;
  }
  uint16_t * p = NULL;
  if (length != 0) {
    p = glecma_unit_alloc(unit, length, sizeof(*p));
    if (p == NULL) {
      return GLECMA_ERR_OOM;
    }
    memcpy(p, units, length * sizeof(*p));
  }
  out->length = (uint32_t)length;
  out->units = p;
  return GLECMA_OK;
}

GLECMA_Result glecma_unit_new(const GLECMA_Allocator * allocator, GLECMA_Unit ** out,
    GLECMA_Failure * failure) {
  if (out == NULL) {
    return GLECMA_ERR_INVALID;
  }
  *out = NULL;
  if (allocator == NULL) {
    allocator = glecma_allocator_default();
  }
  GLECMA_Unit * unit = allocator->calloc_fn(allocator->ctx, 1, sizeof(*unit));
  if (unit == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "No memory for a code unit", NULL, NULL, 0, NULL);
    return GLECMA_ERR_OOM;
  }
  unit->allocator = allocator;
  unit->core_version = GLECMA_CORE_VERSION;
  unit->features.size = (uint32_t)sizeof(unit->features);
  *out = unit;
  return GLECMA_OK;
}

static void constant_destroy(GLECMA_Unit * unit, GLECMA_Constant * k) {
  switch (k->type) {
    case GLECMA_CONSTANT_BIGINT:
      unit_free(unit, k->u.bigint.words);
      break;
    case GLECMA_CONSTANT_STRING:
      unit_free(unit, k->u.string.units);
      break;
    case GLECMA_CONSTANT_UNIT:
      glecma_unit_release(k->u.unit);
      break;
    case GLECMA_CONSTANT_UNCOMPILED:
      unit_free(unit, k->u.uncompiled.private_names);
      unit_free(unit, k->u.uncompiled.free);
      break;
    case GLECMA_CONSTANT_TABLE:
      unit_free(unit, k->u.table.targets);
      break;
    default:
      break;
  }
}

static void unit_destroy(GLECMA_Unit * unit) {
  for (uint32_t i = 0; i < unit->constant_count; i++) {
    constant_destroy(unit, &unit->constants[i]);
  }
  for (uint32_t i = 0; i < unit->name_count; i++) {
    unit_free(unit, unit->names[i].units);
  }
  for (uint32_t i = 0; i < unit->site_count; i++) {
    GLECMA_TemplateSite * s = &unit->sites[i];
    for (uint32_t j = 0; j < s->count; j++) {
      if (s->raw != NULL) {
        unit_free(unit, s->raw[j].units);
      }
      if (s->cooked != NULL) {
        unit_free(unit, s->cooked[j].units);
      }
    }
    unit_free(unit, s->raw);
    unit_free(unit, s->cooked);
    unit_free(unit, s->cooked_present);
  }
  for (uint32_t i = 0; i < unit->scope_count; i++) {
    unit_free(unit, unit->scopes[i].bindings);
  }
  unit_free(unit, unit->slot_types);
  unit_free(unit, unit->bytes);
  unit_free(unit, unit->constants);
  unit_free(unit, unit->names);
  unit_free(unit, unit->sites);
  unit_free(unit, unit->scopes);
  unit_free(unit, unit->handlers);
  unit_free(unit, unit->positions);
  unit_free(unit, unit->polls);
  unit_free(unit, unit->written_params);
  unit_free(unit, unit->blocks);
  unit_free(unit, unit->module_requests);
  unit_free(unit, unit->module_attributes);
  unit_free(unit, unit->module_entries);
  unit_free(unit, unit->feedback);
  unit_free(unit, unit->block_starts);
  unit_free(unit, unit->live_in);
  glecma_script_release(unit->script);
  const GLECMA_Allocator * a = unit->allocator;
  a->free_fn(a->ctx, unit);
}

static void release_payload(void * payload) {
  unit_destroy(payload);
}

GLECMA_Result glecma_unit_seal(GLECMA_Unit * unit, const GLECMA_SealOptions * options,
    GLECMA_Failure * failure) {
  if (unit == NULL || options == NULL || unit->code != NULL) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A unit that is not a draft", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Result result = glecma_unit_verify(unit, options, failure);
  if (result != GLECMA_OK) {
    return result;
  }
  GRCORE_Code * code = NULL;
  if (grcore_code_create(unit->allocator, unit, release_payload, &code) != GRCORE_OK) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "No memory for a code unit's handle", NULL, NULL, 0, NULL);
    return GLECMA_ERR_OOM;
  }
  unit->code = code;
  return GLECMA_OK;
}

GLECMA_Unit * glecma_unit_retain(GLECMA_Unit * unit) {
  if (unit != NULL && unit->code != NULL) {
    (void)grcore_code_retain(unit->code);
  }
  return unit;
}

void glecma_unit_release(GLECMA_Unit * unit) {
  if (unit == NULL) {
    return;
  }
  if (unit->code == NULL) {
    unit_destroy(unit);
  }
  else {
    grcore_code_release(unit->code);
  }
}

size_t glecma_unit_refcount(const GLECMA_Unit * unit) {
  if (unit == NULL) {
    return 0;
  }
  return unit->code == NULL ? 1u : grcore_code_refcount(unit->code);
}

/* ---- Compiler caps ------------------------------------------------------------------------ */

static const char * const cap_limits[GLECMA_CAP_COUNT] = {
  [GLECMA_CAP_NONE] = NULL,
  [GLECMA_CAP_INSTRUCTION_BYTES] = "instruction_bytes",
  [GLECMA_CAP_CONSTANTS] = "constants",
  [GLECMA_CAP_SLOTS] = "slots",
  [GLECMA_CAP_HANDLERS] = "handlers",
  [GLECMA_CAP_FUNCTION_DEPTH] = "function_depth",
  [GLECMA_CAP_NATIVE_STACK] = "native_stack_bytes",
  [GLECMA_CAP_SOURCE_UNITS] = "source_units",
  [GLECMA_CAP_TOKENS] = "tokens",
  [GLECMA_CAP_LITERAL_LENGTH] = "literal_length",
  [GLECMA_CAP_NESTING] = "nesting",
  [GLECMA_CAP_NODES] = "nodes",
};

uint32_t glecma_compiler_cap_of_limit(const char * limit) {
  for (uint32_t i = 1; limit != NULL && i < GLECMA_CAP_COUNT; i++) {
    if (strcmp(cap_limits[i], limit) == 0) {
      return i;
    }
  }
  return GLECMA_CAP_NONE;
}

const char * glecma_compiler_cap_limit(uint32_t cap) {
  return cap < GLECMA_CAP_COUNT ? cap_limits[cap] : NULL;
}

/* ---- The encoding ------------------------------------------------------------------------- */

/* The bytes of one operand at a scale. A jump's displacement is two bytes, and
 * four under either prefix: one byte reaches too little. */
static uint32_t operand_width(GLECMA_OperandKind kind, uint32_t scale) {
  if (kind == GLECMA_OPERAND_JUMP) {
    return scale == 1u ? 2u : 4u;
  }
  return scale;
}

static uint64_t read_le(const uint8_t * p, uint32_t width) {
  uint64_t v = 0;
  for (uint32_t i = 0; i < width; i++) {
    v |= (uint64_t)p[i] << (8u * i);
  }
  return v;
}

bool glecma_decode(const uint8_t * bytes, uint32_t size, uint32_t offset, GLECMA_Instruction * out) {
  if (offset >= size) {
    return false;
  }
  uint32_t at = offset;
  uint32_t scale = 1;
  uint32_t opcode = bytes[at++];
  if (opcode == GLECMA_PREFIX_WIDE || opcode == GLECMA_PREFIX_EXTRA_WIDE) {
    scale = opcode == GLECMA_PREFIX_WIDE ? 2u : 4u;
    if (at >= size) {
      return false;
    }
    opcode = bytes[at++];
  }
  const GLECMA_OpInfo * info = glecma_op_info(opcode);
  if (info == NULL) {
    return false;
  }
  out->opcode = opcode;
  out->offset = offset;
  out->scale = scale;
  out->info = info;
  for (uint32_t i = 0; i < GLECMA_OPERANDS_MAX; i++) {
    out->operands[i] = 0;
  }
  for (uint32_t i = 0; i < info->operand_count; i++) {
    GLECMA_OperandKind kind = info->operands[i];
    uint32_t width = operand_width(kind, scale);
    if (size - at < width) {
      return false;
    }
    uint64_t raw = read_le(bytes + at, width);
    if (glecma_operand_signed(kind) && (raw & (UINT64_C(1) << (8u * width - 1u))) != 0) {
      out->operands[i] = -(int64_t)((UINT64_C(1) << (8u * width)) - raw);
    }
    else {
      out->operands[i] = (int64_t)raw;
    }
    at += width;
  }
  out->length = at - offset;
  return true;
}

static bool operand_fits(GLECMA_OperandKind kind, int64_t value, uint32_t scale) {
  uint32_t bits = 8u * operand_width(kind, scale);
  if (glecma_operand_signed(kind)) {
    return value >= -(int64_t)(UINT64_C(1) << (bits - 1u)) && value < (int64_t)(UINT64_C(1) << (bits - 1u));
  }
  return value >= 0 && (uint64_t)value < (UINT64_C(1) << bits);
}

GLECMA_Result glecma_unit_append_code(GLECMA_Unit * unit, const uint8_t * bytes, size_t count) {
  if (count > UINT32_MAX / 2u || unit->code_size > UINT32_MAX / 2u - count) {
    return GLECMA_ERR_INVALID;
  }
  uint32_t needed = unit->code_size + (uint32_t)count;
  if (needed > unit->code_capacity) {
    uint32_t next = unit->code_capacity == 0 ? 32u : unit->code_capacity;
    while (next < needed) {
      next *= 2u;
    }
    uint8_t * p = unit->allocator->realloc_fn(unit->allocator->ctx, unit->bytes, next);
    if (p == NULL) {
      return GLECMA_ERR_OOM;
    }
    unit->bytes = p;
    unit->code_capacity = next;
  }
  if (count != 0) {
    memcpy(unit->bytes + unit->code_size, bytes, count);
  }
  unit->code_size = needed;
  return GLECMA_OK;
}

GLECMA_Result glecma_unit_emit(GLECMA_Unit * unit, uint32_t opcode, const int64_t * operands,
    uint32_t min_scale) {
  const GLECMA_OpInfo * info = glecma_op_info(opcode);
  if (info == NULL || (info->operand_count != 0 && operands == NULL)) {
    return GLECMA_ERR_INVALID;
  }
  uint32_t scale = min_scale <= 1u ? 1u : min_scale == 2u ? 2u : 4u;
  for (;;) {
    bool fits = true;
    for (uint32_t i = 0; i < info->operand_count; i++) {
      fits = fits && operand_fits(info->operands[i], operands[i], scale);
    }
    if (fits) {
      break;
    }
    if (scale == 4u) {
      return GLECMA_ERR_INVALID;
    }
    scale *= 2u;
  }
  uint8_t out[2 + GLECMA_OPERANDS_MAX * 4];
  uint32_t n = 0;
  if (scale != 1u) {
    out[n++] = (uint8_t)(scale == 2u ? GLECMA_PREFIX_WIDE : GLECMA_PREFIX_EXTRA_WIDE);
  }
  out[n++] = (uint8_t)opcode;
  for (uint32_t i = 0; i < info->operand_count; i++) {
    uint32_t width = operand_width(info->operands[i], scale);
    uint64_t v = (uint64_t)operands[i];
    for (uint32_t b = 0; b < width; b++) {
      out[n++] = (uint8_t)(v >> (8u * b));
    }
  }
  return glecma_unit_append_code(unit, out, n);
}

/* ---- Reading ------------------------------------------------------------------------------ */

/* The block that holds `offset`, which the caller knows begins an instruction. */
static uint32_t block_of(const GLECMA_Unit * unit, uint32_t offset) {
  uint32_t lo = 0, hi = unit->block_total;
  while (hi - lo > 1u) {
    uint32_t mid = lo + (hi - lo) / 2u;
    if (unit->block_starts[mid] <= offset) {
      lo = mid;
    }
    else {
      hi = mid;
    }
  }
  return lo;
}

static bool starts_instruction(const GLECMA_Unit * unit, uint32_t offset) {
  if (unit->block_total == 0 || offset >= unit->code_size) {
    return false;
  }
  GLECMA_Instruction in;
  for (uint32_t at = unit->block_starts[block_of(unit, offset)]; at <= offset; at += in.length) {
    if (!glecma_decode(unit->bytes, unit->code_size, at, &in)) {
      return false;
    }
    if (at == offset) {
      return true;
    }
  }
  return false;
}

bool glecma_unit_resume_point_valid(const GLECMA_Unit * unit, uint32_t offset, uint32_t step) {
  if (unit == NULL || !starts_instruction(unit, offset)) {
    return false;
  }
  GLECMA_Instruction in;
  (void)glecma_decode(unit->bytes, unit->code_size, offset, &in);
  return step == 0 || step < in.info->step_count;
}

const GLECMA_Position * glecma_unit_position(const GLECMA_Unit * unit, uint32_t offset) {
  if (unit == NULL || unit->position_count == 0 || offset >= unit->code_size) {
    return NULL;
  }
  uint32_t lo = 0, hi = unit->position_count;
  while (hi - lo > 1u) {
    uint32_t mid = lo + (hi - lo) / 2u;
    if (unit->positions[mid].offset <= offset) {
      lo = mid;
    }
    else {
      hi = mid;
    }
  }
  return unit->positions[lo].offset <= offset ? &unit->positions[lo] : NULL;
}

const GLECMA_Handler * glecma_unit_handler(const GLECMA_Unit * unit, uint32_t offset) {
  /* The table is sorted by start, an outer range before the ranges it holds,
   * so the last one that covers is the innermost. */
  const GLECMA_Handler * found = NULL;
  for (uint32_t i = 0; unit != NULL && i < unit->handler_count && unit->handlers[i].start <= offset; i++) {
    if (offset < unit->handlers[i].end) {
      found = &unit->handlers[i];
    }
  }
  return found;
}
