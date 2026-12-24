// SPDX-License-Identifier: LGPL-3.0-only
//
// The ordered table of Map and Set (src/collection/table.c) against a model that is the edition's own: a list that only
// grows, whose removed elements become empty and keep their place (clause 24.1), walked by indices.

#include "../agent_fixture.h"

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "collection/table.h"
#include "key/key.h"
#include "string/str.h"
#include "value/equal.h"

#include <ghoti.io/runtime-core/b/budget.h>

#include <cmath>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace glecma_test;

namespace {

GLECMA_Handle hold(GLECMA_Agent * a, GLECMA_Value v) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_handle_new(a, v, &h, nullptr), GLECMA_OK);
  return h;
}

GLECMA_Handle number(GLECMA_Agent * a, double d) {
  return hold(a, glecma_number(d));
}

GLECMA_Handle text(GLECMA_Agent * a, const std::string & s) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>(s.data()), s.size(), &h, nullptr), GLECMA_OK);
  return h;
}

GLECMA_Handle big(GLECMA_Agent * a, std::vector<GLECMA_BigIntLimb> limbs) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_bigint_from_limbs(a, false, limbs.data(), limbs.size(), &h, nullptr), GLECMA_OK);
  return h;
}

GLECMA_Handle object(GLECMA_Agent * a) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_slots_new(a, 1, &h, nullptr), GLECMA_OK);
  return h;
}

// What an operation reported. It stops the operation at report number `stop`.
struct Work {
  uint64_t units = 0, most = 0;
  int64_t reports = 0, stop = -1;
  GRHEAP_Heap * collect = nullptr; // collects at every report
  GLECMA_WorkPoll poll{};
  Work() {
    poll.context = this;
    poll.work = [](void * c, uint64_t n) {
      auto * self = static_cast<Work *>(c);
      self->units += n;
      self->most = n > self->most ? n : self->most;
      if (self->collect != nullptr) {
        EXPECT_EQ(grheap_collect(self->collect), GRHEAP_OK);
      }
      return self->reports++ != self->stop;
    };
  }
  Work(const Work &) = delete;
};

const GLECMA_MapTable * table_at(GLECMA_Agent * a, GLECMA_Handle t) {
  const GLECMA_MapTable * table = glecma_map_table_of(a, get(a, t));
  EXPECT_NE(table, nullptr);
  return table;
}

GLECMA_Result put(GLECMA_Agent * a, GLECMA_Handle t, GLECMA_Handle key, GLECMA_Handle value, GLECMA_WorkPoll * poll = nullptr,
    GLECMA_Failure * f = nullptr) {
  GLECMA_MapPlace place{};
  GLECMA_Result r = glecma_map_table_find(a, t, key, &place, poll, f);
  if (r != GLECMA_OK) {
    return r;
  }
  if (place.index != GLECMA_MAP_TABLE_NONE) {
    if (value != GLECMA_NO_HANDLE) {
      glecma_map_table_set_value(a, t, place.index, value);
    }
    return GLECMA_OK;
  }
  r = glecma_map_table_reserve(a, t, poll, f);
  if (r == GLECMA_OK) {
    glecma_map_table_append(a, t, key, value, place.hash);
  }
  return r;
}

GLECMA_Result take_out(GLECMA_Agent * a, GLECMA_Handle t, GLECMA_Handle key, bool * was, GLECMA_WorkPoll * poll = nullptr) {
  GLECMA_MapPlace place{};
  GLECMA_Result r = glecma_map_table_find(a, t, key, &place, poll, nullptr);
  *was = r == GLECMA_OK && place.index != GLECMA_MAP_TABLE_NONE;
  return *was ? glecma_map_table_remove(a, t, place, poll, nullptr) : r;
}

uint32_t find_index(GLECMA_Agent * a, GLECMA_Handle t, GLECMA_Handle key) {
  GLECMA_MapPlace place{};
  EXPECT_EQ(glecma_map_table_find(a, t, key, &place, nullptr, nullptr), GLECMA_OK);
  return place.index;
}

