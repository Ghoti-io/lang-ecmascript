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

// Indexed elements: the forms and the moves between them, holes, the
// boundary indices, the memory bound in bytes allocated, the elements_length
// and sparse_elements options, refusals, the truncate primitive on each form,
// and index masking under the context policy in two contexts of one group.
// The differential (test_objdiff.cpp) runs the same keys through every
// reflection path against the model.

#include "../agent_fixture.h"
#include "../object_helpers.h"

#include "agent/agent.h"
#include "object/elements.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/masking.h>
#include <ghoti.io/runtime-heap/heap.h>

#include <string>
#include <set>
#include <vector>

using namespace glecma_test;

namespace {

void element_thresholds(GLECMA_Agent * agent, uint32_t dense_min, uint32_t ratio) {
  GLECMA_ElementThresholds t{dense_min, ratio};
  ASSERT_EQ(glecma_agent_set_element_thresholds(agent, &t), GLECMA_OK);
}

GLECMA_ElementStats stats_of(GLECMA_Agent * agent, GLECMA_Handle o) {
  return glecma_elements_stats(get(agent, o));
}

bool has_own(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k) {
  bool found = false;
  GLECMA_PropertyDescriptor d{};
  EXPECT_EQ(glecma_object_get_own_property(agent, o, k, &found, &d, nullptr), GLECMA_OK);
  return found;
}

std::vector<GLECMA_Value> own_keys(GLECMA_Agent * agent, GLECMA_Handle o) {
  GLECMA_Handle keys;
  EXPECT_EQ(glecma_object_own_keys(agent, o, &keys, nullptr), GLECMA_OK);
  uint32_t n = 0;
  EXPECT_EQ(glecma_slots_length(agent, keys, &n), GLECMA_OK);
  std::vector<GLECMA_Value> out(n);
  for (uint32_t i = 0; i < n; i++) {
    EXPECT_EQ(glecma_slots_get(agent, keys, i, &out[i]), GLECMA_OK);
  }
  return out;
}

// Bytes the heap allocated for what `f` does: in a world where nothing
// collects behind the test's back, the growth of the live bytes is exactly
// the cells allocated.
template <typename F> uint64_t bytes_allocated(World & w, F f) {
  uint64_t before = w.stats().live_bytes;
  uint64_t collections = w.stats().collections;
  f();
  EXPECT_EQ(w.stats().collections, collections) << "a collection ran: the count is not the bytes allocated";
  return w.stats().live_bytes - before;
}

}  // namespace

/* ---- The forms ------------------------------------------------------------------------ */

TEST(ElementForms, TheFormFieldKeepsTheUnboxedKindsReserved) {
  EXPECT_EQ(GLECMA_ELEMENTS_FORM_COUNT, 4);
  EXPECT_EQ(GLECMA_ELEMENTS_RESERVED_FIRST, 4);
  EXPECT_EQ(GLECMA_ELEMENTS_RESERVED_LAST, 7);
  EXPECT_EQ(GLECMA_ELEMENTS_FORM_OFFSET, 0u);
  EXPECT_EQ(GLECMA_ELEMENT_VECTOR_WORDS, 16u);
}

// Indices 0..n-1 in order are packed; a gap makes the vector holey, and it
// stays holey once the gap is filled; an index far past the end, or an
// element that is not plain, makes a map. Every value reads back.
TEST(ElementForms, PackedHoleyAndSparseFollowTheCompanionsTable) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle o = new_object(w.agent);
  EXPECT_EQ(stats_of(w.agent, o).form, GLECMA_ELEMENTS_NONE);
  for (int i = 0; i < 40; i++) {
    ASSERT_TRUE(put(w.agent, o, index_key(w.agent, static_cast<uint64_t>(i)), i * 3));
  }
  GLECMA_ElementStats st = stats_of(w.agent, o);
  EXPECT_EQ(st.form, GLECMA_ELEMENTS_PACKED);
  EXPECT_EQ(st.count, 40u);
  EXPECT_EQ(st.length, 40u);
  EXPECT_EQ(glecma_object_property_count(get(w.agent, o)), 40u);
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 42), 1));
  EXPECT_EQ(stats_of(w.agent, o).form, GLECMA_ELEMENTS_HOLEY);
  EXPECT_FALSE(has_own(w.agent, o, index_key(w.agent, 40))) << "a hole is absent";
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 40), 1));
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 41), 1));
  EXPECT_EQ(stats_of(w.agent, o).form, GLECMA_ELEMENTS_HOLEY) << "holey is never packed again";
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 100000), 7));
  EXPECT_EQ(stats_of(w.agent, o).form, GLECMA_ELEMENTS_SPARSE) << "far past the end";
  collect(w);
  for (int i = 0; i < 40; i++) {
    EXPECT_EQ(get_value(w.agent, o, index_key(w.agent, static_cast<uint64_t>(i))), glecma_number_from_int32(i * 3));
  }
  EXPECT_EQ(get_value(w.agent, o, index_key(w.agent, 100000)), glecma_number_from_int32(7));
  // A non-plain element in a vector moves the vector to a map.
  GLECMA_Handle p = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, p, index_key(w.agent, 0), 1));
  ASSERT_TRUE(put(w.agent, p, index_key(w.agent, 1), 2));
  EXPECT_EQ(stats_of(w.agent, p).form, GLECMA_ELEMENTS_PACKED);
  ASSERT_TRUE(define(w.agent, p, index_key(w.agent, 1), data_desc(num(w.agent, 2), false, true, true)));
  EXPECT_EQ(stats_of(w.agent, p).form, GLECMA_ELEMENTS_SPARSE);
}

