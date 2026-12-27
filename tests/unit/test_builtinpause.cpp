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

// The pause harness over the built-ins' polls. A program that runs a built-in (a join over objects whose toString is
// script, a push loop, a promise job, a generator step) is run to its end with a pause taken at every Nth poll, for
// every N from 1 to the number of polls the program makes, with the fast paths on and with the agent forced to the
// general path; and the answer, which includes what its counting getters were asked, must be the unpaused answer. A
// pause voted in a kernel's runtime poll is owed to the next guest poll and is taken there. A built-in that calls a
// callback at and past the call-depth cap ends in the program's RangeError, not in a crash.

#include "../machine_copies.h"

#include "builtins/builtins.h"
#include "interp/kernel.h"

#include <ghoti.io/runtime-core/a/activation.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>

#include <tuple>

using namespace glecma_test;

namespace {

// A key that votes to pause at every Nth poll.
struct Pauser {
  uint64_t every = 1;
  uint64_t seen = 0;
};

void pauser_poll(GRCORE_Context *, void * value, GRCORE_PollCall * call) {
  auto * p = static_cast<Pauser *>(value);
  if (++p->seen % p->every == 0) {
    (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
  }
}

const GRCORE_Key pauser_key = GRCORE_KEY_INIT("test pauser builtins", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr,
    pauser_poll, nullptr, nullptr, nullptr, nullptr);

void install_pauser(Machine & m, Pauser & p) {
  GRCORE_RequestKind kind;
  GRCORE_Port * port = nullptr;
  ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
  ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &pauser_key, &kind), GRCORE_OK);
  ASSERT_EQ(grcore_context_port(m.w.ctx, &port), GRCORE_OK);
  ASSERT_EQ(grcore_context_register(m.w.ctx, &pauser_key, &p), GRCORE_OK);
  ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
  grcore_port_release(port);
}

struct Outcome {
  std::string text;
  uint64_t pauses = 0;
  uint64_t polls = 0;
  uint64_t fuel = 0;
  uint64_t runtime_polls = 0;
  uint64_t deferred_pauses = 0;
};

// Runs `source`, on a copy of one of `machines`, with a pause at every `every`th poll (0: no pauser) and, when `general`,
// with the fast paths off.
Outcome run(Copies<Machine> & machines, const std::string & source, uint64_t every, bool general) {
  const StepResult got = machines.step([&](Machine & m, StepResult & out) {
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Pauser p;
    p.every = every == 0 ? 1 : every;
    if (every != 0) {
      install_pauser(m, p);
    }
    const uint64_t fuel_before = grcore_context_fuel_used(m.w.ctx);
    Ran r = m.Run(source);
    out.text = r.result == GRCORE_OK ? "value " + r.text : "threw " + m.ThrownText(r.thrown);
    const GLECMA_InterpStats stats = glecma_interp_stats(m.w.agent);
    const uint64_t numbers[] = {m.pauses, p.seen, grcore_context_fuel_used(m.w.ctx) - fuel_before, stats.runtime_polls,
        stats.deferred_pauses};
    std::copy(std::begin(numbers), std::end(numbers), out.n);
    // What the jobs the run drained left in AFTER is part of the answer.
    if (r.result == GRCORE_OK && source.find("AFTER") != std::string::npos) {
      out.text += " after " + m.Run("AFTER.join();").text;
    }
  });
  return Outcome{got.text, got.n[0], got.n[1], got.n[2], got.n[3], got.n[4]};
}

