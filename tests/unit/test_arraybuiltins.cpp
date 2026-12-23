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

// The Array methods (clause 23.1) against the edition: every method over holes, elements that a prototype has, getters and
// proxies, an array-like and the greatest lengths; a species that answers something else; a length, an element or the array
// itself changed by the callback; and a sort whose comparator does what it should not. The generated corpus against another
// engine is tools/check-node-arrays.py's.

#include "../machine_copies.h"

#include <ghoti.io/runtime-core/a/budget_scope.h>
#include <ghoti.io/runtime-core/b/budget.h>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

template <size_t N>
void check(const Case (&cases)[N], const char * prelude = "") {
  for (bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, std::string(prelude) + ";0;");
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("log = ''; var __r; try { __r = String((") + c.source + ")); } catch (e) { __r = e.name || e; } log + __r;"), c.value)
          << c.source << (general ? " (general)" : "");
    }
  }
}

// show: the length and what is at each index, a hole as nothing. seen: a proxy that logs what is asked of it, over an object.
const char * const kPrelude =
    "var log = ''; function show(a) { var r = ''; for (var i = 0; i < a.length && i < 40; i++) r += (i ? ' ' : '') + (i in a ? (Object.hasOwn(a, i) ? '' : '^') + (a[i] === undefined ? 'u' : String(a[i])) : '_');"
    " return a.length + '[' + r + ']'; }"
    " function v(name, value) { return {valueOf: function () { log += name + ' '; return value; }, toString: function () { log += name + '$ '; return String(value); }}; }"
    " function name(k) { return typeof k === 'symbol' ? k.description.slice(7) : k; }"
    " function seen(o) { return new Proxy(o, {get: function (t, k) { log += 'g:' + name(k) + ' '; return Reflect.get(t, k); }, has: function (t, k) { log += 'h:' + name(k) + ' '; return Reflect.has(t, k); },"
    " set: function (t, k, x) { log += 's:' + name(k) + ' '; t[k] = x; return true; }, deleteProperty: function (t, k) { log += 'd:' + name(k) + ' '; return delete t[k]; }}); }"
    " function like(o) { if (!('length' in o)) o.length = 0; return o; } var P = Array.prototype; function id(x) { return x; } function big(o) { o.length = 2 ** 53 - 1; return o; }";

}  // namespace

TEST(ArrayBuiltins, TheConstructorAndItsFunctions) {
  const Case cases[] = {
      {"show(Array())", "0[]"}, {"show(Array(3))", "3[_ _ _]"}, {"show(Array('3'))", "1[3]"}, {"show(new Array(1, 2))", "2[1 2]"}, {"Array(-1)", "RangeError"}, {"Array(1.5)", "RangeError"}, {"Array(2 ** 32)", "RangeError"},
      {"Array(2 ** 32 - 1).length", "4294967295"}, {"show(Array(undefined))", "1[u]"}, {"Object.getPrototypeOf(Reflect.construct(Array, [], Object)) === Object.prototype", "true"},
      {"Array.isArray([])", "true"}, {"Array.isArray({__proto__: P})", "false"}, {"Array.isArray(P)", "true"}, {"Array.isArray(new Proxy(new Proxy([], {}), {}))", "true"}, {"Array.isArray()", "false"},
      {"(function () { var r = Proxy.revocable([], {}); r.revoke(); return Array.isArray(r.proxy); })()", "TypeError"},
      {"show(Array.of(7))", "1[7]"}, {"show(Array.of.call(Object, 1, 2))", "2[1 2]"}, {"Array.of.call(function (n) { log += n + ' '; this.length = 9; }, 1, 2).length", "2 2"}, {"show(Array.of.call(undefined, 1))", "1[1]"},
      {"show(Array.from('a\\ud83d\\ude00b')).length", "9"}, {"show(Array.from({length: 2, 0: 'a'}))", "2[a u]"}, {"show(Array.from([1, , 3], function (x, i) { return this.k + (x || 0) + i; }, {k: 1}))", "3[2 2 6]"},
      {"Array.from(null)", "TypeError"}, {"Array.from([], 1)", "TypeError"}, {"show(Array.from(5))", "0[]"}, {"Array.from({[Symbol.iterator]: 1})", "TypeError"},
      // A mapper that throws, and an element that cannot be defined, close the iterator.
      {"Array.from({[Symbol.iterator]() { return {next() { return {value: 1}; }, return() { log += 'closed '; return {}; }}; }}, function () { throw 'T'; })", "closed T"},
      {"Array.from.call(function () { return Object.freeze({}); }, {[Symbol.iterator]() { return {next() { return {value: 1}; }, return() { log += 'closed '; return {}; }}; }})", "closed TypeError"},
      {"Array[Symbol.species] === Array", "true"}, {"Object.keys(P).length + typeof P[Symbol.unscopables] + Object.getPrototypeOf(P[Symbol.unscopables])", "0objectnull"},
      {"Reflect.ownKeys(P[Symbol.unscopables]).join()", "at,copyWithin,entries,fill,find,findIndex,findLast,findLastIndex,flat,flatMap,includes,keys,toReversed,toSorted,toSpliced,values"},
      {"P[Symbol.iterator] === P.values", "true"}, {"P.length", "0"},
  };
  check(cases, kPrelude);
}

// The constructor and the literals define their elements: a setter that Array.prototype has for an index is not asked.
TEST(ArrayBuiltins, ElementsAreDefinedPastASetterOfThePrototype) {
  const Case cases[] = {
      {"show(new Array('a', 'b'))", "2[a b]"}, {"show(['a', 'b'])", "2[a b]"}, {"show(Array.of('a', 'b'))", "2[a b]"}, {"show(Array.from('ab'))", "2[a b]"}, {"show(['x', 'y'].concat('z'))", "3[x y z]"},
      {"show(['x', 'y'].map(id))", "2[x y]"}, {"show(['x', 'y'].filter(id))", "2[x y]"}, {"show(['x', 'y'].slice())", "2[x y]"}, {"show([['x', 'y']].flat())", "2[x y]"}, {"show(['y', 'x'].toSorted())", "2[x y]"},
      {"show(['y', 'x'].toReversed())", "2[x y]"}, {"show(['y', 'x'].with(0, 1))", "2[1 x]"}, {"show(['y', 'x'].toSpliced(0, 1))", "1[x]"}, {"['y', 'x'].join()", "y,x"}, {"show(['b', 'a'].sort())", "2[a b]"},
      {"show(['b', 'a'].sort(function (a, b) { return a < b ? -1 : 1; }))", "2[a b]"}, {"show([3, 2, 1, 5, 4].sort().splice(0))", "5[1 2 3 4 5]"},
      // These set: the setter is asked, once for each index that is not the array's own.
      {"(function () { var a = []; a.push(1, 2); return show(a); })()", "0=1 1=2 2[^u ^u]"}, {"(function () { var a = []; a.push(1); return show(a); })()", "0=1 1[^u]"}, {"show(Array(2).fill(5))", "0=5 1=5 2[^u ^u]"},
      {"(function () { var a = []; a.unshift(7); return show(a); })()", "0=7 1[^u]"}, {"(function () { var a = []; a.splice(0, 0, 8, 9); return show(a); })()", "0=8 1=9 2[^u ^u]"},
  };
  check(cases, (std::string(kPrelude) + " [0, 1].forEach(function (i) { Object.defineProperty(P, i, {set: function (x) { log += i + '=' + x + ' '; }, configurable: true}); });").c_str());
}

