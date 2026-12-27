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

// Number, the number parsers and BigInt as a script sees them (clauses 19.2.4, 19.2.5, 21.1 and 21.2): the digits of
// every conversion at its ties and its ends, the ranges of the counts, the order in which arguments are converted, and
// the form toLocaleString gives. The generated corpus against another engine is tools/check-node-numbers.py's.

#include "../script_machine.h"

#include <clocale>
#include <cstdlib>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

template <size_t N>
void check(const Case (&cases)[N]) {
  for (bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("String(") + c.source + ");"), c.value) << c.source << (general ? " (general)" : "");
    }
  }
}

// What a call threw, as the name of the error.
std::string thrown(Machine & m, const std::string & call) {
  return Eval(m, "var __e = 'nothing'; try { " + call + "; } catch (e) { __e = e.name; } __e;");
}

const Case fixed_cases[] = {
    // A tie goes to the larger integer of the scaled magnitude; the exact value of the double decides what is a tie.
    {"(0.5).toFixed(0)", "1"}, {"(1.5).toFixed(0)", "2"}, {"(2.5).toFixed(0)", "3"}, {"(-2.5).toFixed(0)", "-3"},
    {"(1.005).toFixed(2)", "1.00"}, {"(1.45).toFixed(1)", "1.4"}, {"(8.345).toFixed(2)", "8.35"}, {"(0.125).toFixed(2)", "0.13"},
    {"(1000000000000000128).toFixed(0)", "1000000000000000128"}, {"(1000000000000000128).toFixed(1)", "1000000000000000128.0"},
    {"(999.9999).toFixed(3)", "1000.000"}, {"(0).toFixed(2)", "0.00"}, {"(-0).toFixed(2)", "0.00"}, {"(-1e-10).toFixed(2)", "-0.00"},
    {"(1e-10).toFixed(2)", "0.00"}, {"(1e21).toFixed(2)", "1e+21"}, {"(-1e21).toFixed(2)", "-1e+21"},
    {"(999999999999999868928).toFixed(2)", "999999999999999868928.00"}, {"(NaN).toFixed(2)", "NaN"}, {"(-Infinity).toFixed(100)", "-Infinity"},
    {"(5e-324).toFixed(100).length", "102"},
    {"(0.1).toFixed(100)", "0.1000000000000000055511151231257827021181583404541015625000000000000000000000000000000000000000000000"},
    {"(3).toFixed()", "3"}, {"(3.7).toFixed(undefined)", "4"}, {"(3.14159).toFixed(2.9)", "3.14"}, {"(3.14159).toFixed('3')", "3.142"},
    {"(3.7).toFixed(-0.9)", "4"}, {"(3.7).toFixed(NaN)", "4"}, {"new Number(2.345).toFixed(1)", "2.3"},
};

const Case exponential_cases[] = {
    {"(25).toExponential(0)", "3e+1"}, {"(12345).toExponential(3)", "1.235e+4"}, {"(0).toExponential()", "0e+0"},
    {"(0).toExponential(2)", "0.00e+0"}, {"(-0).toExponential(2)", "0.00e+0"}, {"(123456).toExponential()", "1.23456e+5"},
    {"(123456).toExponential(undefined)", "1.23456e+5"}, {"(-1.5e-9).toExponential(2)", "-1.50e-9"}, {"(NaN).toExponential(1000)", "NaN"},
    {"(-Infinity).toExponential(-5)", "-Infinity"}, {"(5e-324).toExponential()", "5e-324"}, {"(5e-324).toExponential(0)", "5e-324"},
    {"(5e-324).toExponential(5)", "4.94066e-324"}, {"(1.7976931348623157e308).toExponential(20)", "1.79769313486231570815e+308"},
    {"(9.99).toExponential(1)", "1.0e+1"}, {"(100).toExponential()", "1e+2"}, {"(1).toExponential(100).length", "105"},
    {"(0.1).toExponential(60)", "1.000000000000000055511151231257827021181583404541015625000000e-1"},
};

