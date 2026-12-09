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

// Symbols: a new symbol is unique, a registered symbol is interned by its
// key's content (never by the key string's identity), the well-known
// symbols, which values can be held weakly, and the registry's refusals.

#include "../agent_fixture.h"

#include "agent/agent_internal.h"
#include "key/key_internal.h"
#include "string/str.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-heap/heap.h>

#include <set>
#include <string>

using namespace glecma_test;

namespace {

bool tortured() {
  return env_on("GRHEAP_TORTURE") || env_on("GRHEAP_MARK_TORTURE");
}

GLECMA_Handle str(GLECMA_Agent * agent, const std::string & text) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(text.data()), text.size(), &h, nullptr),
      GLECMA_OK);
  return h;
}

// A handle, not a word: under the relocation torture a symbol moves at every
// GC point, so a word is read from its handle at the comparison.
GLECMA_Handle symbol_for(GLECMA_Agent * agent, const std::string & key) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_symbol_for(agent, str(agent, key), &h, &f), GLECMA_OK) << (f.message ? f.message : "");
  return h;
}

bool same(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b) {
  return get(agent, a) == get(agent, b);
}

std::string text_of(GLECMA_Value s) {
  std::string out;
  for (uint32_t i = 0; i < glecma_string_value_length(s); i++) {
    out.push_back(static_cast<char>(glecma_string_value_unit_at(s, i)));
  }
  return out;
}

}  // namespace

TEST(SymbolType, IsTracedAndNamesTheCodec) {
  const GRHEAP_Type * t = glecma_symbol_type();
  ASSERT_TRUE(grheap_type_valid(t));
  EXPECT_NE(t->trace, nullptr) << "the description is traced";
  EXPECT_EQ(t->weak, nullptr);
  EXPECT_EQ(t->codec, &glecma_value_codec);
}

// Symbol(): every call a new symbol, equal descriptions or not.
TEST(SymbolNew, EverySymbolIsNewAndKeepsItsDescription) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle d = str(w.agent, "tag");
  GLECMA_Handle a, b, c;
  ASSERT_EQ(glecma_symbol_new(w.agent, d, &a, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_symbol_new(w.agent, d, &b, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_symbol_new(w.agent, GLECMA_NO_HANDLE, &c, nullptr), GLECMA_OK);
  GLECMA_Value va = get(w.agent, a), vb = get(w.agent, b), vc = get(w.agent, c);
  EXPECT_TRUE(glecma_value_is_symbol(va));
  EXPECT_NE(va, vb);
  EXPECT_EQ(text_of(glecma_symbol_value_description(va)), "tag");
  EXPECT_TRUE(glecma_value_is_undefined(glecma_symbol_value_description(vc)));
  EXPECT_FALSE(glecma_symbol_value_is_registered(va));
  EXPECT_FALSE(glecma_symbol_value_is_well_known(va));
  EXPECT_NE(glecma_symbol_value_hash(w.agent, va), glecma_symbol_value_hash(w.agent, vb))
      << "two symbols' serials differ, so (here) do their hashes";
  GLECMA_Handle undefined_key;
  EXPECT_EQ(glecma_symbol_key_for(w.agent, a, &undefined_key, nullptr), GLECMA_OK);
  EXPECT_TRUE(glecma_value_is_undefined(get(w.agent, undefined_key))) << "KeyForSymbol of an unregistered symbol";
  GLECMA_Handle num;
  ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(1), &num, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_symbol_new(w.agent, num, &a, nullptr), GLECMA_ERR_INVALID) << "a description must be a string";
}

