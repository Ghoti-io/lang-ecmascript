/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// The table of WeakMap and WeakSet (collection/weak_table.h), against a model that knows which keys are held: what is held is found with its
// value, what died takes no room for long, and an operation that is stopped or refused changes nothing.

#include "../agent_fixture.h"
#include "../object_helpers.h"

#include "agent/agent_internal.h"
#include "collection/weak_table.h"
#include "heap/heap.h"
#include "key/key.h"

#include <ghoti.io/lang-ecmascript/options.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-heap/weak.h>

#include <random>

using namespace glecma_test;

namespace {

struct Work {
  uint64_t units = 0;
  int64_t reports = 0, stop = -1;
  GRHEAP_Heap * collect = nullptr; // collects at every report
  GLECMA_WorkPoll poll{};
  Work() {
    poll.context = this;
    poll.work = [](void * c, uint64_t n) {
      auto * self = static_cast<Work *>(c);
      self->units += n;
      if (self->collect != nullptr) {
        EXPECT_EQ(grheap_collect(self->collect), GRHEAP_OK);
      }
      return self->reports++ != self->stop;
    };
  }
  Work(const Work &) = delete;
};

GLECMA_Handle table_new(GLECMA_Agent * a) {
  GLECMA_Handle t = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_weak_table_new(a, &t, nullptr), GLECMA_OK);
  return t;
}

const GLECMA_WeakTable * table_at(GLECMA_Agent * a, GLECMA_Handle t) {
  return glecma_weak_table_of(a, get(a, t));
}

const GLECMA_WeakIndex * index_at(GLECMA_Agent * a, GLECMA_Handle t) {
  return static_cast<const GLECMA_WeakIndex *>(glecma_value_cell(table_at(a, t)->index));
}

GLECMA_Result put(GLECMA_Agent * a, GLECMA_Handle t, GLECMA_Handle key, GLECMA_Handle value, GLECMA_WorkPoll * poll = nullptr,
    GLECMA_Failure * f = nullptr) {
  GLECMA_MapPlace place{};
  GLECMA_Result r = glecma_weak_table_find(a, t, key, &place, poll, f);
  if (r != GLECMA_OK) {
    return r;
  }
  if (place.index != GLECMA_MAP_TABLE_NONE) {
    glecma_weak_table_set_value(a, t, place, value);
    return GLECMA_OK;
  }
  r = glecma_weak_table_reserve(a, t, poll, f);
  if (r == GLECMA_OK) {
    glecma_weak_table_add(a, t, key, value, place.hash);
  }
  return r;
}

// The key's value, or HOLE for a key that is not there.
GLECMA_Value value_of(GLECMA_Agent * a, GLECMA_Handle t, GLECMA_Handle key) {
  GLECMA_MapPlace place{};
  EXPECT_EQ(glecma_weak_table_find(a, t, key, &place, nullptr, nullptr), GLECMA_OK);
  return place.index == GLECMA_MAP_TABLE_NONE ? GLECMA_HOLE : glecma_weak_table_value(a, t, place);
}

GLECMA_Result take_out(GLECMA_Agent * a, GLECMA_Handle t, GLECMA_Handle key, bool * was, GLECMA_WorkPoll * poll = nullptr) {
  GLECMA_MapPlace place{};
  GLECMA_Result r = glecma_weak_table_find(a, t, key, &place, poll, nullptr);
  *was = r == GLECMA_OK && place.index != GLECMA_MAP_TABLE_NONE;
  return *was ? glecma_weak_table_remove(a, t, place, poll, nullptr) : r;
}

// The keys of a run, each held by a word of a list, and let go when that word is cleared. Every third is a symbol.
GLECMA_Handle key_new(GLECMA_Agent * a, uint32_t i) {
  if (i % 3 != 0) {
    return new_object(a);
  }
  GLECMA_Handle s = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_symbol_new(a, GLECMA_NO_HANDLE, &s, nullptr), GLECMA_OK);
  return s;
}

