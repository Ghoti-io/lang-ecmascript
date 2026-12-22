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

// Strings against a reference model that holds a plain std::u16string: every
// operation over generated strings with lone surrogates, NUL and astral
// pairs, in every pair of forms; the string_units cap; the refusals; and the
// GC discipline under the torture gates (every suite here uses the fixture,
// so `make test-torture` and `make test-mark-torture` run it again with a
// collection, a move or a marking step at every GC point).

#include "../agent_fixture.h"

#include "agent/agent_internal.h"
#include "string/str.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-heap/heap.h>

#include <random>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#endif

using namespace glecma_test;

namespace {

using U16 = std::u16string;

// The forms a test makes its strings in: the Latin-1 form on (the default)
// or forced off, restored when the block ends.
struct Form {
  bool was;
  explicit Form(bool latin1) : was(glecma_string_latin1_form()) { glecma_string_set_latin1_form(latin1); }
  ~Form() { glecma_string_set_latin1_form(was); }
  Form(const Form &) = delete;
  Form & operator=(const Form &) = delete;
};

U16 read(GLECMA_Agent * agent, GLECMA_Handle h) {
  uint32_t n = 0;
  EXPECT_EQ(glecma_string_length(agent, h, &n), GLECMA_OK);
  U16 out(n, u'\0');
  EXPECT_EQ(glecma_string_units(agent, h, 0, n, reinterpret_cast<uint16_t *>(out.data())), GLECMA_OK);
  return out;
}

GLECMA_Handle make16(GLECMA_Agent * agent, const U16 & s) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_utf16(agent, reinterpret_cast<const uint16_t *>(s.data()), s.size(), &h, nullptr),
      GLECMA_OK);
  return h;
}

GLECMA_StringKind kind_of(GLECMA_Agent * agent, GLECMA_Handle h) {
  GLECMA_StringKind k = GLECMA_STRING_KIND_COUNT;
  EXPECT_EQ(glecma_string_kind(agent, h, &k), GLECMA_OK);
  return k;
}

bool fits_latin1(const U16 & s) {
  for (char16_t c : s) {
    if (c > 0xFF) {
      return false;
    }
  }
  return true;
}

// A generated string: of a length up to `max`, drawn from a mix that puts
// ASCII, Latin-1, NUL, lone high and low surrogates, astral pairs and other
// BMP units in it, or only ASCII or only Latin-1.
U16 generate(std::mt19937 & rng, size_t max) {
  std::uniform_int_distribution<size_t> len(0, max);
  std::uniform_int_distribution<int> what(0, 9);
  int flavour = what(rng) % 3; // 0 mixed, 1 ASCII only, 2 Latin-1 only
  U16 s;
  size_t n = len(rng);
  while (s.size() < n) {
    int k = flavour == 1 ? 0 : flavour == 2 ? (what(rng) < 7 ? 0 : 1) : what(rng);
    switch (k) {
      case 0: s.push_back(static_cast<char16_t>(0x20 + rng() % 0x5F)); break;
      case 1: s.push_back(static_cast<char16_t>(0x80 + rng() % 0x80)); break;
      case 2: s.push_back(u'\0'); break;
      case 3: s.push_back(static_cast<char16_t>(0xD800 + rng() % 0x400)); break; // lone high (unless a low follows)
      case 4: s.push_back(static_cast<char16_t>(0xDC00 + rng() % 0x400)); break; // lone low
      case 5:
      case 6: {
        uint32_t cp = 0x10000 + rng() % 0x100000;
        s.push_back(static_cast<char16_t>(0xD800 + ((cp - 0x10000) >> 10)));
        s.push_back(static_cast<char16_t>(0xDC00 + ((cp - 0x10000) & 0x3FF)));
        break;
      }
      case 7: s.push_back(static_cast<char16_t>(0x100 + rng() % 0xD700)); break;
      default: s.push_back(static_cast<char16_t>(0xE000 + rng() % 0x2000)); break;
    }
  }
  return s;
}

// The reference conversion to UTF-8, written from the rules (Unicode chapter
// 3 for a pair and a scalar, WTF-8 for a carried surrogate): `rule` 0
// refuses an unpaired surrogate (returns false), 1 replaces it with U+FFFD, 2
// writes its three-byte form.
bool ref_utf8(const U16 & s, int rule, std::string * out, size_t * bad) {
  out->clear();
  auto put = [out](uint32_t cp) {
    if (cp < 0x80) {
      out->push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  };
  for (size_t i = 0; i < s.size(); i++) {
    uint32_t u = s[i];
    if (u >= 0xD800 && u < 0xDC00 && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) {
      put(0x10000 + ((u - 0xD800) << 10) + (s[i + 1] - 0xDC00u));
      i++;
    } else if (u >= 0xD800 && u < 0xE000) {
      if (rule == 0) {
        *bad = i;
        return false;
      }
      put(rule == 1 ? 0xFFFDu : u);
    } else {
      put(u);
    }
  }
  return true;
}

constexpr GCU_Utf_Rule rules[3] = {GCU_UTF_REFUSE, GCU_UTF_REPLACE, GCU_UTF_CARRY};

int sign(int x) {
  return (x > 0) - (x < 0);
}

struct HeapState {
  uint64_t live_objects;
  uint64_t live_bytes;
  uint32_t depth;
  size_t live_blocks;
  static HeapState of(const World & w) {
    GRHEAP_Stats s = w.stats();
    return {s.live_objects, s.live_bytes, glecma_scope_depth(w.agent), w.allocator.live()};
  }
  bool operator==(const HeapState & o) const {
    return live_objects == o.live_objects && live_bytes == o.live_bytes && depth == o.depth &&
        live_blocks == o.live_blocks;
  }
};

}  // namespace

/* ---- The heap type and the kinds ----------------------------------------------- */

TEST(StringType, IsALeafThatNamesTheEnginesCodec) {
  EXPECT_TRUE(grheap_type_valid(glecma_string_type()));
  EXPECT_EQ(glecma_string_type()->codec, &glecma_value_codec);
  EXPECT_EQ(glecma_string_type()->trace, nullptr) << "a string holds no reference";
}

