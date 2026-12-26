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
// the chains no cell may stand for. The listener at the end fails a test a
// cells.def row names when that run of it did not perform the row's store,
// filtered or not, and the environment fails the suite when a row names a
// test this program does not hold.

#include "../agent_fixture.h"
#include "../driver.h"
#include "env/env.h"
#include "../object_helpers.h"

#include "builtins/builtins.h"
#include "call/call.h"
#include "key/key.h"
#include "object/function.h"
#include "object/object_internal.h"
#include "object/view_object.h"
#include "realm/realm.h"

#include <algorithm>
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

// The routes by which each prototype-chain store is made. Each row of
// cells.def is one store the engine reports; the object model reaches it from
// more than one operation, and each is taken here.
enum class Way {
  // PROPERTY_ADDED
  AddDefine, AddAccessor, AddSet, AddLazy, AddOrdinaryDefine, AddOrdinarySet, AddValidateAndApply,
  // PROPERTY_DELETED, PROTOTYPE_CHANGED, WATCH_CHANGED
  Plain,
  // PROPERTY_RECONFIGURED
  ReconfigureDefine, ReconfigureToAccessor, ReconfigureAccessorPair, ReconfigureOrdinaryDefine, Seal, Freeze,
  SealOperation, FreezeOperation,
  // DICTIONARY_ENTERED
  PastThePropertyThreshold, DeleteBeforeTheLast, NoTransitionForAnAdd, NoTransitionForAReconfigure,
  NoTransitionForAPrototype, NoTransitionForExtensions, NoTransitionForIntegrity,
};

std::vector<Way> ways(GLECMA_CellStore store) {
  switch (store) {
    case GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_ADDED:
      return {Way::AddDefine, Way::AddAccessor, Way::AddSet, Way::AddLazy, Way::AddOrdinaryDefine, Way::AddOrdinarySet,
          Way::AddValidateAndApply};
    case GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_RECONFIGURED:
      return {Way::ReconfigureDefine, Way::ReconfigureToAccessor, Way::ReconfigureAccessorPair,
          Way::ReconfigureOrdinaryDefine, Way::Seal, Way::Freeze, Way::SealOperation, Way::FreezeOperation};
    case GLECMA_CELL_STORE_PROTOTYPE_CHAIN_DICTIONARY_ENTERED:
      return {Way::PastThePropertyThreshold, Way::DeleteBeforeTheLast, Way::NoTransitionForAnAdd,
          Way::NoTransitionForAReconfigure, Way::NoTransitionForAPrototype, Way::NoTransitionForExtensions,
          Way::NoTransitionForIntegrity};
    default:
      return {Way::Plain};
  }
}

// Before any cell is made: what a route needs the object to hold already.
void prepare(GLECMA_Agent * agent, Way way, GLECMA_Handle o) {
  if (way == Way::ReconfigureAccessorPair) {
    ASSERT_TRUE(define(agent, o, name_key(agent, "pair"), accessor_desc(GLECMA_NO_HANDLE, GLECMA_NO_HANDLE)));
  }
}

// An operation that returns an outcome, finished in C for an ordinary object.
void done(GLECMA_Agent * agent, const std::function<GLECMA_Result(GLECMA_Outcome *)> & fn) {
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_outcome_prepare(agent, &out, nullptr), GLECMA_OK);
  ASSERT_EQ(fn(&out), GLECMA_OK);
  ASSERT_EQ(out.completion, GLECMA_DONE);
}

// From here on no shape makes a transition, so a change of shape is a change
// to the dictionary form.
void no_transitions(GLECMA_Agent * agent) {
  GLECMA_ShapeThresholds t{128, 0, 4};
  ASSERT_EQ(glecma_agent_set_shape_thresholds(agent, &t), GLECMA_OK);
}

