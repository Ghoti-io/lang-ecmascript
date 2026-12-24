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

// Ordinary objects: the heap types, the root shape of each object type,
// shapes shared and immutable once shared, the weak transition table and the
// collection of shapes nothing reaches, slot storage inline and out of line,
// the dictionary form, the order of own keys, the object_properties option,
// the location record and the fast paths, the watched variant, and the lazy
// data slot. Every suite uses the fixture, so the torture gates run them
// again with a collection, a move or a marking step at every GC point, and
// with weak slots poisoned.

#include "../agent_fixture.h"
#include "../object_helpers.h"

#include "agent/agent_internal.h"
#include "key/key_internal.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/weak.h>

#include <string>
#include <vector>

using namespace glecma_test;

namespace {

void thresholds(GLECMA_Agent * agent, uint32_t dictionary, uint32_t fanout, uint32_t inline_slots) {
  GLECMA_ShapeThresholds t{dictionary, fanout, inline_slots};
  ASSERT_EQ(glecma_agent_set_shape_thresholds(agent, &t), GLECMA_OK);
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

uint64_t live_objects(World & w) {
  return w.stats().live_objects;
}

}  // namespace

/* ---- The heap types --------------------------------------------------------------------- */

TEST(ObjectTypes, EveryTypeIsValidNamesTheCodecAndHasImageHooks) {
  for (const GRHEAP_Type * t : {glecma_object_type(), glecma_shape_type(), glecma_property_table_type(),
           glecma_transition_table_type(), glecma_named_store_type(), glecma_dictionary_type(),
           glecma_accessor_pair_type(), glecma_proto_info_type(), glecma_cell_dependents_type(),
           glecma_validity_cell_type()}) {
    EXPECT_TRUE(grheap_type_valid(t)) << t->name;
    EXPECT_EQ(t->codec, &glecma_value_codec) << t->name;
    EXPECT_NE(t->snapshot, nullptr) << t->name;
    EXPECT_NE(t->restore, nullptr) << t->name;
  }
  // The two weak lists are weak arrays of encoded words, written weak by the
  // heap: a shape's children and a prototype's cells are never held by them.
  for (const GRHEAP_Type * t : {glecma_transition_table_type(), glecma_cell_dependents_type()}) {
    ASSERT_NE(t->weak, nullptr) << t->name;
    EXPECT_EQ(t->weak->kind, GRHEAP_WEAK_ARRAY) << t->name;
    EXPECT_TRUE(t->weak->encoded) << t->name;
    EXPECT_EQ(t->trace, nullptr) << t->name << ": its slots are the heap's to trace";
  }
}

// Each object type has a root shape of its own, kept in the record (the slot
// object reached from the well-known symbols' root slot), and an object of a
// type made with a null prototype has it.
TEST(ObjectTypes, EachTypeHasItsOwnRootShapeKeptByTheRecord) {
  World w;
  Scope scope(w.agent);
  GLECMA_ObjectTypeIdentity a{1, 1, "test type a", 1};
  GLECMA_ObjectTypeIdentity b{2, 1, "test type b", 1};
  uint32_t ta = 0, tb = 0, again = 0, ord = 99;
  ASSERT_EQ(glecma_object_type_register(w.agent, &a, &ta, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_object_type_register(w.agent, &b, &tb, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_object_type_register(w.agent, &a, &again, nullptr), GLECMA_OK);
  GLECMA_ObjectTypeIdentity ordinary{0, 0, "lang-ecmascript ordinary object", 1};
  ASSERT_EQ(glecma_object_type_register(w.agent, &ordinary, &ord, nullptr), GLECMA_OK);
  EXPECT_EQ(again, ta) << "one identity, one ordinal";
  EXPECT_EQ(ord, GLECMA_OBJECT_TYPE_ORDINARY);
  EXPECT_NE(ta, tb);
  // The engine's own fifteen (the native function, the error, the script function, the mapped arguments object, the
  // native constructor, the array, the string, the module namespace, the ArrayBuffer, the SharedArrayBuffer, the typed array
  // and the DataView object, and the three kinds of proxy) are registered when the agent attaches.
  EXPECT_EQ(glecma_object_type_count(w.agent), 18u);
  GLECMA_Handle o = new_object(w.agent);
  GLECMA_Handle x = new_object(w.agent, GLECMA_NO_HANDLE, ta);
  GLECMA_Handle y = new_object(w.agent, GLECMA_NO_HANDLE, tb);
  collect(w);
  std::vector<GLECMA_Value> roots;
  for (auto [h, t] : {std::pair{o, GLECMA_OBJECT_TYPE_ORDINARY}, std::pair{x, ta}, std::pair{y, tb}}) {
    GLECMA_Value s = shape_of(w.agent, h);
    EXPECT_EQ(s, glecma_shape_value_root(w.agent, t)) << t;
    EXPECT_EQ(glecma_shape_value_type(s), t);
    roots.push_back(s);
  }
  EXPECT_NE(roots[0], roots[1]);
  EXPECT_NE(roots[1], roots[2]);
  EXPECT_NE(roots[0], roots[2]);
  // An object of a registered type with a prototype: its type's tree.
  GLECMA_Handle z = new_object(w.agent, o, ta);
  EXPECT_EQ(glecma_shape_value_type(shape_of(w.agent, z)), ta);
  EXPECT_EQ(get_value(w.agent, z, name_key(w.agent, "nothing")), GLECMA_UNDEFINED);
  // A type not registered is refused.
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_object_new(w.agent, 18, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_ERR_INVALID);
}

/* ---- Shapes ------------------------------------------------------------------------------ */

TEST(Shapes, TheSameAdditionsInTheSameOrderShareAShape) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a = name_key(w.agent, "a"), b = name_key(w.agent, "b");
  GLECMA_Handle p = new_object(w.agent), q = new_object(w.agent), r = new_object(w.agent);
  EXPECT_EQ(shape_of(w.agent, p), shape_of(w.agent, q));
  ASSERT_TRUE(put(w.agent, p, a, 1));
  ASSERT_TRUE(put(w.agent, p, b, 2));
  ASSERT_TRUE(put(w.agent, q, a, 3));
  ASSERT_TRUE(put(w.agent, q, b, 4));
  ASSERT_TRUE(put(w.agent, r, b, 5));
  ASSERT_TRUE(put(w.agent, r, a, 6));
  EXPECT_EQ(shape_of(w.agent, p), shape_of(w.agent, q));
  EXPECT_NE(shape_of(w.agent, p), shape_of(w.agent, r)) << "another order is another shape";
  // Objects made with one prototype share its initial shape.
  GLECMA_Handle c1 = new_object(w.agent, p), c2 = new_object(w.agent, p);
  EXPECT_EQ(shape_of(w.agent, c1), shape_of(w.agent, c2));
  EXPECT_NE(shape_of(w.agent, c1), shape_of(w.agent, new_object(w.agent)));
  EXPECT_FALSE(glecma_object_is_dictionary(get(w.agent, p)));
}

// A change to one object never reaches another that had its shape: each
// moves by a transition, and the shape it left is as it was.
TEST(Shapes, AShapeIsNeverChangedOnceShared) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a = name_key(w.agent, "a"), b = name_key(w.agent, "b"), c = name_key(w.agent, "c");
  GLECMA_Handle p = new_object(w.agent), q = new_object(w.agent);
  for (GLECMA_Handle o : {p, q}) {
    ASSERT_TRUE(put(w.agent, o, a, 1));
    ASSERT_TRUE(put(w.agent, o, b, 2));
    ASSERT_TRUE(put(w.agent, o, c, 3));
  }
  GLECMA_Handle shared = hold(w.agent, shape_of(w.agent, p));
  auto same = [&]() {
    EXPECT_EQ(shape_of(w.agent, p), get(w.agent, shared));
    EXPECT_EQ(glecma_object_property_count(get(w.agent, p)), 3u);
    for (GLECMA_Handle k : {a, b, c}) {
      GLECMA_OwnPeek pk = glecma_object_peek(w.agent, get(w.agent, p), get(w.agent, k), nullptr);
      EXPECT_TRUE(pk.found);
      EXPECT_EQ(pk.attributes, GLECMA_ATTR_ALL);
      EXPECT_EQ(pk.kind, GLECMA_PROP_DATA);
      EXPECT_EQ(pk.watch, 0);
    }
  };
  ASSERT_TRUE(define(w.agent, q, b, data_desc(num(w.agent, 9), false, true, true)));
  same();
  bool found = false;
  ASSERT_EQ(glecma_object_set_watch_bits(w.agent, q, a, GLECMA_WATCH_WRITE, &found, nullptr), GLECMA_OK);
  same();
  ASSERT_EQ(glecma_object_set_integrity(w.agent, q, GLECMA_INTEGRITY_FROZEN, nullptr), GLECMA_OK);
  same();
  GLECMA_Handle q2 = new_object(w.agent);
  for (GLECMA_Handle k : {a, b, c}) {
    ASSERT_TRUE(put(w.agent, q2, k, 0));
  }
  ASSERT_TRUE(del_prop(w.agent, q2, c));
  same();
  ASSERT_TRUE(del_prop(w.agent, q2, a));
  same();
  bool ok = false;
  ASSERT_EQ(glecma_object_set_prototype(w.agent, q2, p, &ok, nullptr), GLECMA_OK);
  same();
  ASSERT_EQ(glecma_object_prevent_extensions(w.agent, q2, nullptr), GLECMA_OK);
  same();
}

// The transition table holds its children weakly: shapes no object reaches
// are collected, and the table holds no more than the threshold.
TEST(Shapes, AShapeNothingReachesIsCollectedAndItsSlotCleared) {
  World w;
  Scope scope(w.agent);
  thresholds(w.agent, 128, 1u << 30, 4);
  GLECMA_Handle root = hold(w.agent, shape_of(w.agent, new_object(w.agent)));
  const uint32_t n = tortured() ? 40 : 2000;
  {
    Scope inner(w.agent);
    for (uint32_t i = 0; i < n; i++) {
      Scope each(w.agent);
      ASSERT_TRUE(put(w.agent, new_object(w.agent), name_key(w.agent, "k" + std::to_string(i)), 1));
    }
    uint32_t live = 0, capacity = 0;
    glecma_shape_transition_stats(w.agent, get(w.agent, root), &live, &capacity);
    EXPECT_GE(capacity, live);
  }
  collect(w);
  uint32_t live = 0, capacity = 0;
  glecma_shape_transition_stats(w.agent, get(w.agent, root), &live, &capacity);
  EXPECT_EQ(live, 0u) << "every child was unreachable";
  // A child an object still has survives, and is found again.
  GLECMA_Handle k = name_key(w.agent, "kept");
  GLECMA_Handle o = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, o, k, 1));
  collect(w);
  glecma_shape_transition_stats(w.agent, get(w.agent, root), &live, &capacity);
  EXPECT_EQ(live, 1u);
  GLECMA_Handle o2 = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, o2, k, 2));
  EXPECT_EQ(shape_of(w.agent, o2), shape_of(w.agent, o));
}

