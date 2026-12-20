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

/*
 * @file
 *
 * The seams for the debugger and the tools, exercised with stubs (CAP-15, CAP-17): copy-on-patch break and probe
 * patches, the dispatch mode and its two actions, replacing a unit under live frames, and exact restart with the
 * side stack. No tool is built here: a poll handler of the test plays one.
 */

#include "../driver.h"
#include "../agent_fixture.h"
#include "../compile_mode.h"
#include "engine/engine.h"
#include <thread>
#include <ghoti.io/runtime-core/a/debug.h>
#include <ghoti.io/runtime-core/a/boundary.h>
#include <ghoti.io/runtime-core/a/budget_scope.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/a/frame.h>
#include "../unit_assembler.h"

#include "agent/agent_internal.h"
#include "interp/interp.h"
#include "interp/seam.h"
#include "realm/realm.h"
#include "unit/frame.h"
#include "unit/records.h"
#include "value/value.h"
#include "../privileged_rig.h"

#include <ghoti.io/runtime-core/a/stack.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

using namespace glecma_test;

namespace {

using Identity = std::array<uint8_t, GLECMA_IDENTITY_SIZE>;

struct Rig {
  World w;
  Scope scope;
  GLECMA_Handle realm = GLECMA_NO_HANDLE;

  Rig() : w(), scope(w.agent) {
    EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
  }
  explicit Rig(const WorldConfig & c) : w(c), scope(w.agent) {
    EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
  }