const Case precision_cases[] = {
    {"(25).toPrecision(1)", "3e+1"}, {"(35).toPrecision(1)", "4e+1"}, {"(0.000001).toPrecision(2)", "0.0000010"},
    {"(0.0000001).toPrecision(1)", "1e-7"}, {"(1e21).toPrecision(22)", "1000000000000000000000"}, {"(1e21).toPrecision(21)", "1.00000000000000000000e+21"},
    {"(0).toPrecision(4)", "0.000"}, {"(0).toPrecision(1)", "0"}, {"(-0).toPrecision(2)", "0.0"}, {"(123.456).toPrecision(4)", "123.5"},
    {"(99.99).toPrecision(3)", "100"}, {"(999.9).toPrecision(3)", "1.00e+3"}, {"(1234.5).toPrecision()", "1234.5"}, {"(1234.5).toPrecision(undefined)", "1234.5"},
    {"(Infinity).toPrecision(1000)", "Infinity"}, {"(NaN).toPrecision(0)", "NaN"}, {"(-1.25).toPrecision(2)", "-1.3"},
    {"(0.1).toPrecision(100).length", "102"}, {"(5e-324).toPrecision(3)", "4.94e-324"}, {"(1e100).toPrecision(100).length", "106"},
};

const Case radix_cases[] = {
    {"(255).toString(16)", "ff"}, {"(-255).toString(2)", "-11111111"}, {"(0.5).toString(2)", "0.1"}, {"(-0).toString(2)", "0"},
    {"(0.1).toString(2)", "0.0001100110011001100110011001100110011001100110011001101"}, {"(5e-324).toString(2).length", "1076"},
    {"(1.7976931348623157e308).toString(2).length", "1024"}, {"(NaN).toString(16)", "NaN"}, {"(-Infinity).toString(36)", "-Infinity"},
    {"(35).toString(36)", "z"}, {"(1e21).toString(16)", "3635c9adc5dea00000"}, {"(1e21).toString(10)", "1e+21"}, {"(1e21).toString(10.9)", "1e+21"},
    {"(9007199254740991).toString(36)", "2gosa7pa2gv"}, {"(0.75).toString(4)", "0.3"}, {"(1 / 3).toString(3)", "0.1"}, {"(255.5).toString(16)", "ff.8"},
    {"(123.456).toString()", "123.456"}, {"(123.456).toString(undefined)", "123.456"}, {"new Number(10).toString(2)", "1010"},
};