// A hole is absent, not undefined: [[GetOwnProperty]] and [[HasProperty]]
// tell them apart, and a get falls through to the prototype's element.
TEST(ElementForms, AHoleIsAbsentAndALookupFallsThroughToThePrototype) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle proto = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, proto, index_key(w.agent, 1), 99));
  GLECMA_Handle o = new_object(w.agent, proto);
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 0), 1));
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 2), 3));
  ASSERT_TRUE(define(w.agent, o, index_key(w.agent, 3), data_desc(hold(w.agent, GLECMA_UNDEFINED))));
  EXPECT_EQ(stats_of(w.agent, o).form, GLECMA_ELEMENTS_HOLEY);
  EXPECT_FALSE(has_own(w.agent, o, index_key(w.agent, 1)));
  EXPECT_TRUE(has_own(w.agent, o, index_key(w.agent, 3))) << "an undefined element is present";
  bool has = false;
  ASSERT_EQ(glecma_object_has_property(w.agent, o, index_key(w.agent, 1), &has, nullptr), GLECMA_OK);
  EXPECT_TRUE(has) << "the prototype has 1";
  EXPECT_EQ(get_value(w.agent, o, index_key(w.agent, 1)), glecma_number_from_int32(99));
  EXPECT_EQ(get_value(w.agent, o, index_key(w.agent, 3)), GLECMA_UNDEFINED);
  ASSERT_EQ(glecma_object_has_property(w.agent, o, index_key(w.agent, 5), &has, nullptr), GLECMA_OK);
  EXPECT_FALSE(has);
  // A delete in the middle makes a hole; of the last, the vector shortens
  // past the holes below it.
  ASSERT_TRUE(del_prop(w.agent, o, index_key(w.agent, 2)));
  EXPECT_EQ(stats_of(w.agent, o).length, 4u);
  ASSERT_TRUE(del_prop(w.agent, o, index_key(w.agent, 3)));
  EXPECT_EQ(stats_of(w.agent, o).length, 1u) << "the holes at 1 and 2 went with 3";
  ASSERT_TRUE(del_prop(w.agent, o, index_key(w.agent, 0)));
  EXPECT_EQ(stats_of(w.agent, o).form, GLECMA_ELEMENTS_NONE) << "no element, no store";
}

// Non-default attributes and accessors survive growth and every form change.
TEST(ElementForms, AttributesSurviveGrowthAndFormChanges) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle getter = new_object(w.agent);
  GLECMA_Handle o = new_object(w.agent);
  for (int i = 0; i < 8; i++) {
    ASSERT_TRUE(put(w.agent, o, index_key(w.agent, static_cast<uint64_t>(i)), i));
  }
  ASSERT_TRUE(define(w.agent, o, index_key(w.agent, 2), data_desc(num(w.agent, 20), false, true, false)));
  ASSERT_TRUE(define(w.agent, o, index_key(w.agent, 5),
      accessor_desc(getter, hold(w.agent, GLECMA_UNDEFINED), false, true)));
  for (int i = 8; i < 300; i++) { // grows the map
    ASSERT_TRUE(put(w.agent, o, index_key(w.agent, static_cast<uint64_t>(i)), i));
  }
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 4000000000u), 1));
  collect(w);
  GLECMA_OwnPeek p2 = glecma_object_peek(w.agent, get(w.agent, o), get(w.agent, index_key(w.agent, 2)), nullptr);
  EXPECT_EQ(p2.attributes, GLECMA_ATTR_ENUMERABLE);
  GLECMA_Value v5 = GLECMA_UNDEFINED;
  GLECMA_OwnPeek p5 = glecma_object_peek(w.agent, get(w.agent, o), get(w.agent, index_key(w.agent, 5)), &v5);
  EXPECT_EQ(p5.kind, GLECMA_PROP_ACCESSOR);
  EXPECT_EQ(p5.attributes, GLECMA_ATTR_CONFIGURABLE);
  EXPECT_EQ(glecma_accessor_pair_get(v5), get(w.agent, getter));
  // Frozen: every element not configurable, data not writable.
  ASSERT_EQ(glecma_object_set_integrity(w.agent, o, GLECMA_INTEGRITY_FROZEN, nullptr), GLECMA_OK);
  bool frozen = false;
  ASSERT_EQ(glecma_object_test_integrity(w.agent, o, GLECMA_INTEGRITY_FROZEN, &frozen, nullptr), GLECMA_OK);
  EXPECT_TRUE(frozen);
  EXPECT_FALSE(set_value(w.agent, o, index_key(w.agent, 7), num(w.agent, 1)));
  EXPECT_FALSE(del_prop(w.agent, o, index_key(w.agent, 7)));
  // A packed vector sealed becomes a map of sealed elements.
  GLECMA_Handle q = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, q, index_key(w.agent, 0), 1));
  ASSERT_EQ(glecma_object_set_integrity(w.agent, q, GLECMA_INTEGRITY_SEALED, nullptr), GLECMA_OK);
  EXPECT_EQ(stats_of(w.agent, q).form, GLECMA_ELEMENTS_SPARSE);
  GLECMA_OwnPeek pq = glecma_object_peek(w.agent, get(w.agent, q), get(w.agent, index_key(w.agent, 0)), nullptr);
  EXPECT_EQ(pq.attributes, GLECMA_ATTR_WRITABLE | GLECMA_ATTR_ENUMERABLE);
  EXPECT_TRUE(set_value(w.agent, q, index_key(w.agent, 0), num(w.agent, 2))) << "sealed, still writable";
}

// A map of plain elements goes back to a vector once it is dense enough.
TEST(ElementForms, ADenseMapOfPlainElementsGoesBackToAVector) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle o = new_object(w.agent);
  // Highest first: the store starts as a map (63 is past the bound for one).
  for (int i = 63; i >= 0; i--) {
    ASSERT_TRUE(put(w.agent, o, index_key(w.agent, static_cast<uint64_t>(i)), i));
  }
  // A vector with holes when it was made from the map (indices 32 to 63),
  // and holey ever after.
  GLECMA_ElementStats st = stats_of(w.agent, o);
  EXPECT_EQ(st.form, GLECMA_ELEMENTS_HOLEY);
  EXPECT_EQ(st.count, 64u);
  EXPECT_EQ(st.length, 64u);
  for (int i = 0; i < 64; i++) {
    EXPECT_EQ(get_value(w.agent, o, index_key(w.agent, static_cast<uint64_t>(i))), glecma_number_from_int32(i));
  }
}

