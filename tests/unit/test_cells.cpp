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
#include "../driver.h"
#include "env/env.h"
#include "../object_helpers.h"

#include "call/call.h"
#include "object/function.h"

#include <functional>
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
  EXPECT_STREQ(glecma_cell_name(GLECMA_CELL_NO_INDEXED_PROTOTYPE), "no_indexed_prototype");
  EXPECT_STREQ(glecma_cell_name(GLECMA_CELL_NATIVE_ENTRY), "native_entry");
  EXPECT_EQ(glecma_cell_name(GLECMA_CELL_COUNT), nullptr);
  int per_cell[GLECMA_CELL_COUNT] = {};
  for (int s = 0; s < GLECMA_CELL_STORE_COUNT; s++) {
    auto store = static_cast<GLECMA_CellStore>(s);
    EXPECT_NE(glecma_cell_store_name(store), nullptr);
    ASSERT_LT(glecma_cell_store_cell(store), GLECMA_CELL_COUNT);
    per_cell[glecma_cell_store_cell(store)]++;
    EXPECT_NE(glecma_cell_store_test(store), nullptr);
  }
  EXPECT_EQ(per_cell[GLECMA_CELL_PROTOTYPE_CHAIN], 6);
  EXPECT_EQ(per_cell[GLECMA_CELL_NO_INDEXED_PROTOTYPE], 3);
  EXPECT_EQ(per_cell[GLECMA_CELL_NATIVE_ENTRY], 1);
  EXPECT_EQ(per_cell[GLECMA_CELL_GLOBAL_BINDING], 5);
  EXPECT_EQ(glecma_cell_store_cell(GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_SET), GLECMA_CELL_NO_INDEXED_PROTOTYPE);
  EXPECT_EQ(glecma_cell_store_name(GLECMA_CELL_STORE_COUNT), nullptr);
}

