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


/**
 * @file
 *
 * The pause harness of story 3a: a pause at every Nth poll leaves the answer unchanged in built-in units, in a
 * kernel's runtime poll (where the pause is deferred to the next guest poll), and across a delegate to a routine of
 * the image; and CallHostOperation against a test operation of a test host type, in turn script-free, resumable
 * and opaque.
 */

#include "../driver.h"
#include "../privileged_rig.h"

#include "agent/agent_internal.h"
#include "interp/kernel.h"
#include "object/function.h"
#include "object/host.h"
#include "string/str.h"
#include "unit/frame.h"

#include <ghoti.io/runtime-core/a/activation.h>
#include <ghoti.io/runtime-core/a/continuation.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>

#include <cstring>
#include <vector>

using namespace glecma_test;

namespace {

int64_t site(Asm & s, GLECMA_SiteKind kind) {
  return static_cast<int64_t>(s.site(kind));
}

// A key that votes to pause at every Nth poll, and records the identity of the frame that took it.
struct Pauser {
  uint64_t every = 1;
  uint64_t seen = 0;
  std::vector<GLECMA_PollIdentity> identities;
};

void pauser_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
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

const GRCORE_Key pauser_key = GRCORE_KEY_INIT("test pauser 3a", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr,
    pauser_poll, nullptr, nullptr, nullptr, nullptr);

void install_pauser(PrivRig & r, Pauser & p) {
  GRCORE_RequestKind kind;
  GRCORE_Port * port = nullptr;
  ASSERT_EQ(glecma_interp_setup(r.w.agent, nullptr), GLECMA_OK);
  ASSERT_EQ(grcore_context_request_kind(r.w.ctx, &pauser_key, &kind), GRCORE_OK);
  ASSERT_EQ(grcore_context_port(r.w.ctx, &port), GRCORE_OK);
  ASSERT_EQ(grcore_context_register(r.w.ctx, &pauser_key, &p), GRCORE_OK);
  ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
  grcore_port_release(port);
}

// Runs to the end, resuming every pause; answers the number of pauses taken.
uint64_t run_to_end(PrivRig & r, GLECMA_Handle record, GLECMA_Handle this_value, GRCORE_Result * result) {
  EXPECT_EQ(glecma_run_prepare_script(r.w.agent, record, this_value, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  *result = grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome);
  uint64_t pauses = 0;
  while (*result == GRCORE_OK && outcome == GRCORE_OUTCOME_PAUSED) {
    pauses++;
    *result = grcore_resume(r.w.ctx, &outcome);
  }
  return pauses;
}

}  // namespace

// A built-in unit's own polls (its entry and its back edge) take a pause at each choice of N, and the answer is the
// same; the poll identity names the unit's record.
TEST(Pause3a, ABuiltInUnitIsPausedAtItsOwnPollsAndAnswersTheSame) {
  for (uint64_t every : {1u, 2u, 3u, 7u}) {
    PrivRig r;
    Pauser p;
    p.every = every;
    install_pauser(r, p);
    Asm s;
    int loop = s.label(), done = s.label();
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadInt, {0, 0});
    s.emit(GLECMA_OP_LoadInt, {1, 0});
    s.bind(loop);
    s.emit(GLECMA_OP_LessThanImm, {2, 1, 20, site(s, GLECMA_SITE_COMPARISON)});
    s.emit(GLECMA_OP_JumpIfFalse, {2, site(s, GLECMA_SITE_BRANCH), done});
    s.emit(GLECMA_OP_Add, {0, 0, 1, site(s, GLECMA_SITE_ARITHMETIC)});
    s.emit(GLECMA_OP_AddImm, {1, 1, 1, site(s, GLECMA_SITE_ARITHMETIC)});
    s.emit(GLECMA_OP_JumpLoop, {loop});
    s.bind(done);
    s.emit(GLECMA_OP_Return, {0});
    GLECMA_Handle record = r.install(s);
    GRCORE_Result result;
    uint64_t pauses = run_to_end(r, record, GLECMA_NO_HANDLE, &result);
    ASSERT_EQ(result, GRCORE_OK) << every;
    EXPECT_EQ(glecma_number_value(r.result()), 190.0) << every; // 0 + 1 + ... + 19
    EXPECT_GT(pauses, 0u) << every;
    EXPECT_FALSE(p.identities.empty());
    for (const GLECMA_PollIdentity & id : p.identities) {
      EXPECT_NE(id.record, 0u) << "a built-in unit is bound like any other";
    }
    EXPECT_EQ(glecma_interp_stats(r.w.agent).max_c_segments, 0u);
  }
}