// Performs a store at one object by one route.
void perform(GLECMA_Agent * agent, GLECMA_CellStore store, Way way, GLECMA_Handle o) {
  bool ok = false, found = false;
  GLECMA_Handle added = name_key(agent, "added");
  GLECMA_Handle m0 = name_key(agent, "m0");
  GLECMA_PropertyDescriptor fresh = data_desc(num(agent, 1));
  GLECMA_PropertyDescriptor locked = data_desc(num(agent, 1), false, true, true);
  switch (way) {
    case Way::AddDefine:
      ASSERT_TRUE(put(agent, o, added, 1));
      break;
    case Way::AddAccessor:
      ASSERT_TRUE(define(agent, o, added, accessor_desc(GLECMA_NO_HANDLE, GLECMA_NO_HANDLE)));
      break;
    case Way::AddSet:
      ASSERT_TRUE(set_value(agent, o, added, num(agent, 1)));
      break;
    case Way::AddLazy:
      ASSERT_EQ(glecma_object_define_lazy(agent, o, added, GLECMA_ATTR_ALL, GLECMA_MATERIALIZER_TEST_DIGITS,
                    glecma_number_from_int32(5), &ok, nullptr),
          GLECMA_OK);
      ASSERT_TRUE(ok);
      break;
    case Way::AddOrdinaryDefine:
      done(agent, [&](GLECMA_Outcome * out) {
        return glecma_ordinary_define_own_property(agent, o, added, &fresh, out, nullptr);
      });
      break;
    case Way::AddOrdinarySet:
      done(agent, [&](GLECMA_Outcome * out) {
        return glecma_ordinary_set(agent, o, added, num(agent, 1), o, out, nullptr);
      });
      break;
    case Way::AddValidateAndApply:
      done(agent, [&](GLECMA_Outcome * out) {
        return glecma_validate_and_apply(agent, o, added, true, &fresh, nullptr, out, nullptr);
      });
      break;
    case Way::Plain:
      if (store == GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_DELETED) {
        ASSERT_TRUE(del_prop(agent, o, name_key(agent, "m1"))); // the last added: no dictionary
        ASSERT_FALSE(glecma_object_is_dictionary(get(agent, o)));
      }
      else if (store == GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROTOTYPE_CHANGED) {
        ASSERT_EQ(glecma_object_set_prototype(agent, o, new_object(agent), &ok, nullptr), GLECMA_OK);
        ASSERT_TRUE(ok);
      }
      else if (store == GLECMA_CELL_STORE_PROTOTYPE_CHAIN_WATCH_CHANGED) {
        ASSERT_EQ(glecma_object_set_watch_bits(agent, o, m0, GLECMA_WATCH_WRITE, &found, nullptr), GLECMA_OK);
        ASSERT_TRUE(found);
      }
      else {
        FAIL() << "a store this test does not perform: " << glecma_cell_store_name(store);
      }
      break;
    case Way::ReconfigureDefine:
      ASSERT_TRUE(define(agent, o, m0, locked));
      break;
    case Way::ReconfigureToAccessor:
      ASSERT_TRUE(define(agent, o, m0, accessor_desc(GLECMA_NO_HANDLE, GLECMA_NO_HANDLE)));
      break;
    case Way::ReconfigureAccessorPair: {
      // The same attributes and kind, another getter: the pair changes in place.
      GLECMA_Handle getter = new_object(agent);
      ASSERT_TRUE(define(agent, o, name_key(agent, "pair"), accessor_desc(getter, GLECMA_NO_HANDLE)));
      break;
    }
    case Way::ReconfigureOrdinaryDefine:
      done(agent, [&](GLECMA_Outcome * out) {
        return glecma_ordinary_define_own_property(agent, o, m0, &locked, out, nullptr);
      });
      break;
    case Way::Seal:
    case Way::Freeze: {
      GLECMA_IntegrityLevel level = way == Way::Seal ? GLECMA_INTEGRITY_SEALED : GLECMA_INTEGRITY_FROZEN;
      ASSERT_EQ(glecma_object_set_integrity(agent, o, level, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_object_test_integrity(agent, o, level, &ok, nullptr), GLECMA_OK);
      ASSERT_TRUE(ok);
      ASSERT_FALSE(glecma_object_is_dictionary(get(agent, o)));
      break;
    }
    case Way::SealOperation:
    case Way::FreezeOperation: {
      GLECMA_IntegrityLevel level = way == Way::SealOperation ? GLECMA_INTEGRITY_SEALED : GLECMA_INTEGRITY_FROZEN;
      done(agent, [&](GLECMA_Outcome * out) {
        return glecma_op_set_integrity_level(agent, o, level, out, nullptr);
      });
      break;
    }
    case Way::PastThePropertyThreshold: {
      GLECMA_ShapeThresholds t{0, 64, 4};
      ASSERT_EQ(glecma_agent_set_shape_thresholds(agent, &t), GLECMA_OK);
      ASSERT_TRUE(put(agent, o, added, 1)); // the object becomes a dictionary first
      break;
    }
    case Way::DeleteBeforeTheLast:
      ASSERT_TRUE(del_prop(agent, o, m0));
      break;
    case Way::NoTransitionForAnAdd:
      no_transitions(agent);
      ASSERT_TRUE(put(agent, o, added, 1));
      break;
    case Way::NoTransitionForAReconfigure:
      no_transitions(agent);
      ASSERT_TRUE(define(agent, o, m0, locked));
      break;
    case Way::NoTransitionForAPrototype:
      no_transitions(agent);
      ASSERT_EQ(glecma_object_set_prototype(agent, o, new_object(agent), &ok, nullptr), GLECMA_OK);
      ASSERT_TRUE(ok);
      break;
    case Way::NoTransitionForExtensions:
      no_transitions(agent);
      ASSERT_EQ(glecma_object_prevent_extensions(agent, o, nullptr), GLECMA_OK);
      break;
    case Way::NoTransitionForIntegrity:
      no_transitions(agent);
      ASSERT_EQ(glecma_object_set_integrity(agent, o, GLECMA_INTEGRITY_FROZEN, nullptr), GLECMA_OK);
      break;
  }
  if (store == GLECMA_CELL_STORE_PROTOTYPE_CHAIN_DICTIONARY_ENTERED) {
    ASSERT_TRUE(glecma_object_is_dictionary(get(agent, o)));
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
  EXPECT_EQ(per_cell[GLECMA_CELL_ITERATOR_PROTOTYPE_INITIAL], 4);
  EXPECT_EQ(glecma_cell_store_cell(GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_SET), GLECMA_CELL_NO_INDEXED_PROTOTYPE);
  EXPECT_EQ(glecma_cell_store_name(GLECMA_CELL_STORE_COUNT), nullptr);
}

// For every store, by every route that makes it, at every position of a chain
// of four: the cells of the object changed and of every object below it are invalidated and reported
// once each; the cells above are untouched; and the store's count rises by
// exactly the cells it invalidated.
TEST(ProtoCells, EachMutationAtEachPositionInvalidatesExactlyTheCellsAtAndBelowIt) {
  for (int s = 0; s < GLECMA_CELL_STORE_COUNT; s++) {
    auto store = static_cast<GLECMA_CellStore>(s);
    if (glecma_cell_store_cell(store) != GLECMA_CELL_PROTOTYPE_CHAIN) {
      continue; // the indexed cell's stores are the IndexedCells suite's
    }
    for (Way way : ways(store)) {
    for (int at = 0; at < 4; at++) {
      SCOPED_TRACE(testing::Message() << glecma_cell_store_name(store) << " route " << static_cast<int>(way) << " at " << at);
      World w;
      Scope scope(w.agent);
      Recipient r;
      r.install(w.agent);
      std::vector<GLECMA_Handle> chain = make_chain(w.agent);
      prepare(w.agent, way, chain[at]);
      for (GLECMA_Handle o : chain) {
        GLECMA_Handle c = chain_cell(w.agent, o);
        ASSERT_NE(c, GLECMA_NO_HANDLE);
        EXPECT_EQ(glecma_cell_value_kind(w.agent, get(w.agent, c)), GLECMA_CELL_PROTOTYPE_CHAIN);
        r.cells.push_back(c);
        r.reports.push_back(0);
      }
      collect(w);
      uint64_t before = glecma_cell_store_count(store);
      perform(w.agent, store, way, chain[at]);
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

// Sealing what is sealed and freezing what is frozen change no attribute, and
// an object with no named property has none to change: no cell is invalidated.
TEST(ProtoCells, AnIntegrityLevelThatChangesNoNamedPropertyInvalidatesNoCell) {
  for (GLECMA_IntegrityLevel level : {GLECMA_INTEGRITY_SEALED, GLECMA_INTEGRITY_FROZEN}) {
    World w;
    Scope scope(w.agent);
    Recipient r;
    r.install(w.agent);
    std::vector<GLECMA_Handle> chain = make_chain(w.agent);
    ASSERT_EQ(glecma_object_set_integrity(w.agent, chain[1], level, nullptr), GLECMA_OK);
    GLECMA_Handle bare = new_object(w.agent, chain[3]);
    ASSERT_TRUE(put(w.agent, bare, index_key(w.agent, 0), 1));
    std::vector<GLECMA_Handle> objects = chain;
    objects.push_back(bare);
    for (GLECMA_Handle o : objects) {
      r.cells.push_back(chain_cell(w.agent, o));
      r.reports.push_back(0);
    }
    uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_RECONFIGURED);
    ASSERT_EQ(glecma_object_set_integrity(w.agent, chain[1], level, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_object_set_integrity(w.agent, bare, level, nullptr), GLECMA_OK);
    for (size_t i = 0; i < objects.size(); i++) {
      EXPECT_TRUE(glecma_cell_value_valid(w.agent, get(w.agent, r.cells[i]))) << i;
      EXPECT_EQ(r.reports[i], 0) << i;
    }
    EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_PROTOTYPE_CHAIN_PROPERTY_RECONFIGURED), before);
  }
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

// The ways an element comes to be defined (the ELEMENT_DEFINED store): the
// object model's define, the Ordinary internal method and the applying step it
// is built from; plain elements (a vector), others (a map) and accessors.
enum class Defined { Locked, Plain, Accessor, OrdinaryMethod, ValidateAndApply };

// Adds an element at index 5 to the object by one route.
void add_element(GLECMA_Agent * agent, GLECMA_CellStore route, Defined way, GLECMA_Handle o) {
  bool ok = false;
  GLECMA_Handle five = index_key(agent, 5);
  switch (route) {
    case GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED: {
      GLECMA_PropertyDescriptor plain = data_desc(num(agent, 1));
      GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
      ASSERT_EQ(glecma_outcome_prepare(agent, &out, nullptr), GLECMA_OK);
      switch (way) {
        case Defined::Locked:
          ASSERT_TRUE(define(agent, o, five, data_desc(num(agent, 1), false, false, false)));
          break;
        case Defined::Plain:
          ASSERT_TRUE(define(agent, o, five, plain));
          break;
        case Defined::Accessor:
          ASSERT_TRUE(define(agent, o, five, accessor_desc(GLECMA_NO_HANDLE, GLECMA_NO_HANDLE)));
          break;
        case Defined::OrdinaryMethod:
          ASSERT_EQ(glecma_ordinary_define_own_property(agent, o, five, &plain, &out, nullptr), GLECMA_OK);
          ASSERT_EQ(out.completion, GLECMA_DONE);
          break;
        case Defined::ValidateAndApply:
          ASSERT_EQ(glecma_validate_and_apply(agent, o, five, true, &plain, nullptr, &out, nullptr), GLECMA_OK);
          ASSERT_EQ(out.completion, GLECMA_DONE);
          break;
      }
      break;
    }
    case GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_SET:
      ASSERT_TRUE(set_value(agent, o, five, num(agent, 1)));
      break;
    case GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_LAZY_DEFINED:
      ASSERT_EQ(glecma_object_define_lazy(agent, o, five, GLECMA_ATTR_ALL, GLECMA_MATERIALIZER_TEST_DIGITS,
                    glecma_number_from_int32(5), &ok, nullptr),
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
void indexed_route(GLECMA_CellStore route, Defined way = Defined::Locked) {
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
    add_element(w.agent, route, way, target);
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
    // A locked define made it not configurable (so in a map), which stays.
    bool removable = route != GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED || way != Defined::Locked;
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
  for (Defined way : {Defined::Locked, Defined::Plain, Defined::Accessor, Defined::OrdinaryMethod,
           Defined::ValidateAndApply}) {
    SCOPED_TRACE(static_cast<int>(way));
    indexed_route(GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED, way);
  }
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

// Sealing and freezing the global object redefine its properties (clause
// 7.3.15, by [[DefineOwnProperty]]), so the cells of the properties whose
// attributes change are invalidated, in either form of the object; a property
// that already holds the level keeps its cell.
TEST(GlobalCells, SealingOrFreezingTheGlobalObjectInvalidatesTheCellsOfWhatItChanges) {
  for (GLECMA_IntegrityLevel level : {GLECMA_INTEGRITY_SEALED, GLECMA_INTEGRITY_FROZEN}) {
    for (int form = 0; form < 3; form++) {
      SCOPED_TRACE(testing::Message() << "level " << static_cast<int>(level) << " form " << form);
      World w;
      Scope scope(w.agent);
      Globals f(w);
      GLECMA_Agent * a = w.agent;
      GLECMA_Handle v = name_key(a, "v"), u = name_key(a, "u"), held = name_key(a, "held");
      ASSERT_TRUE(put(a, f.g, v, 1));
      ASSERT_TRUE(put(a, f.g, u, 2));
      ASSERT_TRUE(define(a, f.g, held, data_desc(num(a, 3), false, true, false))); // already at both levels
      if (form == 1) {
        ASSERT_TRUE(del_prop(a, f.g, u)); // the last but one: a dictionary
        ASSERT_TRUE(put(a, f.g, u, 2));
        ASSERT_TRUE(del_prop(a, f.g, v));
        ASSERT_TRUE(put(a, f.g, v, 1));
        ASSERT_TRUE(glecma_object_is_dictionary(get(a, f.g)));
      }
      else if (form == 2) {
        GLECMA_ShapeThresholds t{128, 0, 4}; // the level's own step finds no transition
        ASSERT_EQ(glecma_agent_set_shape_thresholds(a, &t), GLECMA_OK);
      }
      GLECMA_Handle cv = f.cell(v), cu = f.cell(u), ch = f.cell(held);
      ASSERT_NE(cv, GLECMA_NO_HANDLE);
      ASSERT_NE(cu, GLECMA_NO_HANDLE);
      ASSERT_NE(ch, GLECMA_NO_HANDLE);
      uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED);
      collect(w);
      ASSERT_EQ(glecma_object_set_integrity(a, f.g, level, nullptr), GLECMA_OK);
      EXPECT_FALSE(f.valid(cv));
      EXPECT_FALSE(f.valid(cu));
      EXPECT_TRUE(f.valid(ch)) << "nothing of this property changed";
      EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED) - before, 2u);
    }
  }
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
  // Every way a value is written over the property: the fast path, the slow
  // one behind it, the Ordinary internal method, and a watched property.
  for (int way = 0; way < 4; way++) {
    SCOPED_TRACE(way);
    GLECMA_Handle k = name_key(a, "way" + std::to_string(way));
    ASSERT_TRUE(put(a, f.g, k, 1));
    if (way == 3) {
      bool found = false;
      ASSERT_EQ(glecma_object_set_watch_bits(a, f.g, k, GLECMA_WATCH_WRITE, &found, nullptr), GLECMA_OK);
      ASSERT_TRUE(found);
    }
    GLECMA_Handle held = f.cell(k);
    ASSERT_NE(held, GLECMA_NO_HANDLE);
    ASSERT_TRUE(f.valid(held));
    uint64_t counted = glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_SET);
    glecma_agent_set_slow_paths_only(a, way == 1 || way == 2);
    if (way == 2) {
      EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_ordinary_set(a, f.g, k, num(a, 2), f.g, o, nullptr); }));
    }
    else {
      EXPECT_TRUE(set_value(a, f.g, k, num(a, 2)));
    }
    glecma_agent_set_slow_paths_only(a, false);
    EXPECT_FALSE(f.valid(held));
    EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_SET) - counted, 1u);
  }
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


/* ---- The iterator prototypes' cell ------------------------------------------------------ */

namespace {

// A realm with its cell held, and the objects and keys the cell names.
struct Iterators {
  World w;
  Scope scope;
  GLECMA_Agent * a;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, held = GLECMA_NO_HANDLE;
  Recipient recipient;
  static constexpr GLECMA_Intrinsic objects[] = {GLECMA_INTRINSIC_ITERATOR_PROTOTYPE,
      GLECMA_INTRINSIC_ASYNC_ITERATOR_PROTOTYPE, GLECMA_INTRINSIC_ITERATOR_HELPER_PROTOTYPE,
      GLECMA_INTRINSIC_WRAP_FOR_VALID_ITERATOR_PROTOTYPE, GLECMA_INTRINSIC_GENERATOR_PROTOTYPE,
      GLECMA_INTRINSIC_ASYNC_GENERATOR_PROTOTYPE};
  static constexpr int kKeys = 5;
  Iterators() : scope(w.agent), a(w.agent) {
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_iterator_cell(a, realm, &held, nullptr), GLECMA_OK);
    EXPECT_TRUE(valid());
    recipient.cells = {held};
    recipient.reports = {0};
    recipient.install(a);
  }
  bool valid() { return glecma_cell_value_valid(a, get(a, held)); }
  GLECMA_Handle object(GLECMA_Intrinsic which) {
    GLECMA_Handle o = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_intrinsic(a, realm, which, &o, nullptr, nullptr), GLECMA_OK);
    return o;
  }
  GLECMA_Handle key(int i) {
    static const char * const names[] = {"next", "return", "throw"};
    if (i < 3) {
      return name_key(a, names[i]);
    }
    GLECMA_Handle symbol = GLECMA_NO_HANDLE, k = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_symbol_well_known(a, i == 3 ? GLECMA_WELL_KNOWN_ITERATOR : GLECMA_WELL_KNOWN_ASYNC_ITERATOR, &symbol,
                  nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_key_from_symbol(a, symbol, &k, nullptr), GLECMA_OK);
    return k;
  }
  bool has(GLECMA_Handle o, GLECMA_Handle k) {
    bool found = false;
    GLECMA_PropertyDescriptor d{};
    EXPECT_EQ(glecma_object_get_own_property(a, o, k, &found, &d, nullptr), GLECMA_OK);
    return found;
  }
  // The store happened once, the cell is spent and its recipient heard of it once; a second store is not one.
  void spent(GLECMA_CellStore store, uint64_t before, const std::string & what) {
    EXPECT_FALSE(valid()) << what;
    EXPECT_EQ(glecma_cell_store_count(store) - before, 1u) << what;
    EXPECT_EQ(recipient.reports[0], 1) << what;
  }
};
constexpr GLECMA_Intrinsic Iterators::objects[];

}  // namespace

