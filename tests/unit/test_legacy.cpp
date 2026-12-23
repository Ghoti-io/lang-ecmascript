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

// The own `caller` and `arguments` of a sloppy plain function (documentation/design.md, "`caller` and `arguments`").
// The expected values are Node 24's, which tools/check-node-builtins.py compares too.

#include "../script_machine.h"

#include "interp/seam.h"

#include <gtest/gtest.h>

#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>

using namespace glecma_test;

namespace {

// The value of `source` run by an indirect eval (so it is a sloppy Script of its own), or "THREW <name>".
std::string Ev(Machine & m, const std::string & source) {
  std::string quoted;
  for (char c : source) {
    if (c == '"' || c == '\\') {
      quoted += '\\';
    }
    quoted += c;
  }
  return Eval(m, "var r; try { r = String((0, eval)(\"" + quoted + "\")); } catch (e) { r = 'THREW ' + e.name; } r;");
}

// Declares what the programs below read a function's `caller` with: cal() answers the name of its caller.
const char * const kCal =
    "function nameOf(c) { return c === null ? 'null' : typeof c === 'function' ? (c.name || '<anon>') : 'other'; } "
    "function cal() { return nameOf(cal.caller); } ";

std::string Who(const std::string & program) {
  Machine m;
  return Ev(m, std::string(kCal) + program);
}

} // namespace

TEST(Legacy, ShapeIsADataPropertyOfAPlainSloppyFunctionOnly) {
  Machine m;
  EXPECT_EQ(Ev(m, "function f(a) {} Object.getOwnPropertyNames(f).join()"), "length,name,arguments,caller,prototype");
  EXPECT_EQ(Ev(m, "Object.getOwnPropertyNames(function () {}).join()"), "length,name,arguments,caller,prototype");
  EXPECT_EQ(Ev(m, "Object.getOwnPropertyNames(Function('return 1')).join()"), "length,name,arguments,caller,prototype");
  EXPECT_EQ(Ev(m, "var d = Object.getOwnPropertyDescriptor(function () {}, 'caller');"
                  " '' + d.value + d.writable + d.enumerable + d.configurable"),
      "nullfalsefalsefalse");
  EXPECT_EQ(Ev(m, "var d = Object.getOwnPropertyDescriptor(function (a = 1, ...r) {}, 'arguments');"
                  " '' + d.value + d.writable + d.enumerable + d.configurable"),
      "nullfalsefalsefalse");
  const char * const without[] = {"() => 1", "({m() {}}).m", "Object.getOwnPropertyDescriptor({get x() { return 1 }}, 'x').get",
      "function* () {}", "async function () {}", "async function* () {}", "async () => 1", "(class C {})",
      "(class C { m() {} }).prototype.m", "(class C { static m() {} }).m", "function () { 'use strict' }",
      "(function () {}).bind(1)", "Object.keys", "Function.prototype.call", "({*m() {}}).m", "({async m() {}}).m"};
  for (const char * expression : without) {
    EXPECT_EQ(Ev(m, std::string("var f = ") + expression +
                    "; '' + Object.prototype.hasOwnProperty.call(f, 'caller') + Object.prototype.hasOwnProperty.call(f, 'arguments')"),
        "falsefalse")
        << expression;
    EXPECT_EQ(Ev(m, std::string("var f = ") + expression + "; f.caller"), "THREW TypeError") << expression;
    EXPECT_EQ(Ev(m, std::string("var f = ") + expression + "; f.arguments"), "THREW TypeError") << expression;
  }
  EXPECT_EQ(Ev(m, "'use strict'; function f() {} '' + f.hasOwnProperty('caller')"), "false");
  EXPECT_EQ(Ev(m, "class C { static s() { function f() {} return f.hasOwnProperty('caller'); } } '' + C.s()"), "false");
  // A proxy of one forwards to it.
  EXPECT_EQ(Ev(m, "var p = new Proxy(function () {}, {}); '' + p.caller + p.arguments"), "nullnull");
  // The accessors of Function.prototype are unchanged.
  EXPECT_EQ(Ev(m, "var d = Object.getOwnPropertyDescriptor(Function.prototype, 'caller');"
                  " '' + typeof d.get + d.enumerable + d.configurable"),
      "functionfalsetrue");
}