GLECMA_Handle list_new(GLECMA_Agent * a, uint32_t n) {
  GLECMA_Handle list = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_slots_new(a, n, &list, nullptr), GLECMA_OK);
  for (uint32_t i = 0; i < n; i++) {
    EXPECT_EQ(glecma_slots_set(a, list, i, GLECMA_UNDEFINED), GLECMA_OK);
  }
  return list;
}

GLECMA_Value item(GLECMA_Agent * a, GLECMA_Handle list, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  EXPECT_EQ(glecma_slots_get(a, list, i, &v), GLECMA_OK);
  return v;
}

}  // namespace

TEST(WeakTables, AgreesWithAModelWhileKeysDie) {
  World w;
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  const uint32_t n = 300, steps = tortured() ? 1500 : 40000;
  const GLECMA_Handle t = table_new(a), held = list_new(a, n);
  std::vector<int> model(n, -1); // the value of the key in place i; -1: not in the table
  std::mt19937 random(9);
  uint32_t most = 0, made = 0;
  for (uint32_t step = 0; step < steps; step++) {
    Scope inner(a);
    const uint32_t i = random() % n, what = random() % 100;
    const GLECMA_Value word = item(a, held, i);
    if (word == GLECMA_UNDEFINED || what < 25) { // another key in its place: the one that was there dies
      const GLECMA_Handle key = key_new(a, made++);
      ASSERT_EQ(glecma_slots_set(a, held, i, get(a, key)), GLECMA_OK);
      model[i] = -1;
      ASSERT_EQ(value_of(a, t, key), GLECMA_HOLE);
      continue;
    }
    const GLECMA_Handle key = hold(a, word);
    Work work;
    if (what < 70) {
      ASSERT_EQ(put(a, t, key, hold(a, glecma_number(step)), &work.poll), GLECMA_OK);
      model[i] = static_cast<int>(step);
    } else if (what < 80) {
      bool was = false;
      ASSERT_EQ(take_out(a, t, key, &was, &work.poll), GLECMA_OK);
      ASSERT_EQ(was, model[i] >= 0);
      model[i] = -1;
    } else if (what == 99 && step % 7 == 0) {
      collect(w);
    }
    ASSERT_EQ(value_of(a, t, key), model[i] < 0 ? GLECMA_HOLE : glecma_number(model[i])) << "step " << step;
    most = std::max(most, table_at(a, t)->capacity);
  }
  for (uint32_t i = 0; i < n; i++) {
    Scope inner(a);
    if (item(a, held, i) != GLECMA_UNDEFINED) {
      EXPECT_EQ(value_of(a, t, hold(a, item(a, held, i))), model[i] < 0 ? GLECMA_HOLE : glecma_number(model[i])) << i;
    }
  }
  if (!tortured()) {
    EXPECT_GT(made, 10000u);
    EXPECT_LE(most, 65536u);
  }
}

// The room of the dead is used again: with a collection now and then a table that is given keys for ever stays as large as those alive ask.
TEST(WeakTables, TheDeadMakeRoom) {
  World w(steady());
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  const GLECMA_Handle t = table_new(a), one = hold(a, glecma_number(1)), kept = list_new(a, 100);
  for (uint32_t i = 0; i < 50000; i++) {
    Scope inner(a);
    const GLECMA_Handle key = new_object(a);
    ASSERT_EQ(glecma_slots_set(a, kept, i % 100, get(a, key)), GLECMA_OK);
    ASSERT_EQ(put(a, t, key, one), GLECMA_OK);
    if (i % 100 == 99) {
      collect(w);
    }
    ASSERT_LE(table_at(a, t)->capacity, 512u) << i;
  }
  // Those let go are few enough for a small table once room is asked for.
  for (uint32_t i = 0; i < 100; i++) {
    ASSERT_EQ(glecma_slots_set(a, kept, i, GLECMA_UNDEFINED), GLECMA_OK);
  }
  collect(w);
  for (uint32_t i = 0; i < 512; i++) {
    Scope inner(a);
    ASSERT_EQ(put(a, t, new_object(a), one), GLECMA_OK);
    collect(w);
  }
  EXPECT_LE(table_at(a, t)->capacity, 8u);
}