// A table counts its live children from the heap's cleared report: after
// every collection the count is the number a weak read of every slot finds,
// through children made, dropped, kept and tables built again, whatever the
// environment's torture mode does.
TEST(Shapes, TheChildCountTheReportKeepsIsTheCountByWeakRead) {
  World w;
  Scope scope(w.agent);
  thresholds(w.agent, 128, 1u << 20, 4);
  GLECMA_Handle root = hold(w.agent, shape_of(w.agent, new_object(w.agent)));
  const int rounds = tortured() ? 3 : 30;
  GLECMA_Handle keep;
  ASSERT_EQ(glecma_slots_new(w.agent, static_cast<uint32_t>(rounds), &keep, nullptr), GLECMA_OK);
  uint32_t kept = 0;
  for (int r = 0; r < rounds; r++) {
    {
      Scope inner(w.agent);
      for (int i = 0; i < 10 + r; i++) {
        ASSERT_TRUE(put(w.agent, new_object(w.agent), name_key(w.agent, "d" + std::to_string(r) + "_" + std::to_string(i)), 1));
      }
    }
    Scope inner(w.agent);
    GLECMA_Handle o = new_object(w.agent);
    ASSERT_TRUE(put(w.agent, o, name_key(w.agent, "k" + std::to_string(r)), 1));
    ASSERT_EQ(glecma_slots_set(w.agent, keep, static_cast<uint32_t>(r), get(w.agent, o)), GLECMA_OK);
    kept++;
    collect(w);
    uint32_t live = 0, capacity = 0;
    glecma_shape_transition_stats(w.agent, get(w.agent, root), &live, &capacity);
    EXPECT_EQ(live, glecma_shape_transition_count_by_read(w.agent, get(w.agent, root))) << r;
    EXPECT_EQ(live, kept) << r;
  }
}

// A million objects, each with a key of its own: the shapes they leave
// behind are collected, so what the heap holds stays bounded however many
// are made. A table that held its children strongly would keep every one.
TEST(Shapes, AMillionOneOffShapesLeaveTheHeapBounded) {
  World w(steady());
  Scope scope(w.agent);
  thresholds(w.agent, 128, 1u << 30, 4);
  const uint32_t n = tortured() ? 200 : 1000000;
  // Collected often enough that the root's table, scanned on each add, stays
  // short; a table that kept its children would grow past the bound anyway.
  const uint32_t every = tortured() ? 50 : 512;
  uint64_t most = 0;
  for (uint32_t i = 0; i < n; i++) {
    Scope each(w.agent);
    ASSERT_TRUE(put(w.agent, new_object(w.agent), name_key(w.agent, "one" + std::to_string(i)), 1));
    if (i % every == every - 1) {
      collect(w);
      most = std::max(most, live_objects(w));
      // The root's table is sized from its live count: a count that kept
      // dead children would grow it with every rebuild.
      uint32_t live = 0, capacity = 0;
      glecma_shape_transition_stats(w.agent, glecma_shape_value_root(w.agent, GLECMA_OBJECT_TYPE_ORDINARY), &live,
          &capacity);
      ASSERT_LT(capacity, 4096u) << "at " << i << ": the table grew with children it no longer has";
    }
  }
  EXPECT_LT(most, uint64_t{4096}) << "the shapes of objects nobody holds were kept";
  uint32_t live = 0, capacity = 0;
  collect(w);
  glecma_shape_transition_stats(w.agent, glecma_shape_value_root(w.agent, GLECMA_OBJECT_TYPE_ORDINARY), &live,
      &capacity);
  EXPECT_EQ(live, 0u);
  EXPECT_LT(capacity, 4096u) << "the table grew with children it no longer has";
}

