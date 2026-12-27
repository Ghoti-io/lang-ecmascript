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
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// Cells of the adversarial matrix (documentation/adversarial-matrix.tsv) that the harness over every function row
// (test_adversarial.cpp) does not reach: each program is one class of attack against the built-ins of the groups named
// beside it.

#include <gtest/gtest.h>

#include "../script_machine.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <cstdlib>
#include <string>
#include <utility>

using glecma_test::Eval;
using glecma_test::Machine;
using glecma_test::Ran;
using glecma_test::data_desc;
using glecma_test::define;
using glecma_test::name_key;

namespace {

bool Tortured() { return std::getenv("GRHEAP_TORTURE") != nullptr || std::getenv("GRHEAP_MARK_TORTURE") != nullptr; }

void Each(std::initializer_list<std::pair<const char *, const char *>> programs) {
  for (const auto & program : programs) {
    Machine m;
    SCOPED_TRACE(program.first);
    EXPECT_EQ(Eval(m, program.first), program.second);
  }
}

}  // namespace

// Getter and conversion re-entrancy: an argument list that an index getter shortens (F, R).
TEST(Matrix, AnArgumentListThatShrinksWhileItIsRead) {
  Each({{"function mk() { var a = [1, 2, 3]; Object.defineProperty(a, 0, {get: function () { a.length = 1; return 'x'; }}); return a; }"
         " function f(x, y, z) { return String([x, y, z, arguments.length]); }"
         " [f.apply(null, mk()), Reflect.apply(f, null, mk()),"
         "  Reflect.construct(function (x, y, z) { this.s = String([x, y, z, arguments.length]); }, mk()).s].join(';')",
      "x,,,3;x,,,3;x,,,3"}});
}

// Huge lengths: a list of arguments longer than the calls take is a RangeError before anything is made (F, R).
TEST(Matrix, AHugeArgumentListIsARangeError) {
  Each({{"function f() {} var out = [];"
         " [function () { f.apply(null, {length: 2 ** 32}); }, function () { f.apply(null, {length: 2 ** 32 - 1}); },"
         "  function () { Reflect.apply(f, null, {length: 2 ** 53}); }, function () { Reflect.construct(f, {length: 2 ** 53}); }]"
         " .forEach(function (g) { try { g(); out.push('ok'); } catch (e) { out.push(e.name); } }); out.join()",
      "RangeError,RangeError,RangeError,RangeError"}});
}

// Proxy invariants: a Proxy where an object of a brand is wanted is refused, and where any object will do is read through
// its traps (G, B, S, N, I, M, T, GN, AG, MP, ST, WM, WR, RX, DV, D, AT).
TEST(Matrix, AProxyIsNoObjectOfABrandAndIsReadWhereAnyObjectWillDo) {
  Each({{"function t(f) { try { f(); return 'ok'; } catch (e) { return e.name; } } function P(x) { return new Proxy(x, {}); }"
         " var k = {};"
         " [t(function () { Map.prototype.get.call(P(new Map), 1) }), t(function () { Set.prototype.add.call(P(new Set), 1) }),"
         "  t(function () { WeakMap.prototype.has.call(P(new WeakMap), k) }),"
         "  t(function () { WeakSet.prototype.add.call(P(new WeakSet), k) }),"
         "  t(function () { WeakRef.prototype.deref.call(P(new WeakRef(k))) }),"
         "  t(function () { var r = new FinalizationRegistry(function () {}); r.register.call(P(r), k) }),"
         "  t(function () { DataView.prototype.getInt8.call(P(new DataView(new ArrayBuffer(1))), 0) }),"
         "  t(function () { Date.prototype.getTime.call(P(new Date(0))) }), t(function () { RegExp.prototype.exec.call(P(/a/), 'a') }),"
         "  t(function () { Atomics.load(P(new Int32Array(1)), 0) }),"
         "  t(function () { Boolean.prototype.valueOf.call(P(new Boolean(true))) }),"
         "  t(function () { Symbol.prototype.valueOf.call(P(Object(Symbol()))) }),"
         "  t(function () { Number.prototype.valueOf.call(P(new Number(1))) }),"
         "  t(function () { BigInt.prototype.valueOf.call(P(Object(1n))) }),"
         "  t(function () { var g = (function* () {})(); g.next.call(P(g)) }),"
         "  String.prototype.concat.call(P(['a', 'b'])), Math.sumPrecise(P([1, 2])), new Set(P([1, 2])).size,"
         "  new Map(P([[1, 2]])).get(1), new WeakSet(P([k])).has(k), isNaN(P([1]))].join()",
      "TypeError,TypeError,TypeError,TypeError,TypeError,TypeError,TypeError,TypeError,TypeError,TypeError,TypeError,"
      "TypeError,TypeError,TypeError,TypeError,a,b,3,2,2,true,false"}});
  Machine m;
  Eval(m, "var r; var g = (async function* () {})(); g.next.call(new Proxy(g, {})).catch(function (e) { r = e.name; }); 0");
  EXPECT_EQ(Eval(m, "r"), "TypeError");
}

