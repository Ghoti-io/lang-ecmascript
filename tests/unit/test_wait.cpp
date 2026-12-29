/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// Atomics.wait and Atomics.notify (clauses 25.4.14 and 25.4.15): that no wakeup is lost or given twice, whatever pauses, ends or
// refuses the run meanwhile.

#include "../shared_helpers.h"

#include <ghoti.io/runtime-core/b/key.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-core/b/wait.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>

using namespace glecma_test;

namespace {

const char * const kPrelude =
    "var log = ''; function v(name, value) { return {valueOf: function () { log += name + ' '; return value; }}; }"
    " var s = new SharedArrayBuffer(16), a = new Int32Array(s), b = new BigInt64Array(s), o = new Int32Array(4), ob = new BigInt64Array(2);"
    " function outcome(f) { log = ''; var r; try { r = String(f()); } catch (e) { r = e.name; } return log + r; } 0;";

std::string Outcome(Machine & m, const std::string & call) { return Eval(m, "outcome(function () { return " + call + "; });"); }

// A host that asks for a pause with a request kind of its own.
struct Pauser {
  GRCORE_RequestKind kind = 0;
  GRCORE_Port * port = nullptr;
  bool pause = true;       // false: the request only wakes the agent, and its handler clears it
  std::atomic<int> seen{0};
  std::function<void()> then; // run by the handler, on the agent's thread
};

void pauser_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  Pauser * p = static_cast<Pauser *>(value);
  if (grcore_pollcall_pending(call, p->kind)) {
    (void)grcore_context_clear_request(context, p->kind);
    if (p->pause) {
      (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
    }
    p->seen++;
    if (p->then) {
      p->then();
    }
  }
}

const GRCORE_Key pauser_key = GRCORE_KEY_INIT("a test's pauses", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr, pauser_poll, nullptr, nullptr, nullptr, nullptr);

class WaitTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &pauser_key, &pauser.kind), GRCORE_OK);
    ASSERT_EQ(grcore_context_port(m.w.ctx, &pauser.port), GRCORE_OK);
    ASSERT_EQ(grcore_context_register(m.w.ctx, &pauser_key, &pauser), GRCORE_OK);
    Eval(m, kPrelude);
    region = block_named(m, "s")->region;
  }
  void TearDown() override { grcore_port_release(pauser.port); }

  void UntilQueued(size_t n = 1, size_t offset = 0) const {
    const auto start = std::chrono::steady_clock::now();
    while (grcore_region_waiters(region, offset) != n) {
      if (std::chrono::steady_clock::now() - start > std::chrono::seconds(60)) {
        ADD_FAILURE() << "never " << n << " in the queue at " << offset;
        return;
      }
      std::this_thread::yield();
    }
  }

  // Runs the script on this thread; `other` begins on one of its own and is to wait until this agent is queued.
  Ran With(const std::string & source, const std::function<void()> & other) {
    std::thread t(other);
    Ran r = m.Run(source);
    t.join();
    return r;
  }

  Watchdog watchdog;
  Machine m{sharing_config()};
  Pauser pauser;
  GRCORE_Region * region = nullptr;
};

}  // namespace