// Every string too short to share text is in the Latin-1 form exactly when its units fit
// (with the form on).
TEST(StringKinds, TheFormFollowsTheUnits) {
  World w;
  Scope scope(w.agent);
  std::mt19937 rng(11);
  for (int i = 0; i < 300; i++) {
    Scope inner(w.agent);
    U16 a = generate(rng, 40), b = generate(rng, 40);
    GLECMA_Handle ha = make16(w.agent, a), hb = make16(w.agent, b), c, sub;
    ASSERT_EQ(glecma_string_concat(w.agent, ha, hb, &c, nullptr), GLECMA_OK);
    U16 ab = a + b;
    uint32_t start = ab.empty() ? 0 : static_cast<uint32_t>(rng() % ab.size());
    uint32_t end = start + static_cast<uint32_t>(rng() % (ab.size() - start + 1));
    ASSERT_EQ(glecma_string_substring(w.agent, c, start, end, &sub, nullptr), GLECMA_OK);
    const std::pair<GLECMA_Handle, U16> made[] = {{ha, a}, {hb, b}, {c, ab}, {sub, ab.substr(start, end - start)}};
    for (const auto & m : made) {
      EXPECT_EQ(kind_of(w.agent, m.first) == GLECMA_STRING_LATIN1, fits_latin1(m.second)) << "case " << i;
    }
  }
  Form wide(false);
  GLECMA_Handle ascii = make16(w.agent, u"plain");
  EXPECT_EQ(kind_of(w.agent, ascii), GLECMA_STRING_UTF16) << "the instrument forces the sixteen-bit form";
}

/* ---- Strings that share their text ------------------------------------------------- */

namespace {

const GRHEAP_Type * type_of(const World & w, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  EXPECT_EQ(glecma_handle_get(w.agent, h, &v), GLECMA_OK);
  return grheap_type_of(w.heap, glecma_value_cell(v));
}

U16 run_of(size_t n, char16_t first) {
  U16 s(n, u'\0');
  for (size_t i = 0; i < n; i++) {
    s[i] = static_cast<char16_t>(first + i % 26);
  }
  return s;
}

}  // namespace

