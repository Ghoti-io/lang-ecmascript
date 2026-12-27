/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// The JSON reader (json/reader.h) below the kernel: against a second reader and a generator that knows what its texts mean, in parts of any
// length, with a collection between any two, and with every allocation refused in turn.

#include "../agent_fixture.h"
#include "../json_model.h"
#include "../object_helpers.h"

#include "json/reader.h"
#include "object/array.h"
#include "realm/realm.h"

#include <cmath>
#include <functional>
#include <random>
#include <string>
#include <vector>

using namespace glecma_test;

namespace {

using Text = std::u16string;

Text wide(const std::string & s) {
  return Text(s.begin(), s.end());
}

// A world with a realm, whose objects the reader makes.
struct Rig {
  World w;
  Scope scope;
  explicit Rig(const WorldConfig & c = WorldConfig()) : w(c), scope(w.agent) {
    GLECMA_Handle realm = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_set_current(w.agent, realm, nullptr), GLECMA_OK);
  }
  GLECMA_Handle string(const Text & t) {
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_string_from_utf16(w.agent, reinterpret_cast<const uint16_t *>(t.data()), t.size(), &h, nullptr), GLECMA_OK);
    return h;
  }
};

struct Read {
  GLECMA_JsonStep step = GLECMA_JSON_MORE;
  uint32_t at = 0;
  GLECMA_Handle value = GLECMA_NO_HANDLE;
  uint64_t parts = 0, most = 0, spent = 0;
};

bool go_on(void *, uint64_t) {
  return true;
}

// Reads a text in parts of `units`. `between` is run after each.
Read read(GLECMA_Agent * a, GLECMA_Handle text, uint32_t units, bool records = false, uint64_t nesting = 1u << 20,
    const std::function<void()> & between = nullptr) {
  Read out;
  GLECMA_Handle reader = GLECMA_NO_HANDLE;
  GLECMA_WorkPoll poll = {go_on, nullptr, false};
  out.value = hold(a, GLECMA_UNDEFINED);
  EXPECT_EQ(glecma_json_reader_new(a, records, nesting, &reader, nullptr), GLECMA_OK);
  while (out.step == GLECMA_JSON_MORE) {
    Scope part(a);
    uint64_t spent = 0;
    const GLECMA_Result r = glecma_json_read(a, reader, text, units, out.value, &out.step, &out.at, &spent, &poll, nullptr);
    EXPECT_EQ(r, GLECMA_OK);
    if (r != GLECMA_OK) {
      break;
    }
    out.parts++;
    out.spent += spent;
    out.most = std::max(out.most, spent);
    if (between) {
      between();
    }
  }
  return out;
}

const uint32_t all_at_once = UINT32_MAX;

// What the second reader says, in the first one's words.
void expect_verdict(const Text & t, const Read & got, size_t nesting = size_t{1} << 20) {
  size_t at = 0;
  const JsonVerdict v = json_model(reinterpret_cast<const uint16_t *>(t.data()), t.size(), nesting, &at);
  EXPECT_EQ(got.step, v == JSON_MODEL_GOOD ? GLECMA_JSON_DONE : v == JSON_MODEL_SYNTAX ? GLECMA_JSON_SYNTAX : GLECMA_JSON_NESTING);
  EXPECT_EQ(got.at, at);
}

// Texts that between them use every production.
const char * const good[] = {"null", " true ", "false", "0", "-0", "-0.0e-0", "12.5E+3", "1e400", "-1e-400", "\"\"", "\"a\\u0041\\n\\\"\\\\\\/\\b\\f\\r\\t\"",
    "[]", "{}", "[ ]", "{\t}", "[1,2 , 3]", "{\"a\":1,\"b\":[{},[],\"\"],\"a\":2}", "{\"1\":0,\"0\":1,\"\":{\"\":null}}", "[[[[1]]],{\"x\":{\"y\":-1.25e-7}}]"};

}  // namespace

// Every text above with each unit cut off behind, left out, doubled, or replaced by, or followed by, each of the units the grammar knows.
// One test a text, so that the arms of the collection tortures can share them; each place of each text is tried under them too.
class JsonReaderPositions : public ::testing::TestWithParam<const char *> {};