TEST(ArrayBuiltins, HolesAreSkippedOrReadAsTheMethodSays) {
  const Case cases[] = {
      {"(function () { var n = 0; [1, , 3].forEach(function () { n++; }); return n; })()", "2"}, {"show([1, , 3].map(function (x) { return x * 2; }))", "3[2 _ 6]"}, {"show([1, , 3].filter(function () { return true; }))", "2[1 3]"},
      {"[, 1].every(function (x) { return x === 1; })", "true"}, {"[, 1].some(function (x) { return x === undefined; })", "false"}, {"[, 1, 2].reduce(function (a, b) { return a + b; })", "3"}, {"[, , ].reduce(id)", "TypeError"},
      {"[1, 2, , ].reduceRight(function (a, b) { return a + '-' + b; })", "2-1"}, {"[1, , 2].find(function (x) { return x === undefined; }) + '' + [1, , 2].findIndex(function (x) { return x === undefined; })", "undefined1"},
      {"[1, , 2].findLastIndex(function (x) { return x === undefined; })", "1"}, {"[, ].indexOf(undefined) + '' + [, ].lastIndexOf(undefined) + [, ].includes(undefined)", "-1-1true"}, {"[NaN].indexOf(NaN) + '' + [NaN].includes(NaN) + [-0].includes(0)", "-1truetrue"},
      {"[1, , null, undefined, 2].join('-')", "1----2"}, {"show([3, , 1, undefined, 2].sort())", "5[1 2 3 u _]"}, {"show([3, , 1].toSorted())", "3[1 3 u]"}, {"show([3, , 1].toReversed())", "3[1 u 3]"}, {"show([1, , 3].with(0, 0))", "3[0 u 3]"},
      {"show([1, , 3].toSpliced(0, 1))", "2[u 3]"}, {"show([, 1, , [, 2]].flat())", "2[1 2]"}, {"show([, 1].flatMap(function (x) { return [x, , x]; }))", "2[1 1]"}, {"show([1, , 3].reverse())", "3[3 _ 1]"}, {"show([1, 2, , ].reverse())", "3[_ 2 1]"},
      {"show([1, , 3, 4].copyWithin(0, 1))", "4[_ 3 4 4]"}, {"show([1, 2, , 4].copyWithin(1, 0))", "4[1 1 2 _]"}, {"show([1, , 3].slice(0, 2))", "2[1 _]"}, {"show([1, , 3].concat([, 4], 5))", "6[1 _ 3 _ 4 5]"},
      {"(function () { var a = [1, , 3]; return a.shift() + show(a); })()", "12[_ 3]"}, {"(function () { var a = [, 2]; return a.unshift(0) + show(a); })()", "33[0 _ 2]"}, {"(function () { var a = [1, , , 4]; return show(a.splice(1, 2, 9)) + show(a); })()", "2[_ _]3[1 9 4]"},
      {"show([1, , 3].fill(0, 1, 2))", "3[1 0 3]"}, {"show([...[1, , 3].entries()][1])", "2[1 u]"}, {"[...[1, , 3].keys()].join()", "0,1,2"}, {"(function () { var a = [1, , ]; return a.pop() + show(a); })()", "undefined1[1]"},
  };
  check(cases, kPrelude);
}

// An index the array lacks and its prototype has is there for HasProperty, and what is copied is then the array's own.
TEST(ArrayBuiltins, ElementsOfAPrototypeArePresent) {
  const Case cases[] = {
      {"show([0, , 2].map(id))", "3[0 p 2]"}, {"show([0, , 2].slice())", "3[0 p 2]"}, {"show([0, , 2].concat([5, , 7]))", "6[0 p 2 5 p 7]"}, {"show([2, , 0].sort())", "3[0 2 p]"}, {"show([2, , 0].reverse())", "3[0 ^p 2]"},
      {"(function () { var a = [0, , 2]; return a.shift() + show(a); })()", "02[p 2]"}, {"(function () { var a = [0, , 2]; a.unshift('n'); return show(a); })()", "4[n 0 p 2]"}, {"(function () { var a = [0, , 2]; a.splice(0, 1); return show(a); })()", "2[p 2]"},
      {"show([0, , 2, 3].copyWithin(2, 0))", "4[0 ^p 0 p]"}, {"[0, , 2].indexOf('p')", "1"}, {"[0, , 2].lastIndexOf('p')", "1"}, {"[0, , 2].reduce(function (a, b) { return a + b; }, '')", "0p2"}, {"show([[0, , 2]].flat())", "3[0 p 2]"},
      {"(function () { var a = [0, ,]; return a.pop() + show(a); })()", "p1[0]"}, {"show([0, , 2].toSorted())", "3[0 2 p]"},
      {"(function () { var a = [0, , 2]; Object.defineProperty(P, 1, {get: function () { log += 'get '; return 'q'; }, configurable: true}); var r = show(a.slice()); P[1] = 1; Object.defineProperty(P, 1, {value: 'p', writable: true, configurable: true}); return r; })()", "get 3[0 q 2]"},
  };
  check(cases, (std::string(kPrelude) + " Object.defineProperty(P, 1, {value: 'p', writable: true, configurable: true});").c_str());
}

