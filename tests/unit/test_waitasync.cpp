/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// Atomics.waitAsync (clause 25.4.16), what settles its promise, and what the cluster's memory limit refuses: that no promise is
// left pending or settled twice, whatever is refused or ended meanwhile.

#include "../shared_helpers.h"

#include "interp/async_waits.h"

#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/key.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-core/b/wait.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>
#include <vector>

using namespace glecma_test;

namespace {

constexpr int64_t kSecond = 1000000000;

const char * const kPrelude =
    "var log = ''; function say(name) { return function (how) { log += name + ':' + how + ' '; }; }"
    " var s = new SharedArrayBuffer(16), a = new Int32Array(s), b = new BigInt64Array(s), o = new Int32Array(4);"
    " function wait(name, at, ms) { var r = Atomics.waitAsync(a, at, 0, ms); if (r.async) r.value.then(say(name)); else log += name + '=' + r.value + ' '; }"
    " function outcome(f) { var r; try { r = f(); } catch (e) { return e.name; } return r.async + ' ' + (r.async ? r.value instanceof Promise : r.value); } 0;";

// A clock a test moves, which can do something the moment it is read.
struct Clock {
  int64_t now = 1000;
  std::function<void()> then;
  int skip = 0; // readings that pass before `then`
  static int64_t Read(void * user) {
    Clock * c = static_cast<Clock *>(user);
    if (c->then && c->skip-- <= 0) {
      const std::function<void()> once = std::move(c->then);
      c->then = nullptr;
      once();
    }
    return c->now;
  }
};

// Unwinds the run at the first poll at which `when` holds.
struct Ender {
  GRCORE_RequestKind kind = 0;
  GRCORE_Port * port = nullptr;
  std::function<bool()> when;
  std::function<void()> then; // done at one request
  int ended = 0;
};

void ender_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  Ender * e = static_cast<Ender *>(value);
  if (!grcore_pollcall_pending(call, e->kind)) {
    return;
  }
  (void)grcore_context_clear_request(context, e->kind);
  if (e->then) {
    const std::function<void()> once = std::move(e->then);
    e->then = nullptr;
    once();
  }
  if (e->when && e->when()) {
    e->when = nullptr;
    e->ended++;
    (void)grcore_pollcall_vote(call, GRCORE_VERDICT_UNWIND);
  } else if (e->when) {
    (void)grcore_port_post(e->port, e->kind); // the next poll looks again
  }
}

const GRCORE_Key ender_key = GRCORE_KEY_INIT("a test's end", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr, ender_poll, nullptr, nullptr, nullptr, nullptr);

// `then`, when there is one, is what `clock` does at the first reading the pump makes.
GLECMA_PumpEnd Pump(Machine & m, bool host_waits = false, int64_t for_ns = INT64_MAX, Clock * clock = nullptr,
    const std::function<void()> & then = nullptr) {
  GLECMA_Pump pump{m.w.agent, host_waits, for_ns == INT64_MAX ? INT64_MAX : glecma_agent_now(m.w.agent) + for_ns, GLECMA_PUMP_IDLE};
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  EXPECT_EQ(glecma_pump_prepare(m.w.agent, nullptr), GLECMA_OK);
  if (clock != nullptr) {
    clock->then = then;
  }
  EXPECT_EQ(grcore_run(m.w.ctx, glecma_agent_pump, &pump, &outcome), GRCORE_OK);
  EXPECT_EQ(outcome, GRCORE_OUTCOME_FINISHED);
  return pump.end;
}

std::string Log(Machine & m) { return Eval(m, "var l = log; log = ''; l;"); }

class WaitAsyncTest : public ::testing::Test {
 protected:
  explicit WaitAsyncTest(int seconds = 600) : watchdog(seconds) {}
  void SetUp() override {
    ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &ender_key, &ender.kind), GRCORE_OK);
    ASSERT_EQ(grcore_context_port(m.w.ctx, &ender.port), GRCORE_OK);
    ASSERT_EQ(grcore_context_register(m.w.ctx, &ender_key, &ender), GRCORE_OK);
    Eval(m, kPrelude);
    region = block_named(m, "s")->region;
  }
  void TearDown() override {
    glecma_agent_set_clock(m.w.agent, nullptr, nullptr);
    grcore_port_release(ender.port);
  }
  void OwnClock() { glecma_agent_set_clock(m.w.agent, Clock::Read, &clock); }
  size_t Notify(size_t offset, size_t count) const {
    size_t woken = 0;
    EXPECT_EQ(grcore_region_notify(region, offset, count, &woken), GRCORE_OK);
    return woken;
  }
  size_t Left() const { return glecma_async_waits_count(m.w.agent); }

  Watchdog watchdog;
  Machine m{sharing_config()};
  Clock clock;
  Ender ender;
  GRCORE_Region * region = nullptr;
};

}  // namespace

