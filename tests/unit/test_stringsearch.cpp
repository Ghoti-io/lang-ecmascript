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

// StringIndexOf and StringLastIndexOf (clauses 6.1.4.1 and 6.1.4.2) on texts that make a place by place search compare
// far more units than there are places, so that the search changes to the two-way algorithm: periodic and aperiodic
// patterns, both directions, both widths of code unit, and searches long enough to report their work. What each answers
// is computed here by comparing at every place.

#include "../script_machine.h"

#include <random>

using namespace glecma_test;

namespace {

std::string literal(const std::u16string & s) {
  std::string out = "'";
  for (char16_t c : s) {
    char b[8];
    if (c >= 0x20 && c < 0x7F && c != '\'' && c != '\\') {
      out += static_cast<char>(c);
    } else {
      std::snprintf(b, sizeof b, "\\u%04x", static_cast<unsigned>(c));
      out += b;
    }
  }
  return out + "'";
}

long first_at(const std::u16string & t, const std::u16string & p, long from) {
  for (long i = from; i + (long)p.size() <= (long)t.size(); i++) {
    if (t.compare(i, p.size(), p) == 0) {
      return i;
    }
  }
  return -1;
}

long last_at(const std::u16string & t, const std::u16string & p, long from) {
  for (long i = std::min(from, (long)t.size() - (long)p.size()); i >= 0; i--) {
    if (t.compare(i, p.size(), p) == 0) {
      return i;
    }
  }
  return -1;
}

// Every method that searches, as one string of answers.
const char * const kSearch =
    "function search(t, p, a, b) {"
    " var parts = t.split(p);"
    " return [t.indexOf(p), t.indexOf(p, a), t.includes(p, a), t.lastIndexOf(p), t.lastIndexOf(p, b), parts.length,"
    "   parts.join('|') === t.replaceAll(p, '|'), t.replaceAll(p, '').length, t.replace(p, '#').indexOf('#')].join();"
    "} 0;";

std::string expected(const std::u16string & t, const std::u16string & p, long a, long b) {
  long count = 0;
  for (long i = first_at(t, p, 0); i >= 0; i = first_at(t, p, i + (long)p.size())) {
    count++;
  }
  const long first = first_at(t, p, 0);
  return std::to_string(first) + "," + std::to_string(first_at(t, p, a)) + "," + (first_at(t, p, a) >= 0 ? "true" : "false") + "," +
      std::to_string(last_at(t, p, (long)t.size())) + "," + std::to_string(last_at(t, p, b)) + "," + std::to_string(count + 1) +
      ",true," + std::to_string((long)t.size() - count * (long)p.size()) + "," + std::to_string(first);
}

// `s` over {a, b, c} written in the units of `alphabet`.
std::u16string spell(const std::string & s, const char16_t * alphabet) {
  std::u16string out;
  for (char c : s) {
    out += alphabet[c - 'a'];
  }
  return out;
}

// Latin-1 text; UTF-16 text; UTF-16 text whose units differ only above the low byte.
const char16_t * const kAlphabets[] = {u"abc", u"\x0101\x0102\x0103", u"\x0061\x0161\x0261"};

void check(Machine & m, const std::string & t, const std::string & p, std::mt19937 & rng) {
  const char16_t * alphabet = kAlphabets[rng() % 3];
  const std::u16string text = spell(t, alphabet), pattern = spell(p, alphabet);
  const long a = (long)(rng() % (text.size() / 4 + 1)), b = (long)(text.size() - rng() % (text.size() / 4 + 1));
  const std::string call = "search(" + literal(text) + "," + literal(pattern) + "," + std::to_string(a) + "," + std::to_string(b) + ");";
  EXPECT_EQ(Eval(m, call), expected(text, pattern, a, b)) << "pattern " << p << " in text " << t;
}

std::string repeat(const std::string & s, size_t n) {
  std::string out;
  while (out.size() < n) {
    out += s;
  }
  return out.substr(0, n);
}

}  // namespace

// The shapes a place by place search is slowest at: a long run of nearly the pattern, with the difference at its end, at
// its start, or in its middle, read from either end.
TEST(StringSearch, NearMissesAtEveryPlace) {
  Machine m;
  Eval(m, kSearch);
  std::mt19937 rng(20261228u);
  for (const std::string & unit : {std::string("a"), std::string("ab"), std::string("aab"), std::string("abaab"), std::string("abcab")}) {
    for (size_t length : {9u, 16u, 33u, 64u}) {
      const std::string base = repeat(unit, length);
      for (const std::string & pattern : {base + "c", "c" + base, base.substr(0, length / 2) + "c" + base.substr(length / 2), base,
               base + base.substr(0, 1) + "c" + base}) {
        std::string text = repeat(unit, 700);
        check(m, text, pattern, rng);
        // The pattern is there: at the start, in the middle, at the end, twice over itself.
        check(m, pattern + text + pattern + unit + pattern + text + pattern, pattern, rng);
        if (::testing::Test::HasFailure()) {
          return;
        }
      }
    }
  }
}

// Patterns made of a short word repeated, one unit of it changed or not, in texts made of pieces of them.
TEST(StringSearch, PeriodicAndAperiodicPatternsAgainstEveryPlace) {
  Machine m;
  Eval(m, kSearch);
  std::mt19937 rng(1991u);
  for (int round = 0; round < 300; round++) {
    std::string word;
    for (size_t i = 0, n = 1 + rng() % 6; i < n; i++) {
      word += static_cast<char>('a' + (rng() % 8 == 0 ? 2 : rng() % 2));
    }
    std::string pattern = repeat(word, 8 + rng() % 40);
    if (rng() % 3 != 0) {
      pattern[rng() % pattern.size()] = static_cast<char>('a' + rng() % 3);
    }
    std::string text;
    while (text.size() < 900) {
      switch (rng() % 5) {
        case 0: text += pattern; break;
        case 1: text += static_cast<char>('a' + rng() % 3); break;
        case 2: text += pattern.substr(rng() % pattern.size()); break;
        default: text += pattern.substr(0, pattern.size() - 1 - rng() % 3); break;
      }
    }
    check(m, text, pattern, rng);
    if (::testing::Test::HasFailure()) {
      return;
    }
  }
}

// A pattern whose units cannot be in a text of one byte a unit, and searches long enough to report their work several
// times over while the two-way algorithm runs.
TEST(StringSearch, LongSearchesAndWidthsThatDoNotMeet) {
  Machine m;
  EXPECT_EQ(Eval(m, "var t = 'a'.repeat(200000); [t.indexOf('a'.repeat(50) + '\\u0100'), t.lastIndexOf('\\u0100' + 'a'.repeat(50)),"
                    " t.indexOf('a'.repeat(50) + 'b'), t.lastIndexOf('b' + 'a'.repeat(50)), t.indexOf('a'.repeat(100) + 'b' + 'a'.repeat(100))].join();"),
      "-1,-1,-1,-1,-1");
  EXPECT_EQ(Eval(m, "var p = 'a'.repeat(3000) + 'b' + 'a'.repeat(3000); var u = t + p + t; [u.indexOf(p), u.lastIndexOf(p), u.split(p).length].join();"),
      "200000,200000,2");
  EXPECT_EQ(Eval(m, "var q = ('ab'.repeat(2000) + 'aa').repeat(2); var v = 'ab'.repeat(100000) + q; [v.indexOf(q), v.lastIndexOf(q), v.indexOf(q, 200001)].join();"),
      "200000,200000,-1");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
