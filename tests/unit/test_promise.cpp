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

// Promise (clause 27.2), the AsyncFunction constructor (27.7.1), Array.fromAsync (23.1.2.2) and the operations the
// engine asks of its host for them (clause 9.5): what programs observe, in what order; what each host operation is
// given; and the realm a promise, a job and an error belong to.

#include "../machine_copies.h"

#include "heap/heap.h"
#include "interp/interp.h"
#include "interp/jobs.h"
#include "object/islots.h"

#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <utility>

using namespace glecma_test;

namespace {

// Runs `source`, which logs to LOG, and answers the log once its jobs have run.
std::string Log(Machine & m, const std::string & source) {
  Eval(m, "var LOG = []; function log(x) { LOG.push(String(x)); }\n" + source);
  return Eval(m, "LOG.join(' ');");
}

std::string Log(const std::string & source, bool general = false) {
  Machine m;
  glecma_agent_set_slow_paths_only(m.w.agent, general);
  return Log(m, source);
}

struct Case {
  const char * name;
  const char * source;
  const char * log;
};

const Case cases[] = {
    {"AThenableIsAssimilatedOneJobLater",
        "Promise.resolve({then(f) { log('t'); f(1); }}).then(log); Promise.resolve().then(() => log('a')).then(() => log('b'))"
        ".then(() => log('c')); log('sync');",
        "sync t a 1 b c"},
    {"ANativePromiseReturnedFromAReactionTakesTwoMoreJobs",
        "Promise.resolve().then(() => Promise.resolve('p')).then(log); var q = Promise.resolve();"
        " for (let i = 0; i < 5; i++) q = q.then(() => log(i));",
        "0 1 2 p 3 4"},
    {"OnlyTheFirstCallOfAResolvingFunctionCounts",
        "new Promise((f, r) => { f(1); r(2); f(3); throw 4; }).then(log, log);"
        " new Promise((f, r) => { f(new Promise(() => {})); r(2); }).then(log, log); log('end');",
        "end 1"},
    {"AThenThatThrowsAfterItResolvedIsResolved",
        "new Promise(f => f({then(g) { g(1); throw 2; }})).then(log, e => log('no' + e));"
        " new Promise(f => f({then() { throw 3; }})).then(log, e => log('e' + e));"
        " new Promise(f => f({get then() { throw 4; }})).then(log, e => log('g' + e));",
        "g4 1 e3"},
    {"APromiseResolvedWithItselfIsRejected",
        "var f, p = new Promise(g => { f = g; }); f(p); p.catch(e => log(e instanceof TypeError));"
        " var q = Promise.resolve().then(() => q); q.catch(e => log(e instanceof TypeError));",
        "true true"},
    {"CatchIsAnInvokeOfThen",
        "String.prototype.then = function (a, b) { 'use strict'; log(typeof this + a + b); return 'r'; };"
        " log(Promise.prototype.catch.call('s', 7)); delete String.prototype.then;"
        " log(Promise.prototype.catch.call({then: (a, b) => a + ',' + b}, 8));",
        "stringundefined7 r undefined,8"},
    {"FinallyPassesTheSettlementOn",
        "Promise.resolve(1).finally(function () { log(arguments.length); return 9; }).then(log);"
        " Promise.reject(2).finally(() => {}).catch(e => log('r' + e)); Promise.resolve(3).finally(() => { throw 4; }).catch(e => log('t' + e));"
        " Promise.resolve(5).finally(() => Promise.reject(6)).catch(e => log('p' + e)); Promise.resolve(7).finally('no').then(log);",
        "0 t4 7 1 r2 p6"},
    {"AllKeepsTheOrderOfTheIterable",
        "Promise.all([new Promise(f => { Promise.resolve().then(() => f('late')); }), 2, {then(f) { f(3); f(4); }}])"
        ".then(v => log(v.join())); Promise.all([]).then(v => log(v.length)); Promise.all([1, Promise.reject('x')]).catch(log);",
        "0 x late,2,3"},
    {"AllSettledDescribesEach",
        "Promise.allSettled([1, Promise.reject(2)]).then(v => { for (var d of v) log(Object.keys(d).join() + ':' + d.status + ':' + "
        "(d.status == 'fulfilled' ? d.value : d.reason)); });",
        "status,value:fulfilled:1 status,reason:rejected:2"},
    {"AnyIsTheFirstFulfilledOrAnAggregateError",
        "Promise.any([Promise.reject(1), 2, 3]).then(log); Promise.any([Promise.reject(4), Promise.reject(5)]).catch(e => {"
        " var d = Object.getOwnPropertyDescriptor(e, 'errors'); log(e instanceof AggregateError); log(e.message);"
        " log(e.errors.join()); log(d.writable + '/' + d.enumerable + '/' + d.configurable); });"
        " Promise.any([]).catch(e => log(e.errors.length));",
        "0 2 true All promises were rejected 4,5 true/false/true"},
    {"RaceIsTheFirstSettled",
        "Promise.race([new Promise(() => {}), Promise.reject(1), 2]).then(log, e => log('r' + e)); Promise.race([]).then(log);",
        "r1"},
    {"AnElementFunctionCountsOnce",
        "var fs = []; function C(executor) { return new Promise(executor); } C.resolve = x => x;"
        " function th(f, r) { fs.push(f, r); } Promise.allSettled.call(C, [{then: th}, {then: th}]).then(v => log(v[0].status + ',' + v[1].status));"
        " fs[1](1); fs[0](1); fs[0](1); log('one'); fs[2](1); fs[3](1); var s = ''; for (var f of fs) s += f.length + f.name + ','; log(s);",
        "one 1,1,1,1, rejected,fulfilled"},
    {"ACombinatorClosesAnIteratorThatDidNotFail",
        "function it(o) { return {[Symbol.iterator]() { return {next: o.next, return() { log('closed'); return {}; }}; }}; }"
        " var one = () => ({value: 1, done: false}); class C extends Promise { static resolve() { throw 'res'; } }"
        " C.all(it({next: one})).catch(log); Promise.all(it({next() { throw 'next'; }})).catch(log);"
        " Promise.all(it({next() { return 1; }})).catch(e => log(e.name)); Promise.all(5).catch(e => log(e.name));"
        " Promise.all(it({next() { return {get value() { throw 'value'; }}; }})).catch(log);",
        "closed res next TypeError TypeError value"},
    {"TryCallsNowAndSettles",
        "Promise.try((a, b) => { log('now'); return a + b; }, 1, 2).then(log); Promise.try(() => { throw 3; }).catch(log);"
        " Promise.try(5).catch(e => log(e.name)); log('sync');",
        "now sync 3 3 TypeError"},
    {"WithResolversAnswersThree",
        "var w = Promise.withResolvers(); log(Object.keys(w).join()); w.promise.then(log); w.resolve(1); w.reject(2);",
        "promise,resolve,reject 1"},
    {"SubclassesAreConstructed",
        "class P extends Promise { constructor(e) { super(e); log('new'); } } var p = P.resolve(1); log(p.then() instanceof P);"
        " log(P.resolve(p) === p); log(Promise.resolve(p) === p); class Q extends Promise { static get [Symbol.species]() { return Promise; } }"
        " log(Q.resolve(1).then() instanceof Q); log(Q.resolve(1).finally(() => {}) instanceof Q);",
        "new new true true false false false new"},
    {"ACapabilityIsWhatItsConstructorAnswered",
        "function C(e) { e(undefined, undefined); e(log, log); return {tag: 't'}; } log(Promise.reject.call(C, 'why').tag);"
        " try { Promise.reject.call(function (e) { e(log, log); e(log, log); }, 1); } catch (e) { log(e.name); }"
        " try { Promise.reject.call(function (e) { e(1, 2); }, 1); } catch (e) { log(e.name); }"
        " try { Promise.resolve.call(undefined, 1); } catch (e) { log(e.name); } try { Promise.all.call(() => {}, []); } catch (e) { log(e.name); }",
        "why t TypeError TypeError TypeError TypeError"},
    {"TheConstructorChecksInOrder",
        "try { Promise(1); } catch (e) { log(e.message); } try { new Promise(1); } catch (e) { log(e.name); }"
        " var order = []; var NT = new Proxy(function () {}, {get(t, k) { order.push(k); return t[k]; }});"
        " try { Reflect.construct(Promise, [1], NT); } catch (e) {} log(order.length); Reflect.construct(Promise, [() => {}], NT); log(order.join());",
        "Promise constructor cannot be invoked without 'new' TypeError 0 prototype"},
    {"AFunctionOfTheEnginesHasNoCaptureAScriptCanReach",
        // A resolving function is an ordinary function: no bound function to instanceof, to a construction or to toString.
        "var f; new Promise(g => { f = g; }); try { ({}) instanceof f; } catch (e) { log(e.name); }"
        " try { new f(); } catch (e) { log(e.name); } log(f.name === ''); log(f.length); log('prototype' in f); log(Object.getOwnPropertyNames(f).join());",
        "TypeError TypeError true 1 false length,name"},
    {"AsyncFunctionCompiles",
        "var AF = (async function () {}).constructor; log(AF.name + AF.length); log(Object.getPrototypeOf(AF) === Function);"
        " var f = AF('a', 'b', 'return await a + b'); log(f.name); log(f instanceof AF); log('prototype' in f); f(1, 2).then(log);"
        " try { new f(); } catch (e) { log(e.name); } try { AF('await await'); } catch (e) { log(e.name); }"
        " log(f.toString() === 'async function anonymous(a,b\\n) {\\nreturn await a + b\\n}');",
        "AsyncFunction1 true anonymous true false TypeError SyntaxError true 3"},
    {"FromAsyncOverEachKindOfInput",
        "Array.fromAsync([1, Promise.resolve(2)]).then(v => log(v.join())); Array.fromAsync({length: 2, 0: Promise.resolve('a'), 1: 'b'}, async x => x + 1)"
        ".then(v => log(v.join())); async function* g() { yield 1; yield 2; } Array.fromAsync(g(), function (x, k) { return this.n + x + k; }, {n: 10})"
        ".then(v => log(v.join())); Array.fromAsync(null).catch(e => log(e.name)); Array.fromAsync([], 1).catch(e => log(e.name));",
        "TypeError TypeError a1,b1 1,2 11,13"},
    {"FromAsyncClosesWhatItLeaves",
        "function it() { return {[Symbol.asyncIterator]() { return {async next() { return {value: 1, done: false}; }, async return() {"
        " log('closed'); throw 'ignored'; }}; }}; } Array.fromAsync(it(), () => { throw 'map'; }).catch(log)"
        ".then(() => Array.fromAsync(it(), async () => { throw 'async'; })).catch(log)"
        ".then(() => Array.fromAsync.call(function () { return Object.freeze({}); }, it())).catch(e => log(e.name));",
        "closed map closed async closed TypeError"},
    {"FromAsyncConstructsItsReceiver",
        "function C() { this.args = arguments.length; } Array.fromAsync.call(C, [1, 2]).then(c => log([c instanceof C, c.args, c.length].join()))"
        ".then(() => Array.fromAsync.call(C, {length: 2})).then(c => log([c instanceof C, c.args, c.length].join()));",
        "true,0,2 true,1,2"},
};

class PromiseCase : public ::testing::TestWithParam<std::tuple<Case, bool>> {};

}  // namespace

