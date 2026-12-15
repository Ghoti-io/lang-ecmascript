// SPDX-License-Identifier: LGPL-3.0-only
//
// The engine on the heap: the slot array, the first heap type; the three
// refusals of its first allocating operation told apart; stores that are not
// GC points; two engines' objects referencing each other in one heap; and the
// mutations the torture modes watch. Every test here
// runs again under `make test-torture` (collection and relocation at every
// GC point, barrier verify aborting) and `make test-mark-torture` (a marking
// step at every GC point), each under a 4, 16 and 64 KiB page granule.

#include "../agent_fixture.h"
#include "../second_engine.h"

#include <ghoti.io/runtime-core/b/budget.h>

#include <gtest/gtest.h>

#include <random>
#include <vector>

using namespace glecma_test;

TEST(SlotArray, MakesReadsAndWritesWords) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a;
  ASSERT_EQ(glecma_slots_new(w.agent, 5, &a, nullptr), GLECMA_OK);
  uint32_t n = 0;
  ASSERT_EQ(glecma_slots_length(w.agent, a, &n), GLECMA_OK);
  EXPECT_EQ(n, 5u);
  for (uint32_t i = 0; i < n; i++) {
    GLECMA_Value v = GLECMA_NULL;
    ASSERT_EQ(glecma_slots_get(w.agent, a, i, &v), GLECMA_OK);
    EXPECT_EQ(v, GLECMA_UNDEFINED) << "a new word is undefined";
  }
  ASSERT_EQ(glecma_slots_set(w.agent, a, 4, GLECMA_TRUE), GLECMA_OK);
  GLECMA_Value v;
  ASSERT_EQ(glecma_slots_get(w.agent, a, 4, &v), GLECMA_OK);
  EXPECT_EQ(v, GLECMA_TRUE);
  EXPECT_EQ(glecma_slots_get(w.agent, a, 5, &v), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_slots_set(w.agent, a, 5, GLECMA_TRUE), GLECMA_ERR_INVALID);
  GLECMA_Handle not_array;
  ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(3.0), &not_array, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_slots_get(w.agent, not_array, 0, &v), GLECMA_ERR_INVALID);
  GLECMA_Handle too_long;
  EXPECT_EQ(glecma_slots_new(w.agent, GLECMA_SLOTS_MAX + 1u, &too_long, nullptr), GLECMA_ERR_INVALID);
  EXPECT_TRUE(grheap_type_valid(glecma_slots_type()));
  EXPECT_EQ(glecma_slots_type()->codec, &glecma_value_codec) << "the type names this engine's codec";
}

TEST(SlotArray, ResizeKeepsTheWordsItHasRoomFor) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a;
  ASSERT_EQ(glecma_slots_new(w.agent, 3, &a, nullptr), GLECMA_OK);
  GLECMA_Handle child;
  ASSERT_EQ(glecma_slots_new(w.agent, 1, &child, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_slots_set(w.agent, a, 0, glecma_number(1.0)), GLECMA_OK);
  ASSERT_EQ(glecma_slots_set(w.agent, a, 2, get(w.agent, child)), GLECMA_OK);
  GLECMA_Handle grown, shrunk;
  ASSERT_EQ(glecma_slots_resize(w.agent, a, 6, &grown, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_slots_resize(w.agent, a, 1, &shrunk, nullptr), GLECMA_OK);
  GLECMA_Value v;
  ASSERT_EQ(glecma_slots_get(w.agent, grown, 0, &v), GLECMA_OK);
  EXPECT_EQ(glecma_number_value(v), 1.0);
  ASSERT_EQ(glecma_slots_get(w.agent, grown, 2, &v), GLECMA_OK);
  EXPECT_EQ(v, get(w.agent, child));
  ASSERT_EQ(glecma_slots_get(w.agent, grown, 5, &v), GLECMA_OK);
  EXPECT_EQ(v, GLECMA_UNDEFINED);
  uint32_t n;
  ASSERT_EQ(glecma_slots_length(w.agent, shrunk, &n), GLECMA_OK);
  EXPECT_EQ(n, 1u);
}

/* ---- The first allocating operation's refusals ------------------------ */

namespace {

struct HeapState {
  uint64_t live_objects;
  uint64_t live_bytes;
  uint32_t depth;
  static HeapState of(const World & w) {
    GRHEAP_Stats s = w.stats();
    return {s.live_objects, s.live_bytes, glecma_scope_depth(w.agent)};
  }
  bool operator==(const HeapState & o) const {
    return live_objects == o.live_objects && live_bytes == o.live_bytes && depth == o.depth;
  }
};

}  // namespace

// Outside a run, the budget's refusal is a limit named `memory`, with the
// context's refusal count risen; the heap is as it was, and the operation
// succeeds once the budget is raised.
TEST(Refusals, TheBudgetRefusesTheFirstAllocationAsALimitNamingMemory) {
  WorldConfig c = steady();
  c.reserve = 0;
  World w(c);
  Scope scope(w.agent);
  GLECMA_Handle warm;
  ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &warm, nullptr), GLECMA_OK);  // the handle stack exists
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
  HeapState before = HeapState::of(w);
  uint64_t refusals = grcore_context_memory_refusals(w.ctx);
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Handle a = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_slots_new(w.agent, 1u << 16, &a, &f), GLECMA_ERR_LIMIT) << "big enough to need a new mapping";
  EXPECT_STREQ(f.limit, "memory");
  EXPECT_GT(grcore_context_memory_refusals(w.ctx), refusals);
  EXPECT_EQ(a, GLECMA_NO_HANDLE);
  EXPECT_TRUE(HeapState::of(w) == before) << "the refusal changed the heap or the scope";
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
  EXPECT_EQ(glecma_slots_new(w.agent, 1u << 16, &a, &f), GLECMA_OK);
}

