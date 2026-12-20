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
 * The canonical serialized form of a code unit: the permanent prefix (magic,
 * container kind, format version, producer identity), the number of units,
 * then each unit in pre-order. Every number is little-endian and of a fixed
 * width, every list follows its count, and a nested unit is the index of a
 * later unit, so neither side recurses. There is no padding, no pointer and
 * nothing whose width follows the host's.
 *
 * The form is private to a build: the producer identity is the hash of the
 * library's version and its instruction catalog, and another build's bytes are
 * refused as unsupported, never as corrupt.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/libver.h>

#include "core/core_internal.h"
#include "unit/unit.h"

#include <ghoti.io/security/sha256.h>

#include <string.h>

#define MAGIC "GLCU"
#define CONTAINER_UNIT 1u
#define FORMAT_VERSION 1u
#define PREFIX_SIZE (4u + 4u + 4u + 32u)
/* A constant that names a nested unit by index, until the unit is sealed. */
#define CONSTANT_PENDING 0x80u

static bool producer_identity(uint8_t out[32]) {
  GSEC_Sha256 h;
  if (gsec_sha256_init(&h) != GSEC_OK) {
    return false;
  }
  bool ok = gsec_sha256_update(&h, GLECMA_VERSION_STRING, sizeof(GLECMA_VERSION_STRING)) == GSEC_OK;
  for (uint32_t op = 0; ok && op < 256u; op++) {
    const GLECMA_OpInfo * info = glecma_op_info(op);
    if (info == NULL) {
      continue;
    }
    uint8_t row[2u + GLECMA_OPERANDS_MAX] = {(uint8_t)op, info->operand_count};
    memcpy(row + 2, info->operands, GLECMA_OPERANDS_MAX);
    ok = gsec_sha256_update(&h, row, sizeof(row)) == GSEC_OK &&
        gsec_sha256_update(&h, info->name, strlen(info->name) + 1u) == GSEC_OK;
  }
  return ok && gsec_sha256_final(&h, out) == GSEC_OK;
}

/* ---- Writing ------------------------------------------------------------------------------ */

typedef struct {
  const GLECMA_Allocator * a;
  uint8_t * bytes;
  size_t size;
  size_t capacity;
  bool failed;
} W;

static void w_bytes(W * w, const void * p, size_t n) {
  if (w->failed || n == 0) {
    return;
  }
  if (w->capacity - w->size < n) {
    size_t next = w->capacity == 0 ? 256u : w->capacity;
    while (next - w->size < n) {
      next *= 2u;
    }
    uint8_t * grown = w->a->realloc_fn(w->a->ctx, w->bytes, next);
    if (grown == NULL) {
      w->failed = true;
      return;
    }
    w->bytes = grown;
    w->capacity = next;
  }
  memcpy(w->bytes + w->size, p, n);
  w->size += n;
}

static void w_le(W * w, uint64_t v, uint32_t width) {
  uint8_t b[8];
  for (uint32_t i = 0; i < width; i++) {
    b[i] = (uint8_t)(v >> (8u * i));
  }
  w_bytes(w, b, width);
}

static void w8(W * w, uint64_t v) {
  w_le(w, v, 1);
}

static void w32(W * w, uint64_t v) {
  w_le(w, v, 4);
}

static void w64(W * w, uint64_t v) {
  w_le(w, v, 8);
}

static void w_string(W * w, const GLECMA_UString * s) {
  w32(w, s->length);
  for (uint32_t i = 0; i < s->length; i++) {
    w_le(w, s->units[i], 2);
  }
}

static void w_indices(W * w, const uint32_t * p, uint32_t n) {
  w32(w, n);
  for (uint32_t i = 0; i < n; i++) {
    w32(w, p[i]);
  }
}

/* One unit; `children` gives the index of the unit each unit constant names,
 * in constant order. */