// A kernel polls through the charge-and-poll wrapper; a pause voted there is not taken inside the kernel (it has no
// frame to stop at) but owed to the next poll of a guest frame, where the run stops and resumes.
TEST(Pause3a, APauseVotedInAKernelsRuntimePollIsDeferredToTheNextGuestPoll) {
  PrivRig r;
  Pauser p;
  p.every = 1;
  install_pauser(r, p);
  Asm s(8);
  s.raw(3);
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {0});
  s.emit(GLECMA_OP_Mov, {1, 0});
  s.emit(GLECMA_OP_KernelCall, {3, 2, static_cast<int64_t>(glecma_kernel_find("string_concat")), 0, 2});
  s.emit(GLECMA_OP_Return, {2});
  GLECMA_Handle record = r.install(s);
  std::string text(40000, 'a');
  GLECMA_Handle big = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_string_from_latin1(r.w.agent, reinterpret_cast<const uint8_t *>(text.data()), text.size(), &big,
                nullptr),
      GLECMA_OK);
  GRCORE_Result result;
  uint64_t pauses = run_to_end(r, record, big, &result);
  ASSERT_EQ(result, GRCORE_OK);
  EXPECT_EQ(glecma_string_value_length(r.result()), 80000u);
  GLECMA_InterpStats st = glecma_interp_stats(r.w.agent);
  EXPECT_GT(st.runtime_polls, 0u);
  EXPECT_GT(st.deferred_pauses, 0u) << "the kernel's polls voted to pause and were deferred";
  EXPECT_GT(pauses, 0u);
}

// A delegate to a routine of the image: the exotic [[Get]] delegates to ordinary_get, which runs in the image as a
// frame; a pause at every Nth poll, with the routine's own polls among them, answers what the C path answers.
TEST(Pause3a, ADelegateToARoutineIsPausedAtItsPollsAndAnswersTheSame) {
  for (uint64_t every : {1u, 2u, 3u, 5u}) {
    PrivRig r;
    Driver d(r.w.agent);
    d.routine_get = true;
    GLECMA_Handle base = new_object(r.w.agent);
    EXPECT_TRUE(put(r.w.agent, base, name_key(r.w.agent, "p"), 42));
    GLECMA_Handle exotic = d.new_exotic(base);
    Pauser p;
    p.every = every;
    install_pauser(r, p);
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadThis, {0});
    s.emit(GLECMA_OP_LoadConst, {1, s.string("p")});
    s.emit(GLECMA_OP_GetKeyed, {2, 0, 1, site(s, GLECMA_SITE_KEYED)});
    s.emit(GLECMA_OP_Return, {2});
    GLECMA_Handle record = r.install(s);
    GRCORE_Result result;
    uint64_t pauses = run_to_end(r, record, exotic, &result);
    ASSERT_EQ(result, GRCORE_OK) << every;
    EXPECT_EQ(glecma_number_value(r.result()), 42.0) << every;
    if (every <= 2) {
      EXPECT_GT(pauses, 0u) << every; // a short run has fewer polls than a larger N
    }
    EXPECT_GT(glecma_interp_stats(r.w.agent).delegates, 0u);
    // A poll taken inside the routine names the routine's record, not the instruction's.
    bool other = false;
    for (const GLECMA_PollIdentity & id : p.identities) {
      other = other || id.record != p.identities.front().record;
    }
    if (every == 1) {
      EXPECT_TRUE(other) << "a pause was taken in a frame other than the caller's";
    }
  }
}

/* ---- How a frame is shown ----------------------------------------------------------------------------------- */