  GLECMA_Handle bind(GLECMA_Unit * u, GLECMA_Handle in_realm = GLECMA_NO_HANDLE) {
    GLECMA_Handle record = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_unit_record_bind(w.agent, in_realm == GLECMA_NO_HANDLE ? realm : in_realm, u->identity, u->ordinal,
                  &record, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_unit_record_install(w.agent, record, u, nullptr), GLECMA_OK);
    return record;
  }
  GLECMA_Handle install(Asm & s) {
    EXPECT_EQ(s.seal(), GLECMA_OK) << glecma_verify_rule_name(s.error.rule);
    return bind(s.u);
  }
  GLECMA_Value result() const {
    return glecma_agent_root(w.agent, GLECMA_ROOT_RUN_RESULT);
  }
  GLECMA_InterpStats stats() const {
    return glecma_interp_stats(w.agent);
  }
};

int64_t fb(Asm & s, GLECMA_SiteKind kind) {
  EXPECT_EQ(glecma_unit_add_feedback(s.u, kind), GLECMA_OK);
  return static_cast<int64_t>(s.u->feedback_count) - 1;
}

uint64_t hash_of(const GLECMA_Unit * u) {
  uint64_t h = 1469598103934665603ull;
  for (uint32_t i = 0; i < u->code_size; i++) {
    h = (h ^ u->bytes[i]) * 1099511628211ull;
  }
  return h;
}

// A poll handler: the test's stand-in for a tool. It sees every poll (the request stays pending, so every poll takes
// the slow path) and answers whether to pause; `kind` is which kind of poll it is, from the engine's own counts.
struct Tool {
  Rig * rig = nullptr;
  std::function<bool(GLECMA_PollKindTaken)> on_poll;
  GLECMA_InterpStats last{};
  uint64_t polls = 0;
  std::vector<GLECMA_PollIdentity> seen;
};

void tool_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  auto * t = static_cast<Tool *>(value);
  GLECMA_InterpStats now = t->rig->stats();
  GLECMA_PollKindTaken kind = GLECMA_POLLED_COUNT;
  for (int k = 0; k < GLECMA_POLLED_COUNT; k++) {
    if (now.polls[k] != t->last.polls[k]) {
      kind = static_cast<GLECMA_PollKindTaken>(k);
    }
  }
  t->last = now;
  t->polls++;
  GRCORE_Stack * stack = grcore_context_stack(context);
  GLECMA_PollIdentity id{};
  if (glecma_frame_poll_identity(stack, grcore_stack_top(stack), &id)) {
    t->seen.push_back(id);
  }
  if (t->on_poll && t->on_poll(kind)) {
    (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
  }
}

const GRCORE_Key tool_key = GRCORE_KEY_INIT("test tool", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr, tool_poll,
    nullptr, nullptr, nullptr, nullptr);

void install_tool(Rig & r, Tool & t) {
  t.rig = &r;
  GRCORE_RequestKind kind;
  GRCORE_Port * port = nullptr;
  ASSERT_EQ(glecma_interp_setup(r.w.agent, nullptr), GLECMA_OK);
  ASSERT_EQ(grcore_context_request_kind(r.w.ctx, &tool_key, &kind), GRCORE_OK);
  ASSERT_EQ(grcore_context_port(r.w.ctx, &port), GRCORE_OK);
  ASSERT_EQ(grcore_context_register(r.w.ctx, &tool_key, &t), GRCORE_OK);
  ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
  grcore_port_release(port);
}

// Runs the record to its end, resuming every pause; `at_pause` is the tool's work at each stop.
uint64_t run_record(Rig & r, GLECMA_Handle record, const std::function<void()> & at_pause = nullptr,
    GLECMA_Handle this_value = GLECMA_NO_HANDLE) {
  EXPECT_EQ(glecma_run_prepare_script(r.w.agent, record, this_value, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  EXPECT_EQ(grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome), GRCORE_OK);
  uint64_t pauses = 0;
  while (outcome == GRCORE_OUTCOME_PAUSED) {
    pauses++;
    if (at_pause) {
      at_pause();
    }
    EXPECT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
  }
  return pauses;
}

struct LoopUnit {
  GLECMA_Handle record = GLECMA_NO_HANDLE;
  uint32_t load0 = 0, head = 0, add = 0, ret = 0;
};

// The ten-iteration loop of test_interp, with its offsets, and optionally the position and block tables a tool reads.
LoopUnit make_loop(Rig & r, Asm & s, int64_t count, bool tables = false) {
  LoopUnit l;
  s.auto_position = false;
  s.emit(GLECMA_OP_Entry);
  l.load0 = s.emit(GLECMA_OP_LoadInt, {0, 0});
  s.emit(GLECMA_OP_LoadInt, {1, 0});
  int head = s.label(), done = s.label();
  s.bind(head);
  l.head = s.emit(GLECMA_OP_LessThanImm, {2, 0, count, fb(s, GLECMA_SITE_COMPARISON)});
  s.emit(GLECMA_OP_JumpIfFalse, {2, fb(s, GLECMA_SITE_BRANCH), done});
  l.add = s.emit(GLECMA_OP_Add, {1, 1, 0, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_AddImm, {0, 0, 1, fb(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_JumpLoop, {head});
  s.bind(done);
  l.ret = s.emit(GLECMA_OP_Return, {1});
  s.position(0, 1, 0);
  if (tables) {
    s.position(l.load0, 2, 0, GLECMA_LOCATION_STATEMENT);
    s.position(l.head, 3, 0, GLECMA_LOCATION_LOOP_TEST);
    s.position(l.add, 4, 0, GLECMA_LOCATION_STATEMENT);
    s.position(l.ret, 5, 0, GLECMA_LOCATION_RETURN);
    EXPECT_EQ(glecma_unit_add_set(s.u, GLECMA_SET_COVERAGE, GLECMA_COVERAGE_VERSION), GLECMA_OK);
    s.u->counter_count = 3;
    uint32_t counter = 0;
    for (uint32_t leader : {0u, l.head, l.ret}) {
      GLECMA_BlockRange * b = glecma_unit_add_block_range(s.u);
      b->offset = leader;
      b->counter = counter++;
      b->start = 0;
      b->end = 1;
    }
  }
  l.record = r.install(s);
  return l;
}

}  // namespace

// ---- Copy on patch ------------------------------------------------------------------------------------------------

// A break patch over an instruction performs the Break poll before it, every time execution arrives; the instruction
// itself then runs from the shared stream, so the answer and the fuel are the unpatched run's. The shared stream is
// byte-identical before, during and after, and the copy is freed with the last patch.
TEST(Seams, ABreakPatchPollsAtEveryArrivalAndTheSharedStreamIsNeverWritten) {
  Rig plain;
  Asm sp;
  LoopUnit lp = make_loop(plain, sp, 10);
  run_record(plain, lp.record);
  const double expected = glecma_number_value(plain.result());
  const uint64_t expected_fuel = plain.stats().fuel_charged;
  ASSERT_EQ(expected, 45.0);

  Rig r;
  Asm s;
  LoopUnit l = make_loop(r, s, 10);
  const uint64_t before = hash_of(s.u);
  ASSERT_EQ(glecma_patch_count(r.w.agent, l.record), 0u);
  ASSERT_EQ(glecma_patch_copy(r.w.agent, l.record), nullptr);
  ASSERT_EQ(glecma_patch_set(r.w.agent, l.record, l.add, GLECMA_PATCH_BREAK, nullptr), GLECMA_OK);
  EXPECT_EQ(hash_of(s.u), before);
  const uint8_t * copy = glecma_patch_copy(r.w.agent, l.record);
  ASSERT_NE(copy, nullptr);
  EXPECT_NE(copy, s.u->bytes);
  EXPECT_EQ(copy[l.add], static_cast<uint8_t>(GLECMA_OP_Break));
  EXPECT_NE(s.u->bytes[l.add], static_cast<uint8_t>(GLECMA_OP_Break));
  const std::string dump = dump_of(s.u);  // the dump, as `locate` and serialization, shows the shared stream

  Tool tool;
  install_tool(r, tool);
  uint64_t breaks_seen_at_pause = 0;
  tool.on_poll = [&](GLECMA_PollKindTaken kind) {
    if (kind != GLECMA_POLLED_BREAK) {
      return false;
    }
    breaks_seen_at_pause++;
    EXPECT_EQ(hash_of(s.u), before) << "during";
    EXPECT_EQ(dump_of(s.u), dump);
    return true;
  };
  uint64_t pauses = run_record(r, l.record);
  EXPECT_EQ(pauses, 10u);
  EXPECT_EQ(breaks_seen_at_pause, 10u);
  EXPECT_EQ(r.stats().polls[GLECMA_POLLED_BREAK], 10u);
  EXPECT_EQ(glecma_number_value(r.result()), expected);
  EXPECT_EQ(r.stats().fuel_charged, expected_fuel);
  EXPECT_EQ(hash_of(s.u), before);
  // The poll identity of a Break poll is the offset of the patched instruction.
  size_t at_add = 0;
  for (const auto & id : tool.seen) {
    at_add += id.offset == l.add ? 1u : 0u;
  }
  EXPECT_GE(at_add, 10u);

  ASSERT_EQ(glecma_patch_clear(r.w.agent, l.record, l.add, GLECMA_PATCH_BREAK, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_patch_copy(r.w.agent, l.record), nullptr) << "removing the last patch frees the copy";
  EXPECT_EQ(glecma_patch_count(r.w.agent, l.record), 0u);
  EXPECT_EQ(hash_of(s.u), before);
  EXPECT_EQ(glecma_patch_clear(r.w.agent, l.record, l.add, GLECMA_PATCH_BREAK, nullptr), GLECMA_ERR_INVALID);
}

// Two contexts run one unit: a patch in the first is not executed by the second.
TEST(Seams, APatchInOneContextIsNotExecutedByAnother) {
  Asm s;
  Rig first, second;
  s.auto_position = true;
  LoopUnit l = make_loop(first, s, 10);
  GLECMA_Handle second_record = second.bind(s.u);
  const uint64_t before = hash_of(s.u);
  ASSERT_EQ(glecma_patch_set(first.w.agent, l.record, l.add, GLECMA_PATCH_BREAK, nullptr), GLECMA_OK);
  Tool a, b;
  install_tool(first, a);
  install_tool(second, b);
  a.on_poll = [](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BREAK; };
  b.on_poll = [](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BREAK; };
  EXPECT_EQ(run_record(first, l.record), 10u);
  EXPECT_EQ(run_record(second, second_record), 0u);
  EXPECT_EQ(second.stats().polls[GLECMA_POLLED_BREAK], 0u);
  EXPECT_EQ(glecma_number_value(second.result()), 45.0);
  EXPECT_EQ(glecma_patch_copy(second.w.agent, second_record), nullptr);
  EXPECT_EQ(hash_of(s.u), before);
}

// A unit bound in two realms of one context has one copy, however many records hold it.
TEST(Seams, AUnitBoundInTwoRealmsOfOneContextHasOneCopy) {
  Rig r;
  Asm s;
  LoopUnit l = make_loop(r, s, 3);
  GLECMA_Handle other_realm = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_create(r.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &other_realm, nullptr), GLECMA_OK);
  GLECMA_Handle other = r.bind(s.u, other_realm);
  ASSERT_EQ(glecma_patch_set(r.w.agent, l.record, l.add, GLECMA_PATCH_BREAK, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_patch_copy(r.w.agent, other), glecma_patch_copy(r.w.agent, l.record));
  EXPECT_NE(glecma_patch_copy(r.w.agent, other), nullptr);
  Tool t;
  install_tool(r, t);
  t.on_poll = [](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BREAK; };
  EXPECT_EQ(run_record(r, other), 3u) << "the record of the other realm runs the one copy";
}

// A patch armed at a stop takes effect in an activation that is already on the stack.
TEST(Seams, APatchArmedAtAStopTakesEffectInALiveActivation) {
  Rig r;
  Asm s;
  LoopUnit l = make_loop(r, s, 10);
  Tool t;
  install_tool(r, t);
  bool armed = false;
  t.on_poll = [&](GLECMA_PollKindTaken k) {
    if (!armed && k == GLECMA_POLLED_BACKEDGE && r.stats().polls[GLECMA_POLLED_BACKEDGE] == 4) {
      return true;  // stop at the fourth back edge
    }
    return k == GLECMA_POLLED_BREAK;
  };
  uint64_t breaks = 0;
  t.on_poll = [&, inner = t.on_poll](GLECMA_PollKindTaken k) {
    if (k == GLECMA_POLLED_BREAK) {
      breaks++;
    }
    return inner(k);
  };
  run_record(r, l.record, [&] {
    if (!armed) {
      armed = true;
      ASSERT_EQ(glecma_patch_set(r.w.agent, l.record, l.add, GLECMA_PATCH_BREAK, nullptr), GLECMA_OK);
    }
  });
  EXPECT_EQ(breaks, 6u) << "iterations 5 to 10 reach the patched Add: the stop is at the fourth back edge";
  EXPECT_EQ(glecma_number_value(r.result()), 45.0);
}

// The Debugger instruction is a no-op until a break patch is armed on it.
TEST(Seams, TheDebuggerInstructionIsANoOpUntilABreakPatchIsArmedOnIt) {
  Rig r;
  Asm s;
  s.auto_position = false;
  s.emit(GLECMA_OP_Entry);
  uint32_t dbg = s.emit(GLECMA_OP_Debugger);
  s.emit(GLECMA_OP_LoadInt, {0, 9});
  s.emit(GLECMA_OP_Return, {0});
  s.position(0, 1, 0);
  s.position(dbg, 2, 0, GLECMA_LOCATION_DEBUGGER);
  GLECMA_Handle record = r.install(s);
  Tool t;
  install_tool(r, t);
  t.on_poll = [](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BREAK; };
  EXPECT_EQ(run_record(r, record), 0u);
  EXPECT_EQ(glecma_number_value(r.result()), 9.0);
  ASSERT_EQ(glecma_patch_set(r.w.agent, record, dbg, GLECMA_PATCH_BREAK, nullptr), GLECMA_OK);
  EXPECT_EQ(run_record(r, record), 1u);
  EXPECT_EQ(glecma_number_value(r.result()), 9.0);
}

// A probe patch performs the tool's action and never stops; the answer and fuel are the unpatched run's.
TEST(Seams, AProbePatchCountsAndNeverStops) {
  Rig r;
  Asm s;
  LoopUnit l = make_loop(r, s, 10);
  ASSERT_EQ(glecma_patch_set(r.w.agent, l.record, l.add, GLECMA_PATCH_PROBE, nullptr), GLECMA_OK);
  Tool t;
  install_tool(r, t);
  t.on_poll = [](GLECMA_PollKindTaken) { return false; };
  EXPECT_EQ(run_record(r, l.record), 0u);
  EXPECT_EQ(glecma_patch_probe_hits(r.w.agent, l.record, l.add), 10u);
  EXPECT_EQ(r.stats().polls[GLECMA_POLLED_BREAK], 0u);
  EXPECT_EQ(glecma_number_value(r.result()), 45.0);
  // A site may hold both kinds; clearing one leaves the other.
  ASSERT_EQ(glecma_patch_set(r.w.agent, l.record, l.add, GLECMA_PATCH_BREAK, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_patch_clear(r.w.agent, l.record, l.add, GLECMA_PATCH_BREAK, nullptr), GLECMA_OK);
  EXPECT_NE(glecma_patch_copy(r.w.agent, l.record), nullptr);
  ASSERT_EQ(glecma_patch_clear(r.w.agent, l.record, l.add, GLECMA_PATCH_PROBE, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_patch_copy(r.w.agent, l.record), nullptr);
}

// An offset that starts no instruction is refused, and a record with no unit.
TEST(Seams, APatchNeedsAnInstructionStart) {
  Rig r;
  Asm s;
  LoopUnit l = make_loop(r, s, 3);
  GLECMA_Failure failure{};
  failure.size = sizeof(failure);
  EXPECT_EQ(glecma_patch_set(r.w.agent, l.record, l.add + 1, GLECMA_PATCH_BREAK, &failure), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_patch_set(r.w.agent, l.record, s.u->code_size, GLECMA_PATCH_BREAK, &failure), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_patch_count(r.w.agent, l.record), 0u);
  EXPECT_EQ(glecma_patch_copy(r.w.agent, l.record), nullptr);
}

// ---- The dispatch mode ---------------------------------------------------------------------------------------------

// The instrumented dispatch with each action alone and both together gives the normal dispatch's result, fuel and
// instruction count; the step poll comes at each breakable location and the count at each marked block leader, and
// only the armed actions act.
TEST(Seams, TheInstrumentedDispatchGivesTheNormalResultAndFuelWithEachActionAlone) {
  Rig normal;
  Asm sn;
  LoopUnit ln = make_loop(normal, sn, 10, true);
  run_record(normal, ln.record);
  const GLECMA_InterpStats base = normal.stats();
  ASSERT_EQ(glecma_number_value(normal.result()), 45.0);
  ASSERT_EQ(base.polls[GLECMA_POLLED_STEP], 0u);

  struct Case {
    uint32_t actions;
    uint64_t steps, head, ret, entry;
  };
  // Breakable: the first statement, the loop test eleven times, the statement in the body ten, the return.
  const Case cases[] = {{GLECMA_ACTION_STEP_POLL, 23, 0, 0, 0},
      {GLECMA_ACTION_COUNT, 0, 11, 1, 1},
      {GLECMA_ACTION_STEP_POLL | GLECMA_ACTION_COUNT, 23, 11, 1, 1}};
  for (const Case & c : cases) {
    Rig r;
    Asm s;
    LoopUnit l = make_loop(r, s, 10, true);
    ASSERT_EQ(glecma_dispatch_set_actions(r.w.agent, c.actions, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_dispatch_actions(r.w.agent), c.actions);
    run_record(r, l.record);
    const GLECMA_InterpStats st = r.stats();
    EXPECT_EQ(glecma_number_value(r.result()), 45.0) << c.actions;
    EXPECT_EQ(st.fuel_charged, base.fuel_charged) << c.actions;
    EXPECT_EQ(st.instructions, base.instructions) << c.actions;
    EXPECT_EQ(st.polls[GLECMA_POLLED_STEP], c.steps) << c.actions;
    EXPECT_EQ(st.polls[GLECMA_POLLED_ENTRY], base.polls[GLECMA_POLLED_ENTRY]);
    EXPECT_EQ(st.polls[GLECMA_POLLED_BACKEDGE], base.polls[GLECMA_POLLED_BACKEDGE]);
    GLECMA_UnitRecordView view;
    ASSERT_EQ(glecma_unit_record_view(r.w.agent, l.record, &view), GLECMA_OK);
    EXPECT_EQ(glecma_dispatch_block_count(r.w.agent, view.number, l.head), c.head) << c.actions;
    EXPECT_EQ(glecma_dispatch_block_count(r.w.agent, view.number, l.ret), c.ret) << c.actions;
    EXPECT_EQ(glecma_dispatch_block_count(r.w.agent, view.number, 0), c.entry) << c.actions;
    EXPECT_EQ(glecma_dispatch_block_count(r.w.agent, view.number, l.add), 0u) << "not a leader";
  }
}

// The mode is selected between instructions: at a stop, and from inside a poll that does not stop, and back.
TEST(Seams, TheDispatchModeSwitchesBetweenInstructionsAndBack) {
  for (bool at_stop : {true, false}) {
    Rig r;
    Asm s;
    LoopUnit l = make_loop(r, s, 10, true);
    Tool t;
    install_tool(r, t);
    uint64_t backedges = 0;
    t.on_poll = [&](GLECMA_PollKindTaken k) {
      if (k != GLECMA_POLLED_BACKEDGE) {
        return false;
      }
      backedges++;
      if (backedges == 5) {
        if (!at_stop) {
          EXPECT_EQ(glecma_dispatch_set_actions(r.w.agent, GLECMA_ACTION_STEP_POLL, nullptr), GLECMA_OK);
        }
        return at_stop;
      }
      if (backedges == 8 && !at_stop) {
        EXPECT_EQ(glecma_dispatch_set_actions(r.w.agent, 0, nullptr), GLECMA_OK);
      }
      return backedges == 8 && at_stop;
    };
    uint64_t stops = 0;
    run_record(r, l.record, [&] {
      stops++;
      EXPECT_EQ(glecma_dispatch_set_actions(r.w.agent, stops == 1 ? GLECMA_ACTION_STEP_POLL : 0, nullptr), GLECMA_OK);
    });
    EXPECT_EQ(glecma_number_value(r.result()), 45.0);
    // From the fifth back edge to the eighth: the loop test and the body of iterations six, seven and eight.
    EXPECT_EQ(r.stats().polls[GLECMA_POLLED_STEP], 3u + 3u) << (at_stop ? "at a stop" : "in a poll");
  }
}

// A step poll is a poll: a tool that stops at it pauses the run there, the arrival is not polled twice on resume and
// the run's answer does not change.
TEST(Seams, AStepPollStopsAtTheBreakableLocationAndResumesPastIt) {
  Rig r;
  Asm s;
  LoopUnit l = make_loop(r, s, 4, true);
  ASSERT_EQ(glecma_dispatch_set_actions(r.w.agent, GLECMA_ACTION_STEP_POLL, nullptr), GLECMA_OK);
  Tool t;
  install_tool(r, t);
  std::vector<uint32_t> stopped_at;
  t.on_poll = [&](GLECMA_PollKindTaken k) {
    return k == GLECMA_POLLED_STEP;
  };
  uint64_t stops = run_record(r, l.record, [&] {
    GRCORE_Stack * stack = grcore_context_stack(r.w.ctx);
    GLECMA_PollIdentity id{};
    ASSERT_TRUE(glecma_frame_poll_identity(stack, grcore_stack_top(stack), &id));
    stopped_at.push_back(id.offset);
  });
  EXPECT_EQ(glecma_number_value(r.result()), 6.0);
  EXPECT_EQ(stops, 1u + 5u + 4u + 1u);
  EXPECT_EQ(r.stats().polls[GLECMA_POLLED_STEP], stops);
  EXPECT_EQ(stopped_at.front(), l.load0);
  EXPECT_EQ(stopped_at.back(), l.ret);
}

// ---- Privileged units ------------------------------------------------------------------------------------------------

// A break patch in a privileged unit is refused; every instruction start of a built-in unit takes a probe patch, in a
// copy, with the shared stream unchanged, and the probe is counted and never stops.
TEST(Seams, AProbePatchGoesAtEveryInstructionOfAPrivilegedUnitAndABreakPatchIsRefused) {
  PrivRig r;
  Asm s;
  s.auto_position = true;
  std::vector<uint32_t> starts;
  starts.push_back(s.emit(GLECMA_OP_Entry));
  starts.push_back(s.emit(GLECMA_OP_LoadInt, {0, 20}));
  starts.push_back(s.emit(GLECMA_OP_AddImm, {1, 0, 22, fb(s, GLECMA_SITE_ARITHMETIC)}));
  starts.push_back(s.emit(GLECMA_OP_Return, {1}));
  GLECMA_Handle record = r.install(s);
  const uint64_t before = hash_of(s.u);
  GLECMA_Failure failure{};
  failure.size = sizeof(failure);
  for (uint32_t at : starts) {
    EXPECT_EQ(glecma_patch_set(r.w.agent, record, at, GLECMA_PATCH_BREAK, &failure), GLECMA_ERR_INVALID) << at;
  }
  EXPECT_EQ(glecma_patch_copy(r.w.agent, record), nullptr) << "a refused patch makes no copy";
  for (uint32_t at : starts) {
    ASSERT_EQ(glecma_patch_set(r.w.agent, record, at, GLECMA_PATCH_PROBE, nullptr), GLECMA_OK) << at;
  }
  EXPECT_EQ(glecma_patch_count(r.w.agent, record), starts.size());
  EXPECT_EQ(hash_of(s.u), before);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome), GRCORE_OK);
  EXPECT_EQ(outcome, GRCORE_OUTCOME_FINISHED);
  EXPECT_EQ(glecma_number_value(r.result()), 42.0);
  for (uint32_t at : starts) {
    EXPECT_EQ(glecma_patch_probe_hits(r.w.agent, record, at), 1u) << at;
  }
  for (uint32_t at : starts) {
    ASSERT_EQ(glecma_patch_clear(r.w.agent, record, at, GLECMA_PATCH_PROBE, nullptr), GLECMA_OK);
  }
  EXPECT_EQ(glecma_patch_copy(r.w.agent, record), nullptr);
  EXPECT_EQ(hash_of(s.u), before);
}

// ---- Replacing a unit, and exact restart ---------------------------------------------------------------------------

// A function `f(a)` of one parameter whose body overwrites it (when `writes`) and loops three times, so that it can be
// stopped inside; it answers `a + 100` (or `a` when it writes nothing).
GLECMA_Handle make_function(Rig & r, uint32_t ordinal, bool writes, int64_t add, GLECMA_Unit ** unit_out = nullptr,
    int64_t loops = 3) {
  GLECMA_Agent * a = r.w.agent;
  static std::vector<std::unique_ptr<Asm>> keep;
  keep.push_back(std::make_unique<Asm>());
  Asm & f = *keep.back();
  f.u->ordinal = ordinal;
  f.u->param_count = 1;
  f.auto_position = true;
  f.emit(GLECMA_OP_Entry);
  if (writes) {
    f.emit(GLECMA_OP_AddImm, {0, 0, add, fb(f, GLECMA_SITE_ARITHMETIC)});
  }
  f.emit(GLECMA_OP_LoadInt, {1, 0});
  int head = f.label(), done = f.label();
  f.bind(head);
  f.emit(GLECMA_OP_LessThanImm, {2, 1, loops, fb(f, GLECMA_SITE_COMPARISON)});
  f.emit(GLECMA_OP_JumpIfFalse, {2, fb(f, GLECMA_SITE_BRANCH), done});
  f.emit(GLECMA_OP_AddImm, {1, 1, 1, fb(f, GLECMA_SITE_ARITHMETIC)});
  f.emit(GLECMA_OP_JumpLoop, {head});
  f.bind(done);
  f.emit(GLECMA_OP_Return, {0});
  if (writes) {
    f.u->written_params = static_cast<uint32_t *>(glecma_unit_alloc(f.u, 1, sizeof(uint32_t)));
    f.u->written_params[0] = 0;
    f.u->written_param_count = 1;
  }
  GLECMA_Handle record = r.install(f);
  if (unit_out != nullptr) {
    *unit_out = f.u;
  }
  Identity id{};
  std::memcpy(id.data(), f.u->identity, id.size());
  GLECMA_Handle evaluation = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_evaluation_new(a, r.realm, id.data(), &evaluation, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_script_function_new(a, evaluation, ordinal, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
  (void)record;
  return fn;
}

// A script that calls the function with 5 (this is the function) `calls` times and answers the sum.
GLECMA_Handle make_caller(Rig & r, uint32_t calls) {
  Asm * s = new Asm();
  static std::vector<std::unique_ptr<Asm>> keep;
  keep.emplace_back(s);
  s->emit(GLECMA_OP_Entry);
  s->emit(GLECMA_OP_LoadThis, {1});
  s->emit(GLECMA_OP_LoadInt, {4, 0});
  for (uint32_t i = 0; i < calls; i++) {
    s->emit(GLECMA_OP_LoadInt, {2, 5});
    s->emit(GLECMA_OP_Call, {3, 1, 2, 1, fb(*s, GLECMA_SITE_CALL)});
    s->emit(GLECMA_OP_Add, {4, 4, 3, fb(*s, GLECMA_SITE_ARITHMETIC)});
  }
  s->emit(GLECMA_OP_Return, {4});
  s->u->ordinal = 90;
  return r.install(*s);
}

// The frame on top of the stack of a paused context.
GRCORE_FrameRef top_frame(Rig & r) {
  return grcore_stack_top(grcore_context_stack(r.w.ctx));
}

// Exact restart: while the attached push path is selected, a function that may write its parameters has its arguments
// copied to the side stack, and a restart after the body overwrote them re-enters with the originals and gives the
// result of a fresh call. A frame pushed before the attach reports not restartable.
TEST(Seams, ARestartWithTheAttachedPushPathReentersWithTheOriginalArguments) {
  Rig r;
  GLECMA_Handle f = make_function(r, 1, true, 100);
  GLECMA_Handle caller = make_caller(r, 1);
  ASSERT_EQ(glecma_sidestack_attach(r.w.agent, 1024, nullptr), GLECMA_OK);
  Tool t;
  install_tool(r, t);
  uint64_t backedges = 0;
  bool restarted = false;
  t.on_poll = [&](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BACKEDGE && ++backedges == 2; };
  run_record(r, caller, [&] {
    ASSERT_FALSE(restarted);
    GRCORE_Stack * stack = grcore_context_stack(r.w.ctx);
    ASSERT_EQ(grcore_stack_frame_count(stack), 2u);
    uint64_t slot0 = 0;
    ASSERT_EQ(grcore_stack_slot_get(stack, top_frame(r), GLECMA_FRAME_HEADER_SLOTS, &slot0), GRCORE_OK);
    EXPECT_EQ(glecma_number_value(static_cast<GLECMA_Value>(slot0)), 105.0) << "the body has overwritten the argument";
    EXPECT_EQ(glecma_interp_restartable(r.w.agent, top_frame(r)), GLECMA_RESTART_OK);
    ASSERT_EQ(glecma_interp_restart(r.w.agent, top_frame(r), nullptr), GLECMA_OK);
    restarted = true;
  }, f);
  EXPECT_TRUE(restarted);
  EXPECT_EQ(glecma_number_value(r.result()), 105.0) << "a fresh call's result, not the 205 a re-run of the changed slot gives";
  EXPECT_EQ(glecma_sidestack_copies(r.w.agent), 1u);
  EXPECT_EQ(glecma_sidestack_bytes(r.w.agent), 0u) << "the frame is gone and so is its copy";
}

TEST(Seams, AFramePushedBeforeTheAttachReportsNotRestartable) {
  Rig r;
  GLECMA_Handle f = make_function(r, 1, true, 100);
  GLECMA_Handle caller = make_caller(r, 1);
  Tool t;
  install_tool(r, t);
  uint64_t backedges = 0;
  t.on_poll = [&](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BACKEDGE && ++backedges == 1; };
  uint64_t stops = run_record(r, caller, [&] {
    EXPECT_EQ(glecma_interp_restartable(r.w.agent, top_frame(r)), GLECMA_RESTART_NO_COPY);
    ASSERT_EQ(glecma_sidestack_attach(r.w.agent, 1024, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_interp_restartable(r.w.agent, top_frame(r)), GLECMA_RESTART_NO_COPY) << "pushed before the attach";
    GLECMA_Failure failure{};
    failure.size = sizeof(failure);
    EXPECT_EQ(glecma_interp_restart(r.w.agent, top_frame(r), &failure), GLECMA_ERR_INVALID);
  }, f);
  EXPECT_EQ(stops, 1u);
  EXPECT_EQ(glecma_number_value(r.result()), 105.0);
  EXPECT_EQ(glecma_sidestack_copies(r.w.agent), 0u);
}

// A function that writes none of its parameters restarts with them in place, with nothing copied and the push path
// detached.
TEST(Seams, AFunctionThatWritesNoParameterRestartsWithTheArgumentsInPlace) {
  Rig r;
  GLECMA_Handle f = make_function(r, 1, false, 0);
  GLECMA_Handle caller = make_caller(r, 1);
  Tool t;
  install_tool(r, t);
  uint64_t backedges = 0;
  t.on_poll = [&](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BACKEDGE && ++backedges == 2; };
  bool restarted = false;
  run_record(r, caller, [&] {
    EXPECT_EQ(glecma_interp_restartable(r.w.agent, top_frame(r)), GLECMA_RESTART_OK);
    ASSERT_EQ(glecma_interp_restart(r.w.agent, top_frame(r), nullptr), GLECMA_OK);
    restarted = true;
  }, f);
  EXPECT_TRUE(restarted);
  EXPECT_EQ(glecma_number_value(r.result()), 5.0);
  EXPECT_FALSE(glecma_sidestack_attached(r.w.agent));
  EXPECT_EQ(glecma_sidestack_copies(r.w.agent), 0u);
}

// The side stack is charged to the debugger's budget: a copy it refuses leaves a frame that reports not restartable,
// and the call itself is made; the frame's size and the depth the guest stack reaches are the same attached and
// detached.
TEST(Seams, TheSideStackIsChargedToTheDebuggersBudgetAndNotToTheGuestStack) {
  Rig r;
  GLECMA_Handle f = make_function(r, 1, true, 100);
  GLECMA_Handle caller = make_caller(r, 1);
  ASSERT_EQ(glecma_sidestack_attach(r.w.agent, 0, nullptr), GLECMA_OK);
  Tool t;
  install_tool(r, t);
  uint64_t backedges = 0;
  t.on_poll = [&](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BACKEDGE && ++backedges == 1; };
  uint64_t bytes_attached = 0;
  run_record(r, caller, [&] {
    EXPECT_EQ(glecma_interp_restartable(r.w.agent, top_frame(r)), GLECMA_RESTART_NO_COPY);
    bytes_attached = grcore_stack_bytes_used(grcore_context_stack(r.w.ctx));
  }, f);
  EXPECT_EQ(glecma_number_value(r.result()), 105.0);
  EXPECT_EQ(glecma_sidestack_refused(r.w.agent), 1u);
  EXPECT_EQ(glecma_sidestack_copies(r.w.agent), 0u);

  Rig d;
  GLECMA_Handle fd = make_function(d, 1, true, 100);
  GLECMA_Handle caller_d = make_caller(d, 1);
  Tool td;
  install_tool(d, td);
  backedges = 0;
  uint64_t bytes_detached = 0;
  td.on_poll = [&](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BACKEDGE && ++backedges == 1; };
  run_record(d, caller_d, [&] { bytes_detached = grcore_stack_bytes_used(grcore_context_stack(d.w.ctx)); }, fd);
  EXPECT_EQ(bytes_attached, bytes_detached);
  EXPECT_EQ(d.stats().fuel_charged, r.stats().fuel_charged) << "detached or attached, the fuel is the same";
}

// A frame that is not the top one is restarted by dropping the frames above it; the frames above must be script frames.
TEST(Seams, ARestartDropsTheFramesAboveTheOneRestarted) {
  Rig r;
  GLECMA_Handle f = make_function(r, 1, true, 100);
  GLECMA_Handle caller = make_caller(r, 2);
  ASSERT_EQ(glecma_sidestack_attach(r.w.agent, 1024, nullptr), GLECMA_OK);
  Tool t;
  install_tool(r, t);
  uint64_t backedges = 0;
  t.on_poll = [&](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BACKEDGE && ++backedges == 2; };
  bool restarted = false;
  run_record(r, caller, [&] {
    GRCORE_Stack * stack = grcore_context_stack(r.w.ctx);
    GRCORE_FrameRef bottom = grcore_stack_caller(stack, top_frame(r));
    EXPECT_EQ(glecma_interp_restartable(r.w.agent, bottom), GLECMA_RESTART_OK) << "the script writes no parameter";
    ASSERT_EQ(glecma_interp_restart(r.w.agent, bottom, nullptr), GLECMA_OK);
    EXPECT_EQ(grcore_stack_frame_count(stack), 1u);
    restarted = true;
  }, f);
  EXPECT_TRUE(restarted);
  EXPECT_EQ(glecma_number_value(r.result()), 210.0) << "the script ran again from its start: 105 + 105";
}

// A frame of a function that has been replaced under it finishes on the unit it started with; a new call runs the
// new unit; the old unit lives while a frame holds it and is released with its last counted reference. No function
// object is visited. Under collection torture and a moving stack too.
TEST(Seams, AReplacedUnitFinishesItsLiveFrameAndNewCallsRunTheNewUnit) {
  for (int torture : {0, 1}) {
    WorldConfig c;
    if (torture != 0) {
      c.torture = 1;
      c.relocate = 1;
      c.mark_torture = 1;
    }
    Rig r(c);
    GLECMA_Unit * v1 = nullptr;
    GLECMA_Unit * v2 = nullptr;
    GLECMA_Handle f = make_function(r, 1, true, 100, &v1);
    GLECMA_Handle caller = make_caller(r, 2);
    Tool t;
    install_tool(r, t);
    uint64_t backedges = 0;
    t.on_poll = [&](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BACKEDGE && ++backedges == 1; };
    bool replaced = false;
    run_record(r, caller, [&] {
      EXPECT_GT(glecma_unit_refcount(v1), 1u) << "the live frame holds the unit";
      const size_t with_frame = glecma_unit_refcount(v1);
      (void)make_function(r, 1, true, 200, &v2);  // binds the same record and installs the new unit in it
      GLECMA_UnitRecordView view;
      GLECMA_Handle record = GLECMA_NO_HANDLE;
      bool found = false;
      ASSERT_EQ(glecma_unit_record_find(r.w.agent, r.realm, v1->identity, v1->ordinal, &record, &found, nullptr), GLECMA_OK);
      ASSERT_TRUE(found);
      ASSERT_EQ(glecma_unit_record_view(r.w.agent, record, &view), GLECMA_OK);
      EXPECT_EQ(view.unit, v2);
      EXPECT_EQ(glecma_unit_refcount(v1), with_frame - 1u) << "the record let go of it, the frame did not";
      replaced = true;
    }, f);
    ASSERT_TRUE(replaced);
    EXPECT_EQ(glecma_number_value(r.result()), 105.0 + 205.0) << "the first call finished on the old unit, the second ran the new";
    EXPECT_EQ(glecma_unit_refcount(v1), 1u) << "only its owner holds the old unit once the frame is gone";
  }
}

// An opaque host frame (a nested activation) makes every frame below it report not restartable; the frames above it,
// and a frame below a boundary frame or a built-in unit's frame, are not refused for that reason.
GLECMA_Handle g_target = GLECMA_NO_HANDLE;

GLECMA_Result opaque_reenterer(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Handle args = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_slots_new(agent, 1, &args, failure);
  if (s == GLECMA_OK) {
    s = glecma_slots_set(agent, args, 0, glecma_number(5));
  }
  if (s != GLECMA_OK) {
    return s;
  }
  GLECMA_Outcome inner = GLECMA_OUTCOME_INIT;
  char lo[16];
  s = glecma_interp_reenter(agent, g_target, GLECMA_NO_HANDLE, args, lo, lo + sizeof(lo), &inner, failure);
  if (s != GLECMA_OK) {
    return s;
  }
  *out = inner;
  return GLECMA_OK;
}

TEST(Seams, AFrameBelowAnOpaqueHostFrameReportsNotRestartable) {
  Rig r;
  g_target = make_function(r, 1, false, 0);
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "opaque", opaque_reenterer};
  GLECMA_Handle native = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(r.w.agent, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  Tool t;
  install_tool(r, t);
  std::vector<GLECMA_RestartAnswer> bottom, top;
  t.on_poll = [&](GLECMA_PollKindTaken) {
    GRCORE_Stack * stack = grcore_context_stack(r.w.ctx);
    if (grcore_stack_frame_count(stack) == 2u) {
      top.push_back(glecma_interp_restartable(r.w.agent, grcore_stack_top(stack)));
      bottom.push_back(glecma_interp_restartable(r.w.agent, grcore_stack_caller(stack, grcore_stack_top(stack))));
    }
    return false;
  };
  EXPECT_EQ(run_record(r, record, nullptr, native), 0u);
  EXPECT_EQ(glecma_number_value(r.result()), 5.0);
  ASSERT_FALSE(bottom.empty());
  for (auto a : bottom) {
    EXPECT_EQ(a, GLECMA_RESTART_BELOW_OPAQUE_HOST);
  }
  for (auto a : top) {
    EXPECT_EQ(a, GLECMA_RESTART_OK) << "the callee the opaque frame called is above it";
  }
}

// ---- Compiled code ---------------------------------------------------------------------------------------------------

namespace {

// Compiles scripts eagerly (the nested units are then in the script unit's constants) and runs them in one realm.
struct Js {
  Rig r;
  std::vector<GLECMA_Unit *> units;

  Js() : Js(WorldConfig()) {}
  explicit Js(const WorldConfig & c) : r(c) {
    EXPECT_EQ(glecma_realm_set_current(r.w.agent, r.realm, nullptr), GLECMA_OK);
  }
  ~Js() {
    for (auto * u : units) {
      glecma_unit_release(u);
    }
  }

  GLECMA_Unit * Compile(const std::string & source) {
    Parsed p = Parse(source, false);
    EXPECT_EQ(p.result, GLECMA_OK) << source;
    GLECMA_Unit * unit = nullptr;
    GLECMA_Failure failure = {};
    failure.size = sizeof(failure);
    EXPECT_EQ(glecma_test_compile_eager(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK) << source;
    units.push_back(unit);
    return unit;
  }

  // The first nested unit of `u` (a function the script declares), or null.
  static GLECMA_Unit * Nested(const GLECMA_Unit * u, uint32_t which = 0) {
    for (uint32_t i = 0; i < u->constant_count; i++) {
      if (u->constants[i].type == GLECMA_CONSTANT_UNIT && which-- == 0) {
        return u->constants[i].u.unit;
      }
    }
    return nullptr;
  }

  double Run(GLECMA_Unit * unit) {
    GLECMA_Handle record = r.bind(unit);
    run_record(r, record);
    return glecma_number_value(r.result());
  }
};

}  // namespace

// The compiler records which parameters a function's body may write, in ascending order: the restart description. A
// body that reaches its parameters through an arguments object, direct eval or `with` may write any.
TEST(Seams, TheCompilerRecordsWhichParametersTheBodyMayWrite) {
  struct Case {
    const char * source;
    std::vector<uint32_t> written;
  };
  const Case cases[] = {
      {"function f(a, b, c) { return a + b + c; }", {}},
      {"function f(a, b, c) { b = 1; return a + b + c; }", {1}},
      {"function f(a, b, c) { c++; a += 1; return a + c; }", {0, 2}},
      {"function f(a, b) { for (a of [1]) {} return a + b; }", {0}},
      {"function f(a, b) { return arguments.length + a; }", {0, 1}},
      {"function f(a, b) { return eval('a'); }", {0, 1}},
      {"function f(a, b) { with (a) { return b; } }", {}},  // names under `with` are bindings of the environment
      {"function f(a, ...rest) { return a; }", {0, 1}},
      {"function f(a) { return () => { a = 2; }; }", {}},  // the closure's write goes to the environment
  };
  for (const Case & c : cases) {
    Js js;
    GLECMA_Unit * script = js.Compile(c.source);
    GLECMA_Unit * f = Js::Nested(script);
    ASSERT_NE(f, nullptr) << c.source;
    std::vector<uint32_t> got(f->written_params, f->written_params + f->written_param_count);
    EXPECT_EQ(got, c.written) << c.source;
  }
}

// A generator suspended on the old unit finishes on it after the unit is replaced; a new generator runs the new.
TEST(Seams, AReplacedUnitFinishesItsSuspendedGeneratorAndNewCallsRunTheNewUnit) {
  for (int torture : {0, 1}) {
    WorldConfig c;
    if (torture != 0) {
      c.torture = 1;
      c.relocate = 1;
      c.mark_torture = 1;
    }
    Js js(c);
    GLECMA_Unit * a = js.Compile("function* g(a) { var x = yield a; return x + 10; } var gen = g(1); gen.next(); 0");
    GLECMA_Unit * old_g = Js::Nested(a);
    ASSERT_NE(old_g, nullptr);
    EXPECT_EQ(js.Run(a), 0.0);
    GLECMA_Unit * b = js.Compile("function* g(a) { var x = yield a; return x + 20; } 0");
    GLECMA_Unit * new_g = Js::Nested(b);
    ASSERT_NE(new_g, nullptr);
    ASSERT_EQ(new_g->ordinal, old_g->ordinal);
    std::memcpy(new_g->identity, old_g->identity, GLECMA_IDENTITY_SIZE);  // the same function, edited
    GLECMA_Handle record = GLECMA_NO_HANDLE;
    bool found = false;
    ASSERT_EQ(glecma_unit_record_find(js.r.w.agent, js.r.realm, old_g->identity, old_g->ordinal, &record, &found, nullptr),
        GLECMA_OK);
    ASSERT_TRUE(found);
    const size_t while_suspended = glecma_unit_refcount(old_g);
    ASSERT_EQ(glecma_unit_record_install(js.r.w.agent, record, new_g, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_unit_refcount(old_g), while_suspended - 1u) << "the record let go; the suspended frame still holds it";
    GLECMA_Unit * run = js.Compile(
        "var first = gen.next(5).value; var h = g(1); h.next(); first * 1000 + h.next(7).value");
    EXPECT_EQ(js.Run(run), 15.0 * 1000 + 27.0) << "the old generator finished on the old unit, the new one on the new";
    EXPECT_EQ(glecma_unit_refcount(old_g), while_suspended - 2u) << "the finished generator let go of the old unit";
  }
}

// The frame of a generator is not restartable (its progress lives in the object it belongs to, so a restart would not
// give the result of a fresh call), and an async function's has a suspended-frame cell only once it has suspended; an
// ordinary function's frame, and an async function's before its first await, are restartable.
TEST(Seams, AFrameOfAGeneratorReportsNotRestartableAndAnAsyncFunctionsOnlyOnceItHasSuspended) {
  Js js;
  GLECMA_Unit * u = js.Compile(
      "function plain(a) { var s = 0; for (var i = 0; i < 3; i++) s += a; return s; }\n"
      "function* g(a) { var s = 0; for (var i = 0; i < 3; i++) { s += a; } yield s; }\n"
      "var it = g(1); it.next(); it.next();\n"
      "async function af(a) { var s = 0; for (var i = 0; i < 3; i++) { s += a; } await s; for (var j = 0; j < 3; j++) { s += a; } }\n"
      "af(1); plain(1)");
  Tool t;
  install_tool(js.r, t);
  size_t coroutine = 0, ok = 0, other = 0;
  t.on_poll = [&](GLECMA_PollKindTaken k) {
    if (k != GLECMA_POLLED_BACKEDGE) {
      return false;
    }
    GRCORE_Stack * stack = grcore_context_stack(js.r.w.ctx);
    GLECMA_RestartAnswer a = glecma_interp_restartable(js.r.w.agent, grcore_stack_top(stack));
    coroutine += a == GLECMA_RESTART_COROUTINE ? 1u : 0u;
    ok += a == GLECMA_RESTART_OK ? 1u : 0u;
    other += a != GLECMA_RESTART_OK && a != GLECMA_RESTART_COROUTINE ? 1u : 0u;
    return false;
  };
  js.Run(u);
  EXPECT_EQ(coroutine, 6u) << "three back edges in the generator, three in the async function after its await";
  EXPECT_EQ(ok, 6u) << "three in the async function before its await, three in the ordinary function: non-writers";
  EXPECT_EQ(other, 0u);
}

// ---- The descriptor's debugger calls --------------------------------------------------------------------------------

namespace {

struct Seen {
  uint64_t activation = 0;
  bool have_activation = false;
  size_t elided = 0;
  uint64_t function = 0;
  bool blackboxed = false;
  bool boundary = false;
  size_t depth = 0;
};

// Every frame of the paused context, innermost first, as a debugger reads them through runtime-core.
std::vector<Seen> walk_frames(Rig & r) {
  std::vector<Seen> seen;
  GRCORE_EngineId engine = 0;
  EXPECT_EQ(glecma_engine_find(r.w.ctx, &engine), GLECMA_OK);
  GRCORE_FrameWalk walk;
  EXPECT_EQ(grcore_frame_walk_begin(r.w.ctx, &walk), GRCORE_OK);
  GRCORE_AbstractFrame f;
  while (grcore_frame_walk_next(&walk, &f)) {
    Seen s;
    s.depth = f.depth;
    s.function = f.identity.function;
    s.have_activation = grcore_debug_logical_activation(&f, &s.activation) == GRCORE_OK;
    s.elided = grcore_debug_elided_frames(&f);
    s.blackboxed = grcore_debug_blackboxed(r.w.ctx, engine, f.identity.function);
    s.boundary = grcore_debug_evaluation_boundary(&f);
    seen.push_back(s);
  }
  return seen;
}

}  // namespace

TEST(Seams, TheDescriptorNamesTheDebuggerCallsItAnswersAndRefusesTheRest) {
  Rig r;
  const GRCORE_DebugInterface * d = glecma_engine_descriptor()->debug;
  ASSERT_NE(d, nullptr);
  EXPECT_TRUE(grcore_debug_interface_valid(d));
  EXPECT_TRUE(GRCORE_DEBUG_INTERFACE_HAS(d, evaluation_boundary));
  EXPECT_NE(d->logical_activation, nullptr);
  EXPECT_NE(d->elided_frames, nullptr);
  EXPECT_NE(d->blackboxed, nullptr);
  EXPECT_NE(d->evaluation_boundary, nullptr);
  EXPECT_NE(d->breakable_locations, nullptr);
  // What no debugger is built for is refused by runtime-core, not answered.
  EXPECT_EQ(d->evaluate, nullptr);
  EXPECT_EQ(d->set_variable, nullptr);
  EXPECT_EQ(d->restart_frame, nullptr);
  EXPECT_EQ(d->replace_source, nullptr);
  EXPECT_EQ(d->arm_break, nullptr);
  EXPECT_EQ(d->watch, nullptr);
}

// Every live frame has a logical activation of its own, a tool's blackbox request is read by function, and the
// frame a tool marked is the evaluation boundary and no other.
TEST(Seams, LogicalActivationBlackboxAndTheEvaluationBoundaryAreReadThroughTheDescriptor) {
  Rig r;
  GLECMA_Unit * unit = nullptr;
  GLECMA_Handle f = make_function(r, 1, false, 0, &unit);
  GLECMA_Handle caller = make_caller(r, 1);
  GLECMA_Handle record = GLECMA_NO_HANDLE;
  bool found = false;
  ASSERT_EQ(glecma_unit_record_find(r.w.agent, r.realm, unit->identity, unit->ordinal, &record, &found, nullptr), GLECMA_OK);
  ASSERT_TRUE(found);
  GLECMA_UnitRecordView view;
  ASSERT_EQ(glecma_unit_record_view(r.w.agent, record, &view), GLECMA_OK);
  ASSERT_EQ(glecma_debug_blackbox_set(r.w.agent, view.number, true, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_debug_evaluation_enter(r.w.agent, 1, nullptr), GLECMA_OK);
  Tool t;
  install_tool(r, t);
  uint64_t backedges = 0;
  std::vector<Seen> frames;
  t.on_poll = [&](GLECMA_PollKindTaken k) {
    if (k == GLECMA_POLLED_BACKEDGE && ++backedges == 1) {
      frames = walk_frames(r);
    }
    return false;
  };
  run_record(r, caller, nullptr, f);
  glecma_debug_evaluation_leave(r.w.agent);
  ASSERT_EQ(frames.size(), 2u);
  EXPECT_TRUE(frames[0].have_activation);
  EXPECT_TRUE(frames[1].have_activation);
  EXPECT_NE(frames[0].activation, frames[1].activation);
  EXPECT_TRUE(frames[0].blackboxed) << "the callee";
  EXPECT_FALSE(frames[1].blackboxed);
  EXPECT_TRUE(frames[0].boundary) << "the frame at index 1 was marked";
  EXPECT_FALSE(frames[1].boundary);
  EXPECT_EQ(frames[0].elided, 0u);
  ASSERT_EQ(glecma_debug_blackbox_set(r.w.agent, view.number, false, nullptr), GLECMA_OK);
  EXPECT_FALSE(glecma_debug_blackboxed(r.w.agent, view.number));
}

// A frame a proper tail call dropped is counted under the frame that replaced it.
TEST(Seams, TheDescriptorCountsTheFramesATailCallElided) {
  Js js;
  GLECMA_Unit * u = js.Compile(
      "'use strict';\nfunction g(n) { for (var i = 0; i < 2; i++) {} return n; }\n"
      "function f(n) { return g(n); }\nfunction h(n) { return f(n); }\nh(1)");
  Tool t;
  install_tool(js.r, t);
  size_t most = 0;
  t.on_poll = [&](GLECMA_PollKindTaken k) {
    if (k == GLECMA_POLLED_BACKEDGE) {
      for (const Seen & s : walk_frames(js.r)) {
        most = std::max(most, s.elided);
      }
    }
    return false;
  };
  EXPECT_EQ(js.Run(u), 1.0);
  EXPECT_EQ(most, 2u) << "h and f were both dropped from under g";
}

// Every resumption of one generator is one logical activation; another generator's is another.
TEST(Seams, EveryResumptionOfAGeneratorIsOneLogicalActivation) {
  Js js;
  GLECMA_Unit * u = js.Compile(
      "function* g() { for (var i = 0; i < 2; i++) {} yield 1; for (var j = 0; j < 2; j++) {} yield 2; }\n"
      "var a = g(); a.next(); a.next(); var b = g(); b.next(); 0");
  Tool t;
  install_tool(js.r, t);
  std::vector<uint64_t> ids;
  t.on_poll = [&](GLECMA_PollKindTaken k) {
    if (k == GLECMA_POLLED_BACKEDGE) {
      std::vector<Seen> frames = walk_frames(js.r);
      EXPECT_FALSE(frames.empty());
      EXPECT_TRUE(!frames.empty() && frames[0].have_activation);
      ids.push_back(frames.empty() ? 0 : frames[0].activation);
    }
    return false;
  };
  js.Run(u);
  ASSERT_EQ(ids.size(), 6u) << "two back edges on the first run of a, two on its second, two on b's first";
  EXPECT_EQ(ids[0], ids[1]);
  EXPECT_EQ(ids[0], ids[2]) << "the second resumption of a";
  EXPECT_EQ(ids[0], ids[3]);
  EXPECT_EQ(ids[4], ids[5]);
  EXPECT_NE(ids[0], ids[4]) << "b is another call";
}

// The breakable locations of a registered source: the rows the position table names, in the lines asked for, of the
// units bound in the realm.
TEST(Seams, TheBreakableLocationsOfARegisteredSourceAreItsPositionRows) {
  Js js;
  GLECMA_Unit * u = js.Compile("function f(a) {\n  var b = a + 1;\n  for (var i = 0; i < 1; i++) {}\n  return b;\n}\nf(1);\n");
  ASSERT_EQ(glecma_debug_source_add(js.r.w.agent, "main.js", u, nullptr), GLECMA_OK);
  Tool t;
  install_tool(js.r, t);
  bool asked = false;
  t.on_poll = [&](GLECMA_PollKindTaken k) {
    if (k != GLECMA_POLLED_BACKEDGE || asked) {
      return false;
    }
    asked = true;
    GRCORE_EngineId engine = 0;
    EXPECT_EQ(glecma_engine_find(js.r.w.ctx, &engine), GLECMA_OK);
    GRCORE_BreakLocation out[32];
    size_t count = 0;
    EXPECT_EQ(grcore_debug_breakable_locations(js.r.w.ctx, engine, "other.js", 1, 9, out, 32, &count), GRCORE_ERR_INVALID)
        << "a name no one registered";
    EXPECT_EQ(grcore_debug_breakable_locations(js.r.w.ctx, engine, "main.js", 1, 9, out, 32, &count), GRCORE_OK);
    EXPECT_GE(count, 4u) << "the statements of f and the call";
    EXPECT_LE(count, 32u);
    bool line2 = false, line4 = false, line6 = false;
    for (size_t i = 0; i < count && i < 32; i++) {
      EXPECT_GE(out[i].line, 1u);
      EXPECT_GE(out[i].column, 1u);
      line2 |= out[i].line == 2;
      line4 |= out[i].line == 4;
      line6 |= out[i].line == 6;
    }
    EXPECT_TRUE(line2 && line4 && line6);
    size_t only4 = 0;
    EXPECT_EQ(grcore_debug_breakable_locations(js.r.w.ctx, engine, "main.js", 4, 4, out, 32, &only4), GRCORE_OK);
    EXPECT_GE(only4, 1u);
    EXPECT_LT(only4, count);
    for (size_t i = 0; i < only4 && i < 32; i++) {
      EXPECT_EQ(out[i].line, 4u);
    }
    size_t total = 0;  // the count of all, with no room to write them
    EXPECT_EQ(grcore_debug_breakable_locations(js.r.w.ctx, engine, "main.js", 1, 9, nullptr, 0, &total), GRCORE_OK);
    EXPECT_EQ(total, count);
    return false;
  };
  EXPECT_EQ(js.Run(u), 2.0);
  EXPECT_TRUE(asked);
}

// ---- The watch request ---------------------------------------------------------------------------------------------

namespace {

struct WatchStub {
  uint64_t hits = 0;
  bool wanted = false;
  GLECMA_WatchAccess last{};
  static void hook(void * user, GLECMA_Agent *, const GLECMA_WatchAccess * a) {
    auto * w = static_cast<WatchStub *>(user);
    w->hits++;
    w->wanted = true;  // the request a tool posts: stop at the next guest poll
    w->last = *a;
  }
};

}  // namespace

// M2's watch hook is the tool's way in: it posts a request, and the context stops at the next guest poll. The hook runs
// in the middle of an internal method and the helpers that write a property never poll, so a write from C is told
// to the hook and never itself the stop.
TEST(Seams, AWatchedWriteIsToldToTheHookAndTheStopIsTheNextGuestPollNeverTheWriteHelper) {
  Js js;
  GLECMA_Agent * a = js.r.w.agent;
  GLECMA_Unit * u = js.Compile("var o = {x: 0}; for (var i = 0; i < 6; i++) { o.x = i + 1; } 0");
  WatchStub stub;
  GLECMA_InternalHooks h{};
  h.size = sizeof(h);
  h.watch = &WatchStub::hook;
  h.watch_user = &stub;
  ASSERT_EQ(glecma_agent_set_internal_hooks(a, &h), GLECMA_OK);
  Tool t;
  install_tool(js.r, t);
  int phase = 0;
  uint64_t polls_around_write = 0;
  uint64_t hits_at_stop = 0;
  t.on_poll = [&](GLECMA_PollKindTaken k) {
    if (k != GLECMA_POLLED_BACKEDGE) {
      return false;
    }
    if (phase == 0) {
      phase = 1;
      GLECMA_Handle global = GLECMA_NO_HANDLE, record = GLECMA_NO_HANDLE;
      EXPECT_EQ(glecma_realm_global_object(a, js.r.realm, &global, nullptr), GLECMA_OK);
      (void)record;
      GLECMA_Handle o = hold(a, get_value(a, global, name_key(a, "o")));
      GLECMA_Handle x = name_key(a, "x");
      bool found = false;
      EXPECT_EQ(glecma_watch_set(a, o, x, GLECMA_WATCH_WRITE, &found, nullptr), GLECMA_OK);
      EXPECT_TRUE(found);
      EXPECT_EQ(stub.hits, 0u) << "setting a watch is no access";
      const uint64_t before = t.polls;
      EXPECT_TRUE(set_value(a, o, x, num(a, 100)));
      polls_around_write = t.polls - before;
      EXPECT_EQ(stub.hits, 1u);
      EXPECT_TRUE(stub.wanted);
      return false;  // the write helper did not poll, and this poll does not take the stop
    }
    if (stub.wanted && phase == 1) {
      phase = 2;
      hits_at_stop = stub.hits;
      return true;
    }
    return false;
  };
  GLECMA_Handle record = js.r.bind(u);
  uint64_t stops = run_record(js.r, record, nullptr);
  EXPECT_EQ(polls_around_write, 0u) << "the write helper never polls";
  EXPECT_EQ(stops, 1u);
  EXPECT_EQ(hits_at_stop, 2u) << "the helper's write, and the script's next, whose back edge is the stop";
  EXPECT_EQ(stub.hits, 6u) << "the helper's write, and the script's five after the watch was set";
  EXPECT_EQ(glecma_number_value(js.r.result()), 0.0);
}

// ---- Budget scopes ------------------------------------------------------------------------------------------------

namespace {

uint64_t g_scope_budget = GRCORE_UNLIMITED;
GLECMA_Result g_nested_status = GLECMA_OK;
uint64_t g_scope_used = 0;
bool g_scope_unwound = false;
bool g_swallow = false;

// An opaque native that re-enters script under a fuel scope of its own (when the budget is not unlimited), the stand-in
// for a debugger's evaluation, and goes on when only the scope ran out: it closes the scope, which clears the unwind.
GLECMA_Result scoped_reenterer(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GRCORE_Context * context = glecma_agent_context(agent);
  GRCORE_Stack * stack = grcore_context_stack(context);
  GRCORE_BudgetScope scope = {0};
  const bool own = g_scope_budget != GRCORE_UNLIMITED;
  if (own && grcore_budget_scope_open(stack, g_scope_budget, GRCORE_SCOPE_POLICY_UNWIND, &scope) != GRCORE_OK) {
    return GLECMA_ERR_INTERNAL;
  }
  GLECMA_Handle args = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_slots_new(agent, 1, &args, failure);
  if (s == GLECMA_OK) {
    s = glecma_slots_set(agent, args, 0, glecma_number(5));
  }
  if (s != GLECMA_OK) {
    return s;
  }
  GLECMA_Outcome inner = GLECMA_OUTCOME_INIT;
  char lo[16];
  g_nested_status = glecma_interp_reenter(agent, g_target, GLECMA_NO_HANDLE, args, lo, lo + sizeof(lo), &inner, failure);
  if (own) {
    g_scope_unwound = grcore_budget_scope_exhausted(stack, scope);
    (void)grcore_context_fuel_scope_used(context, scope.id, &g_scope_used);
    size_t popped = 0;
    if (grcore_budget_scope_unwind(stack, scope, &popped) != GRCORE_OK) {  // to the scope's boundary, and closed
      return GLECMA_ERR_INTERNAL;
    }
    if (g_scope_unwound) {
      return glecma_done_value(agent, out, glecma_number(-1), failure);  // only the scope ran out: carry on
    }
  }
  if (g_swallow) {
    return glecma_done_value(agent, out, glecma_number(9), failure);  // the planted defect: the limit is ignored
  }
  if (g_nested_status != GLECMA_OK) {
    return g_nested_status;
  }
  *out = inner;
  return GLECMA_OK;
}

}  // namespace

// A nested run draws on its parent's budget unless it opens a scope of its own; a scope that runs out unwinds the nested
// run to its boundary and the host carries on, with the ceiling and the outer scopes untouched.
TEST(Seams, ANestedRunIsStoppedByItsOwnBudgetScopeAndOtherwiseDrawsOnItsParents) {
  for (bool own : {false, true}) {
    Rig r;
    g_target = make_function(r, 1, false, 0, nullptr, 400);
    g_scope_budget = own ? 50 : GRCORE_UNLIMITED;
    g_nested_status = GLECMA_OK;
    g_scope_unwound = false;
    g_scope_used = 0;
    static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "scoped", scoped_reenterer};
    GLECMA_Handle native = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_native_function_new(r.w.agent, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadThis, {1});
    s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
    s.emit(GLECMA_OP_Return, {3});
    GLECMA_Handle record = r.install(s);
    const uint64_t before = grcore_context_fuel_used(r.w.ctx);
    EXPECT_EQ(run_record(r, record, nullptr, native), 0u);
    const uint64_t after = grcore_context_fuel_used(r.w.ctx);
    EXPECT_EQ(grcore_context_fuel_scope_depth(r.w.ctx), 0u);
    if (own) {
      EXPECT_TRUE(g_scope_unwound) << "the scope alone ran out";
      EXPECT_EQ(g_nested_status, GLECMA_ERR_LIMIT) << "the nested run was unwound";
      EXPECT_EQ(glecma_number_value(r.result()), -1.0) << "the host went on";
      EXPECT_GE(g_scope_used, 50u);
      EXPECT_LT(after - before, 400u) << "stopped long before the 400 passes ran";
    } else {
      EXPECT_EQ(g_nested_status, GLECMA_OK);
      EXPECT_EQ(glecma_number_value(r.result()), 5.0);
      EXPECT_GE(after - before, 400u) << "the whole nested loop was charged to the parent's budget";
    }
  }
}

// A callback that ignores the limit result of its nested run and keeps going cannot keep the run alive: the ceiling that
// ran out is the host's, not a scope's, so the unwind goes on past the native and ends the run.
TEST(Seams, ACallbackThatSwallowsTheLimitResultDoesNotKeepTheRunAlive) {
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(grcore_options_set_fuel(o, 300), GRCORE_OK); };
  Rig r(c);
  g_target = make_function(r, 1, false, 0, nullptr, 400);
  g_scope_budget = GRCORE_UNLIMITED;
  g_swallow = true;
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "swallow", scoped_reenterer};
  GLECMA_Handle native = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(r.w.agent, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {1});
  s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
  s.emit(GLECMA_OP_LoadInt, {4, 123});
  s.emit(GLECMA_OP_Return, {4});
  GLECMA_Handle record = r.install(s);
  EXPECT_EQ(glecma_run_prepare_script(r.w.agent, record, native, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  GRCORE_Result res = grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome);
  g_swallow = false;
  EXPECT_EQ(res, GRCORE_ERR_LIMIT) << "the run ended on the host's ceiling";
  EXPECT_NE(glecma_number_value(r.result()), 123.0) << "the instructions after the native did not run";
  EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.w.ctx)), 0u);
}

// ---- The resumable test native -------------------------------------------------------------------------------------

namespace {

uint64_t g_resumer_calls = 0, g_continuations = 0;

// Asks for g_target(10) and a continuation that adds 7 to what it returns.
GLECMA_Result resumer(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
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
  return glecma_interp_request_call(agent, g_target, args, 77, 0, saved, out, failure);
}

GLECMA_Result resumer_continuation(GLECMA_Agent * agent, const GLECMA_Resume * resume, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  g_continuations++;
  GLECMA_Value d = get(agent, resume->delivered);
  GLECMA_Value saved = GLECMA_UNDEFINED;
  EXPECT_EQ(glecma_slots_get(agent, resume->saved, 0, &saved), GLECMA_OK);
  return glecma_done_value(agent, out, glecma_number(glecma_number_value(d) + glecma_number_value(saved)), failure);
}

GLECMA_Handle resumer_record(Rig & r, GLECMA_Handle * native) {
  EXPECT_EQ(glecma_interp_setup(r.w.agent, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_interp_register_continuation(r.w.agent, 77, resumer_continuation, nullptr), GLECMA_OK);
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "resumer", resumer};
  EXPECT_EQ(glecma_native_function_new(r.w.agent, &entry, GLECMA_NO_HANDLE, native, nullptr), GLECMA_OK);
  Asm * s = new Asm();
  static std::vector<std::unique_ptr<Asm>> keep;
  keep.emplace_back(s);
  s->emit(GLECMA_OP_Entry);
  s->emit(GLECMA_OP_LoadThis, {1});
  s->emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(*s, GLECMA_SITE_CALL)});
  s->emit(GLECMA_OP_Return, {3});
  s->u->ordinal = 91;
  g_resumer_calls = g_continuations = 0;
  return r.install(*s);
}

}  // namespace

// A resumable native is paused at a poll of its callee on one thread and resumed on another, which acquires the context
// the first released.
TEST(Seams, AResumableNativePausedInsideItsCalleeIsResumedOnAnotherThread) {
  Rig r;
  g_target = make_function(r, 1, true, 100, nullptr, 40);
  GLECMA_Handle native = GLECMA_NO_HANDLE;
  GLECMA_Handle record = resumer_record(r, &native);
  Tool t;
  install_tool(r, t);
  uint64_t backedges = 0;
  t.on_poll = [&](GLECMA_PollKindTaken k) { return k == GLECMA_POLLED_BACKEDGE && ++backedges == 5; };
  ASSERT_EQ(glecma_run_prepare_script(r.w.agent, record, native, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  ASSERT_EQ(grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome), GRCORE_OK);
  ASSERT_EQ(outcome, GRCORE_OUTCOME_PAUSED);
  EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.w.ctx)), 3u) << "the script, the boundary frame and the callee";
  EXPECT_EQ(g_continuations, 0u);
  ASSERT_EQ(grcore_context_release(r.w.ctx), GRCORE_OK);
  GRCORE_Result acquired = GRCORE_ERR_INTERNAL, resumed = GRCORE_ERR_INTERNAL;
  GRCORE_Outcome other = GRCORE_OUTCOME_PAUSED;
  bool owner = false;
  std::thread([&] {
    acquired = grcore_context_acquire(r.w.ctx);
    owner = grcore_context_is_owner(r.w.ctx);
    resumed = grcore_resume(r.w.ctx, &other);
    (void)grcore_context_release(r.w.ctx);
  }).join();
  EXPECT_EQ(acquired, GRCORE_OK);
  EXPECT_TRUE(owner);
  EXPECT_EQ(resumed, GRCORE_OK);
  EXPECT_EQ(other, GRCORE_OUTCOME_FINISHED);
  ASSERT_EQ(grcore_context_acquire(r.w.ctx), GRCORE_OK);
  EXPECT_EQ(g_resumer_calls, 1u);
  EXPECT_EQ(g_continuations, 1u);
  EXPECT_EQ(glecma_number_value(r.result()), 117.0) << "(10 + 100) + 7";
  EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.w.ctx)), 0u);
}

