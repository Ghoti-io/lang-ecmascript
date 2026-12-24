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
 * The BigInt cell: an eight-byte header (the limb count and the sign) and the
 * magnitude's 32-bit limbs, least significant first, with no high zero limb:
 * the form the arithmetic reads and writes, so the cell's limbs are handed to
 * it as they are.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "value/hash.h"

#include <ghoti.io/runtime-heap/heap.h>

#include <stddef.h>
#include <string.h>

typedef struct {
  uint32_t count;     ///< Limbs; 0 for zero.
  uint8_t negative;   ///< 1 for a negative BigInt; never for zero.
  uint8_t reserved[3]; ///< Zero.
  GLECMA_BigIntLimb limbs[]; ///< At offset 8, least significant first.
} BigIntCell;

_Static_assert(offsetof(BigIntCell, limbs) == 8, "the header is eight bytes");
_Static_assert(sizeof(GLECMA_BigIntLimb) == 4u && GLECMA_BIGINT_LIMB_BITS == 32u,
    "32-bit limbs on every target: the arithmetic's width");
// The largest cap is 2^32 bits, 2^27 limbs: a count fits the header.
_Static_assert(GLECMA_BIGINT_BITS_MAX / GLECMA_BIGINT_LIMB_BITS <= UINT32_MAX, "a limb count fits the header");

/* A limb is two units of work, sixteen bits each, and this many limbs are one report of it. */
#define UNITS_PER_LIMB 2u
#define POLLED_LIMBS (GLECMA_WORK_CHUNK / UNITS_PER_LIMB)

// The payload is plain data. A heap image copies it as it is; the fixed-endian
// form an image carries across byte orders is the heap image's own work.
static GRHEAP_Result bigint_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result bigint_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type bigint_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript bigint", sizeof(BigIntCell), NULL,
    NULL, NULL, bigint_snapshot, bigint_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_bigint_type(void) {
  return &bigint_type;
}

void * glecma_bigint_cell(const GLECMA_Agent * agent, GLECMA_Value value) {
  if (agent == NULL || !glecma_value_is_bigint(value)) {
    return NULL;
  }
  void * cell = glecma_value_cell(value);
  return grheap_type_of(agent->heap, cell) == &bigint_type ? cell : NULL;
}

static const BigIntCell * cell_of(GLECMA_Value v) {
  return glecma_value_cell(v);
}

/* ---- Making ------------------------------------------------------------------ */

static unsigned limb_bits(GLECMA_BigIntLimb x) {
  unsigned n = 0;
  while (x != 0) {
    n++;
    x >>= 1;
  }
  return n;
}

// The low 64 bits of a magnitude: its first two limbs.
static uint64_t low64(const BigIntCell * b) {
  uint64_t low = b->count > 0 ? b->limbs[0] : 0u;
  return b->count > 1 ? low | (uint64_t)b->limbs[1] << 32 : low;
}

static GLECMA_Result invalid(GLECMA_Failure * failure, const char * message) {
  glecma_failure_set(failure, GLECMA_ERR_INVALID, message, NULL, NULL, 0, NULL);
  return GLECMA_ERR_INVALID;
}