/* ---- Storage ----------------------------------------------------------------------------- */

TEST(Storage, SlotsInlineAndOutOfLineHoldTheirValuesAcrossCollections) {
  for (uint32_t inline_slots : {0u, 4u, 8u}) {
    World w;
    Scope scope(w.agent);
    thresholds(w.agent, 128, 64, inline_slots);
    GLECMA_Handle o = new_object(w.agent);
    const int n = 40;
    for (int i = 0; i < n; i++) {
      ASSERT_TRUE(put(w.agent, o, name_key(w.agent, "p" + std::to_string(i)), i * 7));
    }
    collect(w);
    for (int i = 0; i < n; i++) {
      EXPECT_EQ(get_value(w.agent, o, name_key(w.agent, "p" + std::to_string(i))), glecma_number_from_int32(i * 7))
          << inline_slots << " " << i;
    }
    EXPECT_EQ(glecma_object_property_count(get(w.agent, o)), static_cast<uint32_t>(n));
    EXPECT_FALSE(glecma_object_is_dictionary(get(w.agent, o)));
  }
}

// Deleting the last property added takes the object back to the shape it
// had, and gives its slot back; any other delete makes it a dictionary.
TEST(Storage, DeletingTheLastPropertyGoesBackAndAnyOtherMakesADictionary) {
  for (uint32_t inline_slots : {0u, 1u, 4u}) {
    World w;
    Scope scope(w.agent);
    thresholds(w.agent, 128, 64, inline_slots);
    GLECMA_Handle a = name_key(w.agent, "a"), b = name_key(w.agent, "b"), c = name_key(w.agent, "c");
    GLECMA_Handle o = new_object(w.agent);
    ASSERT_TRUE(put(w.agent, o, a, 1));
    GLECMA_Handle after_a = hold(w.agent, shape_of(w.agent, o));
    ASSERT_TRUE(put(w.agent, o, b, 2));
    ASSERT_TRUE(del_prop(w.agent, o, b));
    EXPECT_EQ(shape_of(w.agent, o), get(w.agent, after_a));
    EXPECT_FALSE(glecma_object_is_dictionary(get(w.agent, o)));
    ASSERT_TRUE(put(w.agent, o, b, 2));
    ASSERT_TRUE(put(w.agent, o, c, 3));
    ASSERT_TRUE(del_prop(w.agent, o, b));
    EXPECT_TRUE(glecma_object_is_dictionary(get(w.agent, o)));
    std::vector<GLECMA_Value> keys = own_keys(w.agent, o);
    ASSERT_EQ(keys.size(), 2u);
    EXPECT_EQ(keys[0], get(w.agent, a));
    EXPECT_EQ(keys[1], get(w.agent, c));
    ASSERT_TRUE(put(w.agent, o, b, 4));
    keys = own_keys(w.agent, o);
    ASSERT_EQ(keys.size(), 3u);
    EXPECT_EQ(keys[2], get(w.agent, b)) << "a property made again is the newest";
    EXPECT_EQ(get_value(w.agent, o, b), glecma_number_from_int32(4));
    EXPECT_EQ(get_value(w.agent, o, c), glecma_number_from_int32(3));
  }
}

// What a deleted property held is collected: its slot (or its dictionary
// entry) was cleared, not left behind the count.
TEST(Storage, ADeletedPropertysValueIsCollected) {
  for (bool dictionary : {false, true}) {
    for (int which = 0; which < 3; which++) { // the first, a middle and the last
      World w(steady());
      Scope scope(w.agent);
      thresholds(w.agent, dictionary ? 0u : 128u, 64, 2);
      GLECMA_Handle o = new_object(w.agent);
      std::vector<GLECMA_Handle> keys;
      for (int i = 0; i < 5; i++) {
        keys.push_back(name_key(w.agent, "v" + std::to_string(i)));
        Scope inner(w.agent);
        ASSERT_TRUE(define(w.agent, o, keys.back(), data_desc(new_object(w.agent))));
      }
      int at = which == 0 ? 0 : which == 1 ? 2 : 4;
      collect(w);
      uint64_t before = live_objects(w);
      ASSERT_TRUE(del_prop(w.agent, o, keys[at]));
      collect(w);
      EXPECT_LT(live_objects(w), before) << "the value of a deleted property is still reached; " << dictionary << " "
                                         << which;
      for (int i = 0; i < 5; i++) {
        EXPECT_EQ(glecma_object_peek(w.agent, get(w.agent, o), get(w.agent, keys[i]), nullptr).found, i != at);
      }
    }
  }
}

TEST(Storage, TheThresholdsChooseTheDictionaryForm) {
  World w;
  Scope scope(w.agent);
  GLECMA_ShapeThresholds t{};
  glecma_agent_shape_thresholds(w.agent, &t);
  EXPECT_EQ(t.dictionary_properties, GLECMA_SHAPE_DICTIONARY_PROPERTIES);
  EXPECT_EQ(t.transition_fanout, GLECMA_SHAPE_TRANSITION_FANOUT);
  EXPECT_EQ(t.inline_slots, GLECMA_OBJECT_INLINE_SLOTS);
  GLECMA_ShapeThresholds bad{1, 1, GLECMA_OBJECT_INLINE_SLOTS_MAX + 1};
  EXPECT_EQ(glecma_agent_set_shape_thresholds(w.agent, &bad), GLECMA_ERR_INVALID);
  // Past the property threshold.
  thresholds(w.agent, 3, 64, 4);
  GLECMA_Handle o = new_object(w.agent);
  for (int i = 0; i < 3; i++) {
    ASSERT_TRUE(put(w.agent, o, name_key(w.agent, "t" + std::to_string(i)), i));
  }
  EXPECT_FALSE(glecma_object_is_dictionary(get(w.agent, o)));
  ASSERT_TRUE(put(w.agent, o, name_key(w.agent, "t3"), 3));
  EXPECT_TRUE(glecma_object_is_dictionary(get(w.agent, o)));
  // Past the fan-out: a shape with one child makes no second. A new
  // prototype's initial shape has no child yet.
  thresholds(w.agent, 128, 1, 4);
  GLECMA_Handle fresh = new_object(w.agent);
  GLECMA_Handle p = new_object(w.agent, fresh), q = new_object(w.agent, fresh);
  ASSERT_TRUE(put(w.agent, p, name_key(w.agent, "f1"), 1));
  ASSERT_TRUE(put(w.agent, q, name_key(w.agent, "f2"), 2));
  EXPECT_FALSE(glecma_object_is_dictionary(get(w.agent, p)));
  EXPECT_TRUE(glecma_object_is_dictionary(get(w.agent, q)));
  EXPECT_EQ(get_value(w.agent, q, name_key(w.agent, "f2")), glecma_number_from_int32(2));
  // Zero: every object with a property is a dictionary.
  thresholds(w.agent, 0, 64, 4);
  GLECMA_Handle r = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, r, name_key(w.agent, "z"), 1));
  EXPECT_TRUE(glecma_object_is_dictionary(get(w.agent, r)));
}

