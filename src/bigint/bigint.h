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
 * BigInt: an arbitrary-precision integer (ECMA-262 clause 6.1.6.2) held as a
 * heap cell under the BigInt tag of the value word, equal and hashed by value
 * and never by address. Never installed.
 *
 * This is the representation and its identity operations only: creation from
 * and conversion to `int64_t`/`uint64_t`, sign, bit length, equality, the
 * order of two BigInts, the hash, and the limb accessors that the integer
 * arithmetic, which is not this library's, is handed.
 *
 * The magnitude is held in the arithmetic's own form: 32-bit limbs on every
 * target, least significant first, so the limbs in the heap are an operand
 * the arithmetic reads, and a result it writes, with no conversion (the
 * suite's integer arithmetic, `GMATH_Int` in libs/math, takes caller-owned
 * limbs of this width and order).
 *
 * A BigInt is held canonically: a magnitude with no high zero limb, and a sign
 * that is never negative for zero, so equal values have equal cells and
 * there is no negative zero. Every BigInt's bit length is at most the agent's
 * `bigint_bits` option; a creation past it is refused with ::GLECMA_ERR_LIMIT
 * naming `bigint_bits`, and nothing changes.
 */

#ifndef GHOTI_IO_GLECMA_SRC_BIGINT_BIGINT_H
#define GHOTI_IO_GLECMA_SRC_BIGINT_BIGINT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "core/work.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/type.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One limb of a magnitude: 32 bits on every target, least
 *  significant limb first, as the arithmetic takes them. */
typedef uint32_t GLECMA_BigIntLimb;

/** @brief Bits in one limb. */
#define GLECMA_BIGINT_LIMB_BITS 32u

/** @brief The largest value the `bigint_bits` option accepts. */
#define GLECMA_BIGINT_BITS_MAX UINT64_C(0x100000000)

/** @brief The BigInt's heap type: a leaf (it holds no reference). */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_bigint_type(void);

/* ---- Making a BigInt ------------------------------------------------------- */

/** @brief A BigInt of an `int64_t`, and a handle to it in the top scope.
 *  ::GLECMA_ERR_LIMIT naming `bigint_bits` past the cap, `handles` or
 *  `memory`; ::GLECMA_ERR_OOM; ::GLECMA_ERR_INVALID for a NULL agent or
 *  output, or no open scope. A refusal changes nothing. */
