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

// Math as a script sees it (clause 21.3): where the edition differs from C, the correctly rounded values, the exact sums,
// and the generator of Math.random.

#include "../script_machine.h"

#include <ghoti.io/cutil/random.h>
#include <ghoti.io/runtime-core/b/seeds.h>

#include <algorithm>
#include <limits>

#if defined(__linux__)
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

// The process's clock, which a test moves and stops: this definition takes the place of the C library's for every
// library the test loads.
static int64_t clock_shift = 0;
static bool clock_stopped = false;
extern "C" int clock_gettime(clockid_t id, struct timespec * t) noexcept {
  if (clock_stopped) {
    t->tv_sec = 1000 + clock_shift;
    t->tv_nsec = 0;
    return 0;
  }
  long r = syscall(SYS_clock_gettime, id, t);
  t->tv_sec += clock_shift;
  return static_cast<int>(r);
}
#endif

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

// A zero is written with its sign.
const char * const show = "function show(x) { return Object.is(x, -0) ? '-0' : typeof x === 'number' ? String(x) : typeof x + ' ' + String(x); }";

template <size_t N>
void check(const Case (&cases)[N]) {
  for (bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, show);
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("show(") + c.source + ");"), c.value) << c.source << (general ? " (general)" : "");
    }
  }
}

struct Vector {
  const char * name;
  double x;
  double y;
};