// For every store, at every position of a chain of four: the cells of the
// object changed and of every object below it are invalidated and reported
// once each; the cells above are untouched; and the store's count rises by
// exactly the cells it invalidated.
TEST(ProtoCells, EachMutationAtEachPositionInvalidatesExactlyTheCellsAtAndBelowIt) {
  for (int s = 0; s < GLECMA_CELL_STORE_COUNT; s++) {
    auto store = static_cast<GLECMA_CellStore>(s);
    if (glecma_cell_store_cell(store) != GLECMA_CELL_PROTOTYPE_CHAIN) {
      continue; // the indexed cell's stores are the IndexedCells suite's
    }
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

/* ---- The no-indexed-property cell --------------------------------------------------------- */

namespace {

// Adds an element at index 5 to the object by one route.
void add_element(GLECMA_Agent * agent, GLECMA_CellStore route, GLECMA_Handle o) {
  bool ok = false;
  switch (route) {
    case GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED:
      ASSERT_TRUE(define(agent, o, index_key(agent, 5), data_desc(num(agent, 1), false, false, false)));
      break;
    case GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_SET:
      ASSERT_TRUE(set_value(agent, o, index_key(agent, 5), num(agent, 1)));
      break;
    case GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_LAZY_DEFINED:
      ASSERT_EQ(glecma_object_define_lazy(agent, o, index_key(agent, 5), GLECMA_ATTR_ALL,
                    GLECMA_MATERIALIZER_TEST_DIGITS, glecma_number_from_int32(5), &ok, nullptr),
          GLECMA_OK);
      ASSERT_TRUE(ok);
      break;
    default:
      FAIL() << "a store this test does not perform: " << glecma_cell_store_name(route);
  }
}

GLECMA_Handle indexed_cell(GLECMA_Agent * agent, std::vector<GLECMA_Handle> objects) {
  GLECMA_Handle c = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_object_no_indexed_cell(agent, objects.data(), static_cast<uint32_t>(objects.size()), &c, nullptr),
      GLECMA_OK);
  return c;
}

// One route, on each of the two named objects in turn (a stand-in for
// Object.prototype and one for Array.prototype above it): the cell naming
// them is invalidated and reported once, counted under the route's store; a
// cell naming other objects, and every chain cell, is untouched. Before it,
// what is not an element added changes nothing: a named property added, an
// element added to another object, an integer index past the array range.
void indexed_route(GLECMA_CellStore route) {
  for (int which = 0; which < 2; which++) {
    World w;
    Scope scope(w.agent);
    Recipient r;
    r.install(w.agent);
    GLECMA_Handle object_proto = new_object(w.agent);
    GLECMA_Handle array_proto = new_object(w.agent, object_proto);
    GLECMA_Handle other = new_object(w.agent, array_proto);
    GLECMA_Handle mine = indexed_cell(w.agent, {object_proto, array_proto});
    ASSERT_NE(mine, GLECMA_NO_HANDLE);
    EXPECT_EQ(glecma_cell_value_kind(w.agent, get(w.agent, mine)), GLECMA_CELL_NO_INDEXED_PROTOTYPE);
    GLECMA_Handle theirs = indexed_cell(w.agent, {other});
    GLECMA_Handle chain = chain_cell(w.agent, other);
    ASSERT_NE(chain, GLECMA_NO_HANDLE);
    for (GLECMA_Handle c : {mine, theirs, chain}) {
      r.cells.push_back(c);
      r.reports.push_back(0);
    }
    GLECMA_Handle target = which == 0 ? object_proto : array_proto;
    ASSERT_TRUE(put(w.agent, target, name_key(w.agent, "named"), 1));
    ASSERT_TRUE(put(w.agent, target, index_key(w.agent, UINT64_C(4294967295)), 1)) << "an integer index past the range";
    GLECMA_Handle elsewhere = new_object(w.agent, array_proto);
    ASSERT_TRUE(put(w.agent, elsewhere, index_key(w.agent, 0), 1));
    EXPECT_TRUE(glecma_cell_value_valid(w.agent, get(w.agent, mine))) << "nothing an indexed lookup sees changed";
    EXPECT_EQ(r.reports[0], 0);
    // The chain cell of `other` saw the named adds above; a new one is held.
    GLECMA_Handle fresh = chain_cell(w.agent, other);
    r.cells[2] = fresh;
    r.reports[2] = 0;
    collect(w);
    uint64_t before = glecma_cell_store_count(route);
    add_element(w.agent, route, target);
    collect(w);
    EXPECT_FALSE(glecma_cell_value_valid(w.agent, get(w.agent, mine))) << glecma_cell_store_name(route) << " " << which;
    EXPECT_EQ(r.reports[0], 1);
    EXPECT_TRUE(glecma_cell_value_valid(w.agent, get(w.agent, theirs)));
    EXPECT_EQ(r.reports[1], 0);
    EXPECT_TRUE(glecma_cell_value_valid(w.agent, get(w.agent, fresh))) << "an element is no named lookup's";
    EXPECT_EQ(r.reports[2], 0);
    EXPECT_EQ(r.strays, 0);
    EXPECT_EQ(glecma_cell_store_count(route) - before, 1u) << glecma_cell_store_name(route);
    // With the element there, no cell is given; once it is gone, one is.
    EXPECT_EQ(indexed_cell(w.agent, {object_proto, array_proto}), GLECMA_NO_HANDLE);
    // The define route made it not configurable (so in a map), which stays.
    bool removable = route != GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED;
    EXPECT_EQ(del_prop(w.agent, target, index_key(w.agent, 5)), removable);
    if (!removable) {
      continue;
    }
    GLECMA_Handle again = indexed_cell(w.agent, {object_proto, array_proto});
    ASSERT_NE(again, GLECMA_NO_HANDLE);
    EXPECT_TRUE(glecma_cell_value_valid(w.agent, get(w.agent, again)));
  }
}

}  // namespace

TEST(IndexedCells, AnElementDefinedOnANamedObjectInvalidatesTheCell) {
  indexed_route(GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED);
}

TEST(IndexedCells, AnElementASetMakesOnANamedObjectInvalidatesTheCell) {
  indexed_route(GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_SET);
}

TEST(IndexedCells, ALazyElementDefinedOnANamedObjectInvalidatesTheCell) {
  indexed_route(GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_LAZY_DEFINED);
}

// A set whose receiver is a named object makes the element there, and is
// reported as a set, wherever on the chain the lookup started; the arguments
// a cell is made from are checked.
TEST(IndexedCells, ASetReachingANamedReceiverAndTheArgumentsAreChecked) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle object_proto = new_object(w.agent);
  GLECMA_Handle below = new_object(w.agent, object_proto);
  GLECMA_Handle c = indexed_cell(w.agent, {object_proto});
  ASSERT_NE(c, GLECMA_NO_HANDLE);
  GLECMA_SetResult sr{};
  uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_SET);
  ASSERT_EQ(glecma_object_set(w.agent, below, index_key(w.agent, 3), num(w.agent, 1), object_proto, &sr, nullptr),
      GLECMA_OK);
  EXPECT_TRUE(sr.ok);
  EXPECT_FALSE(glecma_cell_value_valid(w.agent, get(w.agent, c)));
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_SET) - before, 1u);
  GLECMA_Handle out = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_object_no_indexed_cell(w.agent, nullptr, 1, &out, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_object_no_indexed_cell(w.agent, &below, 0, &out, nullptr), GLECMA_ERR_INVALID);
  GLECMA_Handle n = num(w.agent, 1);
  EXPECT_EQ(glecma_object_no_indexed_cell(w.agent, &n, 1, &out, nullptr), GLECMA_ERR_INVALID);
}

