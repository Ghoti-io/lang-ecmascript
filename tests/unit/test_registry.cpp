/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// The table of FinalizationRegistry (collection/registry.h), against a model that knows which targets are held: every record whose target died
// is taken once, in the order of registration, and none whose target lives; a token names its records and no others; and an operation that is
// stopped or refused changes nothing.

#include "../agent_fixture.h"
#include "../object_helpers.h"

#include "agent/agent_internal.h"
#include "collection/registry.h"
#include "heap/heap.h"

#include <ghoti.io/lang-ecmascript/options.h>

#include <algorithm>
#include <random>

using namespace glecma_test;

namespace {

struct Work {
  int64_t reports = 0, stop = -1;
  GRHEAP_Heap * collect = nullptr; // collects at every report
  std::function<void(int64_t)> before;
  GLECMA_WorkPoll poll{};
  Work() {
    poll.context = this;
    poll.work = [](void * c, uint64_t) {
      auto * self = static_cast<Work *>(c);
      if (self->before) {
        self->before(self->reports);
      }
      if (self->collect != nullptr) {
        EXPECT_EQ(grheap_collect(self->collect), GRHEAP_OK);
      }
      return self->reports++ != self->stop;
    };
  }
  Work(const Work &) = delete;
};

GLECMA_Handle undefined(GLECMA_Agent * a) {
  return hold(a, GLECMA_UNDEFINED);
}

GLECMA_Handle registry_new(GLECMA_Agent * a) {
  GLECMA_Handle t = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_registry_new(a, undefined(a), undefined(a), &t, nullptr), GLECMA_OK);
  return t;
}

GLECMA_Registry * table_at(GLECMA_Agent * a, GLECMA_Handle t) {
  return glecma_registry_of(a, get(a, t));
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

// Every third target is a symbol.
GLECMA_Handle target_new(GLECMA_Agent * a, uint32_t i) {
  GLECMA_Handle s = GLECMA_NO_HANDLE;
  if (i % 3 != 0) {
    return new_object(a);
  }
  EXPECT_EQ(glecma_symbol_new(a, GLECMA_NO_HANDLE, &s, nullptr), GLECMA_OK);
  return s;
}

// The held values taken until none is left.
std::vector<int> take_all(GLECMA_Agent * a, GLECMA_Handle t, GLECMA_WorkPoll * poll = nullptr) {
  std::vector<int> out;
  for (;;) {
    Scope inner(a);
    const GLECMA_Handle held = undefined(a);
    bool taken = false;
    EXPECT_EQ(glecma_registry_take(a, t, held, &taken, poll, nullptr), GLECMA_OK);
    if (!taken) {
      EXPECT_EQ(table_at(a, t)->dead, 0u);
      return out;
    }
    out.push_back(static_cast<int>(glecma_number_value(get(a, held))));
  }
}

// `n` records, each with a target in `kept` and with the token in place i % tokens of `names`, the held value i.
void fill(GLECMA_Agent * a, GLECMA_Handle t, GLECMA_Handle kept, GLECMA_Handle names, uint32_t tokens, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) {
    Scope inner(a);
    const GLECMA_Handle target = target_new(a, i);
    ASSERT_EQ(glecma_slots_set(a, kept, i, get(a, target)), GLECMA_OK);
    if (i < tokens) {
      ASSERT_EQ(glecma_slots_set(a, names, i, get(a, target_new(a, i + 1))), GLECMA_OK);
    }
    ASSERT_EQ(glecma_registry_add(a, t, target, hold(a, glecma_number(i)), hold(a, item(a, names, i % tokens)), nullptr, nullptr), GLECMA_OK);
  }
}

}  // namespace

