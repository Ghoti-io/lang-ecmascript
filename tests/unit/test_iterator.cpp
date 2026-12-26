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

// The iterator prototypes, Iterator with its helpers, and the generator objects and their constructors (clauses 27.1 and
// 27.3 to 27.6). Every program's answer is what the edition's steps give; where Node 24 differs, a comment says so.

#include "../script_machine.h"

#include "agent/agent_internal.h"
#include "builtins/builtins.h"
#include "interp/kernel.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <set>
#include <string>
#include <utility>

using namespace glecma_test;

namespace {

// An iterator that logs what is asked of it, a log, and a call that answers the value or the error's name.
const std::string kPrelude = R"js(
var log = [];
function show(v) { return v !== null && typeof v === 'object' && 'done' in v ? '{' + v.value + ',' + v.done + '}' : String(v); }
function t(f) { try { return show(f()); } catch (e) { return '!' + (e instanceof Error ? e.name : e); } }
function It(n, opts) {
  opts = opts || {};
  var i = 0;
  var it = {
    next() { log.push('next' + arguments.length); if (opts.nextThrows === i) throw 'NT'; i++; return {value: i, done: i > n}; },
    get return() { log.push('get return'); return opts.noReturn ? undefined : function () {
      log.push('return' + arguments.length + (this === it)); if (opts.returnThrows) throw 'RT'; return 'primitive' in opts ? 1 : {}; }; }
  };
  Object.setPrototypeOf(it, Iterator.prototype);
  return it;
}
function out() { return log.join(' '); }
)js";

std::string In(Machine & m, const std::string & body) {
  return Eval(m, "(function () {" + kPrelude + body + "})();");
}

std::string In(const std::string & body) {
  Machine m;
  return In(m, body);
}

}  // namespace

/* ---- Iterator ----------------------------------------------------------------------- */

TEST(Iterator, TheConstructorIsAbstract) {
  EXPECT_EQ(In("return [t(() => Iterator()), t(() => new Iterator()), t(() => Reflect.construct(Iterator, [], Iterator)),"
               " t(() => { class A extends Iterator {} var a = new A(); return a instanceof A && a instanceof Iterator; }),"
               " t(() => Object.getPrototypeOf(Reflect.construct(Iterator, [], Object)) === Object.prototype)].join();"),
      "!TypeError,!TypeError,!TypeError,true,true");
  EXPECT_EQ(In("var d = Object.getOwnPropertyDescriptor(Iterator, 'prototype');"
               " return [d.writable, d.enumerable, d.configurable, Iterator.length, Iterator.name].join();"),
      "false,false,false,0,Iterator");
}

// constructor and @@toStringTag are accessors whose setters refuse the prototype itself and define on what inherits.
TEST(Iterator, TheTwoAccessorsDefineOnTheReceiver) {
  EXPECT_EQ(In("var P = Iterator.prototype, r = [];"
               " for (var k of ['constructor', Symbol.toStringTag]) {"
               "  var d = Object.getOwnPropertyDescriptor(P, k), o = Object.create(P);"
               "  r.push(typeof d.get, typeof d.set, d.enumerable, d.configurable);"
               "  r.push(t(() => d.set.call(P, 1)), t(() => d.set.call(1, 1)));"
               "  o[k] = 5; var e = Object.getOwnPropertyDescriptor(o, k); r.push(e.value, e.writable, e.enumerable, e.configurable);"
               "  o[k] = 6; r.push(o[k]); }"
               " r.push(P.constructor === Iterator, P[Symbol.toStringTag]); return r.join();"),
      "function,function,false,true,!TypeError,!TypeError,5,true,true,true,6,"
      "function,function,false,true,!TypeError,!TypeError,5,true,true,true,6,true,Iterator");
}

TEST(Iterator, FromWrapsWhatDoesNotInherit) {
  EXPECT_EQ(In("var own = It(1); var plain = {next() { return {value: arguments.length, done: false}; }};"
               " var w = Iterator.from(plain); var s = Iterator.from('a\\u{1F600}');"
               " return [Iterator.from(own) === own, w === plain, show(w.next(1, 2)), show(w.return(7)), s.next().value.length,"
               "  s.next().value.length, s.next().done, t(() => Iterator.from(5)), t(() => Iterator.from({[Symbol.iterator]: 1})),"
               "  t(() => Object.getPrototypeOf(w).next.call({})), t(() => Object.getPrototypeOf(w).return.call(own))].join();"),
      "true,false,{0,false},{undefined,true},1,2,true,!TypeError,!TypeError,!TypeError,!TypeError");
  // The wrapper reads `next` once and `return` each time.
  EXPECT_EQ(In("var n = 0; var it = {get next() { n++; return () => ({done: false, value: 1}); }};"
               " var w = Iterator.from(it); w.next(); w.next(); it.return = () => 'raw'; return n + w.return();"),
      "1raw");
}