// A cell nobody holds is collected and its registrations dropped.
TEST(IndexedCells, CellsNobodyHoldsAreCollected) {
  World w(steady());
  Scope scope(w.agent);
  GLECMA_Handle top = new_object(w.agent);
  const int n = tortured() ? 50 : 20000;
  uint64_t most = 0;
  for (int i = 0; i < n; i++) {
    Scope each(w.agent);
    ASSERT_NE(indexed_cell(w.agent, {top}), GLECMA_NO_HANDLE);
    if (i % 1000 == 999) {
      collect(w);
      most = std::max(most, w.stats().live_objects);
    }
  }
  EXPECT_LT(most, uint64_t{2000});
}

/* ---- The native entry's cell ------------------------------------------------------------- */

namespace {

GLECMA_Result answer_one(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  return glecma_done_value(agent, out, glecma_number_from_int32(1), failure);
}

GLECMA_Result answer_two(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  return glecma_done_value(agent, out, glecma_number_from_int32(2), failure);
}

const GLECMA_Native kOne = {sizeof(GLECMA_Native), 0, "one", answer_one};
const GLECMA_Native kTwo = {sizeof(GLECMA_Native), 0, "two", answer_two};

int32_t call_once(GLECMA_Agent * agent, GLECMA_Handle f) {
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  GLECMA_Handle undefined = hold(agent, GLECMA_UNDEFINED);
  EXPECT_EQ(glecma_obj_call(agent, f, undefined, undefined, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(out.completion, GLECMA_DONE);
  return glecma_value_int32(get(agent, out.value));
}

}  // namespace

// The entry is one field of the function object, read at every call (clause
// 10.3.1's steps are the entry's): a swap between two calls is seen by the
// second, and the function's NATIVE_ENTRY cell is invalidated and reported
// once, then replaced by a new valid one on request.
TEST(NativeFunctions, SwappingTheEntryInvalidatesTheCellAndReportsIt) {
  World w;
  Scope scope(w.agent);
  Recipient rec;
  rec.install(w.agent);
  GLECMA_Handle f = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(w.agent, &kOne, GLECMA_NO_HANDLE, &f, nullptr), GLECMA_OK);
  GLECMA_Handle cell = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_cell(w.agent, f, &cell, nullptr), GLECMA_OK);
  rec.cells.push_back(cell);
  rec.reports.push_back(0);
  EXPECT_EQ(glecma_cell_value_kind(w.agent, get(w.agent, cell)), GLECMA_CELL_NATIVE_ENTRY);
  EXPECT_EQ(call_once(w.agent, f), 1);
  EXPECT_EQ(call_once(w.agent, f), 1);
  EXPECT_TRUE(glecma_cell_value_valid(w.agent, get(w.agent, cell)));
  uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_NATIVE_ENTRY_ENTRY_SWAPPED);
  ASSERT_EQ(glecma_native_swap_entry(w.agent, f, &kTwo, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_native_entry(w.agent, get(w.agent, f)), &kTwo);
  EXPECT_FALSE(glecma_cell_value_valid(w.agent, get(w.agent, cell)));
  EXPECT_EQ(rec.reports[0], 1);
  EXPECT_EQ(rec.strays, 0);
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_NATIVE_ENTRY_ENTRY_SWAPPED), before + 1u);
  EXPECT_EQ(call_once(w.agent, f), 2) << "the call seam kept a copy of the entry";
  // Swapping again reports nothing: the cell is already spent.
  ASSERT_EQ(glecma_native_swap_entry(w.agent, f, &kOne, nullptr), GLECMA_OK);
  EXPECT_EQ(rec.reports[0], 1);
  EXPECT_EQ(call_once(w.agent, f), 1);
  GLECMA_Handle fresh = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_cell(w.agent, f, &fresh, nullptr), GLECMA_OK);
  EXPECT_NE(get(w.agent, fresh), get(w.agent, cell));
  EXPECT_TRUE(glecma_cell_value_valid(w.agent, get(w.agent, fresh)));
  collect(w);
  EXPECT_EQ(call_once(w.agent, f), 1);
  EXPECT_EQ(glecma_native_swap_entry(w.agent, cell, &kTwo, nullptr), GLECMA_ERR_INVALID) << "not a native function";
}