// Every step the edition has, in its order, and none it does not have.
TEST(ArrayBuiltins, TheStepsAreTheEditionsOwn) {
  const Case cases[] = {
      {"P.at.call(seen(like({length: 2, 1: 'b'})), v('i', -1))", "g:length i g:1 b"}, {"show(P.concat.call(seen(like({length: 1, 0: 'a'}))))", "g:isConcatSpreadable g:toPrimitive g:toString g:toStringTag 1[[object Object]]"},
      {"show(P.concat.call(seen([1, 2])))", "g:constructor g:isConcatSpreadable g:length h:0 g:0 h:1 g:1 2[1 2]"}, {"P.copyWithin.call(seen(like({length: 3, 0: 'a', 2: 'c'})), v('t', 0), v('s', 1), v('e', 3)).length", "g:length t s e h:1 d:0 h:2 g:2 s:1 g:length 3"},
      {"P.every.call(seen(like({length: 3, 0: 1})), id)", "g:length h:0 g:0 h:1 h:2 true"}, {"P.fill.call(seen(like({length: 2})), 5, v('s', 0), v('e', 2)).length", "g:length s e s:0 s:1 g:length 2"},
      {"show(P.filter.call(seen([1, 0]), id))", "g:length g:constructor h:0 g:0 h:1 g:1 1[1]"}, {"P.find.call(seen(like({length: 2})), id)", "g:length g:0 g:1 undefined"}, {"P.findLast.call(seen(like({length: 2})), id)", "g:length g:1 g:0 undefined"},
      {"show(P.flat.call(seen([1, [2]]), v('d', 1)))", "g:length d g:constructor h:0 g:0 h:1 g:1 2[1 2]"}, {"P.includes.call(seen(like({length: 2})), 1, v('f', 0))", "g:length f g:0 g:1 false"}, {"P.includes.call(seen(like({length: 0})), 1, v('f', 0))", "g:length false"},
      {"P.indexOf.call(seen(like({length: 2, 1: 1})), 1, v('f', 0))", "g:length f h:0 h:1 g:1 1"}, {"P.join.call(seen(like({length: 2, 0: v('a', 1)})), v('s', '-'))", "g:length s$ g:0 a$ g:1 1-"}, {"P.lastIndexOf.call(seen(like({length: 2, 0: 1})), 1, v('f', -1))", "g:length f h:1 h:0 g:0 0"},
      {"show(P.map.call(seen([1, 2]), id))", "g:length g:constructor h:0 g:0 h:1 g:1 2[1 2]"}, {"P.pop.call(seen(like({length: 2, 1: 'x'})))", "g:length g:1 d:1 s:length x"}, {"P.pop.call(seen(like({})))", "g:length s:length undefined"},
      {"P.push.call(seen(like({length: 1})), 'a', 'b')", "g:length s:1 s:2 s:length 3"}, {"P.reduce.call(seen(like({length: 3, 1: 1, 2: 2})), function (a, b) { return a + b; })", "g:length h:0 h:1 g:1 h:2 g:2 3"},
      {"P.reverse.call(seen(like({length: 5, 0: 'a', 3: 'b'}))).length", "g:length h:0 g:0 h:4 d:0 s:4 h:1 h:3 g:3 s:1 d:3 g:length 5"}, {"P.shift.call(seen(like({length: 3, 0: 'a', 2: 'c'})))", "g:length g:0 h:1 d:0 h:2 g:2 s:1 d:2 s:length a"},
      {"show(P.slice.call(seen([1, , 3]), v('s', 1), v('e', 3)))", "g:length s e g:constructor h:1 h:2 g:2 2[_ 3]"}, {"P.sort.call(seen(like({length: 3, 0: 'b', 2: 'a'}))).length", "g:length h:0 g:0 h:1 h:2 g:2 s:0 s:1 d:2 g:length 3"},
      {"show(P.splice.call(seen([1, 2, 3]), v('s', 0), v('c', 1), 8, 9))", "g:length s c g:constructor h:0 g:0 h:2 g:2 s:3 h:1 g:1 s:2 s:0 s:1 s:length 1[1]"},
      {"show(P.splice.call(seen([1, 2, 3]), 0, 2))", "g:length g:constructor h:0 g:0 h:1 g:1 h:2 g:2 s:0 d:2 d:1 s:length 2[1 2]"}, {"show(P.toReversed.call(seen(like({length: 2, 0: 1}))))", "g:length g:1 g:0 2[u 1]"},
      {"show(P.toSorted.call(seen(like({length: 2, 0: 2, 1: 1}))))", "g:length g:0 g:1 2[1 2]"}, {"show(P.toSpliced.call(seen(like({length: 2, 0: 2, 1: 1})), v('s', 1), v('c', 0), 7))", "g:length s c g:0 g:1 3[2 7 1]"},
      {"P.toString.call(seen(like({length: 1, join: function () { return this.length; }})))", "g:join g:length 1"}, {"P.toString.call(seen({}))", "g:join g:toStringTag [object Object]"}, {"P.unshift.call(seen(like({length: 2, 1: 'x'})), 'n')", "g:length h:1 g:1 s:2 h:0 d:1 s:0 s:length 3"},
      {"P.unshift.call(seen(like({length: 1})))", "g:length s:length 1"}, {"show(P.with.call(seen(like({length: 2, 0: 1})), v('i', 1), 5))", "g:length i g:0 2[1 5]"}, {"P.with.call(like({length: 2}), 2, 5)", "RangeError"}, {"P.with.call(like({length: 2}), -3, 5)", "RangeError"},
      {"P.toLocaleString.call(seen(like({length: 3, 0: {toLocaleString: function () { log += arguments.length + ' '; return 'L'; }}, 1: null})))", "g:length g:0 0 g:1 g:2 L,,"}, {"[1, 2.5, 'a'].toLocaleString()", "1,2.5,a"},
      // The callback is asked for before anything is read past the length, and what is null or undefined has no methods.
      {"P.forEach.call(seen(like({length: 1})))", "g:length TypeError"}, {"P.sort.call(seen(like({length: 1})), 1)", "TypeError"}, {"P.toSorted.call(seen(like({length: 1})), null)", "TypeError"}, {"P.join.call(null)", "TypeError"}, {"P.values.call(undefined)", "TypeError"},
  };
  check(cases, kPrelude);
}