// The allocator's NULL is out of memory, not a limit, and the context's
// refusal count does not move.
TEST(Refusals, TheAllocatorsNullIsOutOfMemory) {
  World w(steady());
  Scope scope(w.agent);
  GLECMA_Handle warm;
  ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &warm, nullptr), GLECMA_OK);
  HeapState before = HeapState::of(w);
  uint64_t refusals = grcore_context_memory_refusals(w.ctx);
  w.pages.fail = true;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Handle a = GLECMA_NO_HANDLE;
  // A large array needs a mapping of its own, which the provider refuses.
  EXPECT_EQ(glecma_slots_new(w.agent, 4096, &a, &f), GLECMA_ERR_OOM);
  EXPECT_EQ(f.limit, nullptr);
  EXPECT_EQ(grcore_context_memory_refusals(w.ctx), refusals);
  EXPECT_EQ(a, GLECMA_NO_HANDLE);
  EXPECT_TRUE(HeapState::of(w) == before);
  w.pages.fail = false;
  EXPECT_EQ(glecma_slots_new(w.agent, 4096, &a, &f), GLECMA_OK);
}

// The three told apart on one operation: the allocator's NULL, a cap (the
// handle the operation needs), and the budget.
TEST(Refusals, OneOperationToldApartByResultAndRecord) {
  {
    WorldConfig c = steady();
    c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_HANDLES, 1), GLECMA_OK); };
    World w(c);
    Scope scope(w.agent);
    GLECMA_Handle first, second;
    ASSERT_EQ(glecma_slots_new(w.agent, 1, &first, nullptr), GLECMA_OK);
    HeapState before = HeapState::of(w);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_slots_new(w.agent, 1, &second, &f), GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "handles");
    EXPECT_TRUE(HeapState::of(w) == before);
  }
  {
    World w(steady());
    Scope scope(w.agent);
    GLECMA_Handle warm, a;
    ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &warm, nullptr), GLECMA_OK);
    w.pages.fail = true;
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_slots_new(w.agent, 4096, &a, &f), GLECMA_ERR_OOM);
    EXPECT_EQ(f.limit, nullptr);
    w.pages.fail = false;
  }
  {
    WorldConfig c = steady();
    c.reserve = 0;
    World w(c);
    Scope scope(w.agent);
    GLECMA_Handle warm, a;
    ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &warm, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_slots_new(w.agent, 4096, &a, &f), GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "memory");
  }
}

/* ---- Stores are not GC points ----------------------------------------- */

