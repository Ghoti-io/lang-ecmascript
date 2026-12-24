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
 * The element layer of buffers: the one place that turns a position into an address inside a data block. Never installed.
 *
 * Nothing else of the engine names a block's base or a region's storage (tools/check-buffers.sh), because four things are
 * right only when every access comes this way: the position is masked after its check, a shared block is read and written
 * by the relaxed operations of runtime-core, an unaligned access is defined, and a detached buffer has no address at all.
 *
 * **A witness is one read of a view.** Its base and length are read together, once, and used at once: it dies at an
 * allocation, a poll, a host's callback and a return to script, any of which may detach, shrink or move the buffer. A
 * kernel takes a fresh one after each.
 *
 * **The mask is over the buffer, in bytes.** The caller has compared the index with the view's length. What is masked is
 * the final byte position, against the number of positions at which the element's width fits in the whole buffer, so one
 * rule serves typed arrays, DataView and Atomics at any offset. A mispredicted index past the view and inside the buffer
 * reads bytes script can read through the view's `buffer` anyway. With no such position the address is a pad of the
 * agent's own.
 */

#ifndef GHOTI_IO_GLECMA_SRC_BUFFER_ELEMENT_H
#define GHOTI_IO_GLECMA_SRC_BUFFER_ELEMENT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "buffer/block.h"

#include <ghoti.io/runtime-core/b/masking.h>
#include <ghoti.io/runtime-core/b/shared.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One read of a view of a buffer, or of a buffer itself. */
typedef struct {
  uint8_t * base;       ///< This layer's own: nothing else reads it.
  size_t buffer_length; ///< The buffer's length in bytes, read once; every other member follows from it.
  size_t start;         ///< The view's first byte.
  size_t length;        ///< The view's length in elements (a DataView's and a buffer's in bytes); 0 when out of bounds.
  uint8_t width;        ///< Bytes in an element; 1 for a DataView and a buffer.
  bool shared;
  bool out_of_bounds;   ///< Clause 10.4.5.14, or 25.3.1.3 for a DataView. A detached buffer is.
} GLECMA_Witness;

/** @brief How an overlapping copy goes. */
typedef enum {
  GLECMA_COPY_MOVE = 0, ///< As if through a copy of the source.
  GLECMA_COPY_FORWARD   ///< Ascending, each read seeing the writes before it: a forward overlap repeats.
} GLECMA_CopyMode;

/** @brief The whole of a block, as bytes; of a detached buffer (NULL), nothing, out of bounds. */
static inline GLECMA_Witness glecma_witness_of_block(const GLECMA_DataBlock * block, GLECMA_LengthOrder order) {
  GLECMA_Witness w = {NULL, 0, 0, 0, 1, false, true};
  if (block != NULL) {
    w.base = block->base;
    w.buffer_length = glecma_block_length(block, order);
    w.length = w.buffer_length;
    w.shared = block->kind == GLECMA_BLOCK_SHARED;
    w.out_of_bounds = false;
  }
  return w;
}

/** @brief Whether two witnesses are of the same bytes, whatever part of them each views. */
static inline bool glecma_witness_same(const GLECMA_Witness * a, const GLECMA_Witness * b) {
  return a->base == b->base;
}

/** @brief The address of `width` bytes at `position` of the buffer, a position the caller has checked. */
static inline uint8_t * glecma_buffer_at(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position,
    size_t width) {
  const size_t starts = w->buffer_length >= width ? w->buffer_length - width + 1u : 0u;
  if (starts == 0) {
    return (uint8_t *)&agent->buffer_pad;
  }
  return w->base + grcore_index_masked(position, starts, agent->index_masking);
}

/** @brief The `width` bytes (1, 2, 4 or 8) at a checked position, as an integer in the host's byte order. */
static inline uint64_t glecma_raw_load(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position,
    size_t width) {
  const uint8_t * at = glecma_buffer_at(agent, w, position, width);
  uint8_t bytes[8];
  if (w->shared) {
    if ((uintptr_t)at % width == 0) {
      switch (width) {
        case 1: return grcore_shared_load_u8(at);
        case 2: return grcore_shared_load_u16((const uint16_t *)(const void *)at);
        case 4: return grcore_shared_load_u32((const uint32_t *)(const void *)at);
        default: return grcore_shared_load_u64((const uint64_t *)(const void *)at);
      }
    }
    // Only a DataView asks for this, and its accesses may tear (clause 25.3.1.5).
    for (size_t i = 0; i < width; i++) {
      bytes[i] = grcore_shared_load_u8(at + i);
    }
    at = bytes;
  }
  switch (width) {
    case 1: return *at;
    case 2: {
      uint16_t v;
      memcpy(&v, at, 2);
      return v;
    }
    case 4: {
      uint32_t v;
      memcpy(&v, at, 4);
      return v;
    }
    default: {
      uint64_t v;
      memcpy(&v, at, 8);
      return v;
    }
  }
}