// A long part of a string is a view of its text, a short one and one that is under an eighth of what it would keep alive a
// copy; each keeps its units when the string it is part of is gone and the collector has moved what is left.
TEST(StringViews, ALongPartIsAViewAndASmallShareACopy) {
  World w;
  Scope scope(w.agent);
  const U16 text = run_of(4096, u'a');
  GLECMA_Handle view, copy, share, of_view;
  {
    GLECMA_Handle h = make16(w.agent, text);
    ASSERT_EQ(glecma_string_substring(w.agent, h, 10, 4000, &view, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_string_substring(w.agent, h, 10, 265, &copy, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_string_substring(w.agent, h, 10, 521, &share, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_string_substring(w.agent, view, 5, 1000, &of_view, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_handle_set(w.agent, h, GLECMA_UNDEFINED), GLECMA_OK);
  }
  EXPECT_EQ(type_of(w, view), glecma_string_view_type());
  EXPECT_EQ(type_of(w, of_view), glecma_string_view_type());
  EXPECT_EQ(type_of(w, copy), glecma_string_type());
  EXPECT_EQ(type_of(w, share), glecma_string_type()) << "511 of 4096 units keep the rest alive";
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  EXPECT_EQ(read(w.agent, view), text.substr(10, 3990));
  EXPECT_EQ(read(w.agent, copy), text.substr(10, 255));
  EXPECT_EQ(read(w.agent, share), text.substr(10, 511));
  EXPECT_EQ(read(w.agent, of_view), text.substr(15, 995));
}

// Two strings made by adding to the same one: the first takes the room beside its text, and the second must not write
// there.
TEST(StringViews, TwoAdditionsToOneStringDoNotSeeEachOther) {
  for (bool front : {false, true}) {
    World w;
    Scope scope(w.agent);
    const U16 half = run_of(300, u'A');
    GLECMA_Handle base = make16(w.agent, half), one = make16(w.agent, u"one"), two = make16(w.agent, u"twotwo"), first, second,
        third;
    const auto add = [&](GLECMA_Handle s, GLECMA_Handle x, GLECMA_Handle * out) {
      return front ? glecma_string_concat(w.agent, x, s, out, nullptr) : glecma_string_concat(w.agent, s, x, out, nullptr);
    };
    const auto joined = [&](const U16 & s, const U16 & x) { return front ? x + s : s + x; };
    ASSERT_EQ(add(base, one, &base), GLECMA_OK); // made by an addition, so the next is in a buffer
    ASSERT_EQ(add(base, one, &base), GLECMA_OK);
    U16 want = joined(joined(half, u"one"), u"one");
    ASSERT_EQ(type_of(w, base), glecma_string_view_type());
    ASSERT_EQ(add(base, one, &first), GLECMA_OK);
    ASSERT_EQ(add(base, two, &second), GLECMA_OK);
    ASSERT_EQ(add(first, two, &third), GLECMA_OK);
    EXPECT_EQ(read(w.agent, base), want);
    EXPECT_EQ(read(w.agent, first), joined(want, u"one"));
    EXPECT_EQ(read(w.agent, second), joined(want, u"twotwo"));
    EXPECT_EQ(read(w.agent, third), joined(joined(want, u"one"), u"twotwo"));
  }
}

// Additions at either end, parts and parts of parts of strings that share buffers, against the reference, with collections
// between: a set of strings that stay alive and are all read again at the end.
TEST(StringViews, SharedTextAgreesWithTheReference) {
  size_t views = 0;
  for (unsigned seed = 1; seed <= 6; seed++) {
    World w;
    Scope scope(w.agent);
    std::mt19937 rng(seed);
    std::vector<std::pair<GLECMA_Handle, U16>> live;
    for (int i = 0; i < 8; i++) {
      const U16 s = i % 2 == 0 ? run_of(200 + rng() % 200, u'a') : generate(rng, 300);
      live.emplace_back(make16(w.agent, s), s);
    }
    for (int step = 0; step < 500; step++) {
      Scope inner(w.agent);
      const auto & x = live[rng() % live.size()];
      const auto & y = live[rng() % live.size()];
      GLECMA_Handle made = GLECMA_NO_HANDLE;
      U16 want;
      if (rng() % 5 != 0 && x.second.size() + y.second.size() < 40000) {
        const U16 small = generate(rng, 6);
        const GLECMA_Handle h = make16(w.agent, small);
        const int what = static_cast<int>(rng() % 5);
        const GLECMA_Handle a = what == 0 ? h : x.first, b = what == 0 ? x.first : what < 4 ? h : y.first;
        want = what == 0 ? small + x.second : x.second + (what < 4 ? small : y.second);
        ASSERT_EQ(glecma_string_concat(w.agent, a, b, &made, nullptr), GLECMA_OK);
      } else {
        const uint32_t n = static_cast<uint32_t>(x.second.size());
        const uint32_t start = rng() % (n / (step % 4 == 0 ? 1u : 4u) + 1u), end = n - rng() % ((n - start) / 4u + 1u);
        want = x.second.substr(start, end - start);
        ASSERT_EQ(glecma_string_substring(w.agent, x.first, start, end, &made, nullptr), GLECMA_OK);
      }
      ASSERT_EQ(read(w.agent, made), want) << "seed " << seed << " step " << step;
      views += type_of(w, made) == glecma_string_view_type();
      GLECMA_Value v = GLECMA_UNDEFINED;
      ASSERT_EQ(glecma_handle_get(w.agent, made, &v), GLECMA_OK);
      auto & slot = live[rng() % live.size()];
      ASSERT_EQ(glecma_handle_set(w.agent, slot.first, v), GLECMA_OK);
      slot.second = want;
      if (step % 50 == 0) {
        ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
      }
    }
    for (const auto & s : live) {
      EXPECT_EQ(read(w.agent, s.first), s.second) << "seed " << seed;
      bool eq = false;
      ASSERT_EQ(glecma_string_equal(w.agent, s.first, make16(w.agent, s.second), &eq), GLECMA_OK);
      EXPECT_TRUE(eq);
      uint32_t hash = 0;
      ASSERT_EQ(glecma_string_hash(w.agent, s.first, &hash), GLECMA_OK);
      EXPECT_EQ(hash, glecma_string_hash_units(w.agent->hash_seed, reinterpret_cast<const uint16_t *>(s.second.data()),
                          s.second.size()));
    }
  }
  EXPECT_GT(views, 500u) << "the sweep made few strings that share";
}

// The hash taken in parts is the hash, at every length about a whole number of parts and in both forms, and is kept.
TEST(StringHash, InPartsItIsTheSame) {
  World w;
  Scope scope(w.agent);
  std::mt19937_64 rng(97);
  for (uint32_t parts = 0; parts < 3; parts++) {
    for (uint32_t past = 0; past < 11; past++) {
      const uint32_t n = parts * GLECMA_WORK_CHUNK + past - (parts != 0 ? 5u : 0u);
      for (uint32_t top : {0xFFu, 0xFFFFu}) {
        U16 text(n, u'\0');
        for (char16_t & u : text) {
          u = static_cast<char16_t>(rng() & top);
        }
        GLECMA_Handle s = make16(w.agent, text);
        ASSERT_EQ(glecma_string_hash_polled(w.agent, s, nullptr, nullptr), GLECMA_OK);
        uint32_t kept = 0;
        ASSERT_EQ(glecma_string_hash(w.agent, s, &kept), GLECMA_OK);
        EXPECT_EQ(kept, glecma_string_hash_units(w.agent->hash_seed, reinterpret_cast<const uint16_t *>(text.data()), n))
            << n << " units to " << top;
      }
    }
  }
}

namespace {

// The units an operation reports to its poll, summed over a loop.
struct Work {
  uint64_t units = 0;
  static bool take(void * context, uint64_t n) {
    static_cast<Work *>(context)->units += n;
    return true;
  }
};

// The work of growing a string to `n` units one at a time, at the back or the front, or of taking one off its front until
// nothing is left.
enum Loop { APPEND, PREPEND, SHORTEN };
uint64_t work_of_loop(Loop loop, uint32_t n) {
  World w;
  Scope scope(w.agent);
  Work work;
  GLECMA_WorkPoll poll = {Work::take, &work, false};
  GLECMA_Handle s = loop == SHORTEN ? make16(w.agent, run_of(n, u'a')) : make16(w.agent, u"x"), x = make16(w.agent, u"y");
  for (uint32_t i = 1; i < n; i++) {
    Scope inner(w.agent);
    GLECMA_Handle next = GLECMA_NO_HANDLE;
    EXPECT_EQ(loop == SHORTEN ? glecma_string_substring_polled(w.agent, s, 1, n - i + 1u, &next, &poll, nullptr)
            : loop == APPEND  ? glecma_string_concat_polled(w.agent, s, x, &next, &poll, nullptr)
                              : glecma_string_concat_polled(w.agent, x, s, &next, &poll, nullptr),
        GLECMA_OK);
    GLECMA_Value v = GLECMA_UNDEFINED;
    EXPECT_EQ(glecma_handle_get(w.agent, next, &v), GLECMA_OK);
    EXPECT_EQ(glecma_handle_set(w.agent, s, v), GLECMA_OK);
  }
  return work.units;
}

}  // namespace

// A loop that adds to a string, or takes from it, does work in proportion to the units it handles: eight times the length
// is eight times the work and not sixty-four. The first units are copied each time (a short string shares nothing), which
// is the same at every length.
TEST(StringViews, ALoopOfAdditionsOrOfPartsDoesLinearWork) {
  for (Loop loop : {APPEND, PREPEND, SHORTEN}) {
    const uint64_t least = work_of_loop(loop, 256), small = work_of_loop(loop, 4096) - least,
        large = work_of_loop(loop, 32768) - least;
    EXPECT_LT(large, 12u * small) << "loop " << loop << ": " << small << " and " << large;
    EXPECT_LT(large, 8u * 32768u) << "loop " << loop;
  }
}

// When there is no memory for a buffer with room the plain string is made, and when there is none for that either the
// addition is refused with nothing changed.
TEST(StringViews, AnAdditionFallsBackToAPlainStringWhenTheRoomIsRefused) {
  World w;
  Scope scope(w.agent);
  const U16 text = run_of(1000000, u'a');
  GLECMA_Handle s = make16(w.agent, text), x = make16(w.agent, u"-"), built, more;
  ASSERT_EQ(glecma_string_concat(w.agent, s, x, &built, nullptr), GLECMA_OK);
  // Room for the plain string and not for one with as much again.
  const uint64_t used = grcore_context_memory_in_use(w.ctx);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, used + 1500000), GRCORE_OK);
  const GLECMA_Result r = glecma_string_concat(w.agent, built, x, &more, nullptr);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, UINT64_MAX), GRCORE_OK);
  ASSERT_EQ(r, GLECMA_OK);
  EXPECT_EQ(type_of(w, more), glecma_string_type());
  EXPECT_EQ(read(w.agent, more), text + u"--");
}