TEST(Stores, AStoreIsNotAGcPointOfAnyKind) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a, b;
  ASSERT_EQ(glecma_slots_new(w.agent, 8, &a, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_slots_new(w.agent, 8, &b, nullptr), GLECMA_OK);
  auto counts = [&w] {
    std::vector<uint64_t> c;
    for (int k = 0; k < GRHEAP_GC_POINT_KIND_COUNT; k++) {
      uint64_t seen = 0, acted = 0;
      EXPECT_EQ(grheap_gc_point_counts(w.heap, static_cast<GRHEAP_GcPointKind>(k), &seen, &acted), GRHEAP_OK);
      c.push_back(seen);
      c.push_back(acted);
    }
    GRHEAP_Stats s = w.stats();
    c.push_back(s.collections);
    c.push_back(s.mark_steps);
    return c;
  };
  std::vector<uint64_t> before = counts();
  for (uint32_t i = 0; i < 8; i++) {
    ASSERT_EQ(glecma_slots_set(w.agent, a, i, get(w.agent, b)), GLECMA_OK);
    ASSERT_EQ(glecma_slots_set(w.agent, b, i, glecma_number(i)), GLECMA_OK);
  }
  ASSERT_EQ(glecma_handle_set(w.agent, a, get(w.agent, b)), GLECMA_OK);
  ASSERT_EQ(glecma_agent_set_root(w.agent, GLECMA_ROOT_RUN_RESULT, get(w.agent, b)), GLECMA_OK);
  EXPECT_EQ(counts(), before) << "a store, a handle write or a root write acted as a GC point";
  // The control: an allocation is one.
  GLECMA_Handle c;
  ASSERT_EQ(glecma_slots_new(w.agent, 1, &c, nullptr), GLECMA_OK);
  EXPECT_NE(counts(), before);
}

/* ---- Two engines in one heap ------------------------------------------ */

// Objects of both engines reference each other: a slot array holds a
// reference to a pair, and a pair holds this engine's word for a slot array,
// with no box. Collections (and, under the torture gates, relocation and
// interleaved marking) keep exactly what either engine's roots reach.
TEST(TwoEngines, ObjectsOfBothReferencingEachOtherShareTheHeap) {
  World w;
  SecondEngine second(w, 4);
  Scope scope(w.agent);
  std::mt19937 rng(3);
  const int n = 200;
  GLECMA_Handle table;
  ASSERT_EQ(glecma_slots_new(w.agent, n, &table, nullptr), GLECMA_OK);
  for (int i = 0; i < n; i++) {
    Scope inner(w.agent);
    // A pair, kept by the table (a lang-ecmascript reference to the second
    // engine's cell)...
    SecondPair * p = second.make(0, static_cast<uint64_t>(i));
    ASSERT_EQ(glecma_slots_set(w.agent, table, static_cast<uint32_t>(i),
                  glecma_value_from_cell(GLECMA_TAG_OBJECT, p)),
        GLECMA_OK);
    // ...holding a lang-ecmascript slot array in its foreign slot.
    GLECMA_Handle child;
    ASSERT_EQ(glecma_slots_new(w.agent, 2, &child, nullptr), GLECMA_OK);  // a GC point: p may move
    ASSERT_EQ(glecma_slots_set(w.agent, child, 0, glecma_number(i)), GLECMA_OK);
    GLECMA_Value pv;
    ASSERT_EQ(glecma_slots_get(w.agent, table, static_cast<uint32_t>(i), &pv), GLECMA_OK);
    p = static_cast<SecondPair *>(glecma_value_cell(pv));
    grheap_store_word(w.heap, p, &p->foreign, get(w.agent, child));
    // ...and the child names, in its other slot, the pair that holds it.
    ASSERT_EQ(glecma_slots_set(w.agent, child, 1, pv), GLECMA_OK);
  }
  second.roots.slots[0] = second_int(0);  // the second engine's own root lets go
  for (int round = 0; round < 3; round++) {
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  }
  for (int i = 0; i < n; i++) {
    Scope inner(w.agent);
    GLECMA_Value pv;
    ASSERT_EQ(glecma_slots_get(w.agent, table, static_cast<uint32_t>(i), &pv), GLECMA_OK);
    auto * p = static_cast<SecondPair *>(glecma_value_cell(pv));
    ASSERT_EQ(grheap_type_of(w.heap, p), &kSecondPair) << "pair " << i << " was lost";
    EXPECT_EQ(p->id, static_cast<uint64_t>(i));
    void * child = glecma_slots_cell(w.agent, p->foreign);
    ASSERT_NE(child, nullptr) << "the slot array a pair held was lost";
    GLECMA_Handle h;
    ASSERT_EQ(glecma_handle_new(w.agent, p->foreign, &h, nullptr), GLECMA_OK);
    GLECMA_Value v, back;
    ASSERT_EQ(glecma_slots_get(w.agent, h, 0, &v), GLECMA_OK);
    EXPECT_EQ(glecma_number_value(v), static_cast<double>(i));
    ASSERT_EQ(glecma_slots_get(w.agent, h, 1, &back), GLECMA_OK);
    EXPECT_EQ(back, pv) << "the cycle back to the pair";
  }
  EXPECT_EQ(w.stats().invalid_pointers, 0u);
  // Dropping the table frees both engines' objects, cycles included.
  ASSERT_EQ(glecma_handle_set(w.agent, table, GLECMA_UNDEFINED), GLECMA_OK);
  uint64_t before = w.stats().live_objects;
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  // The table, n pairs, n arrays, and the agent's realm table.
  EXPECT_EQ(before, static_cast<uint64_t>(2 * n + 2));
  EXPECT_EQ(w.stats().live_objects, 1u) << "the realm table is what is left";
}

