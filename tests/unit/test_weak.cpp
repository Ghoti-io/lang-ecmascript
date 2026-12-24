/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// WeakMap and WeakSet in script (clauses 24.3 and 24.4): the constructors, receivers and what can be a key, by the fast paths and
// without them; and what a collection leaves of them.

#include "../machine_copies.h"

#include <ghoti.io/runtime-heap/heap.h>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

// t(f): the answer, or the error's name. it(values): an iterable whose iterator logs what it is asked.
const char * const kPrelude =
    "var log = '', a = {}, b = function () {}, y = Symbol('y');"
    " function t(f) { try { return String(f()); } catch (e) { return '!' + (e instanceof Error ? e.name : e); } }"
    " function it(values) { var i = 0; return {[Symbol.iterator]: function () { log += 'open '; return {"
    "   next: function () { log += 'next '; return i < values.length ? {value: values[i++], done: false} : {done: true}; },"
    "   return: function () { log += 'return '; return {}; }}; }}; } 0;";

template <size_t N>
void check(const Case (&cases)[N]) {
  for (const bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, kPrelude);
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("log = ''; var __r = t(function () { ") + c.source + " }); log + __r;"), c.value)
          << c.source << (general ? " (general)" : "");
    }
  }
}

uint64_t cleared(Machine & m) {
  GRHEAP_Stats stats{};
  EXPECT_EQ(grheap_stats(m.w.heap, &stats), GRHEAP_OK);
  return stats.weak_cleared + stats.ephemerons_cleared;
}

}  // namespace

TEST(WeakCollections, TheConstructors) {
  const Case cases[] = {
      {"return WeakMap();", "!TypeError"},
      {"return WeakSet.call(new WeakSet());", "!TypeError"},
      {"new WeakMap(null); new WeakSet(undefined); var m = new WeakMap([[a, 1], [y, 2], [a, 3]]); return m.get(a) + '' + m.get(y);", "32"},
      {"var s = new WeakSet([a, b, y]); return s.has(a) + '' + s.has(b) + s.has(y) + s.has({});", "truetruetruefalse"},
      {"return new WeakMap(it([[a, 1], [1, 1]]));", "open next next return !TypeError"},
      {"return new WeakMap(it([1]));", "open next return !TypeError"},
      {"return new WeakSet(it([a, 'a']));", "open next next return !TypeError"},
      {"return new WeakSet(it([Symbol.for('r')]));", "open next return !TypeError"},
      {"class M extends WeakMap { get set() { log += 'get '; return super.set; } } new M(); return new M(it([[a, 1], [b, 2]])).get(b);", "get open next next next 2"},
      {"class S extends WeakSet { add(v) { log += 'add '; return super.add(v); } } return new S([a, b]).has(b);", "add add true"},
      {"class S extends WeakSet { add(v) { throw 'add'; } } return new S(it([a]));", "open next return !add"},
      {"class S extends WeakSet {} S.prototype.add = 1; new S(); return new S([]);", "!TypeError"},
      // An ordered collection is no shorter way to fill a weak one, nor the other way round.
      {"return new WeakMap(new Map([[a, 5]])).get(a) + '' + new WeakSet(new Set([a])).has(a) + t(function () { new Map(new WeakMap()); }) + t(function () { new WeakSet(new WeakSet()); });",
          "5true!TypeError!TypeError"},
      {"var F = function () {}.bind(); F.prototype = undefined; return Object.getPrototypeOf(Reflect.construct(WeakSet, [], F)) === WeakSet.prototype;", "true"},
      {"return [WeakMap.length, WeakMap.name, WeakSet.length, WeakSet.name, Symbol.species in WeakMap, Object.prototype.toString.call(new WeakMap()), Object.prototype.toString.call(new WeakSet())].join();",
          "0,WeakMap,0,WeakSet,false,[object WeakMap],[object WeakSet]"},
  };
  check(cases);
}