TEST_P(JsonReaderPositions, EveryPositionOfTheGrammar) {
  Rig r;
  GLECMA_Agent * a = r.w.agent;
  const std::string marks = "{}[]:,\"\\/-+.eE019 utrnfalsb\n\x01\x7f\xa0";
  uint64_t texts = 0, taken = 0;
  const auto check = [&](const Text & t) {
    Scope inner(a);
    const Read got = read(a, r.string(t), all_at_once);
    expect_verdict(t, got);
    texts++;
    taken += got.step == GLECMA_JSON_DONE;
    if (::testing::Test::HasFailure()) {
      ADD_FAILURE() << "the text is " << std::string(t.begin(), t.end());
      return false;
    }
    return true;
  };
  const Text t = wide(GetParam());
  ASSERT_TRUE(check(t));
  for (size_t i = 0; i < t.size(); i++) {
    ASSERT_TRUE(check(t.substr(0, i)) && check(t.substr(0, i) + t.substr(i + 1)) && check(t.substr(0, i + 1) + t.substr(i)));
    for (char m : marks) {
      const char16_t u = static_cast<unsigned char>(m);
      ASSERT_TRUE(check(t.substr(0, i) + u + t.substr(i + 1)) && check(t.substr(0, i) + u + t.substr(i)) && check(t + u));
    }
  }
  EXPECT_GT(taken, 0u);
  EXPECT_LT(taken, texts);
}

INSTANTIATE_TEST_SUITE_P(Good, JsonReaderPositions, ::testing::ValuesIn(good));

TEST(JsonReader, WhatIsNoJsonThoughAProgramTakesIt) {
  Rig r;
  const Text texts[] = {u"'a'", u"[1,]", u"{a:1}", u"01", u"1.", u".5", u"+1", u"0x1", u"1_0", u"NaN", u"Infinity", u"undefined", u"\uFEFF1", u"\u00A01", u"\v1",
      u"\"\\x41\"", u"\"\\u{41}\"", u"\"\\0\"", u"\"a\nb\"", u"/**/1", u"//\n1", u"[,]", u"[1 2]", u"{\"a\" 1}", u"{\"a\":}", u"{,}", u"\"", u"", u" ", u"1 1", u"tru", u"nul1"};
  for (const Text & t : texts) {
    const Read got = read(r.w.agent, r.string(t), all_at_once);
    EXPECT_EQ(got.step, GLECMA_JSON_SYNTAX) << std::string(t.begin(), t.end());
    expect_verdict(t, got);
  }
  // And what is JSON though an older program did not take it, or an encoder would not write it.
  for (const Text & t : {Text(u"\"\u2028\u2029\""), Text(u"\"\xD800\""), Text(u"\"\x7F\"")}) {
    const Read got = read(r.w.agent, r.string(t), all_at_once);
    EXPECT_EQ(got.step, GLECMA_JSON_DONE);
    EXPECT_TRUE(glecma_string_value_equal(get(r.w.agent, got.value), get(r.w.agent, r.string(t.substr(1, t.size() - 2)))));
  }
}