// A value is held by its key alone: a key that only its own value reaches dies with it, and one that another pair's value reaches lives as
// long as that pair's key.
TEST(WeakTables, AValueDoesNotKeepItsKey) {
  World w(steady());
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  const GLECMA_Handle t = table_new(a), first = list_new(a, 1), last = hold(a, glecma_number(3));
  GLECMA_Handle watch = GLECMA_NO_HANDLE;
  {
    Scope inner(a);
    const GLECMA_Handle circular = list_new(a, 1), second = list_new(a, 1);
    ASSERT_EQ(glecma_slots_set(a, circular, 0, get(a, circular)), GLECMA_OK);
    ASSERT_EQ(put(a, t, circular, circular), GLECMA_OK);
    ASSERT_EQ(put(a, t, second, last), GLECMA_OK);
    ASSERT_EQ(put(a, t, first, second), GLECMA_OK);
  }
  collect(w);
  uint32_t live = 0;
  for (uint32_t i = 0; i < table_at(a, t)->capacity; i++) {
    const auto * pair = reinterpret_cast<const uint64_t *>(table_at(a, t) + 1) + static_cast<size_t>(i) * 2;
    live += grheap_weak_read_word(w.heap, nullptr, pair) != 0;
  }
  EXPECT_EQ(live, 2u);
  watch = hold(a, value_of(a, t, first));
  EXPECT_EQ(value_of(a, t, watch), glecma_number(3));
  EXPECT_EQ(index_at(a, t)->linked, 3u) << "the dead pair is still in its chain, where it equals nothing";
}

// Stopped at every report in turn, with a collection at each: while the table grows, while its room is swept, and while it is made smaller.
TEST(WeakTables, AnOperationThatIsStoppedChangesNothing) {
  enum { GROW, SWEEP, SHRINK, ACTIONS };
  const uint32_t n = tortured() ? 4096 : 1u << 14;
  for (int action = 0; action < ACTIONS; action++) {
    for (int stop = 0;; stop++) {
      SCOPED_TRACE("action " + std::to_string(action) + " stop " + std::to_string(stop));
      World w;
      GLECMA_Agent * a = w.agent;
      Scope scope(a);
      const GLECMA_Handle t = table_new(a), kept = list_new(a, n), fresh = new_object(a), one = hold(a, glecma_number(1));
      for (uint32_t i = 0; i < n; i++) {
        Scope inner(a);
        const GLECMA_Handle key = new_object(a);
        ASSERT_EQ(glecma_slots_set(a, kept, i, get(a, key)), GLECMA_OK);
        ASSERT_EQ(put(a, t, key, hold(a, glecma_number(i))), GLECMA_OK);
      }
      ASSERT_EQ(table_at(a, t)->capacity, n);
      const uint32_t left = action == GROW ? n : action == SWEEP ? n / 2 : n / 16 + 1;
      for (uint32_t i = left; i < n; i++) {
        Scope inner(a);
        bool was = false;
        if (action == SHRINK) {
          ASSERT_EQ(take_out(a, t, hold(a, item(a, kept, i)), &was), GLECMA_OK);
        }
        ASSERT_EQ(glecma_slots_set(a, kept, i, GLECMA_UNDEFINED), GLECMA_OK);
      }
      collect(w);
      ASSERT_EQ(table_at(a, t)->capacity, n);
      Work work;
      work.stop = stop;
      work.collect = w.heap;
      bool was = false;
      const GLECMA_Handle zero = hold(a, item(a, kept, 0));
      const GLECMA_Result r = action == SHRINK ? take_out(a, t, zero, &was, &work.poll) : put(a, t, fresh, one, &work.poll);
      if (r != GLECMA_OK) {
        ASSERT_EQ(r, GLECMA_ERR_LIMIT);
        ASSERT_TRUE(work.poll.aborted);
        ASSERT_LT(stop, 40);
        EXPECT_EQ(table_at(a, t)->capacity, n);
        EXPECT_EQ(value_of(a, t, fresh), GLECMA_HOLE);
      } else {
        ASSERT_GT(stop, 0) << "the work was never reported";
        EXPECT_EQ(table_at(a, t)->capacity, action == GROW ? 2 * n : action == SWEEP ? n : n / 8);
      }
      const bool removed = r == GLECMA_OK && action == SHRINK;
      for (uint32_t i = 0; i < left; i++) {
        Scope inner(a);
        ASSERT_EQ(value_of(a, t, hold(a, item(a, kept, i))), removed && i == 0 ? GLECMA_HOLE : glecma_number(i)) << i;
      }
      if (r == GLECMA_OK) {
        break;
      }
    }
  }
}