/* ---- The helpers ----------------------------------------------------------------------- */

TEST(IteratorHelpers, EachComputesItsSequence) {
  EXPECT_EQ(In("function* g() { yield 1; yield 2; yield 3; yield 4; yield 5; }"
               " return [g().map((x, i) => x * 10 + i).toArray().join('.'), g().filter((x, i) => x % 2 && i).toArray().join('.'),"
               "  g().take(2).toArray().join('.'), g().drop(3).toArray().join('.'),"
               "  g().take(3).flatMap((x, i) => [x, i]).toArray().join('.'), g().reduce((a, x, i) => a + x * i),"
               "  g().reduce((a, x) => a + x, 'z'), g().some(x => x > 4), g().every(x => x > 1), g().find(x => x > 2),"
               "  g().find(x => x > 9), g().forEach(x => x), Iterator.concat([1, 2], g().take(1)).toArray().join('.')].join();"),
      "10.21.32.43.54,3.5,1.2,4.5,1.0.2.1.3.2,41,z12345,true,false,3,,,1.2.1");
}

TEST(IteratorHelpers, AHelperIsLazy) {
  EXPECT_EQ(In("var h = It(5).map(x => { log.push('f' + x); return x; }).filter(x => x > 1).take(1); log.push('made');"
               " log.push(show(h.next())); log.push(show(h.next())); log.push(show(h.next())); return out();"),
      "made next0 f1 next0 f2 {2,false} get return return0true {undefined,true} {undefined,true}");
}

// The underlying iterator is closed exactly once: by return, by a callback that throws, by a limit that is reached, by a
// consumer that leaves early; and never by its own end, its own throw, or a second return.
TEST(IteratorHelpers, TheUnderlyingIteratorIsClosedExactlyOnce) {
  struct Case {
    const char * program;
    const char * closes; // the calls of its return, then what the last step answered
  };
  const Case cases[] = {
      {"var h = It(3).map(x => x); h.next(); h.return(); return show(h.return())", "1 {undefined,true}"},
      {"var h = It(3).map(x => x); h.return(); h.return(); return show(h.next())", "1 {undefined,true}"},
      {"var h = It(3).map(x => { throw 'F'; }); var r = t(() => h.next()); h.return(); return r + show(h.next())", "1 !F{undefined,true}"},
      {"var h = It(3).filter(x => { throw 'F'; }); var r = t(() => h.next()); h.return(); return r", "1 !F"},
      {"var h = It(3).flatMap(x => { throw 'F'; }); var r = t(() => h.next()); h.return(); return r", "1 !F"},
      {"var h = It(3).flatMap(x => 1); var r = t(() => h.next()); h.return(); return r", "1 !TypeError"},
      {"var h = It(3).take(1); h.next(); h.next(); h.next(); return show(h.return())", "1 {undefined,true}"},
      {"var h = It(3).drop(1); h.next(); h.return(); h.return(); return ''", "1 "},
      {"for (var x of It(3).drop(1).map(x => x)) break; return x", "1 2"},
      {"return It(3).some(x => true)", "1 true"},
      {"return It(3).every(x => false)", "1 false"},
      {"return It(3).find(x => true)", "1 1"},
      {"return t(() => It(3).forEach(x => { throw 'F'; }))", "1 !F"},
      {"return t(() => It(3).reduce((a, x) => { throw 'F'; }))", "1 !F"},
      {"var h = It(3, {returnThrows: true}).map(x => { throw 'F'; }); return t(() => h.next())", "1 !F"},
      {"var h = It(3, {returnThrows: true}).map(x => x); h.next(); return t(() => h.return()) + t(() => h.return())", "1 !RT{undefined,true}"},
      {"var h = It(3, {primitive: 1}).map(x => x); h.next(); return t(() => h.return())", "1 !TypeError"},
      {"var h = It(1).map(x => x); h.next(); h.next(); return show(h.return())", "0 {undefined,true}"},
      {"var h = It(3, {nextThrows: 1}).map(x => x); h.next(); return t(() => h.next()) + show(h.return())", "0 !NT{undefined,true}"},
      {"return t(() => It(3, {nextThrows: 1}).toArray())", "0 !NT"},
      {"return It(2).toArray().length", "0 2"},
      // Validation closes too (the 17th edition); Node 24 agrees for these.
      {"return t(() => It(3).map(1))", "1 !TypeError"},
      {"return t(() => It(3).take(NaN))", "1 !RangeError"},
      {"return t(() => It(3).drop(-1))", "1 !RangeError"},
      {"return t(() => It(3).take({valueOf() { throw 'V'; }}))", "1 !V"},
  };
  for (const Case & c : cases) {
    EXPECT_EQ(In("var r = (function () { " + std::string(c.program) + "; })();"
                 " var n = 0; for (var i = 0; i < log.length; i++) if (log[i] === 'return0true') n++; return n + ' ' + r;"),
        c.closes) << c.program;
  }
}

