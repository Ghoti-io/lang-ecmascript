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
      uint64_t limit = grcore_context_memory_limit(r.w.ctx);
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
        // A squeezed budget starves the context's own allocations too, so a
        // refusal that reaches the end of the run is the memory unwind, which is
        // all a refusal outside a step can be.
        EXPECT_EQ(grcore_context_unwind_reason(r.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << "n " << n << " result " << res;
        EXPECT_TRUE(glecma_value_is_undefined(r.pending()));
        EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.w.ctx)), 0u);
        unwound_runs++;
      }
    }
  }
  EXPECT_GT(unwound_runs, 0u);
  EXPECT_GT(clean_runs, 0u);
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

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
