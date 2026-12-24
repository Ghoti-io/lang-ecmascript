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

// SameValue, SameValueZero and IsStrictlyEqual over a table of every kind of
// value (clauses 7.2.9, 7.2.10 and 7.2.14), and the value hash: equal under
// SameValueZero means an equal hash, and an object's hash, which needs the
// heap's stable ID, returns the refusal when the ID cannot be issued.

#include "../agent_fixture.h"

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "key/key.h"
#include "string/str.h"
#include "value/equal.h"

#include <ghoti.io/runtime-core/b/budget.h>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

using namespace glecma_test;

namespace {

// Handles, not words: every value of a table is made before any word is read,
// because under the relocation torture each allocation may move the cells
// made before it.
GLECMA_Handle str(GLECMA_Agent * agent, const std::string & text) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(text.data()), text.size(), &h, nullptr),
      GLECMA_OK);
  return h;
}

GLECMA_Handle bigint(GLECMA_Agent * agent, int64_t v) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_bigint_from_int64(agent, v, &h, nullptr), GLECMA_OK);
  return h;
}

GLECMA_Handle immediate(GLECMA_Agent * agent, GLECMA_Value v) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_handle_new(agent, v, &h, nullptr), GLECMA_OK);
  return h;
}

// A value and the class SameValue puts it in; `zero_class` is the class under
// SameValueZero and `strict_class` under IsStrictlyEqual (-1: equal to
// nothing, NaN under ===).
struct Entry {
  const char * name;
  GLECMA_Handle handle;
  GLECMA_Value value; // read from the handle once every value exists
  int same_class;
  int zero_class;
  int strict_class;
};

}  // namespace