TEST_P(PromiseCase, LogsWhatTheEditionSays) {
  const auto & [c, general] = GetParam();
  EXPECT_EQ(Log(c.source, general), c.log) << c.source;
}

INSTANTIATE_TEST_SUITE_P(All, PromiseCase, ::testing::Combine(::testing::ValuesIn(cases), ::testing::Bool()),
    [](const auto & info) { return std::string(std::get<0>(info.param).name) + (std::get<1>(info.param) ? "General" : "Fast"); });

/* ---- The host's operations (clause 9.5) ------------------------------------------------------------------------- */

namespace {

// A host that records what it is asked. The jobs it keeps it holds in an array of the engine's, made beforehand, since
// a host operation may not allocate.
struct Host {
  Machine m;
  GLECMA_Handle second = GLECMA_NO_HANDLE;
  std::vector<std::string> heard;
  GLECMA_Handle jobs = GLECMA_NO_HANDLE; // where jobs are held instead of in the engine's queue
  uint32_t job_count = 0;
  bool keep_jobs = false;
  int made = 0;
  std::function<void()> on_enter;
  std::vector<bool> kept_at_enter;

  std::string Realm(GLECMA_Value v) {
    return glecma_value_is_undefined(v) ? "none" : v == get(m.w.agent, m.realm) ? "first" : v == get(m.w.agent, second) ? "second" : "?";
  }
  static Host * Of(void * user) { return static_cast<Host *>(user); }

