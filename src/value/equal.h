/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Math.
 *
 * Ghoti.io Math is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Math is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 * @stability free
 *
 * The language's identities over every kind of value: SameValue,
 * SameValueZero and IsStrictlyEqual, and the value hash that agrees with
 * SameValueZero, which Map and Set are built on. Never installed.
 *
 * Objects and symbols are the same exactly when their words are; a string by
 * its code units, a BigInt by its value, a Number by the clause's rule for
 * NaN and the zeros. Nothing is keyed by an address: an object's hash comes
 * from the heap's stable ID, which can fail to be issued, so the hash returns
 * a result.
 */

#ifndef GHOTI_IO_GLECMA_SRC_VALUE_EQUAL_H
#define GHOTI_IO_GLECMA_SRC_VALUE_EQUAL_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "core/work.h"
#include "value/value.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief SameValue (clause 7.2.9): NaN is NaN, and the two zeros differ. */
GLECMA_INTERNAL_API bool glecma_same_value(GLECMA_Value x, GLECMA_Value y);

/** @brief SameValueZero (clause 7.2.10): NaN is NaN, and the two zeros are the
 *  same. */
GLECMA_INTERNAL_API bool glecma_same_value_zero(GLECMA_Value x, GLECMA_Value y);

/** @brief IsStrictlyEqual (clause 7.2.14): `===`. NaN equals nothing, and the
 *  two zeros are equal. */
GLECMA_INTERNAL_API bool glecma_is_strictly_equal(GLECMA_Value x, GLECMA_Value y);

/**
 * @brief The hash of a value under the agent's seed, agreeing with
 *   SameValueZero: values it calls the same hash equally.
 *
 * An object's hash is made from the heap's stable ID, which is issued on
 * first use and can be refused; every other kind's never fails.
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `memory` or ::GLECMA_ERR_OOM
 *   when the object's stable ID could not be issued (no hash is written, and
 *   nothing changes); ::GLECMA_ERR_INVALID for an internal sentinel, which is
 *   no value, or a NULL agent or output.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_value_hash(GLECMA_Agent * agent, GLECMA_Value v, uint32_t * out_hash,
    GLECMA_Failure * failure);

/**
 * @brief ::glecma_value_hash of the value in a handle, reporting its work: a unit for each code unit of a string, which
 *   keeps its hash, and for each sixteen bits of a BigInt. A report is a GC point.
 * @return As ::glecma_value_hash; and ::GLECMA_ERR_LIMIT with `poll->aborted` set when the poll said to stop, no hash
 *   written.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_value_hash_polled(GLECMA_Agent * agent, GLECMA_Handle v, uint32_t * out_hash,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/** @brief ::glecma_same_value_zero of the values in two handles, reporting its work as ::glecma_value_hash_polled does.
 *  @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT with `poll->aborted` set when the poll said to stop. */
GLECMA_INTERNAL_API GLECMA_Result glecma_same_value_zero_polled(GLECMA_Agent * agent, GLECMA_Handle x, GLECMA_Handle y,
    bool * out_same, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_VALUE_EQUAL_H */