// A budget that runs out while the callee runs (a scope with the unwind policy, outermost here) unwinds the boundary frame with it: the continuation is never
// run, and nothing is left on the stack.
TEST(Seams, ABudgetThatRunsOutInsideTheCalleeUnwindsTheBoundaryFrameAndRunsNoContinuation) {
  Rig r;
  g_target = make_function(r, 1, true, 100, nullptr, 400);
  GLECMA_Handle native = GLECMA_NO_HANDLE;
  GLECMA_Handle record = resumer_record(r, &native);
  Tool t;
  install_tool(r, t);
  uint64_t backedges = 0;
  t.on_poll = [&](GLECMA_PollKindTaken k) {
    backedges += k == GLECMA_POLLED_BACKEDGE ? 1u : 0u;
    return false;
  };
  GRCORE_BudgetScope scope = {0};
  ASSERT_EQ(grcore_budget_scope_open(grcore_context_stack(r.w.ctx), 150, GRCORE_SCOPE_POLICY_UNWIND, &scope), GRCORE_OK);
  ASSERT_EQ(glecma_run_prepare_script(r.w.agent, record, native, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  EXPECT_EQ(grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome), GRCORE_ERR_LIMIT);
  EXPECT_EQ(g_resumer_calls, 1u);
  EXPECT_EQ(g_continuations, 0u);
  EXPECT_LT(backedges, 400u) << "the callee did not run on";
  GRCORE_Stack * stack = grcore_context_stack(r.w.ctx);
  EXPECT_TRUE(grcore_budget_scope_exhausted(stack, scope));
  size_t popped = 0;
  EXPECT_EQ(grcore_budget_scope_unwind(stack, scope, &popped), GRCORE_OK);
  EXPECT_EQ(popped, 3u) << "the script, the boundary frame and the callee, to the scope's boundary";
  EXPECT_EQ(grcore_stack_frame_count(stack), 0u);
}

// A resumable native keeps the host's C stack out of it: the callee runs in the run's own loop, so the loops running
// are one and no C segment is declared. A native that re-enters script from C is the contrast: two loops, and its
// declared segment, which is how a resumable that recurses in C is seen.
TEST(Seams, TheHostCFrameStatisticSeesARecursionInCThatAResumableDoesNot) {
  {
    Rig r;
    g_target = make_function(r, 1, true, 100, nullptr, 3);
    GLECMA_Handle native = GLECMA_NO_HANDLE;
    GLECMA_Handle record = resumer_record(r, &native);
    run_record(r, record, nullptr, native);
    GLECMA_InterpStats st = glecma_interp_stats(r.w.agent);
    EXPECT_EQ(st.loop_depth_max, 1u);
    EXPECT_EQ(st.max_c_segments, 0u);
    EXPECT_EQ(glecma_number_value(r.result()), 117.0);
  }
  {
    Rig r;
    g_target = make_function(r, 1, false, 0, nullptr, 3);
    static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "opaque", opaque_reenterer};
    GLECMA_Handle native = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_native_function_new(r.w.agent, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadThis, {1});
    s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
    s.emit(GLECMA_OP_Return, {3});
    GLECMA_Handle record = r.install(s);
    run_record(r, record, nullptr, native);
    GLECMA_InterpStats st = glecma_interp_stats(r.w.agent);
    EXPECT_EQ(st.loop_depth_max, 2u);
    EXPECT_EQ(st.max_c_segments, 1u);
  }
}