/* ---- The global binding cell ------------------------------------------------------------ */

namespace {

struct Globals {
  World & w;
  GLECMA_Agent * a;
  Driver d;
  GLECMA_Handle g, env;
  explicit Globals(World & world) : w(world), a(world.agent), d(world.agent) {
    g = new_object(a);
    EXPECT_EQ(glecma_env_new_global(a, g, g, &env, nullptr), GLECMA_OK);
  }
  bool yes(const std::function<GLECMA_Result(GLECMA_Outcome *)> & fn) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_outcome_prepare(a, &o, nullptr), GLECMA_OK);
    EXPECT_EQ(fn(&o), GLECMA_OK);
    Ans r = d.finish(o, Kind::Bool);
    EXPECT_EQ(r.c, GLECMA_DONE);
    return r.b;
  }
  GLECMA_Handle cell(GLECMA_Handle name) {
    GLECMA_Handle c = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_global_binding_cell(a, env, name, &c, nullptr), GLECMA_OK);
    return c;
  }
  bool valid(GLECMA_Handle c) { return glecma_cell_value_valid(a, get(a, c)); }
  void lexical(GLECMA_Handle name, bool deletable, bool init) {
    EXPECT_TRUE(yes([&](GLECMA_Outcome * o) { return glecma_env_create_mutable_binding(a, env, name, deletable, o, nullptr); }));
    if (init) {
      EXPECT_TRUE(yes([&](GLECMA_Outcome * o) { return glecma_env_initialize_binding(a, env, name, num(a, 1), o, nullptr); }));
    }
  }
};

}  // namespace