// flatMap closes the inner iterator before the outer one, and an outer error is the call's when the inner gave none.
TEST(IteratorHelpers, FlatMapClosesTheInnerIteratorFirst) {
  const std::string inner = "function inner(bad) { return {next() { return {value: 'i', done: false}; }, return() { log.push('inner');"
                            " if (bad) throw 'IT'; return {}; }}; }";
  EXPECT_EQ(In(inner + "var h = It(3).flatMap(x => inner()); h.next(); log = []; h.return(); h.return(); return out();"),
      "inner get return return0true");
  EXPECT_EQ(In(inner + "var h = It(3).flatMap(x => inner(true)); h.next(); log = []; log.push(t(() => h.return())); return out();"),
      "inner get return return0true !IT");
  EXPECT_EQ(In(inner + "var h = It(3, {returnThrows: true}).flatMap(x => inner()); h.next(); log = [];"
                       " log.push(t(() => h.return())); return out();"),
      "inner get return return0true !RT");
}

// Iterator.concat (the 17th edition; Node 24 has none): each argument's method is read when concat is called, each is
// opened when it is reached, and only the open one is closed.
TEST(IteratorHelpers, ConcatOpensAndClosesOneIteratorAtATime) {
  const std::string iterable =
      "function able(name, n) { return {get [Symbol.iterator]() { log.push('get ' + name); return function () { log.push('open ' + name);"
      " var i = 0; return {next() { return {value: name + i, done: i++ >= n}; }, return() { log.push('close ' + name); return {}; }}; }; }}; }";
  EXPECT_EQ(In(iterable + "var h = Iterator.concat(able('a', 1), able('b', 2)); log.push('made'); log.push(show(h.next()));"
                          " log.push(show(h.next())); h.return(); log.push(show(h.next())); return out();"),
      "get a get b made open a {a0,false} open b {b0,false} close b {undefined,true}");
  EXPECT_EQ(In(iterable + "var h = Iterator.concat(able('a', 1)); h.return(); log.push(show(h.next())); return out();"),
      "get a {undefined,true}") << "nothing was open, so nothing is closed";
  EXPECT_EQ(In("return [show(Iterator.concat().next()), t(() => Iterator.concat('ab')), t(() => Iterator.concat({})),"
               " Iterator.concat.length, Iterator.concat([1, 2], [3]).toArray().join('.')].join();"),
      "{undefined,true},!TypeError,!TypeError,0,1.2.3");
}

// A helper whose frame is running refuses to be entered again, from its callback, from the underlying next and from the
// underlying return. (Node 24 answers {undefined,true} in the last; clause 27.1.2.1.2 has the state executing.)
TEST(IteratorHelpers, ARunningHelperIsNotEnteredAgain) {
  EXPECT_EQ(In("var h = It(3).map(x => { log.push(t(() => h.next()), t(() => h.return())); return x; }); log.push(show(h.next())); return out();"),
      "next0 !TypeError !TypeError {1,false}");
  EXPECT_EQ(In("var h, it = It(3); it.next = function () { log.push(t(() => h.next())); return {value: 1, done: false}; };"
               " h = it.filter(x => true); h.next(); return out();"),
      "!TypeError");
  EXPECT_EQ(In("var h, it = {next() { return {value: 1, done: false}; }, return() { log.push(t(() => h.return()), t(() => h.next()));"
               " return {}; }}; h = Iterator.prototype.map.call(it, x => x); h.next(); log.push(show(h.return())); return out();"),
      "!TypeError !TypeError {undefined,true}");
  // Before the first next the frame never runs: return completes it and then closes, so a second entry finds it done.
  EXPECT_EQ(In("var h, it = {next() { return {value: 1, done: false}; }, return() { log.push(t(() => h.return()), t(() => h.next()));"
               " return {}; }}; h = Iterator.prototype.map.call(it, x => x); log.push(show(h.return())); return out();"),
      "{undefined,true} {undefined,true} {undefined,true}");
}