const Case parse_cases[] = {
    {"parseFloat('  3.25abc')", "3.25"}, {"parseFloat('.5.5')", "0.5"}, {"parseFloat('5.')", "5"}, {"parseFloat('5.e3')", "5000"}, {"parseFloat('5e')", "5"},
    {"parseFloat('5e+')", "5"}, {"parseFloat('5e-2x')", "0.05"}, {"parseFloat('.')", "NaN"}, {"parseFloat('.e5')", "NaN"}, {"parseFloat('')", "NaN"}, {"parseFloat('+')", "NaN"},
    {"parseFloat('-')", "NaN"}, {"parseFloat('+-1')", "NaN"}, {"1 / parseFloat('-0')", "-Infinity"}, {"1 / parseFloat('-.0e-7')", "-Infinity"},
    {"parseFloat('Infinityx')", "Infinity"}, {"parseFloat('-Infinity')", "-Infinity"}, {"parseFloat('infinity')", "NaN"}, {"parseFloat('Infinit')", "NaN"},
    {"parseFloat('0x10')", "0"}, {"parseFloat('1_000')", "1"}, {"parseFloat('1e1000')", "Infinity"}, {"parseFloat('1e-1000')", "0"}, {"parseFloat('\\uFEFF\\u2003\\n7')", "7"},
    {"parseFloat('\\u180E7')", "NaN"}, {"parseFloat('12\\u0660')", "12"}, {"parseFloat('4.9406564584124654e-324')", "5e-324"}, {"parseFloat(' 9007199254740993')", "9007199254740992"},
    {"parseFloat('9007199254740993.00000000000000000000000000000000000000000000000000000000000000001')", "9007199254740994"},
    {"parseFloat(null)", "NaN"}, {"parseFloat(10n)", "10"}, {"parseFloat()", "NaN"},
    {"parseInt('  42px')", "42"}, {"parseInt('0x1F')", "31"}, {"parseInt('0X1f', 16)", "31"}, {"parseInt('0x1F', 10)", "0"}, {"parseInt('0x')", "NaN"}, {"parseInt('-0x10')", "-16"},
    {"parseInt('11', 2)", "3"}, {"parseInt('12', 2)", "1"}, {"parseInt('2', 2)", "NaN"}, {"parseInt('Zz', 36)", "1295"}, {"parseInt('10', 1)", "NaN"}, {"parseInt('10', 37)", "NaN"},
    {"parseInt('10', 4294967298)", "2"}, {"parseInt('10', 0)", "10"}, {"parseInt('10', -4294967280)", "16"}, {"1 / parseInt('-0')", "-Infinity"}, {"parseInt('1e3')", "1"}, {"parseInt(1e21)", "1"},
    {"parseInt(null, 36)", "1112745"}, {"parseInt('')", "NaN"}, {"parseInt('+')", "NaN"}, {"parseInt('9007199254740993')", "9007199254740992"}, {"parseInt('010')", "10"}, {"parseInt('0b1')", "0"},
    {"parseInt('100000000000000000000000000000000000000000000000000001', 2)", "9007199254740992"},
    {"parseInt('1000000000000000000000000000000000000000000000000000011', 2)", "18014398509481988"}, {"parseInt('\\u2028 7')", "7"},
    {"Number.parseFloat === parseFloat && Number.parseInt === parseInt", "true"},
};

const Case number_cases[] = {
    {"Number()", "0"}, {"Number(undefined)", "NaN"}, {"Number(10n ** 30n)", "1e+30"}, {"Number(-(2n ** 53n + 1n))", "-9007199254740992"}, {"Number(2n ** 53n + 3n)", "9007199254740996"},
    {"Number(2n ** 1024n)", "Infinity"}, {"Number(2n ** 1024n - 2n ** 970n)", "Infinity"}, {"Number(2n ** 1024n - 2n ** 970n - 1n)", "1.7976931348623157e+308"}, {"1 / Number(0n)", "Infinity"},
    {"new Number(5n).valueOf()", "5"}, {"Number(Object(7n))", "7"}, {"Number('0b11')", "3"}, {"Number('0x')", "NaN"}, {"Number('-0x1')", "NaN"}, {"Number(' 12 ')", "12"}, {"Number('1_0')", "NaN"},
    {"Number.isFinite('1')", "false"}, {"Number.isFinite(1)", "true"}, {"Number.isFinite(-Infinity)", "false"}, {"Number.isInteger(5.0)", "true"}, {"Number.isInteger(5.5)", "false"}, {"Number.isInteger(1e300)", "true"},
    {"Number.isInteger(new Number(5))", "false"}, {"Number.isInteger(NaN)", "false"}, {"Number.isSafeInteger(9007199254740991)", "true"}, {"Number.isSafeInteger(9007199254740992)", "false"},
    {"Number.isSafeInteger(-9007199254740991)", "true"}, {"Number.isSafeInteger(1.5)", "false"}, {"Number.isNaN(NaN)", "true"}, {"Number.isNaN('x')", "false"}, {"Number.isNaN()", "false"},
    {"Number.EPSILON === 2 ** -52 && Number.MIN_VALUE === 2 ** -1074 && Number.MAX_VALUE === (2 - 2 ** -52) * 2 ** 1023", "true"},
    {"Number.MAX_SAFE_INTEGER === 2 ** 53 - 1 && Number.MIN_SAFE_INTEGER === -(2 ** 53 - 1)", "true"},
    {"Number.prototype.valueOf.call(new Number(-0)) === 0", "true"},
};