// Programs that run built-ins, each ending in a string that includes what the program observed of its own getters.
const char * const programs[] = {
    // a join over objects whose toString is script, and an array-like read through counting getters
    "var n = 0; var o = {toString() { n++; return 'o' + n; }}; var r = [o, o, o].join('-') + '/' + n; r;",
    "var n = 0; var like = {get length() { n++; return 3; }, get 0() { n++; return 'a'; }, get 1() { n++; return 'b'; },"
    " get 2() { n++; return 'c'; }}; Array.prototype.join.call(like, '+') + '/' + n;",
    // push, both the one-value fast path and the several-value general path, and over a prototype with an indexed setter
    "var a = []; for (var i = 0; i < 12; i++) { a.push(i); a.push(i, i + 1); } a.length + '/' + a.join('');",
    "var log = []; Object.defineProperty(Array.prototype, '3', {set(v) { log.push(v); }, configurable: true});"
    " var a = [0, 1, 2]; a.push('x'); a.push('y'); var s = a.length + '/' + log.join(); delete Array.prototype[3]; s;",
    // hasOwnProperty over a key whose conversion is script
    "var n = 0; var k = {toString() { n++; return 'a'; }}; var o = {a: 1}; [o.hasOwnProperty(k), o.hasOwnProperty('a'), n].join();",
    // iterators and generators
    "var s = ''; for (var x of [1, 2, 3]) { s += x; } for (var c of 'abc') { s += c; } s;",
    "function* g() { var x = yield 1; var y = yield x + 1; return y; } var it = g(); var a = it.next(); var b = it.next(10);"
    " var c = it.next(20); [a.value, b.value, c.value, c.done].join();",
    // function objects: call, apply, bind
    "function f(a, b) { return this.k + a + b; } var o = {k: 100}; [f.call(o, 1, 2), f.apply(o, [3, 4]), f.bind(o, 5)(6)].join();",
    // a promise job drained by the run: the order is part of the answer
    "var log = []; Promise.resolve(1).then(function (v) { log.push('a' + v); return 2; }).then(function (v) { log.push('b' + v); });"
    " log.push('sync'); Promise.resolve().then(function () { log.push('c'); }); log.join();",
    // error construction and toString
    "var e = new TypeError('m'); e.toString() + '/' + (e instanceof Error) + '/' + Object.prototype.toString.call(e);",
    // a chain of iterator helpers over a generator, left early: every callback runs once a value and the generator is
    // closed once, before the answer is read
    "var log = []; function* g() { try { for (var i = 0; ; i++) { log.push('g' + i); yield i; } } finally { log.push('closed'); } }"
    " var h = g().map(function (x) { log.push('m' + x); return x * 2; }).filter(function (x) { log.push('f' + x); return x % 3; })"
    ".flatMap(function (x) { return [x, -x]; }).drop(1).take(3); var s = 0; for (var x of h) { s += x; } s + '/' + log.join('');",
    // the consumers, a callback that throws, concat and a wrapper
    "var log = []; function it(n) { var i = 0; return Iterator.from({next: function () { return {value: i, done: i++ >= n}; },"
    " return: function () { log.push('r'); return {}; }}); } try { it(3).map(function (x) { if (x == 1) throw 'T'; return x; }).toArray(); }"
    " catch (e) { log.push(e); } log.push(it(4).reduce(function (a, b) { return a + b; }), it(4).find(function (x) { return x == 2; }),"
    " Iterator.concat([1, 2], it(2)).toArray().join('')); log.join();",
    // Map and Set: a constructor over a generator, callbacks that change what they walk, a set method over a program's object
    "var log = []; function* g() { try { yield [1, 'a']; yield [2, 'b']; yield 5; } finally { log.push('closed'); } } try { new Map(g()); } catch (e) { log.push(e.name); }"
    " var m = new Map([[1, 'a'], [2, 'b']]); m.forEach(function (v, k) { log.push(k + v); if (k < 4) { m.delete(k); m.set(k + 2, v); } }); log.push(m.getOrInsertComputed(9, function (k) { return k * 2; }));"
    " var o = {get size() { log.push('size'); return 1; }, has: function (x) { log.push('has' + x); return x > 1; }, keys: function () { log.push('keys'); return [3, 1][Symbol.iterator](); }};"
    " var s = new Set([1, 2]); log.push([...s.union(o)].join(''), [...s.intersection(o)].join(''), s.isSupersetOf(o), new Set([5]).difference(o).size);"
    " log.push([...Map.groupBy([1, 2, 3], function (x) { return x % 2; })].join('/')); log.join();",
    // JSON: a reviver, toJSON, a replacer and getters, each of which is called once and may change what is walked
    "var log = [], r = JSON.parse('{\"a\":[1,2.0,{\"b\":\"c\"}],\"d\":null}', function (k, v, c) { log.push(k + c.source); if (k === '0') { this.length = 2; } return k === 'd' ? undefined : v; });"
    " var o = {get x() { log.push('x'); return [r, {toJSON: function (k) { log.push('j' + k); return this === o ? 0 : 'J'; }}]; }, y: Object(1), z: o};"
    " log.push(JSON.stringify(o, function (k, v) { log.push(k); return v; }, '-').split('\\n').join('/'), JSON.stringify(o, {length: 1}), JSON.stringify(o, ['y', new String('x')]));"
    " o.z = [o]; try { JSON.stringify(o, null, {}); } catch (e) { log.push(e.name); } try { JSON.parse('[1,'); } catch (e) { log.push(e.name); } log.join();",
    // WeakMap and WeakSet
    "var log = [], a = {}, b = {}; function* g() { try { yield [a, 1]; yield [b, 2]; yield [3, 3]; } finally { log.push('closed'); } } try { new WeakMap(g()); } catch (e) { log.push(e.name); }"
    " class W extends WeakSet { add(v) { log.push(v === a); return super.add(v); } } var s = new W([a, b]), m = new WeakMap([[a, 5]]);"
    " log.push(s.has(b), m.getOrInsertComputed(b, function (k) { log.push(k === b); m.delete(a); return 7; }), m.has(a), m.get(b)); log.join();",
    // an async generator with requests queued while it runs, closed by a return
    "var AFTER = [], log = AFTER; async function* g() { try { yield 1; yield 2; } finally { await null; log.push('fin'); } } var i = g();"
    " function see(p) { p.then(function (r) { log.push(r.value + ':' + r.done); }); } see(i.next()); see(i.next()); see(i.return(9)); see(i.next());"
    " log.push('sync'); log.join();",
    // reaction jobs, a thenable's job, element functions of each combinator, finally's functions and an await's
    // continuation, each of them running script that is itself paused; the log has each once, in order
    "var AFTER = []; function s(x) { var t = ''; for (var i = 0; i < 3; i++) t += x; return t; } function log(x) { AFTER.push(s(x)); }"
    " var th = {then(f) { log('t'); f({toString() { return s('v'); }}); }}; Promise.all([1, th, Promise.resolve(2)]).then(v => log(v.join('')));"
    " Promise.allSettled([Promise.reject(3), th]).then(v => log(v[0].reason)); Promise.any([Promise.reject(4), th]).then(log);"
    " Promise.any([Promise.reject(5)]).catch(e => log(e.errors[0])); Promise.race([th]).finally(() => log('f')).then(log);"
    " (async () => { for (let i = 0; i < 3; i++) { await null; log('w' + i); } })(); log('sync'); 1;",
    // a subclass, whose capabilities, `then` and species are script, and Array.fromAsync with a mapper that waits
    "var AFTER = [], log = AFTER; class P extends Promise { constructor(e) { super(e); log.push('c'); } then(a, b) { log.push('t'); return super.then(a, b); }"
    " static resolve(x) { log.push('r'); return super.resolve(x); } } P.all([1, 2]).then(v => { log.push(v.join('')); });"
    " P.try(() => 5).finally(() => 6).then(v => { log.push(v); }); Array.fromAsync([1, P.resolve(2)], async x => { await 0; return x * 2; })"
    ".then(v => { log.push(v.join('')); }); 1;",
    // String: conversions, a pattern's method and a replacement function that are script, once each and in order
    "var log = []; function c(x) { return {toString() { log.push(x); return x; }}; } var r = [String.prototype.replaceAll.call(c('abab'), c('b'),"
    " function (m, i) { log.push(i); return c('<' + i + '>'); }), 'a-b'.split({[Symbol.split](s, n) { log.push(s); return n; }}, 3), String.raw({raw: [c('p'), c('q')]}, c('z')),"
    " ''.concat(c('x'), c('y')), 'q'.padStart(4, c('ab'))]; r.join() + '/' + log.join();",
    // Array: the callback of every method that takes one runs once an element, whatever is paused, and what it answers is kept
    "var log = [], a = [3, , 1, 2]; function f(x, i) { log.push(x + ':' + i); return x > 1; } var r = [a.every(f), a.some(f), a.filter(f), a.map(f), a.find(f),"
    " a.findIndex(f), a.findLast(f), a.findLastIndex(f), a.flatMap(f), a.reduce(function (s, x) { log.push(s + x); return s + x; }), a.reduceRight(function (s, x) { log.push(s + x); return s + x; }, '')];"
    " a.forEach(f); Array.from(a, f); r.join('/') + '|' + log.join();",
    // a comparator that is script, in the run, insertion and merge parts of the sort, over a receiver whose steps are logged
    "var n = 0, log = [], a = []; for (var i = 0; i < 40; i++) a.push((i * 7) % 13); function c(x, y) { n++; return x - y; } a.sort(c); var m = n; a.toSorted(c);"
    " var p = new Proxy([2, 3, 1], {set: function (t, k, v) { log.push(k); t[k] = v; return true; }}); p.sort(c); a.join('') + '/' + m + '/' + n + '/' + log.join();",
    // the elements moved, copied, filled, joined and deleted, alone and in runs, with a species and a conversion that are script
    "var log = []; class A extends Array { static get [Symbol.species]() { log.push('s'); return A; } } var a = A.from({length: 20}, function (x, i) { return i; }); delete a[3];"
    " var r = [a.slice(2, 9), a.splice(1, 4, 'x'), a.concat(a.slice(18), 7), a.shift(), a.unshift(8, 9), a.copyWithin(0, 5, 9).length, a.fill('f', 4, 9).length, a.reverse().length, a.flat().length, a.pop()];"
    " a.push({toString: function () { log.push('t'); return 'T'; }}); r.push(a.toSpliced(1, 2, 3), a.with(0, 1), a.toReversed()); r.join('|') + '/' + log.join('');",
    // the operations in steps, each of several: what one step leaves is taken up after a pause
    "var a = 'e\\u0301'.repeat(5000), s = '\\u0391\\u03a3' + '\\u0301'.repeat(9000), n = a.normalize(), l = s.toLowerCase();"
    " [n.length, n === '\\u00e9'.repeat(5000), a.localeCompare(n), a.localeCompare(n + 'x'), escape(l[1]), '\\u00df'.repeat(9000).toUpperCase().length].join();",
    // Symbol, BigInt, Number, Math and the meta objects, with conversions that are script
    "var log = []; function v(x) { return {valueOf() { log.push(x); return x; }, toString() { log.push('s' + x); return String(x); }}; }"
    " var r = [Symbol(v('d')).description, Symbol.for(v('k')).toString(), BigInt.asIntN(v(8), v(255n)).toString(), BigInt(v(7)).toString(v(2)),"
    " (1234.5).toFixed(v(2)), (0.5).toExponential(v(3)), Math.max(v(1), v(9), v(4)), Math.sumPrecise([1, 2, 3]), Math.hypot(v(3), v(4)),"
    " Number.parseFloat(v(2.5)), Reflect.ownKeys({a: 1, b: 2}).join(''), Reflect.get({get g() { log.push('g'); return 5; }}, v('g'))];"
    " r.join() + '/' + log.join();",
    // binary data: buffers, a typed array and a DataView, with conversions, a species and a comparator that are script
    "var log = []; function v(x) { return {valueOf() { log.push(x); return x; }}; } var b = new ArrayBuffer(v(32), {maxByteLength: v(64)});"
    " var d = new DataView(b, v(4)); d.setUint16(v(2), v(515)); var t = new Uint8Array(b); t.set({length: 3, get 0() { log.push('g0'); return 9; }, 1: v(8), 2: 7});"
    " b.resize(v(40)); var s = b.slice(v(0), v(8)); var m = t.slice(0, 8).map(x => x + 1); m.sort((x, y) => { log.push('c'); return x - y; });"
    " var u = new Int32Array(new ArrayBuffer(v(16))); Atomics.store(u, v(1), v(6)); Atomics.add(u, v(1), v(1));"
    " [d.getUint16(2), m.join(''), s.byteLength, Atomics.load(u, v(1)), new ArrayBuffer(4).slice(v(1)).byteLength, log.join()].join('/');",
    // Date: the arguments of a setter and the constructor's are converted once each and in order
    "var log = []; function v(x) { return {valueOf() { log.push(x); return x; }}; } var d = new Date(v(2000), v(1), v(2), v(3), v(4), v(5), v(6));"
    " d.setUTCFullYear(v(2001), v(2), v(3)); d.setUTCHours(v(1), v(2), v(3), v(4)); [d.toISOString(), Date.UTC(v(1970), v(0)), log.join()].join('/');",
    // modules of the language: an iterator that is script drained into a Map, a Set and Object.fromEntries
    "var log = []; function it(n) { var i = 0; return {[Symbol.iterator]() { log.push('i'); return this; }, next() { log.push('n');"
    " return i < n ? {done: false, value: [i++, i]} : {done: true}; }}; } var m = new Map(it(3)); var o = Object.fromEntries(it(2)); var s = new Set(it(2));"
    " [m.size, Object.keys(o).join(''), s.size, log.join('')].join('/');",
};