TEST(Registries, AgreesWithAModelWhileTargetsDie) {
  World w(steady());
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  const uint32_t places = 200, tokens = 12, steps = tortured() ? 1500 : 60000;
  const GLECMA_Handle t = registry_new(a), kept = list_new(a, places), names = list_new(a, tokens);
  struct Record {
    int target, token, held; // the target's number, the token's or -1
    bool dead;
  };
  std::vector<Record> model;
  std::vector<int> in_place(places, -1), token_in(tokens, -1); // which target or token a place holds
  std::mt19937 random(5);
  int made = 0, held = 0;
  uint32_t taken_all = 0, removed_all = 0;
  const auto alive = [&](int target) { return std::find(in_place.begin(), in_place.end(), target) != in_place.end(); };
  for (uint32_t step = 0; step < steps; step++) {
    Scope inner(a);
    SCOPED_TRACE("step " + std::to_string(step));
    const uint32_t i = random() % places, k = random() % tokens, what = random() % 100;
    Work work;
    if (what < 25 || in_place[i] < 0) { // the target that was there dies with the next collection
      ASSERT_EQ(glecma_slots_set(a, kept, i, get(a, target_new(a, static_cast<uint32_t>(made)))), GLECMA_OK);
      in_place[i] = made++;
    } else if (what < 28 || token_in[k] < 0) { // and so does a token: what it named stays, and nothing names it again
      ASSERT_EQ(glecma_slots_set(a, names, k, get(a, target_new(a, static_cast<uint32_t>(made)))), GLECMA_OK);
      token_in[k] = made++;
    } else if (what < 80) {
      const bool named = random() % 4 != 0;
      ASSERT_EQ(glecma_registry_add(a, t, hold(a, item(a, kept, i)), hold(a, glecma_number(held)),
                    named ? hold(a, item(a, names, k)) : undefined(a), &work.poll, nullptr), GLECMA_OK);
      model.push_back({in_place[i], named ? token_in[k] : -1, held++, false});
    } else if (what < 86) {
      bool removed = false;
      ASSERT_EQ(glecma_registry_remove(a, t, hold(a, item(a, names, k)), &removed, &work.poll, nullptr), GLECMA_OK);
      const size_t before = model.size();
      model.erase(std::remove_if(model.begin(), model.end(), [&](const Record & r) { return r.token == token_in[k]; }), model.end());
      ASSERT_EQ(removed, model.size() != before);
      removed_all += static_cast<uint32_t>(before - model.size());
    } else if (what < 90) {
      collect(w);
      collect(w);
      for (Record & r : model) {
        r.dead = r.dead || !alive(r.target);
      }
    } else if (what < 93) {
      std::vector<int> expected;
      collect(w);
      collect(w);
      for (const Record & r : model) {
        if (!alive(r.target)) {
          expected.push_back(r.held);
        }
      }
      ASSERT_EQ(take_all(a, t, &work.poll), expected);
      model.erase(std::remove_if(model.begin(), model.end(), [&](const Record & r) { return !alive(r.target); }), model.end());
      taken_all += static_cast<uint32_t>(expected.size());
    }
    ASSERT_EQ(table_at(a, t)->count, model.size());
    ASSERT_LE(table_at(a, t)->capacity, std::max<size_t>(64, 64 * model.size() + 64));
  }
  if (!tortured()) {
    EXPECT_GT(taken_all, 2000u);
    EXPECT_GT(removed_all, 2000u);
  }
}

// Work for one record does not rise with how many there are: a queue of deaths, a name among many, and one taken from a table of holes.
TEST(Registries, TheWorkOfOneRecordDoesNotGrow) {
  uint64_t before = 0;
  for (uint32_t n : {1024u, 4096u, 16384u}) {
    World w(steady());
    GLECMA_Agent * a = w.agent;
    Scope scope(a);
    const GLECMA_Handle t = registry_new(a), kept = list_new(a, n), names = list_new(a, n);
    fill(a, t, kept, names, n, n);
    uint64_t reports = 0;
    for (uint32_t i = 0; i < n; i += 2) {
      Scope inner(a);
      Work work;
      bool removed = false;
      ASSERT_EQ(glecma_registry_remove(a, t, hold(a, item(a, names, i)), &removed, &work.poll, nullptr), GLECMA_OK);
      ASSERT_TRUE(removed);
      reports += static_cast<uint64_t>(work.reports);
    }
    EXPECT_LE(reports, 4u * n);
    EXPECT_LE(reports, before == 0 ? reports : 5 * before);
    before = reports;
  }
}