TEST_F(WaitAsyncTest, WhatItAnswers) {
  EXPECT_EQ(Eval(m, "outcome(() => Atomics.waitAsync(a, 0, 1));"), "false not-equal");
  EXPECT_EQ(Eval(m, "outcome(() => Atomics.waitAsync(a, 0, 1, 0));"), "false not-equal");
  EXPECT_EQ(Eval(m, "outcome(() => Atomics.waitAsync(b, 0, 0n, 0));"), "false timed-out");
  EXPECT_EQ(Eval(m, "outcome(() => Atomics.waitAsync(a, 0, 0, -5));"), "false timed-out");
  EXPECT_EQ(grcore_region_waiters(region, 0), 0u);
  EXPECT_EQ(Eval(m, "outcome(() => Atomics.waitAsync(a, 0, 0, NaN));"), "true true");
  EXPECT_EQ(Eval(m, "outcome(() => Atomics.waitAsync(b, 0, 0n));"), "true true");
  EXPECT_EQ(grcore_region_waiters(region, 0), 2u);
  EXPECT_EQ(Eval(m, "Atomics.notify(a, 0);"), "2");
  EXPECT_EQ(Eval(m, "outcome(() => Atomics.waitAsync(o, 0, 0));"), "TypeError");
  EXPECT_EQ(Eval(m, "outcome(() => Atomics.waitAsync(new Int16Array(s), 0, 0));"), "TypeError");
  EXPECT_EQ(Eval(m, "outcome(() => Atomics.waitAsync(a, 4, 0));"), "RangeError");
  EXPECT_EQ(Eval(m, "outcome(() => Atomics.waitAsync(a, 0, 0, 1n));"), "TypeError");
  EXPECT_EQ(Eval(m, "var r = Atomics.waitAsync(a, 0, 1), d = Object.getOwnPropertyDescriptor(r, 'value');"
                    " Object.keys(r) + (Object.getPrototypeOf(r) === Object.prototype) + d.writable + d.enumerable + d.configurable;"),
      "async,valuetruetruetruetrue");
  EXPECT_EQ(Left(), 0u);
  EXPECT_EQ(Pump(m), GLECMA_PUMP_IDLE);
}

// It needs no right to block.
TEST_F(WaitAsyncTest, AnAgentThatMayNotBlock) {
  Machine page(sharing_config(GRCORE_CAPABILITY_SHARED_MEMORY));
  Eval(page, kPrelude);
  Eval(page, "wait('x', 0); Atomics.notify(a, 0);");
  EXPECT_EQ(Log(page), "x:ok ");
}

TEST_F(WaitAsyncTest, TheClockSettlesIt) {
  OwnClock();
  Eval(m, "wait('late', 0, 3000); wait('soon', 1, 1000); wait('never', 2);");
  EXPECT_EQ(Pump(m, true, 0), GLECMA_PUMP_LIMIT);
  clock.now += kSecond - 1;
  EXPECT_EQ(Pump(m, true, 0), GLECMA_PUMP_LIMIT);
  EXPECT_EQ(Log(m), "");
  clock.now += 1;
  // Nothing wakes the agent and no time is left: its reaction runs, with no wait.
  EXPECT_EQ(Pump(m, true, 0), GLECMA_PUMP_LIMIT);
  EXPECT_EQ(Log(m), "soon:timed-out ");
  clock.now += 2 * kSecond;
  EXPECT_EQ(Eval(m, "0;"), "0");
  EXPECT_EQ(Log(m), "late:timed-out ") << "the jobs of any run settle it";
  EXPECT_EQ(grcore_region_waiters(region, 0) + grcore_region_waiters(region, 4), 0u);
  EXPECT_EQ(Left(), 1u);
}