// Every key on every object, present or absent: one added in front of an inherited method is found first, and one added
// to an object that had none is found by what inherits from it.
TEST(IteratorCells, DefiningAnIterationMethodInvalidatesTheCell) {
  int present = 0;
  for (GLECMA_Intrinsic which : Iterators::objects) {
    for (int i = 0; i < Iterators::kKeys; i++) {
      Iterators f;
      GLECMA_Handle o = f.object(which), k = f.key(i);
      std::string what = std::string(glecma_intrinsic_name(which)) + " key " + std::to_string(i);
      present += f.has(o, k) ? 1 : 0;
      uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_DEFINED);
      ASSERT_TRUE(put(f.a, o, k, 1)) << what;
      f.spent(GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_DEFINED, before, what);
      ASSERT_TRUE(put(f.a, o, k, 2)) << what;
      EXPECT_EQ(f.recipient.reports[0], 1) << what << ": a spent cell is not reported again";
    }
  }
  // next, return and throw of the two generator prototypes, next and return of the helper and wrapper prototypes, and
  // the @@iterator and @@asyncIterator of the two roots.
  EXPECT_EQ(present, 12);
}

TEST(IteratorCells, DeletingAnIterationMethodInvalidatesTheCell) {
  int deleted_count = 0;
  for (GLECMA_Intrinsic which : Iterators::objects) {
    for (int i = 0; i < Iterators::kKeys; i++) {
      Iterators f;
      GLECMA_Handle o = f.object(which), k = f.key(i);
      std::string what = std::string(glecma_intrinsic_name(which)) + " key " + std::to_string(i);
      const bool there = f.has(o, k);
      uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_DELETED);
      bool deleted = false;
      ASSERT_EQ(glecma_object_delete(f.a, o, k, &deleted, nullptr), GLECMA_OK) << what;
      EXPECT_TRUE(deleted) << what;
      if (there) {
        deleted_count++;
        f.spent(GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_DELETED, before, what);
      } else {
        EXPECT_TRUE(f.valid()) << what << ": nothing was deleted";
      }
    }
  }
  EXPECT_EQ(deleted_count, 12);
}

TEST(IteratorCells, WritingAnIterationMethodInvalidatesTheCell) {
  for (bool general : {false, true}) {
    Iterators f;
    GLECMA_Handle o = f.object(GLECMA_INTRINSIC_GENERATOR_PROTOTYPE);
    uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_SET);
    // A write of an instance does not reach the prototype.
    GLECMA_Handle instance = new_object(f.a, o);
    ASSERT_TRUE(put(f.a, instance, f.key(0), 1));
    EXPECT_TRUE(f.valid());
    glecma_agent_set_slow_paths_only(f.a, general);
    ASSERT_TRUE(set_value(f.a, o, f.key(0), num(f.a, 2)));
    glecma_agent_set_slow_paths_only(f.a, false);
    f.spent(GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_SET, before, general ? "general" : "fast");
  }
}

TEST(IteratorCells, ChangingAPrototypesPrototypeInvalidatesTheCell) {
  for (GLECMA_Intrinsic which : Iterators::objects) {
    Iterators f;
    GLECMA_Handle o = f.object(which), other = new_object(f.a);
    uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED);
    bool ok = false;
    // Another object's prototype is no business of the cell's.
    ASSERT_EQ(glecma_object_set_prototype(f.a, other, o, &ok, nullptr), GLECMA_OK);
    EXPECT_TRUE(f.valid());
    ASSERT_EQ(glecma_object_set_prototype(f.a, o, new_object(f.a), &ok, nullptr), GLECMA_OK);
    f.spent(GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED, before, glecma_intrinsic_name(which));
  }
}

// A property of another name, a read, a collection and another realm's prototypes leave it; so does a global binding's
// cell under one of its keys, which is a cell of its own kind on the same list.
TEST(IteratorCells, WhatTheCellDoesNotNameLeavesItValid) {
  Iterators f;
  GLECMA_Handle root = f.object(GLECMA_INTRINSIC_ITERATOR_PROTOTYPE), next = f.key(0);
  ASSERT_TRUE(put(f.a, root, name_key(f.a, "extra"), 1));
  ASSERT_TRUE(set_value(f.a, root, name_key(f.a, "extra"), num(f.a, 2)));
  bool deleted = false;
  ASSERT_EQ(glecma_object_delete(f.a, root, name_key(f.a, "map"), &deleted, nullptr), GLECMA_OK);
  EXPECT_TRUE(f.has(f.object(GLECMA_INTRINSIC_GENERATOR_PROTOTYPE), next));
  collect(f.w);
  EXPECT_TRUE(f.valid());

  GLECMA_Handle second = GLECMA_NO_HANDLE, theirs = GLECMA_NO_HANDLE, o = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_create(f.a, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_iterator_cell(f.a, second, &theirs, nullptr), GLECMA_OK);
  EXPECT_NE(get(f.a, theirs), get(f.a, f.held)) << "each realm has its own";
  ASSERT_EQ(glecma_realm_intrinsic(f.a, second, GLECMA_INTRINSIC_ITERATOR_PROTOTYPE, &o, nullptr, nullptr), GLECMA_OK);
  ASSERT_TRUE(put(f.a, o, next, 1));
  EXPECT_FALSE(glecma_cell_value_valid(f.a, get(f.a, theirs)));
  EXPECT_TRUE(f.valid());

  GLECMA_Handle binding = GLECMA_NO_HANDLE, again = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_global_property_cell(f.a, root, next, &binding, nullptr), GLECMA_OK);
  EXPECT_NE(get(f.a, binding), get(f.a, f.held)) << "the cell of one kind is not handed out as the other's";
  ASSERT_EQ(glecma_global_property_cell(f.a, root, next, &again, nullptr), GLECMA_OK);
  EXPECT_EQ(get(f.a, again), get(f.a, binding));
  uint64_t ours = glecma_cell_store_count(GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_DEFINED);
  uint64_t global = glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED);
  ASSERT_TRUE(put(f.a, root, next, 1));
  EXPECT_FALSE(f.valid());
  EXPECT_FALSE(glecma_cell_value_valid(f.a, get(f.a, binding)));
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_ITERATOR_PROTOTYPE_INITIAL_PROPERTY_DEFINED) - ours, 1u);
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_DEFINED) - global, 1u);
}

/* ---- The cells of the Promise group ----------------------------------------------------- */

