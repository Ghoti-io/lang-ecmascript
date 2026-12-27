//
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

// Clause 17.1, "Forbidden Extensions": the checklist of what an implementation
// must not do, one test or more for each item of the clause: the grammar side
// first, then the items that concern function objects, arguments objects and
// built-ins, which are run.
// Each test names the item of the clause it checks, and states the
// control: the extension that is allowed where the clause allows it, so that a
// refusal is shown to come from the rule and not from a parser that refuses
// everything.

#include <gtest/gtest.h>

#include "../parse_test_support.h"
#include "../script_machine.h"

using glecma_test::Eval;
using glecma_test::Machine;
using glecma_test::Parse;

namespace {

bool Accepts(const std::string & source, bool strict, uint32_t goal = GLECMA_PARSE_SCRIPT) {
  return glecma_test::ParseAs(source, goal, strict).result == GLECMA_OK;
}

void ExpectRefused(const std::string & source, bool strict, uint32_t goal = GLECMA_PARSE_SCRIPT) {
  auto parsed = glecma_test::ParseAs(source, goal, strict);
  EXPECT_EQ(parsed.result, GLECMA_ERR_SYNTAX)
      << source << (strict ? " [strict]" : " [sloppy]");
}

}  // namespace

// Item: the RegExp pattern grammars must not recognize a letter as an
// IdentityEscape when UnicodeMode is present. (Annex B's grammar, without it,
// does; clause B.1.2.)
TEST(ForbiddenExtensions, ALetterIsNoIdentityEscapeInUnicodeMode) {
  for (const char * letter : {"a", "A", "z", "Z", "e", "m", "q"}) {
    std::string pattern = std::string("/\\") + letter;
    EXPECT_FALSE(Accepts(pattern + "/u;", false)) << letter;
    EXPECT_FALSE(Accepts(pattern + "/v;", false)) << letter;
    EXPECT_FALSE(Accepts("/[" + pattern.substr(1) + "]/u;", false)) << letter;
  }
  // The control: the same escapes are Annex B's in a pattern without the flag, and a
  // punctuator is an identity escape in unicode mode.
  EXPECT_TRUE(Accepts("/\\a\\q\\Z/;", false));
  EXPECT_TRUE(Accepts("/\\$\\/\\^\\./u;", false));
}

// Item: the token `:` must not be allowed to follow a BindingIdentifier.
TEST(ForbiddenExtensions, ABindingIdentifierIsNotFollowedByAColon) {
  for (bool strict : {false, true}) {
    ExpectRefused("var a: number = 1;", strict);
    ExpectRefused("let a: any;", strict);
    ExpectRefused("const a: T = 1;", strict);
    ExpectRefused("function f(a: number) {}", strict);
    ExpectRefused("function f(a, b?: number) {}", strict);
    ExpectRefused("function f(): void {}", strict);
    ExpectRefused("(a: number) => a;", strict);
    ExpectRefused("x = function (a: any) {};", strict);
    ExpectRefused("class C { m(a: number) {} }", strict);
    ExpectRefused("try {} catch (e: unknown) {}", strict);
    ExpectRefused("for (var a: number of b) ;", strict);
    // The controls: a colon after a name is a label, a property or a conditional.
    EXPECT_TRUE(Accepts("a: b; ({a: b} = {}); c ? d : e; switch (a) { case b: }", strict));
  }
}

// Item: strict code must not relax the early errors of numeric literals.
TEST(ForbiddenExtensions, StrictCodeKeepsTheNumericLiteralErrors) {
  for (const char * literal : {"010", "0777", "09", "089", "00", "01_0"}) {
    ExpectRefused(std::string("x = ") + literal + ";", true);
  }
  ExpectRefused("'use strict'; x = 010;", false);
  ExpectRefused("function f() { 'use strict'; return 017; }", false);
  // Strict code is refused where sloppy code (Annex B.1.1) is not.
  for (const char * literal : {"010", "0777", "09", "089"}) {
    EXPECT_TRUE(Accepts(std::string("x = ") + literal + ";", false)) << literal;
  }
  ExpectRefused("x = 0_1;", false);
  ExpectRefused("x = 08_1;", false);
}