// Iterator protocol abuse: an iterator that never ends, drained by every built-in that drains one, is stopped by the fuel
// budget with no C frame held (O, E, M, A, TA, PR, MP, ST, WM; the statistic is asserted by every run).
TEST(Matrix, AnEndlessIteratorIsStoppedByTheFuelBudgetInEveryConsumer) {
  const uint64_t fuel = Tortured() ? 1000 : 100000;
  const char * const walks[] = {"Array.from(o)", "Uint8Array.from(n)", "Object.fromEntries(o)",
      "Object.groupBy(n, function (x) { return x; })", "Map.groupBy(n, function (x) { return x; })", "new AggregateError(o)",
      "Math.sumPrecise(n)", "Promise.all(o)", "Promise.allSettled(o)", "Promise.any(o)", "Promise.race(o)", "new Map(o)",
      "new Set(o)", "new WeakMap(o)", "new WeakSet(w)", "new Set().union({size: 0, has: function () {}, keys: function () { return it; }})"};
  for (const char * walk : walks) {
    Machine m;
    SCOPED_TRACE(walk);
    m.resume_pauses = false;
    uint64_t scope = 0;
    ASSERT_EQ(grcore_context_fuel_scope_open(m.w.ctx, fuel, GRCORE_SCOPE_POLICY_UNWIND, &scope), GRCORE_OK);
    Ran r = m.Run(std::string("var k = {}; var it = {next: function () { return {done: false, value: [k, 1]}; }};"
        " var o = {[Symbol.iterator]: function () { return it; }};"
        " var n = {[Symbol.iterator]: function () { return {next: function () { return {done: false, value: 1}; }}; }};"
        " var w = {[Symbol.iterator]: function () { return {next: function () { return {done: false, value: k}; }}; }}; ") +
        walk + "; 0");
    EXPECT_EQ(r.result, GRCORE_ERR_LIMIT);
    (void)grcore_context_fuel_scope_close(m.w.ctx, scope);
    EXPECT_EQ(Eval(m, "'again'"), "again");
  }
}

// Recursion: a chain of thenables, each resolving with the next, is jobs and not native frames (PR).
TEST(Matrix, ADeepChainOfThenablesIsRunAsJobs) {
  const std::string depth = Tortured() ? "300" : "100000";
  Machine m;
  Eval(m, "var r = 'pending'; function t(n) { return n ? {then: function (f) { f(t(n - 1)); }} : 'end'; }"
          " Promise.resolve(t(" + depth + ")).then(function (v) { r = v; }); 0");
  EXPECT_EQ(Eval(m, "r"), "end");
}

// Tampered intrinsics: a built-in reads what the edition has it read, in that order, and no other property a program
// can watch (A, ST).
TEST(Matrix, OnlyTheReadsTheEditionNamesAreObserved) {
  Each({{"var log = []; function watch(o, key, name) { var d = Object.getOwnPropertyDescriptor(o, key), g = d.get, v = d.value;"
         "  Object.defineProperty(o, key, {get: function () { log[log.length] = name; return g ? g.call(this) : v; }, configurable: true}); }"
         " var a = new Set([1]), b = new Set([2]);"
         " watch(Set.prototype, 'size', 'size'); watch(Set.prototype, 'has', 'has'); watch(Set.prototype, 'keys', 'keys');"
         " a.union(b); var u = log.join(); log.length = 0;"
         " watch(Array.prototype, 'constructor', 'ctor'); watch(Array, Symbol.species, 'species');"
         " [1, 2].map(function (x) { return x; }); var m = log.join(); log.length = 0;"
         " watch(Array.prototype, Symbol.iterator, 'iter'); watch(Array.prototype, 'values', 'values');"
         " var c = [1, 2, 3]; c.indexOf(2); c.reverse(); c.push(4); var n = log.join(); [u, m, n].join('/')",
      "size,has,keys/ctor,species/"}});
}

