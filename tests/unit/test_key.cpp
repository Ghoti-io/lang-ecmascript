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

// Property keys: a string, a symbol or an integer, canonicalized once when
// the key is made, so that two ways to the same key reach the same word.
// The table follows CanonicalNumericIndexString (clause 7.1.21) for the
// integers: an integer index is the canonical decimal of 0 to 2^53 - 1, and
// an array index stops at 2^32 - 2 (clause 6.1.7).

#include "../agent_fixture.h"

#include "agent/agent_internal.h"
#include "key/key.h"
#include "string/str.h"

#include <cmath>
#include <string>

using namespace glecma_test;

namespace {

// Handles, not words: under the relocation torture an atom key moves at
// every GC point, so words are read from their handles at the comparison.
GLECMA_Handle key_of(GLECMA_Agent * agent, const std::string & text) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_key_from_latin1(agent, reinterpret_cast<const uint8_t *>(text.data()), text.size(), &h, nullptr),
      GLECMA_OK);
  return h;
}

GLECMA_Handle key_of_string(GLECMA_Agent * agent, const std::u16string & text) {
  GLECMA_Handle s = GLECMA_NO_HANDLE, h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_utf16(agent, reinterpret_cast<const uint16_t *>(text.data()), text.size(), &s, nullptr),
      GLECMA_OK);
  EXPECT_EQ(glecma_key_from_string(agent, s, &h, nullptr), GLECMA_OK);
  return h;
}

std::string text_of(GLECMA_Agent * agent, GLECMA_Value key) {
  GLECMA_Handle k = GLECMA_NO_HANDLE, s = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_handle_new(agent, key, &k, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_key_to_string(agent, k, &s, nullptr), GLECMA_OK);
  std::string out;
  GLECMA_Value v = get(agent, s);
  for (uint32_t i = 0; i < glecma_string_value_length(v); i++) {
    out.push_back(static_cast<char>(glecma_string_value_unit_at(v, i)));
  }
  return out;
}

struct Row {
  const char * text;
  bool index;
  bool array_index;
  uint64_t value;
};

}  // namespace

// The table: which strings are integer indices, which array indices, and
// which are names; each read the same way from Latin-1, UTF-16 and a string.
TEST(KeyTable, CanonicalNumericStringsAreIndicesAndEverythingElseIsAName) {
  const Row rows[] = {
      {"0", true, true, 0},
      {"1", true, true, 1},
      {"4294967294", true, true, 4294967294u},                  // 2^32 - 2: the last array index
      {"4294967295", true, false, 4294967295u},                 // 2^32 - 1: an integer index, not an array index
      {"4294967296", true, false, 4294967296u},
      {"9007199254740991", true, false, UINT64_C(9007199254740991)}, // 2^53 - 1
      {"9007199254740992", false, false, 0},                    // 2^53: past every index
      {"18446744073709551616", false, false, 0},
      {"-0", false, false, 0},
      {"-1", false, false, 0},
      {"01", false, false, 0},
      {"00", false, false, 0},
      {"1.0", false, false, 0},
      {"1e3", false, false, 0},
      {" 1", false, false, 0},
      {"1 ", false, false, 0},
      {"+1", false, false, 0},
      {"0x10", false, false, 0},
      {"", false, false, 0},
      {"NaN", false, false, 0},
      {"Infinity", false, false, 0},
      {"length", false, false, 0},
  };
  World w;
  Scope scope(w.agent);
  for (const Row & row : rows) {
    std::string t = row.text;
    std::u16string t16(t.begin(), t.end());
    GLECMA_Handle ha = key_of(w.agent, t);
    GLECMA_Handle h16;
    ASSERT_EQ(glecma_key_from_utf16(w.agent, reinterpret_cast<const uint16_t *>(t16.data()), t16.size(), &h16, nullptr),
        GLECMA_OK);
    GLECMA_Handle hs = key_of_string(w.agent, t16);
    GLECMA_Value a = get(w.agent, ha);
    EXPECT_EQ(get(w.agent, h16), a) << t;
    EXPECT_EQ(get(w.agent, hs), a) << t;
    EXPECT_EQ(glecma_key_is_index(a), row.index) << t;
    EXPECT_EQ(glecma_key_is_array_index(a), row.array_index) << t;
    if (row.index) {
      EXPECT_EQ(glecma_key_index(a), row.value) << t;
    } else {
      EXPECT_TRUE(glecma_key_is_atom(a)) << t;
      EXPECT_TRUE(glecma_value_is_atom(w.agent, a)) << t;
    }
    EXPECT_EQ(text_of(w.agent, get(w.agent, ha)), t) << "a key gives back its string";
  }
}