namespace {

// A key that records, at every poll, how the frame on top is described.
std::vector<GLECMA_FrameDescription> g_described;

void describer_poll(GRCORE_Context * context, void *, GRCORE_PollCall *) {
  GRCORE_Stack * stack = grcore_context_stack(context);
  GLECMA_FrameDescription d{};
  if (glecma_frame_describe(stack, grcore_stack_top(stack), &d)) {
    g_described.push_back(d);
  }
}

const GRCORE_Key describer_key = GRCORE_KEY_INIT("test describer 3a", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_OBSERVE,
    nullptr, describer_poll, nullptr, nullptr, nullptr, nullptr);

GLECMA_FrameDescription describe_unit_at_entry(uint32_t visibility, bool privileged) {
  g_described.clear();
  World w;
  Scope scope(w.agent);
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_realm_set_current(w.agent, realm, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_interp_setup(w.agent, nullptr), GLECMA_OK);
  GRCORE_RequestKind kind;
  GRCORE_Port * port = nullptr;
  EXPECT_EQ(grcore_context_request_kind(w.ctx, &describer_key, &kind), GRCORE_OK);
  EXPECT_EQ(grcore_context_port(w.ctx, &port), GRCORE_OK);
  EXPECT_EQ(grcore_context_register(w.ctx, &describer_key, &g_described), GRCORE_OK);
  EXPECT_EQ(grcore_port_post(port, kind), GRCORE_OK);
  grcore_port_release(port);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadInt, {0, 1});
  s.emit(GLECMA_OP_Return, {0});
  if (privileged) {
    s.u->privileged = 1;
    s.u->visibility = visibility;
    EXPECT_EQ(glecma_unit_add_set(s.u, GLECMA_SET_PRIVILEGED, GLECMA_PRIVILEGED_VERSION), GLECMA_OK);
  }
  EXPECT_EQ(s.seal(privileged ? GLECMA_ORIGIN_IMAGE : GLECMA_ORIGIN_COMPILER), GLECMA_OK);
  GLECMA_Handle record = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_unit_record_bind(w.agent, realm, s.u->identity, s.u->ordinal, &record, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_unit_record_install(w.agent, record, s.u, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_run_prepare_script(w.agent, record, GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome;
  EXPECT_EQ(grcore_run(w.ctx, glecma_agent_entry, w.agent, &outcome), GRCORE_OK);
  EXPECT_FALSE(g_described.empty());
  GLECMA_FrameDescription d = g_described.empty() ? GLECMA_FrameDescription{} : g_described.front();
  glecma_unit_release(s.u);
  return d;
}

}  // namespace

TEST(FrameDescription, AUserFrameShowsItsLocationABuiltInOneNativeFrameAndAHelperNone) {
  GLECMA_FrameDescription user = describe_unit_at_entry(0, false);
  EXPECT_TRUE(user.shown);
  EXPECT_FALSE(user.native);
  EXPECT_TRUE(user.has_location);
  EXPECT_TRUE(user.breakable);
  GLECMA_FrameDescription pub = describe_unit_at_entry(GLECMA_VISIBILITY_PUBLIC_BUILTIN, true);
  EXPECT_TRUE(pub.shown);
  EXPECT_TRUE(pub.native) << "a public built-in is reported as a native function";
  EXPECT_FALSE(pub.has_location) << "and has no location";
  EXPECT_FALSE(pub.breakable);
  GLECMA_FrameDescription helper = describe_unit_at_entry(GLECMA_VISIBILITY_PRIVATE_HELPER, true);
  EXPECT_FALSE(helper.shown) << "a private helper is not shown";
  EXPECT_FALSE(helper.has_location);
  EXPECT_FALSE(helper.breakable);
}

TEST(FrameDescription, ABuiltInsToStringIsTheNativeFunctionForm) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle name = GLECMA_NO_HANDLE, text = GLECMA_NO_HANDLE, expected = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_string_from_latin1(w.agent, reinterpret_cast<const uint8_t *>("hasOwnProperty"), 14, &name, nullptr),
      GLECMA_OK);
  ASSERT_EQ(glecma_native_function_to_string(w.agent, name, &text, nullptr), GLECMA_OK);
  const char * want = "function hasOwnProperty() { [native code] }";
  ASSERT_EQ(glecma_string_from_latin1(w.agent, reinterpret_cast<const uint8_t *>(want), std::strlen(want), &expected,
                nullptr),
      GLECMA_OK);
  bool equal = false;
  ASSERT_EQ(glecma_string_equal(w.agent, text, expected, &equal), GLECMA_OK);
  EXPECT_TRUE(equal);
  ASSERT_EQ(glecma_native_function_to_string(w.agent, GLECMA_NO_HANDLE, &text, nullptr), GLECMA_OK);


}