// The nearest double to the function's value at the double x, each computed to 90 decimal digits with decimal
// arithmetic, not with the library under test.
const Vector vectors[] = {
    {"acos", 0.1, 0x1.787b22ce3f590p+0},
    {"acos", 0.7, 0x1.973e83f5d5c9bp-1},
    {"acos", 3.7e-05, 0x1.921d48827894ep+0},
    {"acosh", 1.5, 0x1.ecc2caec5160ap-1},
    {"acosh", 2.0, 0x1.5124271980435p+0},
    {"acosh", 10.0, 0x1.7f21ed1ce05d4p+1},
    {"acosh", 100.25, 0x1.5340220f29240p+2},
    {"acosh", 1e+22, 0x1.9accd6e153de5p+5},
    {"asin", 0.1, 0x1.9a49276037884p-4},
    {"asin", 0.7, 0x1.8d00e692afd95p-1},
    {"asin", 3.7e-05, 0x1.3660e51e55d3fp-15},
    {"asinh", 0.1, 0x1.98eb9e7e5fc3ep-4},
    {"asinh", 0.7, 0x1.4e2a4fe9085ddp-1},
    {"asinh", 1.5, 0x1.31dc0090b63d8p+0},
    {"asinh", 2.0, 0x1.719218313d087p+0},
    {"asinh", 10.0, 0x1.7fc5c506d2bdbp+1},
    {"asinh", 100.25, 0x1.5340f2bad1e19p+2},
    {"asinh", 1e+22, 0x1.9accd6e153de5p+5},
    {"asinh", 3.7e-05, 0x1.3660e51bf5817p-15},
    {"atan", 0.1, 0x1.983e282e2cc4dp-4},
    {"atan", 0.7, 0x1.38b112d7bd4adp-1},
    {"atan", 1.5, 0x1.f730bd281f69bp-1},
    {"atan", 2.0, 0x1.1b6e192ebbe44p+0},
    {"atan", 10.0, 0x1.789bd2c160054p+0},
    {"atan", 100.25, 0x1.8f92010a9ab6dp+0},
    {"atan", 1e+22, 0x1.921fb54442d18p+0},
    {"atan", 3.7e-05, 0x1.3660e51ac5583p-15},
    {"atanh", 0.1, 0x1.9af93cd234412p-4},
    {"atanh", 0.7, 0x1.bc0ed0947fbe8p-1},
    {"atanh", 3.7e-05, 0x1.3660e51f85fd3p-15},
    {"cbrt", 0.1, 0x1.db4c7760bcff3p-2},
    {"cbrt", 0.7, 0x1.c69b5a72f1a99p-1},
    {"cbrt", 1.5, 0x1.250bfe1b082f5p+0},
    {"cbrt", 2.0, 0x1.428a2f98d728bp+0},
    {"cbrt", 10.0, 0x1.13c484138704fp+1},
    {"cbrt", 100.25, 0x1.294f1ca39fe75p+2},
    {"cbrt", 1e+22, 0x1.48bd9ae67b4bap+24},
    {"cbrt", 3.7e-05, 0x1.10f9c1d8447acp-5},
    {"cos", 0.1, 0x1.fd712f9a817c1p-1},
    {"cos", 0.7, 0x1.87996529f9d93p-1},
    {"cos", 1.5, 0x1.21bd54fc5f9a7p-4},
    {"cos", 2.0, -0x1.aa22657537205p-2},
    {"cos", 10.0, -0x1.ad9ac890c6b1fp-1},
    {"cos", 100.25, 0x1.ebec72ba6b0ecp-1},
    {"cos", 1e+22, 0x1.0be2cef01c8f4p-1},
    {"cos", 3.7e-05, 0x1.fffffffa1ec4cp-1},
    {"cosh", 0.1, 0x1.0147f40224b38p+0},
    {"cosh", 0.7, 0x1.4152c1862342fp+0},
    {"cosh", 1.5, 0x1.2d1bc21e22022p+1},
    {"cosh", 2.0, 0x1.e18fa0df2d9bcp+1},
    {"cosh", 10.0, 0x1.5829dd053712dp+13},
    {"cosh", 100.25, 0x1.8c39b9134bac4p+143},
    {"cosh", 3.7e-05, 0x1.00000002f09dap+0},
    {"exp", 0.1, 0x1.1aec7b35a00d4p+0},
    {"exp", 0.7, 0x1.01c2a61268987p+1},
    {"exp", 1.5, 0x1.1ed3fe64fc541p+2},
    {"exp", 2.0, 0x1.d8e64b8d4ddaep+2},
    {"exp", 10.0, 0x1.5829dcf950560p+14},
    {"exp", 100.25, 0x1.8c39b9134bac4p+144},
    {"exp", 3.7e-05, 0x1.00026cc4bada5p+0},
    {"expm1", 0.1, 0x1.aec7b35a00d3ap-4},
    {"expm1", 0.7, 0x1.03854c24d130dp+0},
    {"expm1", 1.5, 0x1.bda7fcc9f8a83p+1},
    {"expm1", 2.0, 0x1.98e64b8d4ddaep+2},
    {"expm1", 10.0, 0x1.5825dcf950560p+14},
    {"expm1", 100.25, 0x1.8c39b9134bac4p+144},
    {"expm1", 3.7e-05, 0x1.36625d6d2563ep-15},
    {"log", 0.1, -0x1.26bb1bbb55515p+1},
    {"log", 0.7, -0x1.6d3c324e13f50p-2},
    {"log", 1.5, 0x1.9f323ecbf984cp-2},
    {"log", 2.0, 0x1.62e42fefa39efp-1},
    {"log", 10.0, 0x1.26bb1bbb55516p+1},
    {"log", 100.25, 0x1.26e4046808320p+2},
    {"log", 1e+22, 0x1.95414621954fep+5},
    {"log", 3.7e-05, -0x1.468c05e014db1p+3},
    {"log10", 0.1, -0x1.0000000000000p+0},
    {"log10", 0.7, -0x1.3d3d3d21ccf04p-3},
    {"log10", 1.5, 0x1.68a288b60b7fcp-3},
    {"log10", 2.0, 0x1.34413509f79ffp-2},
    {"log10", 10.0, 0x1.0000000000000p+0},
    {"log10", 100.25, 0x1.0023887317de9p+1},
    {"log10", 1e+22, 0x1.6000000000000p+4},
    {"log10", 3.7e-05, -0x1.1ba2953c667e0p+2},
    {"log1p", 0.1, 0x1.8663f793c46c7p-4},
    {"log1p", 0.7, 0x1.0fae81914a991p-1},
    {"log1p", 1.5, 0x1.d5240f0e0e078p-1},
    {"log1p", 2.0, 0x1.193ea7aad030bp+0},
    {"log1p", 10.0, 0x1.32ee3b77f374cp+1},
    {"log1p", 100.25, 0x1.2786a38e9d7dcp+2},
    {"log1p", 1e+22, 0x1.95414621954fep+5},
    {"log1p", 3.7e-05, 0x1.365f6cd0b669ap-15},
    {"log2", 0.1, -0x1.a934f0979a371p+1},
    {"log2", 0.7, -0x1.0776228967d13p-1},
    {"log2", 1.5, 0x1.2b803473f7ad1p-1},
    {"log2", 2.0, 0x1.0000000000000p+0},
    {"log2", 10.0, 0x1.a934f0979a371p+1},
    {"log2", 100.25, 0x1.a96ff577c92f3p+2},
    {"log2", 1e+22, 0x1.245465683a05ep+6},
    {"log2", 3.7e-05, -0x1.d71b9157fa178p+3},
    {"sin", 0.1, 0x1.98eaecb8bcb2cp-4},
    {"sin", 0.7, 0x1.49d6e694619b8p-1},
    {"sin", 1.5, 0x1.feb7a9b2c6d8bp-1},
    {"sin", 2.0, 0x1.d18f6ead1b446p-1},
    {"sin", 10.0, -0x1.1689ef5f34f52p-1},
    {"sin", 100.25, -0x1.1bf00980dc35cp-2},
    {"sin", 1e+22, -0x1.b453ab76bf397p-1},
    {"sin", 3.7e-05, 0x1.3660e51bf5817p-15},
    {"sinh", 0.1, 0x1.9a487337b59b3p-4},
    {"sinh", 0.7, 0x1.8465153d5bdbdp-1},
    {"sinh", 1.5, 0x1.108c3aabd6a60p+1},
    {"sinh", 2.0, 0x1.d03cf63b6e19fp+1},
    {"sinh", 10.0, 0x1.5829dced69992p+13},
    {"sinh", 100.25, 0x1.8c39b9134bac4p+143},
    {"sinh", 3.7e-05, 0x1.3660e51e55d3fp-15},
    {"tan", 0.1, 0x1.9af8877430b80p-4},
    {"tan", 0.7, 0x1.af406c2fc78aep-1},
    {"tan", 1.5, 0x1.c33ed50b88777p+3},
    {"tan", 2.0, -0x1.17af62e0950f8p+1},
    {"tan", 10.0, 0x1.4bf5f34be3782p-1},
    {"tan", 100.25, -0x1.278694556d18fp-2},
    {"tan", 1e+22, -0x1.a0f79c1b6b257p+0},
    {"tan", 3.7e-05, 0x1.3660e51f85fd3p-15},
    {"tanh", 0.1, 0x1.983d7795f413ap-4},
    {"tanh", 0.7, 0x1.356fb17af2e91p-1},
    {"tanh", 1.5, 0x1.cf6f9786df577p-1},
    {"tanh", 2.0, 0x1.ed9505e1bc3d4p-1},
    {"tanh", 10.0, 0x1.ffffffdc96f35p-1},
    {"tanh", 100.25, 0x1.0000000000000p+0},
    {"tanh", 3.7e-05, 0x1.3660e51ac5583p-15},
};