// Item: TemplateEscapeSequence must not include the legacy octal or non-octal
// decimal escapes, in any code.
TEST(ForbiddenExtensions, ATemplateHasNoLegacyEscapes) {
  for (bool strict : {false, true}) {
    ExpectRefused("`\\01`;", strict);
    ExpectRefused("`\\1`;", strict);
    ExpectRefused("`\\8`;", strict);
    ExpectRefused("`\\9`;", strict);
    ExpectRefused("`a${b}\\07`;", strict);
    // The controls: \0 not followed by a digit is the null character, and a tagged
    // template keeps an invalid escape as undefined.
    EXPECT_TRUE(Accepts("`\\0`;", strict));
    EXPECT_TRUE(Accepts("tag`\\01 \\8`;", strict));
  }
  // The same escapes in a string are Annex B's, in sloppy code only.
  EXPECT_TRUE(Accepts("'\\01\\8';", false));
  ExpectRefused("'\\01';", true);
  ExpectRefused("'\\8';", true);
}

// Item: strict code must not support labelled function declarations, a function
// declaration as the body of an `if`, block-level function semantics' duplicates, or an
// initializer in a for-in head.
TEST(ForbiddenExtensions, StrictCodeHasNoAnnexBSyntax) {
  // B.3.1 labelled function declarations.
  EXPECT_TRUE(Accepts("a: function f() {}", false));
  ExpectRefused("a: function f() {}", true);
  ExpectRefused("a: b: function f() {}", true);
  // B.3.3 function declarations in if statement clauses.
  EXPECT_TRUE(Accepts("if (a) function f() {}", false));
  EXPECT_TRUE(Accepts("if (a) ; else function f() {}", false));
  ExpectRefused("if (a) function f() {}", true);
  ExpectRefused("if (a) ; else function f() {}", true);
  // B.3.2 block-level functions: one plain function declared twice in a block.
  EXPECT_TRUE(Accepts("{ function f() {} function f() {} }", false));
  ExpectRefused("{ function f() {} function f() {} }", true);
  EXPECT_TRUE(Accepts("switch (a) { case 1: function f() {} default: function f() {} }", false));
  ExpectRefused("switch (a) { case 1: function f() {} default: function f() {} }", true);
  // B.3.5 initializers in for-in statement heads.
  EXPECT_TRUE(Accepts("for (var a = 1 in b) ;", false));
  ExpectRefused("for (var a = 1 in b) ;", true);
  // Even in sloppy code the extension reaches no further than the Annex says.
  ExpectRefused("for (let a = 1 in b) ;", false);
  ExpectRefused("for (var [a] = 1 in b) ;", false);
  ExpectRefused("for (var a = 1 of b) ;", false);
  ExpectRefused("a: function* f() {}", false);
  ExpectRefused("while (a) b: function f() {}", false);
}

// Item: strict code must not relax the early errors of object initializers
// (clause 13.2.5.1).
TEST(ForbiddenExtensions, StrictCodeKeepsTheObjectInitializerErrors) {
  for (bool strict : {false, true}) {
    ExpectRefused("x = {a = 1};", strict);
    ExpectRefused("x = {__proto__: a, __proto__: b};", strict);
    EXPECT_TRUE(Accepts("({a = 1} = {}); ({__proto__: a, __proto__: b} = {});", strict));
  }
}

// Item: the lexical grammar extensions of HTML-like comments must not be
// supported when parsing for the Module goal.
TEST(ForbiddenExtensions, AModuleHasNoHtmlLikeComments) {
  const uint32_t module = GLECMA_PARSE_MODULE;
  EXPECT_TRUE(Accepts("a;\n<!-- b\n--> c\nd\n", false));
  ExpectRefused("a;\n<!-- b\n", false, module);
  ExpectRefused("a\n--> b\n", false, module);
  EXPECT_TRUE(Accepts("a; /* x */ // y\n", false, module));
  // Strictness is not the cause: strict Script code has the comments.
  EXPECT_TRUE(Accepts("a;\n<!-- b\n--> c\nd\n", true));
}