// A species is asked where the edition asks, and may answer an object that is no array, one that refuses, or one whose
// constructor is another realm's.
TEST(ArrayBuiltins, TheSpeciesMayAnswerAnything) {
  const Case cases[] = {
      {"make(function (n) { log += 'new(' + n + ',' + arguments.length + ') '; this.k = 1; }).map(id).k", "new(3,1) 1"}, {"make(function (n) { log += 'new(' + n + ') '; }).filter(id).length", "new(0) undefined"},
      {"make(function (n) { log += 'new(' + n + ') '; }).slice(1).length", "new(2) 2"}, {"make(function (n) { log += 'new(' + n + ') '; }).splice(0, 2).length", "new(2) 2"}, {"make(function (n) { log += 'new(' + n + ') '; }).concat(4).length", "new(0) 4"},
      {"make(function (n) { log += 'new(' + n + ') '; }).flat()[2]", "new(0) 3"}, {"make(function (n) { log += 'new(' + n + ') '; }).flatMap(id)[0]", "new(0) 1"},
      {"make(function () { return Object.freeze({}); }).map(id)", "TypeError"}, {"make(function () { return Object.freeze([]); }).slice()", "TypeError"}, {"make(function () { return Object.defineProperty({}, 'length', {value: 0}); }).slice()", "TypeError"},
      {"make(undefined).map(id) instanceof Array", "true"}, {"make(null).map(id) instanceof Array", "true"}, {"make(1).map(id)", "TypeError"}, {"make(id).map(id) === undefined", "false"}, {"make((function () { return () => 0; })()).map(id)", "TypeError"},
      {"(function () { var a = [1]; a.constructor = 1; return a.map(id); })()", "TypeError"}, {"(function () { var a = [1]; a.constructor = undefined; return show(a.map(id)); })()", "1[1]"},
      // The species' own answer is the array that is read, and an array it answers grows under the walk.
      {"(function () { var a = make(function () { return a; }); return show(a.map(function (x) { return x * 2; })); })()", "3[2 4 6]"}, {"(function () { var a = make(function () { return a; }); return show(a.slice(1)); })()", "2[2 3]"},
      {"(function () { var a = make(function () { return a; }); return show(a.concat(9)); })()", "4[1 2 3 9]"}, {"(function () { var a = make(function () { a.length = 1; return []; }); return show(a.slice()); })()", "3[1 _ _]"},
      // A species that is not asked.
      {"make(function () { log += 'asked '; }).toSorted().length + make(function () { log += 'asked '; }).with(0, 1).length + make(function () { log += 'asked '; }).toReversed().length", "9"},
      {"(function () { class A extends Array {} var a = A.of(1, 2); return [a.map(id) instanceof A, a.slice() instanceof A, a.concat() instanceof A, a.toSorted() instanceof A, a.length].join(); })()", "true,true,true,false,2"},
  };
  check(cases, (std::string(kPrelude) + " function make(species) { var a = [1, 2, 3]; a.constructor = {[Symbol.species]: species}; return a; }").c_str());
}

// The length is read once and an element when its turn comes: what the callback adds past the length is not visited, what it
// deletes is skipped and what it changes is seen changed.
TEST(ArrayBuiltins, TheCallbackMayChangeTheArray) {
  const Case cases[] = {
      {"walk([1, 2, 3], function (a, x) { a.push(x); })", "1 2 3 6"}, {"walk([1, 2, 3], function (a) { a.length = 2; })", "1 2 2"}, {"walk([1, 2, 3], function (a) { a.length = 0; })", "1 0"}, {"walk([1, 2, 3], function (a) { delete a[1]; })", "1 3 3"},
      {"walk([1, , 3], function (a) { a[1] = 9; })", "1 9 3 3"}, {"walk([1, , , , 5], function (a, x, i) { if (i === 0) a[2] = 7; if (i === 2) a[3] = 8; })", "1 7 8 5 5"}, {"walk([1, 2, 3], function (a) { a.shift(); })", "1 3 1"},
      {"walk([1, 2, 3], function (a) { a.unshift(0); })", "1 1 1 6"}, {"walk([1, 2, 3], function (a, x, i) { if (i === 0) Object.defineProperty(a, 1, {get: function () { log += 'get '; return 'G'; }}); })", "1 get G 3 3"},
      {"walk([1, 2], function (a, x) { a[4000000000] = x; })", "1 2 4000000001"}, {"[1, 2, 3].reduce(function (a, x, i, o) { o.length = 0; return a + x; })", "3"}, {"[3, 2, 1].reduceRight(function (a, x, i, o) { o[0] = 9; return a + x; })", "12"},
      {"show([1, 2, 3].map(function (x, i, o) { o.length = 1; return x; }))", "3[1 _ _]"}, {"show([1, 2, 3].filter(function (x, i, o) { o[i] = 0; return x; }))", "3[1 2 3]"}, {"[1, 2, 3].find(function (x, i, o) { o.length = 0; return x === undefined; })", "undefined"},
      {"(function () { var a = [1, 2, 3], r = ''; for (var x of a) { r += x; if (a.length < 6) a.push(x + 3); } return r; })()", "123456"}, {"(function () { var a = [1, 2], i = a.values(); i.next(); i.next(); i.next(); a.push(3); return i.next().done; })()", "true"},
      {"[1, 2, 3].join({toString: function () { return '-'; }})", "1-2-3"}, {"(function () { var a = [{toString: function () { a.length = 1; return 'x'; }}, 2, 3]; return a.join(); })()", "x,,"},
      {"(function () { var a = [1, 2, 3, 4]; return show(a.slice(0, {valueOf: function () { a.length = 2; return 4; }})); })()", "4[1 2 _ _]"}, {"(function () { var a = [1, 2, 3, 4]; return show(a.fill(0, {valueOf: function () { a.length = 1; return 0; }})); })()", "4[0 0 0 0]"},
      {"(function () { var a = [1, 2, 3, 4]; return show(a.copyWithin({valueOf: function () { a.length = 2; return 0; }}, 1)); })()", "2[2 _]"}, {"(function () { var a = [1, 2, 3]; return a.indexOf(undefined, {valueOf: function () { a.length = 0; return 0; }}); })()", "-1"},
      {"(function () { var a = [1, 2, 3]; return a.includes(undefined, {valueOf: function () { a.length = 0; return 0; }}); })()", "true"}, {"[1, 2, 3].forEach(function (x) { log += x + ' '; if (x === 2) throw 'T'; })", "1 2 T"},
      {"(function () { 'use strict'; return [1].map(function () { return this === undefined; })[0]; })()", "true"}, {"[1].map(function () { return typeof this; }, 1)[0]", "object"},
  };
  check(cases, (std::string(kPrelude) + " function walk(a, f) { a.forEach(function (x, i) { log += x + ' '; f(a, x, i); }); return a.length; }").c_str());
}

