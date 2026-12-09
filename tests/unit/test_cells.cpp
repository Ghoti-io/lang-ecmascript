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

// Validity cells: the prototype-chain cell of each object on a chain, every
// store cells.def names performed at every position of the chain, exactly
// the cells at and below the change invalidated and each reported once to
// the test's recipient, the changes no lookup can see invalidating none, and
// the chains no cell may stand for. The environment at the end fails the
// suite when a store cells.def names was never performed, or the test a row
// names did not run and pass.

#include "../agent_fixture.h"
#include "../object_helpers.h"

#include <map>
#include <string>
#include <vector>

using namespace glecma_test;

namespace {

// The recipient of the invalidation report: it finds each reported cell
// among the cells the test holds, at the time of the report.
struct Recipient {
  GLECMA_Agent * agent = nullptr;
  std::vector<GLECMA_Handle> cells;
  std::vector<int> reports; // per held cell
  int strays = 0;
  static void on(void * user, GLECMA_Agent * agent, GLECMA_Value cell) {
    auto * self = static_cast<Recipient *>(user);
    EXPECT_EQ(agent, self->agent);
    for (size_t i = 0; i < self->cells.size(); i++) {
      if (self->cells[i] != GLECMA_NO_HANDLE && get(agent, self->cells[i]) == cell) {
        self->reports[i]++;
        return;
      }
    }
    self->strays++;
  }
  void install(GLECMA_Agent * a) {
    agent = a;
    GLECMA_InternalHooks hooks{};
    hooks.size = sizeof(hooks);
    hooks.invalidated = &Recipient::on;
    hooks.invalidated_user = this;
    ASSERT_EQ(glecma_agent_set_internal_hooks(a, &hooks), GLECMA_OK);
  }
};

// A chain of four: chain[0] is the top, chain[3] the bottom. Each has
// properties m0 and m1, the last one added m1.
std::vector<GLECMA_Handle> make_chain(GLECMA_Agent * agent) {
  std::vector<GLECMA_Handle> chain;
  GLECMA_Handle proto = GLECMA_NO_HANDLE;
  for (int i = 0; i < 4; i++) {
    GLECMA_Handle o = new_object(agent, proto);
    EXPECT_TRUE(put(agent, o, name_key(agent, "m0"), i));
    EXPECT_TRUE(put(agent, o, name_key(agent, "m1"), i));
    chain.push_back(o);
    proto = o;
  }
  return chain;
}

GLECMA_Handle chain_cell(GLECMA_Agent * agent, GLECMA_Handle o) {
  GLECMA_Handle c = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_object_chain_cell(agent, o, &c, nullptr), GLECMA_OK);
  return c;
}

// Performs a store at one object; returns whether the store under test is
// the one the engine reports for it.
void perform(GLECMA_Agent * agent, GLECMA_CellStore store, GLECMA_Handle o) {
  bool ok = false, found = false;
  switch (store) {
    case GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_ADDED:
      ASSERT_TRUE(put(agent, o, name_key(agent, "added"), 1));
      break;
    case GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_DELETED:
      ASSERT_TRUE(del_prop(agent, o, name_key(agent, "m1"))); // the last added: no dictionary
      ASSERT_FALSE(glecma_object_is_dictionary(get(agent, o)));
      break;
    case GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_RECONFIGURED:
      ASSERT_TRUE(define(agent, o, name_key(agent, "m0"), data_desc(num(agent, 1), false, true, true)));
      break;
    case GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROTOTYPE_CHANGED:
      ASSERT_EQ(glecma_object_set_prototype(agent, o, new_object(agent), &ok, nullptr), GLECMA_OK);
      ASSERT_TRUE(ok);
      break;
    case GLECMA_CELL_STORE_PROTOTYPE_CHAIN_DICTIONARY_ENTERED: {
      GLECMA_ShapeThresholds t{0, 64, 4};
      ASSERT_EQ(glecma_agent_set_shape_thresholds(agent, &t), GLECMA_OK);
      // Past the property threshold: the object becomes a dictionary first.
      ASSERT_TRUE(put(agent, o, name_key(agent, "into dictionary"), 1));
      ASSERT_TRUE(glecma_object_is_dictionary(get(agent, o)));
      break;
    }
    case GLECMA_CELL_STORE_PROTOTYPE_CHAIN_WATCH_CHANGED:
      ASSERT_EQ(glecma_object_set_watch_bits(agent, o, name_key(agent, "m0"), GLECMA_WATCH_WRITE, &found, nullptr),
          GLECMA_OK);
      ASSERT_TRUE(found);
      break;
    default:
      FAIL() << "a store this test does not perform: " << glecma_cell_store_name(store);
  }
}

}  // namespace