// Array indices ascending, then strings (an integer index past the array
// range among them) in creation order, then symbols in creation order; in
// both forms.
TEST(Storage, OwnKeysAreIndicesThenStringsThenSymbols) {
  for (uint32_t dictionary : {128u, 0u}) {
    World w;
    Scope scope(w.agent);
    thresholds(w.agent, dictionary, 64, 4);
    GLECMA_Handle o = new_object(w.agent);
    GLECMA_Handle s1 = symbol_key(w.agent, "s1"), s2 = symbol_key(w.agent, "s2");
    GLECMA_Handle big = index_key(w.agent, UINT64_C(4294967295));
    GLECMA_Handle top = index_key(w.agent, UINT64_C(4294967294));
    std::vector<GLECMA_Handle> order = {s2, name_key(w.agent, "z"), index_key(w.agent, 7), big,
        index_key(w.agent, 0), s1, name_key(w.agent, "a"), top, index_key(w.agent, 30)};
    for (GLECMA_Handle k : order) {
      ASSERT_TRUE(put(w.agent, o, k, 1));
    }
    for (int i = 0; i < 20; i++) {
      ASSERT_TRUE(put(w.agent, o, index_key(w.agent, static_cast<uint64_t>(100 - i)), i));
    }
    std::vector<GLECMA_Value> keys = own_keys(w.agent, o);
    std::vector<GLECMA_Value> want = {get(w.agent, index_key(w.agent, 0)), get(w.agent, index_key(w.agent, 7)),
        get(w.agent, index_key(w.agent, 30))};
    for (int i = 19; i >= 0; i--) {
      want.push_back(glecma_key_of_index(static_cast<uint64_t>(100 - i)));
    }
    want.push_back(get(w.agent, top));
    want.push_back(get(w.agent, name_key(w.agent, "z")));
    want.push_back(get(w.agent, big));
    want.push_back(get(w.agent, name_key(w.agent, "a")));
    want.push_back(get(w.agent, s2));
    want.push_back(get(w.agent, s1));
    EXPECT_EQ(keys, want) << dictionary;
  }
}

/* ---- object_properties -------------------------------------------------------------------- */

TEST(ObjectProperties, TheOptionHasItsDefaultAndMaximum) {
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_OBJECT_PROPERTIES), "object_properties");
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_OBJECT_PROPERTIES), UINT64_C(1) << 24);
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_OBJECT_PROPERTIES), UINT64_C(1) << 30);
}

// The cap accepted, one past it refused in both forms, by a define, a set
// and a lazy define, with the option's name and nothing changed.
TEST(ObjectProperties, TheCapIsAcceptedAndOnePastRefusedInBothForms) {
  const uint64_t cap = 6;
  for (uint32_t dictionary : {128u, 0u, 3u}) {
    WorldConfig c;
    c.engine_options = [](GRCORE_Options * o) {
      ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_OBJECT_PROPERTIES, 6), GLECMA_OK);
    };
    World w(c);
    Scope scope(w.agent);
    thresholds(w.agent, dictionary, 64, 4);
    GLECMA_Handle o = new_object(w.agent);
    for (uint64_t i = 0; i < cap; i++) {
      ASSERT_TRUE(put(w.agent, o, name_key(w.agent, "c" + std::to_string(i)), 1)) << i;
    }
    GLECMA_Handle extra = name_key(w.agent, "one past");
    GLECMA_Handle shape = hold(w.agent, shape_of(w.agent, o));
    GLECMA_PropertyDescriptor d = data_desc(num(w.agent, 1));
    bool ok = true;
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_object_define_own_property(w.agent, o, extra, &d, &ok, &f), GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "object_properties");
    GLECMA_SetResult sr{};
    f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_object_set(w.agent, o, extra, num(w.agent, 1), o, &sr, &f), GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "object_properties");
    f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_object_define_lazy(w.agent, o, extra, GLECMA_ATTR_ALL, GLECMA_MATERIALIZER_TEST_DIGITS,
                  glecma_number_from_int32(1), &ok, &f),
        GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "object_properties");
    EXPECT_EQ(glecma_object_property_count(get(w.agent, o)), cap);
    EXPECT_EQ(shape_of(w.agent, o), get(w.agent, shape));
    EXPECT_FALSE(glecma_object_peek(w.agent, get(w.agent, o), get(w.agent, extra), nullptr).found);
    // A delete makes room again; an existing property is still written.
    ASSERT_TRUE(del_prop(w.agent, o, name_key(w.agent, "c0")));
    EXPECT_TRUE(put(w.agent, o, extra, 2));
    EXPECT_TRUE(set_value(w.agent, o, extra, num(w.agent, 3)));
  }
}

/* ---- The location record ------------------------------------------------------------------ */

