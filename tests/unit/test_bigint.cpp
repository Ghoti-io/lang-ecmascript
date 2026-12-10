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

// BigInt: the heap representation behind its limb accessors, against an
// __int128 reference for every value that fits one; the canonical form (no
// high zero limb, no negative zero); equality and order by value; the hash a
// function of the value; and the bigint_bits cap, at a small cap and at the
// default, where a request past it is refused having read only its top limb.

#include "../agent_fixture.h"

#include "agent/agent_internal.h"
#include "bigint/bigint.h"

#include <random>
#include <vector>

#if !defined(_WIN32)
#include <sys/mman.h>
#include <unistd.h>
#endif

using namespace glecma_test;

TEST(BigIntType, IsALeafThatNamesTheCodec) {
  const GRHEAP_Type * t = glecma_bigint_type();
  ASSERT_TRUE(grheap_type_valid(t));
  EXPECT_EQ(t->trace, nullptr);
  EXPECT_EQ(t->codec, &glecma_value_codec);
  EXPECT_NE(t->snapshot, nullptr);
  EXPECT_NE(t->restore, nullptr);
}

#if defined(__SIZEOF_INT128__)
namespace {

__extension__ typedef __int128 I128;
__extension__ typedef unsigned __int128 U128;

// The 32-bit limbs of an __int128's magnitude, least significant first.
std::vector<GLECMA_BigIntLimb> limbs_of(I128 v) {
  U128 m = v < 0 ? -static_cast<U128>(v) : static_cast<U128>(v);
  return {static_cast<uint32_t>(m), static_cast<uint32_t>(m >> 32), static_cast<uint32_t>(m >> 64),
      static_cast<uint32_t>(m >> 96)};
}

GLECMA_Handle big_h(GLECMA_Agent * agent, I128 v) {
  std::vector<GLECMA_BigIntLimb> l = limbs_of(v);
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_bigint_from_limbs(agent, v < 0, l.data(), l.size(), &h, nullptr), GLECMA_OK);
  return h;
}

GLECMA_Value big(GLECMA_Agent * agent, I128 v) {
  return get(agent, big_h(agent, v));
}

I128 value_of(GLECMA_Agent * agent, GLECMA_Value b) {
  GLECMA_Handle h;
  EXPECT_EQ(glecma_handle_new(agent, b, &h, nullptr), GLECMA_OK);
  GLECMA_BigIntLimb l[4] = {0, 0, 0, 0};
  size_t count = 0;
  EXPECT_EQ(glecma_bigint_read_limbs(agent, h, l, 4, &count), GLECMA_OK);
  EXPECT_LE(count, 4u);
  U128 m = (static_cast<U128>(l[3]) << 96) | (static_cast<U128>(l[2]) << 64) | (static_cast<U128>(l[1]) << 32) | l[0];
  return glecma_bigint_value_sign(b) < 0 ? -static_cast<I128>(m) : static_cast<I128>(m);
}

std::vector<I128> samples() {
  std::vector<I128> out = {0, 1, -1, 2, -2, INT64_MAX, INT64_MIN, static_cast<I128>(UINT64_MAX),
      -static_cast<I128>(UINT64_MAX), static_cast<I128>(UINT64_MAX) + 1, -(static_cast<I128>(UINT64_MAX) + 1),
      (static_cast<I128>(1) << 126), -(static_cast<I128>(1) << 126)};
  std::mt19937_64 rng(20261209);
  for (int i = 0; i < 200; i++) {
    unsigned shift = static_cast<unsigned>(rng() % 126);
    I128 v = static_cast<I128>((static_cast<U128>(rng()) << 64 | rng()) >> (127 - shift) >> 1);
    out.push_back(rng() & 1 ? -v : v);
  }
  return out;
}

}  // namespace