// The sort is stable, sorts what it collected, and takes any comparator: one that is inconsistent or not finite gives some
// order of the same elements, and one that throws leaves the array as the comparator left it.
TEST(ArrayBuiltins, SortTakesAnyComparator) {
  const Case cases[] = {
      {"[10, 9, 1, -1, -0, 0.5, 1e21, 1e-7, 'b', null, true, [2], undefined].sort().join()", "-1,0,0.5,1,10,1e+21,1e-7,2,9,b,,true,"}, {"['\\uffff', '\\ud83d\\ude00', 'a', 'ab', ''].sort().map(escape).join()", ",a,ab,%uD83D%uDE00,%uFFFF"},
      {"stable(5)", "true"}, {"stable(17)", "true"}, {"stable(100)", "true"}, {"stable(LONG)", "true"}, {"many.slice().sort(cmp).join() === many.toSorted(cmp).join()", "true"}, {"ordered(many.slice().sort(cmp), cmp)", "true"},
      {"ordered(many.slice().sort(cmp).sort(function (a, b) { return cmp(b, a); }), function (a, b) { return cmp(b, a); })", "true"}, {"same(many.slice().sort(function () { return -1; }))", "true"}, {"same(many.slice().sort(function () { return NaN; }))", "true"},
      {"many.slice().sort(function () { return NaN; }).join() === many.join()", "true"}, {"many.slice().sort(function () {}).join() === many.join()", "true"}, {"(function () { var n = 0; return same(many.slice().sort(function () { return (n = (n * 7 + 3) % 5) - 2; })); })()", "true"},
      {"[2, 1].sort(function () { return {valueOf: function () { log += 'c '; return 1; }}; }).length", "c 2"}, {"[2, 1].sort(function () { return 1n; })", "TypeError"}, {"[1, Symbol()].sort()", "TypeError"},
      {"(function () { var a = [3, 2, 1]; try { a.sort(function () { throw 'T'; }); } catch (e) { return e + show(a); } })()", "T3[3 2 1]"}, {"(function () { var a = [3, 2, 1]; a.sort(function (x, y) { a.length = 0; return x - y; }); return show(a); })()", "3[1 2 3]"},
      {"(function () { var a = [3, 2, 1]; a.sort(function (x, y) { a[0] = 9; a.push(7); return x - y; }); return a.slice(0, 3).join() + (a.length > 3); })()", "1,2,3true"}, {"(function () { var a = [2, 1]; a.sort(function (x, y) { Object.freeze(a); return x - y; }); })()", "TypeError"},
      {"[undefined, 3, undefined, 1].sort(function (a, b) { if (a === undefined || b === undefined) log += 'asked '; return a - b; }).join('-')", "1-3--"}, {"(function () { var a = [2, 1]; return a.sort(function (x, y) { return a.sort().length && x - y; }).join(); })()", "1,2"},
      {"P.sort.call(seen(like({length: 1, 0: 'a'}))).length", "g:length g:length 1"}, {"P.sort.call(seen([,]), cmp).length", "g:length g:length 1"}, {"Object.isFrozen(Object.freeze([1]).sort())", "true"},
      {"Object.freeze([2, 1]).sort()", "TypeError"}, {"Object.freeze([1]).sort(1)", "TypeError"}, {"[].sort() === [].sort()", "false"},
      {"P.sort.call({length: 3, 0: 'b', 1: 'a'})[0]", "a"}, {"show([3, 1, 2].sort(undefined))", "3[1 2 3]"}, {"[1, 2].sort({})", "TypeError"},
      // Conversions of what is neither a string nor a Number: each once.
      {"[v('a', 2), 5, v('b', 1), v('c', 3)].sort().length", "a$ b$ c$ 4"},
  };
  check(cases, (std::string(kPrelude) + " var LONG = " + (tortured() ? "70" : "1000") + ", many = []; for (var i = 0; i < Math.min(LONG, 300); i++) many.push((i * 7919) % 211); function cmp(a, b) { return a - b; }"
      " function ordered(a, c) { for (var i = 1; i < a.length; i++) if (c(a[i - 1], a[i]) > 0) return false; return true; } function same(a) { return a.slice().sort(cmp).join() === many.slice().sort(cmp).join(); }"
      " function stable(n) { var a = []; for (var i = 0; i < n; i++) a.push({k: (i * 31) % 7, i: i}); a.sort(function (x, y) { return x.k - y.k; });"
      " for (var i = 1; i < n; i++) if (a[i - 1].k > a[i].k || (a[i - 1].k === a[i].k && a[i - 1].i > a[i].i)) return false; return true; }").c_str());
}

// A list in order, in reverse, or of a few runs costs about as many comparisons as it has elements; any other, n log2 n.
TEST(ArrayBuiltins, SortComparesNoMoreThanItMust) {
  Machine m;
  Eval(m, "function count(n, f) { var c = 0, a = []; for (var i = 0; i < n; i++) a.push(f(i, n)); a.sort(function (x, y) { c++; return x - y; }); for (var i = 1; i < n; i++) if (a[i - 1] > a[i]) return -1; return c; } 0;");
  EXPECT_EQ(Eval(m, "count(1000, function (i) { return i; });"), "999");
  EXPECT_EQ(Eval(m, "count(1000, function (i, n) { return n - i; });"), "999");
  EXPECT_EQ(Eval(m, "count(1000, function () { return 1; });"), "999");
  EXPECT_EQ(Eval(m, "var c = count(1024, function (i) { return i < 512 ? i : i - 512; }); c > 1000 && c < 2100;"), "true");
  EXPECT_EQ(Eval(m, "var c = count(1024, function (i) { return (i * 7919) % 1031; }); c > 5000 && c <= 10240;"), "true");
}