// With the real clock, and no host to wait for: the pump sleeps for the waits alone, and ends with the last.
TEST_F(WaitAsyncTest, ThePumpWaitsForTheWaits) {
  const int64_t start = glecma_agent_now(m.w.agent);
  // The second is made well before the time of the first is up, however slow the run.
  const bool slow = tortured() || std::getenv("GLECMA_TEST_SLOW") != nullptr;
  Eval(m, std::string("wait('x', 0, ") + (slow ? "20000" : "20") + "); wait('y', 0, 5);");
  EXPECT_EQ(Pump(m), GLECMA_PUMP_IDLE);
  EXPECT_GE(glecma_agent_now(m.w.agent) - start, 20000000);
  EXPECT_EQ(Log(m), "y:timed-out x:timed-out ");
}

// Nothing but this wait is left, and what ends it is the callback of a registry whose target dies while the pump sleeps.
TEST_F(WaitAsyncTest, ThePumpDoesWhatACollectionInItsWaitLeaves) {
  Eval(m, "var reg = new FinalizationRegistry(function (h) { log += 'gone ' + h + ' '; Atomics.notify(a, 0); });"
          " (function () { reg.register({}, 'it'); })(); wait('x', 0, 20000);");
  ender.then = [&] { EXPECT_EQ(grheap_collect(m.w.heap), GRHEAP_OK); };
  std::thread other([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_EQ(grcore_port_post(ender.port, ender.kind), GRCORE_OK);
  });
  EXPECT_EQ(Pump(m), GLECMA_PUMP_IDLE);
  other.join();
  EXPECT_EQ(Log(m), "gone it x:ok ");
}

// NotifyWaiter resolves a waiter of the notifying agent there and then, so its reaction comes before one made later.
TEST_F(WaitAsyncTest, ANotifyOfTheAgentsOwnResolvesInsideTheCall) {
  Eval(m, "wait('one', 0); wait('two', 0); wait('three', 0); var n = Atomics.notify(a, 0, 2); Promise.resolve('').then(say('later')); n;");
  EXPECT_EQ(Log(m), "one:ok two:ok later: ");
  EXPECT_EQ(Left(), 1u);
}

// The queue is mine, the peer's, mine. Another agent wakes the first; then this one wakes the two that are left. The count alone could
// not tell which of this agent's two it was that its own notify ended.
TEST_F(WaitAsyncTest, WhoseNotifyItWas) {
  Token t = token_of(m, "s");
  {
    WorldConfig c = sharing_config();
    c.group = m.w.group;
    Eval(m, "wait('first', 0);");
    Machine peer(c);
    receive(peer, t, "s");
    Eval(peer, "var log = ''; Atomics.waitAsync(new Int32Array(s), 0, 0).value.then(function (how) { log = how; }); 0;");
    Eval(m, "wait('last', 0);");
    EXPECT_EQ(Notify(0, 1), 1u);
    // The first one's token may be taken before the script or inside the notify; the test after this one has the second alone.
    EXPECT_EQ(Eval(m, "var n = Atomics.notify(a, 0); Promise.resolve('').then(say('later')); n;"), "2");
    const std::string order = Log(m);
    EXPECT_TRUE(order == "last:ok later: first:ok " || order == "first:ok last:ok later: ") << order;
    EXPECT_EQ(Pump(peer), GLECMA_PUMP_IDLE);
    EXPECT_EQ(Eval(peer, "log;"), "ok");
  }
  grcore_region_release(t.region);
}

// As above, with the foreign notify inside the run, where no settling can come between the two.
TEST_F(WaitAsyncTest, AForeignNotifyInTheSameScriptIsSettledByAJob) {
  Eval(m, "wait('first', 0); wait('last', 0);");
  std::thread other([&] {
    while (grcore_region_waiters(region, 8) != 1) {
      std::this_thread::yield();
    }
    EXPECT_EQ(Notify(0, 1), 1u);
    EXPECT_EQ(Notify(8, 1), 1u);
  });
  EXPECT_EQ(Eval(m, "Atomics.wait(a, 2, 0); var n = Atomics.notify(a, 0); Promise.resolve('').then(say('later')); n;"), "1");
  other.join();
  EXPECT_EQ(Log(m), "last:ok later: first:ok ");
}