TEST(Legacy, ThePropertiesCannotBeChanged) {
  Machine m;
  EXPECT_EQ(Ev(m, "function z() {} z.caller = 5; '' + z.caller"), "null");
  EXPECT_EQ(Ev(m, "function z() {} (function () { 'use strict'; z.caller = 5; })()"), "THREW TypeError");
  EXPECT_EQ(Ev(m, "function z() {} (function () { 'use strict'; delete z.arguments; })()"), "THREW TypeError");
  EXPECT_EQ(Ev(m, "function z() {} '' + delete z.caller + Reflect.set(z, 'caller', 1)"), "falsefalse");
  EXPECT_EQ(Ev(m, "function z() {} Object.defineProperty(z, 'caller', {value: null}); '' + z.caller"), "null");
  EXPECT_EQ(Ev(m, "function z() {} Object.defineProperty(z, 'caller', {value: 1})"), "THREW TypeError");
  EXPECT_EQ(Ev(m, "function z() {} Object.freeze(z); '' + Object.isFrozen(z) + z.caller"), "truenull");
  // A define that changes nothing must not keep the value of its moment.
  EXPECT_EQ(Who("Object.defineProperty(cal, 'caller', {value: null, writable: false}); Object.defineProperty(cal, 'caller', {});"
                " function outer() { return cal(); } outer()"),
      "outer");
  // While the function runs, the value to compare with is the caller of that moment.
  EXPECT_EQ(Who("function z() { Object.defineProperty(z, 'caller', {value: null}); } function y() { z(); } y()"),
      "THREW TypeError");
  EXPECT_EQ(Who("function z() { return nameOf(z.caller) + typeof z.arguments; } Object.freeze(z);"
                " function y() { return z(); } y()"),
      "yobject");
}

TEST(Legacy, CallerIsTheSloppyFunctionBelow) {
  EXPECT_EQ(Who("function outer() { return cal(); } outer()"), "outer");
  EXPECT_EQ(Who("cal()"), "null");
  EXPECT_EQ(Who("nameOf(cal.caller)"), "null"); // not on the stack
  EXPECT_EQ(Who("function f() { return (() => cal())(); } f()"), "<anon>"); // an arrow of sloppy code
  EXPECT_EQ(Who("var o = {m() { return cal(); }}; o.m()"), "m");
  EXPECT_EQ(Who("var o = {get g() { return cal(); }}; o.g"), "get g");
  EXPECT_EQ(Who("function* g() { yield cal(); } g().next().value"), "g");
  EXPECT_EQ(Who("function f() { return eval('cal()'); } f()"), "f");
  EXPECT_EQ(Who("function f() { return (0, eval)('cal()'); } f()"), "f");
  EXPECT_EQ(Who("eval('cal()')"), "null");
  EXPECT_EQ(Who("Function('return cal()')()"), "anonymous");
  EXPECT_EQ(Who("function C() { this.v = cal(); } new C().v"), "C");
  EXPECT_EQ(Who("function f() { return +{valueOf: function v() { return 1 }} && cal(); } f()"), "f");
  EXPECT_EQ(Who("var o = {valueOf: cal}; function plus() { return '' + +o; } plus()"), "NaN"); // the name is a string
  EXPECT_EQ(Who("var seen; var o = {toString() { seen = cal(); return ''; }}; function t() { `${o}`; return seen; } t()"),
      "toString");
}

TEST(Legacy, AStrictCallerIsNotRevealed) {
  EXPECT_EQ(Who("var s = function () { 'use strict'; return cal(); }; function o() { return s(); } o()"), "null");
  EXPECT_EQ(Who("class K { static s() { return cal(); } } function x() { return K.s(); } x()"), "null");
  EXPECT_EQ(Who("class K { constructor() { this.v = cal(); } } function x() { return new K().v; } x()"), "null");
  EXPECT_EQ(Who("class K { f = cal(); } function x() { return new K().f; } x()"), "null");
  EXPECT_EQ(Who("var r; class K { static { r = cal(); } } r"), "null");
  EXPECT_EQ(Who("var s = function () { 'use strict'; return (() => cal())(); }; function w() { return s(); } w()"), "null");
}

