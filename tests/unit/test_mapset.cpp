/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// Map and Set in script (clauses 24.1 and 24.2): the constructors and which way of filling a new collection they take, receivers,
// iterators, groupBy, getOrInsertComputed, the cap; each by the fast paths and without them. Sequences of calls against a model are in
// tests/data/builtins/keyed-collections.js, and the set methods in set-method-matrix.js.

#include "../machine_copies.h"

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

// t(f): the answer, or the error's name. l(c): a collection's entries. it(values, extra): an iterable whose iterator logs what it
// is asked.
const char * const kPrelude =
    "var log = '';"
    " function t(f) { try { return String(f()); } catch (e) { return '!' + (e instanceof Error ? e.name : e); } }"
    " function l(c) { var r = []; c.forEach(function (v, k) { r.push(c instanceof Map ? String(k) + '=' + String(v) : String(v)); }); return c.size + '[' + r.join() + ']'; }"
    " function it(values, extra) { var i = 0; return Object.assign({[Symbol.iterator]: function () { log += 'open '; return {"
    "   next: function () { log += 'next '; return i < values.length ? {value: values[i++], done: false} : {done: true}; },"
    "   return: function () { log += 'return '; return {}; }}; }}, extra); }"
    " var MI = Object.getPrototypeOf(new Map().keys()), SI = Object.getPrototypeOf(new Set().keys()); 0;";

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

}  // namespace

TEST(MapSet, TheConstructors) {
  const Case cases[] = {
      {"return Map();", "!TypeError"},
      {"return Set.call(new Set());", "!TypeError"},
      {"return l(new Map()) + l(new Map(null)) + l(new Set(undefined));", "0[]0[]0[]"},
      {"return l(new Map([[1, 2], [-0, 3], [NaN, 4], [0, 5], [NaN, 6]]));", "3[1=2,0=5,NaN=6]"},
      {"return l(new Set('hello')) + l(new Set([-0, 0, NaN, NaN]));", "4[h,e,l,o]2[0,NaN]"},
      {"return Object.is([...new Set([-0])][0], 0) + '' + Object.is([...new Map([[-0, 1]]).keys()][0], 0);", "truetrue"},
      {"return new Map(1);", "!TypeError"},
      {"return new Set({});", "!TypeError"},
      {"return new Map(it([1]));", "open next return !TypeError"},
      {"return new Map(it([[1, 2], 'ab']));", "open next next return !TypeError"},
      {"return l(new Map(it([{0: 'k', 1: 'v'}, []])));", "open next next next 2[k=v,undefined=undefined]"},
      {"return new Map(it([{get 0() { throw 'zero'; }}]));", "open next return !zero"},
      {"return l(new Set(it([1, 1, 2])));", "open next next next next 2[1,2]"},
      // The adder is read once, before the iterable is opened, and not at all without one.
      {"class M extends Map { get set() { log += 'get '; return super.set; } } new M(); return l(new M(it([[1, 2], [3, 4]])));",
          "get open next next next 2[1=2,3=4]"},
      {"class S extends Set { add(v) { log += 'add' + v + ' '; return super.add(v * 2); } } return l(new S([1, 2]));", "add1 add2 2[2,4]"},
      {"class S extends Set { add(v) { throw 'add'; } } return l(new S(it([1])));", "open next return !add"},
      {"class S extends Set {} S.prototype.add = 1; new S(); return new S([]);", "!TypeError"},
      {"class M extends Map {} var m = new M([[1, 2]]); return (m instanceof M) + l(m) + Object.prototype.toString.call(m);",
          "true1[1=2][object Map]"},
      {"var F = function () {}.bind(); F.prototype = undefined; return Object.getPrototypeOf(Reflect.construct(Set, [], F)) === Set.prototype;", "true"},
      {"return [Map.length, Map.name, Set.length, Set.name, Map[Symbol.species] === Map, Set[Symbol.species] === Set].join();", "0,Map,0,Set,true,true"},
  };
  check(cases);
}