  Host() {
    EXPECT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_slots_new(m.w.agent, 8, &jobs, nullptr), GLECMA_OK);
    // The second realm's global object is OTHER in the first.
    GLECMA_Handle ours = GLECMA_NO_HANDLE, theirs = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &ours, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_global_object(m.w.agent, second, &theirs, nullptr), GLECMA_OK);
    EXPECT_TRUE(define(m.w.agent, ours, name_key(m.w.agent, "OTHER"), data_desc(theirs)));
    GLECMA_InternalHooks h{};
    h.size = sizeof h;
    h.enqueue_promise_job = [](void * user, GLECMA_Agent * agent, GLECMA_Value job, GLECMA_Value realm) {
      Host * host = Of(user);
      host->heard.push_back("job:" + host->Realm(realm));
      if (host->keep_jobs) {
        EXPECT_EQ(glecma_slots_set(agent, host->jobs, host->job_count++, job), GLECMA_OK);
      } else {
        glecma_job_queue_push(agent, job);
      }
    };
    h.enqueue_cleanup_job = [](void * user, GLECMA_Agent * agent, GLECMA_Value job, GLECMA_Value realm) {
      Host * host = Of(user);
      host->heard.push_back("cleanup:" + host->Realm(realm));
      if (host->keep_jobs) {
        EXPECT_EQ(glecma_slots_set(agent, host->jobs, host->job_count++, job), GLECMA_OK);
      } else {
        glecma_job_queue_push(agent, job);
      }
    };
    h.make_job_callback = [](void * user, GLECMA_Agent *, GLECMA_Value callback) -> GLECMA_Value {
      Host * host = Of(user);
      host->heard.push_back(glecma_value_is_object(callback) ? "make" : "make?");
      return glecma_number_from_int32(++host->made);
    };
    h.job_callback_enter = [](void * user, GLECMA_Agent * agent, GLECMA_Value v) {
      Host * host = Of(user);
      host->heard.push_back("enter" + Machine::Describe(v));
      host->kept_at_enter.push_back(!glecma_value_is_undefined(glecma_agent_root(agent, GLECMA_ROOT_KEPT_ALIVE)));
      if (host->on_enter) {
        host->on_enter();
      }
    };
    h.job_callback_leave = [](void * user, GLECMA_Agent *, GLECMA_Value v) {
      Of(user)->heard.push_back("leave" + Machine::Describe(v));
    };
    h.promise_rejection = [](void * user, GLECMA_Agent * agent, GLECMA_Value promise, bool handled, GLECMA_Value realm) {
      GLECMA_Value state = GLECMA_UNDEFINED;
      EXPECT_TRUE(glecma_islot_get(agent, promise, GLECMA_ISLOT_PROMISE_STATE, &state));
      EXPECT_EQ(Machine::Describe(state), "2") << "the host hears of a promise that is rejected by now";
      Of(user)->heard.push_back(std::string(handled ? "handle:" : "reject:") + Of(user)->Realm(realm));
    };
    h.enqueue_promise_job_user = h.enqueue_cleanup_job_user = h.make_job_callback_user = h.job_callback_enter_user = h.job_callback_leave_user =
        h.promise_rejection_user = this;
    EXPECT_EQ(glecma_agent_set_internal_hooks(m.w.agent, &h), GLECMA_OK);
  }
  // What the host heard while `source` and its jobs ran, of the kinds whose names begin with one of `kinds`.
  std::string Heard(const std::string & source, std::initializer_list<const char *> kinds) {
    heard.clear();
    made = 0;
    Ran r = m.Run(source);
    EXPECT_EQ(r.result, GRCORE_OK) << source;
    std::string out;
    for (const std::string & h : heard) {
      if (std::any_of(kinds.begin(), kinds.end(), [&](const char * k) { return h.rfind(k, 0) == 0; })) {
        out += (out.empty() ? "" : " ") + h;
      }
    }
    return out;
  }
};

}  // namespace