TEST_F(WaitTest, WhatIsTakenAndInWhatOrder) {
  const struct {
    const char * call;
    const char * value;
  } cases[] = {
      {"Atomics.wait(a, v('index', 0), v('value', 1), v('timeout', 0))", "index value timeout not-equal"}, {"Atomics.wait(a, v('index', 0), v('value', 0), v('timeout', 0))", "index value timeout timed-out"},
      {"Atomics.notify(a, v('index', 0), v('count', 1))", "index count 0"}, {"Atomics.notify(a, 0)", "0"}, {"Atomics.notify(a, 0, -3)", "0"}, {"Atomics.notify(a, 0, NaN)", "0"}, {"Atomics.notify(a, 0, Infinity)", "0"},
      // The type of the array and its buffer come before the index.
      {"Atomics.wait(new Int16Array(s), v('index', 0), 0, 0)", "TypeError"}, {"Atomics.wait(new Uint32Array(s), v('index', 0), 0, 0)", "TypeError"}, {"Atomics.wait(new BigUint64Array(s), v('index', 0), 0n, 0)", "TypeError"},
      {"Atomics.wait(o, v('index', 0), 0, 0)", "TypeError"}, {"Atomics.wait({}, v('index', 0), 0, 0)", "TypeError"}, {"Atomics.wait(new Float64Array(s), v('index', 0), 0, 0)", "TypeError"},
      {"Atomics.notify(new Uint32Array(s), v('index', 0), 0)", "TypeError"}, {"Atomics.notify(new Float32Array(4), v('index', 0), 0)", "TypeError"},
      // Nobody waits on a buffer that is not shared; what is wrong with the call is still said.
      {"Atomics.notify(o, v('index', 3), v('count', 1))", "index count 0"}, {"Atomics.notify(ob, 1, 1)", "0"}, {"Atomics.notify(o, v('index', 4), v('count', 1))", "index RangeError"}, {"Atomics.notify(a, -1)", "RangeError"},
      {"Atomics.wait(a, v('index', 4), v('value', 0), 0)", "index RangeError"}, {"Atomics.wait(b, 0, v('value', 0), v('timeout', 0))", "value TypeError"}, {"Atomics.wait(a, 0, 0n, v('timeout', 0))", "TypeError"},
      {"Atomics.wait(b, 0, 0n, 0)", "timed-out"}, {"Atomics.wait(b, 0, 2n ** 64n, 0)", "timed-out"}, {"Atomics.wait(b, 0, 2n ** 32n, 0)", "not-equal"}, {"Atomics.wait(a, 0, 2 ** 32, 0)", "timed-out"}, {"Atomics.wait(a, 0, 0.9, 0)", "timed-out"},
      {"Atomics.wait(a, 0, 0, -5)", "timed-out"}, {"Atomics.wait(a, 0, 0, -Infinity)", "timed-out"}, {"Atomics.wait(a, 0, 0, '0.5')", "timed-out"}, {"Atomics.wait(a, 0, 0, null)", "timed-out"}, {"Atomics.wait(a, 0, 0, 1n)", "TypeError"}, {"Atomics.wait(a, 0, 1)", "not-equal"},
      {"Atomics.wait(a, 0, 0, Symbol())", "TypeError"},
  };
  for (const auto & c : cases) {
    EXPECT_EQ(Outcome(m, c.call), c.value) << c.call;
  }
}

TEST_F(WaitTest, AnAgentThatMayNotBlock) {
  Machine n(sharing_config(GRCORE_CAPABILITY_SHARED_MEMORY));
  Eval(n, kPrelude);
  // Said last, after every conversion, and even where the wait would have ended at once.
  EXPECT_EQ(Outcome(n, "Atomics.wait(a, v('index', 0), v('value', 1), v('timeout', 0))"), "index value timeout TypeError");
  EXPECT_EQ(Outcome(n, "Atomics.notify(a, 0, 1)"), "0");
}

TEST_F(WaitTest, ATimeoutIsNotCutShort) {
  for (const char * ms : {"20", "0.5", "3.25"}) {
    const int64_t start = glecma_agent_now(m.w.agent);
    EXPECT_EQ(Outcome(m, std::string("Atomics.wait(a, 0, 0, ") + ms + ")"), "timed-out");
    EXPECT_GE(glecma_agent_now(m.w.agent) - start, static_cast<int64_t>(std::stod(ms) * 1e6)) << ms;
  }
  EXPECT_EQ(grcore_region_waiters(region, 0), 0u);
}

