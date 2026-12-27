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
 * The kernels that go over all the elements of a typed array (clause 23.2.3): fill, reverse, search and the sort with no
 * comparator. A unit gives each a range measured after the last step that may run script. A poll may run a host's code,
 * which may change the buffer, so each stretch looks at the view again and passes over what is no longer there.
 */

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "buffer/convert.h"
#include "buffer/element.h"
#include "interp/kernel.h"
#include "object/view_object.h"
#include "value/value.h"

#include <ghoti.io/cutil/allocator.h>

#include <math.h>
#include <string.h>

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (i < call->argc) {
    (void)glecma_handle_get(call->agent, call->args[i], &v);
  }
  return v;
}

/* An index or a length the unit computed: an integer from 0 to 2^53 - 1. */
static bool whole(GLECMA_Value v, uint64_t * out) {
  if (!glecma_value_is_number(v)) {
    return false;
  }
  const double d = glecma_number_value(v);
  if (!(d >= 0.0 && d <= 9007199254740991.0) || d != (double)(uint64_t)d) {
    return false;
  }
  *out = (uint64_t)d;
  return true;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, GLECMA_Value v) {
  const GLECMA_Result r = glecma_handle_new(call->agent, v, &call->result, NULL);
  if (r != GLECMA_OK) {
    call->failure = r;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  return GLECMA_KSTATUS_DONE;
}

static GLECMA_Witness look(const GLECMA_KernelCall * call) {
  return glecma_witness_of_view(call->agent, operand(call, 0), GLECMA_LENGTH_UNORDERED);
}

static uint64_t load(const GLECMA_KernelCall * call, const GLECMA_Witness * w, uint64_t i) {
  return glecma_raw_load(call->agent, w, w->start + (size_t)i * w->width, w->width);
}

static void store(const GLECMA_KernelCall * call, const GLECMA_Witness * w, uint64_t i, uint64_t bits) {
  glecma_raw_store(call->agent, w, w->start + (size_t)i * w->width, w->width, bits);
}

static uint64_t stretch(uint64_t rest) {
  return rest < GLECMA_KERNEL_POLL_INTERVAL ? rest : GLECMA_KERNEL_POLL_INTERVAL;
}

/* Whether the value is of the elements' own type: a BigInt, or a Number. */
static bool of_content(GLECMA_ElementKind kind, GLECMA_Value v) {
  return glecma_kind_is_big(kind) ? glecma_value_is_bigint(v) : glecma_value_is_number(v);
}

/* typedarray_fill(view, start, end, value): the value, converted already, in the elements from `start` to `end`. */
GLECMA_KernelStatus glecma_kernel_typedarray_fill(GLECMA_KernelCall * call) {
  const GLECMA_ElementKind kind = glecma_typed_array_kind(call->agent, operand(call, 0));
  uint64_t i = 0, end = 0;
  if (kind == GLECMA_KIND_COUNT || !whole(operand(call, 1), &i) || !whole(operand(call, 2), &end) ||
      !of_content(kind, operand(call, 3))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const uint64_t bits = glecma_value_to_raw(kind, operand(call, 3));
  const GLECMA_KernelStatus handle = done(call, GLECMA_UNDEFINED);
  if (handle != GLECMA_KSTATUS_DONE) {
    return handle;
  }
  for (;;) {
    const GLECMA_Witness w = look(call);
    const uint64_t stop = end < w.length ? end : w.length;
    if (i >= stop) {
      return GLECMA_KSTATUS_DONE;
    }
    const uint64_t part = stretch(stop - i);
    glecma_raw_fill(call->agent, &w, w.start + (size_t)i * w.width, (size_t)part, w.width, bits);
    i += part;
    if (!glecma_kernel_work(call, part)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
}

/* typedarray_reverse(view): clause 23.2.3.25. */
GLECMA_KernelStatus glecma_kernel_typedarray_reverse(GLECMA_KernelCall * call) {
  if (glecma_typed_array_kind(call->agent, operand(call, 0)) == GLECMA_KIND_COUNT) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  // The handle is had before an element moves: a refusal after it would turn the array twice.
  const GLECMA_KernelStatus handle = done(call, GLECMA_UNDEFINED);
  if (handle != GLECMA_KSTATUS_DONE) {
    return handle;
  }
  const uint64_t length = look(call).length;
  for (uint64_t low = 0; low < length / 2u;) {
    const GLECMA_Witness w = look(call);
    if (w.length < length) {
      break; // the elements that would change places are gone
    }
    const uint64_t part = stretch(length / 2u - low);
    for (uint64_t k = low; k < low + part; k++) {
      const uint64_t bits = load(call, &w, k);
      store(call, &w, k, load(call, &w, length - 1u - k));
      store(call, &w, length - 1u - k, bits);
    }
    low += part;
    if (!glecma_kernel_work(call, part)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
  return GLECMA_KSTATUS_DONE;
}

/* ---- Search (clauses 23.2.3.16, 23.2.3.17 and 23.2.3.20) ---------------------------------------------------------- */

typedef enum { SEARCH_INCLUDES, SEARCH_FIRST, SEARCH_LAST } SearchMode;

/* What the elements are compared with: `(bits & mask) == want`, or a NaN of the type. */
typedef struct {
  uint64_t mask, want;
  bool nan;
} Needle;

/* The sign bit of a floating type, or 0. */
static uint64_t sign_of(GLECMA_ElementKind kind) {
  return kind == GLECMA_KIND_FLOAT16 ? UINT64_C(1) << 15 : kind == GLECMA_KIND_FLOAT32 ? UINT64_C(1) << 31
      : kind == GLECMA_KIND_FLOAT64  ? UINT64_C(1) << 63 : 0u;
}

/* The bits of infinity: more, without the sign, is a NaN. */
static uint64_t infinity_of(GLECMA_ElementKind kind) {
  return kind == GLECMA_KIND_FLOAT16 ? UINT64_C(0x7C00) : kind == GLECMA_KIND_FLOAT32 ? UINT64_C(0x7F800000)
                                                                                      : UINT64_C(0x7FF0000000000000);
}

/* False for a value that no element of the type is: the value is never converted, so 1.5 is in no Int8Array. */
static bool needle_of(GLECMA_ElementKind kind, GLECMA_Value v, SearchMode mode, Needle * out) {
  *out = (Needle){UINT64_MAX, 0, false};
  if (!of_content(kind, v)) {
    return false;
  }
  out->want = glecma_value_to_raw(kind, v);
  if (glecma_kind_is_big(kind)) {
    bool lossless = false;
    (void)(kind == GLECMA_KIND_BIGINT64 ? (uint64_t)glecma_bigint_value_to_int64(v, &lossless)
                                        : glecma_bigint_value_to_uint64(v, &lossless));
    return lossless;
  }
  const double d = glecma_number_value(v);
  if (__builtin_isnan(d)) {
    out->nan = true;
    return mode == SEARCH_INCLUDES && sign_of(kind) != 0;
  }
  if (d == 0.0) { // either zero is both
    out->want = 0;
    out->mask = ~sign_of(kind);
    return true;
  }
  return glecma_number_value(glecma_raw_to_number(kind, out->want)) == d;
}

static bool matches(const Needle * n, GLECMA_ElementKind kind, uint64_t bits) {
  return n->nan ? (bits & ~sign_of(kind)) > infinity_of(kind) : (bits & n->mask) == n->want;
}

/* typedarray_search(view, value, from, to, mode): the index of the first element from `from` to `to` that equals the value,
 * or of the last with mode LAST; -1 for none. `mode` INCLUDES finds a NaN. */
GLECMA_KernelStatus glecma_kernel_typedarray_search(GLECMA_KernelCall * call) {
  const GLECMA_ElementKind kind = glecma_typed_array_kind(call->agent, operand(call, 0));
  uint64_t from = 0, to = 0, mode = 0;
  if (kind == GLECMA_KIND_COUNT || !whole(operand(call, 2), &from) || !whole(operand(call, 3), &to) ||
      !whole(operand(call, 4), &mode) || mode > SEARCH_LAST) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  Needle needle;
  if (!needle_of(kind, operand(call, 1), (SearchMode)mode, &needle)) {
    return done(call, glecma_number_from_int32(-1));
  }
  for (;;) {
    const GLECMA_Witness w = look(call);
    to = to < w.length ? to : w.length;
    if (from >= to) {
      return done(call, glecma_number_from_int32(-1));
    }
    const uint64_t part = stretch(to - from);
    for (uint64_t k = 0; k < part; k++) {
      const uint64_t i = mode == SEARCH_LAST ? to - 1u - k : from + k;
      if (matches(&needle, kind, load(call, &w, i))) {
        return glecma_kernel_work(call, k + 1u) ? done(call, glecma_number((double)i)) : GLECMA_KSTATUS_UNWIND;
      }
    }
    if (mode == SEARCH_LAST) {
      to -= part;
    } else {
      from += part;
    }
    if (!glecma_kernel_work(call, part)) {
      return GLECMA_KSTATUS_UNWIND;
    }
  }
}

/* ---- The sort with no comparator (clause 23.2.3.29) ---------------------------------------------------------------- */

/*
 * The elements are copied out as unsigned integers whose order is the wanted one, sorted there, and written back. A signed
 * type has its sign bit turned; a floating one has every bit of a negative turned and the sign bit of any other, which
 * puts -0 before +0, and every NaN is the greatest integer. The sort is by the bytes of the integers from the least, with
 * a second array of the same size, both had before anything is written; a few elements are sorted by insertion on the C
 * stack, and bytes are counted.
 */
#define SORT_FEW 64u

static uint64_t ordered(GLECMA_ElementKind kind, uint8_t width, uint64_t bits) {
  const uint64_t all = width == 8 ? UINT64_MAX : (UINT64_C(1) << (width * 8u)) - 1u;
  const uint64_t sign = sign_of(kind);
  switch (kind) {
    case GLECMA_KIND_INT8:
    case GLECMA_KIND_INT16:
    case GLECMA_KIND_INT32:
    case GLECMA_KIND_BIGINT64: return bits ^ (UINT64_C(1) << (width * 8u - 1u));
    case GLECMA_KIND_FLOAT16:
    case GLECMA_KIND_FLOAT32:
    case GLECMA_KIND_FLOAT64: return (bits & ~sign) > infinity_of(kind) ? all : (bits & sign) != 0 ? ~bits & all : bits | sign;
    default: return bits;
  }
}

static uint64_t unordered(GLECMA_ElementKind kind, uint8_t width, uint64_t key) {
  const uint64_t all = width == 8 ? UINT64_MAX : (UINT64_C(1) << (width * 8u)) - 1u;
  const uint64_t sign = sign_of(kind);
  if (sign == 0) {
    return ordered(kind, width, key); // turning a sign bit undoes itself
  }
  return key == all ? glecma_value_to_raw(kind, glecma_number(NAN)) : (key & sign) != 0 ? key & ~sign : ~key & all;
}

static uint64_t key_at(const uint8_t * keys, uint8_t width, uint64_t i) {
  uint16_t k16;
  uint32_t k32;
  uint64_t k64;
  switch (width) {
    case 2: memcpy(&k16, keys + i * 2u, 2); return k16;
    case 4: memcpy(&k32, keys + i * 4u, 4); return k32;
    default: memcpy(&k64, keys + i * 8u, 8); return k64;
  }
}

static void key_put(uint8_t * keys, uint8_t width, uint64_t i, uint64_t key) {
  const uint16_t k16 = (uint16_t)key;
  const uint32_t k32 = (uint32_t)key;
  switch (width) {
    case 2: memcpy(keys + i * 2u, &k16, 2); return;
    case 4: memcpy(keys + i * 4u, &k32, 4); return;
    default: memcpy(keys + i * 8u, &key, 8); return;
  }
}

/* Writes the sorted keys back, as many as are still there. */
static bool sort_put_back(GLECMA_KernelCall * call, GLECMA_ElementKind kind, const uint8_t * keys, uint64_t length) {
  for (uint64_t i = 0; i < length;) {
    const GLECMA_Witness w = look(call);
    if (i >= w.length) {
      return true;
    }
    const uint64_t rest = length < w.length ? length - i : w.length - i, part = stretch(rest);
    for (uint64_t k = i; k < i + part; k++) {
      store(call, &w, k, unordered(kind, w.width, key_at(keys, w.width, k)));
    }
    i += part;
    if (!glecma_kernel_work(call, part)) {
      return false;
    }
  }
  return true;
}

/* A sort of bytes: how many there are of each, and then so many of each. */
static bool sort_bytes(GLECMA_KernelCall * call, GLECMA_ElementKind kind, uint64_t length) {
  uint64_t counts[256] = {0};
  for (uint64_t i = 0; i < length;) {
    const GLECMA_Witness w = look(call);
    if (w.length < length) {
      length = w.length; // counted already or not, the elements that are left are at most so many
    }
    if (i >= length) {
      break;
    }
    const uint64_t part = stretch(length - i);
    for (uint64_t k = i; k < i + part; k++) {
      counts[ordered(kind, 1, load(call, &w, k))]++;
    }
    i += part;
    if (!glecma_kernel_work(call, part)) {
      return false;
    }
  }
  uint64_t i = 0;
  for (uint32_t key = 0; key < 256u;) {
    const GLECMA_Witness w = look(call);
    if (i >= w.length) {
      return true;
    }
    uint64_t room = GLECMA_KERNEL_POLL_INTERVAL, wrote = 0;
    for (; key < 256u && room != 0;) {
      uint64_t part = counts[key] < room ? counts[key] : room;
      part = part < w.length - i ? part : w.length - i;
      glecma_raw_fill(call->agent, &w, w.start + (size_t)i, (size_t)part, 1, unordered(kind, 1, key));
      counts[key] -= part;
      i += part;
      room -= part;
      wrote += part;
      if (counts[key] == 0) {
        key++;
      } else if (i == w.length) {
        return glecma_kernel_work(call, wrote);
      }
    }
    if (!glecma_kernel_work(call, wrote)) {
      return false;
    }
  }
  return true;
}

/* The passes over the bytes of the keys; `*keys` is where the sorted ones are at the end. */
static bool sort_passes(GLECMA_KernelCall * call, uint8_t ** keys, uint8_t * spare, uint64_t * counts, uint8_t width,
    uint64_t length) {
  memset(counts, 0, (size_t)width * 256u * sizeof(*counts));
  for (uint64_t i = 0; i < length;) {
    const uint64_t part = stretch(length - i);
    for (uint64_t k = i; k < i + part; k++) {
      const uint64_t key = key_at(*keys, width, k);
      for (uint32_t b = 0; b < width; b++) {
        counts[b * 256u + ((key >> (b * 8u)) & 255u)]++;
      }
    }
    i += part;
    if (!glecma_kernel_work(call, part)) {
      return false;
    }
  }
  for (uint32_t b = 0; b < width; b++) {
    uint64_t * places = counts + b * 256u;
    if (places[(key_at(*keys, width, 0) >> (b * 8u)) & 255u] == length) {
      continue; // every key has the same byte here
    }
    uint64_t at = 0;
    for (uint32_t v = 0; v < 256u; v++) {
      const uint64_t n = places[v];
      places[v] = at;
      at += n;
    }
    for (uint64_t i = 0; i < length;) {
      const uint64_t part = stretch(length - i);
      for (uint64_t k = i; k < i + part; k++) {
        const uint64_t key = key_at(*keys, width, k);
        key_put(spare, width, places[(key >> (b * 8u)) & 255u]++, key);
      }
      i += part;
      if (!glecma_kernel_work(call, part)) {
        return false;
      }
    }
    uint8_t * other = *keys;
    *keys = spare;
    spare = other;
  }
  return true;
}

/* typedarray_sort(view): ascending, -0 before +0, a NaN after everything. */
GLECMA_KernelStatus glecma_kernel_typedarray_sort(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_ElementKind kind = glecma_typed_array_kind(agent, operand(call, 0));
  if (kind == GLECMA_KIND_COUNT) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_KernelStatus handle = done(call, GLECMA_UNDEFINED);
  GLECMA_Witness w = look(call);
  const uint64_t length = w.length;
  const uint8_t width = w.width;
  if (handle != GLECMA_KSTATUS_DONE || length < 2u) {
    return handle;
  }
  if (width == 1) {
    return sort_bytes(call, kind, length) ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_UNWIND;
  }
  if (length <= SORT_FEW) {
    uint64_t few[SORT_FEW];
    for (uint64_t i = 0; i < length; i++) {
      const uint64_t key = ordered(kind, width, load(call, &w, i));
      uint64_t at = i;
      for (; at > 0 && few[at - 1u] > key; at--) {
        few[at] = few[at - 1u];
      }
      few[at] = key;
    }
    for (uint64_t i = 0; i < length; i++) {
      store(call, &w, i, unordered(kind, width, few[i]));
    }
    return glecma_kernel_work(call, length) ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_UNWIND;
  }
  // The elements are in memory, so twice their bytes and the counts are far from the end of a size_t of 64 bits; of 32, not.
  const size_t counts_size = (size_t)width * 256u * sizeof(uint64_t);
  uint64_t * counts = length > (SIZE_MAX - counts_size) / 2u / width
      ? NULL
      : gcu_allocator_malloc(agent->allocator, counts_size + 2u * (size_t)length * width);
  if (counts == NULL) {
    call->failure = GLECMA_ERR_OOM;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  uint8_t * keys = (uint8_t *)counts + counts_size;
  uint8_t * spare = keys + (size_t)length * width;
  uint64_t had = 0;
  bool going = true;
  while (going && had < length) {
    w = look(call);
    if (had >= w.length) {
      break; // the rest is gone: what was read is sorted
    }
    const uint64_t rest = length < w.length ? length - had : w.length - had, part = stretch(rest);
    for (uint64_t k = had; k < had + part; k++) {
      key_put(keys, width, k, ordered(kind, width, load(call, &w, k)));
    }
    had += part;
    going = glecma_kernel_work(call, part);
  }
  going = going && (had == 0 || sort_passes(call, &keys, spare, counts, width, had)) && sort_put_back(call, kind, keys, had);
  gcu_allocator_free(agent->allocator, counts);
  return going ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_UNWIND;
}