static void w_unit(W * w, const GLECMA_Unit * u, const uint32_t * children) {
  w32(w, u->core_version);
  w32(w, u->set_count);
  for (uint32_t i = 0; i < u->set_count; i++) {
    w32(w, u->sets[i].id);
    w32(w, u->sets[i].version);
  }
  w32(w, u->kind);
  w32(w, u->flags);
  w32(w, u->ordinal);
  w32(w, u->level);
  w8(w, u->privileged);
  w8(w, u->visibility);
  w32(w, u->features.count);
  for (uint32_t i = 0; i < u->features.count; i++) {
    const char * end = memchr(u->features.names[i], 0, GLECMA_FEATURE_NAME_MAX);
    size_t n = end != NULL ? (size_t)(end - u->features.names[i]) : GLECMA_FEATURE_NAME_MAX - 1u;
    w8(w, n);
    w_bytes(w, u->features.names[i], n);
  }
  w_bytes(w, u->identity, GLECMA_IDENTITY_SIZE);
  w64(w, u->source_start);
  w64(w, u->source_end);
  w32(w, u->slot_count);
  w32(w, u->param_count);
  w32(w, u->formal_length);
  w_bytes(w, u->slot_types, u->slot_count);
  w32(w, u->code_size);
  w_bytes(w, u->bytes, u->code_size);
  w32(w, u->constant_count);
  uint32_t child = 0;
  for (uint32_t i = 0; i < u->constant_count; i++) {
    const GLECMA_Constant * k = &u->constants[i];
    w8(w, k->type);
    switch (k->type) {
      case GLECMA_CONSTANT_NUMBER:
        w64(w, k->u.number_bits);
        break;
      case GLECMA_CONSTANT_BIGINT:
        w8(w, k->u.bigint.negative);
        w_indices(w, k->u.bigint.words, k->u.bigint.count);
        break;
      case GLECMA_CONSTANT_STRING:
        w_string(w, &k->u.string);
        break;
      case GLECMA_CONSTANT_UNIT:
        w32(w, children[child++]);
        w64(w, k->text_start);
        w64(w, k->text_end);
        break;
      case GLECMA_CONSTANT_TABLE:
        w_indices(w, k->u.table.targets, k->u.table.count);
        break;
      case GLECMA_CONSTANT_UNCOMPILED: {
        const GLECMA_Uncompiled * f = &k->u.uncompiled;
        w64(w, f->start);
        w64(w, f->end);
        w32(w, f->kind);
        w32(w, f->flags);
        w_indices(w, f->private_names, f->private_name_count);
        w32(w, f->summary);
        w32(w, f->suspends);
        w32(w, f->free_count);
        for (uint32_t b = 0; b < f->free_count; b++) {
          w32(w, f->free[b].name);
          w32(w, f->free[b].hops);
          w32(w, f->free[b].index);
          w8(w, f->free[b].home);
          w8(w, f->free[b].kind);
          w8(w, f->free[b].check);
          w8(w, f->free[b].reserved);
        }
        w32(w, f->compiler_cap);
        w32(w, f->ordinal);
        w32(w, f->level);
        w32(w, f->formal_length);
        w64(w, k->text_start);
        w64(w, k->text_end);
        break;
      }
      default:
        break;
    }
  }
  w32(w, u->name_count);
  for (uint32_t i = 0; i < u->name_count; i++) {
    w_string(w, &u->names[i]);
  }
  w32(w, u->site_count);
  for (uint32_t i = 0; i < u->site_count; i++) {
    const GLECMA_TemplateSite * s = &u->sites[i];
    w32(w, s->count);
    for (uint32_t j = 0; j < s->count; j++) {
      w_string(w, &s->raw[j]);
      w8(w, s->cooked_present[j]);
      if (s->cooked_present[j] != 0) {
        w_string(w, &s->cooked[j]);
      }
    }
  }
  w32(w, u->scope_count);
  for (uint32_t i = 0; i < u->scope_count; i++) {
    const GLECMA_UnitScope * s = &u->scopes[i];
    w8(w, s->kind);
    w32(w, s->parent);
    w32(w, s->start);
    w32(w, s->end);
    w32(w, s->binding_count);
    for (uint32_t j = 0; j < s->binding_count; j++) {
      w32(w, s->bindings[j].name);
      w32(w, s->bindings[j].index);
      w8(w, s->bindings[j].home);
      w8(w, s->bindings[j].tdz);
      w8(w, s->bindings[j].kind);
    }
  }
  w32(w, u->handler_count);
  for (uint32_t i = 0; i < u->handler_count; i++) {
    const GLECMA_Handler * h = &u->handlers[i];
    w32(w, h->start);
    w32(w, h->end);
    w32(w, h->target);
    w32(w, h->slot);
    w8(w, h->kind);
    w8(w, h->flags);
  }
  w32(w, u->position_count);
  for (uint32_t i = 0; i < u->position_count; i++) {
    const GLECMA_Position * p = &u->positions[i];
    w32(w, p->offset);
    w32(w, p->line);
    w32(w, p->column);
    w8(w, p->kind);
    w64(w, p->source_offset);
  }
  w_indices(w, u->polls, u->poll_count);
  w_indices(w, u->written_params, u->written_param_count);
  w32(w, u->counter_count);
  w32(w, u->block_count);
  for (uint32_t i = 0; i < u->block_count; i++) {
    const GLECMA_BlockRange * b = &u->blocks[i];
    w32(w, b->offset);
    w32(w, b->counter);
    w64(w, b->start);
    w64(w, b->end);
  }
  w32(w, u->feedback_count);
  w_bytes(w, u->feedback, u->feedback_count);
  w32(w, u->module_request_count);
  for (uint32_t i = 0; i < u->module_request_count; i++) {
    const GLECMA_ModuleRequest * m = &u->module_requests[i];
    w32(w, m->specifier);
    w32(w, m->attribute_first);
    w32(w, m->attribute_count);
  }
  w32(w, u->module_attribute_count);
  for (uint32_t i = 0; i < u->module_attribute_count; i++) {
    w32(w, u->module_attributes[i].key);
    w32(w, u->module_attributes[i].value);
  }
  w32(w, u->module_entry_count);
  for (uint32_t i = 0; i < u->module_entry_count; i++) {
    const GLECMA_ModuleEntry * e = &u->module_entries[i];
    w8(w, e->kind);
    w32(w, e->request);
    w32(w, e->name);
    w32(w, e->local);
  }
}