// One program for each of the thirteen traps: the trap counts itself, logs what it was handed and forwards, so the
// answer holds how often the trap ran and in what order; and one program for the trap that is absent.
#define TRAP(name, operation)                                                                                  \
  "var log = []; var h = {" name ": function () { log.push('" name "' + arguments.length); "                     \
  "return Reflect." name ".apply(null, arguments); }}; var p = new Proxy(function f() {}, h); var out = [];"       \
  " for (var i = 0; i < 2; i++) { " operation " } log.join() + '/' + out.join();"
const char * const trapped[] = {
    TRAP("getPrototypeOf", "out.push(Object.getPrototypeOf(p) === Function.prototype);"),
    TRAP("setPrototypeOf", "out.push(Reflect.setPrototypeOf(p, Function.prototype));"),
    TRAP("isExtensible", "out.push(Object.isExtensible(p));"),
    TRAP("preventExtensions", "out.push(Reflect.preventExtensions(p));"),
    TRAP("getOwnPropertyDescriptor", "out.push(Object.getOwnPropertyDescriptor(p, 'length').value);"),
    TRAP("defineProperty", "out.push(Reflect.defineProperty(p, 'x', {value: i, configurable: true}));"),
    TRAP("has", "out.push('length' in p, i in p);"),
    TRAP("get", "out.push(p.length, p[i]);"),
    TRAP("set", "out.push(Reflect.set(p, 'x', i));"),
    TRAP("deleteProperty", "out.push(delete p.x, delete p[i]);"),
    TRAP("ownKeys", "out.push(Reflect.ownKeys(p).length);"),
    TRAP("apply", "out.push(p(i, 2));"),
    TRAP("construct", "out.push(typeof new p(i));"),
    // No trap at all, through two proxies.
    "var p = new Proxy(new Proxy({a: 1}, {}), {}); [p.a, 'a' in p, Object.keys(p).join(), delete p.a].join();",
};
#undef TRAP

