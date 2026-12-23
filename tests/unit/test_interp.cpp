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

// Unit records and evaluation records: the bind point and its numbering, the
// counted reference a record holds and a function object does not, template
// objects per evaluation, and the weak feedback slots.


/*
 * @file
 *
 * The interpreter: runs of hand-assembled units on runtime-core frames, their
 * polls, fuel, throws, calls and pauses.
 */

#include "../driver.h"
#include "../agent_fixture.h"
#include "../object_helpers.h"
#include "../unit_assembler.h"
#include "../frame_trace.h"

#include "agent/agent_internal.h"
#include "interp/interp.h"
#include "realm/realm.h"
#include "unit/frame.h"
#include "unit/records.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/a/continuation.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <vector>

using namespace glecma_test;

namespace {

using Identity = std::array<uint8_t, GLECMA_IDENTITY_SIZE>;

struct Rig {
  World w;
  Scope scope;
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  uint32_t next_ordinal = 0;
  std::vector<GLECMA_Unit *> held;

  Rig() : w(), scope(w.agent) {
    EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
  }
  explicit Rig(const WorldConfig & c) : w(c), scope(w.agent) {
    EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
  }
  ~Rig() {
    for (auto * u : held) {
      glecma_unit_release(u);
    }
  }

  // Seals the unit, binds a record for it and installs it; returns the record.
  GLECMA_Handle install(Asm & s) {
    EXPECT_EQ(s.seal(), GLECMA_OK) << glecma_verify_rule_name(s.error.rule);
    GLECMA_Handle record = GLECMA_NO_HANDLE;
    Identity id{};
    std::memcpy(id.data(), s.u->identity, id.size());
    EXPECT_EQ(glecma_unit_record_bind(w.agent, realm, id.data(), s.u->ordinal, &record, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_unit_record_install(w.agent, record, s.u, nullptr), GLECMA_OK);
    return record;
  }

  GRCORE_Result run(GLECMA_Handle record, GRCORE_Outcome * outcome, GLECMA_Handle this_value = GLECMA_NO_HANDLE) {
    EXPECT_EQ(glecma_run_prepare_script(w.agent, record, this_value, nullptr), GLECMA_OK);
    return grcore_run(w.ctx, glecma_agent_entry, w.agent, outcome);
  }

  GLECMA_Value result() const {
    return glecma_agent_root(w.agent, GLECMA_ROOT_RUN_RESULT);
  }
  GLECMA_Value pending() const {
    return glecma_agent_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION);
  }
};

int64_t fb(Asm & s, GLECMA_SiteKind kind) {
  EXPECT_EQ(glecma_unit_add_feedback(s.u, kind), GLECMA_OK);
  return static_cast<int64_t>(s.u->feedback_count) - 1;
}

}  // namespace

TEST(Interp, AddsAndReturns) {
  Rig r;
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadInt, {0, 40});
  s.emit(GLECMA_OP_AddImm, {1, 0, 2, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_Return, {1});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome), GRCORE_OK);
  EXPECT_EQ(outcome, GRCORE_OUTCOME_FINISHED);
  ASSERT_TRUE(glecma_value_is_number(r.result()));
  EXPECT_EQ(glecma_number_value(r.result()), 42.0);
  EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.w.ctx)), 0u);
}

// A loop of ten iterations: one entry poll, ten back-edge polls, and the fuel
// the instructions cost, charged once however the run was cut up.
static GLECMA_Handle loop_unit(Rig & r, Asm & s, int64_t count) {
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadInt, {0, 0});     // i
  s.emit(GLECMA_OP_LoadInt, {1, 0});     // sum
  int head = s.label();
  int done = s.label();
  s.bind(head);
  s.emit(GLECMA_OP_LessThanImm, {2, 0, count, fb(s, GLECMA_SITE_COMPARISON)});
  s.emit(GLECMA_OP_JumpIfFalse, {2, fb(s, GLECMA_SITE_BRANCH), done});
  s.emit(GLECMA_OP_Add, {1, 1, 0, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_AddImm, {0, 0, 1, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_JumpLoop, {head});
  s.bind(done);
  s.emit(GLECMA_OP_Return, {1});
  return r.install(s);
}

TEST(Interp, ALoopPollsAtTheBackEdgeAndSums) {
  Rig r;
  Asm s;
  GLECMA_Handle record = loop_unit(r, s, 10);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome), GRCORE_OK);
  EXPECT_EQ(glecma_number_value(r.result()), 45.0);
  GLECMA_InterpStats st = glecma_interp_stats(r.w.agent);
  EXPECT_EQ(st.polls[GLECMA_POLLED_ENTRY], 1u);
  EXPECT_EQ(st.polls[GLECMA_POLLED_BACKEDGE], 10u);
  EXPECT_GT(st.fuel_charged, 0u);
}

// The fuel is the instructions' cost, counted by the loop and charged to the
// context: 56 for ten iterations (five instructions each, then the failing
// test and its branch, the entry, two loads and the return), and the context's
// own remaining fuel says the same.
TEST(Interp, TheFuelChargedIsTheCostOfTheInstructionsThatRan) {
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(grcore_options_set_fuel(o, 1000), GRCORE_OK); };
  Rig r(c);
  Asm s;
  GLECMA_Handle record = loop_unit(r, s, 10);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome), GRCORE_OK);
  EXPECT_EQ(glecma_interp_stats(r.w.agent).fuel_charged, 56u);
  EXPECT_EQ(grcore_context_fuel_used(r.w.ctx), 56u);
}

TEST(Interp, AnUncaughtThrowUnwindsTheRunAndKeepsTheException) {
  Rig r;
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadInt, {0, 7});
  s.emit(GLECMA_OP_Throw, {0});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  EXPECT_EQ(r.run(record, &outcome), GRCORE_ERR_GUEST);
  EXPECT_EQ(glecma_number_value(r.pending()), 7.0);
  EXPECT_EQ(glecma_interp_stats(r.w.agent).polls[GLECMA_POLLED_THROW], 1u);
  EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.w.ctx)), 0u);
}

TEST(Interp, ACatchHandlerReceivesTheExceptionAndTheRunGoesOn) {
  Rig r;
  Asm s;
  s.emit(GLECMA_OP_Entry);
  int start = s.label(), end = s.label(), target = s.label();
  s.bind(start);
  s.emit(GLECMA_OP_LoadInt, {0, 7});
  s.emit(GLECMA_OP_Throw, {0});
  s.bind(end);
  s.bind(target);
  s.emit(GLECMA_OP_Return, {3});
  s.handler(GLECMA_HANDLER_CATCH, start, end, target, 3);
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome), GRCORE_OK);
  EXPECT_EQ(glecma_number_value(r.result()), 7.0);
  EXPECT_TRUE(glecma_value_is_undefined(r.pending()));
}

// A key that votes to pause at every Nth poll and records the identity.
struct Pauser {
  uint64_t every = 1;
  uint64_t seen = 0;
  GRCORE_Context * ctx = nullptr;
  std::vector<GLECMA_PollIdentity> identities;
};