const Case bigint_cases[] = {
    {"BigInt.asIntN(8, 255n)", "-1"}, {"BigInt.asIntN(8, 128n)", "-128"}, {"BigInt.asIntN(8, 127n)", "127"}, {"BigInt.asIntN(8, -129n)", "127"}, {"BigInt.asIntN(0, 7n)", "0"}, {"BigInt.asIntN(1, 1n)", "-1"},
    {"BigInt.asIntN(64, 2n ** 63n)", "-9223372036854775808"}, {"BigInt.asIntN(64, 2n ** 63n - 1n)", "9223372036854775807"}, {"BigInt.asIntN(65, -(2n ** 64n))", "-18446744073709551616"},
    {"BigInt.asIntN(32, 0x1FFFFFFFFn)", "-1"}, {"BigInt.asIntN(33, 0x1FFFFFFFFn)", "-1"}, {"BigInt.asIntN(34, 0x1FFFFFFFFn)", "8589934591"}, {"BigInt.asIntN(9007199254740991, -5n)", "-5"},
    {"BigInt.asUintN(8, 256n)", "0"}, {"BigInt.asUintN(8, -1n)", "255"}, {"BigInt.asUintN(0, -1n)", "0"}, {"BigInt.asUintN(64, -1n)", "18446744073709551615"}, {"BigInt.asUintN(65, -1n)", "36893488147419103231"},
    {"BigInt.asUintN(32, -(2n ** 32n))", "0"}, {"BigInt.asUintN(33, -(2n ** 32n))", "4294967296"}, {"BigInt.asUintN(9007199254740991, 5n)", "5"}, {"BigInt.asUintN('3', '9')", "1"}, {"BigInt.asUintN(2.9, true)", "1"},
    {"BigInt.asUintN(NaN, 1n)", "0"}, {"BigInt.asIntN(-0.5, 1n)", "0"}, {"BigInt.prototype.valueOf.call(Object(3n))", "3"}, {"(255n).toString(16)", "ff"}, {"(-255n).toString(36)", "-73"},
};

}  // namespace

TEST(Number, ToFixedRoundsTheExactValueAndATieAwayFromZero) {
  check(fixed_cases);
}

TEST(Number, ToExponentialRoundsTheExactValueOrGivesTheShortestDigits) {
  check(exponential_cases);
}

TEST(Number, ToPrecisionChoosesItsFormByTheRoundedExponent) {
  check(precision_cases);
}

TEST(Number, ToStringInEveryRadixReadsBack) {
  check(radix_cases);
  Machine m;
  // The digits of a fraction are the shortest that read back, so reading them back is the whole claim. The reading is
  // long arithmetic of the program's own, so a run that collects at every allocation takes three radixes of the 35.
  const std::string step = tortured() ? "17" : "1";
  EXPECT_EQ(Eval(m, "function value(s, r) {\n"
                    "  var v = 0, scale = 0n, n = 0n, neg = false, point = false, d;\n"
                    "  for (var i = 0; i < s.length; i++) {\n"
                    "    var c = s[i];\n"
                    "    if (c === '-') { neg = true; continue; }\n"
                    "    if (c === '.') { point = true; continue; }\n"
                    "    n = n * BigInt(r) + BigInt(parseInt(c, r)); if (point) scale++;\n"
                    "  }\n"
                    "  return {n: n, scale: scale, neg: neg};\n"
                    "}\n"
                    "function nearest(x, r) {\n"
                    "  // |x - n / r^scale| <= half a unit of x: with x = m * 2^e exactly, in integers.\n"
                    "  var t = value(x.toString(r), r), a = Math.abs(x), e = -1074, m;\n"
                    "  while (a * 2 ** -e !== Math.floor(a * 2 ** -e) || a * 2 ** -e >= 2 ** 53) e++;\n"
                    "  m = BigInt(a * 2 ** -e);\n"
                    "  var up = e > 0 ? BigInt(e) : 0n, down = e < 0 ? BigInt(-e) : 0n;\n"
                    "  var left = 2n * ((m << up) * BigInt(r) ** t.scale - (t.n << down)), half = BigInt(r) ** t.scale << up;\n"
                    "  return t.neg === x < 0 && (left < 0n ? -left : left) <= half;\n"
                    "}\n"
                    "var bad = '', xs = [Math.PI, -Math.E, 0.1, 1 / 3, 123456.789, 1e-5, 2 ** 60 + 2 ** 10, 1e15 + 0.3];\n"
                    "for (var r = 2; r <= 36; r += " + step + ") for (var i = 0; i < xs.length; i++) if (!nearest(xs[i], r)) bad += r + ':' + xs[i] + ' ';\n"
                    "bad;"),
      "");
}