// Item: ImportCall must not be extended: one specifier and at most one options argument.
TEST(ForbiddenExtensions, AnImportCallTakesOneOrTwoArguments) {
  for (bool strict : {false, true}) {
    EXPECT_TRUE(Accepts("import(a);", strict));
    EXPECT_TRUE(Accepts("import(a, b);", strict));
    EXPECT_TRUE(Accepts("import(a, b,);", strict));
    EXPECT_TRUE(Accepts("import(a,);", strict));
    ExpectRefused("import();", strict);
    ExpectRefused("import(a, b, c);", strict);
    ExpectRefused("import(...a);", strict);
    ExpectRefused("import(a, ...b);", strict);
    ExpectRefused("new import(a);", strict);
    ExpectRefused("import.foo;", strict);
    ExpectRefused("import a from 'b';", strict);
    ExpectRefused("import a;", strict);
  }
}

// Item: a function made by a syntactic constructor in strict code, an arrow, a method, a generator, a class or an async
// function (in any code), a built-in, a strict function of the Function, Generator and AsyncFunction constructors, and a
// bound function are created with no own "caller" or "arguments".
TEST(ForbiddenExtensions, NoOwnCallerOrArgumentsOnTheNamedFunctionKinds) {
  Machine m;
  const char * const kinds[] = {
      "(function () { 'use strict'; return function f() {}; })()",
      "(function () { 'use strict'; return function () {}; })()",
      "() => 1", "async () => 1",
      "({ m() {} }).m", "({ *g() {} }).g", "({ async a() {} }).a", "({ async *h() {} }).h",
      "Object.getOwnPropertyDescriptor({ get x() { return 1; } }, 'x').get",
      "Object.getOwnPropertyDescriptor({ set x(v) {} }, 'x').set",
      "(function* () {})", "(async function () {})", "(async function* () {})",
      "class {}", "(class { static s() {} }).s", "new (class { m() {} })().m", "class extends Object {}",
      "(function () {}).bind(null)", "Math.max.bind(null)",
      "Function(\"'use strict'; return 1\")",
      "(function* () {}).constructor(\"'use strict'; yield 1\")",
      "(function* () {}).constructor(\"yield 1\")",
      "(async function () {}).constructor(\"'use strict'; return 1\")",
      "(async function () {}).constructor(\"return 1\")",
      "(async function* () {}).constructor(\"yield 1\")",
  };
  for (const char * kind : kinds) {
    EXPECT_EQ(Eval(m, std::string("var f = (") + kind + "); String([Object.getOwnPropertyNames(f).indexOf('caller'),"
                    " Object.getOwnPropertyNames(f).indexOf('arguments')]);"),
        "-1,-1")
        << kind;
  }
  // The control: what the clause leaves open is there on a plain sloppy function (design.md, "caller and arguments").
  EXPECT_EQ(Eval(m, "String(Object.getOwnPropertyNames(function () {}).indexOf('caller') >= 0);"), "true");
}