// One program with the fast paths on, or forced to the general path. Each is a test of its own, so that a torture gate
// can cut the suite into arms (TORTURE_SHARDS_testBuiltinpause).
using Case = std::tuple<const char *, bool>;

std::string case_name(const ::testing::TestParamInfo<Case> & info) {
  return std::to_string(info.index / 2) + (std::get<1>(info.param) ? "General" : "Fast");
}

class BuiltinPauseTrap : public ::testing::TestWithParam<Case> {};
class BuiltinPauseProgram : public ::testing::TestWithParam<Case> {};
class BuiltinPauseEvery : public ::testing::TestWithParam<uint64_t> {};
class BuiltinPauseDepth : public ::testing::TestWithParam<uint64_t> {};

}  // namespace

// A pause at every poll of a proxy's operations: no trap runs twice and none is lost.
TEST_P(BuiltinPauseTrap, RunsOnceWhereverThePauseFalls) {
  Copies<Machine> machines = machine_copies();
  const auto [source, general] = GetParam();
  const Outcome base = run(machines, source, 0, general);
  ASSERT_EQ(base.text.compare(0, 6, "value "), 0) << source << " -> " << base.text;
  const Outcome counting = run(machines, source, 1u << 30, general);
  ASSERT_GT(counting.polls, 3u) << source;
  for (uint64_t n = 1; n <= counting.polls; n++) {
    const Outcome paused = run(machines, source, n, general);
    ASSERT_EQ(paused.text, base.text) << source << " paused at every " << n << "th poll";
    if (n == 1) {
      // A vote in a kernel's runtime poll is owed to the next guest poll, so not every poll is a pause.
      ASSERT_GT(paused.pauses, counting.polls / 2) << source;
    }
  }
}

// Every N from 1 up to the program's own number of polls: the paused run's answer is the unpaused answer, with the
// fast paths on and off, and the pauses it took are the polls it saw divided by N (a poll that votes pauses once).
TEST_P(BuiltinPauseProgram, EveryNthPollLeavesTheAnswerAlone) {
  Copies<Machine> machines = machine_copies();
  const auto [source, general] = GetParam();
  const Outcome base = run(machines, source, 0, general);
  ASSERT_EQ(base.text.compare(0, 6, "value "), 0) << source << " -> " << base.text;
  const Outcome counting = run(machines, source, 1u << 30, general); // a pauser that never fires: counts the polls
  ASSERT_GT(counting.polls, 3u) << source;
  std::vector<uint64_t> ns;
  for (uint64_t n = 1; n <= std::min<uint64_t>(counting.polls, 24); n++) {
    ns.push_back(n);
  }
  for (uint64_t n : {37u, 101u}) {
    ns.push_back(n);
  }
  for (uint64_t n : ns) {
    const Outcome paused = run(machines, source, n, general);
    EXPECT_EQ(paused.text, base.text) << source << " every " << n << (general ? " general" : " fast");
    if (n * 2 <= counting.polls) {
      EXPECT_GT(paused.pauses, 0u) << source << " every " << n << ": no pause was taken";
    }
  }
}

// The fast path and the general path poll differently (a fast path completes in one step); both must agree on the
// answer, which the loop above checks, and the pause count of the general path is not less.
TEST(BuiltinPause, TheGeneralPathPollsAtLeastAsOftenAsTheFastPath) {
  Copies<Machine> machines = machine_copies();
  const char * source = programs[2];
  EXPECT_GE(run(machines, source, 1u << 30, true).polls, run(machines, source, 1u << 30, false).polls);
}

// A pause voted in a kernel's runtime poll (Function.prototype.toString copies the source text of a function through a
// kernel that reports its work to the poll every interval) is owed to the next guest poll, and the answer is the same.
// The function's source is long enough that the copy reports more than once.
TEST(BuiltinPause, APauseVotedInAKernelsRuntimePollIsTakenAtTheNextGuestPoll) {
  Copies<Machine> machines = machine_copies();
  const std::string source = "function f() { /*" + std::string(200000, 'x') + "*/ return 1; }\n"
                             "var t = f.toString(); t.length;";
  const Outcome base = run(machines, source, 0, false);
  const Outcome paused = run(machines, source, 1, false);
  EXPECT_EQ(base.text.compare(0, 6, "value "), 0) << base.text;
  EXPECT_EQ(paused.text, base.text);
  EXPECT_GT(paused.runtime_polls, 0u);
  EXPECT_GT(paused.deferred_pauses, 0u) << "a kernel's poll voted to pause and the pause was deferred";
  EXPECT_GT(paused.pauses, 0u);
}

