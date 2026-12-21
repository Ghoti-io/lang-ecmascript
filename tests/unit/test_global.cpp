// SPDX-License-Identifier: LGPL-3.0-only
//
// Copyright (C) 2026 Corey Pennycuff
//
// This file is part of Ghoti.io Lang-ecmascript.
//
// Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
// modify it under the terms of the GNU Lesser General Public License version 3
// as published by the Free Software Foundation.
//
// Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
// General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// The functions of the global object (clauses 19.2 and B.2.1): isFinite, isNaN, the URI functions, escape and
// unescape. The answers are Node 22's (the reference of the differential).

#include "../script_machine.h"

#include <gtest/gtest.h>

using namespace glecma_test;

namespace {

// The name of the error `source` throws, or "no error".
std::string Thrown(Machine & m, const std::string & source) {
  return Eval(m, "var r = 'no error'; try { " + source + "; } catch (e) { r = e.name; } r;");
}

}  // namespace

TEST(Global, IsFiniteAndIsNaNConvertToANumberFirst) {
  Machine m;
  EXPECT_EQ(Eval(m, "[isFinite(1), isFinite(Infinity), isFinite(-Infinity), isFinite(NaN), isFinite('12'), "
                    "isFinite(''), isFinite(null), isFinite(undefined), isFinite()].join();"),
      "true,false,false,false,true,true,true,false,false");
  EXPECT_EQ(Eval(m, "[isNaN(NaN), isNaN(1), isNaN('x'), isNaN('1'), isNaN(undefined), isNaN(null), isNaN()].join();"),
      "true,false,true,false,true,false,true");
  EXPECT_EQ(Eval(m, "var n = 0; isFinite({valueOf: function () { n++; return 1; }}); n;"), "1");
  EXPECT_EQ(Thrown(m, "isNaN(Symbol())"), "TypeError");
  EXPECT_EQ(Thrown(m, "isFinite(1n)"), "TypeError");
}

TEST(Global, TheUriFunctionsEncodeAndDecodeUtf8) {
  Machine m;
  const std::string all = "\"A z0;/?:@&=+$,#-_.!~*'()%<>\\u00e9\\u20ac\\ud83d\\ude00\"";
  EXPECT_EQ(Eval(m, "encodeURI(" + all + ");"),
      "A%20z0;/?:@&=+$,#-_.!~*'()%25%3C%3E%C3%A9%E2%82%AC%F0%9F%98%80");
  EXPECT_EQ(Eval(m, "encodeURIComponent(" + all + ");"),
      "A%20z0%3B%2F%3F%3A%40%26%3D%2B%24%2C%23-_.!~*'()%25%3C%3E%C3%A9%E2%82%AC%F0%9F%98%80");
  EXPECT_EQ(Eval(m, "decodeURIComponent(encodeURIComponent(" + all + ")) === " + all + ";"), "true");
  EXPECT_EQ(Eval(m, "decodeURI('%3B%2f%23%41%c3%a9');") == "%3B%2f%23A\xe9", true);
  EXPECT_EQ(Eval(m, "decodeURIComponent('%3B%2f%23%41');"), ";/#A");
  EXPECT_EQ(Eval(m, "decodeURIComponent('%F4%8F%BF%BF').length;"), "2");
  EXPECT_EQ(Eval(m, "encodeURI() + decodeURI() + encodeURIComponent(null);"), "undefinedundefinednull");
}

TEST(Global, MalformedUriTextIsAURIError) {
  Machine m;
  for (const char * text : {"encodeURI('\\ud800')", "encodeURI('\\udc00')", "encodeURIComponent('a\\ud800b')",
           "decodeURI('%')", "decodeURI('%1')", "decodeURI('%zz')", "decodeURI('%80')", "decodeURI('%c0%80')",
           "decodeURI('%e0%80%80')", "decodeURI('%ed%a0%80')", "decodeURI('%f4%90%80%80')", "decodeURI('%f5%80%80%80')",
           "decodeURI('%c3')", "decodeURI('%c3%41')", "decodeURI('%c3xx9')", "decodeURIComponent('%E2%82')"}) {
    EXPECT_EQ(Thrown(m, text), "URIError") << text;
  }
}

TEST(Global, EscapeAndUnescapeAreTheAnnexBPair) {
  Machine m;
  EXPECT_EQ(Eval(m, "escape('aZ9@*_+-./ ;,:%\\u00e9\\u20ac\\ud800');"),
      "aZ9@*_+-./%20%3B%2C%3A%25%E9%u20AC%uD800");
  EXPECT_EQ(Eval(m, "unescape('%u20aC') === '\\u20ac';"), "true");
  EXPECT_EQ(Eval(m, "unescape('%41%u0042%C') + unescape('%u004') + unescape('%') + unescape('%zz%2');"),
      "AB%C%u004%%zz%2");
  EXPECT_EQ(Eval(m, "unescape(escape('a b\\u1234')) === 'a b\\u1234';"), "true");
  EXPECT_EQ(Eval(m, "escape() + unescape();"), "undefinedundefined");
}

// A function that sloppy eval code declares is bound by name in the variable environment, so a use of its own name
// inside it is resolved there when the function is compiled at its first call.
TEST(Global, AFunctionOfEvalCodeNamesItself) {
  Machine m;
  EXPECT_EQ(Eval(m, "(0, eval)(\"function d(n) { return n === 0 ? 'ok' : d(n - 1); } d(5)\")"), "ok");
  EXPECT_EQ(Eval(m, "(0, eval)(\"function a() { var x = a; return typeof x; } a()\")"), "function");
  EXPECT_EQ(Eval(m, "(0, eval)(\"function b() { b = 7; return b; } '' + b() + b\")"), "77");
  EXPECT_EQ(Eval(m, "(0, eval)(\"function c() { delete this.c; return typeof c; } c()\")"), "undefined");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
