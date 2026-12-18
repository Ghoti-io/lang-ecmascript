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
 * A growable array for the compiler's own working storage, from the caller's
 * allocator. A failed growth leaves the array as it was and returns false.
 */

#ifndef GHOTI_IO_GLECMA_SRC_COMPILE_VEC_H
#define GHOTI_IO_GLECMA_SRC_COMPILE_VEC_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/cutil/allocator.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Makes room for `count + extra` elements of `size` bytes in the array whose pointer is stored at `slot`, whose capacity is `*capacity`.
 * @return false when the allocation failed or the size overflowed; the array is then untouched.
 */
static inline bool glecma_vec_reserve(const GCU_Allocator * allocator, void * slot, uint32_t * capacity,
    uint32_t count, uint32_t extra, size_t size) {
  uint64_t need = (uint64_t)count + extra;
  if (need <= *capacity) {
    return true;
  }
  uint64_t grown = *capacity == 0 ? 8u : (uint64_t)*capacity * 2u;
  while (grown < need) {
    grown *= 2u;
  }
  if (grown > UINT32_MAX || grown * size > (uint64_t)SIZE_MAX / 2u) {
    return false;
  }
  void * current;
  memcpy(&current, slot, sizeof(current));
  void * bigger = gcu_allocator_realloc(allocator, current, (size_t)grown * size);
  if (bigger == NULL) {
    return false;
  }
  memcpy(slot, &bigger, sizeof(bigger));
  *capacity = (uint32_t)grown;
  return true;
}

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_COMPILE_VEC_H */