TEST(Legacy, ForwardersAreSeenThroughAndOtherBuiltinsAreNot) {
  EXPECT_EQ(Who("function ca() { return cal.call(null); } ca()"), "ca");
  EXPECT_EQ(Who("function ap() { return cal.apply(null, []); } ap()"), "ap");
  EXPECT_EQ(Who("function al() { return cal.apply(null, {length: 0}); } al()"), "al");
  EXPECT_EQ(Who("function ra() { return Reflect.apply(cal, null, []); } ra()"), "ra");
  EXPECT_EQ(Who("function cc() { return cal.call.call(cal); } cc()"), "cc");
  EXPECT_EQ(Who("function bd() { return cal.bind(null)(); } bd()"), "bd");
  EXPECT_EQ(Who("function px() { return new Proxy(cal, {})(); } px()"), "px");
  EXPECT_EQ(Who("function px2() { return new Proxy(cal, {apply: function trap(t) { return t(); }})(); } px2()"), "trap");
  const char * const hidden[] = {"Object.groupBy([1], cb)", "new Promise(cb)", "String({toString: cb})",
      "Number({valueOf: cb})", "Array.prototype.join.call({length: 1, get 0() { return {toString: cb}; }})",
      "Reflect.get(Object.defineProperty({}, 'a', {get: cb}), 'a')",
      "Object.assign({}, Object.defineProperty({}, 'a', {get: cb, enumerable: true}))",
      "Object.entries(Object.defineProperty({}, 'a', {get: cb, enumerable: true}))",
      "new Int8Array([{valueOf: cb}])",
      "new Int8Array({length: {valueOf: cb}})",
      "new Int8Array(new ArrayBuffer(8), {valueOf: cb})",
      "Int8Array.from([1], cb)",
      "new Int8Array(4).at({valueOf: cb})",
      "new Int8Array(4).set([{valueOf: cb}])",
      "new Int8Array(4).slice({valueOf: cb})",
      "new Int8Array(4).sort(cb)",
      "new Int8Array(4).forEach(cb)",
      "new Int8Array(4).map(cb)",
      "new Int8Array(4).reduce(cb)",
      "new Int8Array(4).filter(cb)",
      "new Int8Array(4).findLast(cb)",
      "new DataView(new ArrayBuffer(8)).setInt8(0, {valueOf: cb})",
      "new DataView(new ArrayBuffer(8)).getInt8({valueOf: cb})"};
  for (const char * call : hidden) {
    Machine m;
    EXPECT_EQ(Ev(m, std::string("var seen = 'unset'; function cb() { seen = cb.caller; return 0; } function f() { ") + call +
                    "; return seen === null ? 'null' : typeof seen; } f()"),
        "null")
        << call;
  }
  // What V8 writes in C++ has no frame there, so the caller is the function that called it.
  const char * const seen[] = {"new Error({toString: cb})", "Symbol({toString: cb})",
      "Array.prototype.push.call({length: {valueOf: cb}}, 1)",
      "Object.defineProperties({}, Object.defineProperty({}, 'a', {get: cb, enumerable: true}))",
      "new ArrayBuffer({valueOf: cb})",
      "new ArrayBuffer(8).slice({valueOf: cb})",
      "new ArrayBuffer(8, {maxByteLength: 8}).resize({valueOf: cb})",
      "new ArrayBuffer(8).transfer({valueOf: cb})",
      "new ArrayBuffer(8).transferToFixedLength({valueOf: cb})",
      "new Int8Array(4).copyWithin({valueOf: cb})",
      "new Int8Array(4).fill({valueOf: cb})",
      "new Int8Array(4).includes(9, {valueOf: cb})",
      "new Int8Array(4).indexOf(9, {valueOf: cb})",
      "new Int8Array(4).lastIndexOf(9, {valueOf: cb})",
      "new DataView(new ArrayBuffer(8), {valueOf: cb})",
      "Uint8Array.fromBase64('', Object.defineProperty({}, 'alphabet', {get: cb}))",
      "new Uint8Array(4).setFromBase64('', Object.defineProperty({}, 'alphabet', {get: cb}))",
      "new Uint8Array(4).toBase64(Object.defineProperty({}, 'alphabet', {get: cb}))"};
  for (const char * call : seen) {
    Machine m;
    EXPECT_EQ(Ev(m, std::string("var seen = 'unset'; function cb() { seen = cb.caller; return 0; } function f() { try { ") +
                    call + "; } catch (e) {} return seen.name; } f()"),
        "f")
        << call;
  }
  // The engine's own routines, which run for an operator or a proxy trap, are never named.
  EXPECT_EQ(Who("var seen; function get(t, k) { seen = nameOf(get.caller); return 1; } function p() { new Proxy({}, {get}).x; return seen; } p()"),
      "p");
  EXPECT_EQ(Who("var seen; var o = {[Symbol.hasInstance]: function h() { seen = nameOf(h.caller); return true; }};"
                " function i() { ({}) instanceof o; return seen; } i()"),
      "i");
}