GLECMA_Result glecma_unit_serialize(const GLECMA_Unit * unit, GLECMA_SerialPurpose purpose,
    const GLECMA_Allocator * allocator, uint8_t ** out, size_t * out_size, GLECMA_Failure * failure) {
  if (unit == NULL || unit->code == NULL || out == NULL || out_size == NULL ||
      (purpose != GLECMA_SERIAL_CACHE && purpose != GLECMA_SERIAL_IMAGE)) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "Nothing to serialize", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  if (allocator == NULL) {
    allocator = glecma_allocator_default();
  }
  *out = NULL;
  *out_size = 0;
  const GLECMA_Unit ** list = NULL;
  uint32_t count = 0;
  if (glecma_unit_list(unit, allocator, &list, &count) != GLECMA_OK) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "No memory to serialize a unit", NULL, NULL, 0, NULL);
    return GLECMA_ERR_OOM;
  }
  GLECMA_Result result = GLECMA_OK;
  uint8_t producer[32];
  uint32_t * sizes = allocator->calloc_fn(allocator->ctx, count, sizeof(*sizes));
  uint32_t * children = NULL;
  W w = {allocator, NULL, 0, 0, sizes == NULL};
  for (uint32_t i = 0; i < count; i++) {
    /* A privileged unit is never written to a cache or a snapshot. */
    if (list[i]->privileged != 0 && purpose != GLECMA_SERIAL_IMAGE) {
      result = GLECMA_ERR_INVALID;
      glecma_failure_set(failure, result, "A privileged code unit is never written to a cache", NULL, NULL, 0,
          NULL);
      goto done;
    }
  }
  if (!producer_identity(producer)) {
    result = GLECMA_ERR_INTERNAL;
    glecma_failure_set(failure, result, "The hash refused", NULL, NULL, 0, NULL);
    goto done;
  }
  w_bytes(&w, MAGIC, 4);
  w32(&w, CONTAINER_UNIT);
  w32(&w, FORMAT_VERSION);
  w_bytes(&w, producer, sizeof(producer));
  w32(&w, count);
  /* The size of each unit's subtree in the pre-order list, from the leaves. */
  for (uint32_t n = count; !w.failed && n > 0; n--) {
    const GLECMA_Unit * u = list[n - 1u];
    uint32_t at = n;
    for (uint32_t i = 0; i < u->constant_count; i++) {
      if (u->constants[i].type == GLECMA_CONSTANT_UNIT) {
        at += sizes[at];
      }
    }
    sizes[n - 1u] = at - (n - 1u);
  }
  for (uint32_t n = 0; !w.failed && n < count; n++) {
    const GLECMA_Unit * u = list[n];
    void * grown = allocator->realloc_fn(allocator->ctx, children,
        ((size_t)u->constant_count + 1u) * sizeof(*children));
    if (grown == NULL) {
      w.failed = true;
      break;
    }
    children = grown;
    uint32_t at = n + 1u, child = 0;
    for (uint32_t i = 0; i < u->constant_count; i++) {
      if (u->constants[i].type == GLECMA_CONSTANT_UNIT) {
        children[child++] = at;
        at += sizes[at];
      }
    }
    w_unit(&w, u, children);
  }
  if (w.failed) {
    result = GLECMA_ERR_OOM;
    glecma_failure_set(failure, result, "No memory to serialize a unit", NULL, NULL, 0, NULL);
    goto done;
  }
  *out = w.bytes;
  *out_size = w.size;
  w.bytes = NULL;
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
done:
  allocator->free_fn(allocator->ctx, w.bytes);
  allocator->free_fn(allocator->ctx, children);
  allocator->free_fn(allocator->ctx, sizes);
  allocator->free_fn(allocator->ctx, list);
  return result;
}