// Item, built-in functions: every function a script can reach from the global object, and from the prototypes of the
// iterators, generators and typed arrays, which no name reaches. %Function.prototype% alone has the two accessors, which
// the edition gives it (%ThrowTypeError%).
TEST(ForbiddenExtensions, NoBuiltInHasAnOwnCallerOrArguments) {
  Machine m;
  EXPECT_EQ(Eval(m,
                "var seen = new Set(), bad = [], count = 0, queue = [globalThis,"
                " Object.getPrototypeOf([][Symbol.iterator]()), Object.getPrototypeOf(''[Symbol.iterator]()),"
                " Object.getPrototypeOf(new Map()[Symbol.iterator]()), Object.getPrototypeOf(new Set()[Symbol.iterator]()),"
                " Object.getPrototypeOf('a'.matchAll(/a/g)), Object.getPrototypeOf(Int8Array), Object.getPrototypeOf(function* () {}),"
                " Object.getPrototypeOf(async function () {}), Object.getPrototypeOf(async function* () {}),"
                " Object.getPrototypeOf([].values().map(x => x)), Object.getPrototypeOf(Iterator.from({next() {}}))];"
                " while (queue.length) { var o = queue.pop(); if (o === null || (typeof o !== 'object' && typeof o !== 'function') || seen.has(o)) continue;"
                "  seen.add(o);"
                "  if (typeof o === 'function' && o !== Function.prototype) { count++;"
                "   for (var k of ['caller', 'arguments']) if (Object.prototype.hasOwnProperty.call(o, k)) bad.push(o.name + '.' + k); }"
                "  queue.push(Object.getPrototypeOf(o));"
                "  for (var key of Reflect.ownKeys(o)) { var d = Object.getOwnPropertyDescriptor(o, key); queue.push(d.value, d.get, d.set); } }"
                " count > 500 ? bad.join() : 'only ' + count;"),
      "");
}

// Item: where a function object has a "caller" of its own, or the accessor of %Function.prototype% serves it, no value of
// it is a strict function, however the function below on the stack was made.
TEST(ForbiddenExtensions, CallerNeverGivesAStrictFunction) {
  Machine m;
  const std::string setup =
      "var seen, strictFns = [];"
      "function peek() { try { var c = peek.caller; seen = c === null || c === undefined ? 'none' : (strictFns.indexOf(c) >= 0 ? 'STRICT' : 'sloppy'); }"
      " catch (e) { seen = e.name; } return seen; }";
  // Strict functions of each kind that can call: an arrow, a method and a generator are strict only in strict code.
  const char * const callers[] = {
      "(function () { 'use strict'; return function f() { peek(); }; })()",
      "(function () { 'use strict'; return () => { peek(); }; })()",
      "(function () { 'use strict'; return ({ m() { peek(); } }).m; })()",
      "(class { static s() { peek(); } }).s", "Function(\"'use strict'; peek();\")",
  };
  for (const char * caller : callers) {
    EXPECT_EQ(Eval(m, setup + " var f = (" + caller + "); strictFns.push(f); f(); seen;"), "none") << caller;
  }
  EXPECT_EQ(Eval(m, setup + " class C { constructor() { peek(); } } strictFns.push(C); new C(); seen;"), "none");
  EXPECT_EQ(Eval(m, setup + " var g = (function () { 'use strict'; return function* g() { peek(); }; })(); strictFns.push(g); g().next(); seen;"), "none");
  EXPECT_EQ(Eval(m, setup + " var a = (function () { 'use strict'; return async function a() { peek(); }; })(); strictFns.push(a); a(); seen;"), "none");
  // Through %Function.prototype%'s accessor a strict receiver is refused, never answered.
  EXPECT_EQ(Eval(m,
                "var get = Object.getOwnPropertyDescriptor(Function.prototype, 'caller').get; var r = [];"
                " for (var f of [() => 1, ({ m() {} }).m, class {}, (function () {}).bind(), Math.max, function () { 'use strict'; }])"
                " { try { get.call(f); r.push('answered'); } catch (e) { r.push(e.name); } } r.join();"),
      "TypeError,TypeError,TypeError,TypeError,TypeError,TypeError");
  // The control: a sloppy caller is seen.
  EXPECT_EQ(Eval(m, setup + " function f() { peek(); } f(); seen;"), "sloppy");
}

// Item: neither a mapped nor an unmapped arguments object has an own "caller".
TEST(ForbiddenExtensions, NoArgumentsObjectHasAnOwnCaller) {
  Machine m;
  for (const char * source : {"(function (a) { return arguments; })(1)", "(function () { 'use strict'; return arguments; })(1)",
           "(function (a = 1) { return arguments; })()", "(function (...r) { return arguments; })()"}) {
    EXPECT_EQ(Eval(m, std::string("String(Object.getOwnPropertyNames(") + source + ").indexOf('caller'));"), "-1") << source;
  }
}