/* ---- Against the reference model ------------------------------------------------- */

namespace {

// Every operation on generated strings, each made in the form `fa` or `fb`,
// compared with std::u16string.
void reference_sweep(World & w, unsigned seed, bool fa, bool fb, int cases) {
  std::mt19937 rng(seed);
  for (int i = 0; i < cases; i++) {
    Scope inner(w.agent);
    U16 a = generate(rng, 48);
    U16 b = (i % 5 == 0) ? a : generate(rng, 48); // equal content in distinct cells, often
    GLECMA_Handle ha, hb;
    {
      Form f(fa);
      ha = make16(w.agent, a);
    }
    {
      Form f(fb);
      hb = make16(w.agent, b);
    }
    ASSERT_EQ(read(w.agent, ha), a);
    ASSERT_EQ(read(w.agent, hb), b);
    for (uint32_t k = 0; k < a.size(); k++) {
      uint16_t u = 0;
      ASSERT_EQ(glecma_string_unit_at(w.agent, ha, k, &u), GLECMA_OK);
      ASSERT_EQ(u, static_cast<uint16_t>(a[k]));
    }
    uint16_t u;
    EXPECT_EQ(glecma_string_unit_at(w.agent, ha, static_cast<uint32_t>(a.size()), &u), GLECMA_ERR_INVALID);
    // Equality, the code-unit order and the hash, across the two forms.
    bool eq = false;
    ASSERT_EQ(glecma_string_equal(w.agent, ha, hb, &eq), GLECMA_OK);
    ASSERT_EQ(eq, a == b) << "case " << i;
    int order = 0;
    ASSERT_EQ(glecma_string_compare(w.agent, ha, hb, &order), GLECMA_OK);
    ASSERT_EQ(sign(order), sign(a.compare(b))) << "case " << i;
    ASSERT_EQ(glecma_string_compare(w.agent, hb, ha, &order), GLECMA_OK);
    ASSERT_EQ(sign(order), sign(b.compare(a)));
    uint32_t hash_a = 0, hash_b = 0;
    ASSERT_EQ(glecma_string_hash(w.agent, ha, &hash_a), GLECMA_OK);
    ASSERT_EQ(glecma_string_hash(w.agent, hb, &hash_b), GLECMA_OK);
    if (a == b) {
      ASSERT_EQ(hash_a, hash_b) << "equal strings in forms " << fa << "/" << fb << " hash differently";
    }
    uint32_t again = 0;
    ASSERT_EQ(glecma_string_hash(w.agent, ha, &again), GLECMA_OK);
    ASSERT_EQ(again, hash_a) << "the cached hash changed";
    // Concatenation and substring.
    GLECMA_Handle c, sub;
    ASSERT_EQ(glecma_string_concat(w.agent, ha, hb, &c, nullptr), GLECMA_OK);
    ASSERT_EQ(read(w.agent, c), a + b);
    ASSERT_EQ(read(w.agent, ha), a) << "concatenation changed an operand";
    ASSERT_EQ(read(w.agent, hb), b) << "concatenation changed an operand";
    U16 ab = a + b;
    uint32_t start = static_cast<uint32_t>(rng() % (ab.size() + 1));
    uint32_t end = start + static_cast<uint32_t>(rng() % (ab.size() - start + 1));
    ASSERT_EQ(glecma_string_substring(w.agent, c, start, end, &sub, nullptr), GLECMA_OK);
    ASSERT_EQ(read(w.agent, sub), ab.substr(start, end - start));
    ASSERT_EQ(read(w.agent, c), ab) << "a substring changed its parent";
    // To UTF-8 under each rule, and back.
    for (int r = 0; r < 3; r++) {
      std::string want;
      size_t bad = 0;
      bool ok = ref_utf8(a, r, &want, &bad);
      size_t need = 0;
      GLECMA_Failure f = GLECMA_FAILURE_INIT;
      GLECMA_Result got = glecma_string_to_utf8(w.agent, ha, rules[r], nullptr, 0, &need, &f);
      if (!ok) {
        ASSERT_EQ(got, GLECMA_ERR_CORRUPT);
        ASSERT_EQ(f.location.offset, bad);
        continue;
      }
      ASSERT_EQ(got, GLECMA_OK);
      ASSERT_EQ(need, want.size());
      std::string out(need, '\x01');
      ASSERT_EQ(glecma_string_to_utf8(w.agent, ha, rules[r], out.data(), out.size(), &need, nullptr), GLECMA_OK);
      ASSERT_EQ(out, want) << "case " << i << " rule " << r;
      if (!want.empty()) {
        std::string small(want.size() - 1, '\x7F');
        ASSERT_EQ(glecma_string_to_utf8(w.agent, ha, rules[r], small.data(), small.size(), &need, nullptr),
            GLECMA_ERR_INVALID);
        ASSERT_EQ(need, want.size());
        ASSERT_EQ(small, std::string(want.size() - 1, '\x7F')) << "a short destination was written";
      }
      // From UTF-8 again: the carried form comes back unchanged.
      GLECMA_Handle back;
      Form f2(fb);
      ASSERT_EQ(glecma_string_from_utf8(w.agent, want.data(), want.size(), GCU_UTF_CARRY, &back, nullptr), GLECMA_OK);
      if (r == 2 || r == 0) {
        ASSERT_EQ(read(w.agent, back), a) << "case " << i << " rule " << r;
      }
    }
    // From Latin-1 when the string fits.
    if (fits_latin1(a)) {
      std::vector<uint8_t> bytes(a.begin(), a.end());
      GLECMA_Handle l1;
      Form f(fb);
      ASSERT_EQ(glecma_string_from_latin1(w.agent, bytes.data(), bytes.size(), &l1, nullptr), GLECMA_OK);
      ASSERT_EQ(read(w.agent, l1), a);
      ASSERT_EQ(glecma_string_equal(w.agent, l1, ha, &eq), GLECMA_OK);
      ASSERT_TRUE(eq);
      uint32_t hash_l1 = 0;
      ASSERT_EQ(glecma_string_hash(w.agent, l1, &hash_l1), GLECMA_OK);
      ASSERT_EQ(hash_l1, hash_a);
    }
  }
}

}  // namespace