// A collection given to its own constructor is copied whole only when the iteration a program would see gives the same.
TEST(MapSet, ACopyIsTheIterationItStandsFor) {
  const Case cases[] = {
      {"var a = new Set([3, 1, 2]); a.delete(1); var b = new Set(a); a.add(9); b.add(8); return l(a) + l(b);", "3[3,2,9]3[3,2,8]"},
      {"var a = new Map([[1, {}]]), b = new Map(a); b.set(1, 5); return l(a) + l(b);", "1[1=[object Object]]1[1=5]"},
      {"var a = new Set([1, 2]); a[Symbol.iterator] = function () { log += 'own '; return [7][Symbol.iterator](); }; return l(new Set(a));", "own 1[7]"},
      {"var a = new Set([1, 2]); Object.setPrototypeOf(a, {[Symbol.iterator]: function () { log += 'proto '; return [7][Symbol.iterator](); }});"
       " return l(new Set(a));", "proto 1[7]"},
      {"class S extends Set { [Symbol.iterator]() { log += 'class '; return [7][Symbol.iterator](); } } return l(new Set(new S([1])));", "class 1[7]"},
      {"class M extends Map { *[Symbol.iterator]() { yield [7, 7]; } } return l(new Map(new M([[1, 1]])));", "1[7=7]"},
      {"return l(new Set(new Map([[1, 2]]))) + t(function () { return new Map(new Set([1])); });", "1[1,2]!TypeError"},
      // An adder's getter that puts something in the new collection, or takes an iterator of it, has its way.
      {"class S extends Set { get add() { Set.prototype.add.call(this, 'first'); return Set.prototype.add; } } return l(new S(new Set([1, 2])));", "3[first,1,2]"},
      {"var i; class S extends Set { get add() { i = this.values(); return Set.prototype.add; } } var s = new S(new Set([1, 2])); s.delete(1); s.add(3);"
       " return l(s) + [...i].join('/');", "2[2,3]2/3"},
      {"class M extends Map { get set() { var s = Map.prototype.set; s.call(this, 1, 'old'); this.clear(); return s; } } return l(new M(new Map([[1, 2]])));", "1[1=2]"},
  };
  check(cases);
  // What the iteration goes through, changed for the whole realm.
  const Case changed[] = {
      {"Set.prototype[Symbol.iterator] = function () { log += 'changed '; return [5][Symbol.iterator](); }; return l(new Set(new Set([1]))) + l(new Map(new Map([[1, 2]])));",
          "changed 1[5]1[1=2]"},
      {"var next = MI.next; MI.next = function () { log += 'n '; return next.call(this); }; return l(new Map(new Map([[1, 2]])));", "n n 1[1=2]"},
      {"delete SI.next; return l(new Set(new Set([])));", "!TypeError"},
      {"Map.prototype.entries = 1; return l(new Map(new Map([[1, 2]])));", "1[1=2]"},
  };
  for (const Case & c : changed) {
    for (const bool general : {false, true}) {
      Machine m;
      glecma_agent_set_slow_paths_only(m.w.agent, general);
      Eval(m, kPrelude);
      EXPECT_EQ(Eval(m, std::string("var __r = t(function () { ") + c.source + " }); log + __r;"), c.value) << c.source << general;
    }
  }
}