// The contents in order, through a cursor.
std::vector<std::pair<GLECMA_Value, GLECMA_Value>> contents(GLECMA_Agent * a, GLECMA_Handle t) {
  std::vector<std::pair<GLECMA_Value, GLECMA_Value>> out;
  GLECMA_MapCursor c;
  glecma_map_table_open(a, t, &c);
  for (;;) {
    uint32_t i = 0;
    EXPECT_EQ(glecma_map_table_next(a, t, &c, &i, nullptr, nullptr), GLECMA_OK);
    if (i == GLECMA_MAP_TABLE_NONE) {
      return out;
    }
    auto * table = glecma_map_table_of(a, get(a, t));
    const GLECMA_Value * e = glecma_map_table_entry(table, i);
    out.emplace_back(e[0], table->stride == 2 ? e[1] : GLECMA_UNDEFINED);
  }
}

// The keys of a run: each is made twice, in two cells where it has a cell, and the two are one key. The keys past the
// first ones are Numbers.
struct Keys {
  GLECMA_Agent * a;
  std::vector<GLECMA_Handle> one, other;
  void add(GLECMA_Handle x, GLECMA_Handle y) {
    one.push_back(x);
    other.push_back(y);
  }
  explicit Keys(GLECMA_Agent * agent, size_t count) : a(agent) {
    add(number(a, 0.0), number(a, -0.0));
    const GLECMA_Handle nan = number(a, std::numeric_limits<double>::quiet_NaN());
    add(nan, nan);
    add(number(a, 7), hold(a, glecma_double_bits(7.0)));
    add(number(a, 1.5), number(a, 1.5));
    add(text(a, ""), text(a, ""));
    add(text(a, "7"), text(a, "7"));
    const std::string longer(5000, 'k');
    add(text(a, longer), text(a, longer));
    const uint16_t wide[] = {0x3042, 0xD800, 0x61};
    GLECMA_Handle w[2];
    for (GLECMA_Handle & h : w) {
      EXPECT_EQ(glecma_string_from_utf16(a, wide, 3, &h, nullptr), GLECMA_OK);
    }
    add(w[0], w[1]);
    add(big(a, {7}), big(a, {7}));
    add(big(a, std::vector<GLECMA_BigIntLimb>(3000, 9)), big(a, std::vector<GLECMA_BigIntLimb>(3000, 9)));
    for (GLECMA_Value v : {GLECMA_UNDEFINED, GLECMA_NULL, GLECMA_TRUE, GLECMA_FALSE}) {
      add(hold(a, v), hold(a, v));
    }
    for (int i = 0; i < 3; i++) {
      const GLECMA_Handle o = object(a);
      add(o, o);
      GLECMA_Handle s;
      EXPECT_EQ(glecma_symbol_new(a, GLECMA_NO_HANDLE, &s, nullptr), GLECMA_OK);
      add(s, s);
    }
    for (int i = 100; one.size() < count; i++) {
      const GLECMA_Handle n = number(a, i);
      add(n, n);
    }
  }
};

// The edition's list, and the walks over it.
struct Model {
  struct Element {
    int key; // -1: empty
    int value;
  };
  std::vector<Element> list;
  size_t live() const {
    size_t n = 0;
    for (const Element & e : list) {
      n += e.key >= 0;
    }
    return n;
  }
  Element * find(int key) {
    for (Element & e : list) {
      if (e.key == key) {
        return &e;
      }
    }
    return nullptr;
  }
};

struct Walk {
  GLECMA_MapCursor real;
  size_t model;
};

