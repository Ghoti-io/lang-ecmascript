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

// A refusal of the budget is never an exception a script could catch.
//
// Ordinary budgets, with nothing armed: a program whose one operand is large runs with every amount of room, and each
// refusal is a pause, after which the run goes on to its answer.

#include "../script_machine.h"

#include "../machine_copies.h"
#include "../object_helpers.h"

#include "interp/jobs.h"
#include "object/error_stack.h"
#include "object/host.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace glecma_test;

namespace {

// What the host saw. A reading method of a host object may be asked again and is not counted (object/host.h).
enum Effect { REQUESTED, CALLED, HOST_CALL, HOST_CONSTRUCT, SET, DEFINE, DELETE, SET_PROTO, PREVENT, WATCHED, CALLBACK_MADE,
  CALLBACK_ENTERED, CALLBACK_LEFT, REJECTION, EFFECTS };
std::array<uint32_t, EFFECTS> g_seen;

std::string seen_text() {
  std::string s;
  for (uint32_t n : g_seen) {
    s += (s.empty() ? " host " : ",") + std::to_string(n);
  }
  return s;
}

// A resumable host function: it counts, and asks for a call of its first argument, whose answer is its own.
GLECMA_Result requests(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle arguments, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Value f = GLECMA_UNDEFINED;
  GLECMA_Handle callee = GLECMA_NO_HANDLE, args = GLECMA_NO_HANDLE, saved = GLECMA_NO_HANDLE;
  (void)glecma_slots_get(agent, arguments, 0, &f);
  if (!glecma_is_callable(agent, f)) {
    return glecma_done_value(agent, out, glecma_number(1), failure);
  }
  GLECMA_Result s = glecma_handle_new(agent, f, &callee, failure);
  if (s == GLECMA_OK) {
    s = glecma_slots_new(agent, 0, &args, failure);
  }
  if (s == GLECMA_OK) {
    s = glecma_slots_new(agent, 0, &saved, failure);
  }
  if (s == GLECMA_OK) {
    s = glecma_interp_request_call(agent, callee, args, 77, 0, saved, out, failure);
  }
  g_seen[REQUESTED] += s == GLECMA_OK ? 1u : 0u;
  return s;
}

GLECMA_Result continuation(GLECMA_Agent * agent, const GLECMA_Resume * resume, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return glecma_done_value(agent, out, get(agent, resume->delivered), failure);
}

GLECMA_Result counts(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  g_seen[CALLED]++;
  return glecma_done_value(agent, out, glecma_number(1), failure);
}

// The methods of the host object H: the Ordinary ones, counted when they have done something.
GLECMA_Result counted(Effect e, GLECMA_Result r, const GLECMA_Outcome * out) {
  g_seen[e] += r == GLECMA_OK && out->completion == GLECMA_DONE && out->boolean ? 1u : 0u;
  return r;
}
GLECMA_Result host_set(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle v, GLECMA_Handle rec,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  return counted(SET, glecma_ordinary_set(a, o, k, v, rec, out, f), out);
}
GLECMA_Result host_define(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, const GLECMA_PropertyDescriptor * d,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  return counted(DEFINE, glecma_ordinary_define_own_property(a, o, k, d, out, f), out);
}
GLECMA_Result host_delete(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Outcome * out, GLECMA_Failure * f) {
  return counted(DELETE, glecma_ordinary_delete_property(a, o, k, out, f), out);
}
GLECMA_Result host_set_proto(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle p, GLECMA_Outcome * out, GLECMA_Failure * f) {
  return counted(SET_PROTO, glecma_ordinary_set_prototype_of(a, o, p, out, f), out);
}
GLECMA_Result host_prevent(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Outcome * out, GLECMA_Failure * f) {
  return counted(PREVENT, glecma_ordinary_prevent_extensions(a, o, out, f), out);
}
GLECMA_Result host_call(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out, GLECMA_Failure * f) {
  g_seen[HOST_CALL]++;
  return glecma_done_value(a, out, glecma_number(10), f);
}
// A constructor that has its effect and then allocates what it answers.
GLECMA_Result host_construct(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  g_seen[HOST_CONSTRUCT]++;
  GLECMA_Handle made = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE, one = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_object_new(a, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &made, f);
  if (r == GLECMA_OK) {
    r = glecma_key_from_latin1(a, reinterpret_cast<const uint8_t *>("made"), 4, &key, f);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(a, glecma_number(100), &one, f);
  }
  GLECMA_PropertyDescriptor d{};
  d.fields = GLECMA_DESC_VALUE;
  d.value = one;
  bool ok = false;
  if (r == GLECMA_OK) {
    r = glecma_object_define_own_property(a, made, key, &d, &ok, f);
  }
  return r == GLECMA_OK ? glecma_done_value(a, out, get(a, made), f) : r;
}

GLECMA_HostType host_type(const char * name, bool callable) {
  GLECMA_HostType t{};
  t.header = GRCORE_HostType GRCORE_HOST_TYPE_INIT(name, 1);
  t.table.table_size = sizeof(GLECMA_HostTable);
  t.table.methods.size = sizeof(GLECMA_ObjectMethods);
  t.table.methods.set = host_set;
  t.table.methods.define_own_property = host_define;
  t.table.methods.delete_property = host_delete;
  t.table.methods.set_prototype_of = host_set_proto;
  t.table.methods.prevent_extensions = host_prevent;
  t.table.methods.call = callable ? host_call : nullptr;
  t.table.methods.construct = callable ? host_construct : nullptr;
  return t;
}

void watch_hook(void *, GLECMA_Agent *, const GLECMA_WatchAccess *) { g_seen[WATCHED]++; }
GLECMA_Value callback_hook(void *, GLECMA_Agent *, GLECMA_Value) {
  g_seen[CALLBACK_MADE]++;
  return glecma_number(3);
}
void enter_hook(void *, GLECMA_Agent *, GLECMA_Value) { g_seen[CALLBACK_ENTERED]++; }
void leave_hook(void *, GLECMA_Agent *, GLECMA_Value) { g_seen[CALLBACK_LEFT]++; }
void rejection_hook(void *, GLECMA_Agent *, GLECMA_Value, bool, GLECMA_Value) { g_seen[REJECTION]++; }

struct Program {
  const char * source;
  const char * query = ""; // read after the run; "" for the completion value
  bool native = false;     // a built-in whose C code the call runs directly: a refusal in it ends the run
};

// The machine of every program: the host's functions and objects, a watched property and a watched `length`.
struct Rig {
  Machine m;
  explicit Rig(const WorldConfig & config) : m(config) {
    static const GLECMA_Native asks = {sizeof(GLECMA_Native), 1, "host", requests};
    static const GLECMA_Native simple = {sizeof(GLECMA_Native), 0, "plain", counts};
    static GLECMA_HostType object_type = host_type("refusals_object", false), callable_type = host_type("refusals_callable", true);
    GLECMA_Agent * a = m.w.agent;
    EXPECT_EQ(glecma_interp_register_continuation(a, 77, continuation, nullptr), GLECMA_OK);
    GLECMA_Handle h = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_native_function_new(a, &asks, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_OK);
    Global("host", h);
    EXPECT_EQ(glecma_native_function_new(a, &simple, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_OK);
    Global("plain", h);
    uint32_t type = 0;
    EXPECT_EQ(glecma_realm_intrinsic(a, m.realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &proto, nullptr, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_host_type_register(a, &object_type.header, &type, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_host_object_new(a, type, proto, &h, nullptr), GLECMA_OK);
    Global("H", h);
    EXPECT_EQ(glecma_host_type_register(a, &callable_type.header, &type, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_host_object_new(a, type, proto, &h, nullptr), GLECMA_OK);
    Global("C", h);
    // The built-in image is read here: its reading is swept by the realm's own tests.
    EXPECT_EQ(m.Run("var W = {p: 0}, L = [1]; [1].map((x) => x); undefined;").result, GRCORE_OK);
    Watch("W", "p");
    Watch("L", "length");
    GLECMA_InternalHooks hooks{};
    hooks.size = sizeof(hooks);
    hooks.watch = watch_hook;
    hooks.make_job_callback = callback_hook;
    hooks.job_callback_enter = enter_hook;
    hooks.job_callback_leave = leave_hook;
    hooks.promise_rejection = rejection_hook;
    EXPECT_EQ(glecma_agent_set_internal_hooks(a, &hooks), GLECMA_OK);
    m.keep_pending = true;
    g_seen.fill(0);
  }
  void Global(const char * name, GLECMA_Handle value) {
    GLECMA_Handle global = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
    ASSERT_TRUE(define(m.w.agent, global, name_key(m.w.agent, name), data_desc(value)));
  }
  void Watch(const char * object, const char * key) {
    const Ran r = m.Run(std::string(object) + ";");
    bool found = false;
    ASSERT_EQ(glecma_watch_set(m.w.agent, hold(m.w.agent, r.value), name_key(m.w.agent, key), GLECMA_WATCH_WRITE, &found, nullptr),
        GLECMA_OK);
    ASSERT_TRUE(found);
  }
};

bool set_in(const char * name) {
  const char * v = std::getenv(name);
  return v != nullptr && v[0] != '\0' && std::strcmp(v, "0") != 0;
}
bool dense() { return set_in("GLECMA_TEST_DENSE"); }

Copies<Rig> rigs() {
  WorldConfig config;
  config.reserve = 0;
  return Copies<Rig>([config] { return std::make_unique<Rig>(config); });
}

// One operand of each is large.
const Program large[] = {
    {"'a'.repeat(1 << 20).length;"},
    {"'ab'.padStart(1 << 20, 'xyz').length;"},
    {"var s = 'a'; for (var i = 0; i < 20; i++) s += s; s.charCodeAt(5) + s.length;"},
    {"var s = 'a'; for (var i = 0; i < 20; i++) s += s; (s < s + 'b') + s.length;"},
    {"(7n ** 60000n).toString().length;"},
    {"(7n ** 300000n) % 1000n + '';"},
    {"(1n << 4000000n) > 1n;"},
    {"BigInt('0x' + 'f'.repeat(400000)) > 1n;"},
    {"encodeURIComponent('\\u00e9'.repeat(100000)).length;"},
    {"escape('\\u00e9'.repeat(100000)).length;"},
    {"decodeURIComponent('%41'.repeat(100000)).length;"},
    {"(10n ** 9000n).toLocaleString().length;"},
    {"'\\u00e9'.repeat(200000).toUpperCase().length;"},
    {"'e\\u0301'.repeat(100000).normalize('NFC').length;"},
    {"'ab'.repeat(200000).replaceAll('b', 'cde').length;"},
    {"'a,b'.repeat(50000).split(',').join(';').length;"},
    {"String.fromCharCode.apply(null, Array(60000).fill(233)).length;", "", true},
    {"'x' + '<'.repeat(300000).anchor('n').length;"},
};

class LargeOperand : public ::testing::TestWithParam<size_t> {};

}  // namespace

// Nothing is armed: the budget itself refuses, with `room` bytes left, and is raised at the pause. A kernel that reads any
// limit as a cap of its own throws a RangeError instead, which a script could catch.
TEST_P(LargeOperand, MeetsTheBudgetAsAPauseAndNeverAsACap) {
  const Program & program = large[GetParam()];
  Copies<Rig> machines = rigs();
  const std::string expected =
      machines.step([&](Rig & rig, StepResult & out) { out.text = rig.m.Run(program.source).text; }).text;
  ASSERT_NE(expected, "") << program.source;
  uint64_t paused = 0;
  for (uint64_t room = 4096; room < (uint64_t{8} << 20) && !HasFailure(); room += room / (tortured() ? 1 : dense() ? 12 : 5)) {
    const StepResult out = machines.step([&](Rig & rig, StepResult & result) {
      rig.m.room = room;
      const Ran r = rig.m.Run(program.source);
      result.n[0] = rig.m.pauses;
      if (program.native && r.result != GRCORE_OK && r.result != GRCORE_ERR_GUEST) {
        EXPECT_EQ(grcore_context_unwind_reason(rig.m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY);
        EXPECT_EQ(r.reason, GLECMA_REASON_NONE);
        result.n[0] = 1;
        result.text = expected;
        return;
      }
      EXPECT_EQ(r.result, GRCORE_OK) << (r.result == GRCORE_ERR_GUEST ? rig.m.ThrownText(r.thrown) : "ended");
      result.text = r.text;
    });
    EXPECT_EQ(out.text, expected) << "room " << room << ": " << program.source;
    paused += out.n[0] != 0;
  }
  EXPECT_GT(paused, 0u) << program.source;
}

INSTANTIATE_TEST_SUITE_P(Programs, LargeOperand, ::testing::Range(size_t{0}, sizeof(large) / sizeof(large[0])));

// An error whose message has the greatest length a string may have: the header and the frames do not fit after it, and
// that is not a refusal of anything the program asked for.
TEST(Refusals, AnErrorsStackLeavesOutWhatDoesNotFitAfterItsMessage) {
  Machine m;
  EXPECT_EQ(m.Run("function f(n) { return new Error('a'.repeat(n)); } f(1).message;").text, "a");
  m.w.agent->options[GLECMA_OPTION_STRING_UNITS] = 2000;
  for (const char * n : {"2000", "1999", "1990", "1980", "100"}) {
    const Ran r = m.Run(std::string("var e = f(") + n + "); e.message.length + ',' + (e.stack.length > 0 && e.stack.length <= 2000);");
    EXPECT_EQ(r.result, GRCORE_OK) << n << " reason " << static_cast<int>(r.reason);
    EXPECT_EQ(r.text, std::string(n) + ",true");
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