TEST(Location, ARecordIsValidUntilTheHoldersShapeChanges) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a = name_key(w.agent, "a"), b = name_key(w.agent, "b");
  GLECMA_Handle proto = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, proto, b, 20));
  GLECMA_Handle o = new_object(w.agent, proto);
  for (int i = 0; i < 6; i++) { // past the inline slots
    ASSERT_TRUE(put(w.agent, o, name_key(w.agent, "x" + std::to_string(i)), i));
  }
  ASSERT_TRUE(put(w.agent, o, a, 10));
  GLECMA_PropertyLocation loc{};
  ASSERT_EQ(glecma_object_lookup(w.agent, o, a, &loc, nullptr), GLECMA_OK);
  ASSERT_TRUE(loc.found);
  ASSERT_TRUE(loc.issued);
  EXPECT_EQ(get(w.agent, loc.holder), get(w.agent, o));
  bool taken = false;
  GLECMA_Handle v;
  collect(w);
  ASSERT_EQ(glecma_location_load(w.agent, &loc, &taken, &v, nullptr), GLECMA_OK);
  EXPECT_TRUE(taken);
  EXPECT_EQ(get(w.agent, v), glecma_number_from_int32(10));
  ASSERT_EQ(glecma_location_store(w.agent, &loc, num(w.agent, 11), &taken), GLECMA_OK);
  EXPECT_TRUE(taken);
  EXPECT_EQ(get_value(w.agent, o, a), glecma_number_from_int32(11));
  // Found on the prototype: the holder is the prototype.
  GLECMA_PropertyLocation on_proto{};
  ASSERT_EQ(glecma_object_lookup(w.agent, o, b, &on_proto, nullptr), GLECMA_OK);
  ASSERT_TRUE(on_proto.issued);
  EXPECT_EQ(get(w.agent, on_proto.holder), get(w.agent, proto));
  ASSERT_EQ(glecma_location_load(w.agent, &on_proto, &taken, &v, nullptr), GLECMA_OK);
  EXPECT_EQ(get(w.agent, v), glecma_number_from_int32(20));
  // A shape change ends the record.
  ASSERT_TRUE(put(w.agent, o, name_key(w.agent, "later"), 1));
  EXPECT_FALSE(glecma_location_valid(w.agent, &loc));
  ASSERT_EQ(glecma_location_load(w.agent, &loc, &taken, &v, nullptr), GLECMA_OK);
  EXPECT_FALSE(taken);
  ASSERT_EQ(glecma_location_store(w.agent, &loc, num(w.agent, 12), &taken), GLECMA_OK);
  EXPECT_FALSE(taken);
  // A record whose holder is a prototype ends when the prototype's own shape changes.
  EXPECT_TRUE(glecma_location_valid(w.agent, &on_proto));
  ASSERT_TRUE(put(w.agent, proto, name_key(w.agent, "added_to_proto"), 1));
  EXPECT_FALSE(glecma_location_valid(w.agent, &on_proto));
  ASSERT_EQ(glecma_object_lookup(w.agent, o, b, &on_proto, nullptr), GLECMA_OK);
  ASSERT_TRUE(on_proto.issued);
  // A read-only slot takes no fast store.
  ASSERT_TRUE(define(w.agent, proto, b, data_desc(num(w.agent, 21), false, true, true)));
  ASSERT_EQ(glecma_object_lookup(w.agent, o, b, &on_proto, nullptr), GLECMA_OK);
  ASSERT_TRUE(on_proto.issued);
  ASSERT_EQ(glecma_location_store(w.agent, &on_proto, num(w.agent, 22), &taken), GLECMA_OK);
  EXPECT_FALSE(taken);
  // Absent: not found.
  ASSERT_EQ(glecma_object_lookup(w.agent, o, name_key(w.agent, "absent"), &loc, nullptr), GLECMA_OK);
  EXPECT_FALSE(loc.found);
  EXPECT_FALSE(loc.issued);
}

TEST(Location, ADictionaryHolderIsFoundButIssuesNoRecord) {
  World w;
  Scope scope(w.agent);
  thresholds(w.agent, 0, 64, 4);
  GLECMA_Handle o = new_object(w.agent);
  GLECMA_Handle a = name_key(w.agent, "a");
  ASSERT_TRUE(put(w.agent, o, a, 1));
  GLECMA_PropertyLocation loc{};
  ASSERT_EQ(glecma_object_lookup(w.agent, o, a, &loc, nullptr), GLECMA_OK);
  EXPECT_TRUE(loc.found);
  EXPECT_FALSE(loc.issued);
  bool taken = true;
  GLECMA_Handle v;
  ASSERT_EQ(glecma_location_load(w.agent, &loc, &taken, &v, nullptr), GLECMA_OK);
  EXPECT_FALSE(taken);
}

/* ---- The watch bits -------------------------------------------------------------------------- */

// The watched variant is reached by a transition: another object with the
// shape is untouched, the shape carries the bits while a key does, and no
// record is issued for it.
TEST(Watch, TheWatchedVariantIsATransitionAndIssuesNoRecord) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a = name_key(w.agent, "a"), b = name_key(w.agent, "b");
  GLECMA_Handle p = new_object(w.agent), q = new_object(w.agent);
  for (GLECMA_Handle o : {p, q}) {
    ASSERT_TRUE(put(w.agent, o, a, 1));
    ASSERT_TRUE(put(w.agent, o, b, 2));
  }
  GLECMA_Handle shared = hold(w.agent, shape_of(w.agent, p)); // a handle: the shape may move
  bool found = false;
  ASSERT_EQ(glecma_object_set_watch_bits(w.agent, p, a, GLECMA_WATCH_WRITE | GLECMA_WATCH_READ, &found, nullptr),
      GLECMA_OK);
  EXPECT_TRUE(found);
  EXPECT_NE(shape_of(w.agent, p), get(w.agent, shared));
  EXPECT_EQ(shape_of(w.agent, q), get(w.agent, shared));
  EXPECT_EQ(glecma_object_watch_bits(w.agent, p), GLECMA_WATCH_WRITE | GLECMA_WATCH_READ);
  EXPECT_EQ(glecma_object_watch_bits(w.agent, q), 0u);
  EXPECT_EQ(glecma_object_peek(w.agent, get(w.agent, p), get(w.agent, a), nullptr).watch,
      GLECMA_WATCH_WRITE | GLECMA_WATCH_READ);
  // No record for either key of a watched shape.
  for (GLECMA_Handle k : {a, b}) {
    GLECMA_PropertyLocation loc{};
    ASSERT_EQ(glecma_object_lookup(w.agent, p, k, &loc, nullptr), GLECMA_OK);
    EXPECT_TRUE(loc.found);
    EXPECT_FALSE(loc.issued) << "a record for a watched shape";
  }
  // Nor through a prototype that is watched.
  GLECMA_Handle child = new_object(w.agent, p);
  GLECMA_PropertyLocation loc{};
  ASSERT_EQ(glecma_object_lookup(w.agent, child, b, &loc, nullptr), GLECMA_OK);
  EXPECT_FALSE(loc.issued);
  // Two shapes, one per bit.
  ASSERT_EQ(glecma_object_set_watch_bits(w.agent, q, b, GLECMA_WATCH_READ, &found, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_object_watch_bits(w.agent, q), GLECMA_WATCH_READ);
  // Cleared, the shape has no bit again and records are issued.
  ASSERT_EQ(glecma_object_set_watch_bits(w.agent, p, a, 0, &found, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_object_watch_bits(w.agent, p), 0u);
  ASSERT_EQ(glecma_object_lookup(w.agent, p, a, &loc, nullptr), GLECMA_OK);
  EXPECT_TRUE(loc.issued);
  // The same in a dictionary.
  thresholds(w.agent, 0, 64, 4);
  GLECMA_Handle d = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, d, a, 1));
  ASSERT_EQ(glecma_object_set_watch_bits(w.agent, d, a, GLECMA_WATCH_WRITE, &found, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_object_watch_bits(w.agent, d), GLECMA_WATCH_WRITE);
  ASSERT_EQ(glecma_object_set_watch_bits(w.agent, d, a, 0, &found, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_object_watch_bits(w.agent, d), 0u);
  ASSERT_EQ(glecma_object_set_watch_bits(w.agent, d, b, GLECMA_WATCH_WRITE, &found, nullptr), GLECMA_OK);
  EXPECT_FALSE(found);
}

// A record whose shape is watched is declined by both fast paths, even when
// it names the holder's shape exactly: the paths do not rest on lookup alone
// having refused to issue it.
TEST(Watch, NoFastPathTakesAWatchedShape) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a = name_key(w.agent, "a");
  GLECMA_Handle o = new_object(w.agent);
  ASSERT_TRUE(put(w.agent, o, a, 1));
  bool found = false;
  ASSERT_EQ(glecma_object_set_watch_bits(w.agent, o, a, GLECMA_WATCH_WRITE, &found, nullptr), GLECMA_OK);
  GLECMA_PropertyLocation forged{};
  forged.found = true;
  forged.issued = true;
  forged.attributes = GLECMA_ATTR_ALL;
  forged.kind = GLECMA_PROP_DATA;
  forged.slot = 0;
  forged.holder = o;
  forged.shape = hold(w.agent, shape_of(w.agent, o));
  EXPECT_TRUE(glecma_location_valid(w.agent, &forged));
  bool taken = true;
  GLECMA_Handle v;
  ASSERT_EQ(glecma_location_load(w.agent, &forged, &taken, &v, nullptr), GLECMA_OK);
  EXPECT_FALSE(taken) << "a load took a watched shape";
  ASSERT_EQ(glecma_location_store(w.agent, &forged, num(w.agent, 2), &taken), GLECMA_OK);
  EXPECT_FALSE(taken) << "a store took a watched shape";
  EXPECT_EQ(get_value(w.agent, o, a), glecma_number_from_int32(1));
}

