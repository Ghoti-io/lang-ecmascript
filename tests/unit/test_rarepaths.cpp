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

// Behavior that few programs meet, each answered as the specification (the 17th edition) says: assignments and references
// through `with` and `eval`, the temporal dead zone, super calls with spread and in eval, the String exotic object's
// [[DefineOwnProperty]], declaration instantiation at its edges, and early errors.

#include "../script_machine.h"

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include <cstdlib>
#include <string>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value; // of String(the function's result), or the name of what it throws
};

// Each case is a function's body, so that its declarations are the function's, under the fast paths and the general
// ones.
template <size_t N>
void check_bodies(const Case (&cases)[N], const char * prelude = "", const WorldConfig & config = WorldConfig()) {
  for (bool general : {false, true}) {
    Machine m(config);
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, std::string(prelude) + ";0;");
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("var __r; try { __r = String((function () { ") + c.source + " })()); } catch (e) { __r = e.name; } __r;"), c.value)
          << c.source << (general ? " (general)" : "");
    }
  }
}

}  // namespace

TEST(RarePaths, EveryCompoundAssignment) {
  const Case cases[] = {
      {"var a = 10; a -= 3; return a;", "7"}, {"var a = 17; a %= 5; return a;", "2"}, {"var a = -17; a %= 5; return a;", "-2"},
      {"var a = 12; a &= 10; return a;", "8"}, {"var a = 12; a |= 3; return a;", "15"}, {"var a = 12; a ^= 10; return a;", "6"},
      {"var o = {p: 20}; o.p -= 5; return o.p;", "15"}, {"var a = [7]; a[0] %= 4; return a[0];", "3"},
      {"var o = {p: 12}; with (o) { p &= 10; p |= 1; p ^= 3; } return o.p;", "10"},
      {"var b = 12n; b &= 10n; b |= 1n; b ^= 2n; b -= 3n; b %= 5n; return b;", "3"},
      {"var a = 1; a -= {valueOf: function () { return 3; }}; return a;", "-2"},
  };
  check_bodies(cases);
}

// ToBoolean of each kind of value, as `with` asks of what @@unscopables holds (clause 9.1.1.2.1).
TEST(RarePaths, UnscopablesAreReadAsBooleans) {
  const Case cases[] = {
      {"return look('yes');", "outer"}, {"return look('');", "inner"}, {"return look(1n);", "outer"}, {"return look(0n);", "inner"},
      {"return look(-1);", "outer"}, {"return look(NaN);", "inner"}, {"return look(null);", "inner"}, {"return look(undefined);", "inner"},
      {"return look(false);", "inner"}, {"return look(true);", "outer"}, {"return look(Symbol());", "outer"}, {"return look({});", "outer"},
      {"var o = {v: 'inner', [Symbol.unscopables]: {get v() { return 'x'; }}}; var v = 'outer'; with (o) { return v; }", "outer"},
      {"var o = {v: 'inner', [Symbol.unscopables]: {get v() { throw new EvalError(); }}}; with (o) { return v; }", "EvalError"},
  };
  check_bodies(cases, "function look(u) { var x = 'outer'; var o = {x: 'inner', [Symbol.unscopables]: {x: u}}; with (o) { return x; } }");
}

// A `var` declaration inside `with` assigns to the object's property of the name, and declares in the function.
TEST(RarePaths, DeclarationsThroughWith) {
  const Case cases[] = {
      {"var o = {x: 1}; with (o) { var x = 2; } return [o.x, typeof x];", "2,undefined"},
      {"var o = {x: 1}; with (o) { var x; } return [o.x, typeof x];", "1,undefined"},
      {"var o = {a: 0, b: 0}; with (o) { var {a, b} = {a: 5, b: 6}; } return [o.a, o.b, typeof a];", "5,6,undefined"},
      {"var o = {a: 0, b: 0}; with (o) { var [a, b] = [3, 4]; } return [o.a, o.b];", "3,4"},
      {"var o = {k: 0}; with (o) { for (var k in {z: 1}) {} } return [o.k, typeof k];", "z,undefined"},
      {"var o = {k: 0}; with (o) { for (var k of [9]) {} } return [o.k, typeof k];", "9,undefined"},
      {"var o = {k: 0}; with (o) { for (var k = 3; false;) {} } return o.k;", "3"},
      {"var o = {f: 0}; with (o) { var f = function () {}; } return o.f.name;", "f"},
  };
  check_bodies(cases);
}

TEST(RarePaths, TryBlocksThatCannotThrowAndCatchPatterns) {
  const Case cases[] = {
      {"try {} catch (e) { return 'no'; } return 'after';", "after"},
      {"var r = 0; try {} finally { r = 1; } return r;", "1"},
      {"var r = 0; L: try {} catch (e) {} finally { r = 2; } return r;", "2"},
      {"try { throw {a: 1, b: [2, 3]}; } catch ({a, b: [c, d]}) { return a + c + d; }", "6"},
      {"try { throw [4, 5]; } catch ([x, y = 9, z = 9]) { return x + y + z; }", "18"},
      {"try {} catch ({a}) {} return 'none';", "none"},
      {"try { throw null; } catch ({a}) {} return 'none';", "TypeError"},
  };
  check_bodies(cases);
}