// The boundary indices: 2^32 - 2 is the last array index, an element; 2^32 - 1
// and 2^53 - 1 are integer indices but named properties, listed after the
// elements in creation order with the strings.
TEST(ElementForms, TheBoundaryIndices) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle o = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, o, name_key(w.agent, "a"), 1));
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, UINT64_C(0x1FFFFFFFFFFFFF)), 2));
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, UINT64_C(4294967295)), 3));
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, UINT64_C(4294967294)), 4));
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 1), 5));
  GLECMA_ElementStats st = stats_of(w.agent, o);
  EXPECT_EQ(st.count, 2u) << "0x1FFFFFFFFFFFFF and 2^32 - 1 are named";
  EXPECT_EQ(st.form, GLECMA_ELEMENTS_SPARSE);
  EXPECT_EQ(glecma_object_property_count(get(w.agent, o)), 5u);
  std::vector<GLECMA_Value> keys = own_keys(w.agent, o);
  ASSERT_EQ(keys.size(), 5u);
  EXPECT_EQ(keys[0], get(w.agent, index_key(w.agent, 1)));
  EXPECT_EQ(keys[1], get(w.agent, index_key(w.agent, UINT64_C(4294967294))));
  EXPECT_EQ(keys[2], get(w.agent, name_key(w.agent, "a")));
  EXPECT_EQ(keys[3], get(w.agent, index_key(w.agent, UINT64_C(0x1FFFFFFFFFFFFF))));
  EXPECT_EQ(keys[4], get(w.agent, index_key(w.agent, UINT64_C(4294967295))));
  EXPECT_EQ(get_value(w.agent, o, index_key(w.agent, UINT64_C(4294967294))), glecma_number_from_int32(4));
  // A named integer index issues a record like any name; an element none.
  GLECMA_PropertyLocation loc{};
  ASSERT_EQ(glecma_object_lookup(w.agent, o, index_key(w.agent, UINT64_C(4294967295)), &loc, nullptr), GLECMA_OK);
  EXPECT_TRUE(loc.issued);
  ASSERT_EQ(glecma_object_lookup(w.agent, o, index_key(w.agent, 1), &loc, nullptr), GLECMA_OK);
  EXPECT_TRUE(loc.found);
  EXPECT_FALSE(loc.issued);
}

/* ---- The memory bound ----------------------------------------------------------------------- */

// A store at 2^32 - 2 on an empty object allocates memory in proportion to
// the elements present, not to the index: bytes, counted as allocated.
TEST(ElementMemory, AStoreAtTheLastArrayIndexAllocatesBytesForOneElement) {
  World w(steady());
  Scope scope(w.agent);
  GLECMA_Handle o = new_object(w.agent);
  GLECMA_Handle k = index_key(w.agent, UINT64_C(4294967294));
  GLECMA_Handle v = num(w.agent, 1);
  uint64_t bytes = bytes_allocated(w, [&] { ASSERT_TRUE(define(w.agent, o, k, data_desc(v))); });
  EXPECT_LE(bytes, 256u) << "one element: a map of four entries and its header";
  EXPECT_GT(bytes, 0u);
  EXPECT_EQ(stats_of(w.agent, o).form, GLECMA_ELEMENTS_SPARSE);
}

// Any population of stores, at random indices over the whole range, ordered
// or not, allocates at most a fixed number of bytes per element present
// (vector growth and map growth included), under every element threshold
// setting.
TEST(ElementMemory, BytesAllocatedAreBoundedByThePopulationAtAnyIndices) {
  struct Case {
    const char * name;
    uint32_t dense_min, ratio;
    uint64_t spread; // indices drawn below this
  };
  const Case cases[] = {
      {"dense from 0", GLECMA_ELEMENTS_DENSE_MIN, GLECMA_ELEMENTS_SPARSE_RATIO, 0},
      {"over the whole range", GLECMA_ELEMENTS_DENSE_MIN, GLECMA_ELEMENTS_SPARSE_RATIO, UINT64_C(4294967295)},
      {"four per element", GLECMA_ELEMENTS_DENSE_MIN, GLECMA_ELEMENTS_SPARSE_RATIO, 4},
      {"eight per element", GLECMA_ELEMENTS_DENSE_MIN, GLECMA_ELEMENTS_SPARSE_RATIO, 8},
      {"every element in a map", 0, 0, 3},
  };
  const uint32_t n = tortured() ? 300 : 20000;
  for (const Case & c : cases) {
    World w(steady());
    Scope scope(w.agent);
    element_thresholds(w.agent, c.dense_min, c.ratio);
    GLECMA_Handle o = new_object(w.agent);
    uint64_t state = 0x9E3779B97F4A7C15u;
    uint64_t measured = 0, most_per_element = 0;
    for (uint32_t i = 0; i < n; i++) {
      Scope each(w.agent);
      state = state * 6364136223846793005u + 1442695040888963407u;
      uint64_t index = c.spread == 0 ? i : (state >> 11) % (c.spread > 16 ? c.spread : c.spread * n);
      GLECMA_Handle k = index_key(w.agent, index);
      GLECMA_Handle v = num(w.agent, static_cast<int32_t>(i));
      uint32_t population = stats_of(w.agent, o).count + 1u;
      // The keys and values are numbers, not on the heap: what one store
      // allocates is the store it grows into. A step a collection ran in is
      // not measured (its frees hide the allocation).
      uint64_t collections = w.stats().collections;
      uint64_t before = w.stats().live_bytes;
      ASSERT_TRUE(define(w.agent, o, k, data_desc(v)));
      if (w.stats().collections != collections) {
        continue;
      }
      uint64_t bytes = w.stats().live_bytes - before;
      measured++;
      // A vector grows by half to at most four words per element; a map
      // doubles at 28 bytes an entry; a vector becomes a map of half as
      // many entries again: each allocation is at most this many bytes per
      // element present, and a fixed header.
      EXPECT_LE(bytes, uint64_t{64} * population + 256u)
          << c.name << ": a store at " << index << " allocated " << bytes << " bytes with " << population
          << " elements";
      most_per_element = std::max(most_per_element, bytes / population);
    }
    EXPECT_GT(measured, n / 2u) << c.name << ": too few steps ran with no collection to measure";
    uint32_t present = stats_of(w.agent, o).count;
    // What is kept once the stores grown out of are collected.
    uint64_t base = 0;
    {
      World empty(steady());
      base = empty.stats().live_bytes;
    }
    collect(w);
    uint64_t kept = w.stats().live_bytes;
    EXPECT_LE(kept, uint64_t{64} * present + base + 4096u) << c.name << ": " << kept << " bytes kept for " << present;
    ::testing::Test::RecordProperty(std::string(c.name) + ": most bytes one store allocated, per element",
        std::to_string(most_per_element));
    ::testing::Test::RecordProperty(std::string(c.name) + ": bytes kept per element",
        std::to_string(static_cast<double>(kept - base) / present));
  }
}