// Two agents hand a turn to and fro and wait with no timeout, so a wakeup that is lost is a test that hangs.
TEST_F(WaitTest, NoWakeupIsLost) {
  // Under an emulator or a checker every handover costs milliseconds.
  const std::string rounds = std::to_string(tortured() ? 50 : std::getenv("GLECMA_TEST_SLOW") != nullptr ? 5000 : 100000);
  for (const char * kind : {"Int32Array", "BigInt64Array"}) {
    const std::string big = std::string(kind) == "BigInt64Array" ? "BigInt" : "Number";
    Eval(m, "a.fill(0); 0;");
    together(m, {"s"}, 1, [&](Machine & w, int who) {
      EXPECT_EQ(Eval(w, "var t = new " + std::string(kind) + "(s), me = " + std::to_string(who) + ", other = 1 - me, bad = 0, r, n, seen; for (r = 1; r <= " + rounds + "; r++) { n = " + big + "(r);"
                " if (me === 0) { Atomics.store(t, 0, n); if (Atomics.notify(t, 0) > 1) bad++; }"
                " while ((seen = Atomics.load(t, other)) !== n) if (Atomics.wait(t, other, seen) === 'timed-out') bad++;"
                " if (me === 1) { Atomics.store(t, 1, n); if (Atomics.notify(t, 1) > 1) bad++; } } bad;"), "0") << kind << who;
    });
  }
}

// Three wait at one place and one at another: a notify wakes as many as it says, at its own place alone.
TEST_F(WaitTest, ANotifyWakesAsManyAsItSays) {
  together(m, {"s"}, 4, [&](Machine & w, int who) {
    if (who != 0) {
      EXPECT_EQ(Eval(w, "var t = new Int32Array(s), r = Atomics.wait(t, " + std::to_string(who == 4 ? 1 : 0) + ", 0); Atomics.add(t, 2, 1); r;"), "ok");
      return;
    }
    UntilQueued(3);
    UntilQueued(1, 4);
    EXPECT_EQ(Eval(m, "Atomics.notify(a, 2) + '' + Atomics.notify(a, 0, 0) + Atomics.notify(a, 0, 1);"), "001");
    EXPECT_EQ(Eval(m, "while (Atomics.load(a, 2) < 1); Atomics.load(a, 2);"), "1");
    EXPECT_EQ(grcore_region_waiters(region, 0), 2u);
    EXPECT_EQ(Eval(m, "Atomics.notify(a, 0) + '' + Atomics.notify(a, 0) + Atomics.notify(a, 1, 9);"), "201");
  });
}

// A request ends the sleep and not the wait. While the run is paused the agent is still in the queue.
TEST_F(WaitTest, ANotifyDuringAPauseIsKept) {
  m.resume_pauses = false;
  size_t woken = 9;
  Ran r = With("Atomics.wait(a, 0, 0, 60000);", [&] {
    UntilQueued();
    EXPECT_EQ(grcore_port_post(pauser.port, pauser.kind), GRCORE_OK);
  });
  ASSERT_EQ(r.outcome, GRCORE_OUTCOME_PAUSED);
  EXPECT_EQ(grcore_region_waiters(region, 0), 1u);
  EXPECT_EQ(grcore_region_notify(region, 0, 5, &woken), GRCORE_OK);
  EXPECT_EQ(woken, 1u);
  EXPECT_EQ(grcore_resume(m.w.ctx, &r.outcome), GRCORE_OK);
  EXPECT_EQ(m.Describe(glecma_agent_root(m.w.agent, GLECMA_ROOT_RUN_RESULT)), "ok");
}

TEST_F(WaitTest, WithNoNotifyInThePauseItWaitsOn) {
  for (int again = 0; again < 3; again++) {
    int pauses = 0;
    m.resume_pauses = false;
    Ran r = With("Atomics.wait(a, 0, 0, 1e9);", [&] {
      UntilQueued();
      EXPECT_EQ(grcore_port_post(pauser.port, pauser.kind), GRCORE_OK);
    });
    while (r.outcome == GRCORE_OUTCOME_PAUSED && pauses++ < 5) {
      std::thread other([&, pauses] {
        EXPECT_EQ(grcore_region_waiters(region, 0), 1u);
        if (pauses < 5) {
          EXPECT_EQ(grcore_port_post(pauser.port, pauser.kind), GRCORE_OK);
        } else {
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
          EXPECT_EQ(grcore_region_notify(region, 0, 1, nullptr), GRCORE_OK);
        }
      });
      EXPECT_EQ(grcore_resume(m.w.ctx, &r.outcome), GRCORE_OK);
      other.join();
    }
    EXPECT_EQ(pauses, 5);
    EXPECT_EQ(m.Describe(glecma_agent_root(m.w.agent, GLECMA_ROOT_RUN_RESULT)), "ok");
  }
}