namespace {

// A realm with both cells held, and the properties each names.
struct Promises {
  enum Which { PROTOTYPE = 0, SPECIES = 1 };
  struct Named {
    Which which;
    GLECMA_Intrinsic object;
    const char * key; // "@species" and "@tag" for the two symbols
  };
  static const std::vector<Named> & named() {
    static const std::vector<Named> rows = {
        {PROTOTYPE, GLECMA_INTRINSIC_PROMISE_PROTOTYPE, "then"},
        {PROTOTYPE, GLECMA_INTRINSIC_PROMISE_PROTOTYPE, "catch"},
        {PROTOTYPE, GLECMA_INTRINSIC_PROMISE_PROTOTYPE, "finally"},
        {PROTOTYPE, GLECMA_INTRINSIC_PROMISE_PROTOTYPE, "constructor"},
        {PROTOTYPE, GLECMA_INTRINSIC_PROMISE_PROTOTYPE, "@tag"},
        {SPECIES, GLECMA_INTRINSIC_PROMISE_PROTOTYPE, "constructor"},
        {SPECIES, GLECMA_INTRINSIC_PROMISE, "@species"},
        {SPECIES, GLECMA_INTRINSIC_PROMISE, "resolve"},
    };
    return rows;
  }
  World w;
  Scope scope;
  GLECMA_Agent * a;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, held[2] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  Recipient recipient;
  Promises() : scope(w.agent), a(w.agent) {
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_promise_prototype_cell(a, realm, &held[PROTOTYPE], nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_promise_species_cell(a, realm, &held[SPECIES], nullptr), GLECMA_OK);
    EXPECT_TRUE(valid(PROTOTYPE));
    EXPECT_TRUE(valid(SPECIES));
    recipient.cells = {held[0], held[1]};
    recipient.reports = {0, 0};
    recipient.install(a);
  }
  bool valid(Which which) { return glecma_cell_value_valid(a, get(a, held[which])); }
  GLECMA_Handle object(GLECMA_Intrinsic which) {
    GLECMA_Handle o = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_intrinsic(a, realm, which, &o, nullptr, nullptr), GLECMA_OK);
    return o;
  }
  GLECMA_Handle key(const std::string & name) {
    if (name[0] != '@') {
      return name_key(a, name);
    }
    GLECMA_Handle symbol = GLECMA_NO_HANDLE, k = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_symbol_well_known(a, name == "@tag" ? GLECMA_WELL_KNOWN_TO_STRING_TAG : GLECMA_WELL_KNOWN_SPECIES,
                  &symbol, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_key_from_symbol(a, symbol, &k, nullptr), GLECMA_OK);
    return k;
  }
  // Whether another row names the same property for the other cell.
  static bool shared(const Named & n) { return std::string(n.key) == "constructor"; }
  // The one cell was spent by the store, once, and the other only if it names the same property.
  void check(const Named & n, const uint64_t (&before)[2], const GLECMA_CellStore (&stores)[2], const std::string & what) {
    const Which other = n.which == PROTOTYPE ? SPECIES : PROTOTYPE;
    EXPECT_FALSE(valid(n.which)) << what;
    EXPECT_EQ(valid(other), !shared(n)) << what;
    EXPECT_EQ(glecma_cell_store_count(stores[n.which]) - before[n.which], 1u) << what;
    EXPECT_EQ(glecma_cell_store_count(stores[other]) - before[other], shared(n) ? 1u : 0u) << what;
    EXPECT_EQ(recipient.reports[n.which], 1) << what;
  }
};

}  // namespace

TEST(PromiseCells, DefiningANamedPropertyInvalidatesTheCell) {
  const GLECMA_CellStore stores[2] = {GLECMA_CELL_STORE_PROMISE_PROTOTYPE_INITIAL_PROPERTY_DEFINED,
      GLECMA_CELL_STORE_PROMISE_SPECIES_PROPERTY_DEFINED};
  for (const auto & n : Promises::named()) {
    Promises f;
    const uint64_t before[2] = {glecma_cell_store_count(stores[0]), glecma_cell_store_count(stores[1])};
    ASSERT_TRUE(put(f.a, f.object(n.object), f.key(n.key), 1)) << n.key;
    f.check(n, before, stores, n.key);
  }
}

// An accessor given another function keeps its attributes and its pair: only the function in the pair changes.
TEST(PromiseCells, AnotherFunctionInANamedAccessorInvalidatesTheCell) {
  for (uint32_t field : {GLECMA_DESC_GET, GLECMA_DESC_SET}) {
    Promises f;
    GLECMA_Handle ctor = f.object(GLECMA_INTRINSIC_PROMISE), key = f.key("@species");
    GLECMA_PropertyDescriptor d = {};
    bool present = false, ok = false;
    ASSERT_EQ(glecma_object_get_own_property(f.a, ctor, key, &present, &d, nullptr), GLECMA_OK);
    ASSERT_TRUE(present && (d.fields & GLECMA_DESC_GET) != 0);
    d.fields = GLECMA_DESC_GET;
    ASSERT_EQ(glecma_object_define_own_property(f.a, ctor, key, &d, &ok, nullptr), GLECMA_OK);
    EXPECT_TRUE(ok && f.valid(Promises::SPECIES)) << "the function it has already changes nothing";
    GLECMA_PropertyDescriptor other = {};
    other.fields = field;
    (field == GLECMA_DESC_GET ? other.get : other.set) = f.object(GLECMA_INTRINSIC_PROMISE);
    const uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_PROMISE_SPECIES_PROPERTY_DEFINED);
    ASSERT_EQ(glecma_object_define_own_property(f.a, ctor, key, &other, &ok, nullptr), GLECMA_OK);
    EXPECT_TRUE(ok);
    EXPECT_FALSE(f.valid(Promises::SPECIES)) << field;
    EXPECT_TRUE(f.valid(Promises::PROTOTYPE)) << field;
    EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_PROMISE_SPECIES_PROPERTY_DEFINED) - before, 1u) << field;
  }
}

TEST(PromiseCells, DeletingANamedPropertyInvalidatesTheCell) {
  const GLECMA_CellStore stores[2] = {GLECMA_CELL_STORE_PROMISE_PROTOTYPE_INITIAL_PROPERTY_DELETED,
      GLECMA_CELL_STORE_PROMISE_SPECIES_PROPERTY_DELETED};
  for (const auto & n : Promises::named()) {
    Promises f;
    const uint64_t before[2] = {glecma_cell_store_count(stores[0]), glecma_cell_store_count(stores[1])};
    bool deleted = false;
    ASSERT_EQ(glecma_object_delete(f.a, f.object(n.object), f.key(n.key), &deleted, nullptr), GLECMA_OK) << n.key;
    ASSERT_TRUE(deleted) << n.key;
    f.check(n, before, stores, n.key);
  }
}

TEST(PromiseCells, WritingANamedPropertyInvalidatesTheCell) {
  const GLECMA_CellStore stores[2] = {GLECMA_CELL_STORE_PROMISE_PROTOTYPE_INITIAL_PROPERTY_SET,
      GLECMA_CELL_STORE_PROMISE_SPECIES_PROPERTY_SET};
  for (const auto & n : Promises::named()) {
    if (n.key[0] == '@') {
      continue; // @@toStringTag is not writable and @@species has no setter: a write of either is refused
    }
    for (bool general : {false, true}) {
      Promises f;
      const uint64_t before[2] = {glecma_cell_store_count(stores[0]), glecma_cell_store_count(stores[1])};
      glecma_agent_set_slow_paths_only(f.a, general);
      ASSERT_TRUE(set_value(f.a, f.object(n.object), f.key(n.key), num(f.a, 2))) << n.key;
      glecma_agent_set_slow_paths_only(f.a, false);
      f.check(n, before, stores, std::string(n.key) + (general ? " general" : " fast"));
    }
  }
}

TEST(PromiseCells, ChangingThePrototypeOfPromisePrototypeInvalidatesItsCellOnly) {
  Promises f;
  const uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_PROMISE_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED);
  bool ok = false;
  // The constructor's prototype is named by neither.
  ASSERT_EQ(glecma_object_set_prototype(f.a, f.object(GLECMA_INTRINSIC_PROMISE), new_object(f.a), &ok, nullptr), GLECMA_OK);
  EXPECT_TRUE(f.valid(Promises::PROTOTYPE));
  EXPECT_TRUE(f.valid(Promises::SPECIES));
  ASSERT_EQ(glecma_object_set_prototype(f.a, f.object(GLECMA_INTRINSIC_PROMISE_PROTOTYPE), new_object(f.a), &ok, nullptr),
      GLECMA_OK);
  EXPECT_FALSE(f.valid(Promises::PROTOTYPE));
  EXPECT_TRUE(f.valid(Promises::SPECIES));
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_PROMISE_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED) - before, 1u);
}