TEST(StringModel, EveryOperationAgreesWithTheReferenceInEveryPairOfForms) {
  World w;
  Scope scope(w.agent);
  reference_sweep(w, 1, true, true, 400);
  reference_sweep(w, 2, true, false, 400);
  reference_sweep(w, 3, false, true, 400);
  reference_sweep(w, 4, false, false, 200);
}

// The same content in each form is equal and hashes equally, and the hash is
// the function of the code units the reference computes.
TEST(StringModel, EqualUnitsAreEqualAndHashEquallyAcrossForms) {
  World w;
  Scope scope(w.agent);
  std::mt19937 rng(7);
  for (int i = 0; i < 400; i++) {
    Scope inner(w.agent);
    U16 s = generate(rng, 70);
    if (i % 2 == 0) {
      for (auto & c : s) {
        c = static_cast<char16_t>(c & 0xFF); // Latin-1, so both forms can hold it
      }
    }
    GLECMA_Handle narrow, wide;
    {
      Form f(true);
      narrow = make16(w.agent, s);
    }
    {
      Form f(false);
      wide = make16(w.agent, s);
    }
    bool eq = false;
    int order = 1;
    uint32_t h1 = 0, h2 = 0;
    ASSERT_EQ(glecma_string_equal(w.agent, narrow, wide, &eq), GLECMA_OK);
    ASSERT_TRUE(eq);
    ASSERT_EQ(glecma_string_compare(w.agent, narrow, wide, &order), GLECMA_OK);
    ASSERT_EQ(order, 0);
    ASSERT_EQ(glecma_string_hash(w.agent, narrow, &h1), GLECMA_OK);
    ASSERT_EQ(glecma_string_hash(w.agent, wide, &h2), GLECMA_OK);
    ASSERT_EQ(h1, h2);
    ASSERT_EQ(h1, glecma_string_hash_units(w.agent->hash_seed, reinterpret_cast<const uint16_t *>(s.data()), s.size()));
  }
}

// The specification's order is by code unit, not by code point: a lone
// surrogate unit is before a BMP unit above it although the pair it could
// start encodes a larger code point, and a proper prefix is before.
TEST(StringModel, OrderIsByCodeUnitAndAPrefixIsBefore) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle astral = make16(w.agent, u"\U0001F600");    // D83D DE00
  GLECMA_Handle bmp = make16(w.agent, u"～");           // above the surrogates
  GLECMA_Handle prefix = make16(w.agent, u"ab"), longer = make16(w.agent, u"abc");
  GLECMA_Handle latin = make16(w.agent, u"ÿ"), wide = make16(w.agent, u"Ā");
  int o = 0;
  ASSERT_EQ(glecma_string_compare(w.agent, astral, bmp, &o), GLECMA_OK);
  EXPECT_LT(o, 0) << "0xD83D is before 0xFF5E";
  ASSERT_EQ(glecma_string_compare(w.agent, prefix, longer, &o), GLECMA_OK);
  EXPECT_LT(o, 0);
  ASSERT_EQ(glecma_string_compare(w.agent, longer, prefix, &o), GLECMA_OK);
  EXPECT_GT(o, 0);
  ASSERT_EQ(glecma_string_compare(w.agent, latin, wide, &o), GLECMA_OK);
  EXPECT_LT(o, 0) << "0xFF in the Latin-1 form is before 0x100";
  GLECMA_Handle high = make16(w.agent, u"é"), low = make16(w.agent, u"e");
  ASSERT_EQ(glecma_string_compare(w.agent, high, low, &o), GLECMA_OK);
  EXPECT_GT(o, 0) << "bytes compare unsigned";
}

/* ---- Creation ---------------------------------------------------------------------- */

