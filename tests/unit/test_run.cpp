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

// Programs compiled from source and run: scopes, bindings, closures, hoisting, the temporal dead zone,
// constructors, the operators, labels and exceptions. Each runs under the engine's collection torture when the
// environment asks for it, and a program that needs a built-in that is not built yet ends the run with the
// internal unsupported reason, never a result.

#include "../agent_fixture.h"
#include "../driver.h"
#include "../parse_test_support.h"

#include "agent/agent_internal.h"
#include "compile/compile.h"
#include "../compile_mode.h"
#include "interp/interp.h"
#include "object/function.h"
#include "realm/realm.h"
#include "string/str.h"
#include "unit/records.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/b/run.h>

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstring>
#include <string>

using namespace glecma_test;

namespace {

using Identity = std::array<uint8_t, GLECMA_IDENTITY_SIZE>;

struct Ran {
  GRCORE_Result result = GRCORE_OK;
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  GLECMA_Value value = GLECMA_UNDEFINED;
  GLECMA_Value thrown = GLECMA_UNDEFINED;
  GLECMA_EngineReason reason = GLECMA_REASON_NONE;
  std::string text; // the value as text when it is a string, a number or a boolean
};

struct Machine {
  World w;
  Scope scope;
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  std::vector<GLECMA_Unit *> units;

  explicit Machine(const WorldConfig & c = WorldConfig()) : w(c), scope(w.agent) {
    EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_set_current(w.agent, realm, nullptr), GLECMA_OK);
  }
  ~Machine() {
    for (auto * u : units) {
      glecma_unit_release(u);
    }
  }

  static std::string Describe(GLECMA_Value v) {
    if (glecma_value_is_number(v)) {
      char b[64];
      double d = glecma_number_value(v);
      if (d == std::floor(d) && std::fabs(d) < 1e15) {
        std::snprintf(b, sizeof b, "%lld", static_cast<long long>(d));
      } else {
        std::snprintf(b, sizeof b, "%.17g", d);
      }
      return b;
    }
    if (glecma_value_is_string(v)) {
      std::string s;
      for (uint32_t i = 0; i < glecma_string_value_length(v); i++) {
        s += static_cast<char>(glecma_string_value_unit_at(v, i));
      }
      return s;
    }
    if (v == GLECMA_TRUE) return "true";
    if (v == GLECMA_FALSE) return "false";
    if (glecma_value_is_undefined(v)) return "undefined";
    if (glecma_value_is_null(v)) return "null";
    return "?";
  }

  // The kind of an error that ended a run, for a failure's message.
  std::string ThrownText(GLECMA_Value v) {
    GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
    if (glecma_error_kind(w.agent, v, &kind)) {
      std::string text = "error kind " + std::to_string(static_cast<int>(kind));
      GLECMA_Handle object = hold(w.agent, v), key = name_key(w.agent, "message");
      bool found = false;
      GLECMA_PropertyDescriptor d{};
      if (glecma_object_get_own_property(w.agent, object, key, &found, &d, nullptr) == GLECMA_OK && found &&
          d.value != GLECMA_NO_HANDLE) {
        text += ": " + Describe(get(w.agent, d.value));
      }
      return text;
    }
    return "a non-error " + Describe(v);
  }

