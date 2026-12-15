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

// The foreign reference: an object of this engine whose heap type is made
// with the test second engine's codec and holds one of its words. A cycle
// through both engines (an object here holding a foreign reference to a
// second-engine object, which holds a word of this engine back) survives
// while either engine's root reaches it, is rewritten when it moves, and is
// collected once nothing else reaches it. Every suite here also runs under
// both torture modes.

#include "../object_helpers.h"
#include "../second_engine.h"

#include "object/host.h"
#include "object/methods.h"

#include <ghoti.io/runtime-heap/heap.h>

using namespace glecma_test;

namespace {

// The second engine's object for this test: a pair that counts its deaths.
int g_pairs_destroyed = 0;

void counted_destroy(void *) {
  g_pairs_destroyed++;
}

const GRHEAP_Type kCountedPair = GRHEAP_TYPE_INIT_CODEC("test second-engine counted pair", sizeof(SecondPair),
    second_pair_trace, counted_destroy, nullptr, nullptr, nullptr, &kSecondCodec);

const GRHEAP_Type kForeign = GLECMA_FOREIGN_REF_TYPE("test foreign reference to the second engine", &kSecondCodec);

SecondPair * make_pair(World & w, SecondEngine & second, size_t slot, uint64_t id) {
  void * cell = nullptr;
  EXPECT_EQ(grheap_alloc(w.heap, &kCountedPair, &cell), GRHEAP_OK);
  auto * p = static_cast<SecondPair *>(cell);
  grheap_store_word(w.heap, p, &p->own, second_int(0));
  grheap_store_word(w.heap, p, &p->foreign, GLECMA_UNDEFINED);
  p->id = id;
  EXPECT_EQ(grheap_store_word(w.heap, nullptr, &second.roots.slots[slot], second_ref(p)), GRHEAP_OK);
  return p;
}

}  // namespace

TEST(ForeignReference, ACycleThroughBothEnginesLivesWhileRootedAndIsCollectedAfter) {
  World w;
  SecondEngine second(w, 1);
  GLECMA_Agent * a = w.agent;
  g_pairs_destroyed = 0;
  GLECMA_Handle key;
  {
    Scope scope(a);
    key = name_key(a, "foreign");
    make_pair(w, second, 0, 7);
    GLECMA_Handle o = new_object(a);
    GLECMA_Handle ref = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_foreign_ref_new(a, &kForeign, second.roots.slots[0], &ref, nullptr), GLECMA_OK);
    // Script never sees it: no internal method accepts it.
    EXPECT_FALSE(glecma_value_is_ordinary_object(a, get(a, ref)));
    EXPECT_EQ(glecma_methods_of(a, get(a, ref)), nullptr);
    EXPECT_FALSE(glecma_is_callable(a, get(a, ref)));
    // Held in a property of an object of this engine like any value.
    ASSERT_TRUE(define(a, o, key, data_desc(ref, false, false, false)));
    // The pair holds the object back.
    SecondPair * p = second.at(0);
    grheap_store_word(w.heap, p, &p->foreign, get(a, o));
  }
  // Only the second engine's root reaches the cycle now.
  for (int round = 0; round < 3; round++) {
    Scope scope(a);
    collect(w);
    for (int i = 0; i < 40; i++) {
      Scope churn(a);
      (void)new_object(a);
    }
    SecondPair * p = second.at(0);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p->id, 7u);
    ASSERT_TRUE(glecma_value_is_ordinary_object(a, p->foreign)) << "the object only the pair held was lost";
    GLECMA_Handle o = hold(a, p->foreign);
    GLECMA_Value ref = get_value(a, o, name_key(a, "foreign"));
    uint64_t word = 0;
    ASSERT_TRUE(glecma_foreign_ref_get(a, ref, &kForeign, &word));
    EXPECT_EQ(word, second.roots.slots[0]) << "the foreign word was not rewritten when the pair moved";
    EXPECT_FALSE(glecma_foreign_ref_get(a, ref, &kSecondPair, &word)) << "read only through its own type";
    EXPECT_FALSE(glecma_foreign_ref_get(a, get(a, o), &kForeign, &word));
  }
  EXPECT_EQ(g_pairs_destroyed, 0);
  // And now from this engine's side alone: the second engine lets go, an
  // object here holds the reference.
  {
    Scope scope(a);
    GLECMA_Handle o = hold(a, second.at(0)->foreign);
    EXPECT_EQ(grheap_store_word(w.heap, nullptr, &second.roots.slots[0], second_int(0)), GRHEAP_OK);
    collect(w);
    collect(w);
    EXPECT_EQ(g_pairs_destroyed, 0) << "the pair a foreign reference held was collected";
    GLECMA_Value ref = get_value(a, o, name_key(a, "foreign"));
    uint64_t word = 0;
    ASSERT_TRUE(glecma_foreign_ref_get(a, ref, &kForeign, &word));
    auto * p = static_cast<SecondPair *>(second_cell(word));
    EXPECT_EQ(p->id, 7u);
    EXPECT_EQ(p->foreign, get(a, o));
  }
  // Nothing reaches the cycle: both sides are collected.
  collect(w);
  collect(w);
  EXPECT_EQ(g_pairs_destroyed, 1) << "the cycle through both engines was not collected";
  (void)key;
}

TEST(ForeignReference, ATypeNotMadeForItIsRefused) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle ref = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_foreign_ref_new(w.agent, &kSecondPair, second_int(1), &ref, nullptr), GLECMA_ERR_INVALID);
  static const GRHEAP_Type no_codec = GLECMA_FOREIGN_REF_TYPE("test foreign reference with no codec", nullptr);
  EXPECT_EQ(glecma_foreign_ref_new(w.agent, &no_codec, second_int(1), &ref, nullptr), GLECMA_ERR_INVALID);
  ASSERT_EQ(glecma_foreign_ref_new(w.agent, &kForeign, second_int(5), &ref, nullptr), GLECMA_OK)
      << "an immediate of the other engine";
  uint64_t word = 0;
  ASSERT_TRUE(glecma_foreign_ref_get(w.agent, get(w.agent, ref), &kForeign, &word));
  EXPECT_EQ(word, second_int(5));
  EXPECT_TRUE(glecma_foreign_ref_set(w.agent, get(w.agent, ref), &kForeign, second_int(6)));
  ASSERT_TRUE(glecma_foreign_ref_get(w.agent, get(w.agent, ref), &kForeign, &word));
  EXPECT_EQ(word, second_int(6));
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
