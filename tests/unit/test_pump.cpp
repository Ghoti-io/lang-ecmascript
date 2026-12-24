/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// The pump (interp/interp.h): an agent with no script to run drains its jobs, waits for its host, and comes back to it.

#include "../shared_helpers.h"

#include "interp/jobs.h"

#include <ghoti.io/runtime-core/b/key.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <thread>

using namespace glecma_test;

namespace {

constexpr int64_t kMillisecond = 1000000;

// What a host has: a request kind of its own, whose handler clears it and may ask for a pause.
struct Host {
  GRCORE_RequestKind kind = 0;
  GRCORE_Port * port = nullptr;
  int seen = 0;
  bool pause = false;
  std::function<void()> then; // run by the handler, on the agent's thread
};

void host_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  Host * h = static_cast<Host *>(value);
  if (grcore_pollcall_pending(call, h->kind)) {
    (void)grcore_context_clear_request(context, h->kind);
    h->seen++;
    if (h->then) {
      h->then();
    }
    if (h->pause) {
      h->pause = false;
      (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
    }
  }
}

const GRCORE_Key host_key = GRCORE_KEY_INIT("a test's host", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr, host_poll, nullptr, nullptr, nullptr, nullptr);

class PumpTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &host_key, &host.kind), GRCORE_OK);
    ASSERT_EQ(grcore_context_port(m.w.ctx, &host.port), GRCORE_OK);
    ASSERT_EQ(grcore_context_register(m.w.ctx, &host_key, &host), GRCORE_OK);
    Eval(m, "var log = ''; function job(x) { log += x; } function chain(x) { log += x; if (x < 5) Promise.resolve(x + 1).then(chain); } 0;");
  }
  void TearDown() override { grcore_port_release(host.port); }

  // A job of the global function `name` with one number, as a run that was ended for good leaves it.
  void Queue(const std::string & name, int argument) {
    Scope inner(m.w.agent);
    GLECMA_Handle args = GLECMA_NO_HANDLE, none = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_slots_new(m.w.agent, 1, &args, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_slots_set(m.w.agent, args, 0, glecma_number_from_int32(argument)), GLECMA_OK);
    ASSERT_EQ(glecma_handle_new(m.w.agent, GLECMA_UNDEFINED, &none, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_job_enqueue(m.w.agent, hold(m.w.agent, global_value(m, name)), args, none), GLECMA_OK);
  }

  GRCORE_Result Pump(bool waits, int64_t for_ns) {
    pump = GLECMA_Pump{m.w.agent, waits, for_ns < 0 ? INT64_MAX : glecma_agent_now(m.w.agent) + for_ns, GLECMA_PUMP_IDLE};
    EXPECT_EQ(glecma_pump_prepare(m.w.agent, nullptr), GLECMA_OK);
    return grcore_run(m.w.ctx, glecma_agent_pump, &pump, &outcome);
  }

  Machine m{sharing_config()};
  int64_t now = 1000;
  Host host;
  GLECMA_Pump pump{};
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
};

}  // namespace

TEST_F(PumpTest, WithNothingToDoItIsOver) {
  EXPECT_EQ(Pump(false, -1), GRCORE_OK);
  EXPECT_EQ(outcome, GRCORE_OUTCOME_FINISHED);
  EXPECT_EQ(pump.end, GLECMA_PUMP_IDLE);
}

// A queued job posts no request, so a pump that waited first would sleep on it.
TEST_F(PumpTest, TheJobsRunBeforeTheWait) {
  glecma_agent_set_clock(m.w.agent, [](void * user) { return *static_cast<int64_t *>(user); }, &now);
  Queue("chain", 1);
  // The clock says that no time is left, and the jobs, and those they queue, have still run.
  EXPECT_EQ(Pump(true, 0), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_LIMIT);
  glecma_agent_set_clock(m.w.agent, nullptr, nullptr);
  EXPECT_EQ(Eval(m, "log;"), "12345");
}

TEST_F(PumpTest, TheTimeIsNotCutShort) {
  const int64_t start = glecma_agent_now(m.w.agent);
  EXPECT_EQ(Pump(true, 20 * kMillisecond), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_LIMIT);
  EXPECT_GE(glecma_agent_now(m.w.agent) - start, 20 * kMillisecond);
}