// ---- Feedback ------------------------------------------------------------------------------------------------------

// All closures of a unit in one realm share its feedback: the stub writes a slot through the record one closure was
// made from and reads it through the record the other was made from, which is the same record.
TEST(Seams, AFeedbackSlotWrittenThroughOneClosureIsReadThroughASecond) {
  Js js;
  GLECMA_Agent * a = js.r.w.agent;
  GLECMA_Unit * u = js.Compile("function mk() { return function (x) { return x + 1; }; }\nvar f = mk(), g = mk(); f(1) + g(2) - 5");
  EXPECT_EQ(js.Run(u), 0.0);
  GLECMA_Unit * mk = Js::Nested(u);
  ASSERT_NE(mk, nullptr);
  GLECMA_Unit * inner = Js::Nested(mk);
  ASSERT_NE(inner, nullptr);
  GLECMA_Handle global = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_global_object(a, js.r.realm, &global, nullptr), GLECMA_OK);
  GLECMA_Handle fn[2] = {hold(a, get_value(a, global, name_key(a, "f"))), hold(a, get_value(a, global, name_key(a, "g")))};
  GLECMA_Handle origin[2];
  uint32_t index[2];
  for (int i = 0; i < 2; i++) {
    ASSERT_EQ(glecma_script_function_origin(a, fn[i], &origin[i], &index[i]), GLECMA_OK);
  }
  GLECMA_UnitRecordView v0, v1;
  ASSERT_EQ(glecma_unit_record_view(a, origin[0], &v0), GLECMA_OK);
  ASSERT_EQ(glecma_unit_record_view(a, origin[1], &v1), GLECMA_OK);
  EXPECT_EQ(v0.number, v1.number) << "both closures were made by the same code in the same realm";
  EXPECT_EQ(index[0], index[1]);
  // The record of the closures' own unit: found from either closure's evaluation and ordinal.
  GLECMA_Handle evaluation[2];
  uint32_t ordinal[2];
  GLECMA_Handle record[2];
  for (int i = 0; i < 2; i++) {
    ASSERT_EQ(glecma_script_function_info(a, fn[i], &evaluation[i], &ordinal[i], nullptr), GLECMA_OK);
    bool found = false;
    ASSERT_EQ(glecma_unit_record_find(a, js.r.realm, inner->identity, ordinal[i], &record[i], &found, nullptr), GLECMA_OK);
    ASSERT_TRUE(found);
  }
  GLECMA_UnitRecordView w0, w1;
  ASSERT_EQ(glecma_unit_record_view(a, record[0], &w0), GLECMA_OK);
  ASSERT_EQ(glecma_unit_record_view(a, record[1], &w1), GLECMA_OK);
  EXPECT_EQ(w0.number, w1.number);
  GLECMA_Handle held = new_object(a);
  ASSERT_EQ(glecma_unit_record_set_feedback(a, record[0], 0, held, nullptr), GLECMA_OK);
  GLECMA_Handle read = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_unit_record_feedback(a, record[1], 0, &read, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, read), get(a, held)) << "written through the first closure's record, read through the second's";
}