  // Compiles and runs a script; the value is its completion value.
  // A fault kind and count refuse that allocation of the run (as in test_interp's sweep); a pause for memory is answered
  // with the limit the world started with.
  uint64_t pauses = 0;
  bool keep_pending = false; // leave the uncaught exception in the agent for the test to read
  Ran Run(const std::string & source, bool strict = false, GLECMA_FaultKind fault = GLECMA_FAULT_NONE, uint64_t fault_at = 0) {
    Ran out;
    Parsed p = Parse(source, strict);
    EXPECT_EQ(p.result, GLECMA_OK) << source;
    GLECMA_Unit * unit = nullptr;
    GLECMA_Failure failure = {};
    failure.size = sizeof(failure);
    GLECMA_Result c = glecma_test_compile(p.tree, nullptr, nullptr, nullptr, &failure, &unit);
    EXPECT_EQ(c, GLECMA_OK) << source << " : " << failure.message;
    if (c != GLECMA_OK) {
      return out;
    }
    units.push_back(unit);
    GLECMA_Handle record = GLECMA_NO_HANDLE;
    Identity id{};
    std::memcpy(id.data(), unit->identity, id.size());
    EXPECT_EQ(glecma_unit_record_bind(w.agent, realm, id.data(), unit->ordinal, &record, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_unit_record_install(w.agent, record, unit, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_run_prepare_script(w.agent, record, GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
    uint64_t limit = grcore_context_memory_limit(w.ctx);
    if (fault != GLECMA_FAULT_NONE) {
      EXPECT_EQ(glecma_agent_set_alloc_fault(w.agent, fault, fault_at), GLECMA_OK);
    }
    out.result = grcore_run(w.ctx, glecma_agent_entry, w.agent, &out.outcome);
    pauses = 0;
    while (out.result == GRCORE_OK && out.outcome == GRCORE_OUTCOME_PAUSED) {
      pauses++;
      grcore_context_set_memory_bytes(w.ctx, limit);
      out.result = grcore_resume(w.ctx, &out.outcome);
    }
    if (fault != GLECMA_FAULT_NONE) {
      (void)glecma_agent_set_alloc_fault(w.agent, GLECMA_FAULT_NONE, 0);
    }
    out.reason = glecma_interp_reason(w.agent);
    // The host-C-frame statistic: no poll of a program that calls no opaque native sees a declared C segment.
    EXPECT_EQ(glecma_interp_stats(w.agent).max_c_segments, 0u) << source;
    out.value = glecma_agent_root(w.agent, GLECMA_ROOT_RUN_RESULT);
    out.thrown = glecma_agent_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION);
    if (!keep_pending) {
      (void)glecma_agent_set_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
    }
    out.text = Describe(out.value);
    return out;
  }
};

// The completion value of `source` as text, with the run checked to have finished.
std::string Eval(Machine & m, const std::string & source, bool strict = false) {
  Ran r = m.Run(source, strict);
  EXPECT_EQ(r.result, GRCORE_OK) << source << (r.result == GRCORE_ERR_GUEST ? " threw: " + m.ThrownText(r.thrown) : "");
  EXPECT_EQ(r.outcome, GRCORE_OUTCOME_FINISHED) << source << " reason " << static_cast<int>(r.reason);
  return r.text;
}

}  // namespace

TEST(Run, ArithmeticAndLiterals) {
  Machine m;
  EXPECT_EQ(Eval(m, "1 + 2 * 3;"), "7");
  EXPECT_EQ(Eval(m, "7 % 4 + 2 ** 10;"), "1027");
  EXPECT_EQ(Eval(m, "(5 >>> 1) | (1 << 4);"), "18");
  EXPECT_EQ(Eval(m, "-7 >>> 28;"), "15");
  EXPECT_EQ(Eval(m, "1 / 4;"), "0.25");
  EXPECT_EQ(Eval(m, "0.1 + 0.2;"), "0.30000000000000004");
  EXPECT_EQ(Eval(m, "'ab' + 'cd' + 1;"), "abcd1");
  EXPECT_EQ(Eval(m, "1 + 2 + 'x';"), "3x");
  EXPECT_EQ(Eval(m, "'10' - 4;"), "6");
  EXPECT_EQ(Eval(m, "typeof 1;"), "number");
  EXPECT_EQ(Eval(m, "typeof 'a';"), "string");
  EXPECT_EQ(Eval(m, "typeof undefinedName;"), "undefined");
  EXPECT_EQ(Eval(m, "'a' < 'b';"), "true");
  EXPECT_EQ(Eval(m, "1 == '1';"), "true");
  EXPECT_EQ(Eval(m, "null == undefined;"), "true");
  EXPECT_EQ(Eval(m, "null === undefined;"), "false");
  EXPECT_EQ(Eval(m, "!0;"), "true");
}

TEST(Run, VariablesFunctionsAndClosures) {
  Machine m;
  // A binding two environments out: the hop count is the compiler's, and one hop off reads the wrong binding.
  EXPECT_EQ(Eval(m, "function a() { var x = 1; function b() { var y = 20; function c() { return x + y; } "
                    "return c(); } return b(); } a();"),
      "21");
  EXPECT_EQ(Eval(m, "function a() { var x = 1; function b() { var y = 20; function c() { var z = 300; "
                    "return function() { return x + y + z; }; } return c()(); } return b(); } a();"),
      "321");
  EXPECT_EQ(Eval(m, "var a = 1; let b = 2; a + b;"), "3");
  EXPECT_EQ(Eval(m, "function f(x, y) { return x + y; } f(3, 4);"), "7");
  EXPECT_EQ(Eval(m, "function mk() { var n = 0; return function() { n = n + 1; return n; }; } "
                    "var c = mk(); c(); c(); c();"),
      "3");
  EXPECT_EQ(Eval(m, "function fact(n) { return n < 2 ? 1 : n * fact(n - 1); } fact(10);"), "3628800");
  EXPECT_EQ(Eval(m, "var add = (a, b) => a + b; add(20, 22);"), "42");
  EXPECT_EQ(Eval(m, "function outer() { var x = 5; var f = () => x * 2; x = 6; return f(); } outer();"), "12");
}

TEST(Run, HoistingAndTheTemporalDeadZone) {
  Machine m;
  EXPECT_EQ(Eval(m, "hoisted(); function hoisted() { return 5; }"), "5");
  EXPECT_EQ(Eval(m, "function t() { return typeof v; var v = 1; } t();"), "undefined");
  Ran r = m.Run("function g() { return x; let x = 1; } g();");
  EXPECT_EQ(r.result, GRCORE_ERR_GUEST);
  Ran r2 = m.Run("let y = 1; { y; let y2 = 2; } y;");
  EXPECT_EQ(r2.result, GRCORE_OK);
  Ran r3 = m.Run("const k = 1; k = 2;");
  EXPECT_EQ(r3.result, GRCORE_ERR_GUEST);
}

TEST(Run, ControlFlow) {
  Machine m;
  EXPECT_EQ(Eval(m, "var s = 0; for (var i = 0; i < 10; i++) { if (i == 5) continue; if (i > 7) break; s += i; } s;"),
      "23");
  EXPECT_EQ(Eval(m, "var t = 0; outer: for (var i = 0; i < 4; i++) { for (var j = 0; j < 4; j++) { "
                    "if (j == 2) continue outer; if (i == 3) break outer; t++; } } t;"),
      "6");
  EXPECT_EQ(Eval(m, "var n = 0; while (n < 5) n++; n;"), "5");
  EXPECT_EQ(Eval(m, "var d = 0; do { d++; } while (d < 3); d;"), "3");
  EXPECT_EQ(Eval(m, "var w; switch (2) { case 1: w = 'a'; break; case 2: w = 'b'; case 3: w = 'c'; break; "
                    "default: w = 'z'; } w;"),
      "c");
  EXPECT_EQ(Eval(m, "for (let i = 0; i < 0; i++) {} var out = 0; "
                    "for (let i = 0; i < 3; i++) { out += i; } out;"),
      "3");
}

TEST(Run, ClosuresInLoopsCaptureEachIteration) {
  Machine m;
  EXPECT_EQ(Eval(m, "var a, b, c; for (let i = 0; i < 3; i++) { var f = function() { return i; }; "
                    "if (i == 0) a = f; if (i == 1) b = f; if (i == 2) c = f; } a() * 100 + b() * 10 + c();"),
      "12");
}

TEST(Run, ExceptionsAndTheEnvironmentTheyUnwindTo) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { throw 7; } catch (e) { r = e + 1; } r;"), "8");
  EXPECT_EQ(Eval(m, "function f() { throw 'boom'; } var m; try { f(); } catch (e) { m = e; } m;"), "boom");
  EXPECT_EQ(Eval(m, "var got = 0; try { let z = 1; { let q = 2; var fnq = function() { return q; }; "
                    "throw 1; } } catch (e) { got = e; } got;"),
      "1");
  // The handler runs in the environment it was entered from: a captured binding of the function is read after the
  // throw left a block whose own captured binding had made an environment.
  EXPECT_EQ(Eval(m, "function outer() { let a = 5; let g = function() { return a; }; "
                    "try { let q = 2; let h = function() { return q; }; throw 1; } "
                    "catch (e) { return a + e + g(); } } outer();"),
      "11");
  Ran r = m.Run("throw 'uncaught';");
  EXPECT_EQ(r.result, GRCORE_ERR_GUEST);
}

// try/finally (clause 14.15): every way out of the protected blocks runs the finalizer once, an abrupt completion of
// the finalizer replaces the pending one, and the completion value of the statement is the block's.
TEST(Run, FinallyRunsOnEveryWayOut) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r = ''; try { r += 'a'; } finally { r += 'b'; } r;"), "ab");
  EXPECT_EQ(Eval(m, "var r = ''; try { try { throw 1; } finally { r += 'f'; } } catch (e) { r += e; } r;"), "f1");
  EXPECT_EQ(Eval(m, "var r = ''; try { throw 'x'; } catch (e) { r += e; } finally { r += 'f'; } r;"), "xf");
  EXPECT_EQ(Eval(m, "var r = ''; try { try { throw 'x'; } catch (e) { throw e + 'y'; } finally { r += 'f'; } } "
                    "catch (e2) { r += e2; } r;"),
      "fxy");
  // A return runs the finalizer first, and the finalizer's own return replaces it.
  EXPECT_EQ(Eval(m, "var r = 0; function f() { try { return 1; } finally { r += 10; } } f() + r;"), "11");
  EXPECT_EQ(Eval(m, "function f() { try { return 1; } finally { return 2; } } f();"), "2");
  EXPECT_EQ(Eval(m, "function f() { try { throw 1; } finally { return 2; } } f();"), "2");
  EXPECT_EQ(Eval(m, "function f() { try { return 1; } finally { throw 'late'; } } var r; try { f(); } "
                    "catch (e) { r = e; } r;"),
      "late");
  EXPECT_EQ(Eval(m, "function f() { try { throw 1; } catch (e) { return e + 1; } finally { r = 'done'; } } "
                    "var r; f() + r;"),
      "2done");
  // Loops: break and continue through finally blocks, the count of finalizers run.
  EXPECT_EQ(Eval(m, "var r = 0; for (var i = 0; i < 4; i++) { try { if (i == 1) continue; if (i == 3) break; r += 1; } "
                    "finally { r += 10; } } r;"),
      "42");
  EXPECT_EQ(Eval(m, "var r = ''; a: { try { r += '1'; break a; } finally { r += '2'; } r += 'never'; } r;"), "12");
  // Nested finalizers run inside out, and an exit carries through each.
  EXPECT_EQ(Eval(m, "var r = ''; function f() { try { try { return 'v'; } finally { r += 'a'; } } finally { r += 'b'; } } "
                    "f() + r;"),
      "vab");
  EXPECT_EQ(Eval(m, "var r = ''; o: for (var i = 0; i < 3; i++) { for (var j = 0; j < 3; j++) { try { try { "
                    "if (j == 1) continue o; r += j; } finally { r += 'x'; } } finally { r += 'y'; } } } r;"),
      "0xy" "xy" "0xy" "xy" "0xy" "xy");
  // The environment a break leaves is popped before the finalizer runs.
  EXPECT_EQ(Eval(m, "var r = 0; for (var i = 0; i < 2; i++) { let q = i; var g = function() { return q; }; "
                    "try { break; } finally { r = g() + 5; } } r;"),
      "5");
  // The completion value of the statement is the block's (or the catch clause's), never the finalizer's.
  EXPECT_EQ(Eval(m, "try { 2; } finally { 3; }"), "2");
  EXPECT_EQ(Eval(m, "try { throw 1; } catch (e) { 4; } finally { 5; }"), "4");
  // A nested try inside a try block: the handler table stays sorted by start.
  EXPECT_EQ(Eval(m, "var r = ''; try { try { throw 1; } catch (e) { r += 'i'; throw 2; } } catch (e2) { r += e2; } r;"),
      "i2");
  EXPECT_EQ(Eval(m, "var r = ''; try { try { throw 1; } finally { try { throw 3; } catch (z) { r += z; } } } "
                    "catch (e) { r += e; } r;"),
      "31");
}