// Every sample round-trips through the limb accessors, has the reference's
// sign and bit length, and converts to 64 bits as BigInt.asIntN and asUintN do.
TEST(BigIntModel, EveryValueRoundTripsThroughTheLimbAccessors) {
  World w;
  Scope scope(w.agent);
  for (I128 v : samples()) {
    Scope inner(w.agent);
    GLECMA_Value b = big(w.agent, v);
    ASSERT_TRUE(glecma_value_is_bigint(b));
    EXPECT_TRUE(value_of(w.agent, b) == v);
    EXPECT_EQ(glecma_bigint_value_sign(b), v < 0 ? -1 : v > 0 ? 1 : 0);
    U128 m = v < 0 ? -static_cast<U128>(v) : static_cast<U128>(v);
    uint64_t bits = 0;
    while (m >> bits != 0) {
      bits++;
    }
    EXPECT_EQ(glecma_bigint_value_bit_length(b), bits);
    EXPECT_EQ(glecma_bigint_value_limb_count(b), (bits + 31) / 32) << "no high zero limb";
    bool lossless = false;
    EXPECT_EQ(glecma_bigint_value_to_int64(b, &lossless), static_cast<int64_t>(static_cast<uint64_t>(v)));
    EXPECT_EQ(lossless, v >= INT64_MIN && v <= INT64_MAX);
    EXPECT_EQ(glecma_bigint_value_to_uint64(b, &lossless), static_cast<uint64_t>(v));
    EXPECT_EQ(lossless, v >= 0 && v <= static_cast<I128>(UINT64_MAX));
  }
  GLECMA_Handle a, b;
  ASSERT_EQ(glecma_bigint_from_int64(w.agent, INT64_MIN, &a, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_bigint_value_limb_count(get(w.agent, a)), 2u);
  EXPECT_TRUE(value_of(w.agent, get(w.agent, a)) == INT64_MIN);
  ASSERT_EQ(glecma_bigint_from_uint64(w.agent, UINT64_MAX, &b, nullptr), GLECMA_OK);
  EXPECT_TRUE(value_of(w.agent, get(w.agent, b)) == static_cast<I128>(UINT64_MAX));
}

// The cell holds the arithmetic's form: 32-bit limbs, least significant
// first, read back exactly as they were given, whatever the target's word.
TEST(BigIntModel, TheLimbsAreThirtyTwoBitsLeastSignificantFirst) {
  World w;
  Scope scope(w.agent);
  EXPECT_EQ(sizeof(GLECMA_BigIntLimb), 4u);
  EXPECT_EQ(GLECMA_BIGINT_LIMB_BITS, 32u);
  GLECMA_Handle h;
  ASSERT_EQ(glecma_bigint_from_uint64(w.agent, UINT64_C(0x0123456789ABCDEF), &h, nullptr), GLECMA_OK);
  GLECMA_BigIntLimb l[3] = {0, 0, 0};
  size_t count = 0;
  ASSERT_EQ(glecma_bigint_read_limbs(w.agent, h, l, 3, &count), GLECMA_OK);
  ASSERT_EQ(count, 2u);
  EXPECT_EQ(l[0], 0x89ABCDEFu);
  EXPECT_EQ(l[1], 0x01234567u);
  const GLECMA_BigIntLimb three[] = {0xFFFFFFFFu, 0, 1};
  ASSERT_EQ(glecma_bigint_from_limbs(w.agent, true, three, 3, &h, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_bigint_value_limb_count(get(w.agent, h)), 3u);
  EXPECT_EQ(glecma_bigint_value_bit_length(get(w.agent, h)), 65u);
  ASSERT_EQ(glecma_bigint_read_limbs(w.agent, h, l, 3, &count), GLECMA_OK);
  EXPECT_EQ(l[0], 0xFFFFFFFFu);
  EXPECT_EQ(l[1], 0u);
  EXPECT_EQ(l[2], 1u);
  bool lossless = true;
  EXPECT_EQ(glecma_bigint_value_to_uint64(get(w.agent, h), &lossless), UINT64_MAX - 0xFFFFFFFEu);
  EXPECT_FALSE(lossless);
}

// High zero limbs are dropped and a negative zero is zero: equal values have
// one form, whatever they were made from.
TEST(BigIntModel, TheFormIsCanonical) {
  World w;
  Scope scope(w.agent);
  const GLECMA_BigIntLimb padded[] = {5, 0, 0, 0};
  GLECMA_Handle h, z, nz, five;
  ASSERT_EQ(glecma_bigint_from_limbs(w.agent, true, padded, 4, &h, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_bigint_value_limb_count(get(w.agent, h)), 1u);
  ASSERT_EQ(glecma_bigint_from_int64(w.agent, -5, &five, nullptr), GLECMA_OK);
  EXPECT_TRUE(glecma_bigint_value_equal(get(w.agent, h), get(w.agent, five)));
  const GLECMA_BigIntLimb zeros[] = {0, 0};
  ASSERT_EQ(glecma_bigint_from_limbs(w.agent, true, zeros, 2, &nz, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_bigint_from_limbs(w.agent, false, nullptr, 0, &z, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_bigint_value_sign(get(w.agent, nz)), 0) << "no negative zero";
  EXPECT_EQ(glecma_bigint_value_limb_count(get(w.agent, nz)), 0u);
  EXPECT_TRUE(glecma_bigint_value_equal(get(w.agent, nz), get(w.agent, z)));
  EXPECT_EQ(glecma_bigint_value_hash(w.agent, get(w.agent, nz)), glecma_bigint_value_hash(w.agent, get(w.agent, z)));
  size_t count = 99;
  ASSERT_EQ(glecma_bigint_read_limbs(w.agent, nz, nullptr, 0, &count), GLECMA_OK);
  EXPECT_EQ(count, 0u);
  GLECMA_BigIntLimb one;
  EXPECT_EQ(glecma_bigint_read_limbs(w.agent, h, &one, 0, &count), GLECMA_ERR_INVALID) << "too small";
  EXPECT_EQ(count, 1u) << "the count is still reported";
}

// Equality, order and the hash are by value (BigInt::equal, clause 6.1.6.2.13,
// and BigInt::lessThan, clause 6.1.6.2.12): two cells with one value are
// equal and hash equally.
TEST(BigIntModel, EqualityOrderAndHashAreByValue) {
  World w;
  Scope scope(w.agent);
  std::vector<I128> s = samples();
  s.resize(60);
  for (I128 x : s) {
    for (I128 y : s) {
      Scope inner(w.agent);
      // Both made before either word is read: the second allocation is a
      // GC point that may move the first.
      GLECMA_Handle ha = big_h(w.agent, x), hb = big_h(w.agent, y);
      GLECMA_Value a = get(w.agent, ha), b = get(w.agent, hb);
      EXPECT_EQ(glecma_bigint_value_equal(a, b), x == y);
      EXPECT_EQ(glecma_bigint_value_compare(a, b), x < y ? -1 : x > y ? 1 : 0);
      if (x == y) {
        EXPECT_NE(a, b) << "two cells";
        EXPECT_EQ(glecma_bigint_value_hash(w.agent, a), glecma_bigint_value_hash(w.agent, b));
      }
    }
  }
}

#else
// A target with no 128-bit integer (the 32-bit cross gates) has no
// reference to check the model against; the cap and refusal tests below
// still run there.
TEST(BigIntModel, NeedsA128BitReference) {
  GTEST_SKIP() << "no __int128 on this target";
}
#endif

// The option: its default, its maximum and its setter.
TEST(BigIntBits, TheOptionHasItsDefaultMaximumSetterAndGetter) {
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_BIGINT_BITS), UINT64_C(1) << 30);
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_BIGINT_BITS), GLECMA_BIGINT_BITS_MAX);
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_BIGINT_BITS), "bigint_bits");
  GRCORE_Options * o = nullptr;
  ASSERT_EQ(grcore_options_create(nullptr, &o), GRCORE_OK);
  EXPECT_EQ(glecma_options_get(o, GLECMA_OPTION_BIGINT_BITS), UINT64_C(1) << 30);
  EXPECT_EQ(glecma_options_set(o, GLECMA_OPTION_BIGINT_BITS, GLECMA_BIGINT_BITS_MAX), GLECMA_OK);
  EXPECT_EQ(glecma_options_set(o, GLECMA_OPTION_BIGINT_BITS, GLECMA_BIGINT_BITS_MAX + 1), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_options_get(o, GLECMA_OPTION_BIGINT_BITS), GLECMA_BIGINT_BITS_MAX);
  grcore_options_destroy(o);
}