namespace {

// Makes a random value, and with it a text that means it: white space, escapes and the forms of a numeral are drawn at random.
struct Generator {
  GLECMA_Agent * a;
  std::mt19937_64 rng;
  GLECMA_Handle object_prototype, array_prototype;
  Text text;
  uint32_t draw(uint32_t n) { return static_cast<uint32_t>(rng() % n); }
  void space() {
    while (draw(4) == 0) {
      text += u" \n\r\t"[draw(4)];
    }
  }
  Text units() {
    static const uint32_t lengths[] = {0, 1, 3, 10, 40, 255, 256, 257, 700, 5000};
    const uint32_t n = lengths[draw(draw(4) == 0 ? 10 : 5)], kind = draw(3);
    Text s;
    for (uint32_t i = 0; i < n; i++) {
      s += static_cast<char16_t>(kind == 0 ? 'a' + draw(26) : kind == 1 ? draw(256) : draw(8) == 0 ? 0xD7F0 + draw(0x830) : draw(0x3000));
    }
    return s;
  }
  void quoted(const Text & s) {
    static const char * const hex[] = {"0123456789abcdef", "0123456789ABCDEF"};
    const bool plain = draw(2) == 0;
    text += u'"';
    for (char16_t c : s) {
      static const char16_t from[] = u"\"\\/\b\f\n\r\t";
      static const char to[] = "\"\\/bfnrt";
      size_t k = 0;
      while (k < 8 && from[k] != c) {
        k++;
      }
      if (k < 8 && (k != 2 || draw(2) == 0) && draw(3) != 0) {
        text += u'\\';
        text += static_cast<char16_t>(to[k]);
      } else if (c < 0x20 || c == '"' || c == '\\' || (!plain && draw(5) == 0)) {
        const char * digits = hex[draw(2)];
        text += u"\\u";
        for (int shift = 12; shift >= 0; shift -= 4) {
          text += static_cast<char16_t>(digits[(c >> shift) & 15]);
        }
      } else {
        text += c;
      }
    }
    text += u'"';
  }
  GLECMA_Handle string(const Text & s, bool key) {
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    const auto * units = reinterpret_cast<const uint16_t *>(s.data());
    EXPECT_EQ(key ? glecma_key_from_utf16(a, units, s.size(), &h, nullptr) : glecma_string_from_utf16(a, units, s.size(), &h, nullptr), GLECMA_OK);
    return h;
  }
  GLECMA_Handle number() {
    double d = 0;
    char b[64];
    switch (draw(4)) {
    case 0:
      d = static_cast<double>(draw(2000)) - 1000;
      std::snprintf(b, sizeof b, draw(2) ? "%.0f" : "%.3e", d);
      break;
    case 1:
      d = -0.0;
      std::snprintf(b, sizeof b, "-0%s", draw(2) ? "" : ".00E+99");
      break;
    default: {
      uint64_t bits = rng();
      std::memcpy(&d, &bits, sizeof d);
      if (!std::isfinite(d)) {
        d = 0.5;
      }
      std::snprintf(b, sizeof b, draw(2) ? "%.17g" : "%.20E", d);
    }
    }
    for (const char * c = b; *c != 0; c++) {
      text += static_cast<char16_t>(*c);
    }
    return hold(a, glecma_number(d));
  }
  GLECMA_Handle value(uint32_t depth) {
    space();
    GLECMA_Handle made = GLECMA_NO_HANDLE;
    const uint32_t kind = draw(depth == 0 ? 5 : 9);
    if (kind == 0) {
      static const char16_t * const words[] = {u"null", u"true", u"false"};
      static const GLECMA_Value values[] = {GLECMA_NULL, GLECMA_TRUE, GLECMA_FALSE};
      const uint32_t w = draw(3);
      text += words[w];
      made = hold(a, values[w]);
    } else if (kind <= 2) {
      made = number();
    } else if (kind <= 4) {
      const Text s = units();
      quoted(s);
      made = string(s, false);
    } else if (kind <= 6) {
      EXPECT_EQ(glecma_array_create(a, 0, array_prototype, &made, nullptr), GLECMA_OK);
      const uint32_t n = draw(6);
      text += u'[';
      space();
      for (uint32_t i = 0; i < n; i++) {
        Scope inner(a);
        GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
        if (i != 0) {
          text += u',';
        }
        EXPECT_EQ(glecma_array_append(a, made, value(depth - 1), false, &o, nullptr), GLECMA_OK);
      }
      text += u']';
    } else {
      made = new_object(a, object_prototype);
      const uint32_t n = draw(6);
      text += u'{';
      space();
      std::vector<Text> names;
      for (uint32_t i = 0; i < n; i++) {
        Scope inner(a);
        if (i != 0) {
          text += u',';
          space();
        }
        // A name given before keeps its place and takes the new value; an index goes before the names.
        names.push_back(!names.empty() && draw(5) == 0 ? names[draw(static_cast<uint32_t>(names.size()))]
            : draw(4) == 0                             ? wide(std::to_string(draw(50)))
            : draw(8) == 0                             ? Text(u"__proto__")
                                                       : units());
        quoted(names.back());
        space();
        text += u':';
        const GLECMA_Handle key = string(names.back(), true), v = value(depth - 1);
        EXPECT_TRUE(define(a, made, key, data_desc(v)));
      }
      text += u'}';
    }
    space();
    return made;
  }
};

}  // namespace