// HostMakeJobCallback is asked when a handler is passed, once for each function and for nothing else; the call of the
// job is between the two notifications, which are given the value it answered; and a call that throws has both.
TEST(PromiseHost, AHandlerIsMadeAJobCallbackWhenItIsPassedAndIsCalledBetweenTwoNotifications) {
  Host h;
  EXPECT_EQ(h.Heard("new Promise(() => {}).then(() => {}, () => {});", {"make", "enter", "leave"}), "make make");
  EXPECT_EQ(h.Heard("Promise.resolve(1).then(() => {}, () => {});", {"make", "enter", "leave"}), "make make enter1 leave1");
  EXPECT_EQ(h.Heard("Promise.reject(1).then(undefined, () => { throw 2; }).then(3, 4);", {"make", "enter", "leave"}),
      "make enter1 leave1");
  EXPECT_EQ(h.Heard("Promise.resolve({then(f) { f(1); }});", {"make", "enter", "leave"}), "make enter1 leave1");
  EXPECT_EQ(h.Heard("Promise.resolve({then(f) { throw 1; }}).catch(() => {});", {"make", "enter", "leave"}),
      "make make enter1 leave1 enter2 leave2");
}

// A job's realm is its handler's, or none; a function of another realm brings its own, and the resolution of a promise
// with a thenable takes the realm of the thenable's `then`.
TEST(PromiseHost, AJobIsEnqueuedForTheRealmOfItsHandler) {
  Host h;
  EXPECT_EQ(h.Heard("Promise.resolve().then(() => {});", {"job"}), "job:first");
  EXPECT_EQ(h.Heard("Promise.resolve().then();", {"job"}), "job:none");
  EXPECT_EQ(h.Heard("Promise.resolve().then(OTHER.Function('return 1'));", {"job"}), "job:second");
  EXPECT_EQ(h.Heard("Promise.resolve({then: OTHER.Function('')});", {"job"}), "job:second");
  EXPECT_EQ(h.Heard("var r = OTHER.Proxy.revocable(OTHER.Function(''), {}); var p = Promise.resolve(); r.revoke(); p.then(r.proxy);",
                {"job"}), "job:first") << "a revoked proxy has no realm, so the current one is taken";
}

// The queue and its policy are the host's to replace: a job it keeps does not run, one it gives back runs in the next
// drain, in the order it gives them, each once.
TEST(PromiseHost, AHostThatKeepsTheJobsDecidesWhenAndInWhatOrderTheyRun) {
  Host h;
  h.keep_jobs = true;
  Eval(h.m, "var LOG = []; for (let i = 0; i < 4; i++) Promise.resolve(i).then(x => { LOG.push(x); }); 0;");
  ASSERT_EQ(h.job_count, 4u);
  collect(h.m.w);
  EXPECT_EQ(Eval(h.m, "LOG.join();"), "") << "no job runs that the host has not given to the queue";
  h.keep_jobs = false;
  for (uint32_t i = h.job_count; i-- > 0;) {
    GLECMA_Value job = GLECMA_UNDEFINED;
    ASSERT_EQ(glecma_slots_get(h.m.w.agent, h.jobs, i, &job), GLECMA_OK);
    glecma_job_queue_push(h.m.w.agent, job);
  }
  Eval(h.m, "0;");
  EXPECT_EQ(Eval(h.m, "LOG.join();"), "3,2,1,0");
}

// The tracker hears of a promise rejected with no handler, and of its first handler if it had been, and is told the
// realm the promise was made in, by whichever route it was made.
TEST(PromiseHost, TheRejectionTrackerIsGivenTheRealmThePromiseWasMadeIn) {
  Host h;
  EXPECT_EQ(h.Heard("var p = Promise.reject(1); 0;", {"reject", "handle"}), "reject:first");
  EXPECT_EQ(h.Heard("p.then(undefined, () => {}); p.then(undefined, () => {}); 0;", {"reject", "handle"}), "handle:first");
  EXPECT_EQ(h.Heard("var f; new Promise((a, r) => { f = r; }).catch(() => {}); f(1);", {"reject", "handle"}), "")
      << "a promise with a handler is not reported";
  const std::pair<const char *, const char *> routes[] = {
      {"new P((f, r) => r(1));", "reject"},
      {"P.reject(1);", "reject"},
      {"Promise.reject.call(P, 1);", "reject"},
      {"P.withResolvers().reject(1);", "reject"},
      {"P.try(() => { throw 1; });", "reject"},
      {"P.try.call(P, () => { throw 1; });", "reject"},
      {"P.all.call(P, 1);", "reject"},
      {"Promise.all.call(P, 1);", "reject"},
      {"Promise.any.call(P, []);", "reject"},
      {"new F('return (async function () { throw 1; })()')();", "reject"},
      {"new F('return (async function* () { throw 1; })().next()')();", "reject"},
      {"new F('return Array.fromAsync(null)')();", "reject"},
  };
  for (const char * realm : {"first", "second"}) {
    for (const auto & [source, want] : routes) {
      const std::string from = std::string(realm) == "first" ? "globalThis" : "OTHER";
      const std::string program = "(function (P, F) { " + std::string(source) + " })(" + from + ".Promise, " + from + ".Function); 0;";
      EXPECT_EQ(h.Heard(program, {"reject", "handle"}), std::string(want) + ":" + realm) << program;
    }
  }
}