// A parenthesized optional chain keeps its this value (clause 13.3.6.1), and a direct eval keeps being one with spread.
TEST(RarePaths, OptionalCallsAndSpreadCalls) {
  const Case cases[] = {
      {"return (o?.m)() === o;", "true"}, {"return (o?.['m'])() === o;", "true"}, {"return (o?.m)(...[1, 2]) === o;", "true"},
      {"return o?.m(...[1, 2]) === o;", "true"}, {"return o.n(...[1, 2]);", "2"}, {"return o?.n?.(...[1, 2, 3]);", "3"},
      {"var u = null; (u?.m)();", "TypeError"}, {"var u = null; return (u?.m)?.();", "undefined"}, {"var u = null; return u?.m(...[1]);", "undefined"},
      {"return eval();", "undefined"}, {"return eval(...[]);", "undefined"}, {"return eval(...['1 + 2']);", "3"},
      {"var x = 'local'; return eval(...['x', 'ignored']);", "local"}, {"return eval(5);", "5"},
      {"var async = function () { return arguments.length; }; return async(...[1, 2]);", "2"},
      {"var async = function () { return [].join.call(arguments); }; return async(0, ...[1, 2], 3, ...[]);", "0,1,2,3"},
  };
  check_bodies(cases, "var x = 'global'; var o = {m: function () { return this; }, n: function () { return arguments.length; }};");
}

TEST(RarePaths, SuperCallsWithSpreadInEvalAndInArrows) {
  const Case cases[] = {
      {"class B extends A { constructor() { super(...[1, 2]); } } return new B().s;", "3"},
      {"class B extends A { constructor() { eval('super(3, 4)'); } } return new B().s;", "7"},
      {"class B extends A { constructor() { eval('super(...[3, 5])'); } } return new B().s;", "8"},
      {"class B extends A { constructor() { (() => super(...[5, 6]))(); } } return new B().s;", "11"},
      {"class B extends A { constructor() { eval('(() => super(7, 1))()'); } } return new B().s;", "8"},
      {"class B extends A { constructor() { (() => eval('super(4, 1)'))(); } } return new B().s;", "5"},
      {"class B extends A { constructor() { eval('super(1, 1)'); eval('super(2, 2)'); } } new B();", "ReferenceError"},
      {"class B extends A { constructor() { eval('this'); } } new B();", "ReferenceError"},
      {"class B extends A { constructor() { var t = eval('super(1, 1)'); return [t === this]; } } return new B();", "true"},
  };
  check_bodies(cases, "class A { constructor(a, b) { this.s = a + b; } }");
}

// The binding of a function expression's own name is immutable: assigning to it does nothing in sloppy code and throws
// in strict code (clause 10.2.11); any other declaration of the name shadows it.
TEST(RarePaths, AFunctionExpressionsOwnName) {
  const Case cases[] = {
      {"return (function f() { f = 1; return typeof f; })();", "function"},
      {"return (function f() { 'use strict'; f = 1; })();", "TypeError"},
      {"return (function f() { return eval('f = 1; typeof f'); })();", "function"},
      {"return (function f() { 'use strict'; return eval('f = 1'); })();", "TypeError"},
      {"return (function f() { return (() => { f = 1; return typeof f; })(); })();", "function"},
      {"return (function f() { let f = 1; return f; })();", "1"},
      {"return (function f() { var f; return typeof f; })();", "undefined"},
      {"return (function f() { { function f() { return 1; } } return f(); })();", "1"},
      {"return typeof (function f() { return () => f; })()();", "function"},
  };
  check_bodies(cases);
}

TEST(RarePaths, TheTemporalDeadZoneAndConstants) {
  const Case cases[] = {
      {"{ x = 1; let x; }", "ReferenceError"}, {"{ c = 2; const c = 1; }", "ReferenceError"}, {"x = 1; let x;", "ReferenceError"},
      {"var f = () => c; c = 2; const c = 1;", "ReferenceError"}, {"const k = 1; k = 2;", "TypeError"}, {"const k = 1; (() => { k = 2; })();", "TypeError"},
      {"var g = () => k; g(); const k = 1;", "ReferenceError"}, {"const k = 1; eval('k = 2');", "TypeError"},
      {"eval('t = 1'); let t;", "ReferenceError"}, {"(() => { t = 1; })(); let t;", "ReferenceError"},
      {"class C { static m() { C = 1; } } C.m();", "TypeError"}, {"const k = 1; [k] = [2];", "TypeError"},
      {"[z] = [2]; let z;", "ReferenceError"}, {"z += 1; let z;", "ReferenceError"}, {"var h = () => { z++; }; h(); let z;", "ReferenceError"},
      {"const k = 1; return eval('typeof k');", "number"},
  };
  check_bodies(cases);
}