void differential(uint32_t seed, uint32_t stride, int steps, bool delete_newest) {
  SCOPED_TRACE("seed " + std::to_string(seed) + ", stride " + std::to_string(stride));
  World w;
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  const size_t population = 48;
  Keys keys(a, population);
  std::mt19937 random(seed);
  auto below = [&](uint32_t n) { return static_cast<int>(random() % n); };
  GLECMA_Handle t;
  ASSERT_EQ(glecma_map_table_new(a, stride, &t, nullptr), GLECMA_OK);
  Model model;
  std::vector<Walk> walks;
  uint32_t replaced = 0, numbered = 0;
  GLECMA_Handle value = hold(a, GLECMA_UNDEFINED);
  auto key_word = [&](int k) {
    // -0 is kept as +0, and of two equal cells the one that was added first: the word is compared by SameValue.
    return k == 0 ? glecma_number(0.0) : get(a, keys.one[static_cast<size_t>(k)]);
  };
  for (int step = 0; step < steps && !::testing::Test::HasFailure(); step++) {
    const uint64_t generation = table_at(a, t)->generation;
    const int k = below(static_cast<uint32_t>(population));
    const GLECMA_Handle key = (below(2) != 0 ? keys.one : keys.other)[static_cast<size_t>(k)];
    const int action = below(100);
    if (delete_newest && step % 24 >= 12 && step % 24 < 15) {
      // The newest entries go, behind any cursor that is past them, and then come insertions until the table is made anew.
      for (size_t i = model.list.size(); i-- > 0;) {
        if (model.list[i].key >= 0) {
          bool was = false;
          ASSERT_EQ(take_out(a, t, keys.one[static_cast<size_t>(model.list[i].key)], &was), GLECMA_OK);
          ASSERT_TRUE(was);
          model.list[i].key = -1;
          break;
        }
      }
    } else if (action < 45) {
      ASSERT_EQ(glecma_handle_set(a, value, glecma_number_from_int32(step)), GLECMA_OK);
      ASSERT_EQ(put(a, t, key, stride == 2 ? value : GLECMA_NO_HANDLE), GLECMA_OK);
      if (Model::Element * e = model.find(k)) {
        e->value = step;
      } else {
        model.list.push_back({k, step});
      }
    } else if (action < 75) {
      bool was = false;
      ASSERT_EQ(take_out(a, t, key, &was), GLECMA_OK);
      Model::Element * e = model.find(k);
      ASSERT_EQ(was, e != nullptr) << "step " << step;
      if (e != nullptr) {
        e->key = -1;
      }
    } else if (action < 77) {
      ASSERT_EQ(glecma_map_table_clear(a, t, nullptr), GLECMA_OK);
      for (Model::Element & e : model.list) {
        e.key = -1;
      }
    } else if (action < 82 && walks.size() < 5) {
      Walk walk{{}, 0};
      glecma_map_table_open(a, t, &walk.real);
      walks.push_back(walk);
    } else if (action < 84 && !walks.empty()) {
      walks.erase(walks.begin() + below(static_cast<uint32_t>(walks.size()))); // dropped half way: nobody is told
    } else if (!walks.empty()) {
      const size_t i = static_cast<size_t>(below(static_cast<uint32_t>(walks.size())));
      Walk & walk = walks[i];
      while (walk.model < model.list.size() && model.list[walk.model].key < 0) {
        walk.model++;
      }
      uint32_t index = 0;
      ASSERT_EQ(glecma_map_table_next(a, t, &walk.real, &index, nullptr, nullptr), GLECMA_OK);
      if (walk.model == model.list.size()) {
        ASSERT_EQ(index, GLECMA_MAP_TABLE_NONE) << "step " << step;
        walks.erase(walks.begin() + static_cast<ptrdiff_t>(i));
      } else {
        ASSERT_NE(index, GLECMA_MAP_TABLE_NONE) << "step " << step;
        const GLECMA_Value * e = glecma_map_table_entry(glecma_map_table_of(a, get(a, t)), index);
        ASSERT_TRUE(glecma_same_value(e[0], key_word(model.list[walk.model].key))) << "step " << step;
        if (stride == 2) {
          ASSERT_EQ(e[1], glecma_number_from_int32(model.list[walk.model].value)) << "step " << step;
        }
        walk.model++;
      }
    }
    replaced += table_at(a, t)->generation != generation;
    numbered += (table_at(a, t)->flags & GLECMA_MAP_TABLE_SEQUENCES) != 0;
    ASSERT_EQ(table_at(a, t)->live, model.live()) << "step " << step;
    if (step % 16 == 0) {
      const auto all = contents(a, t);
      ASSERT_EQ(all.size(), model.live());
      size_t i = 0;
      for (const Model::Element & e : model.list) {
        if (e.key >= 0) {
          ASSERT_TRUE(glecma_same_value(all[i].first, key_word(e.key))) << "step " << step << ", entry " << i;
          i++;
        }
      }
      for (size_t n = 0; n < population; n++) {
        ASSERT_EQ(find_index(a, t, keys.other[n]) != GLECMA_MAP_TABLE_NONE, model.find(static_cast<int>(n)) != nullptr);
      }
    }
  }
  // What the run is for happened in it.
  EXPECT_GT(replaced, static_cast<uint32_t>(steps) / 100u);
  EXPECT_GT(numbered, 0u);
}

}  // namespace

