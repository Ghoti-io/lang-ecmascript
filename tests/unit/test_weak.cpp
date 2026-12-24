/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// WeakMap, WeakSet and WeakRef in script (clauses 24.3, 24.4 and 26.1): the constructors, receivers and what can be held weakly, by the
// fast paths and without them; what a collection leaves of them; and how long a target that was looked at stays (clause 9.10). And
// FinalizationRegistry (clause 26.2): which callbacks come, in what order, and that none is lost or comes twice.

#include "../machine_copies.h"

#include "collection/weak_ref.h"
#include "interp/jobs.h"

#include <ghoti.io/runtime-heap/heap.h>

#include <algorithm>
#include <set>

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

// An agent whose collections decide what has died at the same allocations in every run.
WorldConfig deterministic(WorldConfig c = WorldConfig()) {
  c.master_seeded = true;
  c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(grcore_options_set_deterministic(o, true), GRCORE_OK); };
  return c;
}

// A collection a program asks for: gc().
GLECMA_Result native_gc(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  EXPECT_EQ(grheap_collect(glecma_agent_heap(agent)), GRHEAP_OK);
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}
const GLECMA_Native gc_entry = {sizeof(GLECMA_Native), 0, "test_gc", native_gc};

void add_gc(Machine & m) {
  GLECMA_Handle global = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_native_function_new(m.w.agent, &gc_entry, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
  ASSERT_TRUE(define(m.w.agent, global, name_key(m.w.agent, "gc"), data_desc(fn)));
}

uint32_t kept_cells(Machine & m) {
  uint32_t n = 0;
  for (GLECMA_Value at = glecma_agent_root(m.w.agent, GLECMA_ROOT_KEPT_ALIVE); !glecma_value_is_undefined(at); n++) {
    uint32_t words = 0;
    at = glecma_slots_value_words(at, &words)[1];
  }
  return n;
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

TEST(WeakReferences, TheConstructorAndDeref) {
  const Case cases[] = {
      {"return WeakRef(a);", "!TypeError"},
      {"return [undefined, null, 1, 'a', 1n, Symbol.for('r')].map(function (x) { return t(function () { new WeakRef(x); }); }).join('');",
          "!TypeError!TypeError!TypeError!TypeError!TypeError!TypeError"},
      {"return t(function () { new WeakRef(); });", "!TypeError"},
      {"return [a, b, y, Symbol.iterator, [], globalThis].map(function (x) { var r = new WeakRef(x); return r.deref() === x && r.deref() === x; }).join();", "true,true,true,true,true,true"},
      {"return [{}, undefined, a, WeakRef.prototype, Object.create(new WeakRef(a)), new WeakMap()].map(function (x) { return t(function () { WeakRef.prototype.deref.call(x); }); }).join('');",
          "!TypeError!TypeError!TypeError!TypeError!TypeError!TypeError"},
      // The target is looked at before the prototype.
      {"var F = new Proxy(function () {}, {get: function (o, k) { log += String(k) + ' '; return o[k]; }}); return t(function () { Reflect.construct(WeakRef, [1], F); }) + log;", "!TypeError"},
      {"class R extends WeakRef {} var r = new R(a); return (r.deref() === a) + '' + (r instanceof R) + Object.prototype.toString.call(r) + WeakRef.length + WeakRef.name;", "truetrue[object WeakRef]1WeakRef"},
  };
  check(cases);
}

// The object a WeakRef was made for, or whose deref answered it, is alive until the job ends, whatever is collected meanwhile; and not after.
TEST(WeakReferences, ATargetIsKeptForAJobAndNoLonger) {
  for (const int way : {0, 1, 2, 3}) {
    const bool general = (way & 1) != 0;
    Machine m((way & 2) != 0 ? deterministic() : WorldConfig());
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    add_gc(m);
    const char * const source =
        "var log = [], r, s, kept = {n: 1}, k = new WeakRef(kept);"
        " function make() { r = new WeakRef({n: 2}); } function seen(w) { var t = w.deref(); return t === undefined ? 'gone' : t.n; }"
        " function forget() { var a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8; return a + b + c + d + e + f + g + h; }"
        " make(); forget(); gc(); log.push(seen(r)); forget(); gc(); log.push(seen(r));"
        " Promise.resolve().then(function () { gc(); log.push(seen(r), seen(k)); s = new WeakRef({n: 3}); })"
        ".then(function () { log.push(s.deref() === undefined ? 'early' : 'alive'); forget(); gc(); log.push(seen(s)); })"
        ".then(function () { gc(); log.push(seen(s), seen(k)); });";
    Eval(m, source);
    // Where every allocation collects, what a job made may be gone when the next begins.
    const std::string got = Eval(m, "log.join();");
    EXPECT_TRUE(got == "2,2,gone,1,alive,3,gone,1" || (tortured() && got == "2,2,gone,1,early,gone,gone,1")) << got << way;
    EXPECT_TRUE(glecma_value_is_undefined(glecma_agent_root(m.w.agent, GLECMA_ROOT_KEPT_ALIVE)));
  }
}

// The target of a WeakRef that nothing else holds is held from the moment it is read: the cell of the kept objects that is made next may
// be the allocation that collects.
TEST(WeakReferences, ACollectionWhileTheTargetIsKeptLeavesIt) {
  for (const bool same : {false, true}) {
    World w(same ? deterministic(steady()) : steady());
    Scope scope(w.agent);
    const GLECMA_Handle key = name_key(w.agent, "n");
    GRHEAP_Stats before{}, after{};
    grheap_stats(w.heap, &before);
    for (int i = 0; i < 60000; i++) {
      Scope inner(w.agent);
      GLECMA_Handle ref = GLECMA_NO_HANDLE;
      const GLECMA_Handle out = hold(w.agent, GLECMA_UNDEFINED);
      ASSERT_EQ(glecma_scope_open(w.agent, nullptr), GLECMA_OK);
      const GLECMA_Handle target = new_object(w.agent);
      ASSERT_TRUE(define(w.agent, target, key, data_desc(hold(w.agent, glecma_number(i)))));
      ASSERT_EQ(glecma_weak_ref_new(w.agent, target, &ref, nullptr), GLECMA_OK);
      const GLECMA_Value word = get(w.agent, ref);
      ASSERT_EQ(glecma_scope_close(w.agent), GLECMA_OK);
      ref = hold(w.agent, word);
      glecma_clear_kept_objects(w.agent);
      // Another amount each time, so that the collections do not keep coming at the same allocation of the loop.
      GLECMA_Handle filler = GLECMA_NO_HANDLE;
      ASSERT_EQ(glecma_slots_new(w.agent, 1 + static_cast<uint32_t>(i) * 7 % 31, &filler, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_weak_ref_read(w.agent, ref, out, nullptr), GLECMA_OK);
      // A target that died before it was read is undefined, and one that was read is whole.
      if (!glecma_value_is_undefined(get(w.agent, out))) {
        GLECMA_PropertyDescriptor d{};
        bool found = false;
        ASSERT_EQ(glecma_object_get_own_property(w.agent, out, key, &found, &d, nullptr), GLECMA_OK);
        ASSERT_TRUE(found) << i;
        ASSERT_EQ(glecma_number_value(get(w.agent, d.value)), i);
        // Had it died meanwhile, its slot would be empty now.
        const GLECMA_Handle again = hold(w.agent, GLECMA_UNDEFINED);
        ASSERT_EQ(glecma_weak_ref_read(w.agent, ref, again, nullptr), GLECMA_OK);
        ASSERT_EQ(get(w.agent, again), get(w.agent, out)) << i;
      }
    }
    grheap_stats(w.heap, &after);
    EXPECT_GT(after.collections - before.collections, 50u);
  }
}

// Each WeakRef is among the kept objects once, however often it is asked.
TEST(WeakReferences, TheKeptObjectsAreCountedOnce) {
  Machine m;
  static uint32_t counted;
  counted = 0;
  static Machine * machine;
  machine = &m;
  static const GLECMA_Native count_entry = {sizeof(GLECMA_Native), 0, "test_kept",
      [](GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out, GLECMA_Failure * failure) {
        counted = kept_cells(*machine);
        return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
      }};
  GLECMA_Handle global = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_native_function_new(m.w.agent, &count_entry, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
  ASSERT_TRUE(define(m.w.agent, global, name_key(m.w.agent, "count"), data_desc(fn)));
  Eval(m, "var a = new WeakRef({}), b = new WeakRef(a); for (var i = 0; i < 1000; i++) { a.deref(); b.deref(); } count(); 0;");
  EXPECT_EQ(counted, 2u);
}

namespace {

const char * const kForget =
    "var log = []; function forget() { var a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8; return a + b + c + d + e + f + g + h; } 0;";

// The log of a program once its jobs have run and what it dropped has died: a register of a frame that is gone holds an object no longer
// than to the next script.
std::string logged(Machine & m, const std::string & source) {
  Eval(m, kForget);
  EXPECT_EQ(m.Run(source).result, GRCORE_OK) << source;
  for (int i = 0; i < 2; i++) {
    Eval(m, "forget();");
    collect(m.w);
  }
  Eval(m, "0;");
  return Eval(m, "log.join(' ');");
}

}  // namespace

TEST(Registries, TheConstructorAndTheMethods) {
  const Case cases[] = {
      {"return FinalizationRegistry(b);", "!TypeError"},
      {"return [undefined, null, 1, {}, 'f'].map(function (x) { return t(function () { new FinalizationRegistry(x); }); }).join('');", "!TypeError!TypeError!TypeError!TypeError!TypeError"},
      {"class R extends FinalizationRegistry {} var r = new R(b); return (r instanceof R) + Object.prototype.toString.call(r) + FinalizationRegistry.length + FinalizationRegistry.name;",
          "true[object FinalizationRegistry]1FinalizationRegistry"},
      {"var r = new FinalizationRegistry(b); return [r.register(a, 1), r.register(y, 1, y), r.register(a, 1, undefined), r.register(a)].join() + r.unregister(y) + r.unregister(y) + r.unregister(a);",
          ",,,truefalsefalse"},
      {"var r = new FinalizationRegistry(b); return [undefined, null, 1, 'a', Symbol.for('r')].map(function (x) { return t(function () { r.register(x, 2); })"
       " + (x === undefined ? '!TypeError' : t(function () { r.register(a, 2, x); })) + t(function () { r.unregister(x); }); }).join('') === '!TypeError'.repeat(15);", "true"},
      // The target and the held value may not be the same, and that is asked before the token.
      {"var r = new FinalizationRegistry(b); return t(function () { r.register(a, a); }) + t(function () { r.register(a, a, 1); }) + t(function () { r.register(a, b, a); });", "!TypeError!TypeErrorundefined"},
      {"return ['register', 'unregister'].filter(function (k) { return [{}, undefined, 1, new WeakRef(a), FinalizationRegistry.prototype].some(function (x) {"
       " return t(function () { FinalizationRegistry.prototype[k].call(x, a, 1); }) !== '!TypeError'; }); }).length;", "0"},
      {"var r = new FinalizationRegistry(b), n = {}; for (var i = 0; i < 9; i++) r.register({}, i, i % 2 ? n : a); return r.unregister(n) + '' + r.unregister(n) + r.unregister(a);", "truefalsetrue"},
  };
  check(cases);
}

// Each callback comes once with its held value: the registries in the order they were made, their records in the order of registration.
TEST(Registries, TheCallbacksComeInOrder) {
  for (const bool general : {false, true}) {
    Machine m(steady());
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    const uint64_t before = cleared(m);
    EXPECT_EQ(logged(m,
                  "var first = new FinalizationRegistry(function (h) { log.push('a' + h); }), second = new FinalizationRegistry(function (h) { log.push('b' + h); }),"
                  " third = new FinalizationRegistry(function (h) { log.push('c' + h); }), kept = {}, all = [];" // which die together
                  " function until(x) { all.push(x); return x; }"
                  " for (var i = 0; i < 100; i++) { third.register(until({}), i); second.register(until(i % 2 ? {} : Symbol()), i); first.register(i % 10 ? until({}) : kept, i); }"
                  " all = null; 0;"),
        [] {
          std::string all;
          for (const char r : {'a', 'b', 'c'}) {
            for (int i = 0; i < 100; i++) {
              if (r != 'a' || i % 10 != 0) {
                all += (all.empty() ? "" : " ") + std::string(1, r) + std::to_string(i);
              }
            }
          }
          return all;
        }());
    EXPECT_GE(cleared(m) - before, 290u);
  }
}

// They come after every promise job, and those a callback makes after the callbacks of its registry.
TEST(Registries, TheCallbacksComeAfterTheOtherJobs) {
  for (const bool same : {false, true}) {
    Machine m(same ? deterministic(steady()) : steady());
    add_gc(m);
    Eval(m, kForget);
    Eval(m,
        "var r = new FinalizationRegistry(function (h) { log.push(h); Promise.resolve().then(function () { log.push('job of ' + h); }); });"
        " (function () { r.register({}, 1); r.register({}, 2); })(); forget(); 0;");
    Eval(m, "forget(); gc(); log.push('script'); Promise.resolve().then(function () { log.push('job'); }).then(function () { log.push('last'); }); 0;");
    EXPECT_EQ(Eval(m, "log.join();"), "script,job,last,1,2,job of 1,job of 2");
  }
}

// A callback that throws ends its job and loses its own record alone: the rest come in another job.
TEST(Registries, ACallbackMayThrow) {
  Machine m;
  EXPECT_EQ(logged(m,
                "var r = new FinalizationRegistry(function (h) { log.push(h); if (h % 2) throw h; }); (function () { for (var i = 1; i < 6; i++) r.register({}, i); })(); 0;"),
      "1 2 3 4 5");
}

// A callback may do as it likes with its registry, and with the collector.
TEST(Registries, ACallbackMayChangeItsRegistry) {
  Machine m;
  add_gc(m);
  EXPECT_EQ(logged(m,
                "var token = {}, r = new FinalizationRegistry(function (h) { log.push(h); if (h === 1) { log.push(r.unregister(token)); for (var i = 10; i < 30; i++) r.register({}, i); }"
                " if (h === 4) { forget(); gc(); gc(); } });"
                " (function () { r.register({}, 1); r.register({}, 2, token); r.register({}, 3, token); r.register({}, 4); r.register({}, 5); })(); 0;").substr(0, 12),
      "1 true 4 5 1");
  EXPECT_EQ(Eval(m, "log.slice(4).join();"), "10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29");
}

// A record whose target has died is in the registry until its callback is called, so it can be unregistered; a registry that nothing
// reaches is gone with its callbacks; and one whose cleanup is under way is called for no record twice.
TEST(Registries, WhatIsUnregisteredOrUnreachableIsNotCalled) {
  Machine m;
  add_gc(m);
  EXPECT_EQ(logged(m,
                "var token = {}, r = new FinalizationRegistry(function (h) { log.push(h); }); (function () { r.register({}, 1, token); r.register({}, 2);"
                " new FinalizationRegistry(function (h) { log.push('never ' + h); }).register({}, 3); })(); forget(); gc(); gc(); log.push(r.unregister(token)); 0;"),
      "true 2");
}

// Refused memory at every place in turn, while the cleanup is looked for, enqueued and run: what a refusal ends is ended, and the next run
// goes on, so that every callback comes once and in order. Only the one whose call was refused may be missing.
TEST(Registries, ARefusalLosesNoCallback) {
  for (const bool handles : {false, true}) {
    uint32_t ended = 0, late = 0;
    for (uint64_t nth = 1;; nth += nth < 400 ? 1 : nth / 8) {
      SCOPED_TRACE(std::string(handles ? "handle " : "allocation ") + std::to_string(nth));
      Machine m(steady());
      Eval(m, kForget);
      Eval(m,
          "var r = new FinalizationRegistry(function (h) { log.push(h); }), s = new FinalizationRegistry(function (h) { log.push(h); });"
          " (function () { for (var i = 1; i < 4; i++) { r.register({}, i); s.register({}, i + 3); } })(); 0;");
      Eval(m, "forget();");
      collect(m.w);
      m.fault_handles = handles;
      const Ran ran = m.Run("0;", false, GLECMA_FAULT_OOM, nth);
      m.fault_handles = false;
      const std::string first = Eval(m, "log.join('');"), all = Eval(m, "log.join('');");
      ended += ran.result != GRCORE_OK;
      late += first != all;
      if (all != "123456") {
        ASSERT_GE(all.size(), 5u) << all;
        std::string by_registry = all; // the rest of the first's may come after the second's
        std::stable_partition(by_registry.begin(), by_registry.end(), [](char c) { return c < '4'; });
        ASSERT_TRUE(std::is_sorted(by_registry.begin(), by_registry.end())) << all;
        ASSERT_EQ(std::set<char>(all.begin(), all.end()).size(), all.size()) << all;
        ASSERT_NE(ran.result, GRCORE_OK);
      }
      if (m.fault_left != 0) {
        break;
      }
    }
    EXPECT_GT(ended, 10u);
    EXPECT_GT(late, 0u) << "no refusal left callbacks for the next run";
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