/* ---- The options -------------------------------------------------------------------------- */

TEST(ElementOptions, TheOptionsHaveTheirDefaultsAndMaxima) {
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_ELEMENTS_LENGTH), "elements_length");
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_ELEMENTS_LENGTH), UINT64_C(1) << 27);
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_ELEMENTS_LENGTH), UINT64_C(0xFFFFFFFF));
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_SPARSE_ELEMENTS), "sparse_elements");
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_SPARSE_ELEMENTS), UINT64_C(1) << 24);
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_SPARSE_ELEMENTS), UINT64_C(1) << 30);
  // The setter refuses past the maximum; the getter reads what the agent has.
  GRCORE_Options * o = nullptr;
  ASSERT_EQ(grcore_options_create(nullptr, &o), GRCORE_OK);
  EXPECT_EQ(glecma_options_set(o, GLECMA_OPTION_ELEMENTS_LENGTH, UINT64_C(0x100000000)), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_options_set(o, GLECMA_OPTION_ELEMENTS_LENGTH, 77), GLECMA_OK);
  EXPECT_EQ(glecma_options_get(o, GLECMA_OPTION_ELEMENTS_LENGTH), 77u);
  EXPECT_EQ(glecma_options_set(o, GLECMA_OPTION_SPARSE_ELEMENTS, (UINT64_C(1) << 30) + 1), GLECMA_ERR_INVALID);
  grcore_options_destroy(o);
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * opts) {
    ASSERT_EQ(glecma_options_set(opts, GLECMA_OPTION_ELEMENTS_LENGTH, 77), GLECMA_OK);
  };
  World w(c);
  EXPECT_EQ(glecma_agent_option(w.agent, GLECMA_OPTION_ELEMENTS_LENGTH), 77u);
  EXPECT_EQ(glecma_agent_option(w.agent, GLECMA_OPTION_SPARSE_ELEMENTS), UINT64_C(1) << 24);
}

// elements_length: a vector of exactly the cap is accepted, one past it
// refused by a define and by a set, naming the option, with nothing changed;
// a store the going-sparse rule sends to a map is not the vector's to refuse.
TEST(ElementOptions, TheVectorCapIsAcceptedAndOnePastRefused) {
  const uint64_t cap = 64;
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_ELEMENTS_LENGTH, 64), GLECMA_OK);
  };
  World w(c);
  Scope scope(w.agent);
  GLECMA_Handle o = new_object(w.agent);
  for (uint64_t i = 0; i < cap; i++) {
    ASSERT_TRUE(put(w.agent, o, index_key(w.agent, i), 1)) << i;
  }
  ASSERT_EQ(stats_of(w.agent, o).form, GLECMA_ELEMENTS_PACKED);
  GLECMA_PropertyDescriptor d = data_desc(num(w.agent, 1));
  bool ok = true;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_object_define_own_property(w.agent, o, index_key(w.agent, cap), &d, &ok, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "elements_length");
  GLECMA_SetResult sr{};
  f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_object_set(w.agent, o, index_key(w.agent, cap), num(w.agent, 1), o, &sr, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "elements_length");
  GLECMA_ElementStats st = stats_of(w.agent, o);
  EXPECT_EQ(st.count, cap);
  EXPECT_EQ(st.length, cap);
  EXPECT_EQ(st.form, GLECMA_ELEMENTS_PACKED);
  EXPECT_FALSE(has_own(w.agent, o, index_key(w.agent, cap)));
  // Far past the end goes to a map, which the vector cap does not bound.
  EXPECT_TRUE(put(w.agent, o, index_key(w.agent, 100000), 1));
  EXPECT_EQ(stats_of(w.agent, o).form, GLECMA_ELEMENTS_SPARSE);
}

// sparse_elements: a map of exactly the cap is accepted, one past it refused
// by a define, a set and a lazy define, naming the option, nothing changed.
TEST(ElementOptions, TheMapCapIsAcceptedAndOnePastRefused) {
  const uint64_t cap = 6;
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_SPARSE_ELEMENTS, 6), GLECMA_OK);
  };
  World w(c);
  Scope scope(w.agent);
  element_thresholds(w.agent, 0, 0); // every element in a map
  GLECMA_Handle o = new_object(w.agent);
  for (uint64_t i = 0; i < cap; i++) {
    ASSERT_TRUE(put(w.agent, o, index_key(w.agent, i * 1000), 1)) << i;
  }
  GLECMA_Handle extra = index_key(w.agent, 77);
  GLECMA_PropertyDescriptor d = data_desc(num(w.agent, 1));
  bool ok = true;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_object_define_own_property(w.agent, o, extra, &d, &ok, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "sparse_elements");
  GLECMA_SetResult sr{};
  f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_object_set(w.agent, o, extra, num(w.agent, 1), o, &sr, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "sparse_elements");
  f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_object_define_lazy(w.agent, o, extra, GLECMA_ATTR_ALL, GLECMA_MATERIALIZER_TEST_DIGITS,
                glecma_number_from_int32(1), &ok, &f),
      GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "sparse_elements");
  EXPECT_EQ(stats_of(w.agent, o).count, cap);
  EXPECT_FALSE(has_own(w.agent, o, extra));
  // The named properties are not the map's to count.
  EXPECT_TRUE(put(w.agent, o, name_key(w.agent, "named"), 1));
  ASSERT_TRUE(del_prop(w.agent, o, index_key(w.agent, 0)));
  EXPECT_TRUE(put(w.agent, o, extra, 2));
}