// A property of another name, an instance's own `then` and `constructor`, a collection and another realm leave both.
TEST(PromiseCells, WhatTheCellsDoNotNameLeavesThemValid) {
  Promises f;
  GLECMA_Handle proto = f.object(GLECMA_INTRINSIC_PROMISE_PROTOTYPE), ctor = f.object(GLECMA_INTRINSIC_PROMISE);
  GLECMA_Handle instance = new_object(f.a, proto), second = GLECMA_NO_HANDLE, o = GLECMA_NO_HANDLE;
  ASSERT_TRUE(put(f.a, proto, name_key(f.a, "extra"), 1));
  ASSERT_TRUE(put(f.a, ctor, name_key(f.a, "all"), 1));
  ASSERT_TRUE(put(f.a, instance, name_key(f.a, "then"), 1));
  ASSERT_TRUE(put(f.a, instance, name_key(f.a, "constructor"), 1));
  ASSERT_EQ(glecma_realm_create(f.a, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_intrinsic(f.a, second, GLECMA_INTRINSIC_PROMISE_PROTOTYPE, &o, nullptr, nullptr), GLECMA_OK);
  ASSERT_TRUE(put(f.a, o, name_key(f.a, "constructor"), 1));
  collect(f.w);
  EXPECT_TRUE(f.valid(Promises::PROTOTYPE));
  EXPECT_TRUE(f.valid(Promises::SPECIES));
}

/* ---- The cells of String ----------------------------------------------------------------- */

namespace {

// A realm with both cells held, and the properties each names: of String.prototype every one the tables gave it that can
// change, read from the tables, so that a row added to them is covered.
struct Strings {
  enum Which { PROTOTYPE = 0, ITERATOR = 1 };
  struct Named {
    GLECMA_Intrinsic object;
    std::string key;
    bool cells[2];
  };
  static std::vector<Named> named() {
    std::vector<Named> out;
    for (size_t i = 0; i < glecma_builtin_row_count; i++) {
      const GLECMA_PropertyRow & row = glecma_builtin_rows[i];
      if (row.type != GLECMA_ROW_OBJECT && row.owner == GLECMA_INTRINSIC_STRING_PROTOTYPE && row.attrs != 0) {
        out.push_back({GLECMA_INTRINSIC_STRING_PROTOTYPE, row.key, {true, std::string(row.key) == "@@iterator"}});
      }
    }
    EXPECT_GE(out.size(), 48u);
    out.push_back({GLECMA_INTRINSIC_STRING_ITERATOR_PROTOTYPE, "next", {false, true}});
    return out;
  }
  World w;
  Scope scope;
  GLECMA_Agent * a;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, held[2] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  Recipient recipient;
  Strings() : scope(w.agent), a(w.agent) {
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_string_prototype_cell(a, realm, &held[PROTOTYPE], nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_string_iterator_cell(a, realm, &held[ITERATOR], nullptr), GLECMA_OK);
    EXPECT_TRUE(valid(PROTOTYPE));
    EXPECT_TRUE(valid(ITERATOR));
    recipient.cells = {held[0], held[1]};
    recipient.reports = {0, 0};
    recipient.install(a);
  }
  bool valid(Which which) { return glecma_cell_value_valid(a, get(a, held[which])); }
  GLECMA_Handle object(GLECMA_Intrinsic which) {
    GLECMA_Handle o = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_intrinsic(a, realm, which, &o, nullptr, nullptr), GLECMA_OK);
    return o;
  }
  GLECMA_Handle key(const std::string & name) {
    GLECMA_Handle k = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_builtin_key(a, name.c_str(), &k, nullptr), GLECMA_OK);
    return k;
  }
  void check(const Named & n, const uint64_t (&before)[2], const GLECMA_CellStore (&stores)[2], const std::string & what) {
    for (int i = 0; i < 2; i++) {
      EXPECT_EQ(valid(static_cast<Which>(i)), !n.cells[i]) << what << " cell " << i;
      EXPECT_EQ(glecma_cell_store_count(stores[i]) - before[i], n.cells[i] ? 1u : 0u) << what << " cell " << i;
      EXPECT_EQ(recipient.reports[i], n.cells[i] ? 1 : 0) << what << " cell " << i;
    }
  }
};

}  // namespace

TEST(StringCells, DefiningANamedPropertyInvalidatesTheCell) {
  const GLECMA_CellStore stores[2] = {
      GLECMA_CELL_STORE_STRING_PROTOTYPE_INITIAL_PROPERTY_DEFINED, GLECMA_CELL_STORE_STRING_ITERATOR_INITIAL_PROPERTY_DEFINED};
  for (const auto & n : Strings::named()) {
    Strings f;
    const uint64_t before[2] = {glecma_cell_store_count(stores[0]), glecma_cell_store_count(stores[1])};
    ASSERT_TRUE(put(f.a, f.object(n.object), f.key(n.key), 1)) << n.key;
    f.check(n, before, stores, n.key);
  }
}

TEST(StringCells, DeletingANamedPropertyInvalidatesTheCell) {
  const GLECMA_CellStore stores[2] = {
      GLECMA_CELL_STORE_STRING_PROTOTYPE_INITIAL_PROPERTY_DELETED, GLECMA_CELL_STORE_STRING_ITERATOR_INITIAL_PROPERTY_DELETED};
  for (const auto & n : Strings::named()) {
    Strings f;
    const uint64_t before[2] = {glecma_cell_store_count(stores[0]), glecma_cell_store_count(stores[1])};
    bool deleted = false;
    ASSERT_EQ(glecma_object_delete(f.a, f.object(n.object), f.key(n.key), &deleted, nullptr), GLECMA_OK) << n.key;
    ASSERT_TRUE(deleted) << n.key;
    f.check(n, before, stores, n.key);
  }
}

TEST(StringCells, WritingANamedPropertyInvalidatesTheCell) {
  for (const auto & n : Strings::named()) {
    // String.prototype is a String object, whose [[Set]] ends in [[DefineOwnProperty]].
    const GLECMA_CellStore stores[2] = {GLECMA_CELL_STORE_STRING_PROTOTYPE_INITIAL_PROPERTY_DEFINED,
        n.cells[Strings::PROTOTYPE] ? GLECMA_CELL_STORE_STRING_ITERATOR_INITIAL_PROPERTY_DEFINED
                                    : GLECMA_CELL_STORE_STRING_ITERATOR_INITIAL_PROPERTY_SET};
    for (bool general : {false, true}) {
      Strings f;
      const uint64_t before[2] = {glecma_cell_store_count(stores[0]), glecma_cell_store_count(stores[1])};
      glecma_agent_set_slow_paths_only(f.a, general);
      ASSERT_TRUE(set_value(f.a, f.object(n.object), f.key(n.key), num(f.a, 2))) << n.key;
      glecma_agent_set_slow_paths_only(f.a, false);
      f.check(n, before, stores, n.key + (general ? " general" : " fast"));
    }
  }
}

TEST(StringCells, ChangingThePrototypeOfStringPrototypeInvalidatesItsCellOnly) {
  Strings f;
  const uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_STRING_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED);
  bool ok = false;
  ASSERT_EQ(glecma_object_set_prototype(f.a, f.object(GLECMA_INTRINSIC_STRING_PROTOTYPE), new_object(f.a), &ok, nullptr),
      GLECMA_OK);
  ASSERT_TRUE(ok);
  EXPECT_FALSE(f.valid(Strings::PROTOTYPE));
  EXPECT_TRUE(f.valid(Strings::ITERATOR));
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_STRING_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED) - before, 1u);
}

// A property of another name, one of the constructor or of a String object, a collection and another realm leave both.
TEST(StringCells, WhatTheCellsDoNotNameLeavesThemValid) {
  Strings f;
  GLECMA_Handle proto = f.object(GLECMA_INTRINSIC_STRING_PROTOTYPE), second = GLECMA_NO_HANDLE, o = GLECMA_NO_HANDLE;
  ASSERT_TRUE(put(f.a, proto, name_key(f.a, "extra"), 1));
  ASSERT_TRUE(put(f.a, f.object(GLECMA_INTRINSIC_STRING), name_key(f.a, "raw"), 1));
  ASSERT_TRUE(put(f.a, new_object(f.a, proto), name_key(f.a, "indexOf"), 1));
  ASSERT_EQ(glecma_realm_create(f.a, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_intrinsic(f.a, second, GLECMA_INTRINSIC_STRING_PROTOTYPE, &o, nullptr, nullptr), GLECMA_OK);
  ASSERT_TRUE(put(f.a, o, name_key(f.a, "indexOf"), 1));
  collect(f.w);
  EXPECT_TRUE(f.valid(Strings::PROTOTYPE));
  EXPECT_TRUE(f.valid(Strings::ITERATOR));
}

/* ---- The cells of RegExp ------------------------------------------------------------------ */

namespace {

// The three cells of a realm's RegExp, and which of them each named property is in.
struct RegExps {
  enum Which { PROTOTYPE = 0, SPECIES = 1, ITERATOR = 2 };
  struct Named {
    GLECMA_Intrinsic object;
    std::string key;
    int cell[2]; // the cells that name the property, or -1
  };
  static std::vector<Named> named() {
    std::vector<Named> out;
    for (size_t i = 0; i < glecma_builtin_row_count; i++) {
      const GLECMA_PropertyRow & row = glecma_builtin_rows[i];
      if (row.type == GLECMA_ROW_OBJECT || row.owner != GLECMA_INTRINSIC_REG_EXP_PROTOTYPE || row.attrs == 0 ||
          (row.type != GLECMA_ROW_VALUE && row.role == GLECMA_ROLE_SETTER)) {
        continue;
      }
      out.push_back({GLECMA_INTRINSIC_REG_EXP_PROTOTYPE, row.key, {PROTOTYPE, std::string(row.key) == "constructor" ? SPECIES : -1}});
    }
    EXPECT_GE(out.size(), 19u);
    out.push_back({GLECMA_INTRINSIC_REG_EXP, "@@species", {SPECIES, -1}});
    out.push_back({GLECMA_INTRINSIC_REG_EXP_STRING_ITERATOR_PROTOTYPE, "next", {ITERATOR, -1}});
    return out;
  }
  World w;
  Scope scope;
  GLECMA_Agent * a;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, held[3] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  Recipient recipient;
  RegExps() : scope(w.agent), a(w.agent) {
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_regexp_prototype_cell(a, realm, &held[PROTOTYPE], nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_regexp_species_cell(a, realm, &held[SPECIES], nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_regexp_string_iterator_cell(a, realm, &held[ITERATOR], nullptr), GLECMA_OK);
    for (int i = 0; i < 3; i++) {
      EXPECT_TRUE(valid(i)) << i;
    }
    recipient.cells = {held[0], held[1], held[2]};
    recipient.reports = {0, 0, 0};
    recipient.install(a);
  }
  bool valid(int which) { return glecma_cell_value_valid(a, get(a, held[which])); }
  GLECMA_Handle object(GLECMA_Intrinsic which) {
    GLECMA_Handle o = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_intrinsic(a, realm, which, &o, nullptr, nullptr), GLECMA_OK);
    return o;
  }
  GLECMA_Handle key(const std::string & name) {
    GLECMA_Handle k = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_builtin_key(a, name.c_str(), &k, nullptr), GLECMA_OK);
    return k;
  }
  void check(const Named & n, const std::string & what) {
    for (int i = 0; i < 3; i++) {
      const bool in = n.cell[0] == i || n.cell[1] == i;
      EXPECT_EQ(valid(i), !in) << what << " cell " << i;
      EXPECT_EQ(recipient.reports[i], in ? 1 : 0) << what << " cell " << i;
    }
  }
};

}  // namespace