TEST(Collections, AgreesWithTheListOfTheEdition) {
  for (uint32_t seed = 1; seed <= 6; seed++) {
    differential(seed, seed % 2 + 1, 1500, false);
  }
}

TEST(Collections, AgreesWithTheListWhenTheNewestEntriesGoBehindACursor) {
  for (uint32_t seed = 101; seed <= 106; seed++) {
    differential(seed, seed % 2 + 1, 1500, true);
  }
}

// Keys 0 to 7 and a cursor before 6; 5, 6 and 7 go; the next entry finds no room, and the table is made anew with 0 to 4.
// The new entry is number 8: numbered after the last that is left, the cursor would never see it.
TEST(Collections, AnEntryAddedAfterTheNewestWentIsAfterEveryCursor) {
  World w;
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  GLECMA_Handle t;
  ASSERT_EQ(glecma_map_table_new(a, 1, &t, nullptr), GLECMA_OK);
  GLECMA_Handle key[9];
  for (int i = 0; i < 9; i++) {
    key[i] = number(a, i);
  }
  for (int i = 0; i < 8; i++) {
    ASSERT_EQ(put(a, t, key[i], GLECMA_NO_HANDLE), GLECMA_OK);
  }
  ASSERT_EQ(table_at(a, t)->capacity, 8u);
  GLECMA_MapCursor c;
  uint32_t index = 0;
  glecma_map_table_open(a, t, &c);
  for (int i = 0; i < 6; i++) {
    ASSERT_EQ(glecma_map_table_next(a, t, &c, &index, nullptr, nullptr), GLECMA_OK);
    ASSERT_EQ(index, static_cast<uint32_t>(i));
  }
  for (int i = 5; i < 8; i++) {
    bool was = false;
    ASSERT_EQ(take_out(a, t, key[i], &was), GLECMA_OK);
    ASSERT_TRUE(was);
  }
  ASSERT_EQ(put(a, t, key[8], GLECMA_NO_HANDLE), GLECMA_OK);
  ASSERT_EQ(table_at(a, t)->used, 6u) << "made anew";
  ASSERT_EQ(glecma_map_table_next(a, t, &c, &index, nullptr, nullptr), GLECMA_OK);
  ASSERT_NE(index, GLECMA_MAP_TABLE_NONE);
  EXPECT_EQ(glecma_map_table_entry(glecma_map_table_of(a, get(a, t)), index)[0], glecma_number_from_int32(8));
  ASSERT_EQ(glecma_map_table_next(a, t, &c, &index, nullptr, nullptr), GLECMA_OK);
  EXPECT_EQ(index, GLECMA_MAP_TABLE_NONE);
}

