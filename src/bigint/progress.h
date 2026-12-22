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
 * The progress of an incremental kernel (documentation/design.md, "Kernels"): the heap object a kernel that answered
 * MORE finds its state in when the loop that drives it calls it again. It holds the resumable operation of `math`, the
 * cell being written, the cell the input is read from, and a tail of plain bytes for scratch. The operands are not in
 * it: the loop passes them again, and nothing here is an address, so a collection may move it and all it names between
 * two calls. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_BIGINT_PROGRESS_H
#define GHOTI_IO_GLECMA_SRC_BIGINT_PROGRESS_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "value/value.h"

#include <ghoti.io/math/bigint.h>
#include <ghoti.io/runtime-heap/type.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One incremental operation between two calls of its kernel. */
typedef struct GLECMA_Progress {
  GLECMA_Value out;    ///< Traced: the cell the result is written in, or undefined.
  GLECMA_Value source; ///< Traced: the cell the operation reads besides its operands, or undefined.
  uint32_t kernel;     ///< The kernel's own mark: a progress of another kernel is refused.
  uint32_t phase;      ///< Which stretch of the operation is next.
  uint32_t radix;      ///< Of a text.
  uint32_t negative;   ///< Whether the result is below zero.
  uint64_t at;         ///< The next element of the current stretch.
  uint64_t end;        ///< Where the stretch ends.
  uint64_t count;      ///< The elements of the result or of the text so far.
  uint64_t job;        ///< Bytes of the tail that are the arithmetic's state (a GMATH_IntJob, which holds no pointer).
  uint64_t scratch;    ///< Limbs of scratch after them, an even count of them.
  uint64_t bytes;      ///< Bytes of the tail after those.
} GLECMA_Progress;     // The tail, plain data and 8-aligned, follows it in the cell.

/** @brief The progress object's heap type. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_progress_type(void);

/**
 * @brief A new progress, every field zero and both cells undefined, with a tail of a job when `job`, `scratch` limbs and
 *   `bytes` bytes.
 * @return ::GLECMA_OK; a refusal for memory, nothing changed. A tail that no object of the target can hold is one.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_progress_new(GLECMA_Agent * agent, bool job, uint64_t scratch, uint64_t bytes,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The progress a word names, or NULL for any other value. Its address holds until the next allocation. */
GLECMA_INTERNAL_API GLECMA_Progress * glecma_progress_of(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief The tail of a progress. */
static inline unsigned char * glecma_progress_tail(GLECMA_Progress * p) {
  return (unsigned char *)(void *)(p + 1);
}

/** @brief The resumable operation of a progress made with one. */
static inline GMATH_IntJob * glecma_progress_job(GLECMA_Progress * p) {
  return (GMATH_IntJob *)(void *)glecma_progress_tail(p);
}

/** @brief The scratch limbs of a progress. */
static inline GMATH_Limb * glecma_progress_scratch(GLECMA_Progress * p) {
  return (GMATH_Limb *)(void *)(glecma_progress_tail(p) + (size_t)p->job);
}

/** @brief The bytes of a progress after its scratch. */
static inline char * glecma_progress_bytes(GLECMA_Progress * p) {
  return (char *)(void *)(glecma_progress_tail(p) + (size_t)p->job + (size_t)p->scratch * sizeof(GMATH_Limb));
}

/** @brief Names a cell in one of the two traced slots, through the store entry. */
GLECMA_INTERNAL_API void glecma_progress_set_out(GLECMA_Agent * agent, GLECMA_Progress * p, GLECMA_Value v);
GLECMA_INTERNAL_API void glecma_progress_set_source(GLECMA_Agent * agent, GLECMA_Progress * p, GLECMA_Value v);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_BIGINT_PROGRESS_H */