TEST(Number, TheParsersReadTheLongestPrefix) {
  check(parse_cases);
}

// A numeral is read exactly whatever its length, in either form of a string (U+2003 before it makes the sixteen-bit one).
TEST(Number, LongNumeralsAreReadExactly) {
  static const char * const zeros = "function z(n) { var r = '', p = '0'; for (; n; n >>= 1) { if (n & 1) r += p; p += p; } return r; }";
  static const Case cases[] = {
      {"9007199254740993.' + z(900) + '", "9007199254740992"}, {"9007199254740993.' + z(900) + '1", "9007199254740994"}, {"9007199254740993' + z(3) + '.' + z(1200) + '1e-3", "9007199254740994"},
      {"' + z(2000) + '1", "1"}, {".' + z(2000) + '1e2001", "1"}, {"1' + z(2000) + 'e-2000", "1"}, {"1e' + z(100) + '1", "10"}, {"1e99999999999999999999999", "Infinity"}, {"0e99999999999999999999999", "0"},
      {"1e-99999999999999999999999", "0"}, {"1' + z(400) + '", "Infinity"}, {"4.9e-324' + z(0) + '", "5e-324"}, {"1' + z(100) + 'x", "NaN"}, {"1' + z(100) + '.0.", "NaN"}, {"1' + z(100) + 'e", "NaN"}, {".' + z(0) + '", "NaN"},
      {"0b1' + z(52) + '1' + z(850) + '", "6.762169998536515e+271"}, {"0b1' + z(52) + '1' + z(849) + '1", "6.762169998536517e+271"}, {"0x' + z(900) + 'fF", "255"}, {"0o1' + z(400) + '", "Infinity"},
      {"0b' + z(900) + '2", "NaN"}, {"0x' + z(900) + 'g", "NaN"},
  };
  for (bool wide : {false, true}) {
    Machine m;
    Eval(m, zeros);
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("String(Number('") + (wide ? "\\u2003" : " ") + c.source + "'));"), c.value) << c.source << (wide ? " (wide)" : "");
    }
  }
}

TEST(Number, TheConstructorAndThePredicates) {
  check(number_cases);
}

TEST(Number, BigIntTruncations) {
  check(bigint_cases);
}