GLECMA_Result glecma_bigint_new_space(GLECMA_Agent * agent, size_t limbs, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (agent->depth == 0) {
    return invalid(failure, "No handle scope is open");
  }
  GLECMA_Handle handle;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, &bigint_type, offsetof(BigIntCell, limbs) + limbs * sizeof(GLECMA_BigIntLimb), &cell,
      failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  BigIntCell * b = cell;
  b->count = 0;
  b->negative = 0;
  memset(b->reserved, 0, sizeof(b->reserved));
  (void)glecma_handle_set(agent, handle, glecma_value_from_cell(GLECMA_TAG_BIGINT, b));
  *out_handle = handle;
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

GLECMA_BigIntLimb * glecma_bigint_space(GLECMA_Value v) {
  return ((BigIntCell *)glecma_value_cell(v))->limbs;
}

void glecma_bigint_finish(GLECMA_Value v, size_t count, bool negative) {
  BigIntCell * b = glecma_value_cell(v);
  while (count > 0 && b->limbs[count - 1] == 0) {
    count--;
  }
  b->count = (uint32_t)count;
  b->negative = (uint8_t)(negative && count > 0);
}

// A new cell of `count` limbs copied from the caller's memory, which the allocation cannot move.
static GLECMA_Result make(GLECMA_Agent * agent, bool negative, const GLECMA_BigIntLimb * limbs, size_t count,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_bigint_new_space(agent, count, out_handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, *out_handle, &v);
  if (count > 0) {
    memcpy(glecma_bigint_space(v), limbs, count * sizeof(GLECMA_BigIntLimb));
  }
  glecma_bigint_finish(v, count, negative);
  return GLECMA_OK;
}

GLECMA_Result glecma_bigint_compact(GLECMA_Agent * agent, GLECMA_Handle source, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  GLECMA_Value from = GLECMA_UNDEFINED, to = GLECMA_UNDEFINED;
  GLECMA_Handle made = GLECMA_NO_HANDLE;
  (void)glecma_handle_get(agent, source, &from);
  GLECMA_Result r = glecma_bigint_new_space(agent, cell_of(from)->count, &made, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  (void)glecma_handle_get(agent, source, &from); // the allocation may have moved it
  (void)glecma_handle_get(agent, made, &to);
  const BigIntCell * b = cell_of(from);
  if (b->count > 0) {
    memcpy(glecma_bigint_space(to), b->limbs, (size_t)b->count * sizeof(GLECMA_BigIntLimb));
  }
  glecma_bigint_finish(to, b->count, b->negative != 0);
  *out_handle = made;
  return GLECMA_OK;
}

static GLECMA_Result too_big(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The BigInt would have more bits than the bigint_bits cap", NULL,
      "bigint_bits", 0, NULL);
  return GLECMA_ERR_LIMIT;
}

GLECMA_Result glecma_bigint_from_limbs(GLECMA_Agent * agent, bool negative, const GLECMA_BigIntLimb * limbs,
    size_t count, GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL || (limbs == NULL && count > 0)) {
    return invalid(failure, "A NULL agent, input or output");
  }
  // The canonical length: high zero limbs dropped, from the top down.
  while (count > 0 && limbs[count - 1] == 0) {
    count--;
  }
  if (count > 0) {
    uint64_t bits = (uint64_t)(count - 1) * GLECMA_BIGINT_LIMB_BITS + limb_bits(limbs[count - 1]);
    if (count - 1 > (size_t)(UINT64_MAX / GLECMA_BIGINT_LIMB_BITS) ||
        bits > agent->options[GLECMA_OPTION_BIGINT_BITS]) {
      return too_big(failure);
    }
  }
  return make(agent, negative, limbs, count, out_handle, failure);
}

// A magnitude of 64 bits as two limbs, least significant first.
static GLECMA_Result from_magnitude64(GLECMA_Agent * agent, bool negative, uint64_t magnitude,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  GLECMA_BigIntLimb limbs[2] = {(GLECMA_BigIntLimb)magnitude, (GLECMA_BigIntLimb)(magnitude >> 32)};
  return glecma_bigint_from_limbs(agent, negative, limbs, 2, out_handle, failure);
}

GLECMA_Result glecma_bigint_from_uint64(GLECMA_Agent * agent, uint64_t value, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  return from_magnitude64(agent, false, value, out_handle, failure);
}

GLECMA_Result glecma_bigint_from_int64(GLECMA_Agent * agent, int64_t value, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  // The magnitude of INT64_MIN is 2^63, which a uint64_t holds.
  uint64_t magnitude = value < 0 ? (uint64_t)0 - (uint64_t)value : (uint64_t)value;
  return from_magnitude64(agent, value < 0, magnitude, out_handle, failure);
}

