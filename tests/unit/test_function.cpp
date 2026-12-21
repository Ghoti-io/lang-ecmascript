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

// Functions (clause 20.2) and bound functions (clause 10.4.1). Each program's answer is the one Node 22 gives.

#include "../script_machine.h"

#include <gtest/gtest.h>

using namespace glecma_test;

TEST(Functions, ABoundFunctionOfAConstructorConstructsItsTarget) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"function T(a, b) { this.a = a; this.b = b; } var B = T.bind(null, 1); var o = new B(2); [o.a, o.b, o instanceof T, o instanceof B, Object.getPrototypeOf(o) === T.prototype].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1,2,true,true,true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"function T(a, b) { this.a = a; this.b = b; } var B = T.bind(null, 1); var BB = B.bind(null, 3); var p = new BB(); [p.a, p.b, p instanceof T, p instanceof BB].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1,3,true,true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var nt; function M() { nt = new.target; } var BM = M.bind(); new BM(); nt === M;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"function M() {} var BM = M.bind().bind(); Object.getPrototypeOf(new BM()) === M.prototype;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var BA = Array.bind(null, 3); new BA().length;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "3");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var A = ({f() {}}).f.bind(); new A();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"new (Object.is.bind())();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"class P { constructor(x) { this.x = x; } } var BP = P.bind(null, 7); class Q extends BP {} var q = new Q(); [q.x, q instanceof P, q instanceof Q].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
}

TEST(Functions, AChainOfBindsIsOneStep) {
  Machine m;
  // A collection at every GC point makes a long chain quadratic; the plain run keeps the long one.
  const bool tortured = std::getenv("GRHEAP_TORTURE") != nullptr || std::getenv("GRHEAP_MARK_TORTURE") != nullptr;
  const int links = tortured ? 40 : 2000;
  const std::string count = std::to_string(links);
  const std::string call = "var r; try { r = String((0, eval)(\"function f() { return [this.k, arguments.length, arguments[0], arguments[1], arguments[arguments.length - 1]].join(); } var g = f.bind({k: 1}, 0); for (var i = 1; i < " + count + "; i++) g = g.bind({k: 2}, i); g('z');\")); } catch (e) { r = 'THREW ' + e.name; } r;";
  EXPECT_EQ(Eval(m, call.c_str()), "1," + std::to_string(links + 1) + ",0,1,z");
  const std::string construct = "var r; try { r = String((0, eval)(\"function T() { this.n = arguments.length; } var g = T; for (var i = 0; i < " + count + "; i++) g = g.bind(null); var o = new g(1); [o.n, o instanceof T, Object.getPrototypeOf(o) === T.prototype].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;";
  EXPECT_EQ(Eval(m, construct.c_str()), "1,true,true");
}

TEST(Functions, ApplyReadsAnArrayLikeThatRunsScript) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var x = {length: 2, 1: 'h'}; Object.defineProperty(x, '0', {get: function() { return 'g'; }}); (function(a, b) { return a + b; }).apply(null, x);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "gh");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"(function() { return arguments.length; }).apply(null, {get length() { return 3; }});\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "3");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var seen = []; var x = {length: '2', get 0() { seen.push(0); return 1; }, get 1() { seen.push(1); return 2; }}; (function(a, b) { return [a, b, this.k, seen.length, seen[0], seen[1]].join(); }).apply({k: 'T'}, x);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1,2,T,2,0,1");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"(function() {}).apply(null, {get length() { throw new RangeError(); }});\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW RangeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.is.apply(null, {length: 2, get 0() { return 4; }, 1: 4});\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true");
}

TEST(Functions, ArgumentsAndCallerAreThrowTypeError) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"(function() { \\\"use strict\\\"; return arguments.callee; })();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Function.prototype.arguments;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var d = Object.getOwnPropertyDescriptor(Function.prototype, 'arguments'); var c = Object.getOwnPropertyDescriptor(Function.prototype, 'caller'); var a = (function() { 'use strict'; return Object.getOwnPropertyDescriptor(arguments, 'callee'); })(); [d.get === d.set, d.get === c.get, d.get === a.get, a.set === a.get, d.configurable, d.enumerable, a.configurable].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,true,true,true,true,false,false");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var t = Object.getOwnPropertyDescriptor(Function.prototype, 'caller').get; [Object.isFrozen(t), t.name, t.length, Object.getOwnPropertyNames(t).join()].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,,0,length,name");
}

TEST(Functions, ToStringShowsTheNativeForm) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"String(Object.is);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "function is() { [native code] }");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"String(Object.is.bind());\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "function () { [native code] }");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.is.bind().name;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "bound is");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"String(Object.getOwnPropertyDescriptor(Function.prototype, 'caller').get);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "function () { [native code] }");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"String(Object.getOwnPropertyDescriptor(Object.prototype, '__proto__').get);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "function get __proto__() { [native code] }");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"(function f(a) { return 1 }).toString();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "function f(a) { return 1 }");
}

// A sloppy plain function has its own `caller`, which is null off the stack (test_legacy.cpp); a function without one
// inherits the accessor of Function.prototype, which throws (clause 10.2.4).
TEST(Functions, OnlyAPlainSloppyFunctionHasACallerOfItsOwn) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r = String((function() {}).caller); try { r += (() => 1).caller; } catch (e) { r += e.name; } r;"),
      "nullTypeError");
}

// Compiled ahead of its first call or at it, a function's length is the same (ExpectedArgumentCount, clause 15.1.5).
TEST(Functions, TheLengthCountsAPatternWithNoInitializer) {
  Machine m;
  EXPECT_EQ(Eval(m, "[(function ([a], {b}) {}).length, ((x, [a]) => 0).length, (function (a, [b] = [], c) {}).length, "
                    "(function ({a}, ...b) {}).length].join();"),
      "2,2,1,1");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