// An integer reaches the key its decimal string reaches: an index up to
// 2^53 - 1, the atom of its digits past it, and a negative integer's atom.
TEST(KeyTable, AnIntegerAndItsStringReachTheSameKey) {
  World w;
  Scope scope(w.agent);
  const uint64_t unsigned_cases[] = {0, 1, 9, 10, 4294967294u, 4294967295u, UINT64_C(9007199254740991),
      UINT64_C(9007199254740992), UINT64_MAX};
  for (uint64_t v : unsigned_cases) {
    GLECMA_Handle h;
    ASSERT_EQ(glecma_key_from_uint64(w.agent, v, &h, nullptr), GLECMA_OK);
    GLECMA_Handle k = key_of(w.agent, std::to_string(v));
    EXPECT_EQ(get(w.agent, h), get(w.agent, k)) << v;
  }
  const int64_t signed_cases[] = {0, 7, -1, -4294967295LL, INT64_MIN, INT64_MAX};
  for (int64_t v : signed_cases) {
    GLECMA_Handle h;
    ASSERT_EQ(glecma_key_from_int64(w.agent, v, &h, nullptr), GLECMA_OK);
    GLECMA_Handle k = key_of(w.agent, std::to_string(v));
    EXPECT_EQ(get(w.agent, h), get(w.agent, k)) << v;
  }
}

// A symbol is its own key; a symbol key's hash is the symbol's.
TEST(KeyTable, ASymbolIsItsOwnKey) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle sym, key;
  ASSERT_EQ(glecma_symbol_new(w.agent, GLECMA_NO_HANDLE, &sym, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_key_from_symbol(w.agent, sym, &key, nullptr), GLECMA_OK);
  EXPECT_EQ(get(w.agent, key), get(w.agent, sym));
  EXPECT_TRUE(glecma_key_is_symbol(get(w.agent, key)));
  EXPECT_FALSE(glecma_key_is_index(get(w.agent, key)));
  EXPECT_EQ(glecma_key_hash(w.agent, get(w.agent, key)), glecma_symbol_value_hash(w.agent, get(w.agent, sym)));
  GLECMA_Handle s;
  EXPECT_EQ(glecma_key_to_string(w.agent, key, &s, nullptr), GLECMA_ERR_INVALID) << "a symbol key has no string";
  GLECMA_Handle num;
  ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(1), &num, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_key_from_symbol(w.agent, num, &key, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_key_from_string(w.agent, num, &key, nullptr), GLECMA_ERR_INVALID);
}

// The index word: the bits of the integer as a double, ordered as the
// integers are, so that the two range tests are compares.
TEST(KeyTable, TheIndexWordsOrderAsTheIntegersDo) {
  uint64_t previous = 0;
  for (uint64_t v : {uint64_t{0}, uint64_t{1}, uint64_t{2}, uint64_t{1000}, uint64_t{4294967294u},
           uint64_t{4294967295u}, GLECMA_KEY_INDEX_MAX}) {
    GLECMA_Value k = glecma_key_of_index(v);
    EXPECT_EQ(glecma_key_index(k), v);
    EXPECT_GE(k, previous);
    previous = k;
    EXPECT_TRUE(glecma_key_is_index(k));
    EXPECT_EQ(glecma_key_is_array_index(k), v <= GLECMA_KEY_ARRAY_INDEX_MAX) << v;
  }
  EXPECT_FALSE(glecma_key_is_index(glecma_double_bits(std::ldexp(1.0, 53))));
  EXPECT_FALSE(glecma_key_is_array_index(glecma_key_of_index(4294967295u)));
  EXPECT_EQ(glecma_key_of_index(GLECMA_KEY_INDEX_MAX), UINT64_C(0x433FFFFFFFFFFFFF));
  EXPECT_EQ(glecma_key_of_index(GLECMA_KEY_ARRAY_INDEX_MAX), UINT64_C(0x41EFFFFFFFC00000));
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