/* ---- Reading ----------------------------------------------------------------- */

size_t glecma_bigint_value_limb_count(GLECMA_Value v) {
  return cell_of(v)->count;
}

const GLECMA_BigIntLimb * glecma_bigint_value_limbs(GLECMA_Value v) {
  return cell_of(v)->limbs;
}

GLECMA_Result glecma_bigint_read_limbs(const GLECMA_Agent * agent, GLECMA_Handle h, GLECMA_BigIntLimb * out,
    size_t capacity, size_t * out_count) {
  GLECMA_Value v;
  if (agent == NULL || out_count == NULL || glecma_handle_get(agent, h, &v) != GLECMA_OK ||
      glecma_bigint_cell(agent, v) == NULL || (out == NULL && capacity > 0)) {
    return GLECMA_ERR_INVALID;
  }
  const BigIntCell * b = cell_of(v);
  *out_count = b->count;
  if (out == NULL && capacity == 0) {
    return GLECMA_OK;
  }
  if (capacity < b->count) {
    return GLECMA_ERR_INVALID;
  }
  if (b->count > 0) {
    memcpy(out, b->limbs, (size_t)b->count * sizeof(GLECMA_BigIntLimb));
  }
  return GLECMA_OK;
}

int glecma_bigint_value_sign(GLECMA_Value v) {
  const BigIntCell * b = cell_of(v);
  return b->count == 0 ? 0 : (b->negative ? -1 : 1);
}

uint64_t glecma_bigint_value_bit_length(GLECMA_Value v) {
  const BigIntCell * b = cell_of(v);
  if (b->count == 0) {
    return 0;
  }
  return (uint64_t)(b->count - 1) * GLECMA_BIGINT_LIMB_BITS + limb_bits(b->limbs[b->count - 1]);
}

uint64_t glecma_bigint_value_to_uint64(GLECMA_Value v, bool * out_lossless) {
  const BigIntCell * b = cell_of(v);
  uint64_t low = low64(b);
  uint64_t result = b->negative ? (uint64_t)0 - low : low;
  if (out_lossless != NULL) {
    *out_lossless = !b->negative && b->count <= 2;
  }
  return result;
}

int64_t glecma_bigint_value_to_int64(GLECMA_Value v, bool * out_lossless) {
  const BigIntCell * b = cell_of(v);
  uint64_t low = low64(b);
  uint64_t bits = b->negative ? (uint64_t)0 - low : low;
  // Two's complement of the low 64 bits, without a signed overflow.
  int64_t result = bits <= (uint64_t)INT64_MAX ? (int64_t)bits : -(int64_t)(~bits) - 1;
  if (out_lossless != NULL) {
    *out_lossless = b->count == 0 ||
        (b->count <= 2 && (b->negative ? low <= UINT64_C(0x8000000000000000) : low <= (uint64_t)INT64_MAX));
  }
  return result;
}

bool glecma_bigint_value_equal(GLECMA_Value x, GLECMA_Value y) {
  const BigIntCell * a = cell_of(x);
  const BigIntCell * b = cell_of(y);
  if (a->count != b->count || a->negative != b->negative) {
    return false;
  }
  return a->count == 0 || memcmp(a->limbs, b->limbs, (size_t)a->count * sizeof(GLECMA_BigIntLimb)) == 0;
}

// The order of two magnitudes.
static int magnitude_compare(const BigIntCell * a, const BigIntCell * b) {
  if (a->count != b->count) {
    return a->count < b->count ? -1 : 1;
  }
  for (uint32_t i = a->count; i > 0; i--) {
    if (a->limbs[i - 1] != b->limbs[i - 1]) {
      return a->limbs[i - 1] < b->limbs[i - 1] ? -1 : 1;
    }
  }
  return 0;
}