TEST(MapSet, ReceiversAreCheckedFirst) {
  const Case cases[] = {
      {"return ['get', 'set', 'has', 'delete', 'clear', 'entries', 'forEach', 'keys', 'values', 'getOrInsert', 'getOrInsertComputed'].filter(function (k) {"
       " return [{}, undefined, 1, new Set(), Map.prototype, Object.create(new Map())].some(function (x) { return t(function () { Map.prototype[k].call(x); }) !== '!TypeError'; }); }).join();", ""},
      {"return ['has', 'add', 'delete', 'clear', 'entries', 'forEach', 'values', 'union', 'intersection', 'difference', 'symmetricDifference', 'isSubsetOf', 'isSupersetOf',"
       " 'isDisjointFrom'].filter(function (k) { return [{}, undefined, 1, new Map(), Set.prototype].some(function (x) {"
       " return t(function () { Set.prototype[k].call(x, {get size() { log += 'size '; }}); }) !== '!TypeError'; }); }).join();", ""},
      {"return t(function () { return Map.prototype.size; }) + t(function () { return Set.prototype.size; }) + t(function () { MI.next.call(new Set().values()); })"
       " + t(function () { SI.next.call(new Map().values()); }) + t(function () { MI.next.call({}); });", "!TypeError!TypeError!TypeError!TypeError!TypeError"},
      {"return t(function () { new Map().forEach(); }) + t(function () { new Set([1]).forEach({}); }) + t(function () { new Map([[1, 2]]).getOrInsertComputed(1); });",
          "!TypeError!TypeError!TypeError"},
      {"return [new Set().union, new Set().isSubsetOf].map(function (f) { return [undefined, 1, 'a', [], new Map().keys()].map(function (x) { return t(function () { f.call(new Set(), x); }); }).join(''); }).join('/');",
          "!TypeError!TypeError!TypeError!TypeError!TypeError/!TypeError!TypeError!TypeError!TypeError!TypeError"},
  };
  check(cases);
}

TEST(MapSet, TheMethods) {
  const Case cases[] = {
      {"var m = new Map(); return (m.set(1, 2) === m) + '' + m.get(1) + m.get(2) + m.has(1) + m.has(2) + m.delete(1) + m.delete(1) + m.clear() + m.size;", "true2undefinedtruefalsetruefalseundefined0"},
      {"var m = new Map(); m.set('a'); return m.has('a') + '' + m.get('a') + m.size + new Set().add().has();", "trueundefined1true"},
      {"return Object.is(new Map([[1, -0]]).get(1), -0);", "true"},
      {"var m = new Map([[1, undefined]]); return m.getOrInsert(1, 5) + '' + m.getOrInsert(2, 6) + m.getOrInsert(2, 7) + l(m);", "undefined662[1=undefined,2=6]"},
      // getOrInsertComputed: the callback sees the key as the Map holds it, runs for an absent key only, and may change the Map.
      {"var m = new Map(); m.getOrInsertComputed(-0, function (k) { log += Object.is(k, 0) + '' + arguments.length + (this === globalThis) + ' '; return 1; });"
       " m.getOrInsertComputed(0, function () { throw 1; }); return l(m);", "true1true 1[0=1]"},
      {"var m = new Map([[1, 1]]); var r = m.getOrInsertComputed(2, function () { m.set(2, 'theirs'); m.delete(1); m.set(3, 3); return 'ours'; }); return r + l(m);", "ours2[2=ours,3=3]"},
      {"var m = new Map([[1, 1]]); return t(function () { m.getOrInsertComputed(2, function () { m.clear(); throw 'x'; }); }) + l(m);", "!x0[]"},
      {"var m = new Map(); for (var i = 0; i < 100; i++) m.set(i, i); m.getOrInsertComputed('k', function () { for (var i = 0; i < 95; i++) m.delete(i); return 7; }); return l(m);",
          "6[95=95,96=96,97=97,98=98,99=99,k=7]"},
      // An iterator that came to its end stays there, and one made before a clear goes on after it.
      {"var s = new Set([1]), i = s.values(); i.next(); i.next(); s.add(2); return i.next().done;", "true"},
      {"var s = new Set([1, 2]), i = s.values(); i.next(); s.clear(); s.add(3); return i.next().value + '' + i.next().done;", "3true"},
      {"var m = new Map([[1, 2]]), e = m.entries().next().value; e[1] = 9; return Array.isArray(e) + '' + e.length + m.get(1);", "true22"},
      {"var i = new Map([[1, 2]]).entries(); return (i[Symbol.iterator]() === i) + i[Symbol.toStringTag] + SI[Symbol.toStringTag] + Object.keys(i.next()).join();", "trueMap IteratorSet Iteratorvalue,done"},
      {"var s = new Set([1, 2, 3]); s.forEach(function (v, k, w) { log += '' + v + (v === k) + (w === s) + this.x + ' '; if (v < 3) { s.delete(v); s.add(v + 10); } }, {x: 5});"
       " return l(s);", "1truetrue5 2truetrue5 3truetrue5 11truetrue5 12truetrue5 3[3,11,12]"},
      {"return (Map.prototype.entries === Map.prototype[Symbol.iterator]) + '' + (Set.prototype.keys === Set.prototype.values) + (Set.prototype[Symbol.iterator] === Set.prototype.values) + Set.prototype.keys.name;", "truetruetruevalues"},
      // A set method walks the receiver as it is at each step.
      {"var s = new Set([1, 2, 3]); return l(s.intersection({size: 9, has: function (x) { log += x + ' '; if (x === 1) { s.delete(2); s.add(4); } return true; }, keys: function () {}}));",
          "1 3 4 3[1,3,4]"},
      // A frozen or sealed collection still changes: its entries are no properties.
      {"var m = Object.freeze(new Map()); m.set(1, 2); return l(m);", "1[1=2]"},
  };
  check(cases);
}