// Lengths at the edges: an index past 2^32 - 2 is an ordinary key, and past 2^53 - 1 there is none.
TEST(ArrayBuiltins, TheGreatestLengths) {
  const Case cases[] = {
      {"P.push.call(big({}), 1)", "TypeError"}, {"P.push.call(big({}))", "9007199254740991"}, {"P.unshift.call(big({}), 1)", "TypeError"}, {"P.concat.call([], big({[Symbol.isConcatSpreadable]: true}), 1)", "TypeError"}, {"P.splice.call(big({}), 0, 0, 1)", "TypeError"},
      {"P.pop.call({length: 2 ** 53 + 9, 9007199254740990: 'z'})", "z"}, {"(function () { var o = {length: 4294967295}; P.push.call(o, 'a', 'b'); return o[4294967296] + o.length; })()", "b4294967297"},
      {"(function () { var a = []; a.length = 4294967295; try { a.push('x', 'y'); } catch (e) { return e.name + a[4294967295] + a[4294967296] + a.length; } })()", "RangeErrorxy4294967295"},
      {"P.map.call({length: 2 ** 32}, id)", "RangeError"}, {"P.slice.call(big({}), 0)", "RangeError"}, {"P.toReversed.call({length: 2 ** 32})", "RangeError"}, {"P.toSpliced.call(big({}), 0, 0, 1)", "TypeError"}, {"P.with.call({length: 2 ** 32}, 0, 0)", "RangeError"},
      {"P.toSorted.call({length: 2 ** 32})", "RangeError"}, {"P.at.call({length: 2 ** 53 - 1, 9007199254740990: 'z'}, -1)", "z"}, {"P.lastIndexOf.call({length: 2 ** 53 - 1, 5: 'z'}, 'z')", "5"}, {"P.join.call({length: -5, 0: 1})", ""}, {"P.join.call({length: NaN, 0: 1})", ""},
      {"(function () { var a = []; a[4294967295] = 1; a[4294967294] = 2; return a.length + '/' + a.indexOf(1) + a.indexOf(2); })()", "4294967295/-14294967294"},
      {"[1, 2, 3].at(Infinity) + '' + [1, 2, 3].at(-Infinity) + [1, 2, 3].at(NaN) + [1, 2, 3].at(-0.5)", "undefinedundefined11"}, {"show([1, 2, 3].splice(-Infinity, Infinity))", "3[1 2 3]"}, {"show([1, 2, 3].splice())", "0[]"}, {"show([1, 2, 3].splice(1))", "2[2 3]"},
      {"show([1, 2, 3].splice(undefined))", "3[1 2 3]"}, {"show([1, 2, 3].splice(1, undefined))", "0[]"}, {"[1, 2, 1].lastIndexOf(1, undefined)", "0"}, {"[1, 2, 1].lastIndexOf(1)", "2"}, {"[1].lastIndexOf(1, -5) + '' + [1].indexOf(1, 5)", "-1-1"},
  };
  check(cases, kPrelude);
}

// An array as long as an array can be, with a few elements, is walked by the elements it has: the fuel of each method is that
// of its elements, whatever the length says.
TEST(ArrayBuiltins, ASparseArrayCostsItsElements) {
  const char * const calls[] = {
      "a.forEach(function () { n++; })", "a.some(function () { n++; })", "a.every(function () { return ++n; })", "a.map(id).length", "a.filter(id).length", "a.reduce(function (x, y) { return x + y; })", "a.reduceRight(function (x, y) { return x + y; })",
      "a.indexOf(0)", "a.lastIndexOf(0)", "a.flat().length", "a.flatMap(id).length", "a.slice().length", "a.slice().sort().length", "a.slice().reverse().length", "a.slice().shift()", "a.slice().copyWithin(0, 9).length", "a.slice().splice(5).length", "a.slice().pop()",
      "a.concat().length", "a.join('').length", "P.sort.call(o).length", "P.reverse.call(o).length", "P.shift.call(o)", "P.splice.call(o, 3, 1).length", "P.copyWithin.call(o, 0, 9).length", "P.join.call(o, '')"};
  for (bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, "var P = Array.prototype, n = 0; function id(x) { return x; } var a = [1, 2]; a[7000] = 3; a[4000000000] = 4; a.length = 4294967295; var o = {length: 9007199254740991, 0: 'a', 5: 'b', 9007199254740000: 'c'}; 0;");
    for (const char * call : calls) {
      const uint64_t before = grcore_context_fuel_used(m.w.ctx);
      const std::string got = Eval(m, std::string("var r; try { r = ") + call + "; } catch (e) { r = 'threw ' + e.name; } String(r);");
      EXPECT_NE(got.compare(0, 5, "threw"), 0) << call << " -> " << got;
      EXPECT_LT(grcore_context_fuel_used(m.w.ctx) - before, 4000u) << call << (general ? " (general)" : "");
    }
    EXPECT_EQ(Eval(m, "n;"), "12");
  }
}

// A pop of a sparse array takes away its last element, not a walk of all of them.
TEST(ArrayBuiltins, APopOfASparseArrayDoesNotWalkIt) {
  Machine m;
  Eval(m, "var a = [], s = 0; for (var i = 0; i < 6000; i++) a[i * 3000] = i; for (var i = 0; i < 20; i++) a.push(i); 0;");
  const uint64_t before = grcore_context_fuel_used(m.w.ctx);
  EXPECT_EQ(Eval(m, "for (var i = 0; i < 20; i++) { s += a.pop(); } s + '/' + a.length;"), "190/17997001");
  EXPECT_LT(grcore_context_fuel_used(m.w.ctx) - before, 4000u);
}

// The edition's steps for an array that holds itself do not end. join, toString and toLocaleString answer the empty String
// for an object whose join is under way, before they read it or convert the separator, as every browser does; the list is one
// for the three, and an object that is only there twice is not one that holds itself. An object leaves the list however its
// join ends.
TEST(ArrayBuiltins, AnArrayInsideItsOwnJoinIsTheEmptyString) {
  const Case cases[] = {
      {"a.join()", "1,,2"}, {"a.toString()", "1,,2"}, {"a.toLocaleString()", "1,,2"}, {"'' + a", "1,,2"}, {"a.join('-')", "1--2"},
      {"b.join('-') + '|' + c.join('+')", "3-4,|4+3,"},
      {"eval(`var d = [1, 2]; [d, d, [d]].join('-')`)", "1,2-1,2-1,2"},
      {"eval(`var e = ['x']; e.push({toLocaleString() { return '<' + e.join() + '>'; }}); e.toLocaleString()`)", "x,<>"},
      {"eval(`var e = ['x']; e.push({toString() { return '<' + e.toLocaleString() + '>'; }}); e.join()`)", "x,<>"},
      {"eval(`var o = {length: 2, 0: 'x', toString: P.join}; o[1] = o; P.join.call(o)`)", "x,"},
      {"eval(`var e = ['x'], p = new Proxy(e, {}); e.push(p); e.join() + '|' + p.join()`)", "x,x,|x,"},
      {"eval(`var e = ['x'], p = new Proxy(e, {get(t, k) { if (typeof k === 'string') log += k + ' '; return t[k]; }});"
       " e.push({toString() { log += '( '; var r = P.join.call(p, {toString() { log += 'separator'; }}); log += ') '; return '<' + r + '>'; }}); P.join.call(p)`)",
          "length 0 1 ( ) x,<>"},
      {"eval(`var e = [1, 2]; e.join({toString() { return '<' + e.join() + '>'; }})`)", "1<>2"},
      {"eval(`var e = [{toString() { throw 'T'; }}]; try { e.join(); } catch (x) {} e[0] = 5; e.join()`)", "5"},
      {"eval(`var e = [{toString() { throw 'T'; }}], f = [e]; try { f.join(); } catch (x) {} e[0] = 5; f.join() + e.join()`)", "55"},
      {"eval(`var e = [{toString() { throw 'T'; }}], f = ['y', {toString() { try { e.join(); } catch (x) {} e[0] = 6; return e.join() + f.join(); }}]; f.join()`)", "y,6"},
      {"eval(`var e = [1], g = (function* () { yield e.join(); yield 'g'; })(); e.push({toString() { return '<' + g.next().value + '>'; }}); e.join() + '|' + e.join()`)",
          "1,<>|1,<g>"},
      {"eval(`var e = [1]; e.push([[[e]], 2]); e.join()`)", "1,,2"},
      {"a.flat(3).length", "9"}, {"a.length", "3"},
  };
  check(cases, (std::string(kPrelude) + " var a = [1]; a.push(a, 2); var b = [3], c = [4, b]; b.push(c);").c_str());
}