/* ---- Lazy data slots ----------------------------------------------------------------------- */

namespace {

// An object with a lazy property and one with the data property it stands
// for, made alike.
struct LazyPair {
  GLECMA_Handle lazy, plain, key;
  LazyPair(GLECMA_Agent * agent, uint32_t attrs, int32_t arg, const char * name = "lz") {
    key = name_key(agent, name);
    lazy = new_object(agent);
    plain = new_object(agent);
    for (GLECMA_Handle o : {lazy, plain}) {
      EXPECT_TRUE(put(agent, o, name_key(agent, "before"), 1));
    }
    bool ok = false;
    EXPECT_EQ(glecma_object_define_lazy(agent, lazy, key, attrs, GLECMA_MATERIALIZER_TEST_DIGITS,
                  glecma_number_from_int32(arg), &ok, nullptr),
        GLECMA_OK);
    EXPECT_TRUE(ok);
    std::string digits = std::to_string(arg);
    GLECMA_Handle s;
    EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(digits.data()), digits.size(), &s,
                  nullptr),
        GLECMA_OK);
    GLECMA_PropertyDescriptor d = data_desc(s, attrs & GLECMA_ATTR_WRITABLE, attrs & GLECMA_ATTR_ENUMERABLE,
        attrs & GLECMA_ATTR_CONFIGURABLE);
    EXPECT_TRUE(define(agent, plain, key, d));
    for (GLECMA_Handle o : {lazy, plain}) {
      EXPECT_TRUE(put(agent, o, name_key(agent, "after"), 2));
    }
  }
};

std::string text_of(GLECMA_Agent * agent, GLECMA_Value v) {
  if (glecma_value_is_string(v)) {
    return "s:" + string_of(v);
  }
  if (glecma_value_is_number(v)) {
    return "n:" + std::to_string(glecma_number_value(v));
  }
  (void)agent;
  return "w:" + std::to_string(v);
}

}  // namespace

// The add for an object the engine has just made leaves what a define of the full data descriptor leaves: the same shape,
// attributes and value, as a dictionary too. It changes nothing when the key is there or the object is not extensible.
TEST(Object, AddingADataPropertyIsTheDefineOfOne) {
  for (uint32_t most : {128u, 0u}) {
    World w;
    thresholds(w.agent, most, 64, 1);
    for (uint32_t attrs = 0; attrs <= GLECMA_ATTR_ALL; attrs++) {
      Scope scope(w.agent);
      GLECMA_Handle added = new_object(w.agent), defined = new_object(w.agent), value = GLECMA_NO_HANDLE;
      ASSERT_EQ(glecma_handle_new(w.agent, glecma_number_from_int32(7), &value, nullptr), GLECMA_OK);
      for (const char * name : {"one", "two", "three"}) {
        GLECMA_Handle key = name_key(w.agent, name);
        bool ok = false;
        ASSERT_EQ(glecma_object_add_data(w.agent, added, key, attrs, value, &ok, nullptr), GLECMA_OK);
        EXPECT_TRUE(ok);
        EXPECT_TRUE(define(w.agent, defined, key,
            data_desc(value, attrs & GLECMA_ATTR_WRITABLE, attrs & GLECMA_ATTR_ENUMERABLE,
                attrs & GLECMA_ATTR_CONFIGURABLE)));
        GLECMA_Value a = GLECMA_UNDEFINED, d = GLECMA_UNDEFINED;
        GLECMA_OwnPeek pa = glecma_object_peek(w.agent, get(w.agent, added), get(w.agent, key), &a);
        GLECMA_OwnPeek pd = glecma_object_peek(w.agent, get(w.agent, defined), get(w.agent, key), &d);
        EXPECT_TRUE(pa.found && pd.found);
        EXPECT_EQ(pa.attributes, attrs);
        EXPECT_EQ(pa.attributes, pd.attributes);
        EXPECT_EQ(pa.kind, pd.kind);
        EXPECT_EQ(a, d);
        const GLECMA_Value oa = get(w.agent, added), od = get(w.agent, defined);
        const bool dict_a = glecma_object_is_dictionary(oa), dict_d = glecma_object_is_dictionary(od);
        EXPECT_EQ(dict_a, most == 0u);
        EXPECT_EQ(dict_a, dict_d);
        EXPECT_TRUE(dict_a || glecma_object_shape_value(oa) == glecma_object_shape_value(od));
        ASSERT_EQ(glecma_object_add_data(w.agent, added, key, GLECMA_ATTR_ALL, value, &ok, nullptr), GLECMA_OK);
        EXPECT_FALSE(ok);
        EXPECT_EQ(glecma_object_peek(w.agent, get(w.agent, added), get(w.agent, key), &a).attributes, attrs);
      }
      bool ok = true;
      GLECMA_Handle key = name_key(w.agent, "four");
      ASSERT_EQ(glecma_object_prevent_extensions(w.agent, added, nullptr), GLECMA_OK);
      ok = true;
      ASSERT_EQ(glecma_object_add_data(w.agent, added, key, attrs, value, &ok, nullptr), GLECMA_OK);
      EXPECT_FALSE(ok);
      EXPECT_FALSE(glecma_object_peek(w.agent, get(w.agent, added), get(w.agent, key), nullptr).found);
    }
  }
}