// A waiter of another realm of the agent is this agent's too, and its promise is of its own realm.
TEST_F(WaitAsyncTest, AWaiterOfAnotherRealm) {
  GLECMA_Handle second = GLECMA_NO_HANDLE, first = m.realm;
  Token t = token_of(m, "s");
  ASSERT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_set_current(m.w.agent, second, nullptr), GLECMA_OK);
  m.realm = second;
  receive(m, t, "s");
  Eval(m, "var how = 'none', p = Atomics.waitAsync(new Int32Array(s), 0, 0).value; p.then(function (x) { how = x; }); 0;");
  EXPECT_EQ(Eval(m, "p instanceof Promise;"), "true");
  m.realm = first;
  ASSERT_EQ(glecma_realm_set_current(m.w.agent, first, nullptr), GLECMA_OK);
  EXPECT_EQ(Eval(m, "Atomics.notify(a, 0);"), "1");
  m.realm = second;
  ASSERT_EQ(glecma_realm_set_current(m.w.agent, second, nullptr), GLECMA_OK);
  EXPECT_EQ(Eval(m, "how;"), "ok");
  m.realm = first;
  ASSERT_EQ(glecma_realm_set_current(m.w.agent, first, nullptr), GLECMA_OK);
  grcore_region_release(t.region);
}

// A notify that comes after the tokens have been taken and before the settling is over posts a request that nothing may spend unseen.
// The settling reads the clock just there; that a settling is due is set by hand, as the request's handler leaves it, so that this is
// the pump's first reading.
TEST_F(WaitAsyncTest, ANotifyWhileTheAgentSettlesIsNotLost) {
  OwnClock();
  Eval(m, "wait('x', 0); wait('y', 1); wait('z', 2, 60000);");
  EXPECT_EQ(Notify(4, 1), 1u);
  m.w.agent->async.due = true;
  EXPECT_EQ(Pump(m, true, 0, &clock, [&] { EXPECT_EQ(Notify(0, 1), 1u); }), GLECMA_PUMP_WOKEN);
  EXPECT_EQ(Pump(m, true, 0), GLECMA_PUMP_LIMIT);
  EXPECT_EQ(Log(m), "y:ok x:ok ");
}

// The time is up and a notify was first: the wait was woken.
TEST_F(WaitAsyncTest, ATimeoutThatLosesToANotify) {
  OwnClock();
  Eval(m, "wait('x', 0, 1000); wait('y', 0, 1000);");
  clock.now += kSecond;
  int reads = 0;
  // The first reading finds that the settling is due, and the second comes when the tokens have been taken.
  clock.skip = 1;
  EXPECT_EQ(Pump(m, true, 0, &clock, [&] { reads++; EXPECT_EQ(Notify(0, 1), 1u); }), GLECMA_PUMP_WOKEN) << "the notify's request";
  EXPECT_EQ(reads, 1);
  const std::string log = Log(m);
  EXPECT_TRUE(log == "x:ok y:timed-out " || log == "y:timed-out x:ok ") << log;
  EXPECT_EQ(Left(), 0u);
}

// Two agents hand a turn to and fro with no timeout, so a wakeup that is lost is a test that hangs.
TEST_F(WaitAsyncTest, NoWakeupIsLost) {
  const std::string rounds = std::to_string(tortured() ? 30 : 20000);
  together(m, {"s"}, 1, [&](Machine & w, int who) {
    Eval(w, "var t = new Int32Array(s), me = " + std::to_string(who) + ", other = 1 - me, bad = 0, over = false; (async function () { var r, seen, w;"
            " for (r = 1; r <= " + rounds + "; r++) {"
            " if (me === 0) { Atomics.store(t, 0, r); if (Atomics.notify(t, 0) > 1) bad++; }"
            " while ((seen = Atomics.load(t, other)) !== r) { w = Atomics.waitAsync(t, other, seen); if (w.async && await w.value !== 'ok') bad++; }"
            " if (me === 1) { Atomics.store(t, 1, r); if (Atomics.notify(t, 1) > 1) bad++; } } over = true; })(); 0;");
    EXPECT_EQ(Pump(w), GLECMA_PUMP_IDLE);
    EXPECT_EQ(Eval(w, "over + ' ' + bad;"), "true 0") << who;
    EXPECT_EQ(glecma_async_waits_count(w.w.agent), 0u);
  });
}

// Tests that are long under a collector torture. The guard against a hang still ends before an arm's own limit, and so names the test.
class WaitAsyncLong : public WaitAsyncTest {
 protected:
  WaitAsyncLong() : WaitAsyncTest(tortured() ? 1500 : 600) {}
};

// Many at once, settled in parts and out of order, with more made in between. In two halves: the second begins with the waits that the
// first leaves.
class WaitAsyncMany : public WaitAsyncLong, public ::testing::WithParamInterface<unsigned> {};
INSTANTIATE_TEST_SUITE_P(Half, WaitAsyncMany, ::testing::Values(0u, 2u));