// The work of n operations is a constant each, whatever n is: insertion, lookup, removal, and the queue, which takes the
// first entry that a new cursor finds and removes it.
TEST(Collections, TheWorkOfAnOperationDoesNotGrowWithTheCollection) {
  enum { INSERT, FIND, QUEUE, REMOVE, KINDS };
  const uint32_t least = 125000;
  for (uint32_t n = least; n <= 8 * least; n *= 2) {
    World w(steady());
    GLECMA_Agent * a = w.agent;
    Scope scope(a);
    GLECMA_Handle t, key = hold(a, GLECMA_UNDEFINED);
    ASSERT_EQ(glecma_map_table_new(a, 1, &t, nullptr), GLECMA_OK);
    Work work[KINDS];
    auto set_key = [&](uint32_t i) { (void)glecma_handle_set(a, key, glecma_number(i)); };
    for (uint32_t i = 0; i < n; i++) {
      set_key(i);
      ASSERT_EQ(put(a, t, key, GLECMA_NO_HANDLE, &work[INSERT].poll), GLECMA_OK);
    }
    for (uint32_t i = 0; i < n; i++) {
      set_key(i);
      GLECMA_MapPlace place{};
      ASSERT_EQ(glecma_map_table_find(a, t, key, &place, &work[FIND].poll, nullptr), GLECMA_OK);
      ASSERT_EQ(place.index, i);
    }
    // Half the entries leave as from a queue, while as many come in.
    for (uint32_t i = 0; i < n / 2; i++) {
      GLECMA_MapCursor c;
      uint32_t index = 0;
      glecma_map_table_open(a, t, &c);
      ASSERT_EQ(glecma_map_table_next(a, t, &c, &index, &work[QUEUE].poll, nullptr), GLECMA_OK);
      ASSERT_NE(index, GLECMA_MAP_TABLE_NONE);
      (void)glecma_handle_set(a, key, glecma_map_table_entry(glecma_map_table_of(a, get(a, t)), index)[0]);
      ASSERT_EQ(get(a, key), glecma_number(i));
      bool was = false;
      ASSERT_EQ(take_out(a, t, key, &was, &work[QUEUE].poll), GLECMA_OK);
      ASSERT_TRUE(was);
      set_key(n + i);
      ASSERT_EQ(put(a, t, key, GLECMA_NO_HANDLE, &work[QUEUE].poll), GLECMA_OK);
    }
    // The rest from the newest, so that the smaller tables are of entries at the front.
    for (uint32_t i = n + n / 2; i-- > n / 2;) {
      set_key(i);
      bool was = false;
      ASSERT_EQ(take_out(a, t, key, &was, &work[REMOVE].poll), GLECMA_OK);
      ASSERT_TRUE(was);
    }
    EXPECT_EQ(table_at(a, t)->live, 0u);
    EXPECT_LE(table_at(a, t)->capacity, 64u) << "a table that is nearly empty is made small";
    const uint64_t operations[KINDS] = {n, n, n / 2, n};
    for (int k = 0; k < KINDS; k++) {
      EXPECT_LE(work[k].units, 12 * operations[k]) << "kind " << k << " of " << n;
      EXPECT_LE(work[k].most, uint64_t{GLECMA_WORK_CHUNK});
    }
  }
}

// The entries at the front that are gone are passed over by one cursor, not by every one that is opened: they went from the last
// to the first, so no removal could tell that all of them had.
TEST(Collections, TheFrontIsPassedOverOnce) {
  World w(steady());
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  GLECMA_Handle t;
  ASSERT_EQ(glecma_map_table_new(a, 1, &t, nullptr), GLECMA_OK);
  bool was = false;
  for (int i = 0; i < 1000; i++) {
    ASSERT_EQ(put(a, t, number(a, i), GLECMA_NO_HANDLE), GLECMA_OK);
  }
  for (int i = 500; i-- > 0;) {
    ASSERT_EQ(take_out(a, t, number(a, i), &was), GLECMA_OK);
    ASSERT_TRUE(was);
  }
  ASSERT_EQ(table_at(a, t)->used, 1000u) << "not made anew";
  Work work;
  for (int i = 0; i < 100; i++) {
    GLECMA_MapCursor c;
    uint32_t index = 0;
    glecma_map_table_open(a, t, &c);
    ASSERT_EQ(glecma_map_table_next(a, t, &c, &index, &work.poll, nullptr), GLECMA_OK);
    ASSERT_EQ(index, 500u);
  }
  EXPECT_LE(work.units, 500u + 100u);
}