// The realm is the one of creation and nothing after it: a promise of the second realm rejected, and handled, by code of
// the first is the second's still.
TEST(PromiseHost, ThePromisesRealmIsNotTheRealmOfWhoSettlesIt) {
  Host h;
  EXPECT_EQ(h.Heard("var g; var q = new OTHER.Promise(OTHER.Function('f', 'r', 'this.R = r')); OTHER.R(1); 0;", {"reject"}), "reject:second");
  EXPECT_EQ(h.Heard("Promise.prototype.then.call(q, undefined, () => {}); 0;", {"handle"}), "handle:second");
  EXPECT_EQ(h.Heard("Promise.prototype.then.call(OTHER.Promise.reject(1)).constructor = 0; 0;", {"reject"}),
      "reject:second reject:second") << "the derived promise is of the constructor's realm";
}

// The TypeError of a promise resolved with itself is of the realm of the promise's resolving functions, whoever's
// reaction did it.
TEST(PromiseHost, ASelfResolutionThrowsInTheRealmOfThePromise) {
  Host h;
  Eval(h.m, "var LOG = []; var p = OTHER.Promise.resolve().then(() => p); p.catch(e => { LOG.push(e instanceof OTHER.TypeError); });"
      " var q = Promise.resolve().then(OTHER.Function('return this.Q')); OTHER.Q = q; q.catch(e => { LOG.push(e instanceof TypeError); });");
  EXPECT_EQ(Eval(h.m, "LOG.join();"), "true,true");
  // The reaction is enqueued by the first realm's code, and the promise it resolves is the second's.
  Eval(h.m, "LOG = []; var f, o = new Promise(r => { f = r; }); o.constructor = OTHER.Promise;"
      " var w = OTHER.Promise.prototype.then.call(o, () => w); w.catch(e => { LOG.push(e instanceof OTHER.TypeError); }); f();");
  EXPECT_EQ(Eval(h.m, "LOG.join();"), "true");
}

// The cleanup callback of a registry is made a job callback when the registry is made, and called between the two notifications; the job is
// enqueued for the realm of the registry, whose own is the callback's or another; and once until it has begun, however often the drain
// ends meanwhile.
TEST(PromiseHost, ACleanupJobIsTheHostsToEnqueue) {
  Host h;
  const std::string forget = "(function () { var a = 1, b = 2, c = 3, d = 4, e = 5, f = 6; return a + b + c + d + e + f; })();";
  EXPECT_EQ(h.Heard("var LOG = [], R = new FinalizationRegistry(function (v) { 'use strict'; LOG.push(v, this === undefined, arguments.length); }),"
                    " S = new OTHER.FinalizationRegistry(function (v) { LOG.push(v); });"
                    " var held = [{}, {}, {}]; R.register(held[0], 1); R.register(held[1], 2); S.register(held[2], 3); 0;", {"make", "cleanup"}), "make make");
  // The targets live until they are let go of here, and are then found by whichever run comes after the collection that cleared them: the
  // second, or the first when every allocation collects.
  const auto let_go = [&](std::initializer_list<const char *> kinds) {
    const std::string first = h.Heard("held = undefined; " + forget, kinds);
    collect(h.m.w);
    const std::string second = h.Heard(forget, kinds);
    return first.empty() || second.empty() ? first + second : first + " | " + second;
  };
  h.keep_jobs = true;
  EXPECT_EQ(let_go({"cleanup", "enter", "leave"}), "cleanup:first cleanup:second");
  EXPECT_EQ(h.Heard("held = {}; R.register(held, 4); 0;", {"cleanup"}), "");
  EXPECT_EQ(let_go({"cleanup"}), "") << "each has a job already";
  GLECMA_Agent * a = h.m.w.agent;
  h.keep_jobs = false;
  for (uint32_t i = 0; i < h.job_count; i++) {
    GLECMA_Value job = GLECMA_UNDEFINED;
    ASSERT_EQ(glecma_slots_get(a, h.jobs, i, &job), GLECMA_OK);
    glecma_job_queue_push(a, job);
  }
  EXPECT_EQ(h.Heard("0;", {"cleanup", "enter", "leave"}), "enter1 leave1 enter1 leave1 enter1 leave1 enter2 leave2");
  EXPECT_EQ(Eval(h.m, "LOG.join();"), "1,true,1,2,true,1,4,true,1,3");
}

// Targets that die in the very run that registered them: its queue is emptied first, then the cleanup jobs are enqueued, a registry's one, in the
// order the registries were made, and each callback runs once, in the order of registration. A collection when the promise job is entered
// makes them die there; where every allocation collects they are dead before.
TEST(PromiseHost, TargetsThatDieInTheFirstRunAreCleanedUpAtItsEnd) {
  Host h;
  h.on_enter = [&] { collect(h.m.w); };
  EXPECT_EQ(h.Heard("var LOG = [], R = new FinalizationRegistry(function (v) { LOG.push(v); }),"
                    " S = new OTHER.FinalizationRegistry(function (v) { LOG.push(v); });"
                    " (function () { S.register({}, 1); R.register({}, 2); R.register({}, 3); S.register({}, 4); })();"
                    " (function () { var a = 1, b = 2, c = 3, d = 4, e = 5, f = 6; return a + b + c + d + e + f; })();"
                    " Promise.resolve().then(function () { LOG.push('job'); }); 0;", {"cleanup", "enter", "leave"}),
      "enter3 leave3 cleanup:first cleanup:second enter1 leave1 enter1 leave1 enter2 leave2 enter2 leave2");
  EXPECT_EQ(Eval(h.m, "LOG.join();"), "job,2,3,1,4");
  h.on_enter = nullptr;
  collect(h.m.w);
  EXPECT_EQ(h.Heard("0;", {"cleanup", "enter", "leave"}), "") << "nothing is cleaned up twice";
}