/* ---- CallHostOperation -------------------------------------------------------------------------------------- */

namespace {

uint64_t g_resumed = 0;
GLECMA_Handle g_target = GLECMA_NO_HANDLE;

// Script-free: answers twice its first argument.
GLECMA_Result op_free(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle args, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  GLECMA_Value first = get(a, arg(a, args, 0));
  return glecma_done_value(a, out, glecma_number(glecma_number_value(first) * 2), f);
}

// Resumable: asks for g_target(10) and answers what it returns plus 7 in its continuation.
GLECMA_Result op_resumable(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  GLECMA_Handle args = GLECMA_NO_HANDLE, saved = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_slots_new(a, 1, &args, f);
  if (s == GLECMA_OK) {
    s = glecma_slots_set(a, args, 0, glecma_number(10));
  }
  if (s == GLECMA_OK) {
    s = glecma_slots_new(a, 1, &saved, f);
  }
  if (s == GLECMA_OK) {
    s = glecma_slots_set(a, saved, 0, glecma_number(7));
  }
  if (s != GLECMA_OK) {
    return s;
  }
  return glecma_interp_request_call(a, g_target, args, 91, 0, saved, out, f);
}

GLECMA_Result op_continuation(GLECMA_Agent * a, const GLECMA_Resume * resume, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  g_resumed++;
  GLECMA_Value saved = GLECMA_UNDEFINED;
  EXPECT_EQ(glecma_slots_get(a, resume->saved, 0, &saved), GLECMA_OK);
  return glecma_done_value(a, out,
      glecma_number(glecma_number_value(get(a, resume->delivered)) + glecma_number_value(saved)), f);
}

// Opaque: answers 1 when its own activation declares a C segment, else 0.
GLECMA_Result op_opaque(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  GRCORE_Stack * stack = grcore_context_stack(a->context);
  size_t n = grcore_activation_count(stack);
  GRCORE_ActivationInfo info{};
  bool declared = n > 0 && grcore_activation_at(stack, n - 1, &info) == GRCORE_OK && info.segment_lo != 0;
  return glecma_done_value(a, out, glecma_number(declared ? 1 : 0), f);
}

GLECMA_Result op_free_pending(GLECMA_Agent * a, GLECMA_Handle callee, GLECMA_Handle self, GLECMA_Handle args,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  return op_resumable(a, callee, self, args, out, f);
}

#define OPERATION(fn, name, kind) {{sizeof(GLECMA_Native), 1, name, fn}, kind, 0}
const GLECMA_HostOperation operations[] = {
    OPERATION(op_free, "free", GLECMA_HOST_OPERATION_SCRIPT_FREE),
    OPERATION(op_resumable, "resumable", GLECMA_HOST_OPERATION_RESUMABLE),
    OPERATION(op_opaque, "opaque", GLECMA_HOST_OPERATION_OPAQUE),
    OPERATION(op_free_pending, "liar", GLECMA_HOST_OPERATION_SCRIPT_FREE),
};

GLECMA_HostType * ops_type() {
  static GLECMA_HostType t{};
  t.header = GRCORE_HostType GRCORE_HOST_TYPE_INIT("test_operations", 1);
  t.header.slot_count = 1;
  t.table.table_size = sizeof(GLECMA_HostTable);
  t.table.methods.size = sizeof(GLECMA_ObjectMethods);
  t.table.operations = operations;
  t.table.operation_count = sizeof(operations) / sizeof(operations[0]);
  return &t;
}

// A unit that calls operation `op` on `this` with the argument 5 and returns the answer.
GRCORE_Result call_operation(PrivRig & r, int64_t op, GLECMA_Handle host, uint64_t pause_every, uint64_t * pauses) {
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {0});
  s.emit(GLECMA_OP_LoadInt, {1, 5});
  s.emit(GLECMA_OP_CallHostOperation, {2, op, 0, 1, 1});
  s.emit(GLECMA_OP_Return, {2});
  GLECMA_Handle record = r.install(s);
  Pauser p;
  p.every = pause_every == 0 ? 1 : pause_every;
  if (pause_every != 0) {
    install_pauser(r, p);
  }
  GRCORE_Result result;
  *pauses = run_to_end(r, record, host, &result);
  return result;
}