// ---- The boundary, both directions, with a stub engine ---------------------------------------------------------------

namespace {

GRCORE_EngineDescriptor stub_descriptor() {
  GRCORE_EngineDescriptor d{};
  d.size = sizeof(d);
  d.name = "stub engine";
  return d;
}

const uintptr_t kToken = 0x5eed;

// The stub engine's entry: it opens a resumable boundary into this engine, lets this engine's loop run above it (the
// loop is the callee the stub engine called), and closes the boundary when the loop ends or is unwound.
struct StubCaller {
  GLECMA_Agent * agent = nullptr;
  GRCORE_Stack * stack = nullptr;
  GRCORE_EngineId stub = 0, ours = 0;
  GRCORE_BoundaryRef ref{0};
  bool entered = false;
  uint64_t pauses = 0;
  uint64_t budget = 0;  // a scope with the unwind policy opened under the boundary, when nonzero
  GRCORE_BudgetScope scope = {0};
  bool scope_ended = false;
  size_t popped = 0;
  GLECMA_Handle record = GLECMA_NO_HANDLE, this_value = GLECMA_NO_HANDLE;  // the script the stub engine calls
};

GRCORE_Step stub_entry(GRCORE_Context * context, void * opaque) {
  auto * c = static_cast<StubCaller *>(opaque);
  c->stack = grcore_context_stack(context);
  if (!c->entered) {
    if (c->budget != 0 && grcore_budget_scope_open(c->stack, c->budget, GRCORE_SCOPE_POLICY_UNWIND, &c->scope) != GRCORE_OK) {
      return GRCORE_STEP_UNWOUND;
    }
    GRCORE_Result e = grcore_boundary_enter(c->stack, c->stub, c->ours, kToken, true, &c->ref);
    if (e != GRCORE_OK) {
      return GRCORE_STEP_UNWOUND;
    }
    c->entered = true;
    // The callee's frame goes on above the boundary.
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    GLECMA_Result pushed = glecma_interp_push_foreign_call(c->agent, c->record, c->this_value, &failure);
    if (pushed != GLECMA_OK) {
      return GRCORE_STEP_UNWOUND;
    }
  }
  GRCORE_Step step = glecma_agent_entry(context, c->agent);
  if (step == GRCORE_STEP_PAUSED) {
    c->pauses++;
    return step;
  }
  if (step == GRCORE_STEP_UNWOUND && c->budget != 0 && grcore_budget_scope_exhausted(c->stack, c->scope)) {
    // Only the scope the stub engine opened ran out: it unwinds to the scope's boundary, closes it and carries on.
    c->scope_ended = true;
    size_t popped = 0;
    (void)grcore_budget_scope_unwind(c->stack, c->scope, &popped);
    c->popped = popped;
    step = GRCORE_STEP_FINISHED;
  }
  (void)grcore_boundary_leave(c->stack, c->ref);
  return step;
}

}  // namespace