// Every way of reading an own property tells the lazy object from the plain
// one by nothing: descriptors, gets, has, the order of keys, sets,
// redefinitions, deletes, integrity levels. Each path starts from a fresh
// pair, so that each is the first touch.
TEST(Lazy, EveryReflectionPathSeesTheDataPropertyItStandsFor) {
  World w;
  for (uint32_t attrs : {GLECMA_ATTR_ALL, 0u, GLECMA_ATTR_WRITABLE, GLECMA_ATTR_ENUMERABLE | GLECMA_ATTR_CONFIGURABLE}) {
    for (int path = 0; path < 9; path++) {
      Scope scope(w.agent);
      LazyPair p(w.agent, attrs, 4096 + path);
      std::string seen[2];
      int i = 0;
      for (GLECMA_Handle o : {p.lazy, p.plain}) {
        std::string &out = seen[i++];
        switch (path) {
          case 0: {
            bool found = false;
            GLECMA_PropertyDescriptor d{};
            ASSERT_EQ(glecma_object_get_own_property(w.agent, o, p.key, &found, &d, nullptr), GLECMA_OK);
            out = std::to_string(found) + std::to_string(d.fields) + std::to_string(d.writable) +
                  std::to_string(d.enumerable) + std::to_string(d.configurable) + text_of(w.agent, get(w.agent, d.value));
            break;
          }
          case 1:
            out = text_of(w.agent, get_value(w.agent, o, p.key));
            break;
          case 2: {
            GLECMA_Handle child = new_object(w.agent, o);
            out = text_of(w.agent, get_value(w.agent, child, p.key));
            bool has = false;
            ASSERT_EQ(glecma_object_has_property(w.agent, child, p.key, &has, nullptr), GLECMA_OK);
            out += std::to_string(has);
            break;
          }
          case 3:
            for (GLECMA_Value k : own_keys(w.agent, o)) {
              out += std::to_string(k == get(w.agent, p.key));
            }
            break;
          case 4:
            out = std::to_string(set_value(w.agent, o, p.key, num(w.agent, 5))) + text_of(w.agent, get_value(w.agent, o, p.key));
            break;
          case 5: {
            GLECMA_Handle child = new_object(w.agent, o);
            out = std::to_string(set_value(w.agent, child, p.key, num(w.agent, 6))) +
                  text_of(w.agent, get_value(w.agent, child, p.key)) + text_of(w.agent, get_value(w.agent, o, p.key));
            break;
          }
          case 6: {
            GLECMA_PropertyDescriptor d{};
            d.fields = GLECMA_DESC_ENUMERABLE;
            d.enumerable = true;
            out = std::to_string(define(w.agent, o, p.key, d)) + text_of(w.agent, get_value(w.agent, o, p.key));
            break;
          }
          case 7:
            out = std::to_string(del_prop(w.agent, o, p.key)) + text_of(w.agent, get_value(w.agent, o, p.key));
            break;
          case 8: {
            ASSERT_EQ(glecma_object_set_integrity(w.agent, o, GLECMA_INTEGRITY_FROZEN, nullptr), GLECMA_OK);
            bool frozen = false;
            ASSERT_EQ(glecma_object_test_integrity(w.agent, o, GLECMA_INTEGRITY_FROZEN, &frozen, nullptr), GLECMA_OK);
            bool found = false;
            GLECMA_PropertyDescriptor d{};
            ASSERT_EQ(glecma_object_get_own_property(w.agent, o, p.key, &found, &d, nullptr), GLECMA_OK);
            out = std::to_string(frozen) + std::to_string(d.writable) + std::to_string(d.configurable) +
                  text_of(w.agent, get(w.agent, d.value));
            break;
          }
        }
      }
      EXPECT_EQ(seen[0], seen[1]) << "path " << path << ", attributes " << attrs;
    }
  }
}

// Until it is made, a lazy slot is found but issues no record; after, it is
// an ordinary data slot that does.
TEST(Lazy, ALazySlotIsUncacheableUntilMade) {
  World w;
  Scope scope(w.agent);
  LazyPair p(w.agent, GLECMA_ATTR_ALL, 77);
  GLECMA_Value arg = 0;
  GLECMA_OwnPeek pk = glecma_object_peek(w.agent, get(w.agent, p.lazy), get(w.agent, p.key), &arg);
  EXPECT_EQ(pk.kind, GLECMA_PROP_LAZY);
  EXPECT_EQ(pk.materializer, static_cast<uint32_t>(GLECMA_MATERIALIZER_TEST_DIGITS));
  EXPECT_EQ(arg, glecma_number_from_int32(77));
  GLECMA_PropertyLocation loc{};
  ASSERT_EQ(glecma_object_lookup(w.agent, p.lazy, p.key, &loc, nullptr), GLECMA_OK);
  EXPECT_TRUE(loc.found);
  EXPECT_FALSE(loc.issued) << "a record for a lazy slot";
  EXPECT_EQ(string_of(get_value(w.agent, p.lazy, p.key)), "77");
  pk = glecma_object_peek(w.agent, get(w.agent, p.lazy), get(w.agent, p.key), nullptr);
  EXPECT_EQ(pk.kind, GLECMA_PROP_DATA);
  ASSERT_EQ(glecma_object_lookup(w.agent, p.lazy, p.key, &loc, nullptr), GLECMA_OK);
  EXPECT_TRUE(loc.issued);
  // In a dictionary too.
  thresholds(w.agent, 0, 64, 4);
  LazyPair d(w.agent, GLECMA_ATTR_ALL, 78, "dz");
  EXPECT_TRUE(glecma_object_is_dictionary(get(w.agent, d.lazy)));
  EXPECT_EQ(glecma_object_peek(w.agent, get(w.agent, d.lazy), get(w.agent, d.key), nullptr).kind, GLECMA_PROP_LAZY);
  EXPECT_EQ(string_of(get_value(w.agent, d.lazy, d.key)), "78");
  EXPECT_EQ(glecma_object_peek(w.agent, get(w.agent, d.lazy), get(w.agent, d.key), nullptr).kind, GLECMA_PROP_DATA);
  // The names of the materializers.
  EXPECT_STREQ(glecma_materializer_name(GLECMA_MATERIALIZER_TEST_DIGITS), "test_digits");
  EXPECT_EQ(glecma_materializer_name(GLECMA_MATERIALIZER_COUNT), nullptr);
}