TEST(RarePaths, DeleteAndVoid) {
  const Case cases[] = {
      {"var v = 1; return [delete v, v];", "false,1"}, {"let w = 1; return (() => delete w)();", "false"},
      {"var n = 0; return [void n++, n];", ",1"}, {"return [delete 'ab'.length, delete 'ab'.x, delete (5).x, delete 'ab'[0], delete 'ab'[9]];", "false,true,true,false,true"},
      {"'use strict'; delete 'ab'.length;", "TypeError"}, {"delete null.x;", "TypeError"}, {"delete undefined.x;", "TypeError"}, {"delete null[0];", "TypeError"},
      {"class C extends Object { m() { delete super.x; } } new C().m();", "ReferenceError"},
      // The computed key is evaluated before the ReferenceError.
      {"var log = ''; class C extends Object { m() { delete super[(log += 'k', 'x')]; } } try { new C().m(); } catch (e) { log += e.name; } return log;", "kReferenceError"},
      {"class C extends Object { constructor() { delete super.x; } } new C();", "ReferenceError"},
  };
  check_bodies(cases);
}

TEST(RarePaths, ParametersHoldingExpressionsAndTheirVars) {
  const Case cases[] = {
      {"var k = 'x'; function f({[k]: a}) { return a; } return f({x: 4});", "4"},
      {"function f(...[a, b]) { return a + b; } return f(1, 2);", "3"},
      {"function f(...[a, ...r]) { return r.length; } return f(1, 2, 3);", "2"},
      {"function f(...{length}) { return length; } return f(1, 2, 3);", "3"},
      // A var of a parameter's name begins with the parameter's value, apart from what the parameter expressions see.
      {"function f(a, g = () => a) { var a = 2; return [g(), a]; } return f(1);", "1,2"},
      {"function f(x = 0) { var arguments; return typeof arguments; } return f();", "object"},
      {"function f(x = arguments.length) { var arguments = 5; return x + arguments; } return f();", "5"},
      // Annex B.3.2: no var binding for a block's function where a `var` of its name would be an error, or for a
      // parameter's name.
      {"function g(f = 0) { { function f() {} } return f; } return g();", "0"},
      {"function g(a = 1) { { function f() {} } return typeof f; } return g();", "function"},
      {"function g() { { function arguments() {} } return typeof arguments; } return g();", "object"},
      {"function g(x = 0) { { function arguments() {} } return typeof arguments; } return g();", "object"},
      {"try { throw []; } catch ([f]) { { function f() {} } } return typeof f;", "undefined"},
      {"try { throw 0; } catch (f) { { function f() {} } } return typeof f;", "function"},
      {"{ let f; { function f() {} } } return typeof f;", "undefined"},
      {"a: b: for (;;) { break a; } return 'left';", "left"},
      {"var n = 0; a: b: c: d: e: f: g: h: i: j: for (var i = 0; i < 3; i++) { n++; continue j; } return n;", "3"},
  };
  check_bodies(cases);
}

TEST(RarePaths, TaggedTemplatesWithAnInvalidEscape) {
  const Case cases[] = {
      {"return t`\\u{`[0];", "undefined"}, {"return t`\\01`.raw[0];", "\\01"}, {"var s = t`a${1}\\x`; return [s[0], s[1], s.raw[1]];", "a,,\\x"},
  };
  check_bodies(cases, "function t(s) { return s; }");
}

// Source text is given back as written, a character outside the Basic Multilingual Plane as its two code units.
TEST(RarePaths, FunctionTextBeyondTheBasicPlane) {
  const Case cases[] = {
      {"return (function () { return '\xF0\x9F\x98\x80'; }).toString().length;", "28"},
      {"return (function () { return '\xF0\x9F\x98\x80'; }).toString().codePointAt(22);", "128512"},
      {"return Function('return \"\xF0\x9F\x98\x80\"').toString().includes('\\ud83d\\ude00');", "true"},
      {"return Function('a\xF0\x90\x90\x80', 'return 1').toString().includes('a\\ud801\\udc00');", "true"},
  };
  check_bodies(cases);
}

// Clause 10.4.3: an index of a String object is a non-writable, enumerable, non-configurable data property, and a
// definition of it succeeds exactly when it would change nothing (IsCompatiblePropertyDescriptor).
TEST(RarePaths, DefiningAStringObjectsIndex) {
  const Case cases[] = {
      {"return def({});", "true"}, {"return def({value: 'a'});", "true"}, {"return def({value: 'b'});", "false"}, {"return def({value: 'ab'});", "false"},
      {"return def({value: 1});", "false"}, {"return def({writable: false});", "true"}, {"return def({writable: true});", "false"},
      {"return def({enumerable: true});", "true"}, {"return def({enumerable: false});", "false"}, {"return def({configurable: false});", "true"},
      {"return def({configurable: true});", "false"}, {"return def({get: function () {}});", "false"}, {"return def({set: undefined});", "false"},
      {"return def({value: 'a', writable: false, enumerable: true, configurable: false});", "true"},
      {"Object.defineProperty(new String('ab'), 0, {value: 'z'});", "TypeError"},
      {"var s = new String('ab'); Object.defineProperty(s, 1, {value: 'b'}); return s[1];", "b"},
      {"var s = new String('ab'); return [Reflect.defineProperty(s, 2, {value: 'z'}), s[2], s.length];", "true,z,2"},
  };
  check_bodies(cases, "function def(d) { return Reflect.defineProperty(new String('ab'), '0', d); }");
}