// An uncaught exception is not a GLECMA_Result: the run answers runtime-core's GRCORE_ERR_GUEST, the thrown value is the
// agent's pending exception, the failure record carries the throw site, and no run can be prepared until the host
// has dropped it.
TEST(Run, AnUncaughtExceptionIsTheGuestResultAndBlocksTheNextRun) {
  Machine m;
  m.keep_pending = true;
  Ran r = m.Run("var a = 1;\nfunction f() {\n  throw 'boom';\n}\nvar b = 2;\nf();\n");
  ASSERT_EQ(r.result, GRCORE_ERR_GUEST);
  GLECMA_Handle thrown = GLECMA_NO_HANDLE;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_run_uncaught(m.w.agent, &thrown, &failure), GLECMA_OK);
  EXPECT_EQ(Machine::Describe(get(m.w.agent, thrown)), "boom");
  // The record's result is the runtime-core number, and its location is the throw site (line 3 of the text), not the
  // call (line 6).
  EXPECT_EQ(failure.result, static_cast<uint32_t>(GRCORE_ERR_GUEST));
  EXPECT_EQ(failure.location.line, 3u);
  uint32_t record = 0, offset = 0;
  EXPECT_TRUE(glecma_run_uncaught_site(m.w.agent, &record, &offset));
  // Preparing another run while the exception is pending is refused, and nothing is pushed.
  Parsed p = Parse("1;", false);
  GLECMA_Unit * unit = nullptr;
  ASSERT_EQ(glecma_test_compile(p.tree, nullptr, nullptr, nullptr, nullptr, &unit), GLECMA_OK);
  m.units.push_back(unit);
  GLECMA_Handle rec = GLECMA_NO_HANDLE;
  Identity id{};
  std::memcpy(id.data(), unit->identity, id.size());
  ASSERT_EQ(glecma_unit_record_bind(m.w.agent, m.realm, id.data(), unit->ordinal, &rec, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_unit_record_install(m.w.agent, rec, unit, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_run_prepare_script(m.w.agent, rec, GLECMA_NO_HANDLE, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(m.w.ctx)), 0u);
  ASSERT_EQ(glecma_run_clear_uncaught(m.w.agent), GLECMA_OK);
  EXPECT_FALSE(glecma_run_uncaught_site(m.w.agent, &record, &offset));
  EXPECT_EQ(glecma_run_uncaught(m.w.agent, &thrown, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_run_prepare_script(m.w.agent, rec, GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
}

// A site is where the exception was first thrown: through a finally, which holds it and rethrows it, and through the
// frames of the calls it unwinds.
TEST(Run, TheThrowSiteSurvivesAFinallyAndTheFramesItUnwinds) {
  Machine m;
  m.keep_pending = true;
  Ran r = m.Run("function g() {\n  try {\n    throw 1;\n  } finally {\n    var x = 2;\n  }\n}\n\ng();\n");
  ASSERT_EQ(r.result, GRCORE_ERR_GUEST);
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_run_uncaught(m.w.agent, nullptr, &failure), GLECMA_OK);
  EXPECT_EQ(failure.location.line, 3u);
  EXPECT_EQ(failure.location.column, 4u);
  ASSERT_EQ(glecma_run_clear_uncaught(m.w.agent), GLECMA_OK);
  // A catch takes the exception: a later throw has its own site, whether it is a throw statement or an error the
  // engine raises (a call of a number).
  ASSERT_EQ(glecma_run_clear_uncaught(m.w.agent), GLECMA_OK);
  r = m.Run("try {\n  throw 1;\n} catch (e) {\n}\nthrow 2;\n");
  ASSERT_EQ(r.result, GRCORE_ERR_GUEST);
  ASSERT_EQ(glecma_run_uncaught(m.w.agent, nullptr, &failure), GLECMA_OK);
  EXPECT_EQ(failure.location.line, 5u);
  ASSERT_EQ(glecma_run_clear_uncaught(m.w.agent), GLECMA_OK);
  r = m.Run("try {\n  throw 1;\n} catch (e) {\n}\nvar u = 1;\nu();\n");
  ASSERT_EQ(r.result, GRCORE_ERR_GUEST);
  ASSERT_EQ(glecma_run_uncaught(m.w.agent, nullptr, &failure), GLECMA_OK);
  EXPECT_EQ(failure.location.line, 6u);
}

// Throw and rethrow are throw points, not work: no fuel is charged for them (the poll they take is the cost).
TEST(Run, ThrowAndRethrowChargeNoFuel) {
  EXPECT_EQ(glecma_op_info(GLECMA_OP_Throw)->cost, 0u);
  EXPECT_EQ(glecma_op_info(GLECMA_OP_Rethrow)->cost, 0u);
}

// Memory exhaustion is never catchable and runs no finalizer (clause 14.15 is about completions, and a refused
// allocation is not one: the run is unwound, not thrown through). Every allocation of the protected block is refused in
// turn: when the run is unwound inside the block, neither the catch clause nor the finalizer has run.
TEST(Run, MemoryExhaustionIsNeverCatchableNorFinalized) {
  const std::string program =
      "var ended = 0, caught = 0, fin = 0;\n"
      "try {\n"
      "  var o = {a: 1}; var s = 'x' + 1 + o.a; var f = function() { return o; }; var p = {b: f, c: o.a + 1};\n"
      "  ended = 1;\n"
      "} catch (e) { caught = 1; } finally { fin = 1; }\n";
  uint64_t unwound_inside = 0;
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
    for (uint64_t n = 1; n <= 400; n++) {
      WorldConfig c;
      c.reserve = 0;
      Machine m(c);
      Ran r = m.Run(program, false, kind, n);
      if (r.result == GRCORE_OK) {
        continue;
      }
      EXPECT_EQ(grcore_context_unwind_reason(m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << "kind " << kind << " n " << n;
      GLECMA_Handle global = GLECMA_NO_HANDLE;
      ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
      auto read = [&](const char * name) {
        bool found = false;
        GLECMA_PropertyDescriptor d{};
        GLECMA_Handle key = name_key(m.w.agent, name);
        if (glecma_object_get_own_property(m.w.agent, global, key, &found, &d, nullptr) != GLECMA_OK || !found ||
            d.value == GLECMA_NO_HANDLE) {
          return 0.0;
        }
        GLECMA_Value v = get(m.w.agent, d.value);
        return glecma_value_is_number(v) ? glecma_number_value(v) : 0.0;
      };
      if (read("ended") == 0.0) {
        unwound_inside++;
        EXPECT_EQ(read("caught"), 0.0) << "kind " << kind << " n " << n;
        EXPECT_EQ(read("fin"), 0.0) << "kind " << kind << " n " << n;
      }
    }
  }
  EXPECT_GT(unwound_inside, 0u);
}

// Every allocation of a run that uses the instructions of this story refused in turn, as a budget refusal and as an
// out-of-memory refusal: each run finishes with the right answer (a budget refusal pauses for memory and the step is run
// again) or ends with the memory unwind, with nothing left on the stack and nothing a script could catch.
TEST(Run, EveryAllocationOfTheStoryInstructionsRefusedInTurn) {
  const std::string program =
      "function F(a) { this.v = a; } var o = new F(3); function mk(x) { return function() { return x + 1; }; } "
      "var s = 'a' + 1 + o.v; function g(a) { arguments[0] = 4; return a; } function u(a) { 'use strict'; "
      "return arguments.length; } let c = mk(2)(); const k = {m() { return 1; }, n: 2}; "
      "c + g(1) + (s === 'a13' ? 3 : 0) + u(1, 2) + k.m() + k.n;";
  // 3 + 4 + 3 + 2 + 1 + 2
  uint64_t unwound = 0, clean = 0, paused = 0;
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
    for (uint64_t n = 1; n <= 700; n++) {
      WorldConfig c;
      c.reserve = 0;
      Machine m(c);
      Ran r = m.Run(program, false, kind, n);
      if (r.result == GRCORE_OK) {
        EXPECT_EQ(r.text, "15") << "kind " << kind << " n " << n;
        (m.pauses > 0 ? paused : clean)++;
      } else {
        EXPECT_EQ(grcore_context_unwind_reason(m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << "kind " << kind << " n " << n
                                                                                      << " result " << r.result;
        EXPECT_TRUE(glecma_value_is_undefined(r.thrown)) << "n " << n;
        EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(m.w.ctx)), 0u);
        unwound++;
      }
    }
  }
  EXPECT_GT(unwound, 0u);
  EXPECT_GT(clean, 0u);
  (void)paused;
}

TEST(Run, TheConversionFastPaths) {
  Machine m;
  EXPECT_EQ(Eval(m, "'' + 0.1;"), "0.1");
  EXPECT_EQ(Eval(m, "'' + 1e21;"), "1e+21");
  EXPECT_EQ(Eval(m, "'' + 123456789012;"), "123456789012");
  EXPECT_EQ(Eval(m, "'' + -0;"), "0");
  EXPECT_EQ(Eval(m, "'' + (1 / 3);"), "0.3333333333333333");
  EXPECT_EQ(Eval(m, "'' + 1e-7;"), "1e-7");
  EXPECT_EQ(Eval(m, "'' + (0 / 0);"), "NaN");
  EXPECT_EQ(Eval(m, "'' + (1 / 0);"), "Infinity");
  EXPECT_EQ(Eval(m, "+'  12  ';"), "12");
  EXPECT_EQ(Eval(m, "+'0x1f';"), "31");
  EXPECT_EQ(Eval(m, "+'0b101';"), "5");
  EXPECT_EQ(Eval(m, "+'0o17';"), "15");
  EXPECT_EQ(Eval(m, "+'';"), "0");
  EXPECT_EQ(Eval(m, "'' + (+'abc');"), "NaN");
  EXPECT_EQ(Eval(m, "+'1e3';"), "1000");
  EXPECT_EQ(Eval(m, "'' + (+'-Infinity');"), "-Infinity");
  EXPECT_EQ(Eval(m, "'' + (+'1_0');"), "NaN");
  EXPECT_EQ(Eval(m, "'3' * '4';"), "12");
  EXPECT_EQ(Eval(m, "+true + +null;"), "1");
  EXPECT_EQ(Eval(m, "'' + (+undefined);"), "NaN");
  // An object operand takes the general path, the image's routine: its valueOf runs.
  EXPECT_EQ(Eval(m, "var seen = 0; var o = {valueOf: function() { seen = 1; return 2; }}; (o + 1) + ':' + seen;"), "3:1");
}

// The operators over objects: each converts in the order of its clause, through the routines of the image.
TEST(Run, TheOperatorsOverObjectsConvertInOrder) {
  Machine m;
  const std::string setup =
      "var log = ''; var a = {valueOf: function() { log += 'a'; return 6; }}; "
      "var b = {valueOf: function() { log += 'b'; return 3; }}; ";
  EXPECT_EQ(Eval(m, setup + "(a - b) + log;"), "3ab");
  EXPECT_EQ(Eval(m, "log = ''; (a * b) + ':' + log;"), "18:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a / b) + ':' + log;"), "2:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a % b) + ':' + log;"), "0:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a ** b) + ':' + log;"), "216:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a & b) + ':' + log;"), "2:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a | b) + ':' + log;"), "7:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a ^ b) + ':' + log;"), "5:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a << b) + ':' + log;"), "48:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a >> b) + ':' + log;"), "0:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a >>> b) + ':' + log;"), "0:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a + b) + ':' + log;"), "9:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a < b) + ':' + log;"), "false:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a > b) + ':' + log;"), "true:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a <= b) + ':' + log;"), "false:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a >= b) + ':' + log;"), "true:ab");
  EXPECT_EQ(Eval(m, "log = ''; (a < 7) + ':' + log;"), "true:a");
  EXPECT_EQ(Eval(m, "log = ''; (a + 1) + ':' + log;"), "7:a");
  EXPECT_EQ(Eval(m, "log = ''; (a - 1) + ':' + log;"), "5:a");
  // A string on one side makes + concatenate; the default hint asks valueOf first.
  EXPECT_EQ(Eval(m, "'x' + a;"), "x6");
  // Unary operators convert with the number hint.
  EXPECT_EQ(Eval(m, "-a;"), "-6");
  EXPECT_EQ(Eval(m, "+a;"), "6");
  EXPECT_EQ(Eval(m, "~a;"), "-7");
  EXPECT_EQ(Eval(m, "var c = a; c++; c;"), "7");
  EXPECT_EQ(Eval(m, "var d = a; --d;"), "5");
}