// At a small cap: exactly the cap's bits is made and one more refused, from
// every maker, with nothing changed.
TEST(BigIntBits, TheCapIsAcceptedAndOnePastRefused) {
  for (uint64_t cap : {uint64_t{1}, uint64_t{31}, uint64_t{32}, uint64_t{33}, uint64_t{63}, uint64_t{64}, uint64_t{65},
           uint64_t{200}}) {
    WorldConfig c;
    c.engine_options = [cap](GRCORE_Options * o) {
      ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_BIGINT_BITS, cap), GLECMA_OK);
    };
    World w(c);
    Scope scope(w.agent);
    std::vector<GLECMA_BigIntLimb> at((cap + 31) / 32, 0), past((cap + 32) / 32, 0);
    at[(cap - 1) / 32] = UINT32_C(1) << ((cap - 1) % 32);
    past[cap / 32] = UINT32_C(1) << (cap % 32);
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_bigint_from_limbs(w.agent, true, at.data(), at.size(), &h, nullptr), GLECMA_OK) << cap;
    EXPECT_EQ(glecma_bigint_value_bit_length(get(w.agent, h)), cap);
    uint64_t live = w.stats().live_objects;
    uint32_t depth = glecma_scope_depth(w.agent);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_bigint_from_limbs(w.agent, false, past.data(), past.size(), &h, &f), GLECMA_ERR_LIMIT) << cap;
    EXPECT_STREQ(f.limit, "bigint_bits");
    EXPECT_EQ(h, GLECMA_NO_HANDLE);
    EXPECT_EQ(w.stats().live_objects, live);
    EXPECT_EQ(glecma_scope_depth(w.agent), depth);
    // From 64 bits: refused below 64 bits, and a value of the cap's width
    // made.
    GLECMA_Result r = glecma_bigint_from_uint64(w.agent, UINT64_MAX, &h, &f);
    EXPECT_EQ(r, cap >= 64 ? GLECMA_OK : GLECMA_ERR_LIMIT) << cap;
    r = glecma_bigint_from_int64(w.agent, 1, &h, &f);
    EXPECT_EQ(r, GLECMA_OK) << "one bit is within every cap";
  }
}