// ClearKeptObjects runs when the script has ended and when each job has, so nothing one of them kept is kept in the next.
TEST(PromiseHost, WhatAJobKeptAliveIsLetGoWhenItEnds) {
  Host h;
  GLECMA_Agent * a = h.m.w.agent;
  h.on_enter = [&] { ASSERT_EQ(glecma_agent_set_root(a, GLECMA_ROOT_KEPT_ALIVE, get(a, h.m.realm)), GLECMA_OK); };
  ASSERT_EQ(glecma_agent_set_root(a, GLECMA_ROOT_KEPT_ALIVE, get(a, h.m.realm)), GLECMA_OK);
  Eval(h.m, "Promise.resolve().then(() => {}).then(() => {}).then(() => {}); 0;");
  EXPECT_EQ(h.kept_at_enter, (std::vector<bool>{false, false, false}));
  EXPECT_TRUE(glecma_value_is_undefined(glecma_agent_root(a, GLECMA_ROOT_KEPT_ALIVE)));
}

// The own keys are in the order V8 creates them, where the edition fixes none.
TEST(PromiseObject, ItsOwnKeysAreInV8sOrder) {
  EXPECT_EQ(Log("for (var k of Reflect.ownKeys(Promise)) log(typeof k == 'symbol' ? k.description : k);"
                " for (var k of Reflect.ownKeys(Promise.prototype)) log(typeof k == 'symbol' ? k.description : k);"),
      "length name prototype all allSettled any race resolve reject withResolvers try Symbol.species"
      " constructor then catch finally Symbol.toStringTag");
}

/* ---- The drain -------------------------------------------------------------------------------------------------- */

// An exception that leaves a job (a capability's own function that throws) ends that job and nothing else: the jobs after
// it run, and the run's result is the script's.
TEST(PromiseJobs, AnExceptionThatLeavesAJobEndsThatJobAlone) {
  for (bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    EXPECT_EQ(Eval(m, "var LOG = []; class T extends Promise { constructor(e) { super(() => {}); e(() => { LOG.push('t'); throw 1; },"
                      " () => { throw 2; }); } } var p = Promise.resolve(1); p.constructor = {[Symbol.species]: T};"
                      " p.then(() => { LOG.push('a'); }); p.then(() => { LOG.push('b'); throw 3; }); Promise.resolve().then(() => { LOG.push('c'); });"
                      " 'script';"),
        "script");
    EXPECT_EQ(Eval(m, "LOG.join();"), "a,t,b,c");
  }
}

// Jobs run in the order they were enqueued, those enqueued by a job after all that were there, across a collection.
TEST(PromiseJobs, ALongQueueIsFirstInFirstOut) {
  // Under the collection torture every allocation collects, and the cost grows with the square of the queue.
  const bool tortured = std::getenv("GRHEAP_TORTURE") != nullptr || std::getenv("GRHEAP_MARK_TORTURE") != nullptr;
  const int n = tortured ? 40 : 300;
  Machine m;
  Eval(m, "var N = " + std::to_string(n) + ", LOG = [], want = []; for (let i = 0; i < N; i++) { want.push(i); Promise.resolve().then(() => { LOG.push(i);"
          " Promise.resolve().then(() => { LOG.push(1000 + i); }); }); } for (let i = 0; i < N; i++) want.push(1000 + i); 0;");
  EXPECT_EQ(Eval(m, "LOG.length + '/' + (LOG.join() === want.join());"), std::to_string(2 * n) + "/true");
}

// A script that ends with an uncaught exception has left its jobs like any other: the same run drains the queue, those
// that jobs add included, and ends with the exception, which nothing a job does replaces.
namespace {

// A key whose poll, from its `at`th on, asks for one thing: a pause every time, or once a termination.
struct AtPoll {
  uint64_t at = 1, seen = 0;
  bool terminate = false;
};

void at_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  auto * p = static_cast<AtPoll *>(value);
  p->seen++;
  if (p->terminate && p->seen == p->at) {
    (void)grcore_context_terminate(context);
  } else if (!p->terminate && p->seen >= p->at) {
    (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
  }
}

const GRCORE_Key at_poll_key = GRCORE_KEY_INIT("test promise poll", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr,
    at_poll, nullptr, nullptr, nullptr, nullptr);

void install(Machine & m, AtPoll & p) {
  GRCORE_RequestKind kind;
  GRCORE_Port * port = nullptr;
  ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
  ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &at_poll_key, &kind), GRCORE_OK);
  ASSERT_EQ(grcore_context_port(m.w.ctx, &port), GRCORE_OK);
  ASSERT_EQ(grcore_context_register(m.w.ctx, &at_poll_key, &p), GRCORE_OK);
  ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
  grcore_port_release(port);
}