double number_of(Machine & m, const std::string & source) {
  Ran r = m.Run(source);
  EXPECT_EQ(r.outcome, GRCORE_OUTCOME_FINISHED) << source;
  EXPECT_TRUE(glecma_value_is_number(r.value)) << source;
  return glecma_value_is_number(r.value) ? glecma_number_value(r.value) : 0.0;
}

uint64_t bits(double d) {
  uint64_t u;
  std::memcpy(&u, &d, sizeof(u));
  return u;
}

std::string literal(double d) {
  char b[64];
  std::snprintf(b, sizeof(b), "%.17g", d);
  return b;
}

}  // namespace

TEST(Math, ValuesAreTheNearestDoubles) {
  Machine m;
  for (const Vector & v : vectors) {
    const double y = number_of(m, std::string("Math.") + v.name + "(" + literal(v.x) + ");");
    EXPECT_EQ(bits(y), bits(v.y)) << v.name << "(" << literal(v.x) << ") = " << literal(y) << ", not " << literal(v.y);
  }
}

TEST(Math, ZerosNaNsAndInfinities) {
  static const Case cases[] = {
      {"Math.pow(1, NaN)", "NaN"}, {"Math.pow(1, Infinity)", "NaN"}, {"Math.pow(-1, -Infinity)", "NaN"}, {"Math.pow(NaN, 0)", "1"}, {"Math.pow(NaN, -0)", "1"}, {"1 ** NaN", "NaN"},
      {"(-1) ** Infinity", "NaN"}, {"Math.pow(-0, -3)", "-Infinity"}, {"Math.pow(-0, 3)", "-0"}, {"Math.pow(-0, 2)", "0"}, {"Math.pow(-8, 1 / 3)", "NaN"}, {"Math.pow(2, -1074)", "5e-324"},
      {"Math.pow(0.5, Infinity)", "0"}, {"Math.pow(-Infinity, 3)", "-Infinity"}, {"Math.pow(-Infinity, -3)", "-0"}, {"Math.pow(2)", "NaN"},
      {"Math.max()", "-Infinity"}, {"Math.min()", "Infinity"}, {"Math.max(-0, 0)", "0"}, {"Math.max(-0, -0)", "-0"}, {"Math.max(0, -0)", "0"}, {"Math.min(0, -0)", "-0"}, {"Math.min(-0, 0)", "-0"}, {"Math.max(1, NaN, 3)", "NaN"},
      {"Math.min(NaN, -Infinity)", "NaN"}, {"Math.max(1, 5, 3)", "5"}, {"Math.min('4', 2, '3')", "2"},
      {"Math.round(-0.5)", "-0"}, {"Math.round(-0.2)", "-0"}, {"Math.round(0.49999999999999994)", "0"}, {"Math.round(0.5)", "1"}, {"Math.round(2.5)", "3"}, {"Math.round(-2.5)", "-2"}, {"Math.round(-2.51)", "-3"},
      {"Math.round(4503599627370497.5)", "4503599627370498"}, {"Math.round(9007199254740991)", "9007199254740991"}, {"Math.round(-4503599627370495.5)", "-4503599627370495"}, {"Math.round(1e300)", "1e+300"}, {"Math.round(-Infinity)", "-Infinity"},
      {"Math.round(NaN)", "NaN"}, {"Math.round(-0)", "-0"},
      {"Math.sign(-0)", "-0"}, {"Math.sign(-5e-324)", "-1"}, {"Math.sign(NaN)", "NaN"}, {"Math.sign('3')", "1"}, {"Math.ceil(-0.5)", "-0"}, {"Math.floor(-0)", "-0"}, {"Math.floor(-0.5)", "-1"}, {"Math.trunc(-0.9)", "-0"}, {"Math.trunc(-7.8)", "-7"},
      {"Math.abs(-0)", "0"}, {"Math.abs(null)", "0"}, {"Math.abs()", "NaN"}, {"Math.sqrt(-0)", "-0"}, {"Math.sqrt(-1)", "NaN"}, {"Math.cbrt(-27)", "-3"}, {"Math.cbrt(-0)", "-0"}, {"Math.expm1(-0)", "-0"}, {"Math.log1p(-0)", "-0"}, {"Math.log1p(-1)", "-Infinity"},
      {"Math.log(-1)", "NaN"}, {"Math.log(-0)", "-Infinity"}, {"Math.log10(1000)", "3"}, {"Math.log2(8)", "3"}, {"Math.log2(5e-324)", "-1074"}, {"Math.exp(-Infinity)", "0"}, {"Math.sin(-0)", "-0"}, {"Math.sin(Infinity)", "NaN"}, {"Math.tan(-0)", "-0"}, {"Math.cos(Infinity)", "NaN"},
      {"Math.asin(1.0000000000000002)", "NaN"}, {"Math.acos(1)", "0"}, {"Math.acosh(0.5)", "NaN"}, {"Math.acosh(1)", "0"}, {"Math.atanh(1)", "Infinity"}, {"Math.atanh(-1)", "-Infinity"}, {"Math.asinh(-0)", "-0"}, {"Math.tanh(-Infinity)", "-1"}, {"Math.sinh(-0)", "-0"},
      {"Math.atan2(-0, 0)", "-0"}, {"Math.atan2(0, -0)", "3.141592653589793"}, {"Math.atan2(-0, -0)", "-3.141592653589793"}, {"Math.atan2(1, -Infinity)", "3.141592653589793"}, {"Math.atan2(Infinity, Infinity)", "0.7853981633974483"}, {"Math.atan2(1)", "NaN"},
      {"Math.hypot()", "0"}, {"Math.hypot(-0)", "0"}, {"Math.hypot(-3)", "3"}, {"Math.hypot(3, 4)", "5"}, {"Math.hypot(NaN, Infinity)", "Infinity"}, {"Math.hypot(NaN, 1, -Infinity)", "Infinity"}, {"Math.hypot(NaN, 1)", "NaN"}, {"Math.hypot(1, 2, NaN)", "NaN"},
      {"Math.hypot(1e200, 1e200)", "1.414213562373095e+200"}, {"Math.hypot(1e-200, 1e-200)", "1.414213562373095e-200"}, {"Math.hypot(2, 3, 6)", "7"}, {"Math.hypot(5e-324)", "5e-324"},
  };
  check(cases);
}