TEST(RegExpCells, DefiningANamedPropertyInvalidatesTheCells) {
  for (const auto & n : RegExps::named()) {
    RegExps f;
    ASSERT_TRUE(put(f.a, f.object(n.object), f.key(n.key), 1)) << n.key;
    f.check(n, n.key);
  }
}

TEST(RegExpCells, DeletingANamedPropertyInvalidatesTheCells) {
  for (const auto & n : RegExps::named()) {
    RegExps f;
    bool deleted = false;
    ASSERT_EQ(glecma_object_delete(f.a, f.object(n.object), f.key(n.key), &deleted, nullptr), GLECMA_OK) << n.key;
    ASSERT_TRUE(deleted) << n.key;
    f.check(n, n.key);
  }
}

// A [[Set]] writes the data properties; an accessor with no setter is not changed by one.
TEST(RegExpCells, WritingANamedPropertyInvalidatesTheCells) {
  const std::vector<std::string> data = {"constructor", "exec", "compile", "test", "toString", "@@match", "@@matchAll", "@@replace",
      "@@search", "@@split", "next"};
  size_t written = 0;
  for (const auto & n : RegExps::named()) {
    if (std::find(data.begin(), data.end(), n.key) == data.end()) {
      continue;
    }
    written++;
    for (bool general : {false, true}) {
      RegExps f;
      glecma_agent_set_slow_paths_only(f.a, general);
      ASSERT_TRUE(set_value(f.a, f.object(n.object), f.key(n.key), num(f.a, 2))) << n.key;
      glecma_agent_set_slow_paths_only(f.a, false);
      f.check(n, n.key + (general ? " general" : " fast"));
    }
  }
  EXPECT_EQ(written, data.size());
}

TEST(RegExpCells, WhatTheCellsDoNotNameLeavesThemValid) {
  RegExps f;
  GLECMA_Handle proto = f.object(GLECMA_INTRINSIC_REG_EXP_PROTOTYPE);
  ASSERT_TRUE(put(f.a, proto, name_key(f.a, "extra"), 1));
  ASSERT_TRUE(put(f.a, f.object(GLECMA_INTRINSIC_REG_EXP), name_key(f.a, "extra"), 1));
  ASSERT_TRUE(put(f.a, new_object(f.a, proto), name_key(f.a, "exec"), 1));
  collect(f.w);
  for (int i = 0; i < 3; i++) {
    EXPECT_TRUE(f.valid(i)) << i;
  }
}

/* ---- The cells of Array ------------------------------------------------------------------- */

namespace {

// A realm with the three cells held, and the properties each names; those of Array.prototype are read from the tables.
struct Arrays {
  enum Which { PROTOTYPE = 0, SPECIES = 1, ITERATOR = 2, COUNT = 3 };
  struct Named {
    GLECMA_Intrinsic object;
    std::string key;
    bool cells[COUNT];
  };
  static std::vector<Named> named() {
    std::vector<Named> out;
    for (size_t i = 0; i < glecma_builtin_row_count; i++) {
      const GLECMA_PropertyRow & row = glecma_builtin_rows[i];
      if (row.type != GLECMA_ROW_OBJECT && row.owner == GLECMA_INTRINSIC_ARRAY_PROTOTYPE && row.attrs != 0) {
        const std::string key = row.key;
        out.push_back({GLECMA_INTRINSIC_ARRAY_PROTOTYPE, key,
            {true, key == "constructor", key == "@@iterator" || key == "values" || key == "keys" || key == "entries"}});
      }
    }
    EXPECT_EQ(out.size(), 42u) << "length, constructor, the 38 methods, @@iterator and @@unscopables";
    out.push_back({GLECMA_INTRINSIC_ARRAY, "@@species", {false, true, false}});
    out.push_back({GLECMA_INTRINSIC_ARRAY_ITERATOR_PROTOTYPE, "next", {false, false, true}});
    return out;
  }
  World w;
  Scope scope;
  GLECMA_Agent * a;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, held[COUNT] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  Recipient recipient;
  Arrays() : scope(w.agent), a(w.agent) {
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_array_prototype_cell(a, realm, &held[PROTOTYPE], nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_array_species_cell(a, realm, &held[SPECIES], nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_array_iterator_cell(a, realm, &held[ITERATOR], nullptr), GLECMA_OK);
    for (int i = 0; i < COUNT; i++) {
      EXPECT_TRUE(valid(i)) << i;
    }
    recipient.cells = {held[0], held[1], held[2]};
    recipient.reports = {0, 0, 0};
    recipient.install(a);
  }
  bool valid(int which) { return glecma_cell_value_valid(a, get(a, held[which])); }
  GLECMA_Handle object(GLECMA_Intrinsic which) {
    GLECMA_Handle o = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_intrinsic(a, realm, which, &o, nullptr, nullptr), GLECMA_OK);
    return o;
  }
  GLECMA_Handle key(const std::string & name) {
    GLECMA_Handle k = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_builtin_key(a, name.c_str(), &k, nullptr), GLECMA_OK);
    return k;
  }
  void check(const Named & n, const std::vector<uint64_t> & before, const GLECMA_CellStore (&stores)[COUNT],
      const std::string & what) {
    for (int i = 0; i < COUNT; i++) {
      EXPECT_EQ(valid(i), !n.cells[i]) << what << " cell " << i;
      EXPECT_EQ(glecma_cell_store_count(stores[i]) - before[static_cast<size_t>(i)], n.cells[i] ? 1u : 0u) << what << " cell " << i;
      EXPECT_EQ(recipient.reports[static_cast<size_t>(i)], n.cells[i] ? 1 : 0) << what << " cell " << i;
    }
  }
  static std::vector<uint64_t> counts(const GLECMA_CellStore (&stores)[COUNT]) {
    return {glecma_cell_store_count(stores[0]), glecma_cell_store_count(stores[1]), glecma_cell_store_count(stores[2])};
  }
};

const GLECMA_CellStore array_defined[3] = {GLECMA_CELL_STORE_ARRAY_PROTOTYPE_INITIAL_PROPERTY_DEFINED,
    GLECMA_CELL_STORE_ARRAY_SPECIES_PROPERTY_DEFINED, GLECMA_CELL_STORE_ARRAY_ITERATOR_INITIAL_PROPERTY_DEFINED};

}  // namespace

TEST(ArrayCells, DefiningANamedPropertyInvalidatesTheCells) {
  for (const auto & n : Arrays::named()) {
    if (n.key == "length") {
      continue; // an array refuses it an enumerable definition; the write below is one it takes
    }
    Arrays f;
    const auto before = Arrays::counts(array_defined);
    ASSERT_TRUE(put(f.a, f.object(n.object), f.key(n.key), 1)) << n.key;
    f.check(n, before, array_defined, n.key);
  }
}

TEST(ArrayCells, DeletingANamedPropertyInvalidatesTheCells) {
  const GLECMA_CellStore stores[3] = {GLECMA_CELL_STORE_ARRAY_PROTOTYPE_INITIAL_PROPERTY_DELETED,
      GLECMA_CELL_STORE_ARRAY_SPECIES_PROPERTY_DELETED, GLECMA_CELL_STORE_ARRAY_ITERATOR_INITIAL_PROPERTY_DELETED};
  for (auto n : Arrays::named()) {
    Arrays f;
    const auto before = Arrays::counts(stores);
    bool deleted = false;
    ASSERT_EQ(glecma_object_delete(f.a, f.object(n.object), f.key(n.key), &deleted, nullptr), GLECMA_OK) << n.key;
    ASSERT_EQ(deleted, n.key != "length") << n.key;
    if (!deleted) {
      n.cells[Arrays::PROTOTYPE] = false; // a delete that is refused changes nothing
    }
    f.check(n, before, stores, n.key);
  }
}

TEST(ArrayCells, WritingANamedPropertyInvalidatesTheCells) {
  for (auto n : Arrays::named()) {
    if (n.key == "@@species" || n.key == "@@unscopables") {
      continue; // an accessor with no setter, and a property that is not writable
    }
    // Array.prototype is an array, whose [[Set]] ends in [[DefineOwnProperty]].
    const GLECMA_CellStore stores[3] = {array_defined[0], array_defined[1],
        n.cells[Arrays::PROTOTYPE] ? array_defined[2] : GLECMA_CELL_STORE_ARRAY_ITERATOR_INITIAL_PROPERTY_SET};
    for (bool general : {false, true}) {
      Arrays f;
      const auto before = Arrays::counts(stores);
      glecma_agent_set_slow_paths_only(f.a, general);
      ASSERT_TRUE(set_value(f.a, f.object(n.object), f.key(n.key), num(f.a, 2))) << n.key;
      glecma_agent_set_slow_paths_only(f.a, false);
      f.check(n, before, stores, n.key + (general ? " general" : " fast"));
    }
  }
}

TEST(ArrayCells, ChangingThePrototypeOfArrayPrototypeInvalidatesItsCellOnly) {
  Arrays f;
  const uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_ARRAY_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED);
  bool ok = false;
  ASSERT_EQ(glecma_object_set_prototype(f.a, f.object(GLECMA_INTRINSIC_ARRAY_PROTOTYPE), new_object(f.a), &ok, nullptr), GLECMA_OK);
  ASSERT_TRUE(ok);
  EXPECT_FALSE(f.valid(Arrays::PROTOTYPE));
  EXPECT_TRUE(f.valid(Arrays::SPECIES));
  EXPECT_TRUE(f.valid(Arrays::ITERATOR));
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_ARRAY_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED) - before, 1u);
}