// Growth takes the hashes it has: with keys of ten thousand units it reports what it does with keys of none.
TEST(Collections, GrowthReadsNoKey) {
  uint64_t units[2] = {0, 0};
  for (int k = 0; k < 2; k++) {
    World w(steady());
    GLECMA_Agent * a = w.agent;
    Scope scope(a);
    GLECMA_Handle t;
    ASSERT_EQ(glecma_map_table_new(a, 1, &t, nullptr), GLECMA_OK);
    for (int i = 0; i < 64; i++) {
      const GLECMA_Handle key = k == 0 ? number(a, i) : big(a, std::vector<GLECMA_BigIntLimb>(5000, static_cast<uint32_t>(i + 1)));
      ASSERT_EQ(put(a, t, key, GLECMA_NO_HANDLE), GLECMA_OK);
    }
    ASSERT_EQ(table_at(a, t)->used, table_at(a, t)->capacity);
    Work work;
    ASSERT_EQ(glecma_map_table_reserve(a, t, &work.poll, nullptr), GLECMA_OK);
    EXPECT_EQ(table_at(a, t)->capacity, 128u);
    units[k] = work.units;
  }
  EXPECT_EQ(units[0], 64u);
  EXPECT_EQ(units[1], units[0]);
}

// Stopped at every report in turn, with a collection at each, an insertion leaves the collection as it was: while the key is
// hashed, while it is compared, and while the table grows.
TEST(Collections, AnInsertionThatIsStoppedChangesNothing) {
  World w;
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  GLECMA_Handle t;
  ASSERT_EQ(glecma_map_table_new(a, 2, &t, nullptr), GLECMA_OK);
  const uint32_t n = 1u << 14; // a growth of four reports
  for (uint32_t i = 0; i < n - 1; i++) {
    Scope inner(a);
    const GLECMA_Handle key = number(a, i);
    ASSERT_EQ(put(a, t, key, key), GLECMA_OK);
  }
  const GLECMA_Handle present = big(a, std::vector<GLECMA_BigIntLimb>(10000, 3)), zero = number(a, 0);
  ASSERT_EQ(put(a, t, present, zero), GLECMA_OK);
  ASSERT_EQ(table_at(a, t)->used, n);
  ASSERT_EQ(table_at(a, t)->capacity, n);
  const GLECMA_Handle keys[] = {big(a, std::vector<GLECMA_BigIntLimb>(10000, 4)), text(a, std::string(20000, 'n')),
      big(a, std::vector<GLECMA_BigIntLimb>(10000, 3))};
  for (const GLECMA_Handle key : keys) {
    const bool found = key == keys[2];
    // Five of the hash; then five of the comparison, or four of the growth; and one for each entry of the chain, whose length the agent's
    // seed decides: with as many entries as places, a chain of twenty is not to be met.
    const int stops = 32;
    for (int stop = 0; stop <= stops; stop++) {
      Work work;
      work.stop = stop;
      work.collect = w.heap;
      const GLECMA_Result r = put(a, t, key, zero, &work.poll);
      if (r == GLECMA_OK) {
        ASSERT_GE(stop, 4) << "stopped less often than the growth is long"; // a string keeps its hash
        if (!found) {
          EXPECT_EQ(table_at(a, t)->capacity, 2 * n);
        }
        break;
      }
      ASSERT_EQ(r, GLECMA_ERR_LIMIT);
      ASSERT_TRUE(work.poll.aborted);
      ASSERT_LT(stop, stops) << "stopped more often than the work is long";
      EXPECT_EQ(table_at(a, t)->capacity, n);
      EXPECT_EQ(table_at(a, t)->live, n);
      const auto all = contents(a, t);
      ASSERT_EQ(all.size(), n);
      for (uint32_t i = 0; i < n - 1; i++) {
        ASSERT_EQ(all[i].first, glecma_number(i));
        ASSERT_EQ(all[i].second, glecma_number(i));
      }
    }
    if (!found) {
      bool was = false; // room for the next key again, in a table as full as before
      ASSERT_EQ(take_out(a, t, key, &was), GLECMA_OK);
      ASSERT_TRUE(was);
      GLECMA_Handle copy;
      ASSERT_EQ(glecma_map_table_copy(a, t, &copy, nullptr, nullptr), GLECMA_OK);
      ASSERT_EQ(table_at(a, copy)->live, n);
      GLECMA_Handle smaller;
      ASSERT_EQ(glecma_map_table_new(a, 2, &smaller, nullptr), GLECMA_OK);
      for (uint32_t i = 0; i < n; i++) {
        Scope inner(a);
        const GLECMA_Value * e = glecma_map_table_entry(glecma_map_table_of(a, get(a, copy)), i);
        const GLECMA_Handle k = hold(a, e[0]), v = hold(a, e[1]);
        ASSERT_EQ(put(a, smaller, k, v), GLECMA_OK);
      }
      ASSERT_EQ(table_at(a, smaller)->capacity, n);
      ASSERT_EQ(glecma_handle_set(a, t, get(a, smaller)), GLECMA_OK);
    }
  }
}