/* ---- Reading ------------------------------------------------------------------------------ */

typedef struct {
  const uint8_t * p;
  size_t left;
  GLECMA_Result result; /* GLECMA_OK until something is wrong. */
} R;

static void r_fail(R * r, GLECMA_Result result) {
  if (r->result == GLECMA_OK) {
    r->result = result;
  }
  r->left = 0;
}

static const uint8_t * r_bytes(R * r, size_t n) {
  if (r->result != GLECMA_OK || n > r->left) {
    r_fail(r, GLECMA_ERR_CORRUPT);
    return NULL;
  }
  const uint8_t * p = r->p;
  r->p += n;
  r->left -= n;
  return p;
}

static uint64_t r_le(R * r, uint32_t width) {
  const uint8_t * p = r_bytes(r, width);
  uint64_t v = 0;
  for (uint32_t i = 0; p != NULL && i < width; i++) {
    v |= (uint64_t)p[i] << (8u * i);
  }
  return v;
}

static uint32_t r8(R * r) {
  return (uint32_t)r_le(r, 1);
}

static uint32_t r32(R * r) {
  return (uint32_t)r_le(r, 4);
}

static uint64_t r64(R * r) {
  return r_le(r, 8);
}

/* A count of items of at least `each` bytes: never more than the bytes left,
 * so no count makes the reader allocate beyond the input's size. */