/* ---- Brands --------------------------------------------------------------------------- */

namespace {

struct SlotBrand {
  const char * id;
  const char * what;
  uint32_t slot;
  uint32_t coroutine;
};

const SlotBrand slot_brands[] = {
#define GLECMA_BRAND(id, type, story)
#define GLECMA_SLOT_BRAND(id, what, slot, coroutine, story) {#id, what, GLECMA_ISLOT_##slot, coroutine},
#include "object/brands.def"
#undef GLECMA_BRAND
};

// The rows of the slot list the object carries.
std::string brands_of(Machine & m, GLECMA_Value v) {
  std::string all;
  for (const SlotBrand & b : slot_brands) {
    GLECMA_Value slot = GLECMA_UNDEFINED;
    if (!glecma_islot_get(m.w.agent, v, b.slot, &slot)) {
      continue;
    }
    const GLECMA_Coroutine * cell = b.coroutine == 0 ? nullptr : glecma_coroutine_of(m.w.agent, slot);
    const uint32_t kinds[] = {0, GLECMA_UNIT_GENERATOR, GLECMA_UNIT_GENERATOR | GLECMA_UNIT_ASYNC,
        GLECMA_UNIT_GENERATOR | GLECMA_COROUTINE_HELPER};
    if (b.coroutine == 0 || (cell != nullptr && cell->flags == kinds[b.coroutine])) {
      all += std::string(all.empty() ? "" : " ") + b.id;
    }
  }
  return all;
}

}  // namespace

// One object of each row carries that brand and no other, whatever its prototype says.
TEST(IteratorBrands, EachObjectCarriesItsRowOfBrandsDef) {
  const std::pair<const char *, const char *> objects[] = {
      {"Object(true)", "BOOLEAN_WRAPPER"},
      {"Object(Symbol())", "SYMBOL_WRAPPER"},
      {"Object('s')", "STRING_WRAPPER"},
      {"[1].keys()", "ARRAY_ITERATOR"},
      {"[1]", ""},
      {"Object.create(String.prototype)", ""},
      {"(function* () {})()", "GENERATOR"},
      {"(async function* () {})()", "ASYNC_GENERATOR"},
      {"[1][Symbol.iterator]().map(x => x)", "ITERATOR_HELPER"},
      {"Iterator.concat([1])", "ITERATOR_HELPER"},
      {"Iterator.from({next() {}})", "WRAP_FOR_VALID_ITERATOR"},
      {"Promise.reject(1)", "PROMISE"},
      {"Object.create(Promise.prototype)", ""},
      {"new Map([[1, 2]])", "MAP"},
      {"new Set([1])", "SET"},
      {"new Map().keys()", "MAP_ITERATOR"},
      {"new Set().entries()", "SET_ITERATOR"},
      {"new WeakMap()", "WEAK_MAP"},
      {"new WeakSet()", "WEAK_SET"},
      {"new WeakRef({})", "WEAK_REF"},
      {"new Date(0)", "DATE"},
      {"Object.create(Date.prototype)", ""},
      {"new FinalizationRegistry(function () {})", "FINALIZATION_REGISTRY"},
      {"Object.create(Map.prototype)", ""},
      {"/a/", "REGEXP"},
      {"Object.create(RegExp.prototype)", ""},
      {"'a'.matchAll(/a/g)", "REGEXP_STRING_ITERATOR"},
      {"Object.setPrototypeOf((function* () {})(), Object.getPrototypeOf(Iterator.concat()))", "GENERATOR"},
      {"Object.create(Object.getPrototypeOf(Iterator.concat()))", ""},
  };
  std::set<std::string> seen;
  for (const auto & [source, brand] : objects) {
    Machine m;
    Ran r = m.Run(source);
    ASSERT_EQ(r.result, GRCORE_OK) << source;
    EXPECT_EQ(brands_of(m, r.value), brand) << source;
    seen.insert(brand);
  }
  for (const SlotBrand & b : slot_brands) {
    EXPECT_EQ(seen.count(b.id), 1u) << b.id << ": no object of this row was made";
  }
}