// The cap: as many as it says, and at one more a refusal that names it and changes nothing. What is there is still found.
TEST(Collections, TheCapIsExact) {
  WorldConfig c = steady();
  c.engine_options = [](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_COLLECTION_ENTRIES, 100), GLECMA_OK);
  };
  World w(c);
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  GLECMA_Handle t;
  ASSERT_EQ(glecma_map_table_new(a, 1, &t, nullptr), GLECMA_OK);
  for (int i = 0; i < 100; i++) {
    ASSERT_EQ(put(a, t, number(a, i), GLECMA_NO_HANDLE), GLECMA_OK);
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(put(a, t, number(a, 100), GLECMA_NO_HANDLE, nullptr, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "collection_entries");
  EXPECT_EQ(table_at(a, t)->live, 100u);
  EXPECT_EQ(put(a, t, number(a, 50), GLECMA_NO_HANDLE), GLECMA_OK);
  bool was = false;
  ASSERT_EQ(take_out(a, t, number(a, 50), &was), GLECMA_OK);
  EXPECT_TRUE(was);
  EXPECT_EQ(put(a, t, number(a, 100), GLECMA_NO_HANDLE), GLECMA_OK) << "the cap is on those that are left";
}

namespace {

// Fills the heap until it can give no cell of up to 64 words, with a budget of what it has then: whatever asks for memory next is
// refused. `out_filler` keeps the cells.
void exhaust(World & w, GLECMA_Handle * out_filler) {
  GLECMA_Agent * a = w.agent;
  *out_filler = hold(a, GLECMA_UNDEFINED);
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
  for (uint32_t words = 64; words != 0; words /= 2) {
    for (;;) {
      Scope inner(a);
      GLECMA_Handle cell;
      if (glecma_slots_new(a, words, &cell, nullptr) != GLECMA_OK) {
        break;
      }
      ASSERT_EQ(glecma_slots_set(a, cell, 0, get(a, *out_filler)), GLECMA_OK);
      ASSERT_EQ(glecma_handle_set(a, *out_filler, get(a, cell)), GLECMA_OK);
    }
  }
}

}  // namespace

// Refused memory: an insertion, a `clear` and a copy say so and change nothing, a removal does without the smaller table,
// and with memory again each does what it does.
TEST(Collections, ARefusalOfMemoryChangesNothing) {
  enum { ADD_NUMBER, ADD_OBJECT, REMOVE, CLEAR, COPY, ACTIONS };
  for (int action = 0; action < ACTIONS; action++) {
    SCOPED_TRACE("action " + std::to_string(action));
    WorldConfig c = steady();
    c.reserve = 0;
    World w(c);
    GLECMA_Agent * a = w.agent;
    Scope scope(a);
    GLECMA_Handle t;
    ASSERT_EQ(glecma_map_table_new(a, 1, &t, nullptr), GLECMA_OK);
    // For the removal: one entry less, and the table is a sixteenth full.
    const uint32_t n = action == REMOVE ? 4097 : 4096, left = action == REMOVE ? 513 : n;
    bool was = false;
    for (uint32_t i = 0; i < n; i++) {
      Scope inner(a);
      ASSERT_EQ(put(a, t, number(a, i), GLECMA_NO_HANDLE), GLECMA_OK);
    }
    for (uint32_t i = left; i < n; i++) {
      Scope inner(a);
      ASSERT_EQ(take_out(a, t, number(a, i), &was), GLECMA_OK);
    }
    const uint32_t capacity = table_at(a, t)->capacity;
    const GLECMA_Handle fresh = action == ADD_OBJECT ? object(a) : number(a, 9999), zero = number(a, 0), one = number(a, 1);
    GLECMA_Handle filler, copy = GLECMA_NO_HANDLE;
    exhaust(w, &filler);
    auto act = [&]() {
      GLECMA_Failure f = GLECMA_FAILURE_INIT;
      const GLECMA_Result r = action <= ADD_OBJECT ? put(a, t, fresh, GLECMA_NO_HANDLE, nullptr, &f)
          : action == REMOVE                      ? take_out(a, t, zero, &was)
          : action == CLEAR                       ? glecma_map_table_clear(a, t, &f)
                                                  : glecma_map_table_copy(a, t, &copy, nullptr, &f);
      if (r != GLECMA_OK) {
        EXPECT_EQ(r, GLECMA_ERR_LIMIT);
        EXPECT_STREQ(f.limit, "memory");
      }
      return r;
    };
    const GLECMA_Result r = act();
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
    ASSERT_EQ(table_at(a, t)->capacity, capacity);
    if (action == REMOVE) {
      ASSERT_EQ(r, GLECMA_OK);
      EXPECT_EQ(table_at(a, t)->live, left - 1);
      EXPECT_EQ(find_index(a, t, zero), GLECMA_MAP_TABLE_NONE);
      EXPECT_NE(find_index(a, t, one), GLECMA_MAP_TABLE_NONE);
      EXPECT_EQ(contents(a, t).size(), left - 1);
      continue;
    }
    ASSERT_EQ(r, GLECMA_ERR_LIMIT);
    ASSERT_EQ(table_at(a, t)->live, left);
    ASSERT_EQ(contents(a, t).size(), left);
    ASSERT_EQ(act(), GLECMA_OK);
    EXPECT_EQ(table_at(a, action == COPY ? copy : t)->live, action <= ADD_OBJECT ? left + 1 : action == CLEAR ? 0 : left);
  }
}

// The control of the last: with memory, the same removal makes the table small.
TEST(Collections, ARemovalMakesANearlyEmptyTableSmaller) {
  World w(steady());
  GLECMA_Agent * a = w.agent;
  Scope scope(a);
  GLECMA_Handle t;
  ASSERT_EQ(glecma_map_table_new(a, 1, &t, nullptr), GLECMA_OK);
  bool was = false;
  for (uint32_t i = 0; i < 4097; i++) {
    Scope inner(a);
    ASSERT_EQ(put(a, t, number(a, i), GLECMA_NO_HANDLE), GLECMA_OK);
  }
  ASSERT_EQ(table_at(a, t)->capacity, 8192u);
  for (uint32_t i = 4097; i-- > 0;) {
    Scope inner(a);
    ASSERT_EQ(take_out(a, t, number(a, i), &was), GLECMA_OK);
    ASSERT_TRUE(was);
    const uint32_t expected = i > 512 ? 8192 : i > 64 ? 1024 : i > 8 ? 128 : 16;
    ASSERT_EQ(table_at(a, t)->capacity, expected) << i;
    if (i <= 600 || i % 256 == 0) {
      ASSERT_EQ(contents(a, t).size(), i);
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