TEST(Run, TypeofAScriptFunctionIsFunction) {
  Machine m;
  EXPECT_EQ(Eval(m, "var o = {valueOf: function() { return 2; }}; typeof o.valueOf;"), "function");
  EXPECT_EQ(Eval(m, "var k = 'valueOf'; typeof o[k];"), "function");
  EXPECT_EQ(Eval(m, "o.valueOf();"), "2");
}

TEST(Run, LooseEqualityOfAnObjectConvertsItOnlyAgainstAPrimitive) {
  Machine m;
  const std::string setup = "var n = 0; var o = {valueOf: function() { n++; return 2; }}; ";
  EXPECT_EQ(Eval(m, setup + "o == 2;"), "true");
  EXPECT_EQ(Eval(m, "o != 2;"), "false");
  EXPECT_EQ(Eval(m, "o == '2';"), "true");
  EXPECT_EQ(Eval(m, "n = 0; (o == null) + ':' + n;"), "false:0");
  EXPECT_EQ(Eval(m, "n = 0; (o == o) + ':' + n;"), "true:0");
  EXPECT_EQ(Eval(m, "n = 0; (o == {}) + ':' + n;"), "false:0");
  EXPECT_EQ(Eval(m, "n = 0; (3 == o) + ':' + n;"), "false:1");
}

