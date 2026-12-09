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
 * Property keys: canonicalization, once, when a key is made.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "key/key_internal.h"
#include "string/str.h"
#include "value/hash.h"

#include <string.h>

// An index key is the bits of a non-negative integer as a double. Those order
// as the integers do, so the range tests are one compare each, and both
// bounds are exact doubles.
_Static_assert(GLECMA_KEY_INDEX_MAX == (UINT64_C(1) << 53) - 1u, "an integer index is at most 2^53 - 1");
_Static_assert(GLECMA_KEY_ARRAY_INDEX_MAX == UINT64_C(0xFFFFFFFE), "an array index is at most 2^32 - 2");

static bool header_ok(GLECMA_Failure * failure) {
  return failure == NULL || failure->size >= GLECMA_FAILURE_HEADER_SIZE;
}

static GLECMA_Result invalid(GLECMA_Failure * failure, const char * message) {
  glecma_failure_set(failure, GLECMA_ERR_INVALID, message, NULL, NULL, 0, NULL);
  return GLECMA_ERR_INVALID;
}

bool glecma_key_canonical_index(const void * units, size_t n, bool wide, uint64_t * out_index) {
  // 2^53 - 1 has sixteen digits; anything longer is past it or not canonical.
  if (n == 0 || n > 16) {
    return false;
  }
  const uint8_t * bytes = units;
  const uint16_t * wides = units;
  uint64_t value = 0;
  for (size_t i = 0; i < n; i++) {
    uint16_t c = wide ? wides[i] : bytes[i];
    if (c < '0' || c > '9') {
      return false;
    }
    // A leading zero is canonical only as "0" itself.
    if (i == 0 && c == '0' && n > 1) {
      return false;
    }
    value = value * 10u + (uint64_t)(c - '0');
  }
  if (value > GLECMA_KEY_INDEX_MAX) {
    return false;
  }
  if (out_index != NULL) {
    *out_index = value;
  }
  return true;
}

static GLECMA_Result index_key(GLECMA_Agent * agent, uint64_t index, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (agent->depth == 0) {
    return invalid(failure, "No handle scope is open");
  }
  GLECMA_Result r = glecma_handle_new(agent, glecma_key_of_index(index), out_handle, failure);
  if (r == GLECMA_OK) {
    glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  }
  return r;
}

GLECMA_Result glecma_key_from_latin1(GLECMA_Agent * agent, const uint8_t * units, size_t n,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  uint64_t index;
  if (agent != NULL && out_handle != NULL && units != NULL && glecma_key_canonical_index(units, n, false, &index)) {
    return index_key(agent, index, out_handle, failure);
  }
  return glecma_atom_from_latin1(agent, units, n, out_handle, failure);
}

GLECMA_Result glecma_key_from_utf16(GLECMA_Agent * agent, const uint16_t * units, size_t n,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  uint64_t index;
  if (agent != NULL && out_handle != NULL && units != NULL && glecma_key_canonical_index(units, n, true, &index)) {
    return index_key(agent, index, out_handle, failure);
  }
  return glecma_atom_from_utf16(agent, units, n, out_handle, failure);
}

GLECMA_Result glecma_key_from_string(GLECMA_Agent * agent, GLECMA_Handle s, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value word;
  if (agent == NULL || out_handle == NULL || glecma_handle_get(agent, s, &word) != GLECMA_OK ||
      glecma_string_cell(agent, word) == NULL) {
    return invalid(failure, "A handle that does not hold a string, or a NULL output");
  }
  // Checked even for an atom: an atom is any interned name, "5" included.
  uint32_t n = glecma_string_value_length(word);
  if (n > 0 && n <= 16) {
    uint16_t units[16];
    for (uint32_t i = 0; i < n; i++) {
      units[i] = glecma_string_value_unit_at(word, i);
    }
    uint64_t index;
    if (glecma_key_canonical_index(units, n, true, &index)) {
      return index_key(agent, index, out_handle, failure);
    }
  }
  return glecma_atom_from_string(agent, s, out_handle, failure);
}

// The decimal digits of a value, written backward from the end of `buffer`;
// returns where they start.
static uint8_t * digits(uint64_t value, uint8_t * end) {
  uint8_t * p = end;
  do {
    *--p = (uint8_t)('0' + value % 10u);
    value /= 10u;
  } while (value != 0);
  return p;
}

GLECMA_Result glecma_key_from_uint64(GLECMA_Agent * agent, uint64_t value, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL) {
    return invalid(failure, "A NULL agent or output");
  }
  if (value <= GLECMA_KEY_INDEX_MAX) {
    return index_key(agent, value, out_handle, failure);
  }
  uint8_t buffer[24];
  uint8_t * start = digits(value, buffer + sizeof(buffer));
  return glecma_atom_from_latin1(agent, start, (size_t)(buffer + sizeof(buffer) - start), out_handle, failure);
}

GLECMA_Result glecma_key_from_int64(GLECMA_Agent * agent, int64_t value, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (value >= 0) {
    return glecma_key_from_uint64(agent, (uint64_t)value, out_handle, failure);
  }
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_handle == NULL) {
    return invalid(failure, "A NULL agent or output");
  }
  uint8_t buffer[24];
  // The magnitude of INT64_MIN is 2^63, which a uint64_t holds.
  uint8_t * start = digits((uint64_t)0 - (uint64_t)value, buffer + sizeof(buffer));
  *--start = '-';
  return glecma_atom_from_latin1(agent, start, (size_t)(buffer + sizeof(buffer) - start), out_handle, failure);
}

GLECMA_Result glecma_key_from_symbol(GLECMA_Agent * agent, GLECMA_Handle symbol, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value word;
  if (agent == NULL || out_handle == NULL || glecma_handle_get(agent, symbol, &word) != GLECMA_OK ||
      glecma_symbol_cell(agent, word) == NULL) {
    return invalid(failure, "A handle that does not hold a symbol, or a NULL output");
  }
  GLECMA_Result r = glecma_handle_new(agent, word, out_handle, failure);
  if (r == GLECMA_OK) {
    glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  }
  return r;
}

GLECMA_Result glecma_key_to_string(GLECMA_Agent * agent, GLECMA_Handle key, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure) {
  if (!header_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value word;
  if (agent == NULL || out_handle == NULL || glecma_handle_get(agent, key, &word) != GLECMA_OK) {
    return invalid(failure, "A NULL agent or output, or a handle that names nothing");
  }
  if (glecma_key_is_index(word)) {
    uint8_t buffer[24];
    uint8_t * start = digits(glecma_key_index(word), buffer + sizeof(buffer));
    return glecma_string_from_latin1(agent, start, (size_t)(buffer + sizeof(buffer) - start), out_handle, failure);
  }
  if (!glecma_value_is_atom(agent, word)) {
    return invalid(failure, "A symbol key, or a word that is not a key");
  }
  GLECMA_Result r = glecma_handle_new(agent, word, out_handle, failure);
  if (r == GLECMA_OK) {
    glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  }
  return r;
}

uint32_t glecma_key_hash(const GLECMA_Agent * agent, GLECMA_Value key) {
  if (glecma_key_is_index(key)) {
    return glecma_hash_word(agent->hash_seed, key);
  }
  if (glecma_value_is_symbol(key)) {
    return glecma_symbol_value_hash(agent, key);
  }
  return glecma_string_value_hash(agent, key);
}