TEST(Number, CountsOutOfRangeAndReceiversThatAreNoNumbers) {
  Machine m;
  for (const char * call : {"(1).toFixed(101)", "(1).toFixed(-1)", "(NaN).toFixed(Infinity)", "(1e21).toFixed(101)", "(1).toExponential(101)", "(1).toExponential(-1)",
           "(1).toExponential(Infinity)", "(1).toPrecision(0)", "(1).toPrecision(101)", "(1).toPrecision(NaN)", "(1).toPrecision(-Infinity)", "(1).toString(1)", "(1).toString(37)",
           "(1).toString(0)", "(NaN).toString(Infinity)", "BigInt.asIntN(-1, 0n)", "BigInt.asUintN(2 ** 53, 0n)", "BigInt.asUintN(Infinity, 0n)", "(1n).toString(1)", "(1n).toString(37)"}) {
    EXPECT_EQ(thrown(m, call), "RangeError") << call;
  }
  for (const char * call : {"Number.prototype.toFixed.call('1')", "Number.prototype.toFixed.call({}, {valueOf: function () { throw 1; }})", "Number.prototype.toString.call(1n)",
           "Number.prototype.toLocaleString.call('1')", "Number.prototype.valueOf.call({})", "Number.prototype.valueOf.call(new Boolean(true))", "BigInt.prototype.valueOf.call(1)",
           "BigInt.prototype.toLocaleString.call(1)", "BigInt.prototype.toString.call('1')", "(1).toFixed(1n)", "(1).toPrecision(Symbol())", "BigInt.asIntN(1, 1)", "BigInt.asUintN(1n, 1n)",
           "BigInt.asUintN(1)", "BigInt.asUintN(1, null)", "parseInt('1', 1n)", "parseFloat(Symbol())", "new BigInt(1)", "new Number.isNaN(1)", "new parseInt('1')"}) {
    EXPECT_EQ(thrown(m, call), "TypeError") << call;
  }
  EXPECT_EQ(thrown(m, "BigInt.asIntN(1, 'x')"), "SyntaxError");
}

// Arguments are converted once each, in order, after the receiver and before the range is judged.
TEST(Number, ArgumentsAreConvertedInOrder) {
  Machine m;
  Eval(m, "var log = ''; function v(name, value) { return {valueOf: function () { log += name + ' '; return value; }, toString: function () { log += name + '$ '; return String(value); }}; }");
  const Case cases[] = {
      {"(1e21).toFixed(v('f', 200))", "f RangeError"}, {"(NaN).toExponential(v('f', 200))", "f NaN"}, {"(Infinity).toPrecision(v('p', 0))", "p Infinity"},
      {"(8).toString(v('r', 2))", "r 1000"}, {"parseInt(v('s', 11), v('r', 2))", "s$ r 3"}, {"parseFloat(v('s', 1.5))", "s$ 1.5"},
      {"BigInt.asIntN(v('b', 3), v('n', 7n))", "b n -1"}, {"BigInt.asUintN(v('b', -1), v('n', 7n))", "b RangeError"},
      {"(1234.5).toLocaleString(v('l', 'de'), v('o', 1))", "1,234.5"}, {"(1234n).toLocaleString(v('l', 'de'), v('o', 1))", "1,234"},
  };
  for (const Case & c : cases) {
    EXPECT_EQ(Eval(m, std::string("log = ''; var __r; try { __r = ") + c.source + "; } catch (e) { __r = e.name; } log + __r;"), c.value) << c.source;
  }
}

// The result ECMA-402 gives for the locale "und" with default options: at most three digits of fraction, groups of three.
TEST(Number, ToLocaleStringIsTheRootLocalesDecimalForm) {
  const Case cases[] = {
      {"(1234567.891).toLocaleString()", "1,234,567.891"}, {"(0).toLocaleString()", "0"}, {"(-0).toLocaleString()", "-0"}, {"(999).toLocaleString()", "999"}, {"(1000).toLocaleString()", "1,000"},
      {"(-1234.5678).toLocaleString()", "-1,234.568"}, {"(0.0005).toLocaleString()", "0.001"}, {"(0.0004).toLocaleString()", "0"}, {"(-0.0004).toLocaleString()", "-0"}, {"(0.1235).toLocaleString()", "0.124"},
      {"(1e21).toLocaleString()", "1,000,000,000,000,000,000,000"}, {"(NaN).toLocaleString()", "NaN"}, {"(Infinity).toLocaleString() === '\\u221E'", "true"}, {"(-Infinity).toLocaleString() === '-\\u221E'", "true"},
      {"(1.7976931348623157e308).toLocaleString().length", "411"}, {"(5e-324).toLocaleString()", "0"}, {"new Number(12345).toLocaleString()", "12,345"},
      {"(1234567890123456789012n).toLocaleString()", "1,234,567,890,123,456,789,012"}, {"(-1234n).toLocaleString()", "-1,234"}, {"(0n).toLocaleString()", "0"}, {"(-999n).toLocaleString()", "-999"},
      {"(10n ** 6000n).toLocaleString().length", "8001"},
  };
  check(cases);
}