TEST(StringCreate, FromUtf8UnderEachRule) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle h;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  // NUL is a character, and nothing is terminated.
  const char nul[] = {'a', '\0', 'b'};
  ASSERT_EQ(glecma_string_from_utf8(w.agent, nul, 3, GCU_UTF_REFUSE, &h, &f), GLECMA_OK);
  EXPECT_EQ(read(w.agent, h), U16(u"a\0b", 3));
  EXPECT_EQ(kind_of(w.agent, h), GLECMA_STRING_LATIN1);
  // U+00E9 (two bytes) is Latin-1; U+20AC is not; an astral character is a pair.
  ASSERT_EQ(glecma_string_from_utf8(w.agent, "caf\xC3\xA9", 5, GCU_UTF_REFUSE, &h, &f), GLECMA_OK);
  EXPECT_EQ(read(w.agent, h), U16(u"café"));
  EXPECT_EQ(kind_of(w.agent, h), GLECMA_STRING_LATIN1);
  ASSERT_EQ(glecma_string_from_utf8(w.agent, "\xE2\x82\xAC\xF0\x9F\x98\x80", 7, GCU_UTF_REFUSE, &h, &f), GLECMA_OK);
  EXPECT_EQ(read(w.agent, h), U16(u"€\U0001F600"));
  EXPECT_EQ(kind_of(w.agent, h), GLECMA_STRING_UTF16);
  // An encoded surrogate: refused, three U+FFFD, or carried as the unit.
  HeapState before = HeapState::of(w);
  h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_utf8(w.agent, "x\xED\xA0\x80", 4, GCU_UTF_REFUSE, &h, &f), GLECMA_ERR_CORRUPT);
  EXPECT_EQ(f.location.offset, 1u);
  EXPECT_EQ(h, GLECMA_NO_HANDLE);
  EXPECT_TRUE(HeapState::of(w) == before) << "a refusal changed the heap or the scope";
  ASSERT_EQ(glecma_string_from_utf8(w.agent, "x\xED\xA0\x80", 4, GCU_UTF_REPLACE, &h, &f), GLECMA_OK);
  EXPECT_EQ(read(w.agent, h), U16(u"x���"));
  ASSERT_EQ(glecma_string_from_utf8(w.agent, "x\xED\xA0\x80", 4, GCU_UTF_CARRY, &h, &f), GLECMA_OK);
  EXPECT_EQ(read(w.agent, h), U16(u"x") + U16(1, static_cast<char16_t>(0xD800)));
  // A stray continuation byte is replaced, not taken as Latin-1.
  ASSERT_EQ(glecma_string_from_utf8(w.agent, "\x80", 1, GCU_UTF_REPLACE, &h, &f), GLECMA_OK);
  EXPECT_EQ(read(w.agent, h), U16(u"�"));
  EXPECT_EQ(glecma_string_from_utf8(w.agent, "\x80", 1, GCU_UTF_CARRY, &h, &f), GLECMA_ERR_CORRUPT);
  EXPECT_EQ(glecma_string_from_utf8(w.agent, "a", 1, GCU_UTF_RULE_COUNT, &h, &f), GLECMA_ERR_INVALID);
  // Empty, from each source.
  ASSERT_EQ(glecma_string_from_utf8(w.agent, nullptr, 0, GCU_UTF_REFUSE, &h, &f), GLECMA_OK);
  EXPECT_EQ(read(w.agent, h), U16());
  ASSERT_EQ(glecma_string_from_latin1(w.agent, nullptr, 0, &h, &f), GLECMA_OK);
  ASSERT_EQ(glecma_string_from_utf16(w.agent, nullptr, 0, &h, &f), GLECMA_OK);
  EXPECT_EQ(glecma_string_from_utf16(w.agent, nullptr, 1, &h, &f), GLECMA_ERR_INVALID);
}

// Long non-ASCII UTF-8 passes through a buffer of the context's memory; its
// failure is the allocator's or the budget's and leaves nothing behind.
TEST(StringCreate, TheConversionBufferIsTheContextsMemory) {
  World w(steady());
  Scope scope(w.agent);
  std::string text;
  for (int i = 0; i < 400; i++) {
    text += "\xC3\xA9"; // U+00E9, 400 units, past the stack buffer
  }
  GLECMA_Handle warm;
  ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &warm, nullptr), GLECMA_OK);
  HeapState before = HeapState::of(w);
  w.allocator.fail_at(w.allocator.calls());
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_utf8(w.agent, text.data(), text.size(), GCU_UTF_REFUSE, &h, &f), GLECMA_ERR_OOM);
  EXPECT_EQ(h, GLECMA_NO_HANDLE);
  EXPECT_TRUE(HeapState::of(w) == before);
  w.allocator.reset();
  ASSERT_EQ(glecma_string_from_utf8(w.agent, text.data(), text.size(), GCU_UTF_REFUSE, &h, &f), GLECMA_OK);
  EXPECT_EQ(read(w.agent, h), U16(400, u'é'));
  EXPECT_EQ(kind_of(w.agent, h), GLECMA_STRING_LATIN1);
}

TEST(StringCreate, RefusalsChangeNothing) {
  {
    WorldConfig c = steady();
    c.reserve = 0;
    World w(c);
    Scope scope(w.agent);
    GLECMA_Handle warm, h = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &warm, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
    HeapState before = HeapState::of(w);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_string_from_utf16(w.agent, reinterpret_cast<const uint16_t *>(u"budget"), 6, &h, &f),
        GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "memory");
    EXPECT_EQ(h, GLECMA_NO_HANDLE);
    EXPECT_TRUE(HeapState::of(w) == before);
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
    EXPECT_EQ(glecma_string_from_utf16(w.agent, reinterpret_cast<const uint16_t *>(u"budget"), 6, &h, &f), GLECMA_OK);
  }
  {
    World w(steady());
    Scope scope(w.agent);
    GLECMA_Handle warm, h = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &warm, nullptr), GLECMA_OK);
    std::vector<uint8_t> big(1u << 20, 'x'); // a mapping of its own, which the provider refuses
    HeapState before = HeapState::of(w);
    w.pages.fail = true;
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_string_from_latin1(w.agent, big.data(), big.size(), &h, &f), GLECMA_ERR_OOM);
    EXPECT_EQ(f.limit, nullptr);
    // The whole state, the context's live blocks included: a refused
    // allocation leaves no table of the heap grown.
    EXPECT_TRUE(HeapState::of(w) == before);
    w.pages.fail = false;
  }
  {
    World w;
    GLECMA_Handle h;
    EXPECT_EQ(glecma_string_from_latin1(w.agent, reinterpret_cast<const uint8_t *>("x"), 1, &h, nullptr),
        GLECMA_ERR_INVALID)
        << "no scope is open";
    Scope scope(w.agent);
    GLECMA_Handle num;
    ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(1.0), &num, nullptr), GLECMA_OK);
    uint32_t n;
    EXPECT_EQ(glecma_string_length(w.agent, num, &n), GLECMA_ERR_INVALID) << "a Number is not a string";
    GLECMA_Handle s = make16(w.agent, u"abc"), out;
    EXPECT_EQ(glecma_string_concat(w.agent, s, num, &out, nullptr), GLECMA_ERR_INVALID);
    EXPECT_EQ(glecma_string_substring(w.agent, s, 2, 1, &out, nullptr), GLECMA_ERR_INVALID);
    EXPECT_EQ(glecma_string_substring(w.agent, s, 0, 4, &out, nullptr), GLECMA_ERR_INVALID);
    GLECMA_Handle slots;
    ASSERT_EQ(glecma_slots_new(w.agent, 1, &slots, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_string_length(w.agent, slots, &n), GLECMA_ERR_INVALID) << "an object is not a string";
  }
}