TEST(Math, IntegersOf32BitsAndTheNarrowerFormats) {
  static const Case cases[] = {
      {"Math.clz32()", "32"}, {"Math.clz32(1)", "31"}, {"Math.clz32(-1)", "0"}, {"Math.clz32(4294967296)", "32"}, {"Math.clz32(4294967297.9)", "31"}, {"Math.clz32(0.5)", "32"},
      {"Math.imul(0xffffffff, 5)", "-5"}, {"Math.imul(2147483647, 2147483647)", "1"}, {"Math.imul(65536, 32768)", "-2147483648"}, {"Math.imul(-0, 5)", "0"}, {"Math.imul(3)", "0"}, {"Math.imul(4294967297.5, '7')", "7"},
      {"Math.fround(1.1)", "1.100000023841858"}, {"Math.fround(3.4028235677973366e38)", "Infinity"}, {"Math.fround(3.4028235677973362e38)", "3.4028234663852886e+38"}, {"Math.fround(-1e-60)", "-0"}, {"Math.fround(16777217)", "16777216"}, {"Math.fround(16777219)", "16777220"},
      // One rounding to binary16. By way of binary32 the first would be a tie, which goes to the even 1.
      {"Math.f16round(1.00048828125 + 2 ** -40)", "1.0009765625"}, {"Math.f16round(1.00048828125)", "1"}, {"Math.f16round(1.00146484375 - 2 ** -40)", "1.0009765625"}, {"Math.f16round(65519.99999999999)", "65504"}, {"Math.f16round(65520)", "Infinity"},
      {"Math.f16round(2 ** -25)", "0"}, {"Math.f16round(2 ** -25 * (1 + 2 ** -52))", "5.960464477539063e-8"}, {"Math.f16round(-(2 ** -26))", "-0"}, {"Math.f16round(NaN)", "NaN"},
  };
  check(cases);
}