// A materializer the budget refuses leaves the slot lazy and the object as
// it was; once the budget allows, the value is made.
TEST(Lazy, ARefusedMaterializerLeavesTheSlotLazy) {
  WorldConfig c = steady();
  c.reserve = 0;
  World w(c);
  Scope scope(w.agent);
  GLECMA_Handle o = new_object(w.agent);
  GLECMA_Handle k = name_key(w.agent, "large");
  const int32_t n = 1 << 20;
  bool ok = false;
  ASSERT_EQ(glecma_object_define_lazy(w.agent, o, k, GLECMA_ATTR_ALL, GLECMA_MATERIALIZER_TEST_LARGE,
                glecma_number_from_int32(n), &ok, nullptr),
      GLECMA_OK);
  ASSERT_TRUE(ok);
  collect(w);
  GLECMA_Handle shape = hold(w.agent, shape_of(w.agent, o));
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx) + 4096), GRCORE_OK);
  GLECMA_GetResult r{};
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_object_get(w.agent, o, k, o, &r, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "memory");
  bool found = false;
  GLECMA_PropertyDescriptor d{};
  EXPECT_EQ(glecma_object_get_own_property(w.agent, o, k, &found, &d, nullptr), GLECMA_ERR_LIMIT);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
  GLECMA_Value arg = 0;
  GLECMA_OwnPeek pk = glecma_object_peek(w.agent, get(w.agent, o), get(w.agent, k), &arg);
  EXPECT_EQ(pk.kind, GLECMA_PROP_LAZY) << "a refusal half-applied";
  EXPECT_EQ(arg, glecma_number_from_int32(n));
  EXPECT_EQ(shape_of(w.agent, o), get(w.agent, shape));
  GLECMA_Value v = get_value(w.agent, o, k);
  ASSERT_TRUE(glecma_value_is_string(v));
  EXPECT_EQ(glecma_string_value_length(v), static_cast<uint32_t>(n));
}

/* ---- The operations' checks -------------------------------------------------------------- */

TEST(ObjectChecks, HandlesThatAreNotObjectsOrKeysAreRefused) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle o = new_object(w.agent);
  GLECMA_Handle n = num(w.agent, 1);
  GLECMA_Handle s;
  ASSERT_EQ(glecma_string_from_latin1(w.agent, reinterpret_cast<const uint8_t *>("x"), 1, &s, nullptr), GLECMA_OK);
  bool b = false;
  EXPECT_EQ(glecma_object_has_property(w.agent, n, name_key(w.agent, "a"), &b, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_object_has_property(w.agent, o, s, &b, nullptr), GLECMA_ERR_INVALID) << "a string not an atom";
  EXPECT_EQ(glecma_object_has_property(w.agent, o, n, &b, nullptr), GLECMA_ERR_INVALID) << "1 is a key only as an index";
  EXPECT_EQ(glecma_object_has_property(w.agent, o, index_key(w.agent, 1), &b, nullptr), GLECMA_OK);
  GLECMA_PropertyDescriptor both = data_desc(n);
  both.fields |= GLECMA_DESC_GET;
  EXPECT_EQ(glecma_object_define_own_property(w.agent, o, name_key(w.agent, "a"), &both, &b, nullptr),
      GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_object_set_prototype(w.agent, o, n, &b, nullptr), GLECMA_ERR_INVALID);
  GLECMA_Handle h;
  EXPECT_EQ(glecma_object_new(w.agent, GLECMA_OBJECT_TYPE_ORDINARY, n, &h, nullptr), GLECMA_ERR_INVALID);
}

// The prototype: a cycle and a non-extensible object refuse; the same
// prototype is always accepted.
TEST(ObjectProto, CyclesAndNonExtensibleObjectsRefuse) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a = new_object(w.agent), b = new_object(w.agent, a), c = new_object(w.agent, b);
  bool ok = true;
  ASSERT_EQ(glecma_object_set_prototype(w.agent, a, c, &ok, nullptr), GLECMA_OK);
  EXPECT_FALSE(ok);
  ASSERT_EQ(glecma_object_set_prototype(w.agent, a, a, &ok, nullptr), GLECMA_OK);
  EXPECT_FALSE(ok);
  GLECMA_Handle null_h = hold(w.agent, GLECMA_NULL);
  ASSERT_EQ(glecma_object_set_prototype(w.agent, c, null_h, &ok, nullptr), GLECMA_OK);
  EXPECT_TRUE(ok);
  GLECMA_Handle pr;
  ASSERT_EQ(glecma_object_get_prototype(w.agent, c, &pr, nullptr), GLECMA_OK);
  EXPECT_EQ(get(w.agent, pr), GLECMA_NULL);
  ASSERT_EQ(glecma_object_prevent_extensions(w.agent, b, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_object_set_prototype(w.agent, b, a, &ok, nullptr), GLECMA_OK);
  EXPECT_TRUE(ok) << "the same prototype";
  ASSERT_EQ(glecma_object_set_prototype(w.agent, b, c, &ok, nullptr), GLECMA_OK);
  EXPECT_FALSE(ok);
  bool ext = true;
  ASSERT_EQ(glecma_object_is_extensible(w.agent, b, &ext, nullptr), GLECMA_OK);
  EXPECT_FALSE(ext);
  EXPECT_FALSE(put(w.agent, b, name_key(w.agent, "new"), 1));
}

// Frozen: every data property read-only and every property
// non-configurable, in both forms; sealed leaves writable alone.
TEST(ObjectIntegrity, FreezeAndSealSetEveryPropertyInBothForms) {
  for (uint32_t dictionary : {128u, 0u}) {
    for (GLECMA_IntegrityLevel level : {GLECMA_INTEGRITY_SEALED, GLECMA_INTEGRITY_FROZEN}) {
      World w;
      Scope scope(w.agent);
      thresholds(w.agent, dictionary, 64, 4);
      GLECMA_Handle o = new_object(w.agent);
      std::vector<GLECMA_Handle> keys;
      for (int i = 0; i < 6; i++) {
        keys.push_back(name_key(w.agent, "i" + std::to_string(i)));
        ASSERT_TRUE(put(w.agent, o, keys.back(), i));
      }
      GLECMA_Handle acc = name_key(w.agent, "acc");
      ASSERT_TRUE(define(w.agent, o, acc, accessor_desc(new_object(w.agent), GLECMA_NO_HANDLE)));
      bool result = true;
      ASSERT_EQ(glecma_object_test_integrity(w.agent, o, level, &result, nullptr), GLECMA_OK);
      EXPECT_FALSE(result);
      ASSERT_EQ(glecma_object_set_integrity(w.agent, o, level, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_object_test_integrity(w.agent, o, level, &result, nullptr), GLECMA_OK);
      EXPECT_TRUE(result);
      for (GLECMA_Handle k : keys) {
        GLECMA_OwnPeek pk = glecma_object_peek(w.agent, get(w.agent, o), get(w.agent, k), nullptr);
        EXPECT_EQ(pk.attributes & GLECMA_ATTR_CONFIGURABLE, 0u);
        EXPECT_EQ((pk.attributes & GLECMA_ATTR_WRITABLE) != 0, level == GLECMA_INTEGRITY_SEALED);
        EXPECT_EQ(set_value(w.agent, o, k, num(w.agent, 100)), level == GLECMA_INTEGRITY_SEALED);
        EXPECT_FALSE(del_prop(w.agent, o, k));
      }
      EXPECT_EQ(glecma_object_peek(w.agent, get(w.agent, o), get(w.agent, acc), nullptr).kind, GLECMA_PROP_ACCESSOR);
      if (level == GLECMA_INTEGRITY_SEALED) {
        ASSERT_EQ(glecma_object_test_integrity(w.agent, o, GLECMA_INTEGRITY_FROZEN, &result, nullptr), GLECMA_OK);
        EXPECT_FALSE(result);
      }
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