TEST(ProtoCells, TheCellsAreNamedByTheirRows) {
  EXPECT_STREQ(glecma_cell_name(GLECMA_CELL_PROTOTYPE_CHAIN), "prototype_chain");
  for (int s = 0; s < GLECMA_CELL_STORE_COUNT; s++) {
    auto store = static_cast<GLECMA_CellStore>(s);
    EXPECT_NE(glecma_cell_store_name(store), nullptr);
    EXPECT_EQ(glecma_cell_store_cell(store), GLECMA_CELL_PROTOTYPE_CHAIN);
    EXPECT_NE(glecma_cell_store_test(store), nullptr);
  }
  EXPECT_EQ(glecma_cell_store_name(GLECMA_CELL_STORE_COUNT), nullptr);
}

// For every store, at every position of a chain of four: the cells of the
// object changed and of every object below it are invalidated and reported
// once each; the cells above are untouched; and the store's count rises by
// exactly the cells it invalidated.
TEST(ProtoCells, EachMutationAtEachPositionInvalidatesExactlyTheCellsAtAndBelowIt) {
  for (int s = 0; s < GLECMA_CELL_STORE_COUNT; s++) {
    auto store = static_cast<GLECMA_CellStore>(s);
    for (int at = 0; at < 4; at++) {
      World w;
      Scope scope(w.agent);
      Recipient r;
      r.install(w.agent);
      std::vector<GLECMA_Handle> chain = make_chain(w.agent);
      for (GLECMA_Handle o : chain) {
        GLECMA_Handle c = chain_cell(w.agent, o);
        ASSERT_NE(c, GLECMA_NO_HANDLE);
        EXPECT_EQ(glecma_cell_value_kind(w.agent, get(w.agent, c)), GLECMA_CELL_PROTOTYPE_CHAIN);
        r.cells.push_back(c);
        r.reports.push_back(0);
      }
      collect(w);
      uint64_t before = glecma_cell_store_count(store);
      perform(w.agent, store, chain[at]);
      collect(w);
      int invalidated = 0;
      for (int i = 0; i < 4; i++) {
        bool below = i >= at; // chain[i] has chain[at] on its chain
        EXPECT_EQ(glecma_cell_value_valid(w.agent, get(w.agent, r.cells[i])), !below)
            << glecma_cell_store_name(store) << " at " << at << ": the cell of " << i;
        EXPECT_EQ(r.reports[i], below ? 1 : 0) << glecma_cell_store_name(store) << " at " << at << ": cell " << i;
        invalidated += below;
      }
      EXPECT_EQ(r.strays, 0);
      EXPECT_EQ(glecma_cell_store_count(store) - before, static_cast<uint64_t>(invalidated))
          << glecma_cell_store_name(store) << " at " << at;
    }
  }
}

// A value written, an extension prevented and a lazy value made change
// nothing a lookup through the chain could see: no cell is invalidated. A
// valid cell is the one given again.
TEST(ProtoCells, WhatNoLookupCanSeeInvalidatesNoCell) {
  World w;
  Scope scope(w.agent);
  Recipient r;
  r.install(w.agent);
  std::vector<GLECMA_Handle> chain = make_chain(w.agent);
  bool ok = false;
  ASSERT_EQ(glecma_object_define_lazy(w.agent, chain[1], name_key(w.agent, "lazy"), GLECMA_ATTR_ALL,
                GLECMA_MATERIALIZER_TEST_DIGITS, glecma_number_from_int32(5), &ok, nullptr),
      GLECMA_OK);
  for (GLECMA_Handle o : chain) {
    r.cells.push_back(chain_cell(w.agent, o));
    r.reports.push_back(0);
  }
  ASSERT_TRUE(set_value(w.agent, chain[1], name_key(w.agent, "m0"), num(w.agent, 50)));
  ASSERT_TRUE(put(w.agent, chain[2], name_key(w.agent, "m1"), 51)); // same attributes: a value
  ASSERT_EQ(glecma_object_prevent_extensions(w.agent, chain[0], nullptr), GLECMA_OK);
  EXPECT_EQ(string_of(get_value(w.agent, chain[3], name_key(w.agent, "lazy"))), "5");
  ASSERT_TRUE(set_value(w.agent, chain[3], name_key(w.agent, "m0"), num(w.agent, 52)));
  for (int i = 0; i < 4; i++) {
    EXPECT_TRUE(glecma_cell_value_valid(w.agent, get(w.agent, r.cells[i]))) << i;
    EXPECT_EQ(r.reports[i], 0);
    EXPECT_EQ(get(w.agent, chain_cell(w.agent, chain[i])), get(w.agent, r.cells[i])) << "a valid cell is reused";
  }
  // After an invalidation, a new cell.
  EXPECT_FALSE(put(w.agent, chain[0], name_key(w.agent, "late"), 1)) << "not extensible: the add is refused";
  EXPECT_EQ(r.reports[0], 0) << "a refused add changes nothing";
  ASSERT_TRUE(put(w.agent, chain[1], name_key(w.agent, "late"), 1));
  EXPECT_FALSE(glecma_cell_value_valid(w.agent, get(w.agent, r.cells[3])));
  GLECMA_Handle fresh = chain_cell(w.agent, chain[3]);
  EXPECT_TRUE(glecma_cell_value_valid(w.agent, get(w.agent, fresh)));
  EXPECT_NE(get(w.agent, fresh), get(w.agent, r.cells[3]));
}