// flat keeps no such list, in any engine: an array that holds itself is a RangeError at the call depth, and so is a join of
// arrays nested past it. The join after it is as before.
TEST(ArrayBuiltins, ArraysNestedPastTheCallDepthAreARangeError) {
  WorldConfig config;
  config.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_CALL_DEPTH, 200), GLECMA_OK); };
  Machine m(config);
  Eval(m, "function name(f) { try { return f(); } catch (e) { return e.name; } } var a = [1]; a.push(a); var e = [1]; for (var i = 0; i < 200; i++) e = [e]; 0;");
  EXPECT_EQ(Eval(m, "name(function () { return a.flat(Infinity); });"), "RangeError");
  EXPECT_EQ(Eval(m, "name(function () { return e.join(); });"), "RangeError");
  EXPECT_EQ(Eval(m, "e[0].length = 0; [e.join(), a.join(), String(a)].join('/');"), "/1,/1,");
}

// limited(f): the call of an endless f under a fuel budget of its own, which ends f and nothing else.
GLECMA_Result limited(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle arguments, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GRCORE_Stack * stack = grcore_context_stack(glecma_agent_context(agent));
  GRCORE_BudgetScope scope = {0};
  GLECMA_Handle args = GLECMA_NO_HANDLE;
  GLECMA_Value f = GLECMA_UNDEFINED;
  EXPECT_EQ(glecma_slots_get(agent, arguments, 0, &f), GLECMA_OK);
  EXPECT_EQ(grcore_budget_scope_open(stack, 3000, GRCORE_SCOPE_POLICY_UNWIND, &scope), GRCORE_OK);
  EXPECT_EQ(glecma_slots_new(agent, 0, &args, failure), GLECMA_OK);
  GLECMA_Outcome inner = GLECMA_OUTCOME_INIT;
  char lo[16];
  (void)glecma_interp_reenter(agent, hold(agent, f), GLECMA_NO_HANDLE, args, lo, lo + sizeof(lo), &inner, failure);
  EXPECT_TRUE(grcore_budget_scope_exhausted(stack, scope));
  size_t popped = 0;
  EXPECT_EQ(grcore_budget_scope_unwind(stack, scope, &popped), GRCORE_OK);
  return glecma_done_value(agent, out, glecma_number(-1), failure);
}

// A join that a budget ended is over: the array is joined again in full, by the run's next step when the budget was that of
// a nested call alone, and by the next run when the whole run was ended.
TEST(ArrayBuiltins, AJoinThatALimitEndedIsNotUnderWay) {
  Machine m;
  m.opaque_natives = true;
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 1, "limited", limited};
  GLECMA_Handle native = GLECMA_NO_HANDLE, global = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(m.w.agent, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
  ASSERT_TRUE(set_value(m.w.agent, global, name_key(m.w.agent, "limited"), native));
  EXPECT_EQ(Eval(m, "var b = ['b', {toString() { for (;;); }}], c = ['c', {toString() { limited(function () { b.join(); }); b[1] = 'x'; return b.join() + c.join(); }}]; c.join('+');"),
      "c+b,x");
  m.resume_pauses = false;
  uint64_t scope = 0;
  ASSERT_EQ(grcore_context_fuel_scope_open(m.w.ctx, 3000, GRCORE_SCOPE_POLICY_UNWIND, &scope), GRCORE_OK);
  EXPECT_EQ(m.Run("b[1] = {toString() { for (;;); }}; [b].join();").result, GRCORE_ERR_LIMIT);
  (void)grcore_context_fuel_scope_close(m.w.ctx, scope);
  EXPECT_EQ(Eval(m, "b[1] = 'y'; [b].join();"), "b,y");
  EXPECT_TRUE(glecma_value_is_undefined(glecma_agent_root(m.w.agent, GLECMA_ROOT_JOINING)));
}

// The longest string: join gives it, and one unit more is a RangeError, thrown when the length so far says so and before the
// elements after are read; the length of the array alone can be enough.
TEST(ArrayBuiltins, AJoinPastTheLongestStringIsARangeError) {
  WorldConfig config;
  config.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_STRING_UNITS, 1000), GLECMA_OK); };
  Machine m(config);
  Eval(m, "var x = 'x'.repeat(500), n = 0, P = Array.prototype; function size(f) { n = 0; try { return f().length; } catch (e) { return e.name + n; } } 0;");
  for (const Case & c : {Case{"[x, x].join('')", "1000"}, Case{"[x, x].join()", "RangeError0"}, Case{"[x, x + 'a'].join('')", "RangeError0"}, Case{"Array(1001).join('a')", "1000"}, Case{"Array(1002).join('a')", "RangeError0"},
           Case{"Array(501).join('ab')", "1000"}, Case{"Array(502).join('ab')", "RangeError0"}, Case{"Array(5000).join('')", "0"}, Case{"[x, x].toString()", "RangeError0"}, Case{"[x, x].toLocaleString()", "RangeError0"},
           Case{"P.join.call({length: 2 ** 53 - 1})", "RangeError0"}, Case{"P.join.call({length: 2 ** 53 - 1, 7: 'a'}, '')", "1"}, Case{"[x, x, x, {toString: function () { n++; return ''; }}].join('')", "RangeError0"},
           Case{"[{toString: function () { n++; return x; }}, x, 'a', 'b'].join('')", "RangeError1"}, Case{"[1, , null].join(x)", "RangeError0"}}) {
    EXPECT_EQ(Eval(m, std::string("String(size(function () { return ") + c.source + "; }));"), c.value) << c.source;
  }
}