// Sloppy eval's own variables, and the other names that are resolved as the program runs.
TEST(RarePaths, DeclarationsInEval) {
  const Case cases[] = {
      {"return eval('var q = 1; q');", "1"}, {"return eval('var q; q = 2; q');", "2"}, {"eval('var q; q ?\?= 3'); return q;", "3"},
      {"return eval('var q = 1; q += 4; q++; [q, typeof q]');", "6,number"}, {"eval('for (var k in {a: 1}) {}'); return k;", "a"},
      {"eval('for (var k = 5 in {}) {}'); return k;", "5"}, {"var o = {k: 0}; with (o) { for (var k = 5 in {}) {} } return o.k;", "5"},
      {"eval('for (var k of [7]) {}'); return k;", "7"}, {"eval('var [a, b] = [1, 2]'); return a + b;", "3"},
      {"eval('var f = function () {}'); return f.name;", "f"}, {"return eval('{ function f() { return 1; } } typeof f + f()');", "function1"},
      {"return eval('function f() { return 2; } f = f(); f');", "2"}, {"return eval('var q = 1; (() => q)()');", "1"},
      {"var o = {m: function () { return this === o; }, n: function () { return arguments.length; }}; with (o) { return [m(...[1]), n(...[1, 2, 3])]; }", "true,3"},
      {"var k = 'x'; var f = ({[k]: a}) => eval('var v = a; v'); return f({x: 6});", "6"},
      {"var k = 'x'; var f = ([{[k]: a}]) => eval('a'); return f([{x: 7}]);", "7"},
  };
  check_bodies(cases);
}

// A destructuring assignment's value is its right side, even when the pattern writes the variable that holds it; and a
// generator closed while a target of the pattern is being evaluated closes the iterator (clause 13.15.5).
TEST(RarePaths, DestructuringAssignments) {
  const Case cases[] = {
      {"var a, b = [1, 2]; var r = ([a, b] = b); return [a, b, r.length];", "1,2,2"},
      {"var x, y = {x: 3, y: 4}; var r = ({x, y} = y); return [x, y, r.x];", "3,4,3"},
      {"var closed = 0; var it = {[Symbol.iterator]() { return this; }, next() { return {value: 1, done: false}; }, return() { closed++; return {}; }};"
       " function* g() { var a; [a = yield] = {[Symbol.iterator]() { return it; }}; return 'end'; }"
       " var i = g(); i.next(); var last = i.return(9); return [last.value, last.done, closed];", "9,true,1"},
      {"var closed = 0; var it = {[Symbol.iterator]() { return this; }, next() { return {value: undefined, done: false}; }, return() { closed++; return {}; }};"
       " function* g() { var a = {}; [a[yield]] = it; return a.k; }"
       " var i = g(); i.next(); var last = i.next('k'); return [last.done, closed];", "true,1"},
      {"var closed = 0; var it = {[Symbol.iterator]() { return this; }, next() { return {done: true}; }, return() { closed++; return {}; }};"
       " function* g() { var a; [a = yield] = it; return 'end'; }"
       " var i = g(); i.next(); var last = i.return(8); return [last.value, last.done, closed];", "8,true,0"},
      {"var x; for (x of [1, 2]) {} return x;", "2"}, {"for (const c of []) {} return 'none';", "none"},
  };
  check_bodies(cases);
}

// NamedEvaluation of a class field's anonymous function (clause 15.7.10), and static private accessors.
TEST(RarePaths, ClassFieldsNameTheirFunctions) {
  const Case cases[] = {
      {"class C { a = function () {}; 'b c' = class {}; 1 = () => 0; ['d' + 'e'] = class {}; } var c = new C(); return [c.a.name, c['b c'].name, c[1].name, c.de.name];",
       "a,b c,1,de"},
      {"class C { #f = () => 0; #g = class {}; names() { return [this.#f.name, this.#g.name]; } } return new C().names();", "#f,#g"},
      {"class C { static s = function () {}; static #t = class {}; static t() { return this.#t.name; } } return [C.s.name, C.t()];", "s,#t"},
      {"class C { x = class Inner { y = () => 1; }; } return [new C().x.name, new (new C().x)().y.name];", "Inner,y"},
      {"class C { static #v = 0; static get #x() { return this.#v; } static set #x(n) { this.#v = n + 1; } static run() { this.#x = 2; return this.#x; } } return C.run();", "3"},
      {"class C { static #m() { return 'm'; } static run() { return this.#m(); } } return C.run();", "m"},
  };
  check_bodies(cases);
}