// The methods of one kind refuse the objects of every other.
TEST(IteratorBrands, TheMethodsOfOneKindRefuseTheOthers) {
  EXPECT_EQ(In("var kinds = {g: (function* () {})(), a: (async function* () {})(), h: It(1).map(x => x), w: Iterator.from({next() { return {}; }}), o: {}};"
               " var r = [];"
               " for (var p of ['g', 'h', 'w']) for (var m of ['next', 'return']) { var s = '';"
               "  for (var k in kinds) { var c = t(() => Object.getPrototypeOf(p === 'g' ? Object.getPrototypeOf(kinds.g) : {__proto__: Object.getPrototypeOf(kinds[p])})[m].call(kinds[k]));"
               "   s += c === '!TypeError' ? '-' : k; } r.push(s); }"
               " return r.join();"),
      "g----,g----,--h--,--h--,---w-,---w-");
  // An async generator's method answers a rejected promise instead of throwing.
  EXPECT_EQ(In("var A = Object.getPrototypeOf(Object.getPrototypeOf((async function* () {})())); globalThis.R = [];"
               " for (var o of [{}, (function* () {})(), It(1).map(x => x)]) for (var m of ['next', 'return', 'throw'])"
               "  A[m].call(o).catch(e => R.push(e.name)); return R.length;"),
      "0");
  Machine m;
  In(m, "var A = Object.getPrototypeOf(Object.getPrototypeOf((async function* () {})())); globalThis.R = [];"
        " for (var o of [{}, (function* () {})(), It(1).map(x => x)]) for (var k of ['next', 'return', 'throw'])"
        "  A[k].call(o).catch(e => R.push(e.name)); return 0;");
  EXPECT_EQ(Eval(m, "R.length + R[0] + R[8];"), "9TypeErrorTypeError");
}

/* ---- Generator functions made from text ---------------------------------------------------- */

TEST(GeneratorConstructors, MakeFunctionsOfTheirKind) {
  EXPECT_EQ(In("var G = Object.getPrototypeOf(function* () {}).constructor, A = Object.getPrototypeOf(async function* () {}).constructor;"
               " var g = G('a', 'b', 'yield a; yield b;'), a = new A('x', 'yield x; await x;');"
               " var i = g(1, 2); return [G.name, G.length, A.name, A.length, Object.getPrototypeOf(G) === Function, show(i.next()),"
               "  show(i.next()), show(i.next()), g.name, g.length, 'prototype' in g, Object.keys(g.prototype).length,"
               "  Object.prototype.toString.call(a(1)), t(() => new g()), t(() => G('a', 'yield', '')), t(() => A('await', '')),"
               "  t(() => G('yield = 1; }; function* x() {')), g.toString() === 'function* anonymous(a,b\\n) {\\nyield a; yield b;\\n}',"
               "  a.toString() === 'async function* anonymous(x\\n) {\\nyield x; await x;\\n}'].join();"),
      "GeneratorFunction,1,AsyncGeneratorFunction,1,true,{1,false},{2,false},{undefined,true},anonymous,2,true,0,"
      "[object AsyncGenerator],!TypeError,!SyntaxError,!SyntaxError,!SyntaxError,true,true");
  EXPECT_EQ(In("var G = Object.getPrototypeOf(function* () {}).constructor; class S extends G {} var s = new S('yield 7');"
               " return [s instanceof S, show(s().next()), Object.getPrototypeOf(s.prototype) === G.prototype.prototype].join();"),
      "true,{7,false},true");
}