TEST(Run, AnObjectKeyIsConvertedByTheStringHintAfterTheBase) {
  Machine m;
  const std::string setup =
      "var k = {toString: function() { return 'kk'; }, valueOf: function() { return 'v'; }}; var t = {}; ";
  EXPECT_EQ(Eval(m, setup + "t[k] = 5; t.kk;"), "5");
  EXPECT_EQ(Eval(m, "t[k];"), "5");
  EXPECT_EQ(Eval(m, "k in t;"), "true");
  EXPECT_EQ(Eval(m, "delete t[k]; 'kk' in t;"), "false");
  EXPECT_EQ(Eval(m, "var u = {[k]: 7}; u.kk;"), "7");
  EXPECT_EQ(Eval(m, "var z = {}; z[{toString: function() { return 'q'; }}] = 1; z.q;"), "1");
}

TEST(Run, InstanceOfFollowsThePrototypeChainThroughTheImage) {
  Machine m;
  EXPECT_EQ(Eval(m, "function F() {} var f = new F(); f instanceof F;"), "true");
  EXPECT_EQ(Eval(m, "({}) instanceof F;"), "false");
  EXPECT_EQ(Eval(m, "1 instanceof F;"), "false");
  EXPECT_EQ(Eval(m, "try { f instanceof 1; } catch (e) { 'threw'; }"), "threw");
}