// Symbol.for: one symbol per key's content, from any string with those
// units; KeyForSymbol gives the key back.
TEST(SymbolFor, OneSymbolPerKeyContentWhateverStringCarriesIt) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle app = symbol_for(w.agent, "app");
  EXPECT_TRUE(glecma_symbol_value_is_registered(get(w.agent, app)));
  // A second, distinct string with the same units.
  GLECMA_Handle s1 = str(w.agent, "app"), s2 = str(w.agent, "app");
  EXPECT_NE(get(w.agent, s1), get(w.agent, s2)) << "two strings, two cells";
  GLECMA_Handle h;
  ASSERT_EQ(glecma_symbol_for(w.agent, s2, &h, nullptr), GLECMA_OK);
  EXPECT_TRUE(same(w.agent, h, app)) << "interned by content, not by the key string's identity";
  GLECMA_Handle upper = symbol_for(w.agent, "App"), empty = symbol_for(w.agent, ""), empty2 = symbol_for(w.agent, "");
  EXPECT_FALSE(same(w.agent, upper, app));
  EXPECT_FALSE(same(w.agent, empty, app));
  EXPECT_TRUE(same(w.agent, empty, empty2));
  GLECMA_Handle key;
  ASSERT_EQ(glecma_symbol_key_for(w.agent, h, &key, nullptr), GLECMA_OK);
  EXPECT_EQ(text_of(get(w.agent, key)), "app");
  EXPECT_EQ(glecma_symbol_registry_count(w.agent), 3u);
  // Many keys: the registry grows and every key keeps its symbol.
  const int n = tortured() ? 50 : 3000;
  GLECMA_Handle keep;
  ASSERT_EQ(glecma_slots_new(w.agent, n, &keep, nullptr), GLECMA_OK);
  for (int i = 0; i < n; i++) {
    Scope inner(w.agent);
    ASSERT_EQ(glecma_slots_set(w.agent, keep, i, get(w.agent, symbol_for(w.agent, "k" + std::to_string(i)))), GLECMA_OK);
  }
  for (int i = 0; i < n; i++) {
    Scope inner(w.agent);
    GLECMA_Handle again = symbol_for(w.agent, "k" + std::to_string(i));
    GLECMA_Value kept;
    ASSERT_EQ(glecma_slots_get(w.agent, keep, i, &kept), GLECMA_OK);
    ASSERT_EQ(get(w.agent, again), kept) << i;
  }
  EXPECT_EQ(glecma_symbol_registry_count(w.agent), 3u + n);
}

// A registered symbol is kept when nothing else reaches it (it can be made
// again from its key, so collecting it would be observable); a new symbol
// nothing reaches is collected.
TEST(SymbolFor, ARegisteredSymbolIsNeverCollected) {
  World w(steady());
  Scope scope(w.agent);
  GLECMA_Value word;
  uint64_t serial;
  {
    Scope inner(w.agent);
    word = get(w.agent, symbol_for(w.agent, "durable"));
    serial = glecma_agent_symbol_serial(w.agent);
  }
  uint64_t before = w.stats().live_objects;
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  // A steady heap: nothing moves, so the word read before is still its address.
  EXPECT_EQ(get(w.agent, symbol_for(w.agent, "durable")), word) << "the same symbol, not a new one";
  EXPECT_EQ(glecma_agent_symbol_serial(w.agent), serial) << "and no new serial was spent";
  {
    Scope inner(w.agent);
    GLECMA_Handle fleeting;
    ASSERT_EQ(glecma_symbol_new(w.agent, GLECMA_NO_HANDLE, &fleeting, nullptr), GLECMA_OK);
  }
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  EXPECT_LE(w.stats().live_objects, before + 2) << "the unregistered symbol was collected";
}