TEST(Math, SumPreciseRoundsTheExactSumOnce) {
  static const Case cases[] = {
      {"Math.sumPrecise([])", "-0"}, {"Math.sumPrecise([-0, -0])", "-0"}, {"Math.sumPrecise([0, -0])", "0"}, {"Math.sumPrecise([0.1, 0.2, 0.3])", "0.6"}, {"Math.sumPrecise([1e20, 0.1, -1e20])", "0.1"},
      {"Math.sumPrecise([1e308, 1e308, 0.1, 0.1, 1e30, 0.1, -1e30, -1e308, -1e308])", "0.30000000000000004"}, {"Math.sumPrecise([1.7976931348623157e308, 1.7976931348623157e308])", "Infinity"},
      {"Math.sumPrecise([Infinity, -Infinity])", "NaN"}, {"Math.sumPrecise([Infinity, 1])", "Infinity"}, {"Math.sumPrecise([NaN, 1])", "NaN"}, {"Math.sumPrecise([5e-324, -5e-324])", "0"}, {"Math.sumPrecise((function* () { yield 1; yield 2; })())", "3"},
      {"Math.sumPrecise([9007199254740992, 1, 1e-300])", "9007199254740994"},
  };
  check(cases);
  Machine m;
  Eval(m, "var log = ''; function from(values) { return {[Symbol.iterator]: function () { var i = 0; return {next: function () { log += 'n'; return i < values.length ? {value: values[i++], done: false} : {done: true}; },"
          " return: function () { log += 'r'; return {}; }}; }}; }"
          "function go(v) { log = ''; try { var r = Math.sumPrecise(v); return log + ' ' + r; } catch (e) { return log + ' ' + e.name; } }");
  // Nothing is converted, and a value that is no Number closes the iterator.
  EXPECT_EQ(Eval(m, "go(from([1, 2]));"), "nnn 3");
  EXPECT_EQ(Eval(m, "go(from([1, '2', 3]));"), "nnr TypeError");
  EXPECT_EQ(Eval(m, "go(from([NaN, 1n]));"), "nnr TypeError");
  EXPECT_EQ(Eval(m, "go(from([{valueOf: function () { log += 'v'; }}]));"), "nr TypeError");
  EXPECT_EQ(Eval(m, "go(undefined);"), " TypeError");
  EXPECT_EQ(Eval(m, "go(5);"), " TypeError");
}