TEST(Run, ASpreadCopiesTheOwnEnumerablePropertiesOfAnObject) {
  Machine m;
  EXPECT_EQ(Eval(m, "var s = {a: 1, b: 2}; var t = {...s}; t.a + ':' + t.b;"), "1:2");
  EXPECT_EQ(Eval(m, "var g = {get x() { return 5; }}; var h = {...g}; h.x;"), "5");
  EXPECT_EQ(Eval(m, "var w = {...null, ...undefined, q: 1}; w.q;"), "1");
}

TEST(Run, AnExceptionOfAConversionPropagates) {
  Machine m;
  EXPECT_EQ(Eval(m, "try { ({valueOf: function() { throw 'boom'; }}) * 2; } catch (e) { e; }"), "boom");
  EXPECT_EQ(Eval(m, "try { ({}) + 1 + ({toString: null, valueOf: null}); } catch (e) { 'type'; }"), "type");
}

TEST(Run, ConstructorsAndObjects) {
  Machine m;
  EXPECT_EQ(Eval(m, "function P(x) { this.x = x; } var p = new P(9); p.x;"), "9");
  EXPECT_EQ(Eval(m, "function Q() { return {y: 3}; } var q = new Q(); q.y;"), "3");
  EXPECT_EQ(Eval(m, "var o = {a: 1, b: 2}; o.a + o.b;"), "3");
  EXPECT_EQ(Eval(m, "var o = {m() { return 5; }}; o.m();"), "5");
  EXPECT_EQ(Eval(m, "var o = {k: 1}; o['k'] + ('k' in o ? 10 : 0);"), "11");
  EXPECT_EQ(Eval(m, "var o = {get v() { return 8; }}; o.v;"), "8");
  EXPECT_EQ(Eval(m, "function C() { this.v = 1; } C.prototype.get = function() { return this.v; }; "
                    "new C().get();"),
      "1");
  EXPECT_EQ(Eval(m, "var o = {a: 1}; delete o.a; 'a' in o;"), "false");
}