/* ---- What the torture modes watch -------------------------------------- */

// A mutator over slot arrays: makes, links, resizes and drops them, every
// store through the engine's entry, every value kept in a handle, under
// whatever the heap's instruments are. The checks at the end read through
// every reference, so a lost cell or a stale address is found.
TEST(Torture, ARandomMutatorOfSlotArraysKeepsEverythingItReaches) {
  for (unsigned seed = 1; seed <= 3; seed++) {
    World w;
    Scope scope(w.agent);
    std::mt19937 rng(seed);
    const int kHandles = 16;
    std::vector<GLECMA_Handle> h(kHandles);
    for (auto & x : h) {
      ASSERT_EQ(glecma_slots_new(w.agent, 4, &x, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_slots_set(w.agent, x, 0, glecma_number(1.0)), GLECMA_OK);
    }
    for (int step = 0; step < 3000; step++) {
      int i = static_cast<int>(rng() % kHandles);
      int j = static_cast<int>(rng() % kHandles);
      uint32_t len = 0;
      ASSERT_EQ(glecma_slots_length(w.agent, h[i], &len), GLECMA_OK);
      switch (rng() % 6) {
        case 0: {  // a fresh array in place of one
          Scope inner(w.agent);
          GLECMA_Handle a;
          ASSERT_EQ(glecma_slots_new(w.agent, 1 + rng() % 12, &a, nullptr), GLECMA_OK);
          ASSERT_EQ(glecma_slots_set(w.agent, a, 0, glecma_number(1.0)), GLECMA_OK);
          ASSERT_EQ(glecma_handle_set(w.agent, h[i], get(w.agent, a)), GLECMA_OK);
          break;
        }
        case 1:
        case 2:  // link one array into another
          if (len > 1) {
            ASSERT_EQ(glecma_slots_set(w.agent, h[i], 1 + rng() % (len - 1), get(w.agent, h[j])), GLECMA_OK);
          }
          break;
        case 3: {  // grow or shrink, keeping the result
          Scope inner(w.agent);
          GLECMA_Handle r;
          ASSERT_EQ(glecma_slots_resize(w.agent, h[i], 1 + rng() % 16, &r, nullptr), GLECMA_OK);
          ASSERT_EQ(glecma_handle_set(w.agent, h[i], get(w.agent, r)), GLECMA_OK);
          break;
        }
        case 4:  // a number into a word
          ASSERT_EQ(glecma_slots_set(w.agent, h[i], 0, glecma_number(static_cast<double>(step) + 1.0)), GLECMA_OK);
          break;
        default: {  // garbage
          Scope inner(w.agent);
          GLECMA_Handle g;
          ASSERT_EQ(glecma_slots_new(w.agent, rng() % 32, &g, nullptr), GLECMA_OK);
          break;
        }
      }
    }
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    // Walk everything reachable from the handles; every reference must name a
    // live slot array whose word 0 is a positive Number.
    std::vector<GLECMA_Value> todo;
    for (auto & x : h) {
      todo.push_back(get(w.agent, x));
    }
    size_t visited = 0;
    while (!todo.empty() && visited < 100000) {
      GLECMA_Value v = todo.back();
      todo.pop_back();
      visited++;
      void * cell = glecma_slots_cell(w.agent, v);
      ASSERT_NE(cell, nullptr) << "seed " << seed << ": a reference to a cell that is gone";
      Scope inner(w.agent);
      GLECMA_Handle t;
      ASSERT_EQ(glecma_handle_new(w.agent, v, &t, nullptr), GLECMA_OK);
      uint32_t len = 0;
      ASSERT_EQ(glecma_slots_length(w.agent, t, &len), GLECMA_OK);
      GLECMA_Value first;
      ASSERT_EQ(glecma_slots_get(w.agent, t, 0, &first), GLECMA_OK);
      ASSERT_TRUE(glecma_value_is_number(first) && glecma_number_value(first) > 0.0)
          << "seed " << seed << ": word 0 is not what the mutator wrote";
      for (uint32_t k = 1; k < len && visited + todo.size() < 100000; k++) {
        GLECMA_Value x;
        ASSERT_EQ(glecma_slots_get(w.agent, t, k, &x), GLECMA_OK);
        if (glecma_value_is_reference(x) && (rng() % 4) == 0) {
          todo.push_back(x);
        }
      }
    }
    EXPECT_EQ(w.stats().invalid_pointers, 0u);
    EXPECT_EQ(w.stats().verify_violations, 0u);
    EXPECT_EQ(w.stats().mark_violations, 0u);
  }
}

// The last word of an array is traced like every other: a cell held only
// there survives collection (a trace that omits it frees the cell).
TEST(Torture, TheLastWordOfAnArrayIsTraced) {
  World w;
  Scope scope(w.agent);
  for (uint32_t len : {1u, 2u, 7u}) {
    GLECMA_Handle a;
    ASSERT_EQ(glecma_slots_new(w.agent, len, &a, nullptr), GLECMA_OK);
    {
      Scope inner(w.agent);
      GLECMA_Handle only;
      ASSERT_EQ(glecma_slots_new(w.agent, 3, &only, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_slots_set(w.agent, only, 2, glecma_number(9.0)), GLECMA_OK);
      ASSERT_EQ(glecma_slots_set(w.agent, a, len - 1, get(w.agent, only)), GLECMA_OK);
    }
    for (int i = 0; i < 3; i++) {
      ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
      Scope inner(w.agent);
      GLECMA_Handle junk;
      ASSERT_EQ(glecma_slots_new(w.agent, 3, &junk, nullptr), GLECMA_OK);
    }
    GLECMA_Value v;
    ASSERT_EQ(glecma_slots_get(w.agent, a, len - 1, &v), GLECMA_OK);
    ASSERT_NE(glecma_slots_cell(w.agent, v), nullptr) << "the cell held only in the last word was freed";
    Scope inner(w.agent);
    GLECMA_Handle h;
    ASSERT_EQ(glecma_handle_new(w.agent, v, &h, nullptr), GLECMA_OK);
    GLECMA_Value nine;
    ASSERT_EQ(glecma_slots_get(w.agent, h, 2, &nine), GLECMA_OK);
    EXPECT_EQ(glecma_number_value(nine), 9.0);
  }
}

// Resizing, over and over, while the old array holds the only references to
// fresh cells: what the copy reads after its allocation must be the old
// array where it now is, and every copied reference must be seen by the
// collector, also when marking interleaves with the copy.
TEST(Torture, ResizeCopiesFromTheArrayWhereItIsNow) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a;
  ASSERT_EQ(glecma_slots_new(w.agent, 4, &a, nullptr), GLECMA_OK);
  for (int round = 0; round < 400; round++) {
    {
      Scope inner(w.agent);
      for (uint32_t i = 0; i < 4; i++) {
        GLECMA_Handle fresh;
        ASSERT_EQ(glecma_slots_new(w.agent, 2, &fresh, nullptr), GLECMA_OK);
        ASSERT_EQ(glecma_slots_set(w.agent, fresh, 0, glecma_number(round * 4 + i)), GLECMA_OK);
        ASSERT_EQ(glecma_slots_set(w.agent, a, i, get(w.agent, fresh)), GLECMA_OK);
      }
    }
    Scope inner(w.agent);
    GLECMA_Handle grown;
    ASSERT_EQ(glecma_slots_resize(w.agent, a, 4 + round % 5, &grown, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_handle_set(w.agent, a, get(w.agent, grown)), GLECMA_OK);
    for (uint32_t i = 0; i < 4; i++) {
      GLECMA_Value v;
      ASSERT_EQ(glecma_slots_get(w.agent, a, i, &v), GLECMA_OK);
      ASSERT_NE(glecma_slots_cell(w.agent, v), nullptr) << "round " << round << " word " << i;
      GLECMA_Handle t;
      ASSERT_EQ(glecma_handle_new(w.agent, v, &t, nullptr), GLECMA_OK);
      GLECMA_Value n;
      ASSERT_EQ(glecma_slots_get(w.agent, t, 0, &n), GLECMA_OK);
      ASSERT_TRUE(glecma_value_is_number(n));
      ASSERT_EQ(glecma_number_value(n), static_cast<double>(round * 4 + static_cast<int>(i)));
    }
  }
  EXPECT_EQ(w.stats().mark_violations, 0u);
}

// A chain of arrays, each holding the next in word 0 and, in the rest, the
// only references to cells older than the marking cycle in progress. Arrays
// deep in the chain are resized while the interleaved mark (one cell at every
// allocation) has not reached them, and the new array, born marked, replaces
// the old in the chain: every word the copy writes must reach the collector,
// or what only the old, unmarked array held is lost when it is dropped.
TEST(Torture, AResizeWhileMarkingInterleavesKeepsWhatTheOldArrayHeld) {
  World w;
  Scope scope(w.agent);
  const uint32_t parents = 120;
  const uint32_t children = 6;
  GLECMA_Handle head;
  ASSERT_EQ(glecma_slots_new(w.agent, 1, &head, nullptr), GLECMA_OK);
  // Built from the tail, so each new array links to the chain so far.
  for (uint32_t k = parents; k-- > 0;) {
    Scope inner(w.agent);
    GLECMA_Handle parent;
    ASSERT_EQ(glecma_slots_new(w.agent, children + 1, &parent, nullptr), GLECMA_OK);
    GLECMA_Value next;
    ASSERT_EQ(glecma_slots_get(w.agent, head, 0, &next), GLECMA_OK);
    ASSERT_EQ(glecma_slots_set(w.agent, parent, 0, next), GLECMA_OK);
    for (uint32_t c = 1; c <= children; c++) {
      Scope leaf(w.agent);
      GLECMA_Handle child;
      ASSERT_EQ(glecma_slots_new(w.agent, 1, &child, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_slots_set(w.agent, child, 0, glecma_number(k * 100 + c)), GLECMA_OK);
      ASSERT_EQ(glecma_slots_set(w.agent, parent, c, get(w.agent, child)), GLECMA_OK);
    }
    ASSERT_EQ(glecma_slots_set(w.agent, head, 0, get(w.agent, parent)), GLECMA_OK);
  }
  auto check = [&w, &head, parents, children]() {
    Scope inner(w.agent);
    GLECMA_Handle cur;
    GLECMA_Value v;
    ASSERT_EQ(glecma_slots_get(w.agent, head, 0, &v), GLECMA_OK);
    ASSERT_EQ(glecma_handle_new(w.agent, v, &cur, nullptr), GLECMA_OK);
    for (uint32_t k = 0; k < parents; k++) {
      for (uint32_t c = 1; c <= children; c++) {
        GLECMA_Value cv, n;
        ASSERT_EQ(glecma_slots_get(w.agent, cur, c, &cv), GLECMA_OK);
        ASSERT_NE(glecma_slots_cell(w.agent, cv), nullptr) << "array " << k << " word " << c;
        GLECMA_Handle child;
        ASSERT_EQ(glecma_handle_new(w.agent, cv, &child, nullptr), GLECMA_OK);
        ASSERT_EQ(glecma_slots_get(w.agent, child, 0, &n), GLECMA_OK);
        ASSERT_EQ(glecma_number_value(n), static_cast<double>(k * 100 + c));
      }
      ASSERT_EQ(glecma_slots_get(w.agent, cur, 0, &v), GLECMA_OK);
      ASSERT_EQ(glecma_handle_set(w.agent, cur, v), GLECMA_OK);
    }
  };
  for (int round = 0; round < 8; round++) {
    for (uint32_t target = parents; target-- > 0;) {
      Scope inner(w.agent);
      // Walk to the target, keeping only the current array and its holder.
      GLECMA_Handle holder, cur;
      ASSERT_EQ(glecma_handle_new(w.agent, get(w.agent, head), &holder, nullptr), GLECMA_OK);
      GLECMA_Value v;
      ASSERT_EQ(glecma_slots_get(w.agent, head, 0, &v), GLECMA_OK);
      ASSERT_EQ(glecma_handle_new(w.agent, v, &cur, nullptr), GLECMA_OK);
      for (uint32_t k = 0; k < target; k++) {
        ASSERT_EQ(glecma_handle_set(w.agent, holder, get(w.agent, cur)), GLECMA_OK);
        ASSERT_EQ(glecma_slots_get(w.agent, cur, 0, &v), GLECMA_OK);
        ASSERT_EQ(glecma_handle_set(w.agent, cur, v), GLECMA_OK);
      }
      GLECMA_Handle grown;
      ASSERT_EQ(glecma_slots_resize(w.agent, cur, children + 1, &grown, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_slots_set(w.agent, holder, 0, get(w.agent, grown)), GLECMA_OK);
    }
  }
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  check();
  EXPECT_EQ(w.stats().mark_violations, 0u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