static uint32_t r_count(R * r, uint32_t each) {
  uint32_t n = r32(r);
  if (n > r->left / each) {
    r_fail(r, GLECMA_ERR_CORRUPT);
    return 0;
  }
  return n;
}

static void * r_array(R * r, GLECMA_Unit * u, size_t count, size_t size) {
  void * p = glecma_unit_alloc(u, count, size);
  if (p == NULL) {
    r_fail(r, GLECMA_ERR_OOM);
  }
  return p;
}

static void r_string(R * r, GLECMA_Unit * u, GLECMA_UString * out) {
  uint32_t n = r_count(r, 2);
  if (n == 0) {
    return;
  }
  uint16_t * units = r_array(r, u, n, sizeof(*units));
  if (units == NULL) {
    return;
  }
  for (uint32_t i = 0; i < n; i++) {
    units[i] = (uint16_t)r_le(r, 2);
  }
  out->units = units;
  out->length = n;
}

static void r_indices(R * r, GLECMA_Unit * u, uint32_t ** out, uint32_t * out_count) {
  uint32_t n = r_count(r, 4);
  uint32_t * p = n == 0 ? NULL : r_array(r, u, n, sizeof(*p));
  if (n != 0 && p == NULL) {
    return;
  }
  for (uint32_t i = 0; i < n; i++) {
    p[i] = r32(r);
  }
  *out = p;
  *out_count = n;
}

#define R_ADD(ptr, fn, unit)     \
  do {                           \
    (ptr) = fn(unit);            \
    if ((ptr) == NULL) {         \
      r_fail(r, GLECMA_ERR_OOM); \
      return;                    \
    }                            \
  } while (0)

static void r_constant(R * r, GLECMA_Unit * u) {
  GLECMA_Constant * k;
  R_ADD(k, glecma_unit_add_constant, u);
  uint32_t type = r8(r);
  k->type = type;
  switch (type) {
    case GLECMA_CONSTANT_NUMBER:
      k->u.number_bits = r64(r);
      break;
    case GLECMA_CONSTANT_BIGINT:
      k->u.bigint.negative = r8(r);
      r_indices(r, u, &k->u.bigint.words, &k->u.bigint.count);
      break;
    case GLECMA_CONSTANT_STRING:
      r_string(r, u, &k->u.string);
      break;
    case GLECMA_CONSTANT_UNIT:
      k->type = CONSTANT_PENDING;
      k->u.number_bits = r32(r);
      k->text_start = r64(r);
      k->text_end = r64(r);
      break;
    case GLECMA_CONSTANT_TABLE:
      r_indices(r, u, &k->u.table.targets, &k->u.table.count);
      break;
    case GLECMA_CONSTANT_UNCOMPILED: {
      GLECMA_Uncompiled * f = &k->u.uncompiled;
      f->start = r64(r);
      f->end = r64(r);
      f->kind = r32(r);
      f->flags = r32(r);
      r_indices(r, u, &f->private_names, &f->private_name_count);
      f->summary = r32(r);
      f->suspends = r32(r);
      uint32_t free_count = r_count(r, 16);
      if (free_count != 0) {
        f->free = r_array(r, u, free_count, sizeof(*f->free));
        if (f->free == NULL) {
          break;
        }
      }
      for (uint32_t b = 0; b < free_count; b++) {
        f->free[b].name = r32(r);
        f->free[b].hops = r32(r);
        f->free[b].index = r32(r);
        f->free[b].home = (uint8_t)r8(r);
        f->free[b].kind = (uint8_t)r8(r);
        f->free[b].check = (uint8_t)r8(r);
        f->free[b].reserved = (uint8_t)r8(r);
      }
      f->free_count = free_count;
      f->compiler_cap = r32(r);
      f->ordinal = r32(r);
      f->level = r32(r);
      f->formal_length = r32(r);
      k->text_start = r64(r);
      k->text_end = r64(r);
      break;
    }
    default:
      k->type = GLECMA_CONSTANT_NUMBER;
      r_fail(r, GLECMA_ERR_CORRUPT);
      break;
  }
}