// Nothing here reads the C locale: under one whose decimal separator is a comma every answer is the same.
TEST(Number, CommaDecimalLocaleChangesNothing) {
  const bool required = std::getenv("GLECMA_REQUIRE_COMMA_LOCALE") != nullptr;
#if defined(_WIN32)
  const char * set = std::setlocale(LC_ALL, "German_Germany.1252");
#else
  const char * set = std::setlocale(LC_ALL, "de_DE.UTF-8");
#endif
  if (set == nullptr || std::string(std::localeconv()->decimal_point) != ",") {
    std::setlocale(LC_ALL, "C");
    ASSERT_FALSE(required) << "no comma-decimal locale to be had";
    GTEST_SKIP() << "no comma-decimal locale here; make check-number-locale makes one";
  }
  check(fixed_cases);
  check(exponential_cases);
  check(precision_cases);
  check(radix_cases);
  check(parse_cases);
  check(number_cases);
  Machine m;
  EXPECT_EQ(Eval(m, "String([1.5, '2.5' * 1, `${0.1}`, (1234.5).toLocaleString(), Number('1.25'), eval('3.75')].join('|'));"), "1.5|2.5|0.1|1,234.5|1.25|3.75");
  std::setlocale(LC_ALL, "C");
}

// A numeral longer than the digits that are kept is read as its exact value, checked against BigInt's: at every length
// where a digit is first dropped, first past the greatest double, or decides a tie from far away.
TEST(Number, ANumeralOfAnyLengthIsReadExactly) {
  Machine m;
  const std::string sizes = tortured() ? "var lengths = [801], radixes = [10, 36];"
                                            : "var lengths = [1, 17, 309, 310, 647, 648, 800, 801, 802, 1024, 1025], radixes = [2, 3, 10, 16, 36];";
  EXPECT_EQ(Eval(m, sizes +
                "var bad = [], seed = 7, digits = '0123456789abcdefghijklmnopqrstuvwxyz';"
                " function next() { return seed = (seed * 48271) % 2147483647; }"
                " function exact(text, radix) { var n = 0n, r = BigInt(radix); for (var i = 0; i < text.length; i++)"
                "   n = n * r + BigInt(parseInt(text[i], 36)); return Number(n); }"
                " for (var a = 0; a < radixes.length; a++) for (var b = 0; b < lengths.length; b++) {"
                "   var radix = radixes[a], text = '1'; while (text.length < lengths[b]) text += digits[next() % radix];"
                "   if (parseInt('  -' + text + '~', radix) !== -exact(text, radix)) bad.push(radix + ':' + lengths[b]);"
                "   if (radix === 10 && (parseFloat(text + 'e') !== exact(text, 10) || Number(text) !== exact(text, 10))) bad.push('d' + lengths[b]);"
                "   if (radix === 16 && Number('0x' + text) !== exact(text, 16)) bad.push('x' + lengths[b]);"
                " } bad.join();"),
      "");
  // 2^53 + 1 is a tie, which goes to the even neighbor unless a digit after it is not zero, however far.
  EXPECT_EQ(Eval(m,
                "var zeros = '0'; while (zeros.length < 5000) zeros += zeros; var tie = '9007199254740993';"
                " [parseFloat(tie + '.' + zeros), parseFloat(tie + '.' + zeros + '1'), Number(tie + '.' + zeros + '1'),"
                "  parseInt(tie + zeros + '1') === Number(tie + zeros + '1'),"
                "  parseFloat(zeros + '1e-' + 1 + 'e5'), parseInt(zeros + '7' + zeros.length), parseFloat('.' + zeros + '1e' + (zeros.length + 3))].join();"),
      "9007199254740992,9007199254740994,9007199254740994,true,0.1,78192,100");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