TEST_P(WaitAsyncMany, AreSettledInParts) {
  const unsigned first = GetParam();
  Eval(m, "var done = 0; function many(n, at) { for (var i = 0; i < n; i++) Atomics.waitAsync(a, at, 0).value.then(function () { done++; }); } many(" +
              std::to_string(30 * first) + ", 2);");
  for (unsigned round = 0; round < 2; round++) {
    Eval(m, "many(100, 0); many(100, 1); many(30, 2);");
    EXPECT_EQ(Notify(4, 60), 60u);
    EXPECT_EQ(Eval(m, "Atomics.notify(a, 0);"), "100");
    EXPECT_EQ(Notify(4, 100), 40u);
    Eval(m, "0;");
    EXPECT_EQ(Eval(m, "done;"), std::to_string(200 * (round + 1)));
    EXPECT_EQ(Left(), 30u * (first + round + 1));
  }
  EXPECT_EQ(Eval(m, "Atomics.notify(a, 2);"), std::to_string(30 * (first + 2)));
  EXPECT_EQ(Eval(m, "done;"), std::to_string(400 + 30 * (first + 2)));
  EXPECT_EQ(Left(), 0u);
}

// Every allocation and every handle refused in turn. A wait is queued once and has its promise, or is not queued; a notify that
// wakes is followed by its promise, in the same run or the next.
// A script opens hundreds of handles, so four cases share them, each taking every fourth.
struct RefusedCase {
  bool foreign, handles;
  GLECMA_FaultKind kind;
  uint64_t first, step;
};

std::vector<RefusedCase> refused_cases() {
  std::vector<RefusedCase> all;
  for (const bool foreign : {false, true}) {
    for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
      all.push_back({foreign, false, kind, 1, 1});
      for (uint64_t first = 1; first <= 4; first++) {
        all.push_back({foreign, true, kind, first, 4});
      }
    }
  }
  return all;
}

class WaitAsyncRefused : public WaitAsyncLong, public ::testing::WithParamInterface<size_t> {};
INSTANTIATE_TEST_SUITE_P(Each, WaitAsyncRefused, ::testing::Range(size_t{0}, refused_cases().size()));

TEST_P(WaitAsyncRefused, LosesNoPromise) {
  const auto [foreign, handles, kind, first, step] = refused_cases()[GetParam()];
  uint64_t n = first;
  for (; !HasFailure(); n += step) {
    Scope inner(m.w.agent); // each script leaves handles
    Eval(m, "log = ''; 0;");
    // The table is made anew, or only the first round would ever refuse it.
    ASSERT_EQ(m.w.agent->async.count, 0u);
    glecma_async_waits_release(m.w.agent);
    m.w.agent->async.capacity = 0;
    m.fault_handles = handles;
    const Ran r = m.Run(foreign ? "wait('x', 0);" : "wait('x', 0); Atomics.notify(a, 0);", false, kind, n);
    m.fault_handles = false;
    const bool fired = m.fault_left == 0;
    if (foreign) {
      EXPECT_EQ(grcore_region_waiters(region, 0), Left()) << n;
      EXPECT_LE(Left(), 1u) << n;
      Notify(0, 9);
    } else {
      // What an ended run had queued and not notified is still queued, once.
      EXPECT_LE(grcore_region_waiters(region, 0), 1u) << n;
      Notify(0, 9);
    }
    EXPECT_EQ(Pump(m), GLECMA_PUMP_IDLE);
    EXPECT_EQ(Left(), 0u) << n;
    const std::string log = Log(m);
    if (r.result == GRCORE_OK) {
      EXPECT_EQ(log, "x:ok ") << n;
    } else {
      EXPECT_TRUE(log.empty() || log == "x:ok ") << n << " " << log;
    }
    if (!fired) {
      break;
    }
    ASSERT_LT(n, 5000u);
  }
  EXPECT_GT(n, first);
}

// A run ended while a notify resolves the promises of its own agent, at every poll there is: the agent's next run settles the rest.
TEST_F(WaitAsyncTest, ANotifyCutShortSettlesTheRestLater) {
  int cut = 0;
  for (size_t left : {3u, 2u, 1u}) {
    Eval(m, "log = ''; wait('x', 0); wait('y', 0); wait('z', 0);");
    ender.when = [&] { return m.w.agent->async.own == left; };
    const int before = ender.ended;
    ASSERT_EQ(grcore_port_post(ender.port, ender.kind), GRCORE_OK);
    const Ran r = m.Run("Atomics.notify(a, 0);");
    cut += ender.ended - before;
    EXPECT_EQ(r.result != GRCORE_OK, ender.ended != before);
    ender.when = nullptr;
    EXPECT_EQ(Pump(m), GLECMA_PUMP_IDLE);
    EXPECT_EQ(Log(m), "x:ok y:ok z:ok ") << left;
    EXPECT_EQ(Left(), 0u);
  }
  EXPECT_GT(cut, 0) << "no poll came while waits were set aside";
}