// The time a pause takes is part of the timeout: here a minute less a nanosecond of the agent's clock, or more than a minute.
TEST_F(WaitTest, ThePauseIsPartOfTheTimeout) {
  for (const int64_t passes : {int64_t{60000000000} - 1, int64_t{60000000000}, int64_t{90000000000}}) {
    int64_t now = 5;
    glecma_agent_set_clock(m.w.agent, [](void * user) { return *static_cast<int64_t *>(user); }, &now);
    m.resume_pauses = false;
    Ran r = With("Atomics.wait(a, 0, 0, 60000);", [&] {
      UntilQueued();
      EXPECT_EQ(grcore_port_post(pauser.port, pauser.kind), GRCORE_OK);
    });
    ASSERT_EQ(r.outcome, GRCORE_OUTCOME_PAUSED);
    now += passes;
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(grcore_resume(m.w.ctx, &r.outcome), GRCORE_OK);
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(30));
    EXPECT_EQ(m.Describe(glecma_agent_root(m.w.agent, GLECMA_ROOT_RUN_RESULT)), "timed-out");
    glecma_agent_set_clock(m.w.agent, nullptr, nullptr);
    EXPECT_EQ(grcore_region_waiters(region, 0), 0u);
  }
}

// A request that asks for no pause ends the sleep with nobody notified. The agent sleeps again, each time: it answers nothing, and
// it stays the first in the queue, ahead of one that came after it. (That a sleep the system ends for no reason at all is slept
// on is runtime-core's loop, and its tests force that.)
TEST_F(WaitTest, AnAgentWokenForAnotherReasonSleepsAgainInItsPlace) {
  const int wakes = tortured() ? 10 : 500;
  pauser.pause = false;
  std::atomic<bool> younger_woken{false};
  Token t = token_of(m, "s");
  std::thread younger([&] {
    WorldConfig c = sharing_config();
    c.group = m.w.group;
    Machine w(c);
    receive(w, t, "s");
    UntilQueued(1);
    EXPECT_EQ(Eval(w, "Atomics.wait(new Int32Array(s), 0, 0);"), "ok");
    younger_woken.store(true);
  });
  std::thread host([&] {
    UntilQueued(2);
    for (int i = 1; i <= wakes; i++) {
      EXPECT_EQ(grcore_port_post(pauser.port, pauser.kind), GRCORE_OK);
      while (pauser.seen.load() < i && !HasFailure()) {
        std::this_thread::yield();
      }
      EXPECT_EQ(grcore_region_waiters(region, 0), 2u) << "wake " << i;
    }
    size_t woken = 0;
    EXPECT_EQ(grcore_region_notify(region, 0, 1, &woken), GRCORE_OK);
    EXPECT_EQ(woken, 1u);
  });
  EXPECT_EQ(Eval(m, "Atomics.wait(a, 0, 0, 60000);"), "ok") << "the older is woken first";
  host.join();
  EXPECT_FALSE(younger_woken.load());
  EXPECT_EQ(grcore_region_waiters(region, 0), 1u);
  EXPECT_EQ(Eval(m, "Atomics.notify(a, 0);"), "1");
  younger.join();
  EXPECT_EQ(pauser.seen.load(), wakes);
  grcore_region_release(t.region);
}