// No cell stands for a chain with a dictionary or a watched shape on it.
TEST(ProtoCells, AChainWithADictionaryOrAWatchedShapeHasNoCell) {
  for (int kind = 0; kind < 2; kind++) {
    World w;
    Scope scope(w.agent);
    std::vector<GLECMA_Handle> chain = make_chain(w.agent);
    if (kind == 0) {
      ASSERT_TRUE(del_prop(w.agent, chain[1], name_key(w.agent, "m0")));
      ASSERT_TRUE(glecma_object_is_dictionary(get(w.agent, chain[1])));
    } else {
      bool found = false;
      ASSERT_EQ(glecma_object_set_watch_bits(w.agent, chain[1], name_key(w.agent, "m0"), GLECMA_WATCH_READ, &found,
                    nullptr),
          GLECMA_OK);
    }
    EXPECT_NE(chain_cell(w.agent, chain[0]), GLECMA_NO_HANDLE) << "above the change";
    for (int i = 1; i < 4; i++) {
      EXPECT_EQ(chain_cell(w.agent, chain[i]), GLECMA_NO_HANDLE) << kind << " " << i;
    }
  }
}

// A cell nobody holds is collected, and the prototype's list of cells drops
// it: making and dropping many leaves the heap bounded.
TEST(ProtoCells, CellsNobodyHoldsAreCollected) {
  World w(steady());
  Scope scope(w.agent);
  GLECMA_Handle top = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, top, name_key(w.agent, "t"), 1));
  const int n = tortured() ? 50 : 20000;
  uint64_t most = 0;
  for (int i = 0; i < n; i++) {
    Scope each(w.agent);
    GLECMA_Handle o = new_object(w.agent, top);
    ASSERT_NE(chain_cell(w.agent, o), GLECMA_NO_HANDLE);
    if (i % 1000 == 999) {
      collect(w);
      most = std::max(most, w.stats().live_objects);
    }
  }
  EXPECT_LT(most, uint64_t{2000});
}

/* ---- cells.def -------------------------------------------------------------------------- */

namespace {

// After every test: each store cells.def names was performed, and the test
// its row names ran and passed. Under a gtest filter the check does not
// apply, since the named test may not have been selected.
class CellsDefEnvironment : public ::testing::Environment {
 public:
  void TearDown() override {
    if (::testing::GTEST_FLAG(filter) != "*") {
      return;
    }
    const ::testing::UnitTest * unit = ::testing::UnitTest::GetInstance();
    for (int s = 0; s < GLECMA_CELL_STORE_COUNT; s++) {
      auto store = static_cast<GLECMA_CellStore>(s);
      EXPECT_GT(glecma_cell_store_count(store), 0u)
          << "cells.def names the store " << glecma_cell_store_name(store) << ", which no test performed";
      std::string want = glecma_cell_store_test(store);
      bool passed = false;
      for (int i = 0; i < unit->total_test_suite_count(); i++) {
        const ::testing::TestSuite * suite = unit->GetTestSuite(i);
        for (int j = 0; j < suite->total_test_count(); j++) {
          const ::testing::TestInfo * t = suite->GetTestInfo(j);
          if (std::string(suite->name()) + "." + t->name() == want && t->should_run() && t->result()->Passed()) {
            passed = true;
          }
        }
      }
      EXPECT_TRUE(passed) << "cells.def names " << want << " for " << glecma_cell_store_name(store)
                          << ", which did not run and pass";
    }
  }
};

}  // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  ::testing::AddGlobalTestEnvironment(new CellsDefEnvironment);
  return RUN_ALL_TESTS();
}