TEST(GlobalCells, TheRowNamesItsFiveStoresAndTheirTests) {
  EXPECT_STREQ(glecma_cell_name(GLECMA_CELL_GLOBAL_BINDING), "global_binding");
  int n = 0;
  for (int s = 0; s < GLECMA_CELL_STORE_COUNT; s++) {
    if (glecma_cell_store_cell(static_cast<GLECMA_CellStore>(s)) == GLECMA_CELL_GLOBAL_BINDING) {
      n++;
    }
  }
  EXPECT_EQ(n, 5);
}

TEST(GlobalCells, ASetOfADeclarativeBindingAfterItsInitializationInvalidatesTheCell) {
  World w;
  Scope scope(w.agent);
  Globals f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle x = name_key(a, "x"), y = name_key(a, "y");
  f.lexical(x, false, false);
  f.lexical(y, false, true);
  GLECMA_Handle cx = f.cell(x), cy = f.cell(y);
  ASSERT_NE(cx, GLECMA_NO_HANDLE);
  ASSERT_NE(cy, GLECMA_NO_HANDLE);
  EXPECT_TRUE(f.valid(cx));
  uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_BINDING_SET);
  // Initializing is the binding's first value, not a reassignment.
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_initialize_binding(a, f.env, x, num(a, 1), o, nullptr); }));
  EXPECT_TRUE(f.valid(cx));
  // A cell asked for again is the cell it already has.
  GLECMA_Handle again = f.cell(x);
  EXPECT_EQ(get(a, again), get(a, cx));
  // Another binding's set does not touch it; its own set does, once.
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_set_mutable_binding(a, f.env, y, num(a, 5), true, o, nullptr); }));
  EXPECT_TRUE(f.valid(cx));
  EXPECT_FALSE(f.valid(cy));
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_set_mutable_binding(a, f.env, x, num(a, 6), true, o, nullptr); }));
  EXPECT_FALSE(f.valid(cx));
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_BINDING_SET) - before, 2u);
  // The next cell for the name is a new, valid one, until the next set.
  GLECMA_Handle fresh = f.cell(x);
  EXPECT_NE(get(a, fresh), get(a, cx));
  EXPECT_TRUE(f.valid(fresh));
  // A set by index is a set too.
  uint32_t slot = 0;
  bool found = false;
  GLECMA_Handle dr;
  ASSERT_EQ(glecma_env_global_declarative_record(a, f.env, &dr, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_env_find_slot(a, dr, x, &found, &slot, nullptr), GLECMA_OK);
  ASSERT_TRUE(found);
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_slot_set(a, dr, slot, num(a, 7), true, o, nullptr); }));
  EXPECT_FALSE(f.valid(fresh));
}

TEST(GlobalCells, DeletingADeclarativeBindingInvalidatesTheCell) {
  World w;
  Scope scope(w.agent);
  Globals f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle x = name_key(a, "x"), keep = name_key(a, "keep");
  f.lexical(x, true, true);
  f.lexical(keep, true, true);
  GLECMA_Handle c = f.cell(x), ck = f.cell(keep);
  EXPECT_TRUE(f.valid(c));
  uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_BINDING_DELETED);
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_delete_binding(a, f.env, x, o, nullptr); }));
  EXPECT_FALSE(f.valid(c));
  EXPECT_TRUE(f.valid(ck)) << "another binding's cell is not touched";
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_BINDING_DELETED) - before, 1u);
  // A name with no binding has no cell to give.
  EXPECT_EQ(f.cell(x), GLECMA_NO_HANDLE);
  EXPECT_EQ(f.cell(name_key(a, "nothing")), GLECMA_NO_HANDLE);
}