/* ---- The string_units option ------------------------------------------------------ */

TEST(StringUnits, TheOptionHasItsDefaultMaximumSetterAndGetter) {
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_STRING_UNITS), "string_units");
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_STRING_UNITS), (UINT64_C(1) << 30) - 1);
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_STRING_UNITS), static_cast<uint64_t>(GLECMA_STRING_UNITS_MAX));
  GRCORE_Options * o = nullptr;
  ASSERT_EQ(grcore_options_create(nullptr, &o), GRCORE_OK);
  EXPECT_EQ(glecma_options_get(o, GLECMA_OPTION_STRING_UNITS), (UINT64_C(1) << 30) - 1);
  EXPECT_EQ(glecma_options_set(o, GLECMA_OPTION_STRING_UNITS, 0), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_options_set(o, GLECMA_OPTION_STRING_UNITS, UINT64_C(1) << 31), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_options_get(o, GLECMA_OPTION_STRING_UNITS), (UINT64_C(1) << 30) - 1) << "a refusal changed it";
  ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_STRING_UNITS, 12), GLECMA_OK);
  EXPECT_EQ(glecma_options_get(o, GLECMA_OPTION_STRING_UNITS), 12u);
  grcore_options_destroy(o);
}

// The cap accepted, one past it refused by every operation that can make a
// string that long, with the option's name and nothing changed.
TEST(StringUnits, EveryOperationAcceptsTheCapAndRefusesOnePast) {
  const uint32_t cap = 100;
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_STRING_UNITS, 100), GLECMA_OK); };
  World w(c);
  Scope scope(w.agent);
  EXPECT_EQ(glecma_agent_option(w.agent, GLECMA_OPTION_STRING_UNITS), cap);
  std::vector<uint8_t> l1(cap + 1, 'y');
  U16 u16(cap + 1, u'中');
  std::string utf8;
  for (uint32_t i = 0; i <= cap; i++) {
    utf8 += "\xE4\xB8\xAD"; // U+4E2D: 101 units from 303 bytes
  }
  auto refused = [&w](GLECMA_Result r, const GLECMA_Failure & f, const HeapState & before, GLECMA_Handle h) {
    EXPECT_EQ(r, GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "string_units");
    EXPECT_EQ(h, GLECMA_NO_HANDLE);
    EXPECT_TRUE(HeapState::of(w) == before) << "a refusal changed the heap or the scope";
  };
  GLECMA_Handle h;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  for (int form = 0; form < 2; form++) {
    Form fm(form == 0);
    ASSERT_EQ(glecma_string_from_latin1(w.agent, l1.data(), cap, &h, &f), GLECMA_OK);
    ASSERT_EQ(glecma_string_from_utf16(w.agent, reinterpret_cast<const uint16_t *>(u16.data()), cap, &h, &f), GLECMA_OK);
    ASSERT_EQ(glecma_string_from_utf8(w.agent, utf8.data(), utf8.size() - 3, GCU_UTF_REFUSE, &h, &f), GLECMA_OK);
    ASSERT_EQ(glecma_string_from_utf8(w.agent, reinterpret_cast<const char *>(l1.data()), cap, GCU_UTF_REFUSE, &h, &f), GLECMA_OK);
    HeapState before = HeapState::of(w);
    h = GLECMA_NO_HANDLE;
    refused(glecma_string_from_latin1(w.agent, l1.data(), cap + 1, &h, &f), f, before, h);
    refused(glecma_string_from_utf16(w.agent, reinterpret_cast<const uint16_t *>(u16.data()), cap + 1, &h, &f), f, before, h);
    refused(glecma_string_from_utf8(w.agent, utf8.data(), utf8.size(), GCU_UTF_REFUSE, &h, &f), f, before, h);
    refused(glecma_string_from_utf8(w.agent, reinterpret_cast<const char *>(l1.data()), cap + 1, GCU_UTF_REFUSE, &h, &f), f, before, h);
    GLECMA_Handle half, rest, more, joined;
    ASSERT_EQ(glecma_string_from_latin1(w.agent, l1.data(), 50, &half, &f), GLECMA_OK);
    ASSERT_EQ(glecma_string_from_utf16(w.agent, reinterpret_cast<const uint16_t *>(u16.data()), 50, &rest, &f), GLECMA_OK);
    ASSERT_EQ(glecma_string_from_latin1(w.agent, l1.data(), 51, &more, &f), GLECMA_OK);
    ASSERT_EQ(glecma_string_concat(w.agent, half, rest, &joined, &f), GLECMA_OK);
    before = HeapState::of(w);
    h = GLECMA_NO_HANDLE;
    refused(glecma_string_concat(w.agent, rest, more, &h, &f), f, before, h);
    refused(glecma_string_concat(w.agent, joined, more, &h, &f), f, before, h);
  }
}