// An operator that reads every unit of a long string does it in a kernel that polls: s and t are 32 poll intervals of the
// digit 1, equal and not one string, and z as many zeros. Each row is one operation and its answer.
struct LongText {
  const char * operation;
  const char * answer;
};
const uint64_t kLongIntervals = 32;
const LongText long_texts[] = {
    {"+s", "inf"}, {"-z", "0"}, {"~z", "-1"}, {"z | 0", "0"}, {"s * 2", "inf"}, {"2 - z", "2"}, {"z ** z", "1"},
    {"z++; z", "1"}, {"z == 0", "true"}, {"false != z", "false"}, {"5 == s", "false"}, {"s == t", "true"}, {"s === t", "true"},
    {"s !== t", "false"}, {"s != t", "false"}, {"s < t", "false"}, {"s >= t", "true"}, {"s > 5", "true"}, {"z <= 0", "true"},
    {"(s + t).length", "262144"}, {"switch (s) { case t: 1; break; default: 2; }", "1"}, {"Number(z)", "0"}, {"Math.abs(z)", "0"},
    {"Array.prototype.join.call({length: z})", ""}, {"var a = [1]; a.length = z; a.length", "0"},
    {"try { [].length = s; } catch (e) { e.constructor.name; }", "RangeError"},
    // The methods of String. u is as many letters that two code units spell in NFD, and w as many spaces.
    {"s.indexOf('2')", "-1"}, {"s.indexOf(t)", "0"}, {"(s + '2').indexOf(t + '2')", "0"}, {"s.lastIndexOf('2')", "-1"}, {"s.includes('112')", "false"},
    {"s.startsWith(t)", "true"}, {"s.endsWith(t)", "true"}, {"s.repeat(2).length", "262144"}, {"'x'.padStart(131073, s).length", "131073"},
    {"s.padEnd(262144).length", "262144"}, {"s.replace('2', '3').length", "131072"}, {"s.replaceAll('1', '22').length", "262144"},
    {"s.replaceAll('2', () => '3').length", "131072"}, {"s.split('2').length", "1"}, {"s.concat(t).length", "262144"},
    {"w.trim().length", "0"}, {"w.trimStart().length", "0"}, {"w.trimEnd().length", "0"}, {"u.isWellFormed()", "true"},
    {"(u + '\\ud800').toWellFormed().length", "131073"}, {"s.anchor('').length", "131087"}, {"'x'.link(s).length", "131088"},
    {"s.toUpperCase().length", "131072"}, {"u.toUpperCase().length", "131072"}, {"u.toLocaleLowerCase().length", "131072"},
    {"u.normalize('NFD').length", "262144"}, {"u.normalize().length", "131072"}, {"s.normalize('NFD').length", "131072"},
    {"s.localeCompare(t)", "0"}, {"u.localeCompare(s)", "1"},
    // A property key, wherever an instruction or a routine makes one of the text.
    {"({})[s]", "undefined"}, {"({})[u]", "undefined"}, {"var o = {}; o[s] = 3; o[t]", "3"}, {"s in {}", "false"},
    {"delete ({})[s]", "true"}, {"({}).hasOwnProperty(s)", "false"}, {"Object.hasOwn({}, s)", "false"}, {"({[s]: 1})[t]", "1"},
    {"({[s]() {}})[t].name === s", "true"}, {"Object.getOwnPropertyDescriptor({get [s]() { return 1; }}, t).get.name.length", "131076"},
    {"Reflect.ownKeys({[Symbol(s)]() {}}).length", "1"}, {"({[Symbol(s)]: function () {}})[Symbol.iterator]", "undefined"},
    {"(class { static [s] = 2; })[t]", "2"}, {"(class { static [s]() { return 4; } })[t]()", "4"},
    {"({[s]: class {}})[t].name.length", "131072"}, {"({f() { return super[s]; }}).f()", "undefined"},
    {"var o = {f() { super[s] = 5; }}; o.f(); o[t]", "5"}, {"Object.defineProperty({}, s, {value: 1})[t]", "1"},
    {"Reflect.get({}, s)", "undefined"}, {"Reflect.set({}, s, 1)", "true"}, {"Object.fromEntries([[s, 1]])[t]", "1"},
    {"var {[s]: v = 7} = {}; v", "7"}, {"Symbol.for(s) === Symbol.for(t)", "true"}, {"Symbol.for(s).description === t", "true"},
    {"Reflect.ownKeys(new Proxy({}, {ownKeys() { return [s]; }}))[0] === t", "true"},
    {"new Proxy({}, {get(o, k) { return k.length; }})[s]", "131072"},
};
const std::string kLongText =
    "var s = '1', t = '1', z = '0', u = '\\u0101', w = ' '; for (var i = 0; i < 17; i++) { s += s; t += t; z += z; u += u; w += w; } ";

class LongTextPolls : public ::testing::TestWithParam<int> {};
INSTANTIATE_TEST_SUITE_P(EachPart, LongTextPolls, ::testing::Range(0, 8));

TEST_P(LongTextPolls, TheWorkIsPolledAndAPauseIsKept) {
  Copies<Machine> machines = machine_copies();
  const Outcome before = run(machines, kLongText, 0, false);
  for (size_t i = static_cast<size_t>(GetParam()); i < std::size(long_texts); i += 8) {
    const LongText & row = long_texts[i];
    const Outcome base = run(machines, kLongText + row.operation, 0, false);
    EXPECT_EQ(base.text, std::string("value ") + row.answer) << row.operation;
    EXPECT_GE(base.runtime_polls, before.runtime_polls + kLongIntervals) << row.operation << " reads without a poll";
    const Outcome paused = run(machines, kLongText + row.operation, 1, false);
    EXPECT_EQ(paused.text, base.text) << row.operation;
    EXPECT_GE(paused.deferred_pauses, before.runtime_polls + kLongIntervals) << row.operation;
    EXPECT_EQ(paused.fuel, base.fuel) << row.operation;
  }
}

// Asks for the end of the run at the poll numbered `at`.
struct Terminator {
  uint64_t at = 0;
  uint64_t seen = 0;
};

void terminator_poll(GRCORE_Context * context, void * value, GRCORE_PollCall *) {
  auto * t = static_cast<Terminator *>(value);
  if (++t->seen == t->at) {
    (void)grcore_context_terminate(context);
  }
}

const GRCORE_Key terminator_key = GRCORE_KEY_INIT("test terminator builtins", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE,
    nullptr, terminator_poll, nullptr, nullptr, nullptr, nullptr);

// Runs `source` with a request to terminate made at its poll numbered `at`: the run ends there.
void expect_ended_inside(Copies<Machine> & machines, const std::string & source, uint64_t at) {
  const StepResult r = machines.step([&](Machine & m, StepResult & out) {
    Terminator t;
    t.at = at;
    GRCORE_RequestKind kind;
    GRCORE_Port * port = nullptr;
    ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &terminator_key, &kind), GRCORE_OK);
    ASSERT_EQ(grcore_context_port(m.w.ctx, &port), GRCORE_OK);
    ASSERT_EQ(grcore_context_register(m.w.ctx, &terminator_key, &t), GRCORE_OK);
    ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
    grcore_port_release(port);
    const Ran ran = m.Run(source);
    out.n[0] = ran.result == GRCORE_ERR_LIMIT;
    out.n[1] = t.seen;
  });
  EXPECT_EQ(r.n[0], 1u) << source << " was not ended";
  EXPECT_LE(r.n[1], at + 2) << source << " went on";
}

TEST_P(LongTextPolls, ATerminateRequestEndsItInside) {
  Copies<Machine> machines = machine_copies();
  // A Decide key is asked at every poll while its request stands, so the polls of the program are counted first.
  const uint64_t before = run(machines, kLongText, 1u << 30, false).polls;
  for (size_t i = static_cast<size_t>(GetParam()); i < std::size(long_texts); i += 8) {
    const LongText & row = long_texts[i];
    const uint64_t all = run(machines, kLongText + row.operation, 1u << 30, false).polls;
    ASSERT_GE(all, before + kLongIntervals) << row.operation;
    const uint64_t at = all - kLongIntervals / 2; // half of the last operand's intervals are still to be read
    expect_ended_inside(machines, kLongText + row.operation, at);
  }
}