TEST(Run, ArgumentsObjects) {
  Machine m;
  EXPECT_EQ(Eval(m, "function f() { 'use strict'; return arguments.length; } f(1, 2, 3);"), "3");
  EXPECT_EQ(Eval(m, "function f(a) { 'use strict'; return arguments[1]; } f(1, 2);"), "2");
  // A sloppy function with simple parameters has a mapped object: the parameters and the indices alias.
  EXPECT_EQ(Eval(m, "function f(a) { arguments[0] = 9; return a; } f(1);"), "9");
  EXPECT_EQ(Eval(m, "function f(a) { a = 7; return arguments[0]; } f(1);"), "7");
  EXPECT_EQ(Eval(m, "function f(a) { arguments[0] = 9; return a; } f();"), "undefined");
  EXPECT_EQ(Eval(m, "function f(a) { return arguments.length + arguments[1]; } f(1, 2);"), "4");
  EXPECT_EQ(Eval(m, "function f(a) { delete arguments[0]; arguments[0] = 5; return a; } f(1);"), "1");
  EXPECT_EQ(Eval(m, "function f(a, a) { arguments[1] = 9; return a; } f(1, 2);"), "9");
  EXPECT_EQ(Eval(m, "function f(a, a) { arguments[0] = 9; return a; } f(1, 2);"), "2");
  EXPECT_EQ(Eval(m, "function f(a, b) { arguments[1] = 4; return a + b; } f(1, 2);"), "5");
  EXPECT_EQ(Eval(m, "function f(a) { return arguments[0]; } f(8, 9);"), "8");
}