/** @brief Writes the low `width` bytes of `bits` at a checked position, in the host's byte order. */
static inline void glecma_raw_store(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position, size_t width,
    uint64_t bits) {
  uint8_t * at = glecma_buffer_at(agent, w, position, width);
  const uint8_t v8 = (uint8_t)bits;
  const uint16_t v16 = (uint16_t)bits;
  const uint32_t v32 = (uint32_t)bits;
  const void * from = width == 1 ? (const void *)&v8 : width == 2 ? (const void *)&v16
      : width == 4 ? (const void *)&v32 : (const void *)&bits;
  if (!w->shared) {
    switch (width) {
      case 1: *at = v8; return;
      case 2: memcpy(at, &v16, 2); return;
      case 4: memcpy(at, &v32, 4); return;
      default: memcpy(at, &bits, 8); return;
    }
  }
  if ((uintptr_t)at % width != 0) {
    for (size_t i = 0; i < width; i++) {
      grcore_shared_store_u8(at + i, ((const uint8_t *)from)[i]);
    }
    return;
  }
  switch (width) {
    case 1: grcore_shared_store_u8(at, v8); return;
    case 2: grcore_shared_store_u16((uint16_t *)(void *)at, v16); return;
    case 4: grcore_shared_store_u32((uint32_t *)(void *)at, v32); return;
    default: grcore_shared_store_u64((uint64_t *)(void *)at, bits); return;
  }
}

/**
 * @brief Copies `bytes` bytes between checked ranges, `element` bytes at a time where either side is shared (then both
 *   positions and the count are multiples of it). A caller that polls copies in parts, and orders the parts by the mode:
 *   ascending, except a `MOVE` upward within one buffer, whose parts go from the last down.
 */
static inline void glecma_raw_copy(const GLECMA_Agent * agent, const GLECMA_Witness * to, size_t to_position,
    const GLECMA_Witness * from, size_t from_position, size_t bytes, size_t element, GLECMA_CopyMode mode) {
  if (bytes == 0) {
    return;
  }
  uint8_t * d = glecma_buffer_at(agent, to, to_position, 1);
  const uint8_t * s = glecma_buffer_at(agent, from, from_position, 1);
  const bool repeats = mode == GLECMA_COPY_FORWARD && to->base == from->base && to_position > from_position &&
      to_position - from_position < bytes;
  if (to->shared || from->shared) {
    if (!repeats) {
      (void)grcore_shared_copy(d, s, bytes / element, element);
      return;
    }
    for (size_t i = 0; i < bytes; i += element) {
      (void)grcore_shared_copy(d + i, s + i, 1, element);
    }
    return;
  }
  if (!repeats) {
    memmove(d, s, bytes);
    return;
  }
  for (size_t i = 0; i < bytes; i++) {
    d[i] = s[i];
  }
}

/** @brief Writes the low `width` bytes of `bits` to `count` elements from a checked, aligned position. */
static inline void glecma_raw_fill(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position, size_t count,
    size_t width, uint64_t bits) {
  if (count == 0) {
    return;
  }
  uint8_t * d = glecma_buffer_at(agent, w, position, width);
  if (w->shared) {
    (void)grcore_shared_fill(d, bits, count, width);
    return;
  }
  const uint16_t v16 = (uint16_t)bits;
  const uint32_t v32 = (uint32_t)bits;
  switch (width) {
    case 1: memset(d, (int)(uint8_t)bits, count); return;
    case 2:
      for (size_t i = 0; i < count; i++) {
        memcpy(d + i * 2u, &v16, 2);
      }
      return;
    case 4:
      for (size_t i = 0; i < count; i++) {
        memcpy(d + i * 4u, &v32, 4);
      }
      return;
    default:
      for (size_t i = 0; i < count; i++) {
        memcpy(d + i * 8u, &bits, 8);
      }
      return;
  }
}

/** @brief Copies `n` bytes at a checked position to memory that is no buffer's, and ::glecma_raw_write from it. */
static inline void glecma_raw_read(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position, uint8_t * out,
    size_t n) {
  if (n == 0) {
    return;
  }
  const uint8_t * s = glecma_buffer_at(agent, w, position, 1);
  if (w->shared) {
    (void)grcore_shared_copy(out, s, n, 1);
  } else {
    memcpy(out, s, n);
  }
}
static inline void glecma_raw_write(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position,
    const uint8_t * bytes, size_t n) {
  if (n == 0) {
    return;
  }
  uint8_t * d = glecma_buffer_at(agent, w, position, 1);
  if (w->shared) {
    (void)grcore_shared_copy(d, bytes, n, 1);
  } else {
    memcpy(d, bytes, n);
  }
}

/** @brief The read-modify-write operations of Atomics (clause 25.4). */
typedef enum {
  GLECMA_ATOMIC_ADD = 0,
  GLECMA_ATOMIC_SUB,
  GLECMA_ATOMIC_AND,
  GLECMA_ATOMIC_OR,
  GLECMA_ATOMIC_XOR,
  GLECMA_ATOMIC_EXCHANGE,
  GLECMA_ATOMIC_OP_COUNT
} GLECMA_AtomicOp;