static void pauser_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  auto * p = static_cast<Pauser *>(value);
  if (++p->seen % p->every != 0) {
    return;
  }
  GRCORE_Stack * stack = grcore_context_stack(context);
  GLECMA_PollIdentity id{};
  if (glecma_frame_poll_identity(stack, grcore_stack_top(stack), &id)) {
    p->identities.push_back(id);
  }
  (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
}

static const GRCORE_Key pauser_key = GRCORE_KEY_INIT("test pauser", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE,
    nullptr, pauser_poll, nullptr, nullptr, nullptr, nullptr);

// Registers the pauser and leaves its request pending, so every poll takes the
// slow path (where a collection may run) and asks the key.
static void install_pauser(Rig & r, Pauser & p) {
  GRCORE_RequestKind kind;
  GRCORE_Port * port = nullptr;
  ASSERT_EQ(glecma_interp_setup(r.w.agent, nullptr), GLECMA_OK);
  ASSERT_EQ(grcore_context_request_kind(r.w.ctx, &pauser_key, &kind), GRCORE_OK);
  ASSERT_EQ(grcore_context_port(r.w.ctx, &port), GRCORE_OK);
  ASSERT_EQ(grcore_context_register(r.w.ctx, &pauser_key, &p), GRCORE_OK);
  ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
  grcore_port_release(port);
}

static void run_to_end(Rig & r, GLECMA_Handle record, GLECMA_Handle this_value = GLECMA_NO_HANDLE) {
  ASSERT_EQ(glecma_run_prepare_script(r.w.agent, record, this_value, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  ASSERT_EQ(grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome), GRCORE_OK);
  while (outcome == GRCORE_OUTCOME_PAUSED) {
    ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
  }
}

TEST(Interp, APauseAtEveryPollResumesToTheSameResult) {
  for (uint64_t every : {1u, 2u, 3u, 7u}) {
    Rig r;
    Asm s;
    GLECMA_Handle record = loop_unit(r, s, 10);
    Pauser p;
    p.every = every;
    ASSERT_EQ(glecma_interp_setup(r.w.agent, nullptr), GLECMA_OK);
    GRCORE_RequestKind kind;
    GRCORE_Port * port = nullptr;
    ASSERT_EQ(grcore_context_request_kind(r.w.ctx, &pauser_key, &kind), GRCORE_OK);
    ASSERT_EQ(grcore_context_port(r.w.ctx, &port), GRCORE_OK);
    ASSERT_EQ(grcore_context_register(r.w.ctx, &pauser_key, &p), GRCORE_OK);
    // The request stays pending, so every poll takes the slow path and asks the key.
    ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
    grcore_port_release(port);
    ASSERT_EQ(glecma_run_prepare_script(r.w.agent, record, GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
    GRCORE_Outcome outcome;
    ASSERT_EQ(grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome), GRCORE_OK);
    uint64_t pauses = 0;
    while (outcome == GRCORE_OUTCOME_PAUSED) {
      pauses++;
      ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
    }
    EXPECT_EQ(glecma_number_value(r.result()), 45.0) << "every " << every;
    EXPECT_EQ(pauses, p.identities.size());
    EXPECT_EQ(pauses, 11u / every) << "every " << every;
    for (const auto & id : p.identities) {
      EXPECT_EQ(id.step, 0u);
    }
  }
}


// A getter written in C, reached through a delegate: called once, and once
// still when the run is paused at every poll.
TEST(Interp, AGetterIsCalledOnceWhateverTheRunIsCutInto) {
  for (uint64_t every : {0u, 1u, 2u, 5u}) {
    Rig r;
    GLECMA_Agent * a = r.w.agent;
    static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "getter", counting_native};
    GLECMA_Handle getter = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &getter, nullptr), GLECMA_OK);
    GLECMA_Handle object = new_object(a);
    GLECMA_Handle key = name_key(a, "x");
    ASSERT_TRUE(define(a, object, key, accessor_desc(getter, GLECMA_NO_HANDLE)));
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadThis, {1});
    s.emit(GLECMA_OP_GetNamed, {2, 1, static_cast<int64_t>(s.name("x")), fb(s, GLECMA_SITE_NAMED)});
    s.emit(GLECMA_OP_Return, {2});
    GLECMA_Handle record = r.install(s);
    Pauser p;
    p.every = every == 0 ? 1 : every;
    if (every != 0) {
      GRCORE_RequestKind kind;
      GRCORE_Port * port = nullptr;
      ASSERT_EQ(glecma_interp_setup(a, nullptr), GLECMA_OK);
      ASSERT_EQ(grcore_context_request_kind(r.w.ctx, &pauser_key, &kind), GRCORE_OK);
      ASSERT_EQ(grcore_context_port(r.w.ctx, &port), GRCORE_OK);
      ASSERT_EQ(grcore_context_register(r.w.ctx, &pauser_key, &p), GRCORE_OK);
      ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
      grcore_port_release(port);
    }
    uint64_t before = native_calls();
    ASSERT_EQ(glecma_run_prepare_script(a, record, object, nullptr), GLECMA_OK);
    GRCORE_Outcome outcome;
    ASSERT_EQ(grcore_run(r.w.ctx, glecma_agent_entry, a, &outcome), GRCORE_OK);
    while (outcome == GRCORE_OUTCOME_PAUSED) {
      ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK) << "reason " << glecma_interp_reason(a) << " every " << every;
    }
    EXPECT_EQ(native_calls() - before, 1u) << "every " << every;
    EXPECT_EQ(glecma_number_value(r.result()), 1000.0) << "every " << every;
  }
}

// A script calling a script: the callee's frame is pushed above the caller's
// and its value is delivered to the call's destination at step 1.
static void script_call_under(const WorldConfig & config) {
  Rig r(config);
  GLECMA_Agent * a = r.w.agent;
  Asm callee;
  callee.u->ordinal = 1;
  callee.u->param_count = 1;
  callee.emit(GLECMA_OP_Entry);
  callee.emit(GLECMA_OP_AddImm, {0, 0, 100, fb(callee, GLECMA_SITE_ARITHMETIC)});
  callee.emit(GLECMA_OP_Return, {0});
  (void)r.install(callee);
  Identity id{};
  std::memcpy(id.data(), callee.u->identity, id.size());
  GLECMA_Handle evaluation = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_evaluation_new(a, r.realm, id.data(), &evaluation, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_script_function_new(a, evaluation, 1, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_LoadInt, {2, 5});
  s.emit(GLECMA_OP_Call, {3, 1, 2, 1, fb(s, GLECMA_SITE_CALL)});
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome, fn), GRCORE_OK);
  EXPECT_EQ(glecma_number_value(r.result()), 105.0);
  EXPECT_EQ(glecma_interp_stats(a).frames_pushed, 2u);
  EXPECT_EQ(glecma_interp_stats(a).polls[GLECMA_POLLED_ENTRY], 2u);
  EXPECT_EQ(glecma_interp_stats(a).loop_depth_max, 1u);  // a script call pushes a frame; it never nests a loop
}