// An agent that ends with waits of every sort: one queued, one notified, one timed out.
TEST_F(WaitAsyncTest, AnAgentThatEnds) {
  Token t = token_of(m, "s");
  {
    WorldConfig c = sharing_config();
    c.group = m.w.group;
    Machine peer(c);
    receive(peer, t, "s");
    Eval(peer, "var t = new Int32Array(s); Atomics.waitAsync(t, 0, 0); Atomics.waitAsync(t, 0, 0); Atomics.waitAsync(t, 1, 0, 1); 0;");
    EXPECT_EQ(Notify(0, 1), 1u);
  }
  EXPECT_EQ(Notify(0, 9) + Notify(4, 9), 0u);
  grcore_region_release(t.region);
}

// The cluster's limit refuses the place in the queue. The host is asked, as it is when the agent's own budget refuses.
TEST_F(WaitAsyncTest, TheClustersLimitAsksTheHost) {
  m.resume_pauses = false;
  Eval(m, "0;");
  ASSERT_EQ(grcore_context_set_memory_bytes(m.w.ctx, uint64_t{1} << 40), GRCORE_OK);
  int refused = 0;
  for (uint64_t room = 0; room < 65536; room += 256) {
    Scope inner(m.w.agent);
    ender.when = nullptr;
    Eval(m, "log = ''; 0;");
    const uint64_t before = grcore_group_memory_refusals(m.w.group);
    // The limit falls once the script is compiled: at the kernel's own clock reading, just before it asks for the place.
    OwnClock();
    clock.then = [&] { EXPECT_EQ(grcore_group_set_memory_limit(m.w.group, grcore_group_memory_in_use(m.w.group) + room), GRCORE_OK); };
    Ran r = m.Run("wait('x', 0, 60000);");
    EXPECT_EQ(grcore_group_set_memory_limit(m.w.group, GRCORE_UNLIMITED), GRCORE_OK);
    const bool was_refused = grcore_group_memory_refusals(m.w.group) != before;
    if (was_refused) {
      refused++;
      ASSERT_EQ(r.result, GRCORE_OK) << room << " reason " << static_cast<int>(r.reason);
      ASSERT_EQ(r.outcome, GRCORE_OUTCOME_PAUSED);
      EXPECT_EQ(grcore_resume(m.w.ctx, &r.outcome), GRCORE_OK);
    }
    EXPECT_EQ(r.outcome, GRCORE_OUTCOME_FINISHED);
    EXPECT_EQ(Notify(0, 9), 1u) << room;
    EXPECT_EQ(Pump(m), GLECMA_PUMP_IDLE);
    EXPECT_EQ(Log(m), "x:ok ");
    if (!was_refused) {
      break;
    }
  }
  EXPECT_GT(refused, 0);
}

// The same, while the agent holds a buffer that nothing refers to: collecting it makes the room, and nobody is asked.
TEST_F(WaitAsyncTest, TheClustersLimitIsMetByCollecting) {
  m.resume_pauses = false;
  OwnClock();
  Eval(m, "var g = new SharedArrayBuffer(1 << 20); 0;");
  Eval(m, "g = null; 0;");
  const uint64_t before = grcore_group_memory_refusals(m.w.group);
  clock.then = [&] { EXPECT_EQ(grcore_group_set_memory_limit(m.w.group, grcore_group_memory_in_use(m.w.group)), GRCORE_OK); };
  Ran r = m.Run("wait('x', 0, 60000);");
  EXPECT_EQ(grcore_group_set_memory_limit(m.w.group, GRCORE_UNLIMITED), GRCORE_OK);
  EXPECT_EQ(r.result, GRCORE_OK);
  EXPECT_EQ(r.outcome, GRCORE_OUTCOME_FINISHED);
  EXPECT_NE(grcore_group_memory_refusals(m.w.group), before) << "the limit refused nothing";
  EXPECT_EQ(Notify(0, 9), 1u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