TEST(MapSet, GroupBy) {
  const Case cases[] = {
      {"var o = {}; return l(Map.groupBy([1, 2, 3, 4], function (v, i) { log += i; return v % 2 ? o : 'even'; }));", "01232[[object Object]=1,3,even=2,4]"},
      {"var m = Map.groupBy([1], function () { return -0; }); return Object.is([...m.keys()][0], 0) + '' + Array.isArray(m.get(0)) + (Object.getPrototypeOf(m) === Map.prototype);", "truetruetrue"},
      {"return Map.groupBy(null, function () {});", "!TypeError"},
      {"return Map.groupBy(it([1]), 1);", "!TypeError"},
      {"return Map.groupBy(it([1, 2]), function () { throw 'f'; });", "open next return !f"},
      {"var key = {toString: function () { log += 'string '; return 'k'; }}; Map.groupBy([1], function () { return key; }); return JSON2(Object.groupBy([1], function () { return key; }));"
       " function JSON2(o) { return Object.keys(o).join() + (Object.getPrototypeOf(o) === null); }", "string ktrue"},
      // The groups are made with no program's code: neither the prototypes' setters nor a changed Map.prototype.set.
      {"Object.defineProperty(Array.prototype, '0', {set: function () { throw 'set'; }, configurable: true}); try { return Map.groupBy([1, 2], function () { return 0; }).get(0).length; } finally { delete Array.prototype[0]; }", "2"},
  };
  check(cases);
}

// The cap is a RangeError a script catches, with the collection as it was; and the host can lower it.
TEST(MapSet, TheCapIsARangeErrorAndChangesNothing) {
  WorldConfig config;
  config.engine_options = [](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_COLLECTION_ENTRIES, 100), GLECMA_OK);
  };
  Machine m(config);
  EXPECT_EQ(Eval(m,
                "var s = new Set(), m = new Map(), r = ''; for (var i = 0; i < 100; i++) { s.add(i); m.set(i, i); }"
                " function t(f) { try { f(); r += 'no '; } catch (e) { r += e.name + ' '; } }"
                " t(function () { s.add(100); }); t(function () { m.set(100, 1); }); t(function () { m.getOrInsert(100, 1); });"
                " t(function () { new Set(Array.from({length: 101}, function (x, i) { return i; })); }); s.add(5); m.set(5, 6);"
                " s.delete(3); s.add(100); r + s.size + '/' + m.size + '/' + s.has(100) + m.has(100) + m.get(5);"),
      "RangeError RangeError RangeError RangeError 100/100/truefalse6");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
