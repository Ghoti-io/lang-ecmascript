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
 * An element's bits to a value and back (RawBytesToNumeric and NumericToRawBytes, clauses 25.1.3.13 and 25.1.3.15). It
 * reads and writes no memory: the bits are an integer of the element's width in the host's order. Never installed.
 *
 * **A NaN read from a buffer is made the canonical one before it is a value.** The value word boxes its tags in NaNs, so
 * a payload a program chose would otherwise be a pointer it chose. ::glecma_number does that, and every float goes
 * through it. A copy between two views of one kind moves bytes and keeps the payload, as the edition asks.
 */

#ifndef GHOTI_IO_GLECMA_SRC_BUFFER_CONVERT_H
#define GHOTI_IO_GLECMA_SRC_BUFFER_CONVERT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "bigint/bigint.h"
#include "value/value.h"

#include <ghoti.io/math/binary16.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The element types, in the order of kinds.def. */
typedef enum {
#define GLECMA_ELEMENT_KIND(id, name, constructor, bytes, big) GLECMA_KIND_##id,
#include "buffer/kinds.def"
#undef GLECMA_ELEMENT_KIND
  GLECMA_KIND_COUNT
} GLECMA_ElementKind;

/** @brief Bytes in an element of `kind`. */
static inline uint8_t glecma_kind_width(GLECMA_ElementKind kind) {
  static const uint8_t widths[GLECMA_KIND_COUNT] = {
#define GLECMA_ELEMENT_KIND(id, name, constructor, bytes, big) bytes,
#include "buffer/kinds.def"
#undef GLECMA_ELEMENT_KIND
  };
  return widths[kind];
}

/** @brief Whether the elements of `kind` are BigInts: its content type. */
static inline bool glecma_kind_is_big(GLECMA_ElementKind kind) {
  return kind == GLECMA_KIND_BIGINT64 || kind == GLECMA_KIND_BIGUINT64;
}

/** @brief The Number the bits of an element are. Not for a BigInt kind. */
static inline GLECMA_Value glecma_raw_to_number(GLECMA_ElementKind kind, uint64_t bits) {
  switch (kind) {
    case GLECMA_KIND_INT8: return glecma_number_from_int32((int8_t)(uint8_t)bits);
    case GLECMA_KIND_UINT8:
    case GLECMA_KIND_UINT8_CLAMPED: return glecma_number_from_int32((uint8_t)bits);
    case GLECMA_KIND_INT16: return glecma_number_from_int32((int16_t)(uint16_t)bits);
    case GLECMA_KIND_UINT16: return glecma_number_from_int32((uint16_t)bits);
    case GLECMA_KIND_INT32: return glecma_number_from_int32((int32_t)(uint32_t)bits);
    case GLECMA_KIND_UINT32: return glecma_number((double)(uint32_t)bits);
    case GLECMA_KIND_FLOAT16: return glecma_number(gmath_binary16_to_double((uint16_t)bits));
    case GLECMA_KIND_FLOAT32: {
      const uint32_t word = (uint32_t)bits;
      float f;
      memcpy(&f, &word, sizeof(f));
      return glecma_number((double)f);
    }
    default: {
      double d;
      memcpy(&d, &bits, sizeof(d));
      return glecma_number(d);
    }
  }
}

/** @brief The value the bits of an element are, in a new handle: a BigInt for a BigInt kind, which is an allocation. */
static inline GLECMA_Result glecma_raw_to_value(GLECMA_Agent * agent, GLECMA_ElementKind kind, uint64_t bits,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  switch (kind) {
    case GLECMA_KIND_BIGINT64: return glecma_bigint_from_int64(agent, (int64_t)bits, out, failure);
    case GLECMA_KIND_BIGUINT64: return glecma_bigint_from_uint64(agent, bits, out, failure);
    default: return glecma_handle_new(agent, glecma_raw_to_number(kind, bits), out, failure);
  }
}

/** @brief ToUint8Clamp (clause 7.1.11): a tie goes to the even neighbor, whatever the rounding mode. */
static inline uint8_t glecma_clamp_to_uint8(double d) {
  if (!(d > 0.0)) {
    return 0; // and a NaN
  }
  if (d >= 255.0) {
    return 255;
  }
  const uint8_t below = (uint8_t)d;
  const double rest = d - (double)below;
  return (uint8_t)(below + (rest > 0.5 || (rest == 0.5 && (below & 1u) != 0u) ? 1u : 0u));
}

/** @brief ToUint32 (clause 7.1.7) of a double, whose low bits are every narrower integer conversion too. */
static inline uint32_t glecma_double_to_uint32(double d) {
  if (d > -9007199254740992.0 && d < 9007199254740992.0) {
    return (uint32_t)(uint64_t)(int64_t)d;
  }
  if (!__builtin_isfinite(d)) {
    return 0;
  }
  return (uint32_t)(uint64_t)(int64_t)fmod(d, 4294967296.0);
}

/** @brief The bits of a value as an element of `kind`: a Number, or a BigInt for a BigInt kind. The value was converted
 *  before (ToNumber or ToBigInt runs script); of any other value the bits are 0. */
static inline uint64_t glecma_value_to_raw(GLECMA_ElementKind kind, GLECMA_Value value) {
  if (glecma_kind_is_big(kind)) {
    bool lossless;
    return glecma_value_is_bigint(value) ? glecma_bigint_value_to_uint64(value, &lossless) : 0u;
  }
  if (!glecma_value_is_number(value)) {
    return 0;
  }
  const double d = glecma_number_value(value);
  switch (kind) {
    case GLECMA_KIND_UINT8_CLAMPED: return glecma_clamp_to_uint8(d);
    case GLECMA_KIND_INT8:
    case GLECMA_KIND_UINT8: return (uint8_t)glecma_double_to_uint32(d);
    case GLECMA_KIND_INT16:
    case GLECMA_KIND_UINT16: return (uint16_t)glecma_double_to_uint32(d);
    case GLECMA_KIND_INT32:
    case GLECMA_KIND_UINT32: return glecma_double_to_uint32(d);
    case GLECMA_KIND_FLOAT16: return gmath_binary16_from_double(d);
    case GLECMA_KIND_FLOAT32: {
      const float f = (float)d;
      uint32_t word;
      memcpy(&word, &f, sizeof(word));
      return word;
    }
    default: {
      uint64_t bits;
      memcpy(&bits, &d, sizeof(bits));
      return bits;
    }
  }
}

/** @brief Whether the host keeps the least byte of an integer first, which is the order of a typed array's elements. */
static inline bool glecma_host_is_little(void) {
  const uint16_t one = 1;
  uint8_t first;
  memcpy(&first, &one, 1);
  return first == 1;
}

/** @brief The bits of an element of `width` bytes with the bytes in the other order. */
static inline uint64_t glecma_raw_swapped(uint64_t bits, uint8_t width) {
  uint64_t out = 0;
  for (uint8_t i = 0; i < width; i++) {
    out = out << 8 | (bits >> (8u * i) & 0xFFu);
  }
  return out;
}

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_BUFFER_CONVERT_H */