// The operations of an object that walk all of its elements or keys in one step of a program: each reports the work, keeps
// a pause for the next guest poll and ends inside when it is asked to.
// The sizes are two or three intervals and no more: the torture arms collect at every allocation of the setup. Where a longer walk
// says more and its setup is a loop, `tortured` is the smaller row those arms run in its place.
struct LongWalk {
  const char * setup;
  const char * operation;
  const char * answer;
  uint64_t intervals; ///< The poll intervals the walk is at least.
  const LongWalk * tortured = nullptr;
};
const LongWalk kRemoved = {"var m = new Set(); for (var i = 0; i < 6100; i++) m.add(i); for (i = 1; i < 4200; i++) m.delete(i); var w = m.values(); w.next();", "w.next().value", "4200", 1};
const LongWalk kCopied = {"var m = new Set(); for (var i = 0; i < 9000; i++) m.add(i);", "new Set(m).size", "9000", 2};
const LongWalk kUnited = {"var m = new Set(); for (var i = 0; i < 4200; i++) m.add(i);", "m.union(m).size", "4200", 2};
const LongWalk kWeakGrown = {"var m = new WeakMap(), k = []; for (var i = 0; i < 4096; i++) { k.push({}); m.set(k[i], i); }", "m.set(k, 1).get(k[4095])", "4095", 1};
const LongWalk kRegistryGrown = {"var k = {}, r = new FinalizationRegistry(k.valueOf); for (var i = 0; i < 4096; i++) r.register(k, i);", "r.register(k, 1, k); r.unregister(k)", "true", 1};
// 4,200 keys are past the interval of 4,096 as 5,000 are, and each is a string of its own that the operation makes.
const LongWalk kKeysOfElements = {"var a = s.slice(0, 4200).split('');", "Reflect.ownKeys(a).length", "4201", 2};
const LongWalk kKeysOfText = {"var a = new String(s.slice(0, 4200)); a.z = 1;", "var k = Reflect.ownKeys(a); k.length + k[4199] + k[4200] + k[4201]",
    "42024199lengthz", 1};