// A refusal by the memory budget at the allocation of each move (a vector
// grown, a vector to a map, a map grown, a vector sealed) changes nothing.
TEST(ElementRefusals, TheMemoryBudgetRefusesEachMoveAndChangesNothing) {
  if (tortured()) {
    GTEST_SKIP() << "stores of a quarter of a million elements under a torture mode";
  }
  enum Move { GROW, TO_MAP, MAP_GROW, SEAL };
  for (Move move : {GROW, TO_MAP, MAP_GROW, SEAL}) {
    WorldConfig c = steady();
    c.reserve = 0;
    World w(c);
    Scope scope(w.agent);
    if (move == MAP_GROW) {
      element_thresholds(w.agent, 0, 0);
    }
    GLECMA_Handle o = new_object(w.agent);
    // Grown until its next move allocates a large store.
    uint32_t n = 0;
    for (;; n++) {
      Scope each(w.agent);
      ASSERT_TRUE(put(w.agent, o, index_key(w.agent, n), 1));
      GLECMA_ElementStats st = stats_of(w.agent, o);
      if (n > 200000 && st.length == st.capacity && (move != MAP_GROW || st.length == st.capacity)) {
        break;
      }
    }
    n++;
    collect(w);
    GLECMA_ElementStats before = stats_of(w.agent, o);
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx) + 4096), GRCORE_OK);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    GLECMA_Result r = GLECMA_OK;
    bool ok = false;
    switch (move) {
      case GROW:
      case MAP_GROW: {
        GLECMA_PropertyDescriptor d = data_desc(num(w.agent, 1));
        r = glecma_object_define_own_property(w.agent, o, index_key(w.agent, n), &d, &ok, &f);
        break;
      }
      case TO_MAP: {
        GLECMA_PropertyDescriptor d = data_desc(num(w.agent, 1), false);
        r = glecma_object_define_own_property(w.agent, o, index_key(w.agent, 0), &d, &ok, &f);
        break;
      }
      case SEAL:
        r = glecma_object_set_integrity(w.agent, o, GLECMA_INTEGRITY_SEALED, &f);
        break;
    }
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
    ASSERT_EQ(r, GLECMA_ERR_LIMIT) << move;
    EXPECT_STREQ(f.limit, "memory");
    GLECMA_ElementStats after = stats_of(w.agent, o);
    EXPECT_EQ(after.form, before.form) << move;
    EXPECT_EQ(after.count, before.count) << move;
    EXPECT_EQ(after.capacity, before.capacity) << move;
    GLECMA_OwnPeek p = glecma_object_peek(w.agent, get(w.agent, o), get(w.agent, index_key(w.agent, 0)), nullptr);
    EXPECT_EQ(p.attributes, GLECMA_ATTR_ALL) << move;
    bool extensible = false;
    ASSERT_EQ(glecma_object_is_extensible(w.agent, o, &extensible, nullptr), GLECMA_OK);
    if (move != SEAL) {
      EXPECT_TRUE(extensible);
    }
  }
}

/* ---- The truncate primitive ------------------------------------------------------------------ */

namespace {

// An object whose elements 0..n-1 are objects (references the verify arm
// watches), in the form asked for.
GLECMA_Handle filled(World & w, GLECMA_ElementsForm form, uint32_t n) {
  GLECMA_Handle o = new_object(w.agent);
  for (uint32_t i = 0; i < n; i++) {
    Scope each(w.agent);
    if (form == GLECMA_ELEMENTS_HOLEY && i == 1) {
      continue;
    }
    EXPECT_TRUE(define(w.agent, o, index_key(w.agent, i), data_desc(new_object(w.agent))));
  }
  if (form == GLECMA_ELEMENTS_SPARSE) {
    EXPECT_TRUE(define(w.agent, o, index_key(w.agent, 3), data_desc(new_object(w.agent), true, true, false)));
  }
  EXPECT_EQ(stats_of(w.agent, o).form, form);
  return o;
}

}  // namespace

// On each form: the elements at the new length and above go, their slots
// cleared through the range-clear entry before the length falls (the verify
// arm, which the torture gate runs aborting, fails a slot dropped from the
// trace still holding an object); a not-configurable element stops it.
TEST(ElementTruncate, EachFormTruncatesAndClearsWhatItDrops) {
  for (GLECMA_ElementsForm form : {GLECMA_ELEMENTS_PACKED, GLECMA_ELEMENTS_HOLEY, GLECMA_ELEMENTS_SPARSE}) {
    WorldConfig c;
    c.verify = 2;
    World w(c);
    Scope scope(w.agent);
    GLECMA_Handle o = filled(w, form, 12);
    collect(w);
    uint64_t length = 0;
    glecma_elements_truncate(w.agent, o, 20, &length, nullptr);
    EXPECT_EQ(length, 20u) << "past the end: nothing goes";
    EXPECT_EQ(stats_of(w.agent, o).count, form == GLECMA_ELEMENTS_HOLEY ? 11u : 12u);
    glecma_elements_truncate(w.agent, o, 5, &length, nullptr);
    EXPECT_EQ(length, 5u);
    collect(w);
    for (uint64_t i = 5; i < 12; i++) {
      EXPECT_FALSE(has_own(w.agent, o, index_key(w.agent, i))) << i;
    }
    EXPECT_TRUE(has_own(w.agent, o, index_key(w.agent, 4)));
    glecma_elements_truncate(w.agent, o, 0, &length, nullptr);
    if (form == GLECMA_ELEMENTS_SPARSE) {
      EXPECT_EQ(length, 4u) << "element 3 is not configurable";
      EXPECT_TRUE(has_own(w.agent, o, index_key(w.agent, 3)));
      EXPECT_EQ(stats_of(w.agent, o).count, 4u);
    } else {
      EXPECT_EQ(length, 0u);
      EXPECT_EQ(stats_of(w.agent, o).form, GLECMA_ELEMENTS_NONE);
    }
    collect(w);
    EXPECT_EQ(w.stats().verify_violations, 0u);
  }
}