// At the default cap, a request one past it is refused before a unit of it
// is read: the input lies in a mapping that cannot be read at all.
TEST(StringUnits, TheDefaultCapIsRefusedBeforeTheInputIsRead) {
  World w(steady());
  Scope scope(w.agent);
  const size_t over = (size_t{1} << 30);
#if defined(_WIN32)
  void * reserved = VirtualAlloc(nullptr, over * 2, MEM_RESERVE, PAGE_NOACCESS);
  ASSERT_NE(reserved, nullptr);
#else
  void * reserved = mmap(nullptr, over * 2, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  ASSERT_NE(reserved, MAP_FAILED);
#endif
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  HeapState before = HeapState::of(w);
  EXPECT_EQ(glecma_string_from_latin1(w.agent, static_cast<const uint8_t *>(reserved), over, &h, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "string_units");
  EXPECT_EQ(glecma_string_from_utf16(w.agent, static_cast<const uint16_t *>(reserved), over, &h, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "string_units");
  EXPECT_EQ(h, GLECMA_NO_HANDLE);
  EXPECT_TRUE(HeapState::of(w) == before);
#if defined(_WIN32)
  VirtualFree(reserved, 0, MEM_RELEASE);
#else
  munmap(reserved, over * 2);
#endif
}

/* ---- The GC discipline ------------------------------------------------------------ */

// Concatenation and substring allocate, and the allocation is a GC point: under
// test-torture every one collects and moves every unpinned string, operands
// included, so an operation that read an operand through a pointer taken
// before its allocation copies from where the operand was. Every result is
// compared with the reference, and the operands are compared afterwards too.
TEST(StringTorture, OperandsAreFoundAgainAfterEveryAllocation) {
  World w;
  Scope scope(w.agent);
  std::mt19937 rng(21);
  const int n = 24;
  GLECMA_Handle table;
  ASSERT_EQ(glecma_slots_new(w.agent, n, &table, nullptr), GLECMA_OK);
  std::vector<U16> model(n);
  for (int i = 0; i < n; i++) {
    Scope inner(w.agent);
    model[i] = generate(rng, 30);
    GLECMA_Handle s = make16(w.agent, model[i]);
    ASSERT_EQ(glecma_slots_set(w.agent, table, static_cast<uint32_t>(i), get(w.agent, s)), GLECMA_OK);
  }
  auto load = [&w, &table](int i) {
    GLECMA_Value v;
    EXPECT_EQ(glecma_slots_get(w.agent, table, static_cast<uint32_t>(i), &v), GLECMA_OK);
    GLECMA_Handle h;
    EXPECT_EQ(glecma_handle_new(w.agent, v, &h, nullptr), GLECMA_OK);
    return h;
  };
  for (int round = 0; round < 600; round++) {
    Scope inner(w.agent);
    int i = static_cast<int>(rng() % n), j = static_cast<int>(rng() % n), k = static_cast<int>(rng() % n);
    GLECMA_Handle a = load(i), b = load(j), out;
    U16 want;
    if (rng() % 2 == 0 || model[i].size() + model[j].size() > 300) {
      U16 & s = model[i];
      uint32_t start = static_cast<uint32_t>(rng() % (s.size() + 1));
      uint32_t end = start + static_cast<uint32_t>(rng() % (s.size() - start + 1));
      ASSERT_EQ(glecma_string_substring(w.agent, a, start, end, &out, nullptr), GLECMA_OK);
      want = s.substr(start, end - start);
    } else {
      ASSERT_EQ(glecma_string_concat(w.agent, a, b, &out, nullptr), GLECMA_OK);
      want = model[i] + model[j];
    }
    ASSERT_EQ(read(w.agent, out), want) << "round " << round;
    ASSERT_EQ(read(w.agent, a), model[i]) << "round " << round;
    ASSERT_EQ(read(w.agent, b), model[j]) << "round " << round;
    ASSERT_EQ(glecma_slots_set(w.agent, table, static_cast<uint32_t>(k), get(w.agent, out)), GLECMA_OK);
    model[k] = want;
  }
  for (int i = 0; i < n; i++) {
    Scope inner(w.agent);
    ASSERT_EQ(read(w.agent, load(i)), model[i]) << "word " << i;
  }
  EXPECT_EQ(w.stats().verify_violations, 0u);
  EXPECT_EQ(w.stats().mark_violations, 0u);
}

// Under relocation a string moves: its word, read again through the handle,
// names another address, and its units are the same. The handle is the only
// thing that survives the GC point; no pointer into the text does.
TEST(StringTorture, AStringMovesAndKeepsItsUnits) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle s = make16(w.agent, u"moved, and the same");
  void * before = glecma_string_cell(w.agent, get(w.agent, s));
  ASSERT_NE(before, nullptr);
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  void * after = glecma_string_cell(w.agent, get(w.agent, s));
  ASSERT_NE(after, nullptr);
  if (env_on("GRHEAP_RELOCATE")) {
    EXPECT_NE(before, after) << "relocation is on and the string did not move";
  }
  EXPECT_EQ(read(w.agent, s), U16(u"moved, and the same"));
  uint32_t h1 = 0, h2 = 0;
  ASSERT_EQ(glecma_string_hash(w.agent, s, &h1), GLECMA_OK);
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  ASSERT_EQ(glecma_string_hash(w.agent, s, &h2), GLECMA_OK);
  EXPECT_EQ(h1, h2) << "the cached hash moved with the string";
}

// An empty operand gives the other operand, and the whole substring the
// string itself: no allocation, and the same cell.
TEST(StringShare, AnEmptyOperandAndAWholeSubstringAllocateNothing) {
  World w(steady());
  Scope scope(w.agent);
  GLECMA_Handle s = make16(w.agent, u"shared"), e = make16(w.agent, U16()), out;
  uint64_t allocations = w.stats().allocations;
  ASSERT_EQ(glecma_string_concat(w.agent, s, e, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(get(w.agent, out), get(w.agent, s));
  ASSERT_EQ(glecma_string_concat(w.agent, e, s, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(get(w.agent, out), get(w.agent, s));
  ASSERT_EQ(glecma_string_substring(w.agent, s, 0, 6, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(get(w.agent, out), get(w.agent, s));
  EXPECT_EQ(w.stats().allocations, allocations);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