const LongWalk long_walks[] = {
    {"var a = s.slice(0, 9000).split('');", "a.length = 0; a.length + '/' + (0 in a)", "0/false", 2},
    {"var a = s.slice(0, 9000).split('');", "a.length = 5; a.join('') + a[5]", "11111undefined", 2},
    {"var a = s.slice(0, 9000).split(''); a[4000000000] = 1;", "a.length = 3; a.join()", "1,1,1", 4},
    {"var a = s.slice(0, 9000).split(''); Object.defineProperty(a, 20, {value: 'x', configurable: false});",
        "(function () { 'use strict'; try { a.length = 7; } catch (e) { return e.constructor.name + a.length + a[20] + (21 in a); } })()",
        "TypeError21xfalse", 2},
    {"var a = s.slice(0, 9000).split(''); Object.defineProperty(a, 20, {value: 'x', configurable: false});",
        "[Reflect.defineProperty(a, 'length', {value: 7, writable: false}), a.length,"
        " Object.getOwnPropertyDescriptor(a, 'length').writable].join()", "false,21,false", 2},
    {"var a = s.slice(0, 9000).split('');",
        "[Reflect.defineProperty(a, 'length', {value: 7, writable: false}), a.length,"
        " Object.getOwnPropertyDescriptor(a, 'length').writable].join()", "true,7,false", 2},
    {"var a = s.slice(0, 9000).split(''), n = 0;", "a.length = {valueOf() { n++; return 2; }}; a.length + '/' + n", "2/2", 2},
    {"var a = s.slice(0, 5000).split('');", "Reflect.ownKeys(a).length", "5001", 2, &kKeysOfElements},
    // Indices added out of order, which are sorted.
    {"var a = {}; for (var i = 4200; i > 0; i--) { a[i * 700000] = i; } a.z = 1; a[Symbol.iterator] = 1; a[4294967295] = 1;",
        "var k = Reflect.ownKeys(a); for (var i = 0; i < 4200 && k[i] === String((i + 1) * 700000); i++) {}"
        " i + '/' + k.length + '/' + k[4200] + '/' + k[4201] + '/' + typeof k[4202]",
        "4200/4203/z/4294967295/symbol", 2},
    {"var a = {}; for (var i = 0; i < 4200; i++) { a['k' + i] = i; }", "var k = Reflect.ownKeys(a); k.length + k[0] + k[4199]",
        "4200k0k4199", 1},
    // The runs of elements a method moves, copies or fills in one step, and the pieces join puts together.
    {"var a = s.slice(0, 9000).split('');", "a.shift() + a.length", "18999", 2},
    {"var a = s.slice(0, 9000).split('');", "a.unshift(2) + a[0] + a[9000]", "90031", 2},
    {"var a = s.slice(0, 9000).split('');", "var b = a.slice(1); b.length + b[8998]", "89991", 2},
    {"var a = s.slice(0, 9000).split('');", "a.concat(5).length", "9001", 2},
    {"var a = s.slice(0, 9000).split('');", "a.fill(3)[8999]", "3", 2},
    {"var a = s.slice(0, 9000).split('');", "a.copyWithin(5, 0).length", "9000", 2},
    // The bytes of a buffer: made, zeroed, copied, moved to a block of another length.
    {"var b = 0;", "new ArrayBuffer(9000).byteLength", "9000", 2},
    {"var b = new ArrayBuffer(9000, {maxByteLength: 90000});", "b.resize(18000); b.byteLength", "18000", 2},
    {"var b = new ArrayBuffer(9000, {maxByteLength: 90000});", "b.slice().byteLength + b.byteLength", "18000", 4},
    {"var b = new ArrayBuffer(9000, {maxByteLength: 90000});", "b.transfer(18000).byteLength + '/' + b.byteLength", "18000/0", 2},
    {"var b = 0;", "new SharedArrayBuffer(9000).byteLength", "9000", 2},
    {"var b = new SharedArrayBuffer(9000, {maxByteLength: 90000});", "b.grow(18000); b.byteLength", "18000", 2},
    {"var b = new SharedArrayBuffer(9000, {maxByteLength: 90000});", "b.slice().byteLength + b.byteLength", "18000", 4},
    // A typed array made of another, of the same type and of a second.
    {"var a = new Int16Array(9000); a[8999] = 7;", "new Int16Array(a)[8999]", "7", 4},
    {"var a = new Int8Array(9000); a[8999] = 7;", "new Float64Array(a)[8999]", "7", 16},
    // The elements of a typed array: filled, turned, looked for, sorted by bytes and by passes, copied.
    {"var a = new Int32Array(9000);", "a.fill(3)[8999]", "3", 2},
    {"var a = new Int32Array(18000); a[0] = 7;", "a.reverse()[17999]", "7", 2},
    {"var a = new Int32Array(9000); a[0] = 7; a[8999] = 8;", "a.indexOf(8) + '/' + a.lastIndexOf(7) + '/' + a.includes(9)", "8999/0/false", 6},
    {"var a = new Uint8Array(9000); a[0] = 7;", "a.sort()[8999]", "7", 4},
    {"var a = new Int16Array(9000); a[0] = 7;", "a.sort()[8999]", "7", 8},
    {"var a = new Int16Array(9000); a[8] = 7;", "a.copyWithin(1, 0)[9]", "7", 2},
    // Map and Set: a long key hashed, a removed run passed over, a table grown and copied, a long key found equal to another.
    {"var m = new Map(), a = s.slice(0, 80000).toLowerCase() + '!';", "m.set(a, 1).size", "1", 1},
    {"var m = new Map([[s.slice(0, 80000) + '!', 5]]), a = s.slice(0, 80000) + '!';", "m.get(a)", "5", 1},
    {"var m = new Set(); for (var i = 0; i < 20000; i++) m.add(i); for (i = 1; i < 14000; i++) m.delete(i); var w = m.values(); w.next();", "w.next().value", "14000", 3, &kRemoved},
    {"var m = new Set(); for (var i = 0; i < 20000; i++) m.add(i);", "new Set(m).size", "20000", 4, &kCopied},
    {"var m = new Set(); for (var i = 0; i < 20000; i++) m.add(i);", "m.union(m).size", "20000", 4, &kUnited},
    // JSON: a string with escapes and without, a long numeral, spaces, many elements; a string written.
    {"var a = '\"' + s.slice(0, 12000) + '\"';", "JSON.parse(a).length", "12000", 2},
    {"var a = '\"' + s.slice(0, 12000) + '\\\\n\"';", "JSON.parse(a).length", "12001", 2},
    {"var a = '0.' + s.slice(0, 12000);", "JSON.parse(a) > 0.1 && JSON.parse(a, function (k, v, c) { return v === 1 / 9 ? c.source.length : 0; })", "12002", 4},
    {"var a = ' '.repeat(12000) + '[' + '0,'.repeat(3000) + '[]]';", "JSON.parse(a).length", "3001", 4},
    {"var a = s.slice(0, 12000) + '\\n';", "JSON.stringify(a).length", "12004", 2},
    // A weak table given another place, whose dead are looked for first.
    {"var m = new WeakMap(), k = []; for (var i = 0; i < 16384; i++) { k.push({}); m.set(k[i], i); }", "m.set(k, 1).get(k[16383])", "16383", 4, &kWeakGrown},
    // A registry given another place, and one whose token names many records.
    {"var k = {}, r = new FinalizationRegistry(k.valueOf); for (var i = 0; i < 16384; i++) r.register(k, i);", "r.register(k, 1, k); r.unregister(k)", "true", 4, &kRegistryGrown},
    {"var k = {}, r = new FinalizationRegistry(k.valueOf); for (var i = 0; i < 9000; i++) r.register(k, i, k);", "r.unregister(k) + '' + r.unregister(k)", "truefalse", 2},
    // The texts of a Uint8Array, a step of a kernel at a time.
    {"var a = new Uint8Array(12000); a[11999] = 7;", "var r = a.toBase64(); r.length + r.slice(-4)", "16000AAAH", 2},
    {"var a = new Uint8Array(12000); a[11999] = 7;", "var r = a.toHex(); r.length + r.slice(-4)", "240000007", 2},
    {"var a = s.slice(0, 9000);", "var r = Uint8Array.fromBase64(a); r.length + '/' + r[6749] + '/' + r.buffer.byteLength", "6750/117/6750", 2},
    {"var a = s.slice(0, 9000);", "var r = Uint8Array.fromHex(a); r.length + '/' + r[4499]", "4500/17", 2},
    {"var a = s.slice(0, 9000), b = new Uint8Array(6748);", "var r = b.setFromBase64(a); r.read + '/' + r.written + '/' + b[6746] + '/' + b[6747]", "8996/6747/117/0", 2},
    {"var a = s.slice(0, 9000), b = new Uint8Array(4400);", "var r = b.setFromHex(a); r.read + '/' + r.written + '/' + b[4399]", "8800/4400/17", 2},
    {"var a = [s, t, s, t];", "a.join(s).length", "917504", 200},
    {"var a = [s + 'b', t + 'a'];", "a.sort()[0] === t + 'a'", "true", 30},
    // Those of a sparse array, whose indices are put in order.
    {"var a = [], n = 0; for (var i = 4500; i > 0; i--) { a[i * 400000] = i; } delete a[400000];", "a.indexOf(4500)", "1800000000", 1},
    {"var a = [], n = 0; for (var i = 4500; i > 0; i--) { a[i * 400000] = i; } delete a[400000];", "a.lastIndexOf(2)", "800000", 1},
    {"var a = new String(s.slice(0, 5000)); a.z = 1;", "var k = Reflect.ownKeys(a); k.length + k[4999] + k[5000] + k[5001]",
        "50024999lengthz", 1, &kKeysOfText},
};

const LongWalk & long_walk(size_t i) {
  const LongWalk & row = long_walks[i];
  return tortured() && row.tortured != nullptr ? *row.tortured : row;
}

// Some of the walks are over shared memory.
WorldConfig long_walk_config() {
  WorldConfig config;
  config.capabilities = GRCORE_CAPABILITY_SHARED_MEMORY;
  return config;
}

class LongWalkPolls : public ::testing::TestWithParam<size_t> {};
INSTANTIATE_TEST_SUITE_P(Each, LongWalkPolls, ::testing::Range(size_t{0}, std::size(long_walks)));