// Every argument is converted, in order, whatever the first ones were.
TEST(Math, EveryArgumentIsConverted) {
  Machine m;
  Eval(m, "var log = ''; function v(name, value) { return {valueOf: function () { log += name; return value; }}; }");
  static const Case cases[] = {
      {"Math.max(v('a', NaN), v('b', 1), v('c', 2))", "abc NaN"}, {"Math.min(v('a', 1), v('b', -1))", "ab -1"}, {"Math.hypot(v('a', Infinity), v('b', NaN), v('c', 1))", "abc Infinity"}, {"Math.hypot(v('a', 3), v('b', 4))", "ab 5"},
      {"Math.pow(v('a', 2), v('b', 10))", "ab 1024"}, {"Math.atan2(v('a', 0), v('b', 1))", "ab 0"}, {"Math.imul(v('a', 6), v('b', 7))", "ab 42"}, {"Math.hypot(v('a', 1), 1n, v('b', 1))", "a TypeError"}, {"Math.max(v('a', 1), Symbol(), v('b', 1))", "a TypeError"},
      {"Math.abs(1n)", " TypeError"}, {"Math.f16round(v('a', 1))", "a 1"},
  };
  for (const Case & c : cases) {
    EXPECT_EQ(Eval(m, std::string("log = ''; var __r; try { __r = String(") + c.source + "); } catch (e) { __r = e.name; } log + ' ' + __r;"), c.value) << c.source;
  }
}