static void r_unit(R * r, GLECMA_Unit * u) {
  u->core_version = r32(r);
  uint32_t sets = r_count(r, 8);
  if (sets > sizeof(u->sets) / sizeof(u->sets[0])) {
    r_fail(r, GLECMA_ERR_CORRUPT);
    return;
  }
  for (uint32_t i = 0; i < sets; i++) {
    u->sets[i].id = r32(r);
    u->sets[i].version = r32(r);
  }
  u->set_count = sets;
  u->kind = r32(r);
  u->flags = r32(r);
  u->ordinal = r32(r);
  u->level = r32(r);
  u->privileged = r8(r);
  u->visibility = r8(r);
  uint32_t features = r_count(r, 2);
  if (features > sizeof(u->features.names) / sizeof(u->features.names[0])) {
    r_fail(r, GLECMA_ERR_CORRUPT);
    return;
  }
  for (uint32_t i = 0; i < features; i++) {
    uint32_t n = r8(r);
    const uint8_t * name = r_bytes(r, n);
    if (name == NULL || n == 0 || n >= GLECMA_FEATURE_NAME_MAX || memchr(name, 0, n) != NULL) {
      r_fail(r, GLECMA_ERR_CORRUPT);
      return;
    }
    memcpy(u->features.names[i], name, n);
    u->features.count = i + 1u;
  }
  const uint8_t * identity = r_bytes(r, GLECMA_IDENTITY_SIZE);
  if (identity != NULL) {
    memcpy(u->identity, identity, GLECMA_IDENTITY_SIZE);
  }
  u->source_start = r64(r);
  u->source_end = r64(r);
  uint32_t slots = r32(r);
  u->param_count = r32(r);
  u->formal_length = r32(r);
  const uint8_t * slot_types = r_bytes(r, slots);
  if (slot_types == NULL) {
    return;
  }
  if (glecma_unit_set_slots(u, slots) != GLECMA_OK) {
    r_fail(r, GLECMA_ERR_OOM);
    return;
  }
  if (slots != 0) {
    memcpy(u->slot_types, slot_types, slots);
  }
  uint32_t code_size = r32(r);
  const uint8_t * code = r_bytes(r, code_size);
  if (code == NULL) {
    return;
  }
  if (glecma_unit_append_code(u, code, code_size) != GLECMA_OK) {
    r_fail(r, GLECMA_ERR_OOM);
    return;
  }
  uint32_t n = r_count(r, 2);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    r_constant(r, u);
  }
  n = r_count(r, 4);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    GLECMA_UString * name;
    R_ADD(name, glecma_unit_add_name, u);
    r_string(r, u, name);
  }
  n = r_count(r, 4);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    GLECMA_TemplateSite * s;
    R_ADD(s, glecma_unit_add_site, u);
    uint32_t count = r_count(r, 5);
    s->raw = r_array(r, u, count, sizeof(*s->raw));
    s->cooked = r_array(r, u, count, sizeof(*s->cooked));
    s->cooked_present = r_array(r, u, count, 1);
    if (s->raw == NULL || s->cooked == NULL || s->cooked_present == NULL) {
      return;
    }
    s->count = count;
    for (uint32_t j = 0; j < count && r->result == GLECMA_OK; j++) {
      r_string(r, u, &s->raw[j]);
      uint32_t present = r8(r);
      if (present > 1u) {
        r_fail(r, GLECMA_ERR_CORRUPT);
      }
      s->cooked_present[j] = (uint8_t)present;
      if (present == 1u) {
        r_string(r, u, &s->cooked[j]);
      }
    }
  }
  n = r_count(r, 17);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    GLECMA_UnitScope * s;
    R_ADD(s, glecma_unit_add_scope, u);
    s->kind = r8(r);
    s->parent = r32(r);
    s->start = r32(r);
    s->end = r32(r);
    uint32_t count = r_count(r, 10);
    s->bindings = r_array(r, u, count, sizeof(*s->bindings));
    if (s->bindings == NULL) {
      return;
    }
    s->binding_count = count;
    for (uint32_t j = 0; j < count; j++) {
      s->bindings[j].name = r32(r);
      s->bindings[j].index = r32(r);
      s->bindings[j].home = (uint8_t)r8(r);
      s->bindings[j].tdz = (uint8_t)r8(r);
      s->bindings[j].kind = (uint8_t)r8(r);
    }
  }
  n = r_count(r, 18);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    GLECMA_Handler * h;
    R_ADD(h, glecma_unit_add_handler, u);
    h->start = r32(r);
    h->end = r32(r);
    h->target = r32(r);
    h->slot = r32(r);
    h->kind = (uint8_t)r8(r);
    h->flags = (uint8_t)r8(r);
  }
  n = r_count(r, 21);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    GLECMA_Position * p;
    R_ADD(p, glecma_unit_add_position, u);
    p->offset = r32(r);
    p->line = r32(r);
    p->column = r32(r);
    p->kind = r8(r);
    p->source_offset = r64(r);
  }
  r_indices(r, u, &u->polls, &u->poll_count);
  u->poll_capacity = u->poll_count;
  r_indices(r, u, &u->written_params, &u->written_param_count);
  u->counter_count = r32(r);
  n = r_count(r, 24);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    GLECMA_BlockRange * b;
    R_ADD(b, glecma_unit_add_block_range, u);
    b->offset = r32(r);
    b->counter = r32(r);
    b->start = r64(r);
    b->end = r64(r);
  }
  n = r_count(r, 1);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    uint32_t site = r8(r);
    if (glecma_unit_add_feedback(u, (GLECMA_SiteKind)site) != GLECMA_OK) {
      r_fail(r, GLECMA_ERR_OOM);
    }
  }
  n = r_count(r, 12);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    GLECMA_ModuleRequest * m;
    R_ADD(m, glecma_unit_add_module_request, u);
    m->specifier = r32(r);
    m->attribute_first = r32(r);
    m->attribute_count = r32(r);
  }
  n = r_count(r, 8);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    GLECMA_ModuleAttribute * m;
    R_ADD(m, glecma_unit_add_module_attribute, u);
    m->key = r32(r);
    m->value = r32(r);
  }
  n = r_count(r, 13);
  for (uint32_t i = 0; i < n && r->result == GLECMA_OK; i++) {
    GLECMA_ModuleEntry * e;
    R_ADD(e, glecma_unit_add_module_entry, u);
    e->kind = (uint8_t)r8(r);
    e->request = r32(r);
    e->name = r32(r);
    e->local = r32(r);
  }
}