// An element of Array.prototype changes its length, whatever way it is added.
TEST(ArrayCells, AnElementOfArrayPrototypeInvalidatesItsCell) {
  for (int way = 0; way < 3; way++) { // a definition, a write, and a write by the general path
    Arrays f;
    GLECMA_Handle proto = f.object(GLECMA_INTRINSIC_ARRAY_PROTOTYPE), first = index_key(f.a, 0);
    glecma_agent_set_slow_paths_only(f.a, way == 2);
    if (way == 0) { // the array's own [[DefineOwnProperty]]: `put` is OrdinaryDefineOwnProperty, which knows no `length`
      const GLECMA_PropertyDescriptor d = data_desc(num(f.a, 1));
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      ASSERT_EQ(glecma_outcome_prepare(f.a, &o, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_obj_define_own_property(f.a, proto, first, &d, &o, nullptr), GLECMA_OK);
      ASSERT_TRUE(o.completion == GLECMA_DONE && o.boolean);
    } else {
      ASSERT_TRUE(set_value(f.a, proto, first, num(f.a, 1))) << way;
    }
    glecma_agent_set_slow_paths_only(f.a, false);
    ASSERT_EQ(glecma_number_value(get_value(f.a, proto, f.key("length"))), 1.0) << way;
    EXPECT_FALSE(f.valid(Arrays::PROTOTYPE)) << way;
    EXPECT_TRUE(f.valid(Arrays::SPECIES)) << way;
    EXPECT_TRUE(f.valid(Arrays::ITERATOR)) << way;
  }
}

// A property of another name, one of the constructor or of an array, a collection and another realm leave all three.
TEST(ArrayCells, WhatTheCellsDoNotNameLeavesThemValid) {
  Arrays f;
  GLECMA_Handle proto = f.object(GLECMA_INTRINSIC_ARRAY_PROTOTYPE), second = GLECMA_NO_HANDLE, o = GLECMA_NO_HANDLE;
  ASSERT_TRUE(put(f.a, proto, name_key(f.a, "extra"), 1));
  ASSERT_TRUE(put(f.a, f.object(GLECMA_INTRINSIC_ARRAY), name_key(f.a, "from"), 1));
  ASSERT_TRUE(put(f.a, new_object(f.a, proto), name_key(f.a, "map"), 1));
  ASSERT_EQ(glecma_realm_create(f.a, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_intrinsic(f.a, second, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &o, nullptr, nullptr), GLECMA_OK);
  ASSERT_TRUE(put(f.a, o, name_key(f.a, "map"), 1));
  collect(f.w);
  for (int i = 0; i < Arrays::COUNT; i++) {
    EXPECT_TRUE(f.valid(i)) << i;
  }
}

/* ---- cells.def -------------------------------------------------------------------------- */

namespace {

std::string full_name(const ::testing::TestInfo & t) {
  return std::string(t.test_suite_name()) + "." + t.name();
}

// The test a cells.def row names performs the row's store: counted across that
// one run of it, so no other test's stores stand in for it and a filtered run
// checks what it selects.
class CellsDefListener : public ::testing::EmptyTestEventListener {
  uint64_t before[GLECMA_CELL_STORE_COUNT] = {};
  void OnTestStart(const ::testing::TestInfo &) override {
    for (int s = 0; s < GLECMA_CELL_STORE_COUNT; s++) {
      before[s] = glecma_cell_store_count(static_cast<GLECMA_CellStore>(s));
    }
  }
  void OnTestEnd(const ::testing::TestInfo & t) override {
    for (int s = 0; s < GLECMA_CELL_STORE_COUNT; s++) {
      auto store = static_cast<GLECMA_CellStore>(s);
      if (full_name(t) == glecma_cell_store_test(store)) {
        EXPECT_GT(glecma_cell_store_count(store), before[s])
            << "cells.def names this test for the store " << glecma_cell_store_name(store)
            << ", which this run of it did not perform";
      }
    }
  }
};

// Every row names a test this program holds, whether or not this run selects
// it.
class CellsDefEnvironment : public ::testing::Environment {
 public:
  void TearDown() override {
    const ::testing::UnitTest * unit = ::testing::UnitTest::GetInstance();
    for (int s = 0; s < GLECMA_CELL_STORE_COUNT; s++) {
      auto store = static_cast<GLECMA_CellStore>(s);
      std::string want = glecma_cell_store_test(store);
      bool held = false;
      for (int i = 0; i < unit->total_test_suite_count(); i++) {
        const ::testing::TestSuite * suite = unit->GetTestSuite(i);
        for (int j = 0; j < suite->total_test_count(); j++) {
          held = held || full_name(*suite->GetTestInfo(j)) == want;
        }
      }
      EXPECT_TRUE(held) << "cells.def names " << want << " for " << glecma_cell_store_name(store)
                        << ", a test this program does not hold";
    }
  }
};

}  // namespace

/* ---- The cells of the typed arrays ---------------------------------------------------------- */

namespace {

// A realm with the cells held, and the properties each names: those of the thirteen prototypes, read from the tables, and
// what a species is found by.
struct Views {
  enum Which { PROTOTYPE = 0, SPECIES = 1, ITERATOR = 2, COUNT = 3 };
  struct Named {
    GLECMA_Intrinsic object;
    std::string key;
    bool cells[COUNT];
    bool accessor; // with no setter: a write changes nothing
    bool absent;   // the realm is made without it
  };
  static bool prototype(GLECMA_Intrinsic which) {
    if (which == GLECMA_INTRINSIC_TYPED_ARRAY_PROTOTYPE) {
      return true;
    }
    for (int k = 0; k < GLECMA_KIND_COUNT; k++) {
      if (which == glecma_kind_prototype(static_cast<GLECMA_ElementKind>(k))) {
        return true;
      }
    }
    return false;
  }
  static std::vector<Named> named() {
    std::vector<Named> out;
    size_t constructors = 0, iterators = 0;
    for (size_t i = 0; i < glecma_builtin_row_count; i++) {
      const GLECMA_PropertyRow & row = glecma_builtin_rows[i];
      const auto owner = static_cast<GLECMA_Intrinsic>(row.owner);
      if (row.type != GLECMA_ROW_OBJECT && prototype(owner) && row.attrs != 0) {
        const std::string key = row.key;
        const bool species = key == "constructor" && owner != GLECMA_INTRINSIC_TYPED_ARRAY_PROTOTYPE;
        constructors += species;
        const bool iterator = key == "values" || key == "keys" || key == "entries" || key == "@@iterator";
        iterators += iterator;
        out.push_back({owner, key, {true, species, iterator}, row.type == GLECMA_ROW_FUNCTION && row.role == GLECMA_ROLE_GETTER, false});
      }
    }
    EXPECT_EQ(constructors, 12u);
    EXPECT_EQ(iterators, 4u);
    EXPECT_GE(out.size(), 19u);
    for (int k = 0; k < GLECMA_KIND_COUNT; k++) {
      out.push_back({glecma_kind_constructor(static_cast<GLECMA_ElementKind>(k)), "@@species", {false, true, false}, true, true});
      out.push_back({glecma_kind_prototype(static_cast<GLECMA_ElementKind>(k)), "length", {true, false, false}, true, true});
    }
    out.push_back({GLECMA_INTRINSIC_TYPED_ARRAY, "@@species", {false, true, false}, true, false});
    out.push_back({GLECMA_INTRINSIC_ARRAY_BUFFER, "@@species", {false, true, false}, true, false});
    out.push_back({GLECMA_INTRINSIC_ARRAY_BUFFER_PROTOTYPE, "constructor", {false, true, false}, false, false});
    return out;
  }
  World w;
  Scope scope;
  GLECMA_Agent * a;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, held[COUNT] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  Recipient recipient;
  Views() : scope(w.agent), a(w.agent) {
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_typedarray_prototype_cell(a, realm, &held[PROTOTYPE], nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_typedarray_species_cell(a, realm, &held[SPECIES], nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_typedarray_iterator_cell(a, realm, &held[ITERATOR], nullptr), GLECMA_OK);
    EXPECT_TRUE(valid(PROTOTYPE) && valid(SPECIES) && valid(ITERATOR));
    recipient.cells = {held[0], held[1], held[2]};
    recipient.reports = {0, 0, 0};
    recipient.install(a);
  }
  bool valid(int which) { return glecma_cell_value_valid(a, get(a, held[which])); }
  GLECMA_Handle object(GLECMA_Intrinsic which) {
    GLECMA_Handle o = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_intrinsic(a, realm, which, &o, nullptr, nullptr), GLECMA_OK);
    return o;
  }
  GLECMA_Handle key(const std::string & name) {
    GLECMA_Handle k = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_builtin_key(a, name.c_str(), &k, nullptr), GLECMA_OK);
    return k;
  }
  // `change` under each store row counts once for each cell that names the property, and leaves the others.
  template <class Change>
  void spends(const Named & n, const GLECMA_CellStore (&stores)[COUNT], const std::string & what, Change change) {
    const uint64_t before[COUNT] = {glecma_cell_store_count(stores[0]), glecma_cell_store_count(stores[1]), glecma_cell_store_count(stores[2])};
    change();
    for (int i = 0; i < COUNT; i++) {
      EXPECT_EQ(valid(i), !n.cells[i]) << n.object << " " << n.key << " " << what << " cell " << i;
      EXPECT_EQ(glecma_cell_store_count(stores[i]) - before[i], n.cells[i] ? 1u : 0u) << n.object << " " << n.key << " " << what << " cell " << i;
      EXPECT_EQ(recipient.reports[static_cast<size_t>(i)], n.cells[i] ? 1 : 0) << n.object << " " << n.key << " " << what << " cell " << i;
    }
  }
};

#define VIEW_STORES(store) {GLECMA_CELL_STORE_TYPEDARRAY_PROTOTYPE_INITIAL_##store, GLECMA_CELL_STORE_TYPEDARRAY_SPECIES_##store, \
                            GLECMA_CELL_STORE_TYPEDARRAY_ITERATOR_INITIAL_##store}

}  // namespace

TEST(ViewCells, DefiningANamedPropertyInvalidatesTheCells) {
  const GLECMA_CellStore stores[] = VIEW_STORES(PROPERTY_DEFINED);
  for (const auto & n : Views::named()) {
    Views f;
    f.spends(n, stores, "defined", [&] { ASSERT_TRUE(put(f.a, f.object(n.object), f.key(n.key), 1)); });
  }
}

TEST(ViewCells, DeletingANamedPropertyInvalidatesTheCells) {
  const GLECMA_CellStore stores[] = VIEW_STORES(PROPERTY_DELETED);
  for (const auto & n : Views::named()) {
    if (n.absent) {
      continue;
    }
    Views f;
    f.spends(n, stores, "deleted", [&] {
      bool deleted = false;
      ASSERT_EQ(glecma_object_delete(f.a, f.object(n.object), f.key(n.key), &deleted, nullptr), GLECMA_OK);
      ASSERT_TRUE(deleted);
    });
  }
}

TEST(ViewCells, WritingANamedPropertyInvalidatesTheCells) {
  const GLECMA_CellStore stores[] = VIEW_STORES(PROPERTY_SET);
  for (const auto & n : Views::named()) {
    for (bool general : {false, true}) {
      if (n.accessor) {
        continue;
      }
      Views f;
      f.spends(n, stores, general ? "set, general" : "set, fast", [&] {
        glecma_agent_set_slow_paths_only(f.a, general);
        ASSERT_TRUE(set_value(f.a, f.object(n.object), f.key(n.key), num(f.a, 2)));
        glecma_agent_set_slow_paths_only(f.a, false);
      });
    }
  }
}

// Of a prototype both cells know, for `constructor` may be found by it; of a constructor, which takes @@species from its own
// prototype, the species alone.
TEST(ViewCells, ChangingAPrototypeInvalidatesTheCells) {
  const GLECMA_CellStore stores[] = {GLECMA_CELL_STORE_TYPEDARRAY_PROTOTYPE_INITIAL_PROTOTYPE_CHANGED,
      GLECMA_CELL_STORE_TYPEDARRAY_SPECIES_PROTOTYPE_CHANGED, GLECMA_CELL_STORE_COUNT}; // the third names no prototype
  std::vector<Views::Named> objects = {{GLECMA_INTRINSIC_TYPED_ARRAY_PROTOTYPE, "", {true, false, false}, false, false}};
  for (int k = 0; k < GLECMA_KIND_COUNT; k++) {
    objects.push_back({glecma_kind_prototype(static_cast<GLECMA_ElementKind>(k)), "", {true, true, false}, false, false});
    objects.push_back({glecma_kind_constructor(static_cast<GLECMA_ElementKind>(k)), "", {false, true, false}, false, false});
  }
  for (const auto & n : objects) {
    Views f;
    f.spends(n, stores, "prototype", [&] {
      bool ok = false;
      ASSERT_EQ(glecma_object_set_prototype(f.a, f.object(n.object), new_object(f.a), &ok, nullptr), GLECMA_OK);
      ASSERT_TRUE(ok);
    });
  }
}

// A property of another name, and another realm's, leave them.
TEST(ViewCells, WhatTheCellsDoNotNameLeavesThemValid) {
  Views f;
  for (GLECMA_Intrinsic which : {GLECMA_INTRINSIC_TYPED_ARRAY_PROTOTYPE, GLECMA_INTRINSIC_INT_8_ARRAY_PROTOTYPE, GLECMA_INTRINSIC_INT_8_ARRAY, GLECMA_INTRINSIC_TYPED_ARRAY, GLECMA_INTRINSIC_ARRAY_BUFFER}) {
    ASSERT_TRUE(put(f.a, f.object(which), f.key("another"), 1));
  }
  GLECMA_Handle other = GLECMA_NO_HANDLE, object = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_create(f.a, GLECMA_REALM_HOST_HELD, nullptr, &other, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_intrinsic(f.a, other, GLECMA_INTRINSIC_INT_8_ARRAY_PROTOTYPE, &object, nullptr, nullptr), GLECMA_OK);
  ASSERT_TRUE(put(f.a, object, f.key("constructor"), 1));
  collect(f.w);
  EXPECT_TRUE(f.valid(Views::PROTOTYPE));
  EXPECT_TRUE(f.valid(Views::SPECIES));
  EXPECT_TRUE(f.valid(Views::ITERATOR));
}

/* ---- Iterating a Map or a Set ------------------------------------------------------------------------------------------ */

namespace {

// What the two cells name, by the table's rows: the prototypes' @@iterator and the iterators' next.
struct Collections {
  enum Which { MAP = 0, SET = 1, COUNT = 2 };
  struct Named {
    GLECMA_Intrinsic object;
    std::string key;
    Which cell;
  };
  static std::vector<Named> named() {
    std::vector<Named> out;
    for (size_t i = 0; i < glecma_builtin_row_count; i++) {
      const GLECMA_PropertyRow & row = glecma_builtin_rows[i];
      if (row.type == GLECMA_ROW_OBJECT) {
        continue;
      }
      const auto owner = static_cast<GLECMA_Intrinsic>(row.owner);
      const std::string key = row.key;
      if ((owner == GLECMA_INTRINSIC_MAP_PROTOTYPE && key == "@@iterator") ||
          (owner == GLECMA_INTRINSIC_MAP_ITERATOR_PROTOTYPE && key == "next")) {
        out.push_back({owner, key, MAP});
      }
      if ((owner == GLECMA_INTRINSIC_SET_PROTOTYPE && key == "@@iterator") ||
          (owner == GLECMA_INTRINSIC_SET_ITERATOR_PROTOTYPE && key == "next")) {
        out.push_back({owner, key, SET});
      }
    }
    EXPECT_EQ(out.size(), 4u);
    return out;
  }
  World w;
  Scope scope;
  GLECMA_Agent * a;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, held[COUNT] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  Collections() : scope(w.agent), a(w.agent) {
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_map_iterator_cell(a, realm, &held[MAP], nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_set_iterator_cell(a, realm, &held[SET], nullptr), GLECMA_OK);
    EXPECT_TRUE(valid(MAP) && valid(SET));
  }
  bool valid(int which) { return glecma_cell_value_valid(a, get(a, held[which])); }
  GLECMA_Handle object(GLECMA_Intrinsic which) {
    GLECMA_Handle o = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_intrinsic(a, realm, which, &o, nullptr, nullptr), GLECMA_OK);
    return o;
  }
  GLECMA_Handle key(const std::string & name) {
    GLECMA_Handle k = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_builtin_key(a, name.c_str(), &k, nullptr), GLECMA_OK);
    return k;
  }
  template <class Change>
  void spends(const Named & n, const GLECMA_CellStore (&stores)[COUNT], const char * what, Change change) {
    const uint64_t before[COUNT] = {glecma_cell_store_count(stores[0]), glecma_cell_store_count(stores[1])};
    change();
    for (int i = 0; i < COUNT; i++) {
      EXPECT_EQ(valid(i), n.cell != i) << n.object << " " << n.key << " " << what << " cell " << i;
      EXPECT_EQ(glecma_cell_store_count(stores[i]) - before[i], n.cell == i ? 1u : 0u) << n.object << " " << n.key << " " << what << " cell " << i;
    }
  }
};