// Posted before the wait or during it, once or often: no wake is lost, with no time limit to save the test.
TEST_F(PumpTest, ARequestOfTheHostEndsTheWait) {
  ASSERT_EQ(grcore_port_post(host.port, host.kind), GRCORE_OK);
  EXPECT_EQ(Pump(true, -1), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_WOKEN);
  EXPECT_EQ(host.seen, 1);
  const int rounds = tortured() ? 20 : 2000;
  std::atomic<int> sent{0}, received{0};
  std::thread sender([&] {
    for (int i = 1; i <= rounds; i++) {
      sent.store(i);
      EXPECT_EQ(grcore_port_post(host.port, host.kind), GRCORE_OK);
      while (received.load() < i) {
        std::this_thread::yield();
      }
    }
  });
  for (int i = 1; i <= rounds; i++) {
    while (sent.load() < i) {
      ASSERT_EQ(Pump(true, -1), GRCORE_OK);
      ASSERT_EQ(pump.end, GLECMA_PUMP_WOKEN);
    }
    received.store(i);
  }
  sender.join();
}

// A host with a loop of its own pumps with no time at all, and is still told.
TEST_F(PumpTest, ARequestIsSeenWithNoTimeLeft) {
  EXPECT_EQ(Pump(true, 0), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_LIMIT);
  ASSERT_EQ(grcore_port_post(host.port, host.kind), GRCORE_OK);
  EXPECT_EQ(Pump(true, 0), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_WOKEN);
  EXPECT_EQ(host.seen, 1);
  EXPECT_EQ(Pump(true, 0), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_LIMIT);
}

// A request that comes while jobs are queued ends the pump too: the host has mail, and is told.
TEST_F(PumpTest, AWakeIsToldEvenWhenJobsAreQueued) {
  Queue("job", 7);
  ASSERT_EQ(grcore_port_post(host.port, host.kind), GRCORE_OK);
  EXPECT_EQ(Pump(true, 10 * kMillisecond), GRCORE_OK);
  EXPECT_EQ(Eval(m, "log;"), "7");
  EXPECT_EQ(host.seen, 1);
}

// The poll inside the job meets the request and its handler spends it. The wait would then sleep with the host's mail lying there.
TEST_F(PumpTest, ARequestMetInsideAJobIsTold) {
  Queue("chain", 1);
  ASSERT_EQ(grcore_port_post(host.port, host.kind), GRCORE_OK);
  EXPECT_EQ(Pump(true, 5000 * kMillisecond), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_WOKEN);
  EXPECT_EQ(host.seen, 1);
  EXPECT_EQ(Eval(m, "log;"), "12345");
  EXPECT_EQ(Pump(true, 0), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_LIMIT) << "it is told once";
}

TEST_F(PumpTest, APauseWithAnEmptyStackIsResumed) {
  host.pause = true;
  ASSERT_EQ(grcore_port_post(host.port, host.kind), GRCORE_OK);
  EXPECT_EQ(Pump(true, -1), GRCORE_OK);
  ASSERT_EQ(outcome, GRCORE_OUTCOME_PAUSED);
  ASSERT_EQ(grcore_port_post(host.port, host.kind), GRCORE_OK);
  EXPECT_EQ(grcore_resume(m.w.ctx, &outcome), GRCORE_OK);
  EXPECT_EQ(outcome, GRCORE_OUTCOME_FINISHED);
  EXPECT_EQ(pump.end, GLECMA_PUMP_WOKEN);
}

TEST_F(PumpTest, APauseInsideAJobIsResumed) {
  host.pause = true;
  Queue("chain", 1);
  ASSERT_EQ(grcore_port_post(host.port, host.kind), GRCORE_OK);
  EXPECT_EQ(Pump(false, -1), GRCORE_OK);
  ASSERT_EQ(outcome, GRCORE_OUTCOME_PAUSED);
  EXPECT_EQ(grcore_resume(m.w.ctx, &outcome), GRCORE_OK);
  EXPECT_EQ(outcome, GRCORE_OUTCOME_FINISHED);
  EXPECT_EQ(pump.end, GLECMA_PUMP_IDLE);
  EXPECT_EQ(Eval(m, "log;"), "12345");
}

TEST_F(PumpTest, ATerminationEndsAWaitWithNoLimit) {
  std::thread other([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    EXPECT_EQ(grcore_port_post(host.port, GRCORE_REQUEST_TERMINATE), GRCORE_OK);
  });
  EXPECT_EQ(Pump(true, -1), GRCORE_ERR_LIMIT);
  other.join();
  // The agent goes on: another pump, and a script.
  (void)grcore_context_clear_request(m.w.ctx, GRCORE_REQUEST_TERMINATE);
  Queue("job", 3);
  EXPECT_EQ(Pump(false, -1), GRCORE_OK);
  EXPECT_EQ(Eval(m, "log;"), "3");
}