TEST(WeakCollections, ReceiversAndKeys) {
  const Case cases[] = {
      {"return ['get', 'set', 'has', 'delete', 'getOrInsert', 'getOrInsertComputed'].filter(function (k) {"
       " return [{}, undefined, 1, new WeakSet(), new Map(), WeakMap.prototype, Object.create(new WeakMap())].some(function (x) {"
       " return t(function () { WeakMap.prototype[k].call(x, a, function () { log += 'called '; }); }) !== '!TypeError'; }); }).join();", ""},
      {"return ['has', 'add', 'delete'].filter(function (k) { return [{}, undefined, 1, new WeakMap(), new Set(), WeakSet.prototype].some(function (x) {"
       " return t(function () { WeakSet.prototype[k].call(x, a); }) !== '!TypeError'; }); }).join();", ""},
      // What cannot be held weakly is in no weak collection: it is not found, and it is not taken.
      {"var m = new WeakMap(), s = new WeakSet(); return [undefined, null, true, 1, 'a', 1n, Symbol.for('r')].map(function (k) {"
       " return m.has(k) + '' + m.get(k) + m.delete(k) + s.has(k) + s.delete(k) + t(function () { m.set(k, 1); }) + t(function () { m.getOrInsert(k, 1); })"
       " + t(function () { m.getOrInsertComputed(k, function () { log += 'called '; }); }) + t(function () { s.add(k); }); })"
       ".filter(function (x) { return x !== 'falseundefinedfalsefalsefalse!TypeError!TypeError!TypeError!TypeError'; }).length;", "0"},
      {"var m = new WeakMap(); return [Symbol.iterator, y, b, [], new WeakMap(), globalThis].map(function (k) { return m.set(k, k) === m && m.get(k) === k && m.has(k) && m.delete(k) && !m.delete(k) && !m.has(k); }).join();",
          "true,true,true,true,true,true"},
      {"var m = new WeakMap([[a, undefined]]); return m.getOrInsert(a, 5) + '' + m.getOrInsert(b, 6) + m.getOrInsert(b, 7) + m.get(a);", "undefined66undefined"},
      {"var m = new WeakMap(); var r = m.getOrInsertComputed(a, function (k) { log += (k === a) + '' + arguments.length + (this === globalThis) + ' '; m.set(a, 'theirs'); return 'ours'; });"
       " m.getOrInsertComputed(a, function () { throw 1; }); return r + m.get(a);", "true1true oursours"},
      {"var m = new WeakMap([[a, 1]]); return t(function () { m.getOrInsertComputed(a); }) + t(function () { m.getOrInsertComputed(b, function () { throw 'x'; }); }) + m.has(b);", "!TypeError!xfalse"},
      {"var m = new WeakMap(); m.set(a); return m.has(a) + '' + m.get(a);", "trueundefined"},
      {"var o = Object.freeze({}), m = Object.freeze(new WeakMap()); return m.set(o, 1).get(o);", "1"},
  };
  check(cases);
}

// Every key that is alive is found and every other pair is gone, among them a value that is the only holder of its own key; a pair reached
// through another's value lives as long as that one's key.
TEST(WeakCollections, ACollectionLeavesTheLiving) {
  Machine m(steady());
  const uint64_t before = cleared(m); // a collection may come while the program runs
  Eval(m,
      "var m = new WeakMap(), s = new WeakSet(), kept = [], first = {};"
      " (function () { for (var i = 0; i < 400; i++) { var k = i % 5 ? {n: i} : Symbol(i); m.set(k, {key: k, n: i}); s.add(k); if (i % 4 === 0) kept.push(k); }"
      " var second = {}, third = {}; m.set(first, second); m.set(second, third); m.set(third, 'end'); })(); 0;");
  for (int i = 0; i < 2; i++) {
    collect(m.w);
  }
  // The registers of a frame that is gone may hold one key more.
  EXPECT_GE(cleared(m) - before, 299u * 2u);
  EXPECT_EQ(Eval(m,
                "var wrong = 0; kept.forEach(function (k, i) { var v = m.get(k); if (!v || v.key !== k || v.n !== i * 4 || !s.has(k)) wrong++; });"
                " kept.length + '/' + wrong + '/' + m.get(m.get(m.get(first)));"),
      "100/0/end");
  Eval(m, "kept = null; first = null; 0;");
  collect(m.w);
  EXPECT_EQ(Eval(m, "m = null; s = null; 1;"), "1");
  collect(m.w);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