#if !defined(_WIN32)
// At the default cap of 2^30 bits: a magnitude of 2^30 + 1 bits is refused
// having read only its top limb. Every limb below it is in PROT_NONE memory,
// so a read of any of them is a fault, not a pass.
TEST(BigIntBits, TheDefaultCapIsRefusedHavingReadOnlyTheTopLimb) {
  World w;
  Scope scope(w.agent);
  const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  const size_t count = (size_t{1} << 25) + 1; // 2^30 bits in 2^25 limbs, then one more limb
  const size_t bytes = count * sizeof(GLECMA_BigIntLimb);
  const size_t mapped = (bytes + page - 1) / page * page + page;
  void * map = mmap(nullptr, mapped, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  ASSERT_NE(map, MAP_FAILED);
  // The limbs end at the end of the mapping; only the last page is readable.
  auto * end = static_cast<uint8_t *>(map) + mapped;
  auto * limbs = reinterpret_cast<GLECMA_BigIntLimb *>(end - bytes);
  ASSERT_EQ(mprotect(end - page, page, PROT_READ | PROT_WRITE), 0);
  limbs[count - 1] = 1; // bit 2^30: one past the cap
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_bigint_from_limbs(w.agent, false, limbs, count, &h, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "bigint_bits");
  munmap(map, mapped);
}
#endif

TEST(BigIntRefusals, ArgumentsAndTheBudget) {
  World w;
  GLECMA_Handle h;
  EXPECT_EQ(glecma_bigint_from_int64(w.agent, 1, &h, nullptr), GLECMA_ERR_INVALID) << "no scope is open";
  Scope scope(w.agent);
  EXPECT_EQ(glecma_bigint_from_limbs(w.agent, false, nullptr, 1, &h, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_bigint_from_int64(nullptr, 1, &h, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_bigint_from_int64(w.agent, 1, nullptr, nullptr), GLECMA_ERR_INVALID);
  GLECMA_Handle num;
  ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(1), &num, nullptr), GLECMA_OK);
  size_t count;
  EXPECT_EQ(glecma_bigint_read_limbs(w.agent, num, nullptr, 0, &count), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_bigint_cell(w.agent, glecma_number(1)), nullptr);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