// The few indices that go are asked for one at a time, only where the elements are a map and they are few: the answers are
// the walk's, and a vector or a longer range is left alone.
TEST(ElementTruncate, AMapThatLosesAFewIndicesIsNotWalked) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle o = new_object(w.agent), v = new_object(w.agent);
  for (uint64_t i : {0u, 5u, 1000000u, 1000010u}) {
    ASSERT_TRUE(put(w.agent, o, index_key(w.agent, i), 1));
  }
  ASSERT_TRUE(put(w.agent, v, index_key(w.agent, 0), 1));
  uint32_t length = 7;
  EXPECT_FALSE(glecma_elements_truncate_few(w.agent, get(w.agent, v), 1, 0, &length)) << "a vector";
  EXPECT_FALSE(glecma_elements_truncate_few(w.agent, get(w.agent, o), 1000011, 1000011 - GLECMA_TRUNCATE_FEW - 1, &length)) << "one too many";
  EXPECT_EQ(length, 7u);
  EXPECT_EQ(stats_of(w.agent, o).count, 4u);
  EXPECT_TRUE(glecma_elements_truncate_few(w.agent, get(w.agent, o), 1000011, 1000011 - GLECMA_TRUNCATE_FEW, &length));
  EXPECT_EQ(length, 1000011u - GLECMA_TRUNCATE_FEW);
  EXPECT_EQ(stats_of(w.agent, o).count, 2u);
  ASSERT_TRUE(define(w.agent, o, index_key(w.agent, 9), data_desc(num(w.agent, 2), true, true, false)));
  ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 11), 1));
  EXPECT_TRUE(glecma_elements_truncate_few(w.agent, get(w.agent, o), 12, 3, &length));
  EXPECT_EQ(length, 10u) << "just past the element that cannot be deleted";
  EXPECT_FALSE(has_own(w.agent, o, index_key(w.agent, 11)));
  EXPECT_TRUE(has_own(w.agent, o, index_key(w.agent, 5)));
  collect(w);
  EXPECT_EQ(stats_of(w.agent, o).count, 3u);
}

// A weak read (an atom found again) and a range clear (a truncation of an element
// store) are not GC points of any kind: the heap's counts of points seen and
// acted on, and of collections and mark steps, do not move across them. The
// control is an allocation, which moves them.
TEST(ElementTruncate, AWeakReadAndARangeClearAreNotGcPoints) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle o = filled(w, GLECMA_ELEMENTS_PACKED, 12);
  GLECMA_Handle atom;
  ASSERT_EQ(glecma_atom_from_latin1(w.agent, reinterpret_cast<const uint8_t *>("kept"), 4, &atom, nullptr), GLECMA_OK);
  auto counts = [&w] {
    std::vector<uint64_t> c;
    for (int k = 0; k < GRHEAP_GC_POINT_KIND_COUNT; k++) {
      uint64_t seen = 0, acted = 0;
      EXPECT_EQ(grheap_gc_point_counts(w.heap, static_cast<GRHEAP_GcPointKind>(k), &seen, &acted), GRHEAP_OK);
      c.push_back(seen);
      c.push_back(acted);
    }
    GRHEAP_Stats st = w.stats();
    c.push_back(st.collections);
    c.push_back(st.mark_steps);
    return c;
  };
  std::vector<uint64_t> before = counts();
  GLECMA_Handle again;
  ASSERT_EQ(glecma_atom_from_latin1(w.agent, reinterpret_cast<const uint8_t *>("kept"), 4, &again, nullptr), GLECMA_OK);
  EXPECT_EQ(get(w.agent, again), get(w.agent, atom)) << "the weak read found the atom";
  uint64_t length = 0;
  glecma_elements_truncate(w.agent, o, 3, &length, nullptr);
  EXPECT_EQ(length, 3u);
  EXPECT_EQ(counts(), before) << "a weak read or a range clear acted as a GC point";
  GLECMA_Handle fresh;
  ASSERT_EQ(glecma_slots_new(w.agent, 1, &fresh, nullptr), GLECMA_OK);
  EXPECT_NE(counts(), before) << "the control: an allocation is a GC point";
}

/* ---- Walks and runs ------------------------------------------------------------------- */