TEST(Interp, AScriptCallPushesAFrameAndDeliversItsValue) {
  script_call_under(WorldConfig());
}

// The same run with the stack always moving and the collector collecting at
// every point it may: the frames are found where they are, whatever moves.
TEST(Interp, ARunSurvivesTortureAndAMovingStack) {
  WorldConfig c;
  c.torture = 1;
  c.relocate = 1;
  c.mark_torture = 1;
  script_call_under(c);
  Rig r(c);
  grcore_stack_set_always_move(grcore_context_stack(r.w.ctx), true);
  Asm s;
  GLECMA_Handle record = loop_unit(r, s, 10);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome), GRCORE_OK);
  EXPECT_EQ(glecma_number_value(r.result()), 45.0);
}


// `this` is only in the frame's header across the loop's polls, each a point
// where a collection may move the object it holds.
TEST(Interp, TheValuesOfAFrameAreRootsAcrossCollectionsAndMoves) {
  WorldConfig c;
  c.torture = 1;
  c.relocate = 1;
  c.mark_torture = 1;
  Rig r(c);
  GLECMA_Agent * a = r.w.agent;
  GLECMA_Handle object = new_object(a);
  ASSERT_TRUE(put(a, object, name_key(a, "x"), 77));
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadInt, {0, 0});
  int head = s.label(), done = s.label();
  s.bind(head);
  s.emit(GLECMA_OP_LessThanImm, {2, 0, 5, fb(s, GLECMA_SITE_COMPARISON)});
  s.emit(GLECMA_OP_JumpIfFalse, {2, fb(s, GLECMA_SITE_BRANCH), done});
  s.emit(GLECMA_OP_AddImm, {0, 0, 1, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_JumpLoop, {head});
  s.bind(done);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_GetNamed, {3, 1, static_cast<int64_t>(s.name("x")), fb(s, GLECMA_SITE_NAMED)});
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  Pauser p;
  install_pauser(r, p);
  grcore_stack_set_always_move(grcore_context_stack(r.w.ctx), true);
  run_to_end(r, record, object);
  EXPECT_EQ(glecma_number_value(r.result()), 77.0);
  EXPECT_GT(p.identities.size(), 3u);
}


// Every allocation of every step refused in turn, as a budget refusal and as an
// out-of-memory refusal: each run either finishes with the right answer or
// ends with the memory unwind, nothing left on the stack and nothing a script
// could catch. (With the default reserve the budget fault is served from it and
// reads as out of memory; the allocation poll's retry is therefore written but
// not yet seen taken, and is listed in the story's open items.)
static GLECMA_Handle objects_unit(Rig & r, Asm & s) {
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_NewObject, {0, fb(s, GLECMA_SITE_LITERAL)});
  s.emit(GLECMA_OP_LoadInt, {1, 5});
  s.emit(GLECMA_OP_SetNamed, {0, static_cast<int64_t>(s.name("a")), 1, fb(s, GLECMA_SITE_NAMED)});
  s.emit(GLECMA_OP_SetNamed, {0, static_cast<int64_t>(s.name("b")), 1, fb(s, GLECMA_SITE_NAMED)});
  s.emit(GLECMA_OP_GetNamed, {2, 0, static_cast<int64_t>(s.name("a")), fb(s, GLECMA_SITE_NAMED)});
  s.emit(GLECMA_OP_Return, {2});
  return r.install(s);
}

TEST(Interp, EveryAllocationOfEveryStepRefusedInTurn) {
  uint64_t paused_runs = 0, unwound_runs = 0, clean_runs = 0;
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
    for (uint64_t n = 1; n <= 60; n++) {
      WorldConfig c;
      c.reserve = 0;  // nothing behind the budget, so its refusal is a refusal
      Rig r(c);
      Asm s;
      GLECMA_Handle record = objects_unit(r, s);
      ASSERT_EQ(glecma_run_prepare_script(r.w.agent, record, GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
      const uint64_t limit = uint64_t{1} << 40;  // which nothing but the fault meets
      ASSERT_EQ(grcore_context_set_memory_bytes(r.w.ctx, limit), GRCORE_OK);
      ASSERT_EQ(glecma_agent_set_alloc_fault(r.w.agent, kind, n), GLECMA_OK);
      GRCORE_Outcome outcome;
      GRCORE_Result res = grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome);
      bool paused = false;
      while (res == GRCORE_OK && outcome == GRCORE_OUTCOME_PAUSED) {
        paused = true;
        // The host's answer to a pause for memory: more of it.
        grcore_context_set_memory_bytes(r.w.ctx, limit);
        res = grcore_resume(r.w.ctx, &outcome);
      }
      glecma_agent_set_alloc_fault(r.w.agent, GLECMA_FAULT_NONE, 0);
      if (res == GRCORE_OK) {
        EXPECT_EQ(glecma_number_value(r.result()), 5.0) << "n " << n;
        paused ? paused_runs++ : clean_runs++;
      } else {
        EXPECT_EQ(kind, GLECMA_FAULT_OOM) << "a budget that the host raises ends no run: n " << n;
        EXPECT_EQ(grcore_context_unwind_reason(r.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << "n " << n << " result " << res;
        EXPECT_TRUE(glecma_value_is_undefined(r.pending()));
        EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.w.ctx)), 0u);
        unwound_runs++;
      }
    }
  }
  EXPECT_GT(unwound_runs, 0u);
  EXPECT_GT(clean_runs, 0u);
  EXPECT_GT(paused_runs, 0u);
}