// Random values and texts for them: each is read whole and in parts of one unit and of a few, and is the value the text was made from.
TEST(JsonReader, EveryTextIsReadTheSameInStepsOfAnyLength) {
  const uint64_t seeds = tortured() ? 30 : 600;
  for (uint64_t seed = 0; seed < seeds; seed++) {
    SCOPED_TRACE("seed " + std::to_string(seed));
    Rig r;
    GLECMA_Agent * a = r.w.agent;
    GLECMA_Handle realm = GLECMA_NO_HANDLE;
    Generator g{a, std::mt19937_64(seed), GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, {}};
    ASSERT_EQ(glecma_realm_current(a, &realm, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_realm_intrinsic(a, realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &g.object_prototype, nullptr, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_realm_intrinsic(a, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &g.array_prototype, nullptr, nullptr), GLECMA_OK);
    const GLECMA_Handle want = g.value(4), text = r.string(g.text);
    for (uint32_t units : {all_at_once, 1u, 2u + static_cast<uint32_t>(seed % 90)}) {
      const Read got = read(a, text, units);
      ASSERT_EQ(got.step, GLECMA_JSON_DONE) << "parts of " << units << ", at " << got.at;
      ASSERT_TRUE(json_same(a, want, got.value)) << "parts of " << units;
      expect_verdict(g.text, got);
    }
    // The records are the same whatever the parts, and hold the value.
    const Read whole = read(a, text, all_at_once, true), parts = read(a, text, 1, true);
    ASSERT_TRUE(json_same(a, whole.value, parts.value));
    GLECMA_PropertyDescriptor d{};
    bool found = false;
    ASSERT_EQ(glecma_object_get_own_property(a, whole.value, index_key(a, 0), &found, &d, nullptr), GLECMA_OK);
    ASSERT_TRUE(found);
    ASSERT_TRUE(json_same(a, want, d.value));
  }
}

// A collection after every part, and every allocation refused in turn: the part is asked for again, and nothing is missing or there twice.
TEST(JsonReader, ACollectionOrARefusalChangesNothing) {
  std::string source = "{\"a\":[1,\"" + std::string(300, 'x') + "\\n\",{\"" + std::string(300, 'n') + "\":[]}],\"1\":\"" + std::string(400, 'y') + "\",\"a\":" +
      std::string(300, '[') + "2.5" + std::string(300, ']') + ",\"\\u0100\":\"\\u0100\"}";
  for (const bool records : {false, true}) {
    Rig r(steady());
    GLECMA_Agent * a = r.w.agent;
    const GLECMA_Handle text = r.string(wide(source));
    const Read want = read(a, text, all_at_once, records);
    ASSERT_EQ(want.step, GLECMA_JSON_DONE);
    const Read collected = read(a, text, 40, records, 1u << 20, [&] { collect(r.w); });
    EXPECT_GT(collected.parts, 40u);
    EXPECT_TRUE(json_same(a, want.value, collected.value));
    uint64_t refusals = 0;
    for (uint64_t nth = 1;; nth++) {
      SCOPED_TRACE("allocation " + std::to_string(nth));
      Scope inner(a);
      GLECMA_Handle reader = GLECMA_NO_HANDLE;
      GLECMA_WorkPoll poll = {go_on, nullptr, false};
      const GLECMA_Handle out = hold(a, GLECMA_UNDEFINED);
      ASSERT_EQ(glecma_json_reader_new(a, records, 1u << 20, &reader, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_agent_set_alloc_fault(a, GLECMA_FAULT_OOM, nth), GLECMA_OK);
      GLECMA_JsonStep step = GLECMA_JSON_MORE;
      uint32_t at = 0;
      bool refused = false;
      while (step == GLECMA_JSON_MORE) {
        Scope part(a);
        uint64_t spent = 0;
        const GLECMA_Result got = glecma_json_read(a, reader, text, 1000, out, &step, &at, &spent, &poll, nullptr);
        ASSERT_TRUE(got == GLECMA_OK || got == GLECMA_ERR_OOM);
        ASSERT_FALSE(got == GLECMA_ERR_OOM && refused) << "one refusal was asked for";
        refused = refused || got == GLECMA_ERR_OOM;
      }
      ASSERT_EQ(glecma_agent_set_alloc_fault(a, GLECMA_FAULT_NONE, 0), GLECMA_OK);
      ASSERT_EQ(step, GLECMA_JSON_DONE);
      ASSERT_TRUE(json_same(a, want.value, out));
      if (!refused) {
        break;
      }
      refusals++;
      nth += nth > 60 && nth < refusals + 1000 ? 6 : 0; // the many containers inside one another are alike
    }
    EXPECT_GT(refusals, 100u);
  }
}

// No part does more than it was asked for and a chunk, whatever token it is in; and the whole costs a constant a unit.
TEST(JsonReader, APartIsBounded) {
  Rig r(steady());
  GLECMA_Agent * a = r.w.agent;
  const size_t n = tortured() ? 20000 : 1000000;
  const std::string x(n, 'x'), digits(n, '7'), spaces(n, ' ');
  std::string escapes, items = "[1", names = "{\"\":0";
  for (size_t i = 0; i < n / 6; i++) {
    escapes += "\\u0041";
  }
  for (size_t i = 0; i < n / 4; i++) {
    items += ",{}";
  }
  for (size_t i = 0; i < n / 10; i++) {
    names += ",\"n" + std::to_string(i) + "\":1";
  }
  const std::string sources[] = {'"' + x + '"', '"' + x + "\\n\"", '"' + escapes + '"', digits, "-0." + digits + "e-5", "1e" + digits, spaces + "1" + spaces, items + "]", names + "}",
      "{\"" + x + "\\n\":1}"};
  for (const std::string & source : sources) {
    SCOPED_TRACE(source.substr(0, 20) + "..." + source.substr(source.size() - 5));
    Scope inner(a);
    const Read got = read(a, r.string(wide(source)), 4096);
    EXPECT_EQ(got.step, GLECMA_JSON_DONE);
    EXPECT_LE(got.most, 8192u);
    EXPECT_GE(got.parts, source.size() / 8192);
    EXPECT_LE(got.spent, 4 * source.size());
    if (source[0] == '"') {
      EXPECT_EQ(glecma_string_value_length(get(a, got.value)), source[1] == '\\' ? n / 6 : source.size() - 2 - (source[source.size() - 3] == '\\'));
    }
  }
}

// A numeral of any length is read to the last digit that matters.
TEST(JsonReader, ANumeralIsReadExactly) {
  Rig r;
  const std::string zeros(3000, '0');
  // 2^53 + 1 is halfway between two Numbers, and goes to the even one unless a digit however far behind says otherwise.
  const std::pair<std::string, double> rows[] = {{"9007199254740993", 9007199254740992.0}, {"9007199254740993." + zeros, 9007199254740992.0},
      {"9007199254740993." + zeros + "1", 9007199254740994.0}, {"9007199254740993" + zeros + "e-3000", 9007199254740992.0},
      {"9007199254740993" + zeros + "1e-3001", 9007199254740994.0}, {"0." + zeros + "1e3001", 1.0}, {"1" + zeros + "e-3000", 1.0},
      {"1e99999999999999999999", HUGE_VAL}, {"-1e-99999999999999999999", -0.0}, {"0e99999999999999999999", 0.0}, {"4.9e-324", 4.9e-324},
      {"1.7976931348623159e308", HUGE_VAL}};
  for (const auto & [source, want] : rows) {
    for (uint32_t units : {all_at_once, 1u}) {
      const Read got = read(r.w.agent, r.string(wide(source)), units);
      ASSERT_EQ(got.step, GLECMA_JSON_DONE);
      const double d = glecma_number_value(get(r.w.agent, got.value));
      EXPECT_EQ(std::memcmp(&d, &want, sizeof d), 0) << source.substr(0, 30) << " gave " << d;
    }
  }
}

// The cap is on the containers that are open at a time, and one more is refused where it opens. The stack is in stretches of 256.
TEST(JsonReader, TheCapOnNesting) {
  Rig r;
  GLECMA_Agent * a = r.w.agent;
  for (size_t depth : {1u, 2u, 255u, 256u, 257u, 258u, 512u, 513u, 514u, 1500u}) {
    Scope inner(a);
    std::string open, close;
    for (size_t i = 0; i < depth; i++) {
      open += i % 3 == 0 ? "[0," : "{\"a\":";
      close.insert(0, i % 3 == 0 ? ",[1]]" : ",\"b\":{\"c\":2}}");
    }
    const Text t = wide(open + "3" + close);
    const Read good_read = read(a, r.string(t), 100, false, depth + 1);
    EXPECT_EQ(good_read.step, GLECMA_JSON_DONE) << depth;
    const Read again = read(a, r.string(t), 1, false, depth + 1);
    EXPECT_TRUE(json_same(a, good_read.value, again.value)) << depth;
    const Read refused = read(a, r.string(t), all_at_once, false, depth);
    EXPECT_EQ(refused.step, GLECMA_JSON_NESTING) << depth; // by the short ones behind the innermost
    expect_verdict(t, refused, depth);
    const Read none = read(a, r.string(t), all_at_once, false, depth - 1);
    EXPECT_EQ(none.step, GLECMA_JSON_NESTING) << depth;
    expect_verdict(t, none, depth - 1);
  }
  // Many beside one another are no nesting.
  std::string row = "[[]";
  for (int i = 0; i < 1000; i++) {
    row += ",[]";
  }
  EXPECT_EQ(read(a, r.string(wide(row + "]")), all_at_once, false, 2).step, GLECMA_JSON_DONE);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