// GetFunctionRealm of a proxy revoked while its prototype was read (clause 10.1.14 step 4.a).
TEST(RarePaths, ConstructingForANewTargetRevokedMeanwhile) {
  const Case cases[] = {
      {"var r = Proxy.revocable(function () {}, {get: function () { r.revoke(); return 1; }}); Reflect.construct(function F() {}, [], r.proxy);", "TypeError"},
      {"var r = Proxy.revocable(function () {}, {get: function () { r.revoke(); return 1; }}); Reflect.construct(class {}, [], r.proxy);", "TypeError"},
  };
  check_bodies(cases);
}

TEST(RarePaths, BigIntsAgainstOtherPrimitives) {
  const Case cases[] = {
      {"return [1n < 'abc', 1n > 'abc', 'abc' <= 1n, 1n == 'abc'];", "false,false,false,false"},
      {"return [2 < 3n, 4 > 3n, 3 <= 3n, 2 >= 3n, '2' < 3n];", "true,true,true,false,true"},
      {"return [1n == Symbol(), 1n != null, 1n == undefined, Object(2n) == 2n, 2n == Object(3n)];", "false,true,false,true,false"},
      {"1n < Symbol();", "TypeError"}, {"Symbol() > 1n;", "TypeError"}, {"1n + Symbol();", "TypeError"}, {"Symbol() * 1n;", "TypeError"},
      {"1n >>> 1n;", "TypeError"}, {"var a = 5n; a >>>= 1n;", "TypeError"},
  };
  check_bodies(cases);
}

// GlobalDeclarationInstantiation (clause 16.1.7): what a script may not declare over what is already there.
TEST(RarePaths, GlobalDeclarationsOverWhatIsThere) {
  for (bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    auto thrown = [&](const char * source) {
      const Ran r = m.Run(source);
      GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
      if (r.result != GRCORE_ERR_GUEST || !glecma_error_kind(m.w.agent, r.thrown, &kind)) {
        return std::string("no error: ") + source;
      }
      return std::string(kind == GLECMA_ERROR_SYNTAX ? "SyntaxError" : kind == GLECMA_ERROR_TYPE ? "TypeError" : "another error");
    };
    Eval(m, "let taken = 1; Object.defineProperty(globalThis, 'fixed', {value: 1, configurable: false}); 0;");
    EXPECT_EQ(thrown("var taken;"), "SyntaxError");
    EXPECT_EQ(thrown("function taken() {}"), "SyntaxError");
    EXPECT_EQ(thrown("let taken;"), "SyntaxError");
    EXPECT_EQ(thrown("let fixed;"), "SyntaxError");
    EXPECT_EQ(thrown("function fixed() {}"), "TypeError");
    EXPECT_EQ(Eval(m, "var fixed; fixed;"), "1");
    Eval(m, "Object.preventExtensions(globalThis); 0;");
    EXPECT_EQ(thrown("function fresh() {}"), "TypeError");
    EXPECT_EQ(thrown("var fresh;"), "TypeError");
    // Nothing of a refused script was declared.
    EXPECT_EQ(Eval(m, "typeof fresh + typeof taken;"), "undefinednumber");
    // Lexical declarations need no property, so they are made.
    EXPECT_EQ(Eval(m, "let later = 2; const fixture = 3; class Kept {} later + fixture + typeof Kept;"), "5function");
  }
}