/**
 * @brief The sequentially consistent operations on an element of `width` bytes (1, 2, 4 or 8) at a checked, aligned position.
 *
 * Bits are an integer in the host's byte order, as ::glecma_raw_load has them. The last two answer what the element held
 * before. An ordinary buffer has one thread, and a host's storage need not be aligned, so there they are plain accesses.
 */
#define GLECMA_ATOMIC_WIDTHS(X) X(1, 8) X(2, 16) X(4, 32) X(8, 64)

static inline uint64_t glecma_raw_atomic_load(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position,
    size_t width) {
  if (!w->shared) {
    return glecma_raw_load(agent, w, position, width);
  }
  const void * at = glecma_buffer_at(agent, w, position, width);
  switch (width) {
#define GLECMA_ATOMIC_CASE(bytes, bits) \
    case bytes: return grcore_shared_atomic_load_u##bits((const uint##bits##_t *)at);
    GLECMA_ATOMIC_WIDTHS(GLECMA_ATOMIC_CASE)
#undef GLECMA_ATOMIC_CASE
    default: return 0;
  }
}

static inline void glecma_raw_atomic_store(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position,
    size_t width, uint64_t value) {
  if (!w->shared) {
    glecma_raw_store(agent, w, position, width, value);
    return;
  }
  void * at = glecma_buffer_at(agent, w, position, width);
  switch (width) {
#define GLECMA_ATOMIC_CASE(bytes, bits) \
    case bytes: grcore_shared_atomic_store_u##bits((uint##bits##_t *)at, (uint##bits##_t)value); return;
    GLECMA_ATOMIC_WIDTHS(GLECMA_ATOMIC_CASE)
#undef GLECMA_ATOMIC_CASE
    default: return;
  }
}

static inline uint64_t glecma_raw_atomic_modify(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position,
    size_t width, GLECMA_AtomicOp op, uint64_t value) {
  if (!w->shared) {
    const uint64_t old = glecma_raw_load(agent, w, position, width);
    const uint64_t next = op == GLECMA_ATOMIC_ADD ? old + value : op == GLECMA_ATOMIC_SUB ? old - value
        : op == GLECMA_ATOMIC_AND ? (old & value) : op == GLECMA_ATOMIC_OR ? (old | value)
        : op == GLECMA_ATOMIC_XOR ? (old ^ value) : value;
    glecma_raw_store(agent, w, position, width, next);
    return old;
  }
  void * at = glecma_buffer_at(agent, w, position, width);
  switch (width) {
#define GLECMA_ATOMIC_CASE(bytes, bits) \
    case bytes: \
      switch (op) { \
        case GLECMA_ATOMIC_ADD: return grcore_shared_atomic_add_u##bits((uint##bits##_t *)at, (uint##bits##_t)value); \
        case GLECMA_ATOMIC_SUB: return grcore_shared_atomic_sub_u##bits((uint##bits##_t *)at, (uint##bits##_t)value); \
        case GLECMA_ATOMIC_AND: return grcore_shared_atomic_and_u##bits((uint##bits##_t *)at, (uint##bits##_t)value); \
        case GLECMA_ATOMIC_OR: return grcore_shared_atomic_or_u##bits((uint##bits##_t *)at, (uint##bits##_t)value); \
        case GLECMA_ATOMIC_XOR: return grcore_shared_atomic_xor_u##bits((uint##bits##_t *)at, (uint##bits##_t)value); \
        default: return grcore_shared_atomic_exchange_u##bits((uint##bits##_t *)at, (uint##bits##_t)value); \
      }
    GLECMA_ATOMIC_WIDTHS(GLECMA_ATOMIC_CASE)
#undef GLECMA_ATOMIC_CASE
    default: return 0;
  }
}

static inline uint64_t glecma_raw_atomic_compare_exchange(const GLECMA_Agent * agent, const GLECMA_Witness * w,
    size_t position, size_t width, uint64_t expected, uint64_t replacement) {
  if (!w->shared) {
    const uint64_t old = glecma_raw_load(agent, w, position, width);
    if (old == expected) {
      glecma_raw_store(agent, w, position, width, replacement);
    }
    return old;
  }
  void * at = glecma_buffer_at(agent, w, position, width);
  switch (width) {
#define GLECMA_ATOMIC_CASE(bytes, bits) \
    case bytes: return grcore_shared_atomic_compare_exchange_u##bits((uint##bits##_t *)at, (uint##bits##_t)expected, \
        (uint##bits##_t)replacement);
    GLECMA_ATOMIC_WIDTHS(GLECMA_ATOMIC_CASE)
#undef GLECMA_ATOMIC_CASE
    default: return 0;
  }
}

/** @brief What Atomics.isLockFree answers (clause 25.4.8). */
static inline bool glecma_raw_is_lock_free(size_t width) {
  return grcore_shared_is_lock_free(width);
}

/** @brief The position an access would really touch: what ::glecma_buffer_at does with a position no check let through,
 *  for the masking test. SIZE_MAX for the pad. */
GLECMA_INTERNAL_API size_t glecma_buffer_probe(const GLECMA_Agent * agent, const GLECMA_Witness * w, size_t position,
    size_t width);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_BUFFER_ELEMENT_H */