int glecma_bigint_value_compare(GLECMA_Value x, GLECMA_Value y) {
  const BigIntCell * a = cell_of(x);
  const BigIntCell * b = cell_of(y);
  int sa = glecma_bigint_value_sign(x);
  int sb = glecma_bigint_value_sign(y);
  if (sa != sb) {
    return sa < sb ? -1 : 1;
  }
  int m = magnitude_compare(a, b);
  return sa < 0 ? -m : m;
}

uint32_t glecma_bigint_value_hash(const GLECMA_Agent * agent, GLECMA_Value v) {
  const BigIntCell * b = cell_of(v);
  uint64_t seed = agent->hash_seed;
  // The sign and the count first, then every limb: a function of the value
  // alone, because the cell is canonical.
  uint64_t h = glecma_hash_finish(seed ^ ((uint64_t)b->count << 1 | b->negative));
  for (uint32_t i = 0; i < b->count; i++) {
    h = glecma_hash_step(h, seed, b->limbs[i]);
  }
  return (uint32_t)(glecma_hash_finish(h) >> 32);
}

// The answer of an operation whose caller said, of a report of work, that the run is unwinding.
static GLECMA_Result unwinding(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
  return GLECMA_ERR_LIMIT;
}

GLECMA_Result glecma_bigint_hash_polled(GLECMA_Agent * agent, GLECMA_Handle h, uint32_t * out_hash, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, h, &v);
  const uint32_t count = cell_of(v)->count;
  if (count <= POLLED_LIMBS) {
    const uint32_t hash = glecma_bigint_value_hash(agent, v);
    if (!glecma_work_report(poll, (uint64_t)count * UNITS_PER_LIMB)) {
      return unwinding(failure);
    }
    *out_hash = hash;
    return GLECMA_OK;
  }
  // As glecma_bigint_value_hash, in parts. The cell is found again after each report, which may move it.
  const uint64_t seed = agent->hash_seed;
  uint64_t x = glecma_hash_finish(seed ^ ((uint64_t)count << 1 | cell_of(v)->negative));
  for (uint32_t i = 0; i < count;) {
    const BigIntCell * b = cell_of(v);
    const uint32_t part = count - i < POLLED_LIMBS ? count - i : POLLED_LIMBS;
    for (uint32_t end = i + part; i < end; i++) {
      x = glecma_hash_step(x, seed, b->limbs[i]);
    }
    if (!glecma_work_report(poll, (uint64_t)part * UNITS_PER_LIMB)) {
      return unwinding(failure);
    }
    (void)glecma_handle_get(agent, h, &v);
  }
  *out_hash = (uint32_t)(glecma_hash_finish(x) >> 32);
  return GLECMA_OK;
}

GLECMA_Result glecma_bigint_equal_polled(GLECMA_Agent * agent, GLECMA_Handle x, GLECMA_Handle y, bool * out_equal,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_Value v = GLECMA_UNDEFINED, w = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, x, &v);
  (void)glecma_handle_get(agent, y, &w);
  const uint32_t count = cell_of(v)->count;
  if (v == w || count != cell_of(w)->count || cell_of(v)->negative != cell_of(w)->negative) {
    *out_equal = v == w; // no limb is read
    return GLECMA_OK;
  }
  for (uint32_t i = 0; i < count;) {
    const uint32_t part = count - i < POLLED_LIMBS ? count - i : POLLED_LIMBS;
    if (memcmp(cell_of(v)->limbs + i, cell_of(w)->limbs + i, (size_t)part * sizeof(GLECMA_BigIntLimb)) != 0) {
      *out_equal = false;
      return glecma_work_report(poll, (uint64_t)part * UNITS_PER_LIMB) ? GLECMA_OK : unwinding(failure);
    }
    i += part;
    if (!glecma_work_report(poll, (uint64_t)part * UNITS_PER_LIMB)) {
      return unwinding(failure);
    }
    (void)glecma_handle_get(agent, x, &v);
    (void)glecma_handle_get(agent, y, &w);
  }
  *out_equal = true;
  return GLECMA_OK;
}