TEST(Legacy, ATailCallOfStrictCodeHidesTheFrameBelow) {
  EXPECT_EQ(Who("function t() { 'use strict'; return cal(); } function v() { return t(); } v()"), "null");
  EXPECT_EQ(Who("function t() { 'use strict'; return cal.call(null); } function v() { return t(); } v()"), "null");
  EXPECT_EQ(Who("function t() { 'use strict'; return Reflect.apply(cal, null, []); } function v() { return t(); } v()"), "null");
  EXPECT_EQ(Who("function t1() { return cal(); } function t2() { return t1(); } t2()"), "t1"); // sloppy code keeps its frame
  // The frame the strict function left is not the only one that matters: a sloppy function below the callee stays.
  EXPECT_EQ(Who("function mid() { return cal(); } function t() { 'use strict'; return mid(); } function v() { return t(); } v()"),
      "mid");
}

TEST(Legacy, TheTopmostFrameAnswersForARecursion) {
  EXPECT_EQ(Who("function rec(n) { if (n === 0) return nameOf(rec.caller); return rec(n - 1); } function via() { return rec(3); } via()"),
      "rec");
  EXPECT_EQ(Who("function rec(n) { if (n === 0) return nameOf(rec.caller); return rec(n - 1); } rec(0)"), "null");
  EXPECT_EQ(Who("function A(n) { if (n === 0) return nameOf(A.caller); return B(n - 1); } function B(n) { return A(n); } A(1)"), "B");
}

TEST(Legacy, AsyncCallersAreSeenBeforeAndAfterAnAwait) {
  Machine m;
  EXPECT_EQ(Ev(m, std::string(kCal) +
                   "var log = []; async function af() { log.push(cal()); await 0; log.push(cal()); } af(); "
                   "Promise.resolve().then(cal).then(x => log.push(x)); globalThis.log = log; 'ok'"),
      "ok");
  EXPECT_EQ(Ev(m, "log.join()"), "af,af,null");
}

TEST(Legacy, AnotherRealmsFunctionNamesItsCaller) {
  Machine m;
  GLECMA_Handle other = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &other, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_set_current(m.w.agent, other, nullptr), GLECMA_OK);
  EXPECT_EQ(Ev(m, "function callee() { return callee.arguments; } globalThis.keep = callee; 'ok'"), "ok");
  GLECMA_Handle global = GLECMA_NO_HANDLE, key = name_key(m.w.agent, "keep");
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, other, &global, nullptr), GLECMA_OK);
  bool found = false;
  GLECMA_PropertyDescriptor d{};
  ASSERT_EQ(glecma_object_get_own_property(m.w.agent, global, key, &found, &d, nullptr), GLECMA_OK);
  ASSERT_TRUE(found);
  ASSERT_EQ(glecma_realm_set_current(m.w.agent, m.realm, nullptr), GLECMA_OK);
  GLECMA_Handle here = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &here, nullptr), GLECMA_OK);
  GLECMA_SetResult set{};
  ASSERT_EQ(glecma_object_set(m.w.agent, here, name_key(m.w.agent, "theirs"), d.value, here, &set, nullptr), GLECMA_OK);
  // The arguments object is of the callee's realm.
  EXPECT_EQ(Ev(m, "function local() { var a = theirs(1); return '' + (Object.getPrototypeOf(a) === Object.prototype) + a.length; } local()"),
      "false1");
  EXPECT_EQ(Ev(m, "function callee2() { return callee2.caller.name; } function from() { return callee2(); } from()"), "from");
}