// The program is inside one synchronous run all through the wait: what it has looked at stays, what nothing holds goes, and nobody is
// called back before the script is over. The view is held by the wait alone.
TEST_F(WaitTest, ACollectionInTheWait) {
  for (const bool pause : {false, true}) {
    pauser.pause = pause;
    pauser.seen.store(0);
    pauser.then = [&] {
      if (!pause) {
        EXPECT_EQ(grheap_collect(m.w.heap), GRHEAP_OK);
      }
    };
    m.resume_pauses = false;
    Ran r = With("var log = '', reg = new FinalizationRegistry(function (h) { log += 'gone ' + h + ' '; }), ref;"
                 " (function () { var t = {n: 7}; ref = new WeakRef(t); reg.register(t, 'kept'); reg.register({}, 'other'); })();"
                 " var r = Atomics.wait(new Int32Array(s), 0, 0, 60000), t = ref.deref();"
                 " r + ' ' + (t === undefined ? 'dead' : t.n) + ' ' + log;", [&] {
      UntilQueued();
      for (int i = 1; i <= (pause ? 1 : 3); i++) {
        EXPECT_EQ(grcore_port_post(pauser.port, pauser.kind), GRCORE_OK);
        while (pauser.seen.load() < i && !HasFailure()) {
          std::this_thread::yield();
        }
      }
      if (!pause) {
        EXPECT_EQ(grcore_region_waiters(region, 0), 1u);
        EXPECT_EQ(grcore_region_notify(region, 0, 1, nullptr), GRCORE_OK);
      }
    });
    if (pause) {
      ASSERT_EQ(r.outcome, GRCORE_OUTCOME_PAUSED);
      EXPECT_EQ(grheap_collect(m.w.heap), GRHEAP_OK);
      EXPECT_EQ(grcore_region_notify(region, 0, 1, nullptr), GRCORE_OK);
      EXPECT_EQ(grcore_resume(m.w.ctx, &r.outcome), GRCORE_OK);
    }
    EXPECT_EQ(m.Describe(glecma_agent_root(m.w.agent, GLECMA_ROOT_RUN_RESULT)), "ok 7 ") << pause;
    EXPECT_EQ(Eval(m, "t = undefined; log;"), "gone other ") << pause;
    EXPECT_EQ(grheap_collect(m.w.heap), GRHEAP_OK);
    Eval(m, "0;"); // its end looks for what has died
    EXPECT_EQ(Eval(m, "log;"), "gone other gone kept ") << pause;
  }
}

// Each wake takes ten seconds of the agent's clock, so a wait of a minute ends with the sixth: not before, and not a minute after
// the last.
TEST_F(WaitTest, WakesDoNotMoveTheDeadline) {
  int64_t now = 5;
  glecma_agent_set_clock(m.w.agent, [](void * user) { return *static_cast<int64_t *>(user); }, &now);
  pauser.pause = false;
  pauser.then = [&] {
    now += 10000000000;
    if (pauser.seen.load() < 6) {
      EXPECT_EQ(grcore_region_waiters(region, 0), 1u);
      EXPECT_EQ(grcore_port_post(pauser.port, pauser.kind), GRCORE_OK);
    }
  };
  const auto start = std::chrono::steady_clock::now();
  const Ran r = With("Atomics.wait(a, 0, 0, 60000);", [&] {
    UntilQueued();
    EXPECT_EQ(grcore_port_post(pauser.port, pauser.kind), GRCORE_OK);
  });
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(30));
  EXPECT_EQ(r.text, "timed-out");
  EXPECT_EQ(pauser.seen.load(), 6);
  EXPECT_EQ(grcore_region_waiters(region, 0), 0u);
  glecma_agent_set_clock(m.w.agent, nullptr, nullptr);
}

TEST_F(WaitTest, ATerminationTakesTheAgentOutOfTheQueue) {
  for (int i = 0; i < 3; i++) {
    const Ran r = With("Atomics.wait(a, 0, 0);", [&] {
      UntilQueued();
      EXPECT_EQ(grcore_port_post(pauser.port, GRCORE_REQUEST_TERMINATE), GRCORE_OK);
    });
    EXPECT_EQ(r.result, GRCORE_ERR_LIMIT);
    EXPECT_EQ(grcore_region_waiters(region, 0), 0u);
    (void)grcore_context_clear_request(m.w.ctx, GRCORE_REQUEST_TERMINATE);
    ASSERT_EQ(Outcome(m, "Atomics.wait(a, 0, 0, 1)"), "timed-out") << "the agent waits again";
  }
}