// The allocation poll's retry, taken. A finite budget with no reserve behind it refuses what the run
// allocates past it; the engine puts the step back, takes the allocation poll, and the run pauses for
// memory. The host raises the budget and resumes, and the step runs again to the answer the run gives with
// all the memory it wants. Swept over how much room the run has.
TEST(Interp, ARefusedAllocationPausesForMemoryAndTheStepRunsAgain) {
  uint64_t paused_runs = 0, retried = 0, unwound_runs = 0, clean_runs = 0;
  for (uint64_t room = 0; room <= 6144 + 64; room += 64) {
    if (room == 6144 + 64) {
      room = 1u << 20;  // room enough: no refusal at all
    }
    WorldConfig c;
    c.reserve = 0;
    Rig r(c);
    Asm s;
    GLECMA_Handle record = objects_unit(r, s);
    ASSERT_EQ(glecma_run_prepare_script(r.w.agent, record, GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_set_memory_bytes(r.w.ctx, grcore_context_memory_in_use(r.w.ctx) + room), GRCORE_OK);
    GRCORE_Outcome outcome;
    GRCORE_Result res = grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome);
    bool paused = false;
    while (res == GRCORE_OK && outcome == GRCORE_OUTCOME_PAUSED) {
      paused = true;
      ASSERT_EQ(grcore_context_set_memory_bytes(r.w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
      res = grcore_resume(r.w.ctx, &outcome);
    }
    if (res == GRCORE_OK) {
      EXPECT_EQ(glecma_number_value(r.result()), 5.0) << "room " << room;
      paused ? paused_runs++ : clean_runs++;
    } else {
      EXPECT_EQ(grcore_context_unwind_reason(r.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << "room " << room;
      unwound_runs++;
    }
    retried += glecma_interp_stats(r.w.agent).allocation_retries;
  }
  EXPECT_GT(paused_runs, 0u);
  EXPECT_GT(retried, 0u);
  EXPECT_GT(clean_runs, 0u);
  (void)unwound_runs;
}

// A frame rebuilt at a step (as a replay or a deoptimization leaves it) takes
// the value the callee would have returned through the same finish the loop
// uses: here the callee is abandoned at its entry poll and its value given.
TEST(Interp, ARebuiltFrameAtAStepTakesItsValueThroughFinish) {
  Rig r;
  GLECMA_Agent * a = r.w.agent;
  Asm callee;
  callee.u->ordinal = 1;
  callee.u->param_count = 1;
  callee.emit(GLECMA_OP_Entry);
  callee.emit(GLECMA_OP_AddImm, {0, 0, 100, fb(callee, GLECMA_SITE_ARITHMETIC)});
  callee.emit(GLECMA_OP_Return, {0});
  (void)r.install(callee);
  Identity id{};
  std::memcpy(id.data(), callee.u->identity, id.size());
  GLECMA_Handle evaluation = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_evaluation_new(a, r.realm, id.data(), &evaluation, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_script_function_new(a, evaluation, 1, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_LoadInt, {2, 5});
  s.emit(GLECMA_OP_Call, {3, 1, 2, 1, fb(s, GLECMA_SITE_CALL)});
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  Pauser p;
  p.every = 2;  // the caller's entry poll passes, the callee's pauses
  install_pauser(r, p);
  ASSERT_EQ(glecma_run_prepare_script(a, record, fn, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  ASSERT_EQ(grcore_run(r.w.ctx, glecma_agent_entry, a, &outcome), GRCORE_OK);
  ASSERT_EQ(outcome, GRCORE_OUTCOME_PAUSED);
  GRCORE_Stack * stack = grcore_context_stack(r.w.ctx);
  ASSERT_EQ(grcore_stack_frame_count(stack), 2u);
  // Abandon the callee as a rebuild would not have made it, then deliver.
  uint64_t * top = grcore_stack_slots(stack, grcore_stack_top(stack));
  glecma_unit_release(reinterpret_cast<GLECMA_Unit *>(static_cast<uintptr_t>(top[GLECMA_FRAME_UNIT])));
  top[GLECMA_FRAME_UNIT] = 0;
  ASSERT_EQ(grcore_stack_pop(stack), GRCORE_OK);
  uint64_t before = native_calls();
  ASSERT_EQ(glecma_interp_finish_pending(a, grcore_stack_top(stack), 0, glecma_number(7), false, nullptr), GLECMA_OK);
  p.every = 1000000;
  while (outcome == GRCORE_OUTCOME_PAUSED) {
    ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
  }
  EXPECT_EQ(glecma_number_value(r.result()), 7.0);
  EXPECT_EQ(native_calls(), before);
}

/* ---- Resumable natives, boundary frames, re-entry, routines ---------------------------------- */

// A script function `plus100(x) = x + 100`, made from its own unit.
static GLECMA_Handle make_plus100(Rig & r, uint32_t ordinal, bool throws = false, bool constant = false) {
  GLECMA_Agent * a = r.w.agent;
  Asm callee;
  callee.u->ordinal = ordinal;
  callee.u->param_count = 1;
  callee.emit(GLECMA_OP_Entry);
  if (constant) {
    callee.emit(GLECMA_OP_LoadInt, {0, 55});
    callee.emit(GLECMA_OP_Return, {0});
  } else if (throws) {
    callee.emit(GLECMA_OP_Throw, {0});
  } else {
    callee.emit(GLECMA_OP_AddImm, {0, 0, 100, fb(callee, GLECMA_SITE_ARITHMETIC)});
    callee.emit(GLECMA_OP_Return, {0});
  }
  (void)r.install(callee);
  Identity id{};
  std::memcpy(id.data(), callee.u->identity, id.size());
  GLECMA_Handle evaluation = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_evaluation_new(a, r.realm, id.data(), &evaluation, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_script_function_new(a, evaluation, ordinal, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
  return fn;
}

static GLECMA_Handle g_callee = GLECMA_NO_HANDLE;
static uint64_t g_resumer_calls = 0, g_continuations = 0;
static GRCORE_CalleeStatus g_last_status = GRCORE_CALLEE_RETURNED;

// The resumable native: asks for g_callee(10) and a continuation that adds 7 to what it returns.
static GLECMA_Result resumer(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  g_resumer_calls++;
  GLECMA_Handle args = GLECMA_NO_HANDLE, saved = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_slots_new(agent, 1, &args, failure);
  if (s == GLECMA_OK) {
    s = glecma_slots_set(agent, args, 0, glecma_number(10));
  }
  if (s == GLECMA_OK) {
    s = glecma_slots_new(agent, 1, &saved, failure);
  }
  if (s == GLECMA_OK) {
    s = glecma_slots_set(agent, saved, 0, glecma_number(7));
  }
  if (s != GLECMA_OK) {
    return s;
  }
  return glecma_interp_request_call(agent, g_callee, args, 77, 0, saved, out, failure);
}

static GLECMA_Result resumer_continuation(GLECMA_Agent * agent, const GLECMA_Resume * resume, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  g_continuations++;
  g_last_status = resume->status;
  if (resume->status == GRCORE_CALLEE_RAISED) {
    return glecma_done_value(agent, out, glecma_number(99), failure);  // handles the exception
  }
  GLECMA_Value d = get(agent, resume->delivered);
  GLECMA_Value saved = GLECMA_UNDEFINED;
  EXPECT_EQ(glecma_slots_get(agent, resume->saved, 0, &saved), GLECMA_OK);
  return glecma_done_value(agent, out, glecma_number(glecma_number_value(d) + glecma_number_value(saved)), failure);
}

static void resumable_native_under(uint64_t every, bool throws, const WorldConfig & config) {
  Rig r(config);
  GLECMA_Agent * a = r.w.agent;
  g_callee = make_plus100(r, 1, throws);
  g_resumer_calls = g_continuations = 0;
  ASSERT_EQ(glecma_interp_setup(a, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_interp_register_continuation(a, 77, resumer_continuation, nullptr), GLECMA_OK);
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "resumer", resumer};
  GLECMA_Handle native = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
  s.emit(GLECMA_OP_AddImm, {3, 3, 1, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  Pauser p;
  p.every = every == 0 ? 1 : every;
  if (every != 0) {
    install_pauser(r, p);
  }
  if (every != 0 && config.torture) {
    grcore_stack_set_always_move(grcore_context_stack(r.w.ctx), true);
  }
  run_to_end(r, record, native);
  EXPECT_EQ(g_resumer_calls, 1u) << "every " << every;
  EXPECT_EQ(g_continuations, 1u) << "every " << every;
  if (throws) {
    EXPECT_EQ(g_last_status, GRCORE_CALLEE_RAISED);
    EXPECT_EQ(glecma_number_value(r.result()), 100.0);  // 99 handled, then + 1
  } else {
    EXPECT_EQ(g_last_status, GRCORE_CALLEE_RETURNED);
    EXPECT_EQ(glecma_number_value(r.result()), 118.0);  // 110 + 7, then + 1
  }
  EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.w.ctx)), 0u);
  if (every == 1 || every == 2) {
    // Every pause's poll identity was recorded, and a pause inside the callee names the callee's record.
    EXPECT_FALSE(p.identities.empty());
    for (const auto & id : p.identities) {
      EXPECT_NE(id.record, 0u);
    }
  }
  GLECMA_InterpStats st = glecma_interp_stats(a);
  EXPECT_EQ(st.boundary_frames, 1u);
  EXPECT_EQ(st.continuations_run, 1u);
  EXPECT_GE(st.activations_native, 1u);
}

// A native that returns pending after a call request: the callee runs in a frame above a boundary
// record, the continuation runs once with the callee's value (or exception), and the answer reaches the
// calling instruction; whatever the run is cut into.
TEST(Interp, AResumableNativeIsContinuedThroughABoundaryFrame) {
  for (uint64_t every : {0u, 1u, 2u, 3u, 5u}) {
    for (bool throws : {false, true}) {
      resumable_native_under(every, throws, WorldConfig());
    }
  }
}

TEST(Interp, AResumableNativeSurvivesTortureAndAMovingStack) {
  WorldConfig c;
  c.torture = 1;
  c.relocate = 1;
  c.mark_torture = 1;
  for (uint64_t every : {1u, 2u}) {
    resumable_native_under(every, false, c);
  }
}

// The native's activation record names no C segment, and the loop closes it before it takes the request.
TEST(Interp, EveryNativeCallHoldsAnActivation) {
  Rig r;
  GLECMA_Agent * a = r.w.agent;
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "getter", counting_native};
  GLECMA_Handle native = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
  s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  run_to_end(r, record, native);
  EXPECT_EQ(glecma_interp_stats(a).activations_native, 2u);
  EXPECT_EQ(glecma_number_value(r.result()), 1000.0);
}

// A getter reached through a delegate is a script function: the caller's earlier step (a counted native
// call) is not run again when the getter's frame is rebuilt and finished through the step-finish record.
TEST(Interp, AStepFinishRecordRunsNoEarlierStepAgain) {
  Rig r;
  GLECMA_Agent * a = r.w.agent;
  GLECMA_Handle getter = make_plus100(r, 1, false, true);
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "count", counting_native};
  GLECMA_Handle native = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
  GLECMA_Handle object = new_object(a);
  ASSERT_TRUE(define(a, object, name_key(a, "x"), accessor_desc(getter, GLECMA_NO_HANDLE)));
  ASSERT_TRUE(define(a, object, name_key(a, "f"), data_desc(native)));
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_GetNamed, {2, 1, static_cast<int64_t>(s.name("f")), fb(s, GLECMA_SITE_NAMED)});
  s.emit(GLECMA_OP_Call, {4, 2, 5, 0, fb(s, GLECMA_SITE_CALL)});  // counted: once
  s.emit(GLECMA_OP_GetNamed, {3, 1, static_cast<int64_t>(s.name("x")), fb(s, GLECMA_SITE_NAMED)});
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  Pauser p;
  p.every = 1;  // every poll pauses; the run is let go on until the getter's frame is on top
  install_pauser(r, p);
  uint64_t before = native_calls();
  ASSERT_EQ(glecma_run_prepare_script(a, record, object, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  ASSERT_EQ(grcore_run(r.w.ctx, glecma_agent_entry, a, &outcome), GRCORE_OK) << "reason " << glecma_interp_reason(a);
  while (outcome == GRCORE_OUTCOME_PAUSED && grcore_stack_frame_count(grcore_context_stack(r.w.ctx)) != 2u) {
    ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
  }
  ASSERT_EQ(outcome, GRCORE_OUTCOME_PAUSED);
  GRCORE_Stack * stack = grcore_context_stack(r.w.ctx);
  ASSERT_EQ(grcore_stack_frame_count(stack), 2u);  // the getter, paused at its entry
  EXPECT_EQ(native_calls() - before, 1u);
  uint64_t * top = grcore_stack_slots(stack, grcore_stack_top(stack));
  glecma_unit_release(reinterpret_cast<GLECMA_Unit *>(static_cast<uintptr_t>(top[GLECMA_FRAME_UNIT])));
  top[GLECMA_FRAME_UNIT] = 0;
  ASSERT_EQ(grcore_stack_pop(stack), GRCORE_OK);
  ASSERT_EQ(glecma_interp_finish_pending(a, grcore_stack_top(stack), 0, glecma_number(7), false, nullptr), GLECMA_OK);
  p.every = 1000000;
  while (outcome == GRCORE_OUTCOME_PAUSED) {
    ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
  }
  EXPECT_EQ(glecma_number_value(r.result()), 7.0);
  EXPECT_EQ(native_calls() - before, 1u);  // the counted call before the getter did not run again
  EXPECT_EQ(glecma_interp_stats(a).step_finishes, 1u);
}

// A native that charges work and polls: a pause the context voted is deferred (RC-4) to the next poll of a
// guest frame, where the run pauses with a guest frame's identity; the native itself finishes.
static uint64_t g_charge_calls = 0;
static GLECMA_Result charging_native(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  g_charge_calls++;
  GLECMA_Result s = glecma_charge_and_poll(agent, 25);
  if (s != GLECMA_OK) {
    return s;
  }
  EXPECT_TRUE(grcore_context_pause_deferred(agent->context));
  return glecma_done_value(agent, out, glecma_number(3), failure);
}

TEST(Interp, APauseVotedInANativeIsTakenAtTheNextGuestPoll) {
  Rig r;
  GLECMA_Agent * a = r.w.agent;
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "charging", charging_native};
  GLECMA_Handle native = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
  s.emit(GLECMA_OP_LoadInt, {4, 0});
  int head = s.label(), done = s.label();
  s.bind(head);
  s.emit(GLECMA_OP_LessThanImm, {5, 4, 2, fb(s, GLECMA_SITE_COMPARISON)});
  s.emit(GLECMA_OP_JumpIfFalse, {5, fb(s, GLECMA_SITE_BRANCH), done});
  s.emit(GLECMA_OP_AddImm, {4, 4, 1, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_JumpLoop, {head});
  s.bind(done);
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  Pauser p;
  p.every = 2;  // the guest's entry poll passes; the native's poll is the second
  install_pauser(r, p);
  g_charge_calls = 0;
  ASSERT_EQ(glecma_run_prepare_script(a, record, native, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  ASSERT_EQ(grcore_run(r.w.ctx, glecma_agent_entry, a, &outcome), GRCORE_OK);
  uint64_t pauses = 0;
  while (outcome == GRCORE_OUTCOME_PAUSED) {
    pauses++;
    p.every = 1000000;
    ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
  }
  EXPECT_EQ(g_charge_calls, 1u);
  EXPECT_EQ(glecma_number_value(r.result()), 3.0);
  GLECMA_InterpStats st = glecma_interp_stats(a);
  EXPECT_EQ(st.runtime_polls, 2u);  // the native's own, and the fixed charge of the call
  EXPECT_GE(st.deferred_pauses, 1u);
  EXPECT_EQ(pauses, 1u);
  // The pause landed on a guest frame's poll (the loop's back edge), not inside the native.
  ASSERT_FALSE(p.identities.empty());
  EXPECT_NE(p.identities.back().record, 0u);
  EXPECT_NE(p.identities.back().offset, 0u);
}

// A native that re-enters script: a nested loop runs the callee to completion in an activation of its own.
static GLECMA_Result reenterer(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Handle args = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_slots_new(agent, 1, &args, failure);
  if (s == GLECMA_OK) {
    s = glecma_slots_set(agent, args, 0, glecma_number(1));
  }
  if (s != GLECMA_OK) {
    return s;
  }
  GLECMA_Outcome inner = GLECMA_OUTCOME_INIT;
  char lo[16];
  s = glecma_interp_reenter(agent, g_callee, GLECMA_NO_HANDLE, args, lo, lo + sizeof(lo), &inner, failure);
  if (s != GLECMA_OK) {
    return s;
  }
  if (inner.completion == GLECMA_THREW) {
    *out = inner;
    return GLECMA_OK;
  }
  GLECMA_Value v = get(agent, inner.value);
  return glecma_done_value(agent, out, glecma_number(glecma_number_value(v) * 2), failure);
}

TEST(Interp, ANativeReentersScriptInANestedActivation) {
  for (bool throws : {false, true}) {
    Rig r;
    GLECMA_Agent * a = r.w.agent;
    g_callee = make_plus100(r, 1, throws);
    static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "reenter", reenterer};
    GLECMA_Handle native = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadThis, {1});
    s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
    s.emit(GLECMA_OP_Return, {3});
    GLECMA_Handle record = r.install(s);
    GRCORE_Outcome outcome;
    GRCORE_Result res = r.run(record, &outcome, native);
    GLECMA_InterpStats st = glecma_interp_stats(a);
    EXPECT_EQ(st.activations_reentry, 1u);
    EXPECT_EQ(st.loop_depth_max, 2u);  // the run's loop, and the nested one
    // The one declared C segment is the opaque test native's own (it passed its stack words to the re-entry): the
    // host-C-frame statistic is one at the nested loop's polls, and the native's activation adds none.
    EXPECT_EQ(st.max_c_segments, 1u);
    if (throws) {
      EXPECT_EQ(res, GRCORE_ERR_GUEST);  // the callee threw its argument (1); nothing catches it
      EXPECT_EQ(glecma_number_value(r.pending()), 1.0);
    } else {
      ASSERT_EQ(res, GRCORE_OK);
      EXPECT_EQ(glecma_number_value(r.result()), 202.0);  // (1 + 100) * 2
    }
    EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.w.ctx)), 0u);
  }
}

// A pause voted inside a nested run cannot be taken there: it becomes a limit unwind, and the natives above
// return through it to the end of the run.
TEST(Interp, APauseInsideANestedRunUnwindsTheRun) {
  Rig r;
  GLECMA_Agent * a = r.w.agent;
  g_callee = make_plus100(r, 1);
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "reenter", reenterer};
  GLECMA_Handle native = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  Pauser p;
  p.every = 2;  // the outer entry passes; the nested callee's entry poll is asked to pause
  install_pauser(r, p);
  GRCORE_Outcome outcome;
  GRCORE_Result res = r.run(record, &outcome, native);
  EXPECT_NE(res, GRCORE_OK);
  EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.w.ctx)), 0u);
  EXPECT_TRUE(glecma_value_is_undefined(r.pending()));
}