// An operation on many elements that does not fit pauses where it is refused, and with the budget raised ends in the answer it
// has with room: a run of elements that was moved in part is not moved again.
TEST(ArrayBuiltins, ADenseOperationPastTheBudgetResumesToItsAnswer) {
  const std::string make = std::string("var n = ") + (tortured() ? "120" : "1500") + "; var a = []; for (var i = 0; i < n; i++) a.push((i * 7919) % 3001); function sum(x) { var s = x.length, n = 0; for (var i = 0; i < x.length; i++) s = (s * 31 + x[i]) % 1000003; return s; } ";
  const char * const programs[] = {
      "sum(a.slice(1))", "sum(a.concat(a, [1], a))", "sum(a.map(function (x) { return x + 1; }))", "a.unshift(1, 2, 3); sum(a)", "a.splice(5, 0, 1, 2); sum(a)", "sum(a.splice(5, n >> 1)) + sum(a)", "a.sort(); sum(a)",
      "a.sort(function (x, y) { return x - y; }); sum(a)", "a.join('--').length + a.join()", "sum(Array(n).fill(4))", "sum(a.toSorted()) + sum(a.toReversed()) + sum(a.with(5, 6)) + sum(a.toSpliced(3, 4, 5))", "sum([a, a].flat())",
      "sum(Array.from(a)) + sum(Array.of.apply(null, a.slice(0, 200)))"};
  WorldConfig config;
  config.reserve = 0;
  size_t paused = 0;
  for (const char * program : programs) {
    Copies<Machine> machines([config] { return std::make_unique<Machine>(config); });
    const std::string source = make + program + ";";
    const std::string expected = machines.step([&](Machine & m, StepResult & out) { out.text = m.Run(source).text; }).text;
    ASSERT_FALSE(expected.empty()) << program;
    for (uint64_t room = 4096; !HasFailure(); room += room / (tortured() ? 1 : 2)) {
      ASSERT_LT(room, 256u << 20) << program;
      const StepResult out = machines.step([&](Machine & m, StepResult & result) {
        m.room = room;
        const Ran ran = m.Run(source);
        result.n[0] = m.pauses;
        result.n[1] = ran.result == GRCORE_OK;
        if (ran.result == GRCORE_OK) {
          EXPECT_EQ(ran.text, expected) << program << " with room " << room;
        } else {
          EXPECT_EQ(grcore_context_unwind_reason(m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << program << " with room " << room;
        }
      });
      paused += out.n[0] != 0;
      if (out.n[0] == 0 && out.n[1] != 0) {
        break;
      }
    }
  }
  EXPECT_GE(paused, tortured() ? 13u : 60u);
}

TEST(ArrayBuiltins, TheIterator) {
  const Case cases[] = {
      {"Object.prototype.toString.call([].values())", "[object Array Iterator]"}, {"[].values().next.call({})", "TypeError"}, {"[].values().next.call(''[Symbol.iterator]())", "TypeError"}, {"[...P.entries.call({length: 2, 0: 'a'})].join('|')", "0,a|1,"},
      {"(function () { var i = P.values.call(seen(like({length: 1, 0: 'a'}))); log += 'made '; i.next(); i.next(); return i.next().done; })()", "made g:length g:0 g:length true"}, {"[...P.keys.call('ab')].join()", "0,1"},
      {"Reflect.ownKeys([].values()).length + '' + Reflect.ownKeys(Object.getPrototypeOf([].values())).length", "02"}, {"(function () { var i = [1].entries(), r = i.next().value; return Array.isArray(r) + '' + r.length; })()", "true2"},
  };
  check(cases, kPrelude);
}

// A receiver, an argument and a species of another realm: the result is this realm's own but for a constructor that is another
// realm's Array, which the edition passes over.
TEST(ArrayBuiltins, AnotherRealmsArrays) {
  for (bool general : {false, true}) {
    Machine m;
    GLECMA_Handle second = GLECMA_NO_HANDLE, ours = GLECMA_NO_HANDLE, theirs = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_realm_set_current(m.w.agent, m.realm, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &ours, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_realm_global_object(m.w.agent, second, &theirs, nullptr), GLECMA_OK);
    ASSERT_TRUE(put(m.w.agent, ours, name_key(m.w.agent, "OTHER"), 0));
    ASSERT_TRUE(set_value(m.w.agent, ours, name_key(m.w.agent, "OTHER"), theirs)); // the other realm's global object
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    const Case cases[] = {
        {"Array.isArray(OTHER.Array.of(1)) + '' + (OTHER.Array === Array)", "truefalse"},
        // The constructor of the receiver is another realm's Array: a plain array of the method's own realm.
        {"[].map.call(OTHER.Array.of(1), String) instanceof Array", "true"}, {"[].slice.call(OTHER.Array.of(1)) instanceof Array", "true"}, {"[].concat.call(OTHER.Array.of(1)) instanceof Array", "true"},
        {"OTHER.Array.prototype.map.call([1], String) instanceof OTHER.Array", "true"}, {"[0].concat(OTHER.Array.of(1, 2)).length", "3"}, {"[[0], OTHER.Array.of(1, 2)].flat().join()", "0,1,2"},
        // A subclass of the other realm's Array is a species like any, and an error is of the realm of the method.
        {"(function () { class A extends OTHER.Array {} return [].map.call(A.of(1), String) instanceof A; })()", "true"},
        {"(function () { try { OTHER.Array.prototype.map.call([1]); } catch (e) { return (e instanceof TypeError) + '' + (e instanceof OTHER.TypeError); } })()", "falsetrue"},
        {"OTHER.Array.prototype.push.call([1], 2) + OTHER.Array.prototype.pop.call([1, 5]) + OTHER.Array.prototype.join.call([1, 2])", "71,2"},
        {"OTHER.Array.of(3, 1, 2).sort().join() + [3, 1].toSorted.call(OTHER.Array.of(2, 1)).join()", "1,2,31,2"},
    };
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("String(") + c.source + ");"), c.value) << c.source << general;
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