// The cap counts the keys that are alive, and only those: at it, an insertion is refused by name and changes nothing, and the death of one key
// makes room for another.
TEST(WeakTables, TheCapCountsTheLiving) {
  WorldConfig c = steady();
  c.engine_options = [](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_COLLECTION_ENTRIES, 100), GLECMA_OK);
  };
  World w(c);
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  const GLECMA_Handle t = table_new(a), kept = list_new(a, 100), one = hold(a, glecma_number(1)), fresh = new_object(a);
  for (uint32_t i = 0; i < 100; i++) {
    Scope inner(a);
    const GLECMA_Handle key = new_object(a);
    ASSERT_EQ(glecma_slots_set(a, kept, i, get(a, key)), GLECMA_OK);
    ASSERT_EQ(put(a, t, key, one), GLECMA_OK) << i;
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(put(a, t, fresh, one, nullptr, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "collection_entries");
  EXPECT_EQ(value_of(a, t, fresh), GLECMA_HOLE);
  ASSERT_EQ(glecma_slots_set(a, kept, 7, GLECMA_UNDEFINED), GLECMA_OK);
  collect(w);
  EXPECT_EQ(put(a, t, fresh, one), GLECMA_OK);
  EXPECT_EQ(value_of(a, t, fresh), glecma_number(1));
  EXPECT_EQ(value_of(a, t, hold(a, item(a, kept, 99))), glecma_number(1));
}

// Refused at every allocation in turn: a new table, an insertion that has to grow it and one that has to give a key its ID leave nothing, and
// then do what they do.
TEST(WeakTables, ARefusalOfMemoryChangesNothing) {
  for (uint32_t before : {0u, 4u, 64u}) {
    for (uint64_t nth = 1;; nth++) {
      SCOPED_TRACE(std::to_string(before) + " pairs, allocation " + std::to_string(nth));
      World w(steady());
      GLECMA_Agent * a = w.agent;
      Scope scope(a);
      const GLECMA_Handle t = table_new(a), kept = list_new(a, 64), fresh = new_object(a), one = hold(a, glecma_number(1));
      for (uint32_t i = 0; i < before; i++) {
        Scope inner(a);
        const GLECMA_Handle key = new_object(a);
        ASSERT_EQ(glecma_slots_set(a, kept, i, get(a, key)), GLECMA_OK);
        ASSERT_EQ(put(a, t, key, one), GLECMA_OK);
      }
      ASSERT_EQ(glecma_agent_set_alloc_fault(a, GLECMA_FAULT_OOM, nth), GLECMA_OK);
      const GLECMA_Result r = put(a, t, fresh, one);
      ASSERT_EQ(glecma_agent_set_alloc_fault(a, GLECMA_FAULT_NONE, 0), GLECMA_OK);
      if (r == GLECMA_OK) {
        EXPECT_GE(nth, before == 0 ? 1u : 3u) << "a growth makes two cells";
        break;
      }
      ASSERT_LT(nth, 20u);
      EXPECT_EQ(value_of(a, t, fresh), GLECMA_HOLE);
      for (uint32_t i = 0; i < before; i++) {
        Scope inner(a);
        ASSERT_EQ(value_of(a, t, hold(a, item(a, kept, i))), glecma_number(1));
      }
      EXPECT_EQ(put(a, t, fresh, one), GLECMA_OK);
      EXPECT_EQ(value_of(a, t, fresh), glecma_number(1));
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