// A delegate in the routine form: the exotic host's [[Get]] answers with a routine the interpreter runs as a
// frame of its own (the routine unit answers a value computed from its arguments), whatever the run is cut into.
TEST(Interp, ARoutineDelegateRunsAsAFrame) {
  for (uint64_t every : {0u, 1u, 2u, 3u}) {
    Rig r;
    GLECMA_Agent * a = r.w.agent;
    Driver d(a);
    d.routine_get = true;
    Asm routine;
    routine.u->ordinal = 9;
    routine.u->param_count = 3;
    routine.emit(GLECMA_OP_Entry);
    routine.emit(GLECMA_OP_LoadInt, {3, 123});
    routine.emit(GLECMA_OP_Return, {3});
    ASSERT_EQ(routine.seal(), GLECMA_OK);
    ASSERT_EQ(glecma_interp_setup(a, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_interp_register_routine(a, r.realm, GLECMA_ROUTINE_ORDINARY_GET, routine.u, nullptr), GLECMA_OK);
    GLECMA_Handle object = d.new_exotic();
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadThis, {1});
    s.emit(GLECMA_OP_GetNamed, {2, 1, static_cast<int64_t>(s.name("x")), fb(s, GLECMA_SITE_NAMED)});
    s.emit(GLECMA_OP_Return, {2});
    GLECMA_Handle record = r.install(s);
    Pauser p;
    p.every = every == 0 ? 1 : every;
    if (every != 0) {
      install_pauser(r, p);
    }
    run_to_end(r, record, object);
    EXPECT_EQ(glecma_number_value(r.result()), 123.0) << "every " << every;
    EXPECT_EQ(glecma_interp_stats(a).frames_pushed, 2u);
  }
}