// Fast path against general path: a fast path over a dense array that declines has read nothing, so a getter among the
// elements runs once a read, as the general path has it (A).
TEST(Matrix, AnAccessorAmongTheElementsIsReadOnce) {
  Each({{"function mk() { var a = [1, 2, 3]; Object.defineProperty(a, 1, {get: function () { n++; return 2; }, configurable: true}); return a; }"
         " var n = 0, out = [];"
         " [function (a) { a.indexOf(3); }, function (a) { a.lastIndexOf(1); }, function (a) { a.includes(3); }, function (a) { a.join(); },"
         "  function (a) { a.slice(); }, function (a) { a.concat(); }, function (a) { a.forEach(function () {}); },"
         "  function (a) { a.map(function (x) { return x; }); }, function (a) { a.reverse(); }, function (a) { a.toReversed(); },"
         "  function (a) { a.toSorted(); }, function (a) { a.with(0, 1); }, function (a) { [...a]; }, function (a) { Math.max.apply(null, a); },"
         "  function (a) { Array.from(a); }].forEach(function (f) { n = 0; f(mk()); out.push(n); }); out.join('')",
      "111111110111111"}});  // reverse of three elements never reads the middle one
}

// Cross-realm: what a built-in of another realm makes and throws is of that realm (G, O, R, M, IT, J, MP, ST, AB, DV,
// TA, AT).
TEST(Matrix, ABuiltInOfAnotherRealmMakesAndThrowsInItsOwn) {
  Machine m;
  GLECMA_Handle first = m.realm, second = GLECMA_NO_HANDLE, theirs = GLECMA_NO_HANDLE, ours = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, second, &theirs, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, first, &ours, nullptr), GLECMA_OK);
  ASSERT_TRUE(define(m.w.agent, ours, name_key(m.w.agent, "B"), data_desc(theirs)));
  EXPECT_EQ(Eval(m,
      "function th(f, E) { try { f(); return false; } catch (e) { return e instanceof E; } }"
      " [B.Object.keys({a: 1}) instanceof B.Array, B.Reflect.ownKeys({}) instanceof B.Array,"
      "  B.JSON.parse('[1]') instanceof B.Array, B.Map.groupBy([1], function (x) { return x; }) instanceof B.Map,"
      "  B.Set.prototype.union.call(new Set([1]), new Set()) instanceof B.Set,"
      "  B.Iterator.prototype.toArray.call([1].values()) instanceof B.Array,"
      "  B.Uint8Array.prototype.toReversed.call(new Uint8Array(1)) instanceof B.Uint8Array,"
      "  B.Uint8Array.prototype.map.call(new Uint8Array(1), function (x) { return x; }) instanceof Uint8Array,"
      "  B.ArrayBuffer.prototype.transfer.call(new ArrayBuffer(1)) instanceof B.ArrayBuffer,"
      "  B.ArrayBuffer.prototype.slice.call(new ArrayBuffer(1)) instanceof ArrayBuffer,"
      "  th(function () { B.Math.sumPrecise(1) }, B.TypeError), th(function () { B.decodeURI('%') }, B.URIError),"
      "  th(function () { B.Reflect.apply(1) }, B.TypeError), th(function () { B.Atomics.load([], 0) }, B.TypeError),"
      "  th(function () { B.DataView.prototype.getInt8.call(new DataView(new ArrayBuffer(0)), 0) }, B.RangeError)].join()"),
      "true,true,true,true,true,true,true,true,true,true,true,true,true,true,true");
}