// Only code that runs inside a pause of the wait itself could get here.
TEST_F(WaitTest, AWaitInsideAWaitIsRefused) {
  m.w.agent->waiting = true;
  EXPECT_EQ(Outcome(m, "Atomics.wait(a, 0, 0, 0)"), "TypeError");
  m.w.agent->waiting = false;
  EXPECT_EQ(Outcome(m, "Atomics.wait(a, 0, 0, 0)"), "timed-out");
}

// Every allocation and every handle refused in turn. The agent is queued once and leaves the queue; one set of waiters is woken.
TEST_F(WaitTest, ARefusalQueuesAndWakesOnce) {
  std::atomic<bool> stop{false};
  Token t = token_of(m, "s");
  std::thread peer([&] {
    WorldConfig c = sharing_config();
    c.group = m.w.group;
    Machine w(c);
    receive(w, t, "s");
    Eval(w, "var t = new Int32Array(s); 0;");
    while (!stop.load()) {
      EXPECT_EQ(Eval(w, "Atomics.wait(t, 1, 0);"), "ok");
    }
  });
  const struct {
    const char * source;
    const char * value;
  } rows[] = {{"Atomics.wait(a, 0, 0, 0);", "timed-out"}, {"Atomics.wait(b, 1, 5n, 0);", "not-equal"}, {"Atomics.notify(a, 1);", "1"}};
  for (const auto & row : rows) {
    for (const bool handles : {false, true}) {
      for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
        uint64_t n = 1;
        for (; !HasFailure(); n++) {
          UntilQueued(1, 4);
          m.fault_handles = handles;
          const Ran r = m.Run(row.source, false, kind, n);
          m.fault_handles = false;
          EXPECT_EQ(grcore_region_waiters(region, 0), 0u);
          if (r.result == GRCORE_OK) {
            EXPECT_EQ(r.text, row.value) << row.source << " " << n;
          }
          if (m.fault_left != 0) {
            break;
          }
          ASSERT_LT(n, 5000u);
        }
        EXPECT_GT(n, 1u) << row.source << (handles ? " handles" : " allocations");
      }
    }
  }
  UntilQueued(1, 4); // it looks at `stop` only once it has been woken
  stop.store(true);
  EXPECT_EQ(grcore_region_notify(region, 4, 1, nullptr), GRCORE_OK);
  peer.join();
  grcore_region_release(t.region);
}

// An agent that ends while others wait on, and one that ends with a wait interrupted, leave the region sound.
TEST_F(WaitTest, AnAgentThatEndsInAnInterruptedWait) {
  Token t = token_of(m, "s");
  std::thread peer([&] {
    WorldConfig c = sharing_config();
    c.group = m.w.group;
    Machine w(c);
    receive(w, t, "s");
    ASSERT_EQ(glecma_interp_setup(w.w.agent, nullptr), GLECMA_OK);
    Pauser p;
    ASSERT_EQ(grcore_context_request_kind(w.w.ctx, &pauser_key, &p.kind), GRCORE_OK);
    ASSERT_EQ(grcore_context_port(w.w.ctx, &p.port), GRCORE_OK);
    ASSERT_EQ(grcore_context_register(w.w.ctx, &pauser_key, &p), GRCORE_OK);
    std::thread other([&] {
      UntilQueued();
      EXPECT_EQ(grcore_port_post(p.port, p.kind), GRCORE_OK);
    });
    w.resume_pauses = false;
    EXPECT_EQ(w.Run("Atomics.wait(new Int32Array(s), 0, 0);").outcome, GRCORE_OUTCOME_PAUSED);
    other.join();
    EXPECT_EQ(grcore_region_waiters(region, 0), 1u);
    grcore_port_release(p.port);
  });
  peer.join();
  EXPECT_EQ(Outcome(m, "Atomics.notify(a, 0)"), "0");
  grcore_region_release(t.region);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