// The jobs, on the first line: the first adds two, a capability's function throws out of the third, the last throws, and
// each throws and catches an error of its own. In order they log "abtcde".
const std::string jobs_line =
    "var LOG = [], E; class T extends Promise { constructor(e) { super(() => {}); e(() => { LOG.push('t'); throw 1; }, () => { throw 2; }); } }"
    " function job(n) { try { null.x; } catch (e) { LOG.push(n); } }"
    " Promise.resolve().then(() => { job('a'); Promise.resolve().then(() => { job('d'); }).then(() => { job('e'); }); });"
    " var p = Promise.resolve(1); p.constructor = {[Symbol.species]: T}; p.then(() => { job('b'); });"
    " Promise.resolve().then(() => { job('c'); throw 4; });";
const std::string throwing_lines = "\nfunction fail() {\n  E = new RangeError('boom'); throw E; }\nfail();";

// The run ended with the exception of the script: its value, its site and its stack are those of a script that left no
// job. The queue is empty after it, so nothing runs again.
void ends_with_the_exception(Machine & m, const Ran & r, const std::string & stack, const std::string & at) {
  ASSERT_EQ(r.result, GRCORE_ERR_GUEST) << at;
  EXPECT_EQ(m.ThrownText(r.thrown), "error kind " + std::to_string(static_cast<int>(GLECMA_ERROR_RANGE)) + ": boom") << at;
  EXPECT_TRUE(glecma_value_is_undefined(r.value)) << at;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Handle thrown = GLECMA_NO_HANDLE;
  uint32_t record = 0, offset = 0;
  EXPECT_TRUE(glecma_run_uncaught_site(m.w.agent, &record, &offset)) << at;
  ASSERT_EQ(glecma_run_uncaught(m.w.agent, &thrown, &failure), GLECMA_OK) << at;
  EXPECT_EQ(failure.location.line, 3u) << at;
  EXPECT_TRUE(glecma_value_is_undefined(glecma_agent_root(m.w.agent, GLECMA_ROOT_SCRIPT_EXCEPTION))) << at;
  EXPECT_TRUE(glecma_job_queue_empty(m.w.agent)) << at;
  ASSERT_EQ(glecma_run_clear_uncaught(m.w.agent), GLECMA_OK) << at;
  (void)m.Run("E;");
  EXPECT_EQ(glecma_agent_root(m.w.agent, GLECMA_ROOT_RUN_RESULT), get(m.w.agent, thrown)) << at << ": another object";
  EXPECT_EQ(Eval(m, "E.stack;"), stack) << at;
}

// A run that was ended for good is followed by others, the first of which drains what it left. `LOG` before and after
// that drain: the ended run began no job after its end, none ran twice, and none is lost but the one it was in and what
// that one would have added.
void leaves_its_jobs(Machine & m, const std::string & at) {
  EXPECT_TRUE(glecma_value_is_undefined(glecma_agent_root(m.w.agent, GLECMA_ROOT_PENDING_EXCEPTION))) << at;
  EXPECT_TRUE(glecma_value_is_undefined(glecma_agent_root(m.w.agent, GLECMA_ROOT_SCRIPT_EXCEPTION))) << at;
  if (Eval(m, "typeof job === 'undefined' || !Array.isArray(LOG) ? 'early' : E === undefined ? 'script' + LOG.length : 'drain';") != "drain") {
    return; // ended before the script threw, so before any job
  }
  EXPECT_TRUE(glecma_job_queue_empty(m.w.agent)) << at;
  const std::string log = Eval(m, "LOG.join('');"), all = "abtcde";
  std::string missing;
  size_t from = 0;
  for (char c : all) {
    if (from < log.size() && log[from] == c) {
      from++;
    } else {
      missing += c;
    }
  }
  EXPECT_EQ(from, log.size()) << at << ": out of order, or twice: " << log;
  const std::vector<std::string> one_job = {"", "ade", "de", "bt", "t", "c", "e"};
  EXPECT_NE(std::find(one_job.begin(), one_job.end(), missing), one_job.end()) << at << ": lost " << missing;
}

std::string stack_with_no_job() {
  Machine m;
  (void)m.Run("var E;" + throwing_lines);
  return Eval(m, "E.stack;");
}

}  // namespace

TEST(PromiseJobs, AScriptThatThrowsRunsItsJobsAndThenEndsWithItsException) {
  const std::string stack = stack_with_no_job();
  ASSERT_NE(stack.find("fail"), std::string::npos) << stack;
  for (bool general : {false, true}) {
    Machine m;
    Scope scope(m.w.agent);
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    m.keep_pending = true;
    ends_with_the_exception(m, m.Run(jobs_line + throwing_lines), stack, "no pause");
    EXPECT_EQ(Eval(m, "LOG.join('');"), "abtcde");
    // A value that is no object, and one that no job may take for "no exception".
    Ran r = m.Run("LOG = []; Promise.resolve().then(() => { job('x'); }); throw 'text';");
    EXPECT_EQ(r.result, GRCORE_ERR_GUEST);
    EXPECT_EQ(Machine::Describe(r.thrown), "text");
    ASSERT_EQ(glecma_run_clear_uncaught(m.w.agent), GLECMA_OK);
    r = m.Run("Promise.resolve().then(() => { job('y'); }); throw undefined;");
    EXPECT_EQ(r.result, GRCORE_ERR_GUEST);
    EXPECT_EQ(Eval(m, "LOG.join('');"), "xy");
  }
}