TEST(Legacy, ArgumentsIsACopyOfTheTopmostFrames) {
  Machine m;
  EXPECT_EQ(Ev(m, "function a(x, y) { var g = a.arguments; return Object.prototype.toString.call(g) + g.length + g[0] + g[1] + g[2]; } a(1, 2, 3)"),
      "[object Arguments]3123");
  EXPECT_EQ(Ev(m, "function a(x, y) { return '' + a.arguments.length + a.arguments[1]; } a(1)"), "1undefined");
  EXPECT_EQ(Ev(m, "function a() { return Object.getOwnPropertyNames(a.arguments).join(); } a(1, 2)"), "0,1,length,callee");
  EXPECT_EQ(Ev(m, "function a(x) { var q = a.arguments; var d = Object.getOwnPropertyDescriptor(q, 'callee');"
                  " return '' + (d.value === a) + d.writable + d.enumerable + d.configurable; } a(1)"),
      "truetruefalsetrue");
  EXPECT_EQ(Ev(m, "function a() { var d = Object.getOwnPropertyDescriptor(a.arguments, Symbol.iterator); return '' + "
                  "(d.value === Array.prototype[Symbol.iterator]) + d.writable + d.enumerable + d.configurable; } a(1)"),
      "truetruefalsetrue");
  EXPECT_EQ(Ev(m, "function a() { var s = ''; for (var v of a.arguments) { s += v; } return s; } a(1, 2)"), "12");
  EXPECT_EQ(Ev(m, "function a() { return a.arguments === a.arguments; } a(1)"), "false");
  EXPECT_EQ(Ev(m, "function a(x) { return a.arguments === arguments; } a(1)"), "false");
  // No tie to the parameters in either direction.
  EXPECT_EQ(Ev(m, "function a(x) { var q = a.arguments; q[0] = 7; return '' + x + arguments[0] + a.arguments[0]; } a(1)"), "111");
  EXPECT_EQ(Ev(m, "function a(x) { var q = a.arguments; x = 5; return q[0]; } a(1)"), "1");
  // A parameter the frame holds reads as it is now; one an environment holds, as it was passed.
  EXPECT_EQ(Ev(m, "function a(x) { x = 9; return a.arguments[0]; } a(1)"), "9");
  EXPECT_EQ(Ev(m, "function a(x) { arguments[0] = 7; return '' + a.arguments[0] + x; } a(1)"), "17");
  EXPECT_EQ(Ev(m, "function a(x) { var k = () => x; x = 5; return a.arguments[0]; } a(1)"), "1");
  EXPECT_EQ(Ev(m, "function a(x) { x = 5; eval(''); return a.arguments[0]; } a(1)"), "1");
  // The same for a function declared under the parameter's name, which is stored where the parameter is.
  EXPECT_EQ(Ev(m, "function a(x) { function x() {} return typeof a.arguments[0]; } a(1)"), "function");
  EXPECT_EQ(Ev(m, "function a(x) { function x() {} return typeof a.arguments[0] + typeof arguments[0]; } a(1)"), "numberfunction");
  EXPECT_EQ(Ev(m, "function a(x) { function x() {} (() => x)(); return typeof a.arguments[0]; } a(1)"), "number");
  EXPECT_EQ(Ev(m, "function a(x) { function x() {} return typeof a.arguments[0] + a.arguments.length; } a()"), "undefined0");
  EXPECT_EQ(Ev(m, "function a(x, x) { function x() {} return typeof a.arguments[0] + typeof a.arguments[1]; } a(1, 2)"), "numberfunction");
  EXPECT_EQ(Ev(m, "function a(x, ...r) { return '' + a.arguments.length + a.arguments[2] + r.length; } a(1, 2, 3)"), "332");
  EXPECT_EQ(Ev(m, "function a(arguments) { return a.arguments.length; } a(1, 2)"), "2");
  EXPECT_EQ(Ev(m, "function a() { var arguments = 5; return a.arguments.length; } a(1)"), "1");
  EXPECT_EQ(Ev(m, "function a() { this.n = a.arguments.length; } new a(1, 2).n"), "2");
  EXPECT_EQ(Ev(m, "function a() { return a.arguments.length; } a.bind(null, 'a')('b')"), "2");
  EXPECT_EQ(Ev(m, "function a(x) { if (x > 0) { return a(x - 1) + '' + a.arguments[0]; } return a.arguments[0]; } a(2)"), "012");
  EXPECT_EQ(Ev(m, "function a(x) { return a.arguments; } a(1); '' + a.arguments"), "null");
  EXPECT_EQ(Ev(m, "function a() { function inner() { return a.arguments.length; } return inner(); } a(1, 2)"), "2");
  EXPECT_EQ(Ev(m, "function a() { throw 1; } try { a(1); } catch (e) {} '' + a.arguments + a.caller"), "nullnull");
}