// Seams between the built-in groups that no one group's tests cross: typed arrays as keys, values and JSON; dates and
// regular expressions through JSON; matches gathered into collections.
TEST(Seams, TheGroupsTakeEachOthersValues) {
  Each({
      {"var t = new Uint8Array([3, 1]); var m = new Map([[t, t]]); var s = new Set(t); [m.get(t) === t, m.has(new Uint8Array([3, 1])), [...s].join('|'),"
       " JSON.stringify(t), JSON.stringify({m: m, s: s, t: new Float64Array([1.5])}), JSON.stringify(JSON.parse(JSON.stringify(t)))].join(' ')",
       "true false 3|1 {\"0\":3,\"1\":1} {\"m\":{},\"s\":{},\"t\":{\"0\":1.5}} {\"0\":3,\"1\":1}"},
      {"var d = new Date(0); d.setTime(new Int32Array([86400000])[0]); [d.getTime(), JSON.stringify([d, new Date(NaN), /a/g]),"
       " JSON.parse('{\"at\":\"1970-01-02T00:00:00.000Z\"}', function (k, v) { return k === 'at' ? new Date(v) : v; }).at.getTime()].join(' ')",
       "86400000 [\"1970-01-02T00:00:00.000Z\",null,{}] 86400000"},
      {"var g = Map.groupBy('a1b2a3'.matchAll(/([ab])(\\d)/g), function (m) { return m[1]; });"
       " [[...g.keys()].join(), g.get('a').map(function (m) { return m[2]; }).join(), new Set('xyx'.matchAll(/x/g)).size,"
       "  new Set('xyxx'.match(/x/g)).size, Object.fromEntries('k=v;l=w'.split(';').map(function (p) { return p.split('='); })).l].join(' ')",
       "a,b 1,3 2 1 w"},
  });
}

// Every constructor a subclass may extend gives the subclass's prototype, through `new` of the subclass, through
// Reflect.construct with a new target of this realm and one of another, and a new target whose prototype is no object
// takes the intrinsic of the new target's realm.
TEST(Seams, EveryConstructorTakesItsPrototypeFromTheNewTarget) {
  Machine m;
  GLECMA_Handle first = m.realm, second = GLECMA_NO_HANDLE, theirs = GLECMA_NO_HANDLE, ours = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, second, &theirs, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, first, &ours, nullptr), GLECMA_OK);
  ASSERT_TRUE(define(m.w.agent, ours, name_key(m.w.agent, "B"), data_desc(theirs)));
  EXPECT_EQ(Eval(m,
      "var rows = [['Object', []], ['Function', ['return 1']], ['Array', [2]], ['Boolean', [true]], ['Number', [1]], ['String', ['s']],"
      " ['Error', ['m']], ['EvalError', []], ['RangeError', []], ['ReferenceError', []], ['SyntaxError', []], ['TypeError', []], ['URIError', []],"
      " ['AggregateError', [[]]], ['RegExp', ['a']], ['Date', [0]], ['Map', []], ['Set', []], ['WeakMap', []], ['WeakSet', []],"
      " ['WeakRef', [{}]], ['FinalizationRegistry', [function () {}]], ['ArrayBuffer', [1]], ['DataView', [new ArrayBuffer(1)]],"
      " ['Int8Array', [1]], ['Uint8Array', [1]], ['Uint8ClampedArray', [1]], ['Int16Array', [1]], ['Uint16Array', [1]], ['Int32Array', [1]],"
      " ['Uint32Array', [1]], ['BigInt64Array', [1]], ['BigUint64Array', [1]], ['Float16Array', [1]], ['Float32Array', [1]], ['Float64Array', [1]],"
      " ['Promise', [function () {}]]]; var bad = [];"
      " rows.forEach(function (row) { var name = row[0], args = row[1], C = globalThis[name];"
      "  if (name !== 'Object') { var S = class extends C {}; var x = new S(...args); if (Object.getPrototypeOf(x) !== S.prototype) bad.push(name + ' sub'); }"
      "  var N = function () {}; var y = Reflect.construct(C, args, N); if (Object.getPrototypeOf(y) !== N.prototype) bad.push(name + ' target');"
      "  var F = new B.Function(); F.prototype = 1; var z = Reflect.construct(C, args, F);"
      "  if (Object.getPrototypeOf(z) !== B[name].prototype) bad.push(name + ' realm'); });"
      " bad.join() || rows.length"), "37");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