// Stopped at every report in turn: while the table grows, while it is made smaller, and while its chains are made again. A target that
// dies during it, before the walk or behind it, is found all the same.
TEST(Registries, AnOperationThatIsStoppedLosesNothing) {
  enum { GROW, SHRINK, AGAIN, ACTIONS };
  const uint32_t n = tortured() ? 4096 : 1u << 14;
  for (int action = 0; action < ACTIONS; action++) {
    for (int stop = 0;; stop++) {
      SCOPED_TRACE("action " + std::to_string(action) + " stop " + std::to_string(stop));
      World w(steady());
      GLECMA_Agent * a = w.agent;
      Scope scope(a);
      const GLECMA_Handle t = registry_new(a), kept = list_new(a, n), names = list_new(a, n);
      fill(a, t, kept, names, n, n);
      ASSERT_EQ(table_at(a, t)->capacity, n);
      uint32_t left = n;
      if (action == SHRINK) { // all but one more than a power of two
        left = n / 16 + 1;
        for (uint32_t i = left; i < n; i++) {
          Scope inner(a);
          bool removed = false;
          ASSERT_EQ(glecma_registry_remove(a, t, hold(a, item(a, names, i)), &removed, nullptr, nullptr), GLECMA_OK);
        }
      }
      if (action == AGAIN) {
        table_at(a, t)->flags = GLECMA_REGISTRY_STALE;
      }
      Work work;
      work.stop = stop;
      work.collect = w.heap;
      std::vector<int> expected;
      work.before = [&](int64_t report) { // the first and the last of those that are left, by turns
        const uint32_t i = report % 2 == 0 ? static_cast<uint32_t>(report) + 1 : left - 1 - static_cast<uint32_t>(report);
        ASSERT_EQ(glecma_slots_set(a, kept, i, GLECMA_UNDEFINED), GLECMA_OK);
        expected.push_back(static_cast<int>(i));
      };
      const GLECMA_Handle fresh = new_object(a), first = hold(a, item(a, names, 0));
      ASSERT_EQ(glecma_slots_set(a, kept, 0, get(a, fresh)), GLECMA_OK);
      bool did = false;
      const GLECMA_Result r = action == GROW ? glecma_registry_add(a, t, fresh, hold(a, glecma_number(n)), fresh, &work.poll, nullptr)
                                             : glecma_registry_remove(a, t, first, &did, &work.poll, nullptr);
      if (r != GLECMA_OK) {
        ASSERT_EQ(r, GLECMA_ERR_LIMIT);
        ASSERT_TRUE(work.poll.aborted);
        ASSERT_LT(stop, 60);
      } else {
        ASSERT_GT(stop, 0) << "the work was never reported";
        EXPECT_EQ(table_at(a, t)->capacity, action == GROW ? 2 * n : action == SHRINK ? n / 8 : n);
      }
      if (!did && action != GROW) { // record 0 is still there and its target, which `kept` held, has gone
        expected.push_back(0);
      }
      if (action == GROW) {
        expected.push_back(0);
      }
      collect(w);
      collect(w);
      std::sort(expected.begin(), expected.end());
      ASSERT_EQ(take_all(a, t), expected);
      EXPECT_EQ(table_at(a, t)->count, left - expected.size() + (action == GROW && r == GLECMA_OK) - (did ? 1 : 0));
      if (r == GLECMA_OK) {
        break;
      }
    }
  }
}

// The cap is refused by name, counts what is there, and falls with what is taken away.
TEST(Registries, TheCapCountsTheRecords) {
  WorldConfig c = steady();
  c.engine_options = [](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_COLLECTION_ENTRIES, 100), GLECMA_OK);
  };
  World w(c);
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  const GLECMA_Handle t = registry_new(a), kept = list_new(a, 100), names = list_new(a, 100), fresh = new_object(a);
  fill(a, t, kept, names, 100, 100);
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_registry_add(a, t, fresh, undefined(a), undefined(a), nullptr, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "collection_entries");
  bool removed = false;
  EXPECT_EQ(glecma_registry_remove(a, t, hold(a, item(a, names, 42)), &removed, nullptr, nullptr), GLECMA_OK);
  EXPECT_TRUE(removed);
  EXPECT_EQ(glecma_registry_add(a, t, fresh, undefined(a), undefined(a), nullptr, nullptr), GLECMA_OK);
}

TEST(Registries, ARefusalOfMemoryChangesNothing) {
  for (uint32_t before : {0u, 4u, 64u}) {
    for (uint64_t nth = 1;; nth++) {
      SCOPED_TRACE(std::to_string(before) + " records, allocation " + std::to_string(nth));
      World w(steady());
      GLECMA_Agent * a = w.agent;
      Scope scope(a);
      const GLECMA_Handle t = registry_new(a), kept = list_new(a, 64), names = list_new(a, 64), fresh = new_object(a);
      fill(a, t, kept, names, std::max(before, 1u), before);
      ASSERT_EQ(glecma_agent_set_alloc_fault(a, GLECMA_FAULT_OOM, nth), GLECMA_OK);
      const GLECMA_Result r = glecma_registry_add(a, t, fresh, hold(a, glecma_number(1)), fresh, nullptr, nullptr);
      ASSERT_EQ(glecma_agent_set_alloc_fault(a, GLECMA_FAULT_NONE, 0), GLECMA_OK);
      EXPECT_EQ(table_at(a, t)->count, before + (r == GLECMA_OK));
      if (r == GLECMA_OK) {
        break;
      }
      ASSERT_LT(nth, 20u);
      EXPECT_EQ(glecma_registry_add(a, t, fresh, hold(a, glecma_number(1)), fresh, nullptr, nullptr), GLECMA_OK);
      bool removed = false;
      EXPECT_EQ(glecma_registry_remove(a, t, fresh, &removed, nullptr, nullptr), GLECMA_OK);
      EXPECT_TRUE(removed);
      EXPECT_EQ(table_at(a, t)->count, before);
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