TEST_F(PumpTest, AJobThatThrowsEndsAlone) {
  Eval(m, "function bad() { throw new Error('nobody hears'); } 0;");
  Queue("bad", 0);
  Queue("job", 4);
  EXPECT_EQ(Pump(false, -1), GRCORE_OK);
  EXPECT_EQ(Eval(m, "log;"), "4");
}

// Any handle of the pump refused: the run ends as out of memory, and a job that had not begun runs in the next. One that had is
// over, and is not run again.
TEST_F(PumpTest, ARefusalLosesNoJob) {
  int waited = 0, ended = 0;
  for (uint64_t n = 1; n < 200; n++) {
    Eval(m, "log = ''; 0;");
    Queue("job", 1);
    const uint64_t before = glecma_interp_stats(m.w.agent).instructions;
    glecma_agent_set_handle_fault(m.w.agent, GLECMA_FAULT_OOM, n);
    const GRCORE_Result r = Pump(false, -1);
    const bool fired = m.w.agent->fault.handles == 0;
    glecma_agent_set_handle_fault(m.w.agent, GLECMA_FAULT_NONE, 0);
    const bool begun = glecma_interp_stats(m.w.agent).instructions != before;
    EXPECT_EQ(glecma_job_queue_empty(m.w.agent), begun) << n;
    if (r != GRCORE_OK) {
      EXPECT_EQ(r, GRCORE_ERR_LIMIT);
      EXPECT_EQ(Pump(false, -1), GRCORE_OK);
      (begun ? ended : waited)++;
    }
    EXPECT_EQ(Eval(m, "log;"), r == GRCORE_OK || !begun ? "1" : "") << n;
    if (!fired) {
      EXPECT_GT(waited, 0) << "no handle of the drain itself was refused";
      EXPECT_GT(ended, 0);
      return;
    }
  }
  FAIL() << "the sweep did not end";
}

// A FinalizationRegistry's job is in no queue until the drain has looked for it, so a pump that looked at the queue alone would leave it.
TEST_F(PumpTest, WhatACollectionLeavesToDoIsDone) {
  Eval(m, "var ref, reg = new FinalizationRegistry(function (h) { log += 'gone ' + h + ' '; });"
          " function make(h) { var t = {}; ref = new WeakRef(t); reg.register(t, h); }"
          " function look() { log += ref.deref() === undefined ? 'dead ' : 'here '; } function two() { make('two'); look(); } make('one'); 0;");
  EXPECT_EQ(grheap_collect(m.w.heap), GRHEAP_OK);
  EXPECT_EQ(Pump(false, -1), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_IDLE);
  EXPECT_EQ(Eval(m, "var l = log; log = ''; l;"), "gone one ");

  // A job of the pump makes a target and looks at it, which keeps it until that job has ended and no longer: a collection in the wait after it
  // takes the target. The clock is first read when the jobs are done, and posts the request whose handler collects.
  Queue("two", 0);
  struct Clock {
    int64_t now = 1000;
    int readings = 0;
    Host * host = nullptr;
  } clock;
  clock.host = &host;
  glecma_agent_set_clock(m.w.agent, [](void * user) {
    Clock * c = static_cast<Clock *>(user);
    if (++c->readings == 2) { // the first is this test's own
      EXPECT_EQ(grcore_port_post(c->host->port, c->host->kind), GRCORE_OK);
    }
    return c->now;
  }, &clock);
  host.then = [&] { EXPECT_EQ(grheap_collect(m.w.heap), GRHEAP_OK); };
  EXPECT_EQ(Pump(true, 60000 * kMillisecond), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_WOKEN);
  EXPECT_EQ(host.seen, 1);
  glecma_agent_set_clock(m.w.agent, nullptr, nullptr);
  // The host has been told, and pumps again.
  EXPECT_EQ(Pump(true, 0), GRCORE_OK);
  EXPECT_EQ(pump.end, GLECMA_PUMP_LIMIT);
  EXPECT_EQ(Eval(m, "log;"), "here gone two ");
}

TEST_F(PumpTest, ARunningOrPausedAgentIsNotPumped) {
  host.pause = true;
  Queue("job", 1);
  ASSERT_EQ(grcore_port_post(host.port, host.kind), GRCORE_OK);
  EXPECT_EQ(Pump(false, -1), GRCORE_OK);
  ASSERT_EQ(outcome, GRCORE_OUTCOME_PAUSED);
  EXPECT_EQ(glecma_pump_prepare(m.w.agent, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(grcore_resume(m.w.ctx, &outcome), GRCORE_OK);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