// The nearest present index from either end, in every form, with a walk's list and without one, against the list of what is
// there; and elements added ahead of a walk, or deleted, are seen by it.
TEST(ElementWalks, SeekFindsWhatIsThereInEveryForm) {
  for (int kind = 0; kind < 4; kind++) { // none, a packed vector, a holey one, a map
    World w;
    Scope scope(w.agent);
    GLECMA_Handle o = new_object(w.agent);
    std::set<uint32_t> there;
    const uint64_t step = kind == 1 ? 1 : kind == 2 ? 3 : 700001;
    for (uint64_t i = 20; kind != 0 && i > 0; i--) {
      const uint64_t at = kind == 3 ? (i * 7 % 20) * step : (20 - i) * step;
      ASSERT_TRUE(put(w.agent, o, index_key(w.agent, at), 1));
      there.insert(static_cast<uint32_t>(at));
    }
    if (kind == 3) {
      ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 4294967294u), 1));
      there.insert(4294967294u);
    }
    ASSERT_EQ(stats_of(w.agent, o).form, kind == 0 ? GLECMA_ELEMENTS_NONE : kind == 1 ? GLECMA_ELEMENTS_PACKED : kind == 2 ? GLECMA_ELEMENTS_HOLEY : GLECMA_ELEMENTS_SPARSE);
    const auto seek = [&](GLECMA_Handle walk, uint32_t from, uint32_t to, bool backward) -> int64_t {
      Scope inner(w.agent);
      uint32_t at = 0;
      bool found = false;
      EXPECT_EQ(glecma_elements_seek(w.agent, o, walk, from, to, backward, &at, &found, nullptr, nullptr), GLECMA_OK);
      return found ? static_cast<int64_t>(at) : -1;
    };
    const auto list = [&] {
      GLECMA_Handle walk = GLECMA_NO_HANDLE;
      EXPECT_EQ(glecma_slots_new(w.agent, 3, &walk, nullptr), GLECMA_OK);
      return walk;
    };
    for (bool kept : {false, true}) {
      std::vector<uint32_t> up, down;
      GLECMA_Handle walk = kept ? list() : GLECMA_NO_HANDLE;
      for (int64_t at = seek(walk, 0, 4294967294u, false); at >= 0; at = at == 4294967294 ? -1 : seek(walk, static_cast<uint32_t>(at) + 1, 4294967294u, false)) {
        up.push_back(static_cast<uint32_t>(at));
        ASSERT_LE(up.size(), there.size());
      }
      walk = kept ? list() : GLECMA_NO_HANDLE;
      for (int64_t at = seek(walk, 0, 4294967294u, true); at >= 0; at = at == 0 ? -1 : seek(walk, 0, static_cast<uint32_t>(at) - 1, true)) {
        down.push_back(static_cast<uint32_t>(at));
        ASSERT_LE(down.size(), there.size());
      }
      EXPECT_EQ(up, std::vector<uint32_t>(there.begin(), there.end())) << kind << kept;
      EXPECT_EQ(down, std::vector<uint32_t>(there.rbegin(), there.rend())) << kind << kept;
    }
    if (kind == 3) {
      GLECMA_Handle walk = list();
      EXPECT_EQ(seek(walk, 1, 4294967294u, false), 700001);
      ASSERT_TRUE(put(w.agent, o, index_key(w.agent, 700005), 1));
      EXPECT_EQ(seek(walk, 700002, 4294967294u, false), 700005) << "added ahead of the walk";
      bool gone = false;
      ASSERT_EQ(glecma_object_delete(w.agent, o, index_key(w.agent, 1400002), &gone, nullptr), GLECMA_OK);
      collect(w);
      EXPECT_EQ(seek(walk, 700006, 4294967294u, false), 2100003) << "deleted ahead of the walk";
      EXPECT_EQ(seek(walk, 700006, 2100002, false), -1) << "none in the range";
    }
  }
}

// A run is the same as one store after another in its order, over elements that lie across each other too, and ends where a
// source element or a place to write is missing.
TEST(ElementWalks, ARunIsItsStoresInOrder) {
  for (bool backward : {false, true}) {
    for (uint32_t to = 0; to < 12; to++) {
      for (uint32_t from = 0; from < 12; from++) {
        World w;
        Scope scope(w.agent);
        GLECMA_Handle o = new_object(w.agent);
        std::vector<int32_t> model(20);
        for (int32_t i = 0; i < 20; i++) {
          ASSERT_TRUE(put(w.agent, o, index_key(w.agent, static_cast<uint64_t>(i)), i));
          model[static_cast<size_t>(i)] = i;
        }
        const GLECMA_Value word = get(w.agent, o);
        ASSERT_EQ(glecma_elements_overwrite_run(w.agent, word, to, word, from, GLECMA_UNDEFINED, 8, backward), 8u);
        for (uint32_t i = 0; i < 8; i++) {
          const uint32_t k = backward ? 7 - i : i;
          model[to + k] = model[from + k];
        }
        for (uint32_t i = 0; i < 20; i++) {
          ASSERT_EQ(get_value(w.agent, o, index_key(w.agent, i)), glecma_number_from_int32(model[i])) << to << " " << from << " " << backward << " " << i;
        }
      }
    }
  }
  World w;
  Scope scope(w.agent);
  GLECMA_Handle o = new_object(w.agent), hole = new_object(w.agent), map = filled(w, GLECMA_ELEMENTS_SPARSE, 12), out = new_object(w.agent);
  for (uint64_t i = 0; i < 10; i++) {
    ASSERT_TRUE(put(w.agent, o, index_key(w.agent, i), 1));
    if (i != 6) {
      ASSERT_TRUE(put(w.agent, hole, index_key(w.agent, i), 2));
    }
  }
  const auto run = [&](GLECMA_Handle t, uint32_t to, GLECMA_Handle s, uint32_t from, uint32_t count, bool backward) {
    return glecma_elements_overwrite_run(w.agent, get(w.agent, t), to, get(w.agent, s), from, GLECMA_UNDEFINED, count, backward);
  };
  EXPECT_EQ(run(o, 0, hole, 0, 10, false), 6u) << "up to the hole of the source";
  EXPECT_EQ(run(o, 0, hole, 0, 10, true), 3u) << "down to the hole of the source";
  EXPECT_EQ(run(hole, 0, o, 0, 10, false), 6u) << "up to the place that is not there";
  EXPECT_EQ(run(o, 5, o, 0, 10, false), 5u) << "up to the end";
  EXPECT_EQ(run(map, 0, o, 0, 3, false) + run(o, 0, map, 0, 3, false), 0u) << "a map is not written or read";
  EXPECT_EQ(glecma_elements_overwrite_run(w.agent, get(w.agent, o), 8, GLECMA_UNDEFINED, 0, glecma_number(9.0), 5, false), 2u) << "one value";
  EXPECT_EQ(get_value(w.agent, o, index_key(w.agent, 9)), glecma_number(9.0));
  uint32_t done = 9;
  ASSERT_TRUE(put(w.agent, out, index_key(w.agent, 0), 0));
  EXPECT_EQ(glecma_elements_append_run(w.agent, out, hole, 2, GLECMA_NO_HANDLE, 8, 100, &done, nullptr), GLECMA_OK);
  EXPECT_EQ(done, 4u) << "up to the hole";
  EXPECT_EQ(glecma_elements_append_run(w.agent, out, GLECMA_NO_HANDLE, 0, num(w.agent, 5), 3, 3, &done, nullptr), GLECMA_OK);
  EXPECT_EQ(done, 3u);
  EXPECT_EQ(glecma_elements_append_run(w.agent, out, out, 0, GLECMA_NO_HANDLE, 8, 8, &done, nullptr), GLECMA_OK);
  EXPECT_EQ(done, 8u) << "its own elements";
  EXPECT_EQ(stats_of(w.agent, out).count, 16u);
  EXPECT_EQ(stats_of(w.agent, out).form, GLECMA_ELEMENTS_PACKED);
  collect(w);
  EXPECT_EQ(get_value(w.agent, out, index_key(w.agent, 15)), glecma_number(5.0));
  EXPECT_EQ(glecma_elements_append_run(w.agent, out, map, 0, GLECMA_NO_HANDLE, 2, 2, &done, nullptr), GLECMA_OK);
  EXPECT_EQ(done, 0u) << "from a map";
}