// Early errors, each refused with a SyntaxError, beside a source that differs by what the rule is about.
TEST(RarePaths, EarlyErrors) {
  const char * const refused[] = {
      "x = /abc", "`abc${1}", "(a, b,)", "(...a)", "()", "(a b)", "async({a = 1})", "async (a)\n=> 1", "new.foo", "import.foo", "import;", "new super()",
      "new () => 1", "class C { #x; m() { #x + 1; } }", "a ?? b || c", "a && b ?? c", "function* g() { yield* }", "var x = ({a = 1}) = 1",
      "var [...a,] = b", "var {...a, b} = c", "var {1} = x", "var {[a]} = x", "'use strict'; var {yield} = x", "let {let} = x", "const {let} = x",
      "[{a = 1}.x] = y", "[{a = 1}.x = 2] = y", "[({a = 1})] = y", "({a: 1} = y)", "({1} = y)", "({if} = y)", "({[a]} = y)", "function f({1}) {}", "for ({a = 1};;) {}", "for ({a = 1}.x in y) {}",
      "for await (;;) {}", "async function f() { for await (;;) {} }", "switch (1) { case 1:", "'use strict'; yield: 1;", "async function f() { await: 1; }",
      "'use strict'; { function f() {} function f() {} }", "{ function* f() {} function f() {} }", "{ async function f() {} function f() {} }",
      "async await => 1", "function* g() { async yield => 1 }",
      "x = /", "x = /=", "`a${b}c${d}", "async (await) => 1", "(...a, b) => 1", "(...a b) => 1", "var y = import;", "f(import + 1)",
      "({m() { new super(); }})", "new (a) => 1", "new a => 1", "[a] += 1", "({a} += 1)", "[a] ||= 1", "var {'a'} = b", "let {[a]} = b",
      "for ({a = 1}.b = 1, {c = 2};;) {}", "for ({a = 1};;) {}", "function* g() { a: for (;;) { break yield; } }",
      "function* g() { a: for (;;) { continue yield; } }", "{ function f() {} async function f() {} }",
      "switch (x) { case 0: function f() {} case 1: function* f() {} }",
  };
  for (const char * source : refused) {
    EXPECT_EQ(Parse(source).result, GLECMA_ERR_SYNTAX) << source;
  }
  EXPECT_EQ(Parse("var {if} = x").result, GLECMA_ERR_SYNTAX);
  EXPECT_EQ(Parse("'use strict'; var {eval} = x").result, GLECMA_ERR_SYNTAX);
  EXPECT_EQ(Parse("class C { static { var {arguments} = x; } }").result, GLECMA_ERR_SYNTAX);
  const char * const accepted[] = {
      "x = /abc/", "`abc${1}`", "(a, b)", "(...a) => 1", "var {a} = x", "var {let: a} = x", "[{a: 1}.x = 2] = y", "({a: b} = y)",
      "for ({a = 1} in y) {}", "for ({a = 1} of y) {}", "{ function f() {} function f() {} }", "function g() { new.target; }", "yield: 1;", "await: 1;",
  };
  for (const char * source : accepted) {
    EXPECT_EQ(Parse(source).result, GLECMA_OK) << source;
  }
  // The same for the text a Function is made from (clause 20.2.1.1.1): each part is parsed on its own.
  check_bodies({
      {"return Function('a', '} {');", "SyntaxError"},
      {"return Function('a', '}); ({');", "SyntaxError"},
      {"return Function('a) {', '');", "SyntaxError"},
      {"return Function('/*', '*/) {');", "SyntaxError"},
      {"return Function('a', 'return a')(5);", "5"},
  });
}

// JSON.stringify (clause 25.5.2) of plain values on both sides of the sizes at which the text is no longer written at
// once: long, deep, with a long gap, and with a prototype chain to look for toJSON on. The expected texts are built here.
TEST(RarePaths, StringifyingPlainValuesOfEverySize) {
  // A collection at every GC point makes an array's cost grow with the square of its length, and the longest ones then
  // take hours: a torture run stops the arrays at 2048 elements and keeps every size of the strings.
  const bool tortured = std::getenv("GRHEAP_TORTURE") != nullptr || std::getenv("GRHEAP_MARK_TORTURE") != nullptr;
  const std::string sizes = std::string("var SIZES = [1, 10, 100, 1000, 2000, 2047, 2048, 4095, 4096, 5000, 20000], ARRAYS = ")
      + (tortured ? "2048" : "20000");
  const Case cases[] = {
      {"var bad = [];"
       "for (var n of SIZES) {"
       "  if (n <= ARRAYS) {"
       "  var a = [], e = []; for (var i = 0; i < n; i++) { a.push(1); e.push('1'); }"
       "  if (JSON.stringify(a) !== '[' + e.join(',') + ']') bad.push('array ' + n);"
       "  if (JSON.stringify(a, null, 1) !== '[\\n ' + e.join(',\\n ') + '\\n]') bad.push('indented ' + n);"
       "  }"
       "  var s = 'x'.repeat(n);"
       "  if (JSON.stringify(s) !== '\"' + s + '\"') bad.push('string ' + n);"
       "  if (JSON.stringify([s, s]) !== '[\"' + s + '\",\"' + s + '\"]') bad.push('two strings ' + n);"
       "  var o = {}; o[s] = s;"
       "  if (JSON.stringify(o) !== '{\"' + s + '\":\"' + s + '\"}') bad.push('key ' + n);"
       "  var u = '\\ud800'.repeat(n);"
       "  if (JSON.stringify(u) !== '\"' + '\\\\ud800'.repeat(n) + '\"') bad.push('lone ' + n);"
       "} return bad.join();", ""},
      {"var bad = [];"
       "for (var d of [1, 10, 63, 64, 65, 200]) {"
       "  var v = 0; for (var i = 0; i < d; i++) v = [v];"
       "  if (JSON.stringify(v) !== '['.repeat(d) + '0' + ']'.repeat(d)) bad.push('deep ' + d);"
       "  var w = 0; for (var i = 0; i < d; i++) w = {k: w};"
       "  if (JSON.stringify(w) !== '{\"k\":'.repeat(d) + '0' + '}'.repeat(d)) bad.push('deep object ' + d);"
       "} return bad.join();", ""},
      // The gap is the first ten units of the third argument.
      {"var g = '\"\\u00e9\\u0100-longer than ten', t = g.slice(0, 10);"
       "return JSON.stringify({a: [1, {b: 2}]}, null, g) === ['{', t + '\"a\": [', t + t + '1,', t + t + '{', t + t + t + '\"b\": 2', t + t + '}',"
       " t + ']', '}'].join('\\n');", "true"},
      {"var p = {}; for (var i = 0; i < 6; i++) p = Object.create(p); var o = Object.create(p); o.x = 1; return JSON.stringify([o]);", "[{\"x\":1}]"},
      {"var p = {toJSON() { return 'seen'; }}; for (var i = 0; i < 6; i++) p = Object.create(p); return JSON.stringify([p]);", "[\"seen\"]"},
      {"return JSON.stringify([[1, 2], [], {}, [{}]], null, 2);", "[\n  [\n    1,\n    2\n  ],\n  [],\n  {},\n  [\n    {}\n  ]\n]"},
  };
  check_bodies(cases, sizes.c_str());
}

