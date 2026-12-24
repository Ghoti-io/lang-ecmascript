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
 *
 * SameValue, SameValueZero, IsStrictlyEqual and the value hash.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "core/core_internal.h"
#include "key/key.h"
#include "string/str.h"
#include "value/equal.h"
#include "value/hash.h"

#include <ghoti.io/runtime-heap/id.h>

// SameValueNonNumber (clause 7.2.11), for two values of one type that is not
// Number: a BigInt by value, a String by its code units, anything else (a
// Symbol, an Object, undefined, null, a Boolean) by its word.
static bool same_non_number(GLECMA_Value x, GLECMA_Value y) {
  if (x == y) {
    return true;
  }
  if (glecma_value_is_string(x) && glecma_value_is_string(y)) {
    return glecma_string_value_equal(x, y);
  }
  if (glecma_value_is_bigint(x) && glecma_value_is_bigint(y)) {
    return glecma_bigint_value_equal(x, y);
  }
  return false;
}

bool glecma_same_value(GLECMA_Value x, GLECMA_Value y) {
  if (glecma_value_is_number(x) || glecma_value_is_number(y)) {
    return glecma_value_is_number(x) && glecma_value_is_number(y) && glecma_number_same_value(x, y);
  }
  return same_non_number(x, y);
}

bool glecma_same_value_zero(GLECMA_Value x, GLECMA_Value y) {
  if (glecma_value_is_number(x) || glecma_value_is_number(y)) {
    return glecma_value_is_number(x) && glecma_value_is_number(y) && glecma_number_same_value_zero(x, y);
  }
  return same_non_number(x, y);
}

bool glecma_is_strictly_equal(GLECMA_Value x, GLECMA_Value y) {
  if (glecma_value_is_number(x) || glecma_value_is_number(y)) {
    return glecma_value_is_number(x) && glecma_value_is_number(y) && glecma_number_equal(x, y);
  }
  return same_non_number(x, y);
}

// A salt per kind, so that a value of one kind and a word of another that
// happen to share their bits need not share a hash.
#define SALT_NUMBER UINT64_C(0x6E756D6265720000)
#define SALT_OBJECT UINT64_C(0x6F626A6563740000)

GLECMA_Result glecma_value_hash(GLECMA_Agent * agent, GLECMA_Value v, uint32_t * out_hash, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_hash == NULL || glecma_value_is_sentinel(v)) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A NULL agent or output, or a sentinel, which is no value", NULL,
        NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  uint64_t seed = agent->hash_seed;
  uint32_t hash;
  if (glecma_value_is_number(v)) {
    // Both forms, and both zeros, as the double SameValueZero compares; every
    // NaN is already the one canonical NaN.
    double d = glecma_number_value(v);
    hash = glecma_hash_word(seed, (d == 0.0 ? 0u : glecma_double_bits(d)) ^ SALT_NUMBER);
  } else if (glecma_value_is_string(v)) {
    hash = glecma_string_value_hash(agent, v);
  } else if (glecma_value_is_bigint(v)) {
    hash = glecma_bigint_value_hash(agent, v);
  } else if (glecma_value_is_symbol(v)) {
    hash = glecma_symbol_value_hash(agent, v);
  } else if (glecma_value_is_object(v)) {
    uint64_t identity = 0;
    GRHEAP_Result r = grheap_identity_hash(agent->heap, glecma_value_cell(v), &identity);
    if (r != GRHEAP_OK) {
      return glecma_agent_heap_result(agent, r, failure);
    }
    hash = glecma_hash_word(seed, identity ^ SALT_OBJECT);
  } else {
    // undefined, null, true, false: their words.
    hash = glecma_hash_word(seed, v);
  }
  *out_hash = hash;
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

GLECMA_Result glecma_value_hash_polled(GLECMA_Agent * agent, GLECMA_Handle v, uint32_t * out_hash, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure) {
  GLECMA_Value word = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, v, &word);
  if (glecma_value_is_bigint(word)) {
    return glecma_bigint_hash_polled(agent, v, out_hash, poll, failure);
  }
  if (glecma_value_is_string(word)) {
    const GLECMA_Result r = glecma_string_hash_polled(agent, v, poll, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    (void)glecma_handle_get(agent, v, &word); // the string holds its hash now, and is where the last report left it
  }
  return glecma_value_hash(agent, word, out_hash, failure);
}

GLECMA_Result glecma_same_value_zero_polled(GLECMA_Agent * agent, GLECMA_Handle x, GLECMA_Handle y, bool * out_same,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_Value a = GLECMA_UNDEFINED, b = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, x, &a);
  (void)glecma_handle_get(agent, y, &b);
  if (a != b && glecma_value_is_string(a) && glecma_value_is_string(b)) {
    return glecma_string_equal_polled(agent, x, y, out_same, poll, failure);
  }
  if (a != b && glecma_value_is_bigint(a) && glecma_value_is_bigint(b)) {
    return glecma_bigint_equal_polled(agent, x, y, out_same, poll, failure);
  }
  *out_same = glecma_same_value_zero(a, b);
  return GLECMA_OK;
}