// `**` and Math.pow are one operation, and the operators' arithmetic is its own.
TEST(Math, PowIsTheOperator) {
  Machine m;
  EXPECT_EQ(Eval(m, "var xs = [0, -0, 1, -1, 2, -2, 0.5, 3.7, 1e300, 5e-324, Infinity, -Infinity, NaN, 1 + 2 ** -52], bad = '';\n"
                    "for (var i = 0; i < xs.length; i++) for (var j = 0; j < xs.length; j++) if (!Object.is(xs[i] ** xs[j], Math.pow(xs[i], xs[j]))) bad += xs[i] + '^' + xs[j] + ' ';\n"
                    "bad;"),
      "");
}

namespace {

std::vector<double> draws(Machine & m, int count) {
  std::vector<double> out;
  for (int i = 0; i < count; i++) {
    out.push_back(number_of(m, "Math.random();"));
  }
  return out;
}

WorldConfig seeded(uint64_t master) {
  WorldConfig c;
  c.master_seeded = true;
  c.master_seed = master;
  return c;
}

}  // namespace

// A realm's sequence is xoshiro256++ over draw 1 + ordinal of the context's seed: another implementation of the published
// generator answers the same words.
TEST(Math, RandomIsTheNamedGeneratorOverTheRealmsDraw) {
  Machine m(seeded(42));
  const uint64_t ordinal = glecma_realm_ordinal(m.w.agent, m.realm);
  GCU_Random * reference = gcu_random_xoshiro256pp(grcore_context_seed_draw(m.w.ctx, 1u + ordinal));
  ASSERT_NE(reference, nullptr);
  for (double d : draws(m, 200)) {
    uint64_t word = 0;
    ASSERT_EQ(gcu_random_u64(reference, &word), 0);
    EXPECT_EQ(d, static_cast<double>(word >> 11) * 0x1p-53);
    EXPECT_GE(d, 0.0);
    EXPECT_LT(d, 1.0);
  }
  gcu_random_free(reference);
}

TEST(Math, RandomOfOneMasterSeedRepeatsAndRealmsDiffer) {
  std::vector<double> first, other;
  for (int run = 0; run < 2; run++) {
    Machine m(seeded(7));
    std::vector<double> a = draws(m, 20);
    GLECMA_Handle second = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_realm_set_current(m.w.agent, second, nullptr), GLECMA_OK);
    std::vector<double> b = draws(m, 20);
    ASSERT_EQ(glecma_realm_set_current(m.w.agent, m.realm, nullptr), GLECMA_OK);
    std::vector<double> rest = draws(m, 5);
    for (double d : b) {
      EXPECT_EQ(std::count(a.begin(), a.end(), d), 0) << "two realms share a value";
    }
    a.insert(a.end(), rest.begin(), rest.end());
    if (run == 0) {
      first = a;
      other = b;
    } else {
      EXPECT_EQ(a, first);
      EXPECT_EQ(b, other);
    }
  }
  Machine m(seeded(8));
  EXPECT_NE(draws(m, 20), std::vector<double>(first.begin(), first.begin() + 20)) << "another master seed";
}

#if defined(__linux__)
TEST(Math, RandomReadsNoClock) {
  std::vector<double> want;
  {
    Machine m(seeded(11));
    want = draws(m, 30);
  }
  clock_stopped = true;
  {
    Machine m(seeded(11));
    EXPECT_EQ(draws(m, 30), want) << "the clock stopped";
    clock_shift = 1000000;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    EXPECT_EQ(now.tv_sec, 1001000) << "the clock is this file's";
    std::vector<double> more = draws(m, 30);
    clock_shift = 0;
    Machine again(seeded(11));
    std::vector<double> all = draws(again, 60);
    EXPECT_EQ(std::vector<double>(all.begin() + 30, all.end()), more) << "the clock advanced between two calls";
  }
  clock_stopped = false;
}
#endif

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