// CanBeHeldWeakly (clause 9.13): an object, or a symbol that is not
// registered; a well-known symbol can be.
TEST(SymbolWeak, CanBeHeldWeaklyFollowsTheClause) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle fresh, wk, slots;
  ASSERT_EQ(glecma_symbol_new(w.agent, GLECMA_NO_HANDLE, &fresh, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_symbol_well_known(w.agent, GLECMA_WELL_KNOWN_ITERATOR, &wk, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_slots_new(w.agent, 1, &slots, nullptr), GLECMA_OK);
  EXPECT_TRUE(glecma_value_can_be_held_weakly(get(w.agent, fresh)));
  EXPECT_TRUE(glecma_value_can_be_held_weakly(get(w.agent, wk)));
  EXPECT_TRUE(glecma_value_can_be_held_weakly(get(w.agent, slots)));
  EXPECT_FALSE(glecma_value_can_be_held_weakly(get(w.agent, symbol_for(w.agent, "r"))));
  EXPECT_FALSE(glecma_value_can_be_held_weakly(get(w.agent, str(w.agent, "s"))));
  EXPECT_FALSE(glecma_value_can_be_held_weakly(glecma_number(1)));
  EXPECT_FALSE(glecma_value_can_be_held_weakly(GLECMA_UNDEFINED));
}

// The thirteen well-known symbols of the pinned edition, each one symbol for
// the agent's life, described "Symbol.<name>", not registered.
TEST(SymbolWellKnown, TheEditionsThirteenEachOneSymbol) {
  const char * expected[] = {"Symbol.asyncIterator", "Symbol.hasInstance", "Symbol.isConcatSpreadable",
      "Symbol.iterator", "Symbol.match", "Symbol.matchAll", "Symbol.replace", "Symbol.search", "Symbol.species",
      "Symbol.split", "Symbol.toPrimitive", "Symbol.toStringTag", "Symbol.unscopables"};
  static_assert(sizeof(expected) / sizeof(expected[0]) == GLECMA_WELL_KNOWN_COUNT, "the edition's table 1 lists 13");
  World w;
  Scope scope(w.agent);
  std::set<GLECMA_Value> seen;
  for (unsigned i = 0; i < GLECMA_WELL_KNOWN_COUNT; i++) {
    auto which = static_cast<GLECMA_WellKnown>(i);
    EXPECT_STREQ(glecma_well_known_description(which), expected[i]);
    GLECMA_Handle a, b;
    ASSERT_EQ(glecma_symbol_well_known(w.agent, which, &a, nullptr), GLECMA_OK);
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    ASSERT_EQ(glecma_symbol_well_known(w.agent, which, &b, nullptr), GLECMA_OK);
    GLECMA_Handle registered = symbol_for(w.agent, expected[i]);
    GLECMA_Value v = get(w.agent, a);
    EXPECT_EQ(get(w.agent, b), v);
    EXPECT_NE(get(w.agent, registered), v) << "not the registered symbol of the same text";
    EXPECT_TRUE(glecma_symbol_value_is_well_known(v));
    EXPECT_FALSE(glecma_symbol_value_is_registered(v));
    GLECMA_Value d = glecma_symbol_value_description(v);
    EXPECT_EQ(text_of(d), expected[i]);
    EXPECT_TRUE(glecma_value_is_atom(w.agent, d));
    seen.insert(v);
  }
  // Read again at once: the words of one moment.
  seen.clear();
  for (unsigned i = 0; i < GLECMA_WELL_KNOWN_COUNT; i++) {
    GLECMA_Handle a;
    ASSERT_EQ(glecma_symbol_well_known(w.agent, static_cast<GLECMA_WellKnown>(i), &a, nullptr), GLECMA_OK);
    seen.insert(get(w.agent, a));
  }
  EXPECT_EQ(seen.size(), GLECMA_WELL_KNOWN_COUNT);
  EXPECT_EQ(glecma_well_known_description(GLECMA_WELL_KNOWN_COUNT), nullptr);
  GLECMA_Handle h;
  EXPECT_EQ(glecma_symbol_well_known(w.agent, GLECMA_WELL_KNOWN_COUNT, &h, nullptr), GLECMA_ERR_INVALID);
}

// The serial's end is refused, and a registry the budget refuses to grow
// leaves it as it was.
TEST(SymbolRefusals, TheSerialsEndAndABudgetRefusalChangeNothing) {
  {
    World w;
    Scope scope(w.agent);
    glecma_agent_record_ensure(w.agent, nullptr);
    glecma_agent_set_symbol_serial(w.agent, UINT64_MAX);
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_symbol_new(w.agent, GLECMA_NO_HANDLE, &h, &f), GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "symbol_serials");
    EXPECT_EQ(h, GLECMA_NO_HANDLE);
    uint64_t count = glecma_symbol_registry_count(w.agent);
    EXPECT_EQ(glecma_symbol_for(w.agent, str(w.agent, "late"), &h, &f), GLECMA_ERR_LIMIT);
    EXPECT_EQ(glecma_symbol_registry_count(w.agent), count);
  }
  {
    WorldConfig c = steady();
    c.reserve = 0;
    World w(c);
    Scope scope(w.agent);
    symbol_for(w.agent, "warm");
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
    int refused = 0;
    for (int i = 0; i < 64 && refused == 0; i++) {
      uint64_t count = glecma_symbol_registry_count(w.agent);
      GLECMA_Handle h = GLECMA_NO_HANDLE;
      GLECMA_Failure f = GLECMA_FAILURE_INIT;
      // The key's string is made with the budget off, so only the registry
      // and the symbol meet it.
      ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
      GLECMA_Handle key = str(w.agent, "key" + std::to_string(i));
      ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
      GLECMA_Result r = glecma_symbol_for(w.agent, key, &h, &f);
      if (r != GLECMA_OK) {
        refused++;
        EXPECT_EQ(r, GLECMA_ERR_LIMIT);
        EXPECT_STREQ(f.limit, "memory");
        EXPECT_EQ(h, GLECMA_NO_HANDLE);
        EXPECT_EQ(glecma_symbol_registry_count(w.agent), count);
      }
    }
    EXPECT_EQ(refused, 1);
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
    GLECMA_Handle w1 = symbol_for(w.agent, "warm"), w2 = symbol_for(w.agent, "warm");
    EXPECT_TRUE(same(w.agent, w1, w2));
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