#define COLLECTION_STORES(store) {GLECMA_CELL_STORE_MAP_ITERATOR_INITIAL_##store, GLECMA_CELL_STORE_SET_ITERATOR_INITIAL_##store}

}  // namespace

TEST(CollectionCells, DefiningANamedPropertyInvalidatesTheCells) {
  const GLECMA_CellStore stores[] = COLLECTION_STORES(PROPERTY_DEFINED);
  for (const auto & n : Collections::named()) {
    Collections f;
    f.spends(n, stores, "defined", [&] { ASSERT_TRUE(put(f.a, f.object(n.object), f.key(n.key), 1)); });
  }
}
TEST(CollectionCells, DeletingANamedPropertyInvalidatesTheCells) {
  const GLECMA_CellStore stores[] = COLLECTION_STORES(PROPERTY_DELETED);
  for (const auto & n : Collections::named()) {
    Collections f;
    f.spends(n, stores, "deleted", [&] {
      bool deleted = false;
      ASSERT_EQ(glecma_object_delete(f.a, f.object(n.object), f.key(n.key), &deleted, nullptr), GLECMA_OK);
      ASSERT_TRUE(deleted);
    });
  }
}
TEST(CollectionCells, WritingANamedPropertyInvalidatesTheCells) {
  const GLECMA_CellStore stores[] = COLLECTION_STORES(PROPERTY_SET);
  for (const auto & n : Collections::named()) {
    for (bool general : {false, true}) {
      Collections f;
      f.spends(n, stores, general ? "set, general" : "set, fast", [&] {
        glecma_agent_set_slow_paths_only(f.a, general);
        ASSERT_TRUE(set_value(f.a, f.object(n.object), f.key(n.key), num(f.a, 2)));
        glecma_agent_set_slow_paths_only(f.a, false);
      });
    }
  }
}
TEST(CollectionCells, WhatTheCellsDoNotNameLeavesThemValid) {
  Collections f;
  for (GLECMA_Intrinsic which : {GLECMA_INTRINSIC_MAP_PROTOTYPE, GLECMA_INTRINSIC_SET_PROTOTYPE, GLECMA_INTRINSIC_MAP_ITERATOR_PROTOTYPE,
           GLECMA_INTRINSIC_SET_ITERATOR_PROTOTYPE, GLECMA_INTRINSIC_MAP, GLECMA_INTRINSIC_SET}) {
    ASSERT_TRUE(put(f.a, f.object(which), f.key("another"), 1));
  }
  ASSERT_TRUE(put(f.a, f.object(GLECMA_INTRINSIC_MAP_PROTOTYPE), f.key("set"), 1));
  ASSERT_TRUE(put(f.a, f.object(GLECMA_INTRINSIC_SET_PROTOTYPE), f.key("add"), 1));
  collect(f.w);
  EXPECT_TRUE(f.valid(Collections::MAP) && f.valid(Collections::SET));
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  ::testing::AddGlobalTestEnvironment(new CellsDefEnvironment);
  ::testing::UnitTest::GetInstance()->listeners().Append(new CellsDefListener);
  return RUN_ALL_TESTS();
}