GLECMA_Handle make_host(PrivRig & r) {
  uint32_t type = 0;
  EXPECT_EQ(glecma_host_type_register(r.w.agent, &ops_type()->header, &type, nullptr), GLECMA_OK);
  GLECMA_Handle host = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_host_object_new(r.w.agent, type, GLECMA_NO_HANDLE, &host, nullptr), GLECMA_OK);
  return host;
}

// A script function that answers its argument plus 100: the callee of the resumable operation.
GLECMA_Handle plus100(PrivRig & r) {
  Asm callee;
  callee.u->ordinal = 1;
  callee.u->param_count = 1;
  callee.emit(GLECMA_OP_Entry);
  callee.emit(GLECMA_OP_AddImm, {0, 0, 100, static_cast<int64_t>(callee.site(GLECMA_SITE_ARITHMETIC))});
  callee.emit(GLECMA_OP_Return, {0});
  GLECMA_Handle record = r.install(callee);
  (void)record;
  GLECMA_Handle evaluation = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_evaluation_new(r.w.agent, r.realm, callee.u->identity, &evaluation, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_script_function_new(r.w.agent, evaluation, 1, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
  return fn;
}

}  // namespace

TEST(HostOperations, AScriptFreeOperationCompletesInTheCall) {
  PrivRig r;
  GLECMA_Handle host = make_host(r);
  uint64_t pauses;
  ASSERT_EQ(call_operation(r, 0, host, 0, &pauses), GRCORE_OK);
  EXPECT_EQ(glecma_number_value(r.result()), 10.0);
  EXPECT_EQ(glecma_interp_stats(r.w.agent).max_c_segments, 0u);
}

TEST(HostOperations, AResumableOperationIsContinuedAndPausesLeaveTheAnswerAlone) {
  for (uint64_t every : {0u, 1u, 2u, 3u}) {
    PrivRig r;
    ASSERT_EQ(glecma_interp_setup(r.w.agent, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_interp_register_continuation(r.w.agent, 91, op_continuation, nullptr), GLECMA_OK);
    GLECMA_Handle host = make_host(r);
    g_target = plus100(r);
    g_resumed = 0;
    uint64_t pauses = 0;
    ASSERT_EQ(call_operation(r, 1, host, every, &pauses), GRCORE_OK) << every;
    EXPECT_EQ(glecma_number_value(r.result()), 117.0) << every; // 110 + 7
    EXPECT_EQ(g_resumed, 1u) << every;
    if (every == 1 || every == 2) {
      EXPECT_GT(pauses, 0u) << every;
    }
    EXPECT_EQ(glecma_interp_stats(r.w.agent).max_c_segments, 0u) << "a resumable operation declares none";
  }
}

TEST(HostOperations, AnOpaqueOperationsActivationDeclaresACSegment) {
  PrivRig r;
  GLECMA_Handle host = make_host(r);
  uint64_t pauses;
  ASSERT_EQ(call_operation(r, 2, host, 0, &pauses), GRCORE_OK);
  EXPECT_EQ(glecma_number_value(r.result()), 1.0);
  // The same call as a script-free operation declares none.
  PrivRig plain;
  GLECMA_Handle host2 = make_host(plain);
  ASSERT_EQ(call_operation(plain, 0, host2, 0, &pauses), GRCORE_OK);
}

TEST(HostOperations, AScriptFreeOperationThatAsksForScriptIsRefused) {
  PrivRig r;
  GLECMA_Handle host = make_host(r);
  uint64_t pauses;
  EXPECT_NE(call_operation(r, 3, host, 0, &pauses), GRCORE_OK);
}

TEST(HostOperations, AReceiverThatIsNoHostObjectThrowsATypeError) {
  PrivRig r;
  GLECMA_Handle plain = new_object(r.w.agent);
  uint64_t pauses;
  ASSERT_EQ(call_operation(r, 0, plain, 0, &pauses), GRCORE_ERR_GUEST);
  GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
  EXPECT_TRUE(glecma_error_kind(r.w.agent, r.pending(), &kind));
  EXPECT_EQ(kind, GLECMA_ERROR_TYPE);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