// A pause at every poll from the first on, resumed each time.
TEST(PromiseJobs, AScriptThatThrowsKeepsItsExceptionAcrossEveryPauseOfTheDrain) {
  const std::string stack = stack_with_no_job();
  Machine m;
  Scope scope(m.w.agent);
  m.keep_pending = true;
  AtPoll p;
  install(m, p);
  Ran r = m.Run(jobs_line + throwing_lines);
  EXPECT_GT(m.pauses, 20u);
  p.at = UINT64_MAX;
  ends_with_the_exception(m, r, stack, "a pause at every poll");
  EXPECT_EQ(Eval(m, "LOG.join('');"), "abtcde");
}

// ClearKeptObjects runs when the script has ended, before the first job, and with no job to run as well.
TEST(PromiseJobs, AScriptThatThrowsKeepsNoObjectAlive) {
  Host h;
  GLECMA_Agent * a = h.m.w.agent;
  for (const char * source : {"Promise.resolve().then(() => {}); throw 1;", "throw 1;"}) {
    h.kept_at_enter.clear();
    ASSERT_EQ(glecma_agent_set_root(a, GLECMA_ROOT_KEPT_ALIVE, get(a, h.m.realm)), GLECMA_OK);
    EXPECT_EQ(h.m.Run(source).result, GRCORE_ERR_GUEST) << source;
    for (bool kept : h.kept_at_enter) {
      EXPECT_FALSE(kept) << source;
    }
    EXPECT_TRUE(glecma_value_is_undefined(glecma_agent_root(a, GLECMA_ROOT_KEPT_ALIVE))) << source;
  }
}

// A termination at each poll of the run, in the script and in the drain: the run ends with the limit, not with the
// exception, and starts no job; the jobs that had not begun stay for the agent's next run.
TEST(PromiseJobs, ATerminationStartsNoJobAndLosesNone) {
  uint64_t polls = 0;
  {
    Machine m;
    AtPoll p;
    p.terminate = true;
    p.at = UINT64_MAX;
    install(m, p);
    EXPECT_EQ(m.Run(jobs_line + throwing_lines).result, GRCORE_ERR_GUEST);
    polls = p.seen;
  }
  ASSERT_GT(polls, 20u);
  const uint64_t step = tortured() ? polls / 4 : 1;
  // The last poll is the one the exception ends the run with: a termination asked for there comes too late.
  Copies<Machine> machines = machine_copies();
  for (uint64_t at = 1; at < polls && !HasFailure(); at += step) {
    machines.step([&](Machine & m, StepResult &) {
      Scope scope(m.w.agent);
      m.keep_pending = true;
      AtPoll p;
      p.terminate = true;
      p.at = at;
      install(m, p);
      const Ran r = m.Run(jobs_line + throwing_lines);
      EXPECT_EQ(r.result, GRCORE_ERR_LIMIT) << at;
      EXPECT_LE(p.seen, at + 2u) << at << ": the drain went on";
      leaves_its_jobs(m, "terminated at poll " + std::to_string(at));
    });
  }
}

// The same for memory that is refused for good at each allocation of the run.
TEST(PromiseJobs, OutOfMemoryStartsNoJobAndLosesNone) {
  size_t limited = 0;
  Copies<Machine> machines = machine_copies();
  for (uint64_t at = 1, step = tortured() ? 60 : 1; !HasFailure(); at += step) {
    const StepResult out = machines.step([&](Machine & m, StepResult & result) {
      Scope scope(m.w.agent);
      m.keep_pending = true;
      const Ran r = m.Run(jobs_line + throwing_lines, false, GLECMA_FAULT_OOM, at);
      if (r.result != GRCORE_ERR_LIMIT) {
        ASSERT_EQ(r.result, GRCORE_ERR_GUEST) << at;
        return;
      }
      result.n[0] = 1;
      leaves_its_jobs(m, "allocation " + std::to_string(at));
    });
    if (out.n[0] == 0) {
      break; // past the run's last allocation
    }
    limited++;
  }
  EXPECT_GT(limited, tortured() ? 1u : 40u);
}

// A run that memory ends inside an await can leave the job that would resume the computation, whose frame was not saved.
// That job does nothing: the next run of the agent drains it and answers.
TEST(PromiseJobs, OutOfMemoryInsideAnAwaitLeavesAnAgentThatRuns) {
  const char * const programs[] = {
      "(async function () { await 1; await Promise.reject(2).catch(() => 3); try { await Promise.reject(4); } catch (e) {} })();",
      "(async function () { for await (const x of (async function* () { yield await 1; yield 2; })()) await x; })();",
  };
  size_t limited = 0;
  Copies<Machine> machines = machine_copies();
  for (const char * program : programs) {
    for (uint64_t at = 1, step = tortured() ? 60 : 1; !HasFailure(); at += step) {
      const StepResult out = machines.step([&](Machine & m, StepResult & result) {
        Scope scope(m.w.agent);
        if (m.Run(program, false, GLECMA_FAULT_OOM, at).result == GRCORE_OK) {
          return; // past the run's last allocation
        }
        result.n[0] = 1;
        const Ran again = m.Run("'again';");
        EXPECT_EQ(again.result, GRCORE_OK) << at << ": " << program;
        EXPECT_EQ(again.text, "again") << at << ": " << program;
      });
      if (out.n[0] == 0) {
        break;
      }
      limited++;
    }
  }
  EXPECT_GT(limited, tortured() ? 2u : 100u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