// Item: the built-in methods ECMA-402 specifies are not extended. This library has no ECMA-402: every toLocale method and
// localeCompare gives for any locales and options what it gives with none, and reads neither.
TEST(ForbiddenExtensions, TheLocaleMethodsTakeNoMoreThanTheEditionGivesThem) {
  Machine m;
  EXPECT_EQ(Eval(m,
                "var read = 0, extra = [{ toString() { read++; return 'de-DE'; } }, { get style() { read++; return 'percent'; }, get timeZone() { read++; return 'UTC'; } }];"
                " var cases = [[1234567.891, 'toLocaleString'], [12345678901234567890n, 'toLocaleString'], [new Date(0), 'toLocaleString'],"
                "  [new Date(0), 'toLocaleDateString'], [new Date(0), 'toLocaleTimeString'], [[1234.5, new Date(0)], 'toLocaleString'],"
                "  [new Float64Array([1234.5, 2]), 'toLocaleString'], [{ toString() { return 'o'; } }, 'toLocaleString'],"
                "  ['I\\u0130i', 'toLocaleLowerCase'], ['i\\u0131I', 'toLocaleUpperCase']];"
                " var bad = [];"
                " for (var [v, name] of cases) if (v[name](...extra) !== v[name]()) bad.push(name);"
                " if ('a'.localeCompare('B', ...extra) !== 'a'.localeCompare('B')) bad.push('localeCompare');"
                " var named = [];"
                " for (var o of [Object, Number, BigInt, Date, Array, Object.getPrototypeOf(Int8Array), String])"
                "  for (var k of Object.getOwnPropertyNames(o.prototype)) if (k.indexOf('Locale') >= 0 || k.indexOf('locale') === 0) named.push(o.name + '.' + k);"
                " bad.join() + '|' + read + '|' + named.length;"),
      "|0|11");
}

// Item, the pattern grammar again, through the constructor: the same letters are refused when the pattern is a string.
TEST(ForbiddenExtensions, TheRegExpConstructorTakesNoLetterAsAnIdentityEscape) {
  Machine m;
  EXPECT_EQ(Eval(m,
                "var bad = []; for (var i = 0; i < 52; i++) { var c = String.fromCharCode((i < 26 ? 65 : 71) + i);"
                " for (var flags of ['u', 'v']) for (var p of ['\\\\' + c, '[\\\\' + c + ']']) {"
                "  var known = 'bBcdDfknpPqrsStuvwWx'.indexOf(c) >= 0; if (known) continue;"
                "  try { new RegExp(p, flags); bad.push(p + flags); } catch (e) { if (e.name !== 'SyntaxError') bad.push(e.name); } } }"
                " bad.join(' ');"),
      "");
  EXPECT_EQ(Eval(m, "String(new RegExp('\\\\a', '').test('a'));"), "true");
}

// Item: strict code's early errors and the absence of Annex B in it, for source that reaches the parser at run time.
TEST(ForbiddenExtensions, TextEvaluatedAsStrictCodeIsNotRelaxed) {
  Machine m;
  for (const char * source : {"010", "09", "({__proto__: 1, __proto__: 2})", "a: function f() {}", "if (1) function f() {}",
           "{ function f() {} function f() {} }", "for (var a = 1 in {}) ;", "'\\\\01'", "`\\\\1`", "with ({}) {}"}) {
    const std::string s = std::string("var r = 'ran'; try { eval(\"'use strict'; ") + source + "\"); } catch (e) { r = e.name; } r;";
    EXPECT_EQ(Eval(m, s), "SyntaxError") << source;
    const std::string f = std::string("var r = 'ran'; try { Function(\"'use strict'; ") + source + "\"); } catch (e) { r = e.name; } r;";
    EXPECT_EQ(Eval(m, f), "SyntaxError") << source;
  }
}

int main(int argc, char * * argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