// Caps a program can reach: each is a RangeError, and a result exactly at a cap is answered. The String cap is the
// agent's option, set low here.
TEST(RarePaths, ResultsPastTheCapsAreRangeErrors) {
  check_bodies({
      {"return 2n ** -1n;", "RangeError"},
      {"return 1n << (1n << 62n);", "RangeError"},
      {"return 2n ** (1n << 40n);", "RangeError"},
      {"return BigInt.asUintN(2 ** 52, -1n);", "RangeError"},
  });
  WorldConfig config;
  config.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_STRING_UNITS, 4096), GLECMA_OK); };
  Machine m(config);
  const struct {
    const char * source;
    const char * value;
  } rows[] = {
      {"'a'.repeat(64).replaceAll('a', 'x'.repeat(64)).length", "4096"},
      {"'a'.repeat(65).replaceAll('a', 'x'.repeat(64))", "RangeError"},
      {"'a'.repeat(65).replace(/a/g, 'x'.repeat(64))", "RangeError"},
      {"String.raw({raw: Array(65).fill('x'.repeat(64))})", "RangeError"},
      {"RegExp.escape(' '.repeat(1025))", "RangeError"},
      {"(1n << 20000n).toString(2)", "RangeError"},
  };
  for (const auto & row : rows) {
    EXPECT_EQ(Eval(m, std::string("var __r; try { __r = String(") + row.source + "); } catch (e) { __r = e.name; } __r;"), row.value) << row.source;
  }
}

// isWellFormed and toWellFormed (clauses 22.1.3.10 and 22.1.3.31) over pairs and surrogates that have none.
TEST(RarePaths, WellFormednessOfPairsAndLoneSurrogates) {
  check_bodies({
      {"return ['', 'a', '\\u0100', '\\ud83d\\ude00', 'a\\ud83d\\ude00b', '\\ud800', 'a\\udc00', '\\udc00\\ud800', '\\ud800a', '\\ud83d\\ude00\\ud800']"
       ".map(s => s.isWellFormed()).join();", "true,true,true,true,true,false,false,false,false,false"},
      {"return escape('\\ud83d\\ude00\\udc00x\\ud800'.toWellFormed());", "%uD83D%uDE00%uFFFDx%uFFFD"},
      {"var s = '\\ud83d\\ude00'.repeat(100000); return [s.isWellFormed(), (s + '\\ud800').isWellFormed(), (s + '\\ud800').toWellFormed().length];",
       "true,false,200001"},
  });
}

// ToBoolean of a BigInt, strict equality of values of one type, and the operators' TypeErrors (clauses 7.1.2, 7.2.14,
// 13.10.1, 14.11.2 and 13.3.7.1).
TEST(RarePaths, TruthinessEqualityAndOperandsOfTheWrongType) {
  check_bodies({
      {"var r = []; for (var v of [0n, 1n, -1n, 1n << 70n]) { r.push(v ? 1 : 0, !v); if (v) r.push('t'); while (v) { r.push('w'); break; } } return r.join();",
       "0,true,1,false,t,w,1,false,t,w,1,false,t,w"},
      {"var a = {}, b = {}; var s = Symbol(); return [a === a, a === b, a !== b, s === s, 1n === 1n, 1n === 2n, (1n << 70n) === (1n << 70n),"
       " null === null, undefined === null, true === true, true === 1].join();", "true,false,true,true,true,false,true,true,false,true,false"},
      {"return 'a' in 1;", "TypeError"},
      {"return 0 in 'abc';", "TypeError"},
      {"with (null) {} return 1;", "TypeError"},
      {"with (void 0) {} return 1;", "TypeError"},
      {"class A { #x; static has(o) { return #x in o; } } return A.has(1);", "TypeError"},
      {"class A { #x = 1; static get(o) { return o.#x; } } return A.get(1);", "TypeError"},
      {"class A {} var n = 0; class B extends A { constructor() { super(); try { super(); } catch (e) { n = e.name; } } } new B(); return n;",
       "ReferenceError"},
  });
}

// Private names of every length (clause 6.2.12): a name longer than the compiler's small buffer is the same name at its
// declaration and its uses, and differs from one that shares its start.
TEST(RarePaths, LongPrivateNames) {
  check_bodies({
      {"var n = 'p'.repeat(200);"
       "var C = eval('(class { #' + n + 'a = 1; #' + n + 'b = 2; get() { return this.#' + n + 'a + 10 * this.#' + n + 'b; }'"
       " + ' static has(o) { return #' + n + 'a in o; } })');"
       "return [new C().get(), C.has(new C()), C.has({})].join();", "21,true,false"},
  });
}