TEST(Legacy, AHundredArguments) {
  Machine m;
  EXPECT_EQ(Ev(m, "function a(x) { var q = a.arguments, s = 0; for (var i = 0; i < q.length; i++) s += q[i]; return s; }"
                  " var l = []; for (var i = 0; i < 100; i++) l.push(i); a.apply(null, l)"),
      "4950");
}

namespace {

struct Every {
  uint64_t seen = 0;
};

void every_poll(GRCORE_Context *, void *, GRCORE_PollCall * call) {
  (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
}

const GRCORE_Key every_key = GRCORE_KEY_INIT("test pauser legacy", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr,
    every_poll, nullptr, nullptr, nullptr, nullptr);

} // namespace

TEST(Legacy, APausedAndResumedRunAnswersTheSame) {
  Machine m;
  Every e;
  GRCORE_RequestKind kind;
  GRCORE_Port * port = nullptr;
  ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
  ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &every_key, &kind), GRCORE_OK);
  ASSERT_EQ(grcore_context_port(m.w.ctx, &port), GRCORE_OK);
  ASSERT_EQ(grcore_context_register(m.w.ctx, &every_key, &e), GRCORE_OK);
  ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
  grcore_port_release(port);
  EXPECT_EQ(Eval(m, std::string(kCal) +
                    "function outer(a) { var s = ''; for (var i = 0; i < 3; i++) { s += cal() + outer.arguments[2]; } return s; }"
                    " outer(1, 2, 3);"),
      "outer3outer3outer3");
  EXPECT_GT(m.pauses, 0u);
}

// A frame a debugger restarts keeps the arguments past its parameters, whether the body writes a parameter (the list is
// rebuilt from the side stack's copy) or not (the slot is left as it is).
TEST(Legacy, ARestartedFrameStillHasItsExtraArguments) {
  for (const char * write : {"a = 9;", ""}) {
    Machine m;
    Every e;
    GRCORE_RequestKind kind;
    GRCORE_Port * port = nullptr;
    ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_sidestack_attach(m.w.agent, 1024, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &every_key, &kind), GRCORE_OK);
    ASSERT_EQ(grcore_context_port(m.w.ctx, &port), GRCORE_OK);
    ASSERT_EQ(grcore_context_register(m.w.ctx, &every_key, &e), GRCORE_OK);
    ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
    grcore_port_release(port);
    // Stop at every poll, and restart the function's frame once, after the loop has run a while.
    m.resume_pauses = false;
    Ran r = m.Run(std::string("var n = 0; function f(a) { n++; for (var i = 0; i < 9; i++) {} ") + write +
                  " return '' + f.arguments.length + f.arguments[2] + n; } f(1, 2, 3);");
    int inside = 0, restarts = 0;
    while (r.result == GRCORE_OK && r.outcome == GRCORE_OUTCOME_PAUSED) {
      GRCORE_Stack * stack = grcore_context_stack(m.w.ctx);
      if (grcore_stack_frame_count(stack) == 2 && ++inside == 6) {
        const GRCORE_FrameRef top = grcore_stack_top(stack);
        EXPECT_EQ(glecma_interp_restartable(m.w.agent, top), GLECMA_RESTART_OK) << write;
        EXPECT_EQ(glecma_interp_restart(m.w.agent, top, nullptr), GLECMA_OK) << write;
        restarts++;
      }
      r.result = grcore_resume(m.w.ctx, &r.outcome);
    }
    EXPECT_EQ(restarts, 1) << write;
    EXPECT_EQ(Machine::Describe(glecma_agent_root(m.w.agent, GLECMA_ROOT_RUN_RESULT)), "332") << write;
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