// The stub engine calls a script function through a resumable boundary: the callee is paused at every poll and resumed,
// and the answer is the same as with no boundary; the instance token is read back at each pause.
TEST(Seams, AStubEngineCallsScriptThroughAResumableBoundaryAndItIsPausedAtEveryPollInside) {
  for (bool pausing : {false, true}) {
    Rig r;
    GLECMA_Handle f = make_function(r, 1, true, 100, nullptr, 6);
    GLECMA_Handle caller = make_caller(r, 1);
    GRCORE_EngineDescriptor stub = stub_descriptor();
    StubCaller c;
    c.agent = r.w.agent;
    c.stack = grcore_context_stack(r.w.ctx);
    ASSERT_EQ(glecma_interp_setup(r.w.agent, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_engine_find(r.w.ctx, &c.ours), GLECMA_OK);
    ASSERT_EQ(grcore_engine_register(r.w.ctx, &stub, &c.stub), GRCORE_OK);
    Tool t;
    install_tool(r, t);
    uint64_t instance_reads = 0;
    t.on_poll = [&](GLECMA_PollKindTaken) {
      uintptr_t token = 0;
      if (grcore_boundary_active_instance(c.stack, c.ours, &token) == GRCORE_OK) {
        EXPECT_EQ(token, kToken);
        instance_reads++;
      }
      return pausing;
    };
    c.record = caller;
    c.this_value = f;
    GRCORE_Outcome outcome;
    ASSERT_EQ(grcore_run(r.w.ctx, stub_entry, &c, &outcome), GRCORE_OK);
    uint64_t resumes = 0;
    while (outcome == GRCORE_OUTCOME_PAUSED) {
      EXPECT_EQ(grcore_activation_count(c.stack), 1u) << "the boundary stays open across the pause";
      ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
      ASSERT_LT(++resumes, 1000u);
    }
    EXPECT_EQ(glecma_number_value(r.result()), 105.0);
    EXPECT_EQ(grcore_activation_count(c.stack), 0u);
    EXPECT_GT(instance_reads, 0u);
    EXPECT_EQ(c.pauses > 0, pausing);
    EXPECT_EQ(c.pauses, resumes);
  }
}

// A budget the stub engine opened runs out inside the callee: the callee's frames unwind to the scope's boundary and the
// stub engine carries on. A limit that is the host's (the ceiling) is not the stub engine's to catch.
TEST(Seams, ALimitInsideTheCalleeOfAStubEnginesCallEndsAtItsScopeOrUnwindsTheRun) {
  for (bool scoped : {true, false}) {
    WorldConfig config;
    if (!scoped) {
      config.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(grcore_options_set_fuel(o, 150), GRCORE_OK); };
    }
    Rig r(config);
    GLECMA_Handle f = make_function(r, 1, true, 100, nullptr, 400);
    GLECMA_Handle caller = make_caller(r, 1);
    GRCORE_EngineDescriptor stub = stub_descriptor();
    StubCaller c;
    c.agent = r.w.agent;
    c.stack = grcore_context_stack(r.w.ctx);
    ASSERT_EQ(glecma_interp_setup(r.w.agent, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_engine_find(r.w.ctx, &c.ours), GLECMA_OK);
    ASSERT_EQ(grcore_engine_register(r.w.ctx, &stub, &c.stub), GRCORE_OK);
    c.record = caller;
    c.this_value = f;
    c.budget = scoped ? 150 : 0;
    GRCORE_Outcome outcome;
    GRCORE_Result res = grcore_run(r.w.ctx, stub_entry, &c, &outcome);
    c.stack = grcore_context_stack(r.w.ctx);
    EXPECT_EQ(grcore_activation_count(c.stack), scoped ? 0u : 1u);
    if (scoped) {
      EXPECT_EQ(res, GRCORE_OK);
      EXPECT_TRUE(c.scope_ended);
      EXPECT_EQ(c.popped, 2u) << "the script and the callee it called, to the scope's boundary";
      EXPECT_EQ(grcore_stack_frame_count(c.stack), 0u);
    } else {
      // The ceiling is the host's: the run pauses with the boundary open and the callee's frames in place, and the
      // stub engine has nothing to catch; the host raises it and the run goes on to its answer.
      ASSERT_EQ(res, GRCORE_OK);
      EXPECT_EQ(outcome, GRCORE_OUTCOME_PAUSED);
      EXPECT_FALSE(c.scope_ended);
      EXPECT_EQ(grcore_stack_frame_count(c.stack), 2u);
      ASSERT_EQ(grcore_context_set_fuel(r.w.ctx, 1000000), GRCORE_OK);
      ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
      EXPECT_EQ(outcome, GRCORE_OUTCOME_FINISHED);
      EXPECT_EQ(grcore_activation_count(grcore_context_stack(r.w.ctx)), 0u);
      EXPECT_EQ(glecma_number_value(r.result()), 105.0);
    }
  }
}

namespace {

// The script engine's native calling the stub engine in C, through a boundary: the stub callee polls once. The native is
// an opaque host frame, so a pause voted inside cannot be taken and becomes a limit unwind, which this native passes up
// (it cannot be caught on this side).
GRCORE_EngineId g_stub_engine = 0;
GRCORE_EngineId g_our_engine = 0;
uint64_t g_stub_polls = 0;

GLECMA_Result calls_stub(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GRCORE_Stack * stack = grcore_context_stack(glecma_agent_context(agent));
  GRCORE_BoundaryRef ref{0};
  if (grcore_boundary_enter(stack, g_our_engine, g_stub_engine, kToken, true, &ref) != GRCORE_OK) {
    return GLECMA_ERR_INTERNAL;
  }
  g_stub_polls++;
  GLECMA_Result s = glecma_charge_and_poll(agent, 1);  // the stub callee's own poll
  (void)grcore_boundary_leave(stack, ref);
  if (s != GLECMA_OK) {
    return s;
  }
  return glecma_done_value(agent, out, glecma_number(21), failure);
}

}  // namespace

TEST(Seams, ThisEnginesNativeCallsAStubEngineThroughABoundaryAndAPauseThereIsALimitUnwind) {
  for (bool pausing : {false, true}) {
    Rig r;
    GRCORE_EngineDescriptor stub = stub_descriptor();
    ASSERT_EQ(glecma_interp_setup(r.w.agent, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_engine_find(r.w.ctx, &g_our_engine), GLECMA_OK);
    ASSERT_EQ(grcore_engine_register(r.w.ctx, &stub, &g_stub_engine), GRCORE_OK);
    g_stub_polls = 0;
    static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "callsstub", calls_stub};
    GLECMA_Handle native = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_native_function_new(r.w.agent, &entry, GLECMA_NO_HANDLE, &native, nullptr), GLECMA_OK);
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadThis, {1});
    s.emit(GLECMA_OP_Call, {3, 1, 2, 0, fb(s, GLECMA_SITE_CALL)});
    s.emit(GLECMA_OP_Return, {3});
    GLECMA_Handle record = r.install(s);
    Tool t;
    install_tool(r, t);
    t.on_poll = [&](GLECMA_PollKindTaken k) { return pausing && k == GLECMA_POLLED_RUNTIME; };
    ASSERT_EQ(glecma_run_prepare_script(r.w.agent, record, native, nullptr), GLECMA_OK);
    GRCORE_Outcome outcome;
    GRCORE_Result res = grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome);
    EXPECT_EQ(g_stub_polls, 1u);
    EXPECT_EQ(grcore_activation_count(grcore_context_stack(r.w.ctx)), 0u);
    if (pausing) {
      // The pause cannot be taken inside an opaque host frame: it is deferred to the next poll of a guest frame, where
      // it is taken and the run resumes to the same answer.
      ASSERT_EQ(res, GRCORE_OK);
      while (outcome == GRCORE_OUTCOME_PAUSED) {
        ASSERT_EQ(grcore_resume(r.w.ctx, &outcome), GRCORE_OK);
      }
    } else {
      ASSERT_EQ(res, GRCORE_OK);
    }
    EXPECT_EQ(glecma_number_value(r.result()), 21.0);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