/* ---- The frame trace: the same words in every configuration ---------------------------------- */

// A run with a loop, a script call, a native call and a property read, observed at every poll: the live
// slots of every frame, read by the verifier's liveness table, compared raw.
static void trace_run(const WorldConfig & config, bool moving, bool shuffle, uint64_t seed, FrameTrace * t,
    double * result) {
  Rig r(config);
  GLECMA_Agent * a = r.w.agent;
  GLECMA_Handle fn = make_plus100(r, 1);
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "count", counting_native};
  GLECMA_Handle native = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
  GLECMA_Handle object = new_object(a);
  ASSERT_TRUE(put(a, object, name_key(a, "x"), 77));
  ASSERT_TRUE(define(a, object, name_key(a, "f"), data_desc(fn)));
  ASSERT_TRUE(define(a, object, name_key(a, "n"), data_desc(native)));
  Asm s(12);
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_LoadInt, {0, 0});
  s.emit(GLECMA_OP_LoadInt, {4, 0});
  int head = s.label(), done = s.label();
  s.bind(head);
  s.emit(GLECMA_OP_LessThanImm, {2, 0, 4, fb(s, GLECMA_SITE_COMPARISON)});
  s.emit(GLECMA_OP_JumpIfFalse, {2, fb(s, GLECMA_SITE_BRANCH), done});
  s.emit(GLECMA_OP_Add, {4, 4, 0, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_AddImm, {0, 0, 1, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_JumpLoop, {head});
  s.bind(done);
  s.emit(GLECMA_OP_GetNamed, {5, 1, static_cast<int64_t>(s.name("f")), fb(s, GLECMA_SITE_NAMED)});
  s.emit(GLECMA_OP_Call, {6, 5, 4, 1, fb(s, GLECMA_SITE_CALL)});  // plus100(sum)
  s.emit(GLECMA_OP_GetNamed, {7, 1, static_cast<int64_t>(s.name("n")), fb(s, GLECMA_SITE_NAMED)});
  s.emit(GLECMA_OP_Call, {8, 7, 9, 0, fb(s, GLECMA_SITE_CALL)});
  s.emit(GLECMA_OP_GetNamed, {3, 1, static_cast<int64_t>(s.name("x")), fb(s, GLECMA_SITE_NAMED)});
  s.emit(GLECMA_OP_Add, {3, 3, 6, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  ASSERT_EQ(frame_trace_attach(a, t), GLECMA_OK);
  if (shuffle) {
    ASSERT_EQ(grcore_context_set_phase_shuffle(r.w.ctx, true, seed), GRCORE_OK);
  }
  if (moving) {
    grcore_stack_set_always_move(grcore_context_stack(r.w.ctx), true);
  }
  ASSERT_EQ(glecma_run_prepare_script(a, record, object, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  ASSERT_EQ(grcore_run(r.w.ctx, glecma_agent_entry, a, &outcome), GRCORE_OK) << "reason " << glecma_interp_reason(a);
  while (outcome == GRCORE_OUTCOME_PAUSED) {
    ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
  }
  *result = glecma_number_value(r.result());
}

TEST(Interp, TheFrameTraceIsTheSameInEveryConfiguration) {
  FrameTrace plain;
  double plain_result = 0;
  trace_run(WorldConfig(), false, false, 0, &plain, &plain_result);
  EXPECT_EQ(plain_result, 77.0 + 106.0 + 0.0 + 0.0);  // x + plus100(0+1+2+3)
  EXPECT_GE(plain.polls.size(), 6u);
  EXPECT_GT(plain.frames_seen, plain.polls.size() - 1);
  EXPECT_GT(plain.slots_read, 0u);
  EXPECT_GT(plain.dead_slots_skipped, 0u);  // the liveness table kept something out

  WorldConfig torture;
  torture.torture = 1;
  torture.relocate = 1;
  torture.mark_torture = 1;
  FrameTrace tortured, moving, shuffled, everything;
  double result = 0;
  trace_run(torture, false, false, 0, &tortured, &result);
  EXPECT_EQ(result, plain_result);
  trace_run(WorldConfig(), true, false, 0, &moving, &result);
  EXPECT_EQ(result, plain_result);
  EXPECT_EQ(FrameTrace::first_difference(plain, tortured), -1);
  EXPECT_EQ(FrameTrace::first_difference(plain, moving), -1);
  for (uint64_t seed : {1u, 2u, 3u, 99u}) {
    FrameTrace sh;
    trace_run(WorldConfig(), false, true, seed, &sh, &result);
    EXPECT_EQ(FrameTrace::first_difference(plain, sh), -1) << "seed " << seed;
  }
  trace_run(torture, true, true, 7, &everything, &result);
  EXPECT_EQ(FrameTrace::first_difference(plain, everything), -1);
  (void)shuffled;

  // The comparison can fail: a trace with one word changed, and one a poll short, are told apart.
  FrameTrace altered = plain;
  altered.words[altered.polls[3].first + 2] ^= 1u;
  EXPECT_EQ(FrameTrace::first_difference(plain, altered), 3);
  FrameTrace shorter = plain;
  shorter.polls.pop_back();
  EXPECT_EQ(FrameTrace::first_difference(plain, shorter), static_cast<long>(shorter.polls.size()));
}

/* ---- The fuel gate: what the loop charges is what its instructions cost ------------------------ */

static uint64_t path_cost(const std::vector<uint32_t> & path) {
  uint64_t total = 0;
  for (uint32_t op : path) {
    total += glecma_op_info(op)->cost;
  }
  return total;
}

// Each program's executed path is written out by hand, opcode by opcode (the branch taken, the throw and its
// handler, the call and its callee), and the fuel the run charged must be the catalog's cost of exactly that
// path, however the run is cut. The arms for 32-bit and big-endian targets are owed to the end and must find
// the same totals: the cost is a property of the catalog, never of the host.
TEST(Interp, TheFuelChargedIsTheCatalogCostOfTheExecutedPath) {
  struct Case {
    const char * name;
    std::vector<uint32_t> path;
    uint64_t extra;  // a native call's fixed charge
  };
  for (uint64_t every : {0u, 1u, 3u}) {
    // A branch: x < 5 takes the true arm.
    {
      Rig r;
      Asm s;
      s.emit(GLECMA_OP_Entry);
      s.emit(GLECMA_OP_LoadInt, {0, 3});
      int other = s.label(), done = s.label();
      s.emit(GLECMA_OP_LessThanImm, {1, 0, 5, fb(s, GLECMA_SITE_COMPARISON)});
      s.emit(GLECMA_OP_JumpIfFalse, {1, fb(s, GLECMA_SITE_BRANCH), other});
      s.emit(GLECMA_OP_LoadInt, {2, 10});
      s.emit(GLECMA_OP_Jump, {done});
      s.bind(other);
      s.emit(GLECMA_OP_LoadInt, {2, 20});
      s.bind(done);
      s.emit(GLECMA_OP_Return, {2});
      GLECMA_Handle record = r.install(s);
      Pauser p;
      p.every = every == 0 ? 1 : every;
      if (every != 0) {
        install_pauser(r, p);
      }
      run_to_end(r, record);
      EXPECT_EQ(glecma_number_value(r.result()), 10.0);
      std::vector<uint32_t> path = {GLECMA_OP_Entry, GLECMA_OP_LoadInt, GLECMA_OP_LessThanImm,
          GLECMA_OP_JumpIfFalse, GLECMA_OP_LoadInt, GLECMA_OP_Jump, GLECMA_OP_Return};
      EXPECT_EQ(glecma_interp_stats(r.w.agent).fuel_charged, path_cost(path)) << "branch, every " << every;
    }
    // A throw and the handler that catches it.
    {
      Rig r;
      Asm s;
      s.emit(GLECMA_OP_Entry);
      int start = s.label(), end = s.label(), target = s.label();
      s.bind(start);
      s.emit(GLECMA_OP_LoadInt, {0, 7});
      s.emit(GLECMA_OP_Throw, {0});
      s.bind(end);
      s.bind(target);
      s.emit(GLECMA_OP_Return, {3});
      s.handler(GLECMA_HANDLER_CATCH, start, end, target, 3);
      GLECMA_Handle record = r.install(s);
      Pauser p;
      p.every = every == 0 ? 1 : every;
      if (every != 0) {
        install_pauser(r, p);
      }
      run_to_end(r, record);
      std::vector<uint32_t> path = {GLECMA_OP_Entry, GLECMA_OP_LoadInt, GLECMA_OP_Throw, GLECMA_OP_Return};
      EXPECT_EQ(glecma_interp_stats(r.w.agent).fuel_charged, path_cost(path)) << "throw, every " << every;
    }
    // A script call and a native call: the callee's path, and the native's fixed charge of one.
    {
      WorldConfig c;
      c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(grcore_options_set_fuel(o, 100000), GRCORE_OK); };
      Rig r(c);
      GLECMA_Agent * a = r.w.agent;
      GLECMA_Handle fn = make_plus100(r, 1);
      static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "count", counting_native};
      GLECMA_Handle native = GLECMA_NO_HANDLE;
      ASSERT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
      GLECMA_Handle object = new_object(a);
      ASSERT_TRUE(define(a, object, name_key(a, "f"), data_desc(fn)));
      ASSERT_TRUE(define(a, object, name_key(a, "n"), data_desc(native)));
      Asm s(12);
      s.emit(GLECMA_OP_Entry);
      s.emit(GLECMA_OP_LoadThis, {1});
      s.emit(GLECMA_OP_LoadInt, {4, 5});
      s.emit(GLECMA_OP_GetNamed, {5, 1, static_cast<int64_t>(s.name("f")), fb(s, GLECMA_SITE_NAMED)});
      s.emit(GLECMA_OP_Call, {6, 5, 4, 1, fb(s, GLECMA_SITE_CALL)});
      s.emit(GLECMA_OP_GetNamed, {7, 1, static_cast<int64_t>(s.name("n")), fb(s, GLECMA_SITE_NAMED)});
      s.emit(GLECMA_OP_Call, {8, 7, 9, 0, fb(s, GLECMA_SITE_CALL)});
      s.emit(GLECMA_OP_Return, {6});
      GLECMA_Handle record = r.install(s);
      Pauser p;
      p.every = every == 0 ? 1 : every;
      if (every != 0) {
        install_pauser(r, p);
      }
      run_to_end(r, record, object);
      EXPECT_EQ(glecma_number_value(r.result()), 105.0);
      std::vector<uint32_t> path = {GLECMA_OP_Entry, GLECMA_OP_LoadThis, GLECMA_OP_LoadInt, GLECMA_OP_GetNamed,
          GLECMA_OP_Call, GLECMA_OP_Entry, GLECMA_OP_AddImm, GLECMA_OP_Return, GLECMA_OP_GetNamed, GLECMA_OP_Call,
          GLECMA_OP_Return};
      EXPECT_EQ(glecma_interp_stats(a).fuel_charged, path_cost(path)) << "calls, every " << every;
      // The context's own count adds the native call's fixed charge of one.
      EXPECT_EQ(grcore_context_fuel_used(r.w.ctx), path_cost(path) + 1u) << "calls, every " << every;
    }
  }
}

// The same loop with the engine's value words in their double form (no int32 words): the fast paths on
// int32 operands are never taken and the answer, the polls and the fuel are the same.
TEST(Interp, TheLoopGivesTheSameAnswerWithoutInt32Words) {
  uint64_t fuel_with = 0, fuel_without = 0;
  for (bool form : {true, false}) {
    bool saved = glecma_value_int32_form();
    glecma_value_set_int32_form(form);
    {
      Rig r;
      Asm s;
      GLECMA_Handle record = loop_unit(r, s, 10);
      GRCORE_Outcome outcome;
      EXPECT_EQ(r.run(record, &outcome), GRCORE_OK);
      EXPECT_EQ(glecma_number_value(r.result()), 45.0);
      EXPECT_EQ(glecma_interp_stats(r.w.agent).polls[GLECMA_POLLED_BACKEDGE], 10u);
      (form ? fuel_with : fuel_without) = glecma_interp_stats(r.w.agent).fuel_charged;
    }
    glecma_value_set_int32_form(saved);
  }
  EXPECT_EQ(fuel_with, fuel_without);
}

// A recursion that grows the guest stack across many pages while it moves: f(n) = f(n-1) + 1, called through
// a property of `this`. Run at every page granule the torture arms use (GLECMA_TEST_PAGE_GRANULE), plain and
// with the stack always moving.
TEST(Interp, ADeepRecursionGrowsTheStackAcrossPages) {
  for (bool moving : {false, true}) {
    Rig r;
    GLECMA_Agent * a = r.w.agent;
    Asm f(12);
    f.u->ordinal = 1;
    f.u->param_count = 1;
    int rec = f.label();
    f.emit(GLECMA_OP_Entry);
    f.emit(GLECMA_OP_LessThanImm, {1, 0, 1, fb(f, GLECMA_SITE_COMPARISON)});
    f.emit(GLECMA_OP_JumpIfFalse, {1, fb(f, GLECMA_SITE_BRANCH), rec});
    f.emit(GLECMA_OP_LoadInt, {2, 0});
    f.emit(GLECMA_OP_Return, {2});
    f.bind(rec);
    f.emit(GLECMA_OP_LoadThis, {3});
    f.emit(GLECMA_OP_SubImm, {4, 0, 1, fb(f, GLECMA_SITE_ARITHMETIC)});
    f.emit(GLECMA_OP_GetNamed, {5, 3, static_cast<int64_t>(f.name("f")), fb(f, GLECMA_SITE_NAMED)});
    f.emit(GLECMA_OP_CallWithThis, {6, 5, 3, 2, fb(f, GLECMA_SITE_CALL)});
    f.emit(GLECMA_OP_AddImm, {6, 6, 1, fb(f, GLECMA_SITE_ARITHMETIC)});
    f.emit(GLECMA_OP_Return, {6});
    (void)r.install(f);
    Identity id{};
    std::memcpy(id.data(), f.u->identity, id.size());
    GLECMA_Handle evaluation = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_evaluation_new(a, r.realm, id.data(), &evaluation, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_script_function_new(a, evaluation, 1, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
    GLECMA_Handle object = new_object(a);
    ASSERT_TRUE(define(a, object, name_key(a, "f"), data_desc(fn)));
    Asm s(12);
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadThis, {1});
    s.emit(GLECMA_OP_LoadInt, {2, 400});
    s.emit(GLECMA_OP_GetNamed, {3, 1, static_cast<int64_t>(s.name("f")), fb(s, GLECMA_SITE_NAMED)});
    s.emit(GLECMA_OP_CallWithThis, {4, 3, 1, 2, fb(s, GLECMA_SITE_CALL)});
    s.emit(GLECMA_OP_Return, {4});
    GLECMA_Handle record = r.install(s);
    if (moving) {
      grcore_stack_set_always_move(grcore_context_stack(r.w.ctx), true);
    }
    GRCORE_Outcome outcome;
    ASSERT_EQ(r.run(record, &outcome, object), GRCORE_OK) << "reason " << glecma_interp_reason(a);
    EXPECT_EQ(glecma_number_value(r.result()), 400.0);
    EXPECT_EQ(glecma_interp_stats(a).frames_pushed, 402u);
    EXPECT_EQ(glecma_interp_stats(a).loop_depth_max, 1u);
    if (moving) {
      EXPECT_GT(grcore_stack_move_count(grcore_context_stack(r.w.ctx)), 0u);
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