// `anonymous` is the function's name and no binding of its body (clause 20.2.1.1.1): a program that names it reaches
// the global of that name or none, whichever kind of function was made, also when the function is compiled again.
TEST(GeneratorConstructors, TheNameAnonymousIsNoBinding) {
  EXPECT_EQ(In("var G = Object.getPrototypeOf(function* () {}).constructor;"
               " return [t(() => Function('return typeof anonymous')()), show(G('yield typeof anonymous')().next()),"
               "  t(() => Function('return (() => typeof anonymous)()')()), t(() => Function('return eval(\"typeof anonymous\")')()),"
               "  t(() => Function('anonymous', 'return anonymous')(4)), t(() => Function('var anonymous = 5; return anonymous')()),"
               // the same text as a program of its own does bind the name
               "  typeof (0, eval)('(function anonymous(\\n) {\\nreturn typeof anonymous\\n})')()].join();"),
      "undefined,{undefined,false},undefined,undefined,4,5,string");
  EXPECT_EQ(In("return (0, eval)('(function anonymous(\\n) {\\nreturn typeof anonymous\\n})')() + Function('return typeof anonymous')()"
               " + (0, eval)('(function anonymous(\\n) {\\nreturn typeof anonymous\\n})')();"),
      "functionundefinedfunction") << "the two texts are equal and the two functions are not";
}

/* ---- Async generators ------------------------------------------------------------------- */

// Requests made while the generator runs wait in its queue and are answered in order, one drain. The log is Node 24's.
TEST(AsyncGenerators, TheRequestQueueIsAnsweredInOrder) {
  Machine m;
  In(m, "globalThis.L = []; function see(n, p) { p.then(r => L.push(n + show(r)), e => L.push(n + '!' + e)); }"
        " async function* g() { try { L.push('start'); var x = yield 1; L.push('x' + x); yield Promise.resolve(2); yield 3; }"
        "  finally { L.push('fin'); await null; L.push('fin2'); } }"
        " var i = g(); see('a', i.next('p')); see('b', i.next('q')); see('c', i.return('R')); see('d', i.next()); see('e', i.throw('T'));"
        " see('f', i.return(Promise.reject('J'))); L.push('sync'); return 0;");
  EXPECT_EQ(Eval(m, "L.join(' ');"), "start sync xq a{1,false} b{2,false} fin fin2 c{R,true} d{undefined,true} e!T f!J");
  // Before the start, return and throw complete it without running the body.
  In(m, "L = []; function see(n, p) { p.then(r => L.push(n + show(r)), e => L.push(n + '!' + e)); }"
        " async function* g() { L.push('body'); } var i = g(), j = g();"
        " see('a', i.return(5)); see('b', i.next()); see('c', j.throw('E')); see('d', j.next()); return 0;");
  EXPECT_EQ(Eval(m, "L.join(' ');"), "c!E d{undefined,true} a{5,true} b{undefined,true}");
}

// An async-from-sync iterator closes the sync one when its value rejects (the 16th edition's rule), and only then.
TEST(AsyncGenerators, TheAsyncFromSyncIteratorClosesOnARejectedValue) {
  Machine m;
  In(m, "globalThis.L = []; function sync(v) { return {[Symbol.iterator]() { return {next() { return {value: v, done: false}; },"
        " return() { L.push('closed'); return {}; }}; }}; }"
        " (async function () { try { for await (var x of sync(Promise.reject('J'))) L.push('never'); } catch (e) { L.push('caught' + e); }"
        "  for await (var y of sync(1)) { L.push('y' + y); break; } })(); return 0;");
  EXPECT_EQ(Eval(m, "L.join(' ');"), "closed caughtJ y1 closed");
}

// A return of a promise that rejects resumes a delegating generator with a throw (AsyncGeneratorUnwrapYieldResumption),
// which `yield*` passes to the inner generator's throw. The dots are ticks.
TEST(AsyncGenerators, AReturnOfARejectedPromiseReachesADelegateAsAThrow) {
  Machine m;
  In(m, "globalThis.L = ''; async function* inner() { try { yield 1; yield 2; } finally { L += 'i '; } }"
        " async function* outer() { yield* inner(); }"
        " (async function () { var g = outer(), n = 0;"
        "  for (var p of [g.next(), g.return(Promise.reject('j')), g.next()]) (function (k) {"
        "    p.then(r => { L += k + show(r) + ' '; }, e => { L += k + '!' + e + ' '; }); })(n++);"
        "  for (var t = 0; t < 8; t++) { await null; L += '.'; } })(); return 0;");
  EXPECT_EQ(Eval(m, "L;"), "..0{1,false} i ..1!j 2{undefined,true} ....");
}

/* ---- What a suspended chain holds ----------------------------------------------------------- */