// Date getters down to the millisecond (clause 21.4.4), and accessors that are not functions (clause 10.1.6.3 by way of
// 6.2.6.5 ToPropertyDescriptor).
TEST(RarePaths, MillisecondsAndAccessorsThatAreNoFunctions) {
  check_bodies({
      {"var d = new Date(1234567890123); return [d.getMilliseconds(), d.getUTCMilliseconds()].join();", "123,123"},
      {"var d = new Date(-1); return [d.getMilliseconds(), d.getUTCMilliseconds()].join();", "999,999"},
      {"return new Date(NaN).getMilliseconds();", "NaN"},
      {"return Object.defineProperty({}, 'a', {set: 1});", "TypeError"},
      {"return Object.defineProperty([], 0, {get: 1});", "TypeError"},
      {"return Reflect.defineProperty(new Proxy({}, {}), 'a', {set: {}});", "TypeError"},
  });
}

// Depth a program can reach through generators and JSON text, lengths that are no array length, and times past the range
// of a time value (clauses 27.5.3.3, 25.5.1, 10.4.2.4 and 21.4.1.31).
TEST(RarePaths, DepthLengthsAndTimesPastTheirRanges) {
  // The first case recurses to the depth cap. A collection at every GC point traces every frame below it, so under
  // torture the cost grows with the square of the depth, hours at the default: the cap is brought near there.
  const bool tortured = std::getenv("GRHEAP_TORTURE") != nullptr || std::getenv("GRHEAP_MARK_TORTURE") != nullptr;
  WorldConfig config;
  if (tortured) {
    config.engine_options = [](GRCORE_Options * o) { EXPECT_EQ(glecma_options_set(o, GLECMA_OPTION_CALL_DEPTH, 200), GLECMA_OK); };
  }
  const Case cases[] = {
      {"var r = function (n) { var g = (function* () { r(n + 1); })(); g.next(); }; return r(0);", "RangeError"},
      {"var a = []; a.length = -1; return a.length;", "RangeError"},
      {"var a = []; Object.defineProperty(a, 'length', {value: -4294967295}); return a.length;", "RangeError"},
      {"return [new Date(1e9, 0).getTime(), Date.UTC(275760, 8, 14), new Date(275760, 8, 14).getTime(), Date.UTC(275760, 8, 13)].join();",
       "NaN,NaN,NaN,8640000000000000"},
  };
  check_bodies(cases, "", config);
}

// What a delegated operation answers, judged where the instruction goes on: GetMethod of what is not callable (clause
// 7.3.11), a strict super assignment that is refused (6.2.5.6), a derived constructor's result (10.2.2), and what a
// direct or indirect eval at the top level declares (19.2.1.3).
TEST(RarePaths, AnswersJudgedAfterADelegatedStep) {
  check_bodies({
      {"var o = {get [Symbol.iterator]() { return 1; }}; for (var x of o) {}", "TypeError"},
      {"var o = {get [Symbol.iterator]() { return null; }}; var [a] = o;", "TypeError"},
      {"class A {} class B extends A { m() { Object.freeze(this); super.x = 1; } } new B().m();", "TypeError"},
      {"class A { set x(v) {} } class B extends A { m() { super.x = 1; return 'set'; } } return new B().m();", "set"},
      {"class A {} class B extends A { constructor() { super(); return 1; } } new B();", "TypeError"},
      {"class A {} class B extends A { constructor() { return; } } new B();", "ReferenceError"},
      {"(0, eval)('var rareVar = 1; function rareFn() {} { function rareAnnex() {} }'); return [rareVar, typeof rareFn, typeof rareAnnex].join();",
       "1,function,function"},
      {"eval('var rareDirect = 2; { function rareBlock() {} }'); return [rareDirect, typeof rareBlock].join();", "2,function"},
  });
  // At the top level of a script, where eval's variables are the global object's.
  Machine m;
  EXPECT_EQ(Eval(m, "eval('var topVar = 1; function topFn() {} { function topAnnex() {} }'); [topVar, typeof topFn, typeof topAnnex,"
      " Object.getOwnPropertyDescriptor(globalThis, 'topVar').configurable].join();"), "1,function,function,true");
  EXPECT_EQ(Eval(m, "let lexical = 1; var r; try { eval('var lexical'); r = 'declared'; } catch (e) { r = e.name; } r;"), "SyntaxError");
}

// A large BigInt operation whose result is far smaller than the room it was computed in (clauses 6.1.6.2).
TEST(RarePaths, SmallResultsOfLargeBigIntOperations) {
  check_bodies({
      {"var a = 1n << 10000n, b = a - 7n; return [a - b, a + -b, a % b, -a + b, a ^ (a + 5n), (a + 3n) & 3n, (-a) / (-b)].join();",
       "7,7,7,-7,5,3,1"},
  });
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