/* ---- Index masking ------------------------------------------------------------------------ */

namespace {

// Two contexts of one group that differ only in the masking switch, each with
// an agent.
struct TwoContexts {
  CountingAllocator allocator;
  TestPages pages;
  GRCORE_Group * group = nullptr;
  GRCORE_Context * ctx[2] = {nullptr, nullptr};
  GRHEAP_Heap * heap[2] = {nullptr, nullptr};
  GLECMA_Agent * agent[2] = {nullptr, nullptr};

  TwoContexts() : pages(test_page_granule()) {
    EXPECT_EQ(grcore_group_create(allocator.get(), &pages.vtable, &group), GRCORE_OK);
    for (int i = 0; i < 2; i++) {
      GRCORE_Options * o = nullptr;
      EXPECT_EQ(grcore_options_create(nullptr, &o), GRCORE_OK);
      if (i == 1) {
        EXPECT_EQ(grcore_options_set_index_masking(o, false), GRCORE_OK);
      }
      EXPECT_EQ(grcore_context_create(group, o, &ctx[i]), GRCORE_OK);
      grcore_options_destroy(o);
      EXPECT_EQ(grheap_heap_create(ctx[i], nullptr, &heap[i]), GRHEAP_OK);
      EXPECT_EQ(glecma_agent_attach(ctx[i], nullptr, &agent[i]), GLECMA_OK);
    }
  }
  ~TwoContexts() {
    for (int i = 0; i < 2; i++) {
      EXPECT_EQ(grcore_context_destroy(ctx[i]), GRCORE_OK);
    }
    EXPECT_EQ(grcore_group_destroy(group), GRCORE_OK);
  }
};

}  // namespace

// For every helper that checks a bound: an index the check would refuse is
// masked to slot 0 under the policy on, and left as it is with the policy
// off, in two contexts of one group that differ only in the switch. The
// elements read and write the same in both.
TEST(ElementMasking, EveryHelperMasksUnderThePolicyAndOnlyUnderIt) {
  TwoContexts t;
  EXPECT_TRUE(grcore_context_index_masking(t.ctx[0])) << "on by default";
  EXPECT_FALSE(grcore_context_index_masking(t.ctx[1]));
  for (int i = 0; i < 2; i++) {
    GLECMA_Agent * agent = t.agent[i];
    Scope scope(agent);
    GLECMA_Handle vector = new_object(agent);
    for (int k = 0; k < 6; k++) {
      ASSERT_TRUE(put(agent, vector, index_key(agent, static_cast<uint64_t>(k)), k));
    }
    GLECMA_Handle map = new_object(agent);
    for (int k = 0; k < 6; k++) {
      ASSERT_TRUE(put(agent, map, index_key(agent, static_cast<uint64_t>(k) * 100000u), k));
    }
    ASSERT_EQ(stats_of(agent, vector).form, GLECMA_ELEMENTS_PACKED);
    ASSERT_EQ(stats_of(agent, map).form, GLECMA_ELEMENTS_SPARSE);
    for (int h = 0; h < GLECMA_ELEMENT_HELPER_COUNT; h++) {
      auto helper = static_cast<GLECMA_ElementHelper>(h);
      GLECMA_Handle o = helper == GLECMA_ELEMENT_HELPER_SPARSE ? map : vector;
      GLECMA_ElementStats st = stats_of(agent, o);
      uint32_t bound = helper == GLECMA_ELEMENT_HELPER_ADD ? st.capacity : st.length;
      for (uint32_t index : {bound, bound + 1u, bound + 1000u, UINT32_C(0xFFFFFFFF)}) {
        uint64_t slot = 99;
        ASSERT_TRUE(glecma_elements_probe(agent, get(agent, o), helper, index, &slot));
        EXPECT_EQ(slot, i == 0 ? 0u : index) << glecma_element_helper_name(helper) << " in context " << i;
      }
      uint64_t slot = 99;
      ASSERT_TRUE(glecma_elements_probe(agent, get(agent, o), helper, bound - 1u, &slot));
      EXPECT_EQ(slot, bound - 1u) << "an index in range is itself under either policy";
    }
    for (int k = 0; k < 6; k++) {
      EXPECT_EQ(get_value(agent, vector, index_key(agent, static_cast<uint64_t>(k))), glecma_number_from_int32(k));
      EXPECT_EQ(get_value(agent, map, index_key(agent, static_cast<uint64_t>(k) * 100000u)),
          glecma_number_from_int32(k));
    }
  }
  EXPECT_EQ(glecma_element_helper_name(GLECMA_ELEMENT_HELPER_COUNT), nullptr);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