// Between two next calls a chain of helpers over a generator is four suspended frames in the heap: the run that made it
// has ended, so no C frame and no guest frame of it is left, whichever collection comes between.
TEST(IteratorHelpers, AChainSuspendedBetweenTwoNextCallsHoldsNoCFrame) {
  Machine m;
  Eval(m, "globalThis.C = []; function* g() { try { for (var i = 0; ; i++) yield i; } finally { C.push('closed'); } }"
          " globalThis.h = g().map(x => x * 2).filter(x => x % 3).flatMap(x => [x, -x]).take(5); 0;");
  const char * const want[] = {"2", "-2", "4", "-4", "8", "undefined", "undefined"};
  for (const char * value : want) {
    collect(m.w);
    EXPECT_EQ(Eval(m, "h.next().value;"), value); // Run asserts the statistic at every poll
    const GLECMA_InterpStats s = glecma_interp_stats(m.w.agent);
    EXPECT_EQ(s.max_c_segments, 0u);
    EXPECT_EQ(s.c_segments_total, 0u);
    EXPECT_EQ(s.activations_reentry, 0u) << "a step of a helper is guest frames, not a run inside a run";
    EXPECT_EQ(s.loop_depth_max, 1u);
  }
  EXPECT_EQ(Eval(m, "C.join();"), "closed");
}

// An iterator that never ends keeps a helper or a consumer in its own loop: the loop polls, so a fuel budget pauses the
// run where it is, with no C frame held (Run asserts the statistic), and a budget that unwinds ends it.
TEST(IteratorHelpers, AnEndlessIteratorIsStoppedByTheFuelBudget) {
  // Under the heap's torture every step of the walk collects; a budget past the start of the walk is enough.
  const bool tortured = std::getenv("GRHEAP_TORTURE") != nullptr || std::getenv("GRHEAP_MARK_TORTURE") != nullptr;
  const uint64_t fuel = tortured ? 1000 : 100000;
  for (const char * walk : {"it.filter(x => false).next()", "it.drop(Infinity).next()", "it.toArray()", "it.some(x => false)",
           "it.map(x => x).reduce((a, b) => a)", "it.flatMap(x => []).next()", "Iterator.from({next: it.next}).forEach(x => x)"}) {
    for (GRCORE_ScopePolicy policy : {GRCORE_SCOPE_POLICY_PAUSE, GRCORE_SCOPE_POLICY_UNWIND}) {
      Machine m;
      m.resume_pauses = false;
      uint64_t scope = 0;
      ASSERT_EQ(grcore_context_fuel_scope_open(m.w.ctx, fuel, policy, &scope), GRCORE_OK);
      Ran r = m.Run(std::string("var it = {__proto__: Iterator.prototype, next() { return {value: 1, done: false}; }}; ") + walk + "; 0;");
      if (policy == GRCORE_SCOPE_POLICY_PAUSE) {
        EXPECT_EQ(r.result, GRCORE_OK) << walk;
        EXPECT_EQ(r.outcome, GRCORE_OUTCOME_PAUSED) << walk;
        // The budget is spent for good: the resumed run is ended by a second one, which unwinds.
        (void)grcore_context_fuel_scope_close(m.w.ctx, scope);
        ASSERT_EQ(grcore_context_fuel_scope_open(m.w.ctx, fuel, GRCORE_SCOPE_POLICY_UNWIND, &scope), GRCORE_OK);
        GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
        r.result = grcore_resume(m.w.ctx, &outcome);
      }
      EXPECT_EQ(r.result, GRCORE_ERR_LIMIT) << walk;
      (void)grcore_context_fuel_scope_close(m.w.ctx, scope);
      EXPECT_EQ(Eval(m, "'again';"), "again") << walk;
    }
  }
}

// `next` is read once, when the helper is made: replacing it later changes nothing, and one that answers itself is not
// done until the property says so.
TEST(IteratorHelpers, NextIsReadOnceAndItsAnswerIsAskedEachTime) {
  EXPECT_EQ(In("var it = It(9), h = it.map(x => x), r = [show(h.next())]; it.next = () => { throw 'replaced'; }; r.push(show(h.next()));"
               " var self = {__proto__: Iterator.prototype, n: 0, get done() { return this.n > 2; }, get value() { return this.n; },"
               "  next() { this.n++; return this; }}; r.push(self.toArray().join('.')); return r.join();"),
      "{1,false},{2,false},1.2");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