TEST(GlobalCells, DefiningTheGlobalObjectsPropertyInvalidatesTheCell) {
  World w;
  Scope scope(w.agent);
  Globals f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle v = name_key(a, "v"), other = name_key(a, "other");
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_create_global_var_binding(a, f.env, v, true, o, nullptr); }));
  GLECMA_Handle c = f.cell(v);
  ASSERT_NE(c, GLECMA_NO_HANDLE);
  EXPECT_TRUE(f.valid(c));
  uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED);
  // Defining some other property leaves it alone.
  ASSERT_TRUE(put(a, f.g, other, 1));
  EXPECT_TRUE(f.valid(c));
  // Redefining this one (an attribute change) invalidates it.
  ASSERT_TRUE(define(a, f.g, v, data_desc(num(a, 3), true, true, false)));
  EXPECT_FALSE(f.valid(c));
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED) - before, 1u);
  // A define that applies only a value counts as a define too.
  GLECMA_Handle c2 = f.cell(v);
  ASSERT_NE(c2, GLECMA_NO_HANDLE);
  GLECMA_PropertyDescriptor dd{};
  dd.fields = GLECMA_DESC_VALUE;
  dd.value = num(a, 4);
  ASSERT_TRUE(define(a, f.g, v, dd));
  EXPECT_FALSE(f.valid(c2));
  // An accessor property has no cell.
  GLECMA_Handle acc = name_key(a, "acc");
  ASSERT_TRUE(define(a, f.g, acc, accessor_desc(GLECMA_NO_HANDLE, GLECMA_NO_HANDLE)));
  EXPECT_EQ(f.cell(acc), GLECMA_NO_HANDLE);
}

TEST(GlobalCells, DeletingTheGlobalObjectsPropertyInvalidatesTheCell) {
  World w;
  Scope scope(w.agent);
  Globals f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle v = name_key(a, "v"), w2 = name_key(a, "w");
  ASSERT_TRUE(put(a, f.g, v, 1));
  ASSERT_TRUE(put(a, f.g, w2, 2));
  GLECMA_Handle c = f.cell(v), cw = f.cell(w2);
  ASSERT_NE(c, GLECMA_NO_HANDLE);
  uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DELETED);
  ASSERT_TRUE(del_prop(a, f.g, v));
  EXPECT_FALSE(f.valid(c));
  EXPECT_TRUE(f.valid(cw));
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DELETED) - before, 1u);
  // Through the environment's DeleteBinding as well.
  GLECMA_Handle c2 = f.cell(w2);
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_delete_binding(a, f.env, w2, o, nullptr); }));
  EXPECT_FALSE(f.valid(c2));
}

TEST(GlobalCells, WritingTheGlobalObjectsPropertyInvalidatesTheCell) {
  World w;
  Scope scope(w.agent);
  Globals f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle v = name_key(a, "v"), u = name_key(a, "u");
  ASSERT_TRUE(put(a, f.g, v, 1));
  ASSERT_TRUE(put(a, f.g, u, 1));
  GLECMA_Handle c = f.cell(v), cu = f.cell(u);
  ASSERT_NE(c, GLECMA_NO_HANDLE);
  uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_SET);
  ASSERT_TRUE(set_value(a, f.g, v, num(a, 2)));
  EXPECT_FALSE(f.valid(c));
  EXPECT_TRUE(f.valid(cu));
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_SET) - before, 1u);
  // The environment's own write goes the same way.
  GLECMA_Handle c2 = f.cell(u);
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_set_mutable_binding(a, f.env, u, num(a, 9), false, o, nullptr); }));
  EXPECT_FALSE(f.valid(c2));
  // A read does not.
  GLECMA_Handle c3 = f.cell(v);
  EXPECT_EQ(get_value(a, f.g, v), glecma_number_from_int32(2));
  EXPECT_TRUE(f.valid(c3));
  // Many cells on one object: each key's cell is its own.
  std::vector<GLECMA_Handle> cells;
  for (int i = 0; i < 20; i++) {
    GLECMA_Handle k = name_key(a, "k" + std::to_string(i));
    ASSERT_TRUE(put(a, f.g, k, i));
    cells.push_back(f.cell(k));
  }
  collect(w);
  ASSERT_TRUE(set_value(a, f.g, name_key(a, "k7"), num(a, 100)));
  for (int i = 0; i < 20; i++) {
    EXPECT_EQ(f.valid(cells[i]), i != 7) << i;
  }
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