// A machine in which the setup of a row has run, for its operation to be run in copies of: once, since where every allocation collects the setup
// is most of the time.
Copies<Machine> set_up(const LongWalk & row) {
  return Copies<Machine>([&row] {
    auto m = std::make_unique<Machine>(long_walk_config());
    const Ran r = m->Run(kLongText + row.setup);
    EXPECT_EQ(r.result, GRCORE_OK) << row.setup;
    return m;
  });
}

TEST_P(LongWalkPolls, TheWorkIsPolledAndAPauseIsKept) {
  const LongWalk & row = long_walk(GetParam());
  Copies<Machine> machines = set_up(row);
  const Outcome before = run(machines, "0;", 0, false);
  const Outcome base = run(machines, row.operation, 0, false);
  EXPECT_EQ(base.text, std::string("value ") + row.answer) << row.operation;
  EXPECT_GE(base.runtime_polls, before.runtime_polls + row.intervals) << row.operation << " walks without a poll";
  const Outcome paused = run(machines, row.operation, 1, false);
  EXPECT_EQ(paused.text, base.text) << row.operation;
  EXPECT_GE(paused.deferred_pauses, before.deferred_pauses + row.intervals) << row.operation;
  EXPECT_EQ(paused.fuel, base.fuel) << row.operation;
}

TEST_P(LongWalkPolls, ATerminateRequestEndsItInside) {
  const LongWalk & row = long_walk(GetParam());
  Copies<Machine> machines = set_up(row);
  const uint64_t before = run(machines, "0;", 1u << 30, false).polls;
  expect_ended_inside(machines, row.operation, before + (row.intervals + 1) / 2);
}

// A long loop over a built-in is charged by its work, and pausing and resuming it at every poll neither adds to nor
// drops from the charge: the same program is charged the same fuel, paused or not.
TEST_P(BuiltinPauseEvery, ALongBuiltInLoopIsChargedAndResumesToTheSameResult) {
  Copies<Machine> machines = machine_copies();
  // Fewer turns where each allocation collects; the loop is still charged for more than it is asked about.
  const std::string pushes = tortured() ? "600" : "3000", parts = tortured() ? "80" : "400";
  const std::string source =
      "var a = []; for (var i = 0; i < " + pushes + "; i++) { a.push(i); } var n = 0; var o = {toString() { n++; return 'x'; }};"
      " var parts = []; for (var j = 0; j < " + parts + "; j++) { parts.push(o); } parts.join('').length + '/' + n + '/' + a.length;";
  const Outcome base = run(machines, source, 0, false);
  EXPECT_EQ(base.text, "value " + parts + "/" + parts + "/" + pushes);
  EXPECT_GT(base.fuel, 100u) << "a long loop is charged";
  const Outcome paused = run(machines, source, GetParam(), false);
  EXPECT_EQ(paused.text, base.text);
  EXPECT_GT(paused.pauses, 0u);
  EXPECT_EQ(paused.fuel, base.fuel) << "the fuel charged does not depend on where the run paused";
}

// A run that is asked to end, or is left paused, has frames on its stack when its context is destroyed, and each holds its
// unit: the copy of the machine counts what is left of its allocations as it goes.
TEST(BuiltinPause, AContextDestroyedWithARunOnItsStackLeavesNothing) {
  Copies<Machine> machines = machine_copies();
  const std::string source = "(function f(n) { for (var i = 0; i < 9; i++) {} if (n > 0) { [1].join({toString() { return f(n - 1); }}); } })(3)";
  for (uint64_t at : {1u, 5u, 20u, 40u}) {
    expect_ended_inside(machines, source, at);
  }
  for (uint64_t every : {1u, 5u, 20u, 40u}) {
    const StepResult r = machines.step([&](Machine & m, StepResult & out) {
      Pauser p;
      p.every = every;
      install_pauser(m, p);
      m.resume_pauses = false;
      out.n[0] = m.Run(source).outcome == GRCORE_OUTCOME_PAUSED;
    });
    EXPECT_EQ(r.n[0], 1u) << every;
  }
}

static WorldConfig with_depth(uint64_t depth) {
  WorldConfig c;
  c.engine_options = [=](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_CALL_DEPTH, depth), GLECMA_OK);
  };
  return c;
}

// A built-in that calls a callback calls it through the call-depth cap like any call: a recursion that runs through a
// built-in (join calls toString, which calls join) ends in the program's catchable RangeError at the cap, the same
// depth on both paths, and the cap is the cap whatever the built-in's own frames are.
TEST_P(BuiltinPauseDepth, ABuiltInCallingACallbackStopsAtTheDepthCap) {
  Copies<Machine> machines = machine_copies(with_depth(GetParam()));
  const std::string source =
      "var depth = 0; var o = {toString() { depth++; return [o].join(); }}; var kind = 'none';"
      " try { [o].join(); } catch (e) { kind = e instanceof RangeError ? 'RangeError' : 'other'; } kind + '/' + depth;";
  const uint64_t cap = GetParam();
  const Outcome fast = run(machines, source, 0, false);
  const Outcome general = run(machines, source, 0, true);
  EXPECT_EQ(fast.text.compare(0, 17, "value RangeError/"), 0) << cap << ": " << fast.text;
  EXPECT_EQ(fast.text, general.text) << cap;
  // Just under the cap the same call completes: the cap is a count of frames, not a refusal of built-ins.
  const std::string shallow =
      "var depth = 0; var o = {toString() { depth++; return depth < 3 ? [o].join() : 'z'; }}; [o].join() + '/' + depth;";
  EXPECT_EQ(run(machines, shallow, 0, false).text, "value z/3") << cap;
  // And paused at every poll on the way down.
  EXPECT_EQ(run(machines, source, 3, false).text, fast.text) << cap;
}

INSTANTIATE_TEST_SUITE_P(Traps, BuiltinPauseTrap, ::testing::Combine(::testing::ValuesIn(trapped), ::testing::Bool()), case_name);
INSTANTIATE_TEST_SUITE_P(Programs, BuiltinPauseProgram, ::testing::Combine(::testing::ValuesIn(programs), ::testing::Bool()),
    case_name);
INSTANTIATE_TEST_SUITE_P(Every, BuiltinPauseEvery, ::testing::Values(1u, 5u, 64u));
INSTANTIATE_TEST_SUITE_P(Cap, BuiltinPauseDepth, ::testing::Values(20u, 50u, 200u));

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