GLECMA_INTERNAL_API GLECMA_Result glecma_bigint_from_int64(GLECMA_Agent * agent, int64_t value,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief A BigInt of a `uint64_t`. As ::glecma_bigint_from_int64. */
GLECMA_INTERNAL_API GLECMA_Result glecma_bigint_from_uint64(GLECMA_Agent * agent, uint64_t value,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/**
 * @brief A BigInt of a sign and a magnitude of `count` limbs, least
 *   significant first: the accessor the arithmetic stores its results through.
 *
 * High zero limbs are dropped and a zero magnitude is zero whatever the sign,
 * so the result is canonical. The cap applies to the magnitude's bit length,
 * which is found from its highest non-zero limb downward: a request past it is
 * refused having read no limb below the highest non-zero one.
 *
 * @return As ::glecma_bigint_from_int64; ::GLECMA_ERR_INVALID also for NULL
 *   `limbs` with `count` above zero.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_bigint_from_limbs(GLECMA_Agent * agent, bool negative,
    const GLECMA_BigIntLimb * limbs, size_t count, GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/* ---- Reading a BigInt ------------------------------------------------------ */

/** @brief The cell a word names when it is a BigInt of the agent's heap; NULL
 *  otherwise. */
GLECMA_INTERNAL_API void * glecma_bigint_cell(const GLECMA_Agent * agent, GLECMA_Value value);

/** @brief The limbs of a BigInt word's magnitude, least significant first;
 *  zero has none. Only for a word ::glecma_bigint_cell accepts. */
GLECMA_INTERNAL_API size_t glecma_bigint_value_limb_count(GLECMA_Value b);

/** @brief A BigInt's limbs where they lie, least significant first: ::glecma_bigint_value_limb_count of them. The
 *  address holds until the next allocation or poll. The value must be a BigInt. */
GLECMA_INTERNAL_API const GLECMA_BigIntLimb * glecma_bigint_value_limbs(GLECMA_Value b);

/** @name A result written where it will stay
 *
 * ::glecma_bigint_new_space makes a BigInt cell with room for `limbs` limbs, which reads as 0n until
 * ::glecma_bigint_finish says how many of them the value has, high zero limbs dropped, and its sign. The caller has
 * checked the `bigint_bits` cap. ::glecma_bigint_compact makes a cell of exactly the value's size: `source` and
 * `out_handle` may be one variable. A refusal changes nothing. */
///@{
GLECMA_INTERNAL_API GLECMA_Result glecma_bigint_new_space(GLECMA_Agent * agent, size_t limbs,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_BigIntLimb * glecma_bigint_space(GLECMA_Value b);
GLECMA_INTERNAL_API void glecma_bigint_finish(GLECMA_Value b, size_t count, bool negative);
GLECMA_INTERNAL_API GLECMA_Result glecma_bigint_compact(GLECMA_Agent * agent, GLECMA_Handle source,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);
///@}

/**
 * @brief Copies a BigInt's magnitude out: the accessor the arithmetic reads
 *   its operands through.
 * @param out Receives `min(capacity, count)` limbs; NULL with `capacity` 0 to
 *   measure.
 * @param out_count Receives the BigInt's limb count.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID when the handle does not hold a
 *   BigInt, or `capacity` is below the count (nothing is written).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_bigint_read_limbs(const GLECMA_Agent * agent, GLECMA_Handle b,
    GLECMA_BigIntLimb * out, size_t capacity, size_t * out_count);

/** @brief -1, 0 or 1 by the BigInt's sign. */
GLECMA_INTERNAL_API int glecma_bigint_value_sign(GLECMA_Value b);

/** @brief The bit length of the magnitude: 0 for zero, otherwise the index of
 *  its highest set bit plus one. */
GLECMA_INTERNAL_API uint64_t glecma_bigint_value_bit_length(GLECMA_Value b);

/** @brief The BigInt modulo 2^64 as a two's-complement `int64_t`
 *  (BigInt.asIntN(64, b)), and whether that is the BigInt itself. */
GLECMA_INTERNAL_API int64_t glecma_bigint_value_to_int64(GLECMA_Value b, bool * out_lossless);

/** @brief The BigInt modulo 2^64 as a `uint64_t` (BigInt.asUintN(64, b)), and
 *  whether that is the BigInt itself. */
GLECMA_INTERNAL_API uint64_t glecma_bigint_value_to_uint64(GLECMA_Value b, bool * out_lossless);

/** @brief BigInt::equal (clause 6.1.6.2.13): by value, never by address. */
GLECMA_INTERNAL_API bool glecma_bigint_value_equal(GLECMA_Value a, GLECMA_Value b);

/** @brief The order of two BigInts (BigInt::lessThan, clause 6.1.6.2.12):
 *  negative when `a` < `b`, zero when equal, positive when greater. */
GLECMA_INTERNAL_API int glecma_bigint_value_compare(GLECMA_Value a, GLECMA_Value b);

/** @brief The hash of a BigInt under the agent's seed, by value: equal
 *  BigInts hash equally. */
GLECMA_INTERNAL_API uint32_t glecma_bigint_value_hash(const GLECMA_Agent * agent, GLECMA_Value b);

/** @brief ::glecma_bigint_value_hash and ::glecma_bigint_value_equal of handles that hold BigInts, reporting their work,
 *  a unit for each sixteen bits read.
 *  @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT with `poll->aborted` set when the poll said to stop. */
///@{
GLECMA_INTERNAL_API GLECMA_Result glecma_bigint_hash_polled(GLECMA_Agent * agent, GLECMA_Handle b, uint32_t * out_hash,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_bigint_equal_polled(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b,
    bool * out_equal, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);
///@}

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_BIGINT_BIGINT_H */