TEST(Run, UnbuiltBuiltinsEndTheRunAsUnsupported) {
  Machine m;
  Ran r = m.Run("[1, 2, 3];");
  EXPECT_NE(r.result, GRCORE_OK);
  EXPECT_EQ(r.reason, GLECMA_REASON_UNSUPPORTED);
}


// The programs above whose answers are fixed, run again with a collection at every collection point, objects
// relocated at every one and the guest stack moved at every push: no word of the frame, the environments or the
// closures may be held across a point that can move it.
TEST(Run, TheSameAnswersUnderCollectionTortureAndRelocation) {
  static const struct {
    const char * source;
    const char * expect;
  } programs[] = {
      {"function mk() { var n = 0; return function() { n = n + 1; return n; }; } var c = mk(); c(); c(); c();", "3"},
      {"function fact(n) { return n < 2 ? 1 : n * fact(n - 1); } fact(10);", "3628800"},
      {"var a, b, c; for (let i = 0; i < 3; i++) { var f = function() { return i; }; if (i == 0) a = f; "
       "if (i == 1) b = f; if (i == 2) c = f; } a() * 100 + b() * 10 + c();",
          "12"},
      {"var r; try { let z = 1; { let q = 2; throw q; } } catch (e) { r = e + 1; } r;", "3"},
      {"function P(x) { this.x = x; } var p = new P(9); p.x;", "9"},
      {"var o = {m() { return 5; }, get g() { return 6; }, a: 1}; o.m() + o.g + o.a;", "12"},
      {"function f() { 'use strict'; return arguments.length + arguments[0]; } f(40, 2);", "42"},
      {"'ab' + 'cd' + 1 + typeof 2;", "abcd1number"},
      {"function f(a, b) { arguments[1] = 4; a = a + 10; return arguments[0] + b; } f(1, 2);", "15"},
  };
  for (int arm = 0; arm < 3; arm++) {
    WorldConfig c;
    c.torture = arm == 0 || arm == 2 ? 1 : -1;
    c.relocate = arm >= 1 ? 1 : -1;
    c.mark_torture = arm == 2 ? 1 : -1;
    Machine m(c);
    if (arm >= 1) {
      grcore_stack_set_always_move(grcore_context_stack(m.w.ctx), true);
    }
    for (const auto & program : programs) {
      Ran r = m.Run(program.source);
      EXPECT_EQ(r.result, GRCORE_OK) << "arm " << arm << ": " << program.source << " reason "
                                    << static_cast<int>(r.reason);
      EXPECT_EQ(r.text, program.expect) << "arm " << arm << ": " << program.source;
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