TEST(Equality, TheThreeRelationsOverEveryKindOfValue) {
  World w;
  Scope scope(w.agent);
  const double nan = std::numeric_limits<double>::quiet_NaN();
  GLECMA_Handle sym, sym2, obj, obj2;
  ASSERT_EQ(glecma_symbol_new(w.agent, GLECMA_NO_HANDLE, &sym, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_symbol_new(w.agent, GLECMA_NO_HANDLE, &sym2, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_slots_new(w.agent, 1, &obj, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_slots_new(w.agent, 1, &obj2, nullptr), GLECMA_OK);
  // Every class number is unique to the values that share it.
  std::vector<Entry> table = {
      {"+0", immediate(w.agent, glecma_number(0.0)), 0, 1, 1, 1},
      {"-0", immediate(w.agent, glecma_number(-0.0)), 0, 2, 1, 1},
      {"1 (int32 form)", immediate(w.agent, glecma_number(1.0)), 0, 3, 3, 3},
      {"1 (double form)", immediate(w.agent, glecma_double_bits(1.0)), 0, 3, 3, 3},
      {"1.5", immediate(w.agent, glecma_number(1.5)), 0, 4, 4, 4},
      {"NaN", immediate(w.agent, glecma_number(nan)), 0, 5, 5, -1},
      {"Infinity", immediate(w.agent, glecma_number(INFINITY)), 0, 6, 6, 6},
      {"\"1\"", str(w.agent, "1"), 0, 7, 7, 7},
      {"\"1\" (another cell)", str(w.agent, "1"), 0, 7, 7, 7},
      {"\"\"", str(w.agent, ""), 0, 8, 8, 8},
      {"1n", bigint(w.agent, 1), 0, 9, 9, 9},
      {"1n (another cell)", bigint(w.agent, 1), 0, 9, 9, 9},
      {"0n", bigint(w.agent, 0), 0, 10, 10, 10},
      {"-1n", bigint(w.agent, -1), 0, 11, 11, 11},
      {"symbol", sym, 0, 12, 12, 12},
      {"another symbol", sym2, 0, 13, 13, 13},
      {"object", obj, 0, 14, 14, 14},
      {"another object", obj2, 0, 15, 15, 15},
      {"undefined", immediate(w.agent, GLECMA_UNDEFINED), 0, 16, 16, 16},
      {"null", immediate(w.agent, GLECMA_NULL), 0, 17, 17, 17},
      {"true", immediate(w.agent, GLECMA_TRUE), 0, 18, 18, 18},
      {"false", immediate(w.agent, GLECMA_FALSE), 0, 19, 19, 19},
  };
  for (Entry & e : table) {
    e.value = get(w.agent, e.handle);
  }

  for (const Entry & x : table) {
    for (const Entry & y : table) {
      EXPECT_EQ(glecma_same_value(x.value, y.value), x.same_class == y.same_class) << x.name << " / " << y.name;
      EXPECT_EQ(glecma_same_value_zero(x.value, y.value), x.zero_class == y.zero_class) << x.name << " / " << y.name;
      EXPECT_EQ(glecma_is_strictly_equal(x.value, y.value), x.strict_class != -1 && x.strict_class == y.strict_class)
          << x.name << " / " << y.name;
      if (x.zero_class == y.zero_class) {
        uint32_t hx = 0, hy = 1;
        ASSERT_EQ(glecma_value_hash(w.agent, x.value, &hx, nullptr), GLECMA_OK);
        ASSERT_EQ(glecma_value_hash(w.agent, y.value, &hy, nullptr), GLECMA_OK);
        EXPECT_EQ(hx, hy) << "SameValueZero-equal values hash equally: " << x.name << " / " << y.name;
      }
    }
  }
}

// A Number's two forms are one value: an int32-form word and a double-form
// word of the same integer are the same under all three, and hash equally.
TEST(Equality, ANumbersTwoFormsAreOneValue) {
  World w;
  for (int32_t i : {0, 1, -1, 1 << 30, INT32_MIN, INT32_MAX}) {
    GLECMA_Value small = glecma_number(static_cast<double>(i));
    GLECMA_Value wide = glecma_double_bits(static_cast<double>(i));
    EXPECT_TRUE(glecma_same_value(small, wide)) << i;
    EXPECT_NE(small, wide) << "two words";
    EXPECT_TRUE(glecma_same_value_zero(small, wide)) << i;
    EXPECT_TRUE(glecma_is_strictly_equal(small, wide)) << i;
    uint32_t a, b;
    ASSERT_EQ(glecma_value_hash(w.agent, small, &a, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_value_hash(w.agent, wide, &b, nullptr), GLECMA_OK);
    EXPECT_EQ(a, b) << i;
  }
}

// An object's hash is stable across a collection that moves it, and the
// value hash does not depend on the address.
TEST(ValueHash, AnObjectsHashSurvivesAMove) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle obj;
  ASSERT_EQ(glecma_slots_new(w.agent, 1, &obj, nullptr), GLECMA_OK);
  uint32_t before = 0, after = 1;
  ASSERT_EQ(glecma_value_hash(w.agent, get(w.agent, obj), &before, nullptr), GLECMA_OK);
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  ASSERT_EQ(glecma_value_hash(w.agent, get(w.agent, obj), &after, nullptr), GLECMA_OK);
  EXPECT_EQ(before, after);
}

// A stable ID that cannot be issued is the refusal, not a hash: under the
// budget it is the memory limit, from the allocator it is out of memory, and
// nothing is written. The next try, with the budget lifted, succeeds.
TEST(ValueHash, AnIdThatCannotBeIssuedIsTheRefusal) {
  {
    WorldConfig c = steady();
    c.reserve = 0;
    World w(c);
    Scope scope(w.agent);
    GLECMA_Handle obj;
    ASSERT_EQ(glecma_slots_new(w.agent, 1, &obj, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
    uint32_t hash = 0xABCD;
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    GLECMA_Result r = glecma_value_hash(w.agent, get(w.agent, obj), &hash, &f);
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
    EXPECT_EQ(r, GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "memory");
    EXPECT_EQ(hash, 0xABCDu) << "no hash is written";
    EXPECT_EQ(glecma_value_hash(w.agent, get(w.agent, obj), &hash, &f), GLECMA_OK);
  }
  {
    World w(steady());
    Scope scope(w.agent);
    GLECMA_Handle obj;
    ASSERT_EQ(glecma_slots_new(w.agent, 1, &obj, nullptr), GLECMA_OK);
    // Every allocator request of the ID's issue refused in turn.
    int refused = 0;
    for (size_t k = 0;; k++) {
      uint32_t hash = 0xABCD;
      GLECMA_Failure f = GLECMA_FAILURE_INIT;
      w.allocator.fail_at(w.allocator.calls() + k);
      GLECMA_Result r = glecma_value_hash(w.agent, get(w.agent, obj), &hash, &f);
      w.allocator.fail_at(SIZE_MAX);
      if (r == GLECMA_OK) {
        break;
      }
      refused++;
      EXPECT_EQ(r, GLECMA_ERR_OOM) << k;
      EXPECT_EQ(hash, 0xABCDu);
      ASSERT_LT(k, 16u);
    }
    EXPECT_GE(refused, 1) << "issuing an ID asked the allocator for nothing, so nothing was refused";
  }
  {
    World w;
    uint32_t hash;
    EXPECT_EQ(glecma_value_hash(w.agent, GLECMA_HOLE, &hash, nullptr), GLECMA_ERR_INVALID) << "a sentinel is no value";
    EXPECT_EQ(glecma_value_hash(w.agent, GLECMA_TRUE, nullptr, nullptr), GLECMA_ERR_INVALID);
    EXPECT_EQ(glecma_value_hash(nullptr, GLECMA_TRUE, &hash, nullptr), GLECMA_ERR_INVALID);
  }
}

// Each kind's hash is a function of the seed: the same value under two seeds
// hashes differently (for these), and under one seed always the same.
TEST(ValueHash, EveryKindIsSeeded) {
  auto hashes = [](uint64_t seed) {
    WorldConfig c = steady();
    c.engine_options = [seed](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set_hash_seed(o, seed), GLECMA_OK); };
    World w(c);
    Scope scope(w.agent);
    std::vector<uint32_t> out;
    GLECMA_Handle s = str(w.agent, "seeded"), b = bigint(w.agent, 12345);
    for (GLECMA_Value v : {glecma_number(1.5), glecma_number(7), get(w.agent, s), get(w.agent, b), GLECMA_TRUE,
             GLECMA_NULL}) {
      uint32_t h = 0;
      EXPECT_EQ(glecma_value_hash(w.agent, v, &h, nullptr), GLECMA_OK);
      out.push_back(h);
    }
    return out;
  };
  std::vector<uint32_t> a = hashes(1), b = hashes(2), a2 = hashes(1);
  EXPECT_EQ(a, a2) << "one seed, one hash";
  for (size_t i = 0; i < a.size(); i++) {
    EXPECT_NE(a[i], b[i]) << "kind " << i << " ignores the seed";
  }
}

namespace {

// What a polled operation reported, collecting at every report, and saying to stop at report number `stop`.
struct Reports {
  GRHEAP_Heap * heap = nullptr;
  uint64_t units = 0, most = 0;
  int count = 0, stop = -1;
  GLECMA_WorkPoll poll{};
  explicit Reports(GRHEAP_Heap * h, int s = -1) : heap(h), stop(s) {
    poll.context = this;
    poll.work = [](void * c, uint64_t n) {
      auto * self = static_cast<Reports *>(c);
      self->units += n;
      self->most = n > self->most ? n : self->most;
      EXPECT_EQ(grheap_collect(self->heap), GRHEAP_OK);
      return self->count++ != self->stop;
    };
  }
};

GLECMA_Handle wide_bigint(GLECMA_Agent * agent, size_t limbs, uint32_t low, uint32_t high) {
  std::vector<GLECMA_BigIntLimb> v(limbs, 0x01234567u);
  v.front() = low;
  v.back() = high;
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_bigint_from_limbs(agent, false, v.data(), v.size(), &h, nullptr), GLECMA_OK);
  return h;
}

}  // namespace

// The polled forms answer what the others do, at every length around the size of a report, and report every unit they
// read in parts no larger than one.
TEST(PolledValues, TheHashAndTheRelationAreTheOnesOfTheUnpolledForms) {
  World w;
  for (size_t n : {size_t{1}, size_t{2047}, size_t{2048}, size_t{2049}, size_t{4096}, size_t{4097}, size_t{9000}}) {
    Scope scope(w.agent);
    // Each: a value, an equal one in another cell, one that differs at its end, and the units a full read of it is.
    struct Kind {
      const char * name;
      GLECMA_Handle a, same, last;
      uint64_t units;
    };
    const std::string text(n, 'x');
    std::string other = text;
    other.back() = 'y';
    const Kind kinds[] = {
        {"string", str(w.agent, text), str(w.agent, text), str(w.agent, other), n},
        {"BigInt", wide_bigint(w.agent, n, 1, 1), wide_bigint(w.agent, n, 1, 1), wide_bigint(w.agent, n, 1, 2), 2 * n},
    };
    for (const Kind & k : kinds) {
      SCOPED_TRACE(std::string(k.name) + " of " + std::to_string(n));
      uint32_t plain = 0, polled = 1;
      Reports hashing(w.heap);
      ASSERT_EQ(glecma_value_hash_polled(w.agent, k.a, &polled, &hashing.poll, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_value_hash(w.agent, get(w.agent, k.same), &plain, nullptr), GLECMA_OK);
      EXPECT_EQ(polled, plain);
      EXPECT_EQ(hashing.units, k.units);
      EXPECT_LE(hashing.most, uint64_t{GLECMA_WORK_CHUNK});
      for (GLECMA_Handle y : {k.same, k.last}) {
        Reports comparing(w.heap);
        bool same = false;
        ASSERT_EQ(glecma_same_value_zero_polled(w.agent, k.a, y, &same, &comparing.poll, nullptr), GLECMA_OK);
        EXPECT_EQ(same, y == k.same);
        EXPECT_EQ(comparing.units, k.units);
        EXPECT_LE(comparing.most, uint64_t{GLECMA_WORK_CHUNK});
      }
    }
  }
}

// A value of another kind, or the same cell, is told apart with no unit read.
TEST(PolledValues, NothingIsReadWhereTheWordsDecide) {
  World w;
  Scope scope(w.agent);
  const GLECMA_Handle s = str(w.agent, std::string(10000, 'x')), b = wide_bigint(w.agent, 5000, 1, 1),
                      longer = wide_bigint(w.agent, 5001, 1, 1), zero = immediate(w.agent, glecma_number(0.0)),
                      minus = immediate(w.agent, glecma_number(-0.0)), undefined = immediate(w.agent, GLECMA_UNDEFINED);
  Reports r(w.heap);
  const GLECMA_Handle pairs[][2] = {{s, s}, {b, b}, {zero, minus}, {undefined, undefined}, {s, b}, {b, longer}, {s, zero}};
  for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
    bool same = i >= 4;
    ASSERT_EQ(glecma_same_value_zero_polled(w.agent, pairs[i][0], pairs[i][1], &same, &r.poll, nullptr), GLECMA_OK);
    EXPECT_EQ(same, i < 4) << "pair " << i;
  }
  EXPECT_EQ(r.units, 0u);
}

// A poll that says to stop is obeyed at once, and no hash is written.
TEST(PolledValues, AReportThatSaysToStopEndsThem) {
  World w;
  Scope scope(w.agent);
  const GLECMA_Handle x[] = {str(w.agent, std::string(20000, 'x')), wide_bigint(w.agent, 10000, 1, 1)};
  const GLECMA_Handle y[] = {str(w.agent, std::string(20000, 'x')), wide_bigint(w.agent, 10000, 1, 1)};
  for (int kind = 0; kind < 2; kind++) {
    for (int stop = 0; stop < 4; stop++) {
      uint32_t hash = 0xABCD;
      Reports hashing(w.heap, stop);
      EXPECT_EQ(glecma_value_hash_polled(w.agent, x[kind], &hash, &hashing.poll, nullptr), GLECMA_ERR_LIMIT);
      EXPECT_TRUE(hashing.poll.aborted);
      EXPECT_EQ(hashing.count, stop + 1);
      EXPECT_EQ(hash, 0xABCDu);
      bool same = false;
      Reports comparing(w.heap, stop);
      EXPECT_EQ(glecma_same_value_zero_polled(w.agent, x[kind], y[kind], &same, &comparing.poll, nullptr), GLECMA_ERR_LIMIT);
      EXPECT_TRUE(comparing.poll.aborted);
      EXPECT_EQ(comparing.count, stop + 1);
      EXPECT_FALSE(same);
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