GLECMA_Result glecma_unit_deserialize(const uint8_t * bytes, size_t size, GLECMA_UnitOrigin origin,
    const GLECMA_Limits * limits, const GLECMA_Allocator * allocator, GLECMA_Unit ** out,
    GLECMA_VerifyError * verify, GLECMA_Failure * failure) {
  if (out == NULL || (bytes == NULL && size != 0)) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "Nothing to read", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  *out = NULL;
  if (verify != NULL) {
    verify->rule = GLECMA_VERIFY_OK;
    verify->offset = 0;
  }
  if (allocator == NULL) {
    allocator = glecma_allocator_default();
  }
  R reader = {bytes, size, GLECMA_OK};
  R * r = &reader;
  const uint8_t * magic = r_bytes(r, 4);
  if (magic == NULL || memcmp(magic, MAGIC, 4) != 0) {
    glecma_failure_set(failure, GLECMA_ERR_CORRUPT, "Not a serialized code unit", NULL, NULL, 0, NULL);
    return GLECMA_ERR_CORRUPT;
  }
  uint32_t container = r32(r);
  uint32_t format = r32(r);
  const uint8_t * theirs = r_bytes(r, 32);
  uint8_t ours[32];
  if (theirs == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_CORRUPT, "A serialized code unit cut short", NULL, NULL, 0, NULL);
    return GLECMA_ERR_CORRUPT;
  }
  if (!producer_identity(ours)) {
    glecma_failure_set(failure, GLECMA_ERR_INTERNAL, "The hash refused", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INTERNAL;
  }
  const char * foreign = container != CONTAINER_UNIT ? "another container kind"
      : format != FORMAT_VERSION                     ? "another format version"
      : memcmp(theirs, ours, sizeof(ours)) != 0      ? "another build"
                                                     : NULL;
  if (foreign != NULL) {
    glecma_failure_set(failure, GLECMA_ERR_UNSUPPORTED, "A serialized code unit this build cannot use", NULL, NULL,
        0, foreign);
    return GLECMA_ERR_UNSUPPORTED;
  }

  uint32_t count = r_count(r, 1);
  GLECMA_Unit ** units = count == 0 ? NULL : allocator->calloc_fn(allocator->ctx, count, sizeof(*units));
  uint8_t * used = count == 0 ? NULL : allocator->calloc_fn(allocator->ctx, count, 1);
  GLECMA_Result result = r->result;
  if (result == GLECMA_OK && count == 0) {
    result = GLECMA_ERR_CORRUPT;
  }
  else if (result == GLECMA_OK && (units == NULL || used == NULL)) {
    result = GLECMA_ERR_OOM;
  }
  for (uint32_t i = 0; result == GLECMA_OK && i < count; i++) {
    result = glecma_unit_new(allocator, &units[i], NULL);
    if (result == GLECMA_OK) {
      r_unit(r, units[i]);
      result = r->result;
    }
  }
  if (result == GLECMA_OK && r->left != 0) {
    result = GLECMA_ERR_CORRUPT;
  }
  if (result != GLECMA_OK) {
    glecma_failure_set(failure, result, "A serialized code unit could not be read", NULL, NULL, 0, NULL);
  }
  /* Sealed from the last: every nested unit is later than the unit that names it. */
  for (uint32_t i = count; result == GLECMA_OK && i > 0; i--) {
    GLECMA_Unit * u = units[i - 1u];
    for (uint32_t c = 0; result == GLECMA_OK && c < u->constant_count; c++) {
      if (u->constants[c].type != CONSTANT_PENDING) {
        continue;
      }
      uint64_t child = u->constants[c].u.number_bits;
      if (child < i || child >= count || used[child] != 0) {
        result = GLECMA_ERR_CORRUPT;
        glecma_failure_set(failure, result, "A serialized code unit's nesting is not a tree", NULL, NULL, 0, NULL);
        break;
      }
      /* The reference the list held passes to the constant. */
      u->constants[c].type = GLECMA_CONSTANT_UNIT;
      u->constants[c].u.unit = units[child];
      units[child] = NULL;
      used[child] = 1;
    }
    if (result == GLECMA_OK) {
      GLECMA_SealOptions options = {origin, limits, verify};
      result = glecma_unit_seal(u, &options, failure);
    }
  }
  for (uint32_t i = 1; result == GLECMA_OK && i < count; i++) {
    if (used[i] == 0) {
      result = GLECMA_ERR_CORRUPT;
      glecma_failure_set(failure, result, "A serialized code unit holds a unit nothing names", NULL, NULL, 0, NULL);
    }
  }
  if (result == GLECMA_OK) {
    *out = units[0];
    units[0] = NULL;
  }
  for (uint32_t i = 0; units != NULL && i < count; i++) {
    glecma_unit_release(units[i]);
  }
  allocator->free_fn(allocator->ctx, units);
  allocator->free_fn(allocator->ctx, used);
  return result;
}
