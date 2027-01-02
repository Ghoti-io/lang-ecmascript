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
#include "../frame_trace.h"
#include "../parse_test_support.h"
#include <ghoti.io/lang-ecmascript/engine.h>

#include "agent/agent_internal.h"
#include "compile/compile.h"
#include "../compile_mode.h"
#include "interp/interp.h"
#include "object/function.h"
#include "object/islots.h"
#include "interp/coroutine.h"
#include "realm/realm.h"
#include "string/str.h"
#include "unit/records.h"
#include "value/value.h"

#include <cstdlib>
#include <ghoti.io/runtime-core/b/run.h>

#include <gtest/gtest.h>

#include <array>
#ifndef _WIN32
#include <pthread.h>
#endif
#include <cmath>
#include <cstring>
#include <string>
#include <thread>
#include <tuple>

#include "../machine_copies.h"

#include <csignal>

using namespace glecma_test;

// Whether the heap collects, or marks, at every allocation: a run then costs a hundred times as much.
static bool under_torture() {
  return std::getenv("GRHEAP_TORTURE") != nullptr || std::getenv("GRHEAP_MARK_TORTURE") != nullptr;
}

// The machines of a refusal sweep: nothing stands behind the budget, so its refusal is a refusal.
static Copies<Machine> refusal_machines() {
  WorldConfig c;
  c.reserve = 0;
  return machine_copies(c);
}

enum class Refusal { CLEAN, PAUSED, UNWOUND };

// Runs `program` with its n-th allocation refused. The run gives the answer `want` (of `answer` when that is not empty,
// a script run after it), perhaps after a pause for memory, or it ends with the memory unwind, with nothing left on the
// stack and nothing a script could catch.
static Refusal refuse(Copies<Machine> & machines, const std::string & program, GLECMA_FaultKind kind, uint64_t n,
    const std::string & want, const std::string & answer = "") {
  const StepResult out = machines.step([&](Machine & m, StepResult & result) {
    const Ran r = m.Run(program, false, kind, n);
    result.n[1] = m.pauses;
    if (r.result == GRCORE_OK) {
      EXPECT_EQ(answer.empty() ? r.text : Eval(m, answer), want) << "kind " << kind << " n " << n << ": " << program;
      result.n[0] = 1;
      return;
    }
    EXPECT_EQ(grcore_context_unwind_reason(m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY)
        << "kind " << kind << " n " << n << " result " << r.result << " reason " << static_cast<int>(r.reason) << ": " << program;
    EXPECT_TRUE(glecma_value_is_undefined(r.thrown)) << "kind " << kind << " n " << n;
    EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(m.w.ctx)), 0u) << "kind " << kind << " n " << n;
  });
  return out.n[0] == 0 ? Refusal::UNWOUND : out.n[1] > 0 ? Refusal::PAUSED : Refusal::CLEAN;
}

// Refuses the allocations of `program` in turn until the refusals fall past its last one. Under the heap's collection
// torture every allocation collects, so a sweep of every one of them runs past the binary's time limit: that arm refuses
// the first ones and then every thirteenth. The plain arm refuses them all. With `share` 0 or 1, every other refusal.
static void refuse_every_allocation(const std::string & program, GLECMA_FaultKind kind, const std::string & want,
    const std::string & answer = "", int share = -1) {
  const bool tortured = under_torture();
  Copies<Machine> machines = refusal_machines();
  uint64_t unwound = 0, finished = 0, paused = 0, past = 0;
  int turn = 0;
  for (uint64_t n = 1; n <= 4000 && past <= (tortured ? 4u : 40u); n += n < 40 ? 1 : tortured ? 13 : 1) {
    if (share >= 0 && turn++ % 2 != share) {
      continue;
    }
    const Refusal end = refuse(machines, program, kind, n, want, answer);
    if (::testing::Test::HasFailure()) {
      return;
    }
    (end == Refusal::UNWOUND ? unwound : finished)++;
    paused += end == Refusal::PAUSED;
    past = end == Refusal::CLEAN ? past + 1 : 0;
  }
  if (kind == GLECMA_FAULT_BUDGET) {
    // A native that is refused, and a job being started, end the run whichever refused: neither has a step to run again.
    EXPECT_GT(paused, unwound) << "too few steps were refused by the budget and run again: " << program;
  } else {
    EXPECT_GT(unwound, 0u) << program;
    EXPECT_EQ(paused, 0u) << program;
  }
  EXPECT_GT(finished, 0u) << program;
}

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

// Clause 6.1.6.1: an operation rounds its exact result once, to a binary64. Each result here comes out one unit away
// when it is rounded to the 64 bits of an x87 register first.
TEST(Run, ArithmeticRoundsOnceToADouble) {
  Machine m;
  EXPECT_EQ(Eval(m, "var a = 9007199254740992, b = 1.0000000000000002; a + b;"), "9007199254740994");
  EXPECT_EQ(Eval(m, "var a = 9007199254740992, b = -1.0000000000000002; a - b;"), "9007199254740994");
  EXPECT_EQ(Eval(m, "var a = 4.79, b = 9.466; `${a * b}`;"), "45.34213999999999");
  EXPECT_EQ(Eval(m, "var a = 3.025, b = 1.313; `${a * b}`;"), "3.9718249999999995");
  EXPECT_EQ(Eval(m, "var a = 7.535, b = 9.351; `${a / b}`;"), "0.8057961715324563");
  EXPECT_EQ(Eval(m, "var a = 6.136, b = 9.781; `${a / b}`;"), "0.6273387179225028");
}

// Object.prototype.toString names an array "Array" (IsArray, its step 4), and the two prototypes that are wrapper objects
// have their data (clauses 20.3.3 and 21.1.3).
TEST(Run, BuiltinTagsAndTheWrapperPrototypesData) {
  Machine m;
  EXPECT_EQ(Eval(m, "var t = Object.prototype.toString; [t.call([]), t.call(Array.prototype), t.call(Boolean.prototype),"
                    " t.call(Number.prototype)].join();"),
      "[object Array],[object Array],[object Boolean],[object Number]");
  EXPECT_EQ(Eval(m, "[Boolean.prototype.valueOf.call(Boolean.prototype), Number.prototype.valueOf.call(Number.prototype)]"
                    ".join();"),
      "false,0");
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

// Every error the engine raises takes its code from the table, which an error object holds apart from its properties,
// and a message that names what failed names the source text of the expression where the position table gives one.
TEST(Run, AnEngineErrorHoldsItsCodeAndNamesTheExpressionThatFailed) {
  struct Row {
    const char * source;
    GLECMA_ErrorKind kind;
    uint32_t code;
    const char * message;
  };
  const Row rows[] = {
      {"var x = 1; x();", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CALLABLE, "x is not a function"},
      {"var o = {a: {}}; o.a.b();", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CALLABLE, "o.a.b is not a function"},
      {"var o = {}; o['k'](1, 2);", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CALLABLE, "o['k'] is not a function"},
      {"var x = 1; new x();", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CONSTRUCTOR, "x is not a constructor"},
      // The construct has its own source position: a `new` among the arguments of a call is not named for the call.
      {"function f() {} var o = {}; f(1, new o.X());", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CONSTRUCTOR,
          "o.X is not a constructor"},
      {"function f() {} var o = {}; f(1, new o.X(...[1]));", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CONSTRUCTOR,
          "o.X is not a constructor"},
      {"(0, 1)();", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CALLABLE, "the value is not a function"},
      {"x1; let x1 = 1;", GLECMA_ERROR_REFERENCE, GLECMA_ERROR_CODE_BINDING_NOT_INITIALIZED,
          "Cannot access a binding before initialization"},
      {"const k = 1; k = 2;", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_CONSTANT_ASSIGNMENT,
          "Assignment to constant variable 'k'"},
      {"'use strict'; undefinedVariable1 = 1;", GLECMA_ERROR_REFERENCE, GLECMA_ERROR_CODE_ASSIGN_NO_BINDING,
          "Cannot assign to a binding that does not exist"},
      {"nowhere + 1;", GLECMA_ERROR_REFERENCE, GLECMA_ERROR_CODE_NOT_DEFINED, "nowhere is not defined"},
      // An expression whose text holds a character outside printable ASCII is not quoted.
      {"var o = {}; o['\u00e9']();", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CALLABLE, "the value is not a function"},
      {"var o = {}; o['\t']();", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CALLABLE, "the value is not a function"},
      {"var \u00e9t\u00e9 = 1; \u00e9t\u00e9();", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CALLABLE, "the value is not a function"},
      {"var a = [[0]]; a[a[0][0]][0]();", GLECMA_ERROR_TYPE, GLECMA_ERROR_CODE_NOT_CALLABLE,
          "a[a[0][0]][0] is not a function"},
  };
  for (const Row & row : rows) {
    Machine m;
    m.keep_pending = true;
    Ran r = m.Run(row.source);
    if (r.result != GRCORE_ERR_GUEST) {
      ADD_FAILURE() << row.source << " ended " << r.result << " outcome " << r.outcome << " reason " << static_cast<int>(r.reason) << " text " << r.text;
      continue;
    }
    GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
    ASSERT_TRUE(glecma_error_kind(m.w.agent, r.thrown, &kind)) << row.source;
    EXPECT_EQ(kind, row.kind) << row.source;
    EXPECT_EQ(glecma_error_code(m.w.agent, r.thrown), row.code) << row.source;
    EXPECT_EQ(m.ThrownText(r.thrown), "error kind " + std::to_string(static_cast<int>(row.kind)) + ": " + row.message)
        << row.source;
  }
}

// The table: every row's kind and format agree with what the raising function builds, a number maps back to its row
// and nothing outside the table has one.
TEST(Run, TheErrorCodeTableIsConsistent) {
  uint32_t count = glecma_error_code_count();
  EXPECT_GE(count, 40u);
  for (uint32_t i = 0; i < count; i++) {
    uint32_t code = glecma_error_code_at(i);
    GLECMA_ErrorKind kind;
    const char * format = nullptr;
    ASSERT_TRUE(glecma_error_code_row(code, &kind, &format)) << code;
    EXPECT_NE(format, nullptr);
    for (uint32_t j = i + 1; j < count; j++) {
      EXPECT_NE(glecma_error_code_at(j), code);
    }
  }
  GLECMA_ErrorKind kind;
  EXPECT_FALSE(glecma_error_code_row(0, &kind, nullptr));
  EXPECT_FALSE(glecma_error_code_row(0xFFFF, &kind, nullptr));
  // The by-name errors of unit/errors.def, which an instruction raises, each map to a row of their own kind.
  EXPECT_EQ(glecma_error_code_of_name(0), static_cast<uint32_t>(GLECMA_ERROR_CODE_NOT_DEFINED));
  EXPECT_EQ(glecma_error_code_of_name(12), static_cast<uint32_t>(GLECMA_ERROR_CODE_NO_SUCH_BINDING));
  EXPECT_EQ(glecma_error_code_of_name(13), static_cast<uint32_t>(GLECMA_ERROR_CODE_GETTER_NOT_FUNCTION));
  EXPECT_EQ(glecma_error_code_of_name(15), static_cast<uint32_t>(GLECMA_ERROR_CODE_DESCRIPTOR_MIXED));
  EXPECT_EQ(glecma_error_code_of_name(16), static_cast<uint32_t>(GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER));
  EXPECT_EQ(glecma_error_code_of_name(17), static_cast<uint32_t>(GLECMA_ERROR_CODE_INVALID_RADIX));
  EXPECT_EQ(glecma_error_code_of_name(18), static_cast<uint32_t>(GLECMA_ERROR_CODE_INVALID_ARRAY_LENGTH));
  EXPECT_EQ(glecma_error_code_of_name(19), static_cast<uint32_t>(GLECMA_ERROR_CODE_LENGTH_OVERFLOW));
  EXPECT_EQ(glecma_error_code_of_name(20), static_cast<uint32_t>(GLECMA_ERROR_CODE_BIGINT_NOT_INTEGER));
  EXPECT_EQ(glecma_error_code_of_name(21), static_cast<uint32_t>(GLECMA_ERROR_CODE_BIGINT_SYNTAX));
  EXPECT_EQ(glecma_error_code_of_name(22), static_cast<uint32_t>(GLECMA_ERROR_CODE_CANNOT_CONVERT_TO_BIGINT));
  EXPECT_EQ(glecma_error_code_of_name(23), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROMISE_SELF_RESOLUTION));
  EXPECT_EQ(glecma_error_code_of_name(24), static_cast<uint32_t>(GLECMA_ERROR_CODE_INVALID_ASSIGNMENT_TARGET));
  EXPECT_EQ(glecma_error_code_of_name(25), static_cast<uint32_t>(GLECMA_ERROR_CODE_DELETE_SUPER_PROPERTY));
  EXPECT_EQ(glecma_error_code_of_name(26), static_cast<uint32_t>(GLECMA_ERROR_CODE_ITERATOR_NO_THROW));
  EXPECT_EQ(glecma_error_code_of_name(27), static_cast<uint32_t>(GLECMA_ERROR_CODE_GENERATOR_RUNNING));
  EXPECT_EQ(glecma_error_code_of_name(28), static_cast<uint32_t>(GLECMA_ERROR_CODE_PREVENT_EXTENSIONS_FAILED));
  EXPECT_EQ(glecma_error_code_of_name(29), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROTOTYPE_SET_FAILED));
  EXPECT_EQ(glecma_error_code_of_name(30), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROTOTYPE_NOT_OBJECT_OR_NULL));
  EXPECT_EQ(glecma_error_code_of_name(31), static_cast<uint32_t>(GLECMA_ERROR_CODE_STACK_BYTES));
  EXPECT_EQ(glecma_error_code_of_name(32), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_REVOKED));
  EXPECT_EQ(glecma_error_code_of_name(33), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_GETPROTOTYPE_RESULT));
  EXPECT_EQ(glecma_error_code_of_name(34), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_GETPROTOTYPE_MISMATCH));
  EXPECT_EQ(glecma_error_code_of_name(35), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_SETPROTOTYPE_MISMATCH));
  EXPECT_EQ(glecma_error_code_of_name(36), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_ISEXTENSIBLE_MISMATCH));
  EXPECT_EQ(glecma_error_code_of_name(37), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_PREVENTEXTENSIONS_EXTENSIBLE));
  EXPECT_EQ(glecma_error_code_of_name(38), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_GOPD_RESULT));
  EXPECT_EQ(glecma_error_code_of_name(39), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_GOPD_HIDES_NONCONFIGURABLE));
  EXPECT_EQ(glecma_error_code_of_name(40), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_GOPD_HIDES_NONEXTENSIBLE));
  EXPECT_EQ(glecma_error_code_of_name(41), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_GOPD_INCOMPATIBLE));
  EXPECT_EQ(glecma_error_code_of_name(42), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_GOPD_NONCONFIGURABLE_MISSING));
  EXPECT_EQ(glecma_error_code_of_name(43), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_GOPD_NONWRITABLE));
  EXPECT_EQ(glecma_error_code_of_name(44), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_DEFINE_NONEXTENSIBLE));
  EXPECT_EQ(glecma_error_code_of_name(45), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_DEFINE_NONCONFIGURABLE_MISSING));
  EXPECT_EQ(glecma_error_code_of_name(46), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_DEFINE_INCOMPATIBLE));
  EXPECT_EQ(glecma_error_code_of_name(47), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_DEFINE_CONFIGURABLE_MISMATCH));
  EXPECT_EQ(glecma_error_code_of_name(48), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_DEFINE_NONWRITABLE_MISMATCH));
  EXPECT_EQ(glecma_error_code_of_name(49), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_HAS_NONCONFIGURABLE));
  EXPECT_EQ(glecma_error_code_of_name(50), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_HAS_NONEXTENSIBLE));
  EXPECT_EQ(glecma_error_code_of_name(51), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_GET_DATA_MISMATCH));
  EXPECT_EQ(glecma_error_code_of_name(52), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_GET_ACCESSOR_MISMATCH));
  EXPECT_EQ(glecma_error_code_of_name(53), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_SET_DATA_MISMATCH));
  EXPECT_EQ(glecma_error_code_of_name(54), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_SET_ACCESSOR_MISMATCH));
  EXPECT_EQ(glecma_error_code_of_name(55), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_DELETE_NONCONFIGURABLE));
  EXPECT_EQ(glecma_error_code_of_name(56), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_DELETE_NONEXTENSIBLE));
  EXPECT_EQ(glecma_error_code_of_name(57), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_OWNKEYS_ELEMENT));
  EXPECT_EQ(glecma_error_code_of_name(58), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_OWNKEYS_DUPLICATE));
  EXPECT_EQ(glecma_error_code_of_name(59), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_OWNKEYS_MISSING_NONCONFIGURABLE));
  EXPECT_EQ(glecma_error_code_of_name(60), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_OWNKEYS_MISSING));
  EXPECT_EQ(glecma_error_code_of_name(61), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_OWNKEYS_EXTRA));
  EXPECT_EQ(glecma_error_code_of_name(62), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_CONSTRUCT_RESULT));
  EXPECT_EQ(glecma_error_code_of_name(63), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROXY_REQUIRES_NEW));
  EXPECT_EQ(glecma_error_code_of_name(64), static_cast<uint32_t>(GLECMA_ERROR_CODE_ITERATOR_REQUIRES_NEW));
  EXPECT_EQ(glecma_error_code_of_name(67), static_cast<uint32_t>(GLECMA_ERROR_CODE_REDUCE_OF_NOTHING));
  EXPECT_EQ(glecma_error_code_of_name(70), static_cast<uint32_t>(GLECMA_ERROR_CODE_PROMISE_EXECUTOR_TWICE));
  EXPECT_EQ(glecma_error_code_of_name(71), static_cast<uint32_t>(GLECMA_ERROR_CODE_FRACTION_DIGITS_RANGE));
  EXPECT_EQ(glecma_error_code_of_name(72), static_cast<uint32_t>(GLECMA_ERROR_CODE_PRECISION_RANGE));
  EXPECT_EQ(glecma_error_code_of_name(73), static_cast<uint32_t>(GLECMA_ERROR_CODE_INVALID_INDEX));
  EXPECT_EQ(glecma_error_code_of_name(74), static_cast<uint32_t>(GLECMA_ERROR_CODE_SUM_NOT_NUMBERS));
  EXPECT_EQ(glecma_error_code_of_name(75), static_cast<uint32_t>(GLECMA_ERROR_CODE_SUM_TOO_LONG));
  EXPECT_EQ(glecma_error_code_of_name(76), static_cast<uint32_t>(GLECMA_ERROR_CODE_SEARCH_IS_REGEXP));
  EXPECT_EQ(glecma_error_code_of_name(77), static_cast<uint32_t>(GLECMA_ERROR_CODE_REGEXP_NOT_GLOBAL));
  EXPECT_EQ(glecma_error_code_of_name(78), static_cast<uint32_t>(GLECMA_ERROR_CODE_INVALID_COUNT));
  EXPECT_EQ(glecma_error_code_of_name(79), static_cast<uint32_t>(GLECMA_ERROR_CODE_INVALID_CODE_POINT));
  EXPECT_EQ(glecma_error_code_of_name(80), static_cast<uint32_t>(GLECMA_ERROR_CODE_NORMALIZATION_FORM));
  EXPECT_EQ(glecma_error_code_of_name(81), static_cast<uint32_t>(GLECMA_ERROR_CODE_REDUCE_OF_EMPTY_ARRAY));
  EXPECT_EQ(glecma_error_code_of_name(82), static_cast<uint32_t>(GLECMA_ERROR_CODE_INDEX_OUT_OF_RANGE));
  EXPECT_EQ(glecma_error_code_of_name(83), static_cast<uint32_t>(GLECMA_ERROR_CODE_STRING_LENGTH));
  EXPECT_EQ(glecma_error_code_of_name(84), static_cast<uint32_t>(GLECMA_ERROR_CODE_BUFFER_REQUIRES_NEW));
  EXPECT_EQ(glecma_error_code_of_name(85), static_cast<uint32_t>(GLECMA_ERROR_CODE_BUFFER_DETACHED));
  EXPECT_EQ(glecma_error_code_of_name(86), static_cast<uint32_t>(GLECMA_ERROR_CODE_BUFFER_PAST_MAXIMUM));
  EXPECT_EQ(glecma_error_code_of_name(87), static_cast<uint32_t>(GLECMA_ERROR_CODE_BUFFER_SPECIES));
  EXPECT_EQ(glecma_error_code_of_name(88), static_cast<uint32_t>(GLECMA_ERROR_CODE_VIEW_OUT_OF_BOUNDS));
  EXPECT_EQ(glecma_error_code_of_name(89), static_cast<uint32_t>(GLECMA_ERROR_CODE_VIEW_OFFSET));
  EXPECT_EQ(glecma_error_code_of_name(90), static_cast<uint32_t>(GLECMA_ERROR_CODE_VIEW_LENGTH));
  EXPECT_EQ(glecma_error_code_of_name(91), static_cast<uint32_t>(GLECMA_ERROR_CODE_TYPED_ARRAY_ABSTRACT));
  EXPECT_EQ(glecma_error_code_of_name(92), static_cast<uint32_t>(GLECMA_ERROR_CODE_TYPED_ARRAY_CONTENT));
  EXPECT_EQ(glecma_error_code_of_name(93), static_cast<uint32_t>(GLECMA_ERROR_CODE_TYPED_ARRAY_TOO_SHORT));
  EXPECT_EQ(glecma_error_code_of_name(94), static_cast<uint32_t>(GLECMA_ERROR_CODE_TYPED_ARRAY_OFFSET));
  EXPECT_EQ(glecma_error_code_of_name(95), static_cast<uint32_t>(GLECMA_ERROR_CODE_VIEW_START));
  EXPECT_EQ(glecma_error_code_of_name(96), static_cast<uint32_t>(GLECMA_ERROR_CODE_VIEW_INDEX));
  EXPECT_EQ(glecma_error_code_of_name(97), static_cast<uint32_t>(GLECMA_ERROR_CODE_CODEC_STRING));
  EXPECT_EQ(glecma_error_code_of_name(98), static_cast<uint32_t>(GLECMA_ERROR_CODE_CODEC_OPTION));
  EXPECT_EQ(glecma_error_code_of_name(99), static_cast<uint32_t>(GLECMA_ERROR_CODE_BASE64_SYNTAX));
  EXPECT_EQ(glecma_error_code_of_name(100), static_cast<uint32_t>(GLECMA_ERROR_CODE_HEX_SYNTAX));
  EXPECT_EQ(glecma_error_code_of_name(101), static_cast<uint32_t>(GLECMA_ERROR_CODE_COLLECTION_SIZE));
  EXPECT_EQ(glecma_error_code_of_name(102), static_cast<uint32_t>(GLECMA_ERROR_CODE_COLLECTION_REQUIRES_NEW));
  EXPECT_EQ(glecma_error_code_of_name(103), static_cast<uint32_t>(GLECMA_ERROR_CODE_SET_LIKE_SIZE));
  EXPECT_EQ(glecma_error_code_of_name(104), static_cast<uint32_t>(GLECMA_ERROR_CODE_SET_LIKE_NEGATIVE));
  EXPECT_EQ(glecma_error_code_of_name(105), static_cast<uint32_t>(GLECMA_ERROR_CODE_NOT_HELD_WEAKLY));
  EXPECT_EQ(glecma_error_code_of_name(106), static_cast<uint32_t>(GLECMA_ERROR_CODE_SHARED_BUFFER_SPECIES));
  EXPECT_EQ(glecma_error_code_of_name(107), static_cast<uint32_t>(GLECMA_ERROR_CODE_JSON_RAW_TEXT));
  EXPECT_EQ(glecma_error_code_of_name(108), static_cast<uint32_t>(GLECMA_ERROR_CODE_JSON_BIGINT));
  EXPECT_EQ(glecma_error_code_of_name(109), static_cast<uint32_t>(GLECMA_ERROR_CODE_JSON_CYCLIC));
  EXPECT_EQ(glecma_error_code_of_name(110), static_cast<uint32_t>(GLECMA_ERROR_CODE_NOT_A_REGEXP));
  EXPECT_EQ(glecma_error_code_of_name(111), static_cast<uint32_t>(GLECMA_ERROR_CODE_REGEXP_COMPILE_FLAGS));
  EXPECT_EQ(glecma_error_code_of_name(112), static_cast<uint32_t>(GLECMA_ERROR_CODE_REGEXP_EXEC_RESULT));
  EXPECT_EQ(glecma_error_code_of_name(113), static_cast<uint32_t>(GLECMA_ERROR_CODE_INVALID_TIME));
  EXPECT_EQ(glecma_error_code_of_name(114), static_cast<uint32_t>(GLECMA_ERROR_CODE_INVALID_HINT));
  EXPECT_EQ(glecma_error_code_of_name(115), static_cast<uint32_t>(GLECMA_ERROR_CODE_DATE_FORMAT_STACK));
  EXPECT_EQ(glecma_error_code_of_name(116), 0u);
}

// IsIdentifierRef (clause 8.4.4) of a target in parentheses is false, so it names no function (clause 13.15.2, and
// 13.15.5.3 to .6 for the elements of a pattern); parentheses around the function change nothing (clause 8.4.2).
TEST(Run, ATargetInParenthesesNamesNoFunction) {
  const std::string program =
      "var a, b, c, d, e, g, h, i, j, k, l, m; (a) = function () {}; ((b)) = class {}; (c) = () => 1; c = c.name;"
      " (d) ?" "?= function () {}; [(e) = () => 1] = []; ({x: (g) = function () {}} = {});"
      " h = (function () {}); i ?" "?= class {}; [j = () => 1] = []; ({x: k = function () {}} = {}); ({l = () => 1} = {});"
      " for ([(m) = () => 1] of [[]]) {}"
      " [a.name, b.name, c, d.name, e.name, g.name, h.name, i.name, j.name, k.name, l.name, m.name].join('|');";
  const std::string names = "||||||h|i|j|k|l|";
  Machine m;
  EXPECT_EQ(Eval(m, program), names);
  // In a function compiled at its first call.
  const size_t last = program.rfind(" [a.name");
  EXPECT_EQ(Eval(m, "(function () { " + program.substr(0, last) + " return" + program.substr(last) + " })();"), names);
}

// SetFunctionName (clause 10.2.9) of a symbol key: its description in brackets, after the prefix of an accessor, and
// nothing for a symbol with none.
TEST(Run, AFunctionNamedByASymbolKeyTakesItsDescriptionInBrackets) {
  Machine m;
  EXPECT_EQ(Eval(m, "var s = Symbol('d'), n = Symbol(), e = Symbol(''), o = {[s]() {}, [n]() {}, [e]: function () {}, get [Symbol.iterator]() {},"
                    " set [Symbol.iterator](v) {}}; var d = Object.getOwnPropertyDescriptor(o, Symbol.iterator);"
                    " class C { static [s] = () => 1; static [Symbol.asyncIterator]() {} static #p() {} static q = C.#p.name; static get [n]() {} }"
                    " [o[s].name, o[n].name, o[e].name, d.get.name, d.set.name, C[s].name, C[Symbol.asyncIterator].name, C.q,"
                    " Object.getOwnPropertyDescriptor(C, n).get.name].join('|');"),
      "[d]||[]|get [Symbol.iterator]|set [Symbol.iterator]|[d]|[Symbol.asyncIterator]|#p|get ");
}

// The keys a rest pattern leaves out are compared as property keys: an index is one key however the pattern spells it.
TEST(Run, ARestPatternLeavesOutAnIndexHoweverItIsSpelled) {
  Machine m;
  for (const char * key : {"1", "'1'", "0x1", "[1]", "['1']", "['' + 1]", "[1n]", "[[1]]", "[{toString() { return '1'; }}]", "[{toString() { return 1; }}]",
           "[{toString: null, valueOf() { return 1n; }}]"}) {
    EXPECT_EQ(Eval(m, std::string("var {") + key + ": a, ...rest} = {0: 'z', 1: 'one', 3: 'three', b: 'b'}; [a, Object.keys(rest)].join();"), "one,0,3,b") << key;
  }
  EXPECT_EQ(Eval(m, "var y = Symbol(), {['4294967296']: a, ['01']: b, ['9007199254740993']: c, [y]: d, ['b' + 'c']: e, ...rest} ="
                    " {4294967296: 'big', '01': 'text', '1': 'one', '9007199254740993': 'text', [y]: 's', bc: 'e', d: 'left'};"
                    " [a, b, c, d, e, Object.keys(rest), Object.getOwnPropertySymbols(rest).length].join();"),
      "big,text,text,s,e,1,d,0");
}

// A BigInt literal as a property name is the text of its value, wherever a name may be written.
TEST(Run, ABigIntLiteralNamesAProperty) {
  Machine m;
  EXPECT_EQ(Eval(m, "var o = {999999999999999999n: 1, 0x10n() { return 2; }, get 3n() { return 3; }, set 3n(x) {}, *4n() {}, 5n: function () {}, 6n: () => 1}, d = Object.getOwnPropertyDescriptor(o, '3');"
                    " [Object.keys(o), o['999999999999999999'], o[16](), o[3], o[16].name, d.get.name, d.set.name, o[4].name, o[5].name, o[6].name].join();"),
      "3,4,5,6,16,999999999999999999,1,2,3,16,get 3,set 3,4,5,6");
  EXPECT_EQ(Eval(m, "class C { 1n() { return 'm'; } static 2n() { return 's'; } get 3n() { return 'g'; } 4n = 'f'; static 5n = function () {}; } var c = new C();"
                    " [c[1](), C[2](), c[3], c[4], C[5].name, C.prototype[1].name].join();"),
      "m,s,g,f,5,1");
  EXPECT_EQ(Eval(m, "var {1n: a, 2n: b = 'default', ...rest} = {1: 'one', 3: 'three'}; function f({1n: x}) { return x; } [a, b, Object.keys(rest), f(['p', 'q'])].join();"),
      "one,default,3,q");
}

// The name of a generator or an async function declared in a block ends with the block (Annex B.3.2 is of plain functions);
// also where eval declares, and where the function around it is compiled later.
TEST(Run, ABlocksGeneratorOrAsyncFunctionHasNoVar) {
  Machine m;
  EXPECT_EQ(Eval(m, "{ function* g() {} } { async function a() {} } { async function* ag() {} } { function p() {} } switch (0) { default: function* sg() {} }"
                    " [typeof g, typeof a, typeof ag, typeof p, typeof sg, 'g' in globalThis, 'p' in globalThis].join();"),
      "undefined,undefined,undefined,function,undefined,false,true");
  EXPECT_EQ(Eval(m, "function f() { eval('{ function* x() {} } { function y() {} }'); { async function z() {} typeof z === 'function' || bad; } return [typeof x, typeof y, typeof z].join(); } f();"),
      "undefined,function,undefined");
}

// The base of a super reference is read when the reference is made (clause 13.3.7.3): what changes the home object's prototype
// in the key's expression comes before, in the key's conversion and on the right-hand side after. A null base is a
// TypeError before the key is converted, and for a write after the right-hand side.
TEST(Run, ASuperReferenceKeepsTheBaseItWasMadeWith) {
  const char * const prelude =
      "var log = '', A = {p: 1, set q(v) { log += 'A' + v; }, f() { return 'fA'; }}, B = {p: -1, set q(v) { log += 'B' + v; }, f() { return 'fB'; }};"
      " function to(o, p, v) { Object.setPrototypeOf(o, p); return v; } function key(o, p, k) { return {toString() { log += 'key '; to(o, p); return k; }}; }";
  struct Case {
    const char * method;
    const char * value;
  };
  const Case cases[] = {
      {"return super[key(o, B, 'p')];", "1/key "},
      {"return super[to(o, B, 'p')];", "-1/"},
      {"return super[key(o, B, 'f')]();", "fA/key "},
      {"return super[key(o, B, 'f')]``;", "fA/key "},
      {"super.q = to(o, B, 5);", "undefined/A5"},
      {"super['q'] = to(o, B, 5);", "undefined/A5"},
      {"super[key(o, B, 'q')] = 5;", "undefined/key A5"},
      {"return super[key(o, B, 'p')] += 1;", "2/key "},
      {"return ++super[key(o, B, 'p')];", "2/key "},
      {"return super[key(o, B, 'p')]--;", "1/key "},
      {"super.q ?\?= to(o, B, 5);", "undefined/A5"},
      {"[super.q] = [to(o, B, 5)];", "undefined/B5"},
      {"for (super.q of [to(o, B, 5)]) ;", "undefined/B5"},
      {"return (() => super[key(o, B, 'p')])();", "1/key "},
      {"to(o, null); return super[key(o, B, 'p')];", "TypeError/"},
      {"to(o, null); return super.p;", "TypeError/"},
      {"to(o, null); super[key(o, B, 'q')] = (log += 'rhs', 1);", "TypeError/rhs"},
      {"to(o, null); super.q = to(o, B, 1);", "TypeError/"},
      {"to(o, null); super[key(o, B, 'q')] += (log += 'rhs', 1);", "TypeError/"},
  };
  for (const Case & c : cases) {
    Machine m;
    // The method is made in the literal it is a method of, which is its home object.
    EXPECT_EQ(Eval(m, std::string(prelude) + " var h = {__proto__: A, m(o) { " + c.method + " }}, r; log = ''; try { r = h.m(h); } catch (e) { r = e.name; } r + '/' + log;"), c.value)
        << c.method;
  }
}

// A machine whose engine options hold the given caps (0: the default).
static WorldConfig WithCaps(uint64_t depth, uint64_t bytes, uint64_t host_guest_depth = 0) {
  WorldConfig c;
  c.engine_options = [=](GRCORE_Options * o) {
    if (depth != 0) {
      ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_CALL_DEPTH, depth), GLECMA_OK);
    }
    if (bytes != 0) {
      ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_STACK_BYTES, bytes), GLECMA_OK);
    }
    if (host_guest_depth != 0) {
      ASSERT_EQ(grcore_options_set_guest_depth(o, host_guest_depth), GRCORE_OK);
    }
  };
  return c;
}

// The frame a call pushes is counted: a recursion that reaches `call_depth` frames throws a RangeError the program
// can catch, with the stable code of the cap, and the count of calls made is exactly the cap less the script's own
// frame.
TEST(Run, TheCallDepthCapIsACatchableRangeErrorWithItsCode) {
  for (uint64_t cap : {uint64_t{8}, uint64_t{50}, uint64_t{300}}) {
    Machine m(WithCaps(cap, 0));
    EXPECT_EQ(Eval(m, "var n = 0, caught = 0; function f() { n = n + 1; f(); }\n"
                      "try { f(); } catch (e) { caught = 1; }\nn * 1000 + caught;"),
        std::to_string((cap - 1) * 1000 + 1))
        << "cap " << cap;
    // Uncaught, it is the guest result: a RangeError whose code is the cap's.
    Machine u(WithCaps(cap, 0));
    u.keep_pending = true;
    Ran r = u.Run("function f() { f(); } f();");
    ASSERT_EQ(r.result, GRCORE_ERR_GUEST);
    GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
    ASSERT_TRUE(glecma_error_kind(u.w.agent, r.thrown, &kind));
    EXPECT_EQ(kind, GLECMA_ERROR_RANGE);
    EXPECT_EQ(glecma_error_code(u.w.agent, r.thrown), static_cast<uint32_t>(GLECMA_ERROR_CODE_CALL_DEPTH));
  }
}

// The same for the bytes: the frame header runtime-core holds counts, so the cap is on what the stack really uses.
TEST(Run, TheStackBytesCapCountsEveryByteTheCoreHolds) {
  {
    Machine m;
    EXPECT_EQ(Eval(m, "1;"), "1"); // the engine registers itself with the context at its first run
    GRCORE_Stack * stack = grcore_context_stack(m.w.ctx);
    ASSERT_EQ(grcore_stack_bytes_used(stack), 0u);
    GRCORE_FrameRef frame;
    ASSERT_EQ(grcore_stack_push(stack, glecma_interp_engine(m.w.agent), 5, &frame), GRCORE_OK);
    EXPECT_EQ(grcore_stack_bytes_used(stack), 72u + 5u * 8u) << "the engine's constant for the core's frame header";
    ASSERT_EQ(grcore_stack_pop(stack), GRCORE_OK);
  }
  // A recursion's frames are all the same size, so the caps that admit n calls form a window of exactly that many
  // bytes: found by scanning for the two edges, which must lie a whole number of eight-byte slots apart, at least a
  // header and the engine's frame header slots long, and the same wherever on the stack they are measured.
  auto calls_at = [](uint64_t cap) {
    Machine m(WithCaps(0, cap));
    Ran r = m.Run("var n = 0; function f() { n = n + 1; f(); } try { f(); } catch (e) {}\nn;");
    EXPECT_EQ(r.result, GRCORE_OK) << cap;
    return static_cast<uint64_t>(glecma_number_value(r.value));
  };
  // The plain run tries every cap up to the edge. Under torture, where a run costs seconds, the edge is found by halving.
  auto edge_after = [&](uint64_t from, uint64_t * n) {
    *n = calls_at(from);
    uint64_t edge = from;
    if (under_torture()) {
      uint64_t above = from + 4096;
      EXPECT_GT(calls_at(above), *n) << from;
      while (above - edge > 1) {
        const uint64_t middle = edge + (above - edge) / 2;
        (calls_at(middle) == *n ? edge : above) = middle;
      }
      return above;
    }
    while (calls_at(edge) == *n) {
      edge++;
    }
    return edge;
  };
  uint64_t frame_bytes = 0, cap = 0;
  for (uint64_t from : {uint64_t{2000}, uint64_t{9000}, uint64_t{40000}}) {
    uint64_t n, n2;
    uint64_t edge = edge_after(from, &n);
    EXPECT_GT(n, 1u) << from;
    EXPECT_EQ(calls_at(edge), n + 1) << from;
    uint64_t next = edge_after(edge, &n2);
    EXPECT_EQ(n2, n + 1) << from;
    uint64_t size = next - edge;
    EXPECT_EQ(calls_at(next - 1), n + 1) << from;
    EXPECT_EQ(size % 8u, 0u) << from;
    EXPECT_GE(size, 72u + 8u * GLECMA_FRAME_HEADER_SLOTS) << from;
    if (frame_bytes == 0) {
      frame_bytes = size;
    }
    EXPECT_EQ(size, frame_bytes) << "the same at every depth: " << from;
    // The call that would be call n+1 is admitted exactly when the script's frame and n+1 frames of the function fit:
    // `edge` is that sum, so what is left over is the script's own frame, header and all.
    uint64_t script_frame = edge - (n + 1) * frame_bytes;
    EXPECT_GE(script_frame, 72u + 8u * GLECMA_FRAME_HEADER_SLOTS) << "the core's frame header is counted: " << from;
    cap = edge;
    Machine u(WithCaps(0, cap));
    u.keep_pending = true;
    Ran r2 = u.Run("function f() { f(); } f();");
    ASSERT_EQ(r2.result, GRCORE_ERR_GUEST);
    EXPECT_EQ(glecma_error_code(u.w.agent, r2.thrown), static_cast<uint32_t>(GLECMA_ERROR_CODE_STACK_BYTES)) << cap;
  }
}

// A host budget below the engine's cap gives the verdict the host asked for: the run ends GRCORE_ERR_LIMIT naming the
// guest depth, and no RangeError exists for the program to catch.
TEST(Run, AHostBudgetBelowTheCapEndsTheRunAndIsNotCatchable) {
  Machine m(WithCaps(1000, 0, 20));
  m.keep_pending = true;
  Ran r = m.Run("var caught = 0; function f() { f(); }\ntry { f(); } catch (e) { caught = 1; }\n");
  EXPECT_EQ(r.result, GRCORE_ERR_LIMIT);
  EXPECT_TRUE(glecma_value_is_undefined(r.thrown)) << "no exception was thrown";
  GLECMA_Handle key = name_key(m.w.agent, "caught");
  (void)key;
}

// The refusal sweeps: each refusal makes a realm of its own, and a realm under torture costs seconds, so a sweep is one
// test for each kind of refusal and each fourth of the refusals, which the torture arms run in shards. Together the
// tests of one sweep refuse every allocation.
class RefusalSweep : public ::testing::TestWithParam<std::tuple<GLECMA_FaultKind, uint64_t>> {
 public:
  static constexpr uint64_t PARTS = 4;
};

INSTANTIATE_TEST_SUITE_P(Parts, RefusalSweep,
    ::testing::Combine(::testing::Values(GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM), ::testing::Range(uint64_t{0}, RefusalSweep::PARTS)));

// Memory exhaustion is never catchable and runs no finalizer (clause 14.15 is about completions, and a refused
// allocation is not one: the run is unwound, not thrown through). Every allocation of the protected block is refused in
// turn: when the run is unwound inside the block, neither the catch clause nor the finalizer has run.
TEST_P(RefusalSweep, MemoryExhaustionIsNeverCatchableNorFinalized) {
  const auto [kind, part] = GetParam();
  const std::string program =
      "var ended = 0, caught = 0, fin = 0;\n"
      "try {\n"
      "  var o = {a: 1}; var s = 'x' + 1 + o.a; var f = function() { return o; }; var p = {b: f, c: o.a + 1};\n"
      "  ended = 1;\n"
      "} catch (e) { caught = 1; } finally { fin = 1; }\n";
  uint64_t unwound_inside = 0, paused = 0;
  Copies<Machine> machines = refusal_machines();
  for (uint64_t n = 1 + part; n <= 400; n += PARTS) {
    const StepResult out = machines.step([&, kind = kind](Machine & m, StepResult & result) {
      Ran r = m.Run(program, false, kind, n);
      result.n[1] = m.pauses;
      if (r.result == GRCORE_OK) {
        // The budget's refusal is a pause, and the block then runs to its end: no script saw it either.
        EXPECT_EQ(Eval(m, "ended + ',' + caught + ',' + fin;"), "1,0,1") << "kind " << kind << " n " << n;
        return;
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
        result.n[0] = 1;
        EXPECT_EQ(read("caught"), 0.0) << "kind " << kind << " n " << n;
        EXPECT_EQ(read("fin"), 0.0) << "kind " << kind << " n " << n;
      }
    });
    unwound_inside += out.n[0];
    paused += out.n[1];
  }
  EXPECT_GT(kind == GLECMA_FAULT_BUDGET ? paused : unwound_inside, 0u);
}

// Every allocation of a run that uses the instructions of this story refused in turn, as a budget refusal and as an
// out-of-memory refusal: each run finishes with the right answer (a budget refusal pauses for memory and the step is run
// again) or ends with the memory unwind, with nothing left on the stack and nothing a script could catch.
TEST_P(RefusalSweep, EveryAllocationOfTheStoryInstructionsRefusedInTurn) {
  const auto [kind, part] = GetParam();
  const std::string program =
      "function F(a) { this.v = a; } var o = new F(3); function mk(x) { return function() { return x + 1; }; } "
      "var s = 'a' + 1 + o.v; function g(a) { arguments[0] = 4; return a; } function u(a) { 'use strict'; "
      "return arguments.length; } let c = mk(2)(); const k = {m() { return 1; }, n: 2}; "
      "c + g(1) + (s === 'a13' ? 3 : 0) + u(1, 2) + k.m() + k.n;";
  // 3 + 4 + 3 + 2 + 1 + 2
  uint64_t ends[3] = {};
  Copies<Machine> machines = refusal_machines();
  for (uint64_t n = 1 + part; n <= 700; n += PARTS) {
    ends[static_cast<int>(refuse(machines, program, kind, n, "15"))]++;
  }
  EXPECT_GT(ends[static_cast<int>(kind == GLECMA_FAULT_BUDGET ? Refusal::PAUSED : Refusal::UNWOUND)], 0u);
  EXPECT_GT(ends[static_cast<int>(Refusal::CLEAN)], 0u);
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

// A function declared under a parameter's name is stored in the parameter's binding (clause 10.2.11), so a mapped
// arguments object shows it and writes reach it; an unmapped object holds what was passed.
TEST(Run, AFunctionOfAParametersNameTakesTheParametersBinding) {
  Machine m;
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"function f(a) { function a() {} return typeof arguments[0]; } f(1);", "function"},
      {"function f(a) { function a() {} arguments[0] = 5; return a; } f(1);", "5"},
      {"function f(a) { function a() {} a = 6; return arguments[0]; } f(1);", "6"},
      {"function f(a) { var a = 3; function a() {} return arguments[0]; } f(1);", "3"},
      {"function f(a) { function a() { return 1; } function a() { return 2; } return arguments[0](); } f(1);", "2"},
      // The last of a repeated name is the binding; the earlier position keeps its argument.
      {"function f(a, a) { function a() {} return typeof arguments[0] + typeof arguments[1]; } f(1, 2);",
          "numberfunction"},
      {"function f(a, a) { function a() {} return typeof arguments[0] + typeof arguments[1] + typeof a; } f(1);",
          "numberundefinedfunction"},
      // Captured by a closure, and with an eval that sees, assigns and redeclares it.
      {"function f(a) { function a() {} (() => { a = 3; })(); return arguments[0]; } f(1);", "3"},
      {"function f(a) { function a() { return a; } return a() === arguments[0]; } f(1);", "true"},
      {"function f(a) { function a() {} return typeof eval('arguments[0]') + typeof eval('a'); } f(1);",
          "functionfunction"},
      {"function f(a) { function a() {} eval('a = 4'); return arguments[0]; } f(1);", "4"},
      {"function f(a) { function a() {} eval('function a() { return 8; }'); return arguments[0](); } f(1);", "8"},
      // An index with no argument is not mapped.
      {"function f(a) { function a() {} return typeof arguments[0] + arguments.length + typeof a; } f();",
          "undefined0function"},
      {"function* f(a) { function a() {} yield typeof arguments[0]; arguments[0] = 2; yield a; } var g = f(1);"
       " g.next().value + g.next().value;", "function2"},
      {"var out; async function f(a) { function a() {} out = typeof arguments[0]; arguments[0] = 2; out += a; } f(1);"
       " out;", "function2"},
      // Strict code and a list that is not simple have an unmapped object.
      {"function f(a) { 'use strict'; function a() {} return typeof arguments[0] + typeof a; } f(1);", "numberfunction"},
      {"function f(a, b = 1) { function a() {} return typeof arguments[0] + typeof a; } f(1);", "numberfunction"},
      {"function f(a, ...r) { function a() {} return typeof arguments[0] + typeof a; } f(1);", "numberfunction"},
      {"function f({a}) { function a() {} return typeof arguments[0] + typeof a; } f({a: 1});", "objectfunction"},
      // A function of a block has a binding of its own.
      {"function f(a) { { function a() {} } return typeof arguments[0] + typeof a; } f(1);", "numbernumber"},
  };
  for (const auto & c : cases) {
    EXPECT_EQ(Eval(m, c.first.c_str()), c.second) << c.first;
  }
}

// Both kinds of arguments object have an own @@iterator, which is %Array.prototype.values% of the realm and not what
// the program has made of `Array.prototype` since (clauses 10.4.4.6 and 10.4.4.7).
TEST(Run, AnArgumentsObjectIsIterable) {
  for (const char * mode : {"", "'use strict'; "}) {
    Machine m;
    const std::string f = std::string("function f(a) { ") + mode;
    EXPECT_EQ(Eval(m, f + "var s = ''; for (var v of arguments) { s += v; } return s; } f(1, 2, 3);"), "123") << mode;
    EXPECT_EQ(Eval(m, f + "return [...arguments].length; } f(1, 2, 3);"), "3") << mode;
    EXPECT_EQ(Eval(m, f + "var [x, y] = arguments; return x + y; } f(1, 2, 3);"), "3") << mode;
    EXPECT_EQ(Eval(m, f + "var d = Object.getOwnPropertyDescriptor(arguments, Symbol.iterator); return '' + "
                          "(d.value === Array.prototype[Symbol.iterator]) + d.writable + d.enumerable + d.configurable; } f();"),
        "truetruefalsetrue")
        << mode;
    EXPECT_EQ(Eval(m, f + "return '' + delete arguments[Symbol.iterator] + (Symbol.iterator in arguments); } f();"),
        "truefalse")
        << mode;
    EXPECT_EQ(Eval(m, "var was = Array.prototype[Symbol.iterator]; Array.prototype[Symbol.iterator] = 1; " + f +
                          "return arguments[Symbol.iterator] === was; } f();"),
        "true")
        << mode;
  }
  // A mapped object is read through its map as the loop goes.
  Machine m;
  EXPECT_EQ(Eval(m, "function f(a, b) { var s = ''; for (var v of arguments) { b = 7; s += v; } return s; } f(1, 2);"), "17");
}

// A unit needs its features from the realm it runs in, and text compiled at run time is compiled under the realm's
// features, which the compile entry refuses when the build lacks one (contract 14).
TEST(Run, AUnitNeedsItsFeaturesFromItsRealm) {
  Machine m;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_FeatureSet features = GLECMA_FEATURE_SET_INIT;
  ASSERT_EQ(glecma_feature_set_add(&features, "decorators"), GLECMA_OK);
  // No unit with a feature can be made by this build, so one is given a feature after it is installed.
  Parsed p = Parse("1;", false);
  GLECMA_Unit * unit = nullptr;
  ASSERT_EQ(glecma_test_compile(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK);
  m.units.push_back(unit);
  GLECMA_Handle record = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_unit_record_bind(m.w.agent, m.realm, unit->identity, unit->ordinal, &record, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_unit_record_install(m.w.agent, record, unit, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_feature_set_add(&unit->features, "decorators"), GLECMA_OK);
  EXPECT_EQ(glecma_run_prepare_script(m.w.agent, record, GLECMA_NO_HANDLE, &failure), GLECMA_ERR_UNSUPPORTED);
  EXPECT_STREQ(failure.feature, "decorators");
  // A realm that has the feature runs it; text it evals there is refused, since no build has the feature yet.
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, &features, &realm, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_set_current(m.w.agent, realm, nullptr), GLECMA_OK);
  unit->features = GLECMA_FEATURE_SET_INIT;
  EXPECT_EQ(glecma_run_prepare_script(m.w.agent, record, GLECMA_NO_HANDLE, &failure), GLECMA_OK);
  GRCORE_Outcome outcome = GRCORE_OUTCOME_PAUSED;
  EXPECT_EQ(grcore_run(m.w.ctx, glecma_agent_entry, m.w.agent, &outcome), GRCORE_OK);
  const Ran r = m.Run("(0, eval)('1');");
  EXPECT_EQ(r.result, GRCORE_ERR_LIMIT);
  EXPECT_EQ(r.reason, GLECMA_REASON_UNSUPPORTED);
}

// A Module that asks for another cannot run until modules are linked and loaded; one that asks for none runs.
TEST(Run, AModuleThatNeedsLinkingIsRefused) {
  const struct {
    const char * source;
    GLECMA_Result answer;
  } rows[] = {
      {"import 'm';", GLECMA_ERR_UNSUPPORTED},
      {"import {a} from 'm';", GLECMA_ERR_UNSUPPORTED},
      {"export * from 'm';", GLECMA_ERR_UNSUPPORTED},
      {"export {a} from 'm';", GLECMA_ERR_UNSUPPORTED},
      {"export * as n from 'm';", GLECMA_ERR_UNSUPPORTED},
      {"export const a = 1; export default this;", GLECMA_OK},
  };
  for (const auto & row : rows) {
    Machine m;
    Parsed p = ParseModule(row.source);
    ASSERT_EQ(p.result, GLECMA_OK) << row.source;
    GLECMA_Unit * unit = nullptr;
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_test_compile(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK) << row.source;
    m.units.push_back(unit);
    GLECMA_Handle record = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_unit_record_bind(m.w.agent, m.realm, unit->identity, unit->ordinal, &record, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_unit_record_install(m.w.agent, record, unit, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_run_prepare_script(m.w.agent, record, GLECMA_NO_HANDLE, &failure), row.answer) << row.source;
    if (row.answer == GLECMA_OK) {
      GRCORE_Outcome outcome = GRCORE_OUTCOME_PAUSED;
      EXPECT_EQ(grcore_run(m.w.ctx, glecma_agent_entry, m.w.agent, &outcome), GRCORE_OK) << row.source;
      EXPECT_EQ(outcome, GRCORE_OUTCOME_FINISHED) << row.source;
    }
  }
}

// What no story has built is refused as it is compiled. (A function compiled at its first call meets the refusal while it runs,
// which the lazy suite has.)
TEST(Run, AnUnbuiltConstructIsRefusedByTheCompiler) {
  Parsed p = Parse("import('a');", false);
  ASSERT_EQ(p.result, GLECMA_OK);
  GLECMA_Unit * unit = nullptr;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_test_compile(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_ERR_LIMIT);
  EXPECT_EQ(unit, nullptr);
  EXPECT_STREQ(failure.message, "import()");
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
      {"'use strict'; function f(n, a) { return n === 0 ? a.length : f(n - 1, a + 'x'); } f(30, '');", "30"},
      {"var o = {n: 1, m() { return this.n; }}; with (o) { n += 2; var r = m() + typeof zz; } r + o.n;",
          "3undefined3"},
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

/* ---- Suspendable frames --------------------------------------------------------------------------------------- */

namespace {

// Programs whose jobs set `out`: the script's own run drains the queue, and a second script reads the answer.
const struct {
  const char * source;
  const char * expect;
} suspending[] = {
    {"function* g(a) { var o = {a: a}; var s = 't' + a; var x = yield o.a; o.x = x; yield s; return o; } "
     "var it = g(1), r = it.next().value; r += it.next('q').value; var l = it.next().value; var out = r + l.x;",
        "1t1q"},
    {"function* count(n) { for (let i = 0; i < n; i++) { yield () => i; } } "
     "function* all() { yield* count(3); } var out = ''; for (var f of all()) { out += f(); }",
        "012"},
    {"var out = ''; async function f(a) { var o = {a: a}; var v = await o; var w = await ('s' + v.a); "
     "try { await Promise.reject(w + '!'); } catch (e) { out += e; } return o.a; } "
     "f(7).then((v) => { out += v; });",
        "s7!7"},
    {"var out = ''; async function* g() { var k = {k: 'k'}; yield k.k; yield Promise.resolve(k.k + 2); return 'r'; } "
     "async function f() { var it = g(); for (;;) { var r = await it.next(); out += r.value; if (r.done) break; } "
     "for await (var v of ['a', Promise.resolve('b')]) { out += v; } } f();",
        "kk2rab"},
    {"var out = ''; class P extends Promise {} P.all([1, {then(f) { f(2); }}]).then((v) => { out += v.join(''); });"
     "Promise.any([Promise.reject(3)]).catch((e) => { out += e.errors[0]; }); Promise.resolve(4).finally(() => 0)"
     ".then((v) => { out += v; }); Array.fromAsync([5], async (x) => x + 1).then((v) => { out += v[0]; });",
        "31246"},
    {"var out = ''; async function f() { return 1; } f(); function* g() { yield 1; yield 2; } var kept = g(); "
     "kept.next(); out = '' + kept.next().value;",
        "2"},
};

}  // namespace

TEST(Coroutines, SuspendedFramesSurviveCollectionAndRelocation) {
  for (int arm = 0; arm < 4; arm++) {
    for (const auto & program : suspending) {
      WorldConfig c;
      c.torture = arm == 1 || arm == 3 ? 1 : -1;
      c.relocate = arm >= 2 ? 1 : -1;
      c.mark_torture = arm == 3 ? 1 : -1;
      Machine m(c);
      if (arm >= 2) {
        grcore_stack_set_always_move(grcore_context_stack(m.w.ctx), true);
      }
      Ran r = m.Run(program.source);
      ASSERT_EQ(r.result, GRCORE_OK) << "arm " << arm << ": " << program.source << " reason "
                                     << static_cast<int>(r.reason);
      EXPECT_EQ(Eval(m, "out;"), program.expect) << "arm " << arm << ": " << program.source;
    }
  }
}

// A suspended frame holds a counted reference to its code unit: a completed one lets it go as it completes, and an
// abandoned one when it is collected.
TEST(Coroutines, AnAbandonedOrFinishedFrameLetsItsUnitGo) {
  Machine m;
  Ran made = m.Run("var held = []; function* g() { yield 1; } for (var i = 0; i < 20; i++) { held[i] = g(); "
      "held[i].next(); } held[0];");
  ASSERT_EQ(made.result, GRCORE_OK);
  GLECMA_Value cv = GLECMA_UNDEFINED;
  ASSERT_TRUE(glecma_islot_get(m.w.agent, made.value, GLECMA_ISLOT_COROUTINE, &cv));
  const GLECMA_Coroutine * cell = glecma_coroutine_of(m.w.agent, cv);
  ASSERT_NE(cell, nullptr);
  const GLECMA_Unit * unit = cell->unit; // the generator function's, compiled by now
  collect(m.w);
  size_t suspended = glecma_unit_refcount(unit);
  ASSERT_EQ(Eval(m, "for (var i = 0; i < 20; i++) { held[i].next(); } 0;"), "0");
  EXPECT_EQ(glecma_unit_refcount(unit), suspended - 20u) << "a completed frame holds nothing";
  ASSERT_EQ(Eval(m, "for (var i = 0; i < 20; i++) { g().next(); } 0;"), "0");
  collect(m.w);
  EXPECT_EQ(glecma_unit_refcount(unit), suspended - 20u) << "abandoned frames are collected with their generators";
}

// Every promise names the realm it was made in: the constructor's, an async function's and an async generator's.
TEST(Coroutines, APromiseNamesTheRealmItWasMadeIn) {
  Machine m;
  GLECMA_Handle first = m.realm, second = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
  for (const char * source : {"new Promise(function () {});", "async function f() { await 1; } f();",
           "async function* g() {} g().next();", "async function h() {} h();", "Promise.resolve(1).then();"}) {
    for (GLECMA_Handle realm : {first, second}) {
      ASSERT_EQ(glecma_realm_set_current(m.w.agent, realm, nullptr), GLECMA_OK);
      m.realm = realm;
      Ran r = m.Run(source);
      ASSERT_EQ(r.result, GRCORE_OK) << source;
      GLECMA_Value made = GLECMA_UNDEFINED;
      ASSERT_TRUE(glecma_islot_get(m.w.agent, r.value, GLECMA_ISLOT_PROMISE_REALM, &made)) << source;
      EXPECT_EQ(made, get(m.w.agent, realm)) << source;
    }
  }
}

// Every allocation of runs that suspend and resume refused in turn: the run pauses for memory and goes on to the right
// answer, or ends with the memory unwind with nothing left on the stack and nothing a script could catch. Each refusal
// makes a realm of its own, so this is one test a program and kind of refusal: the torture arms run them in shards.
// The refusals of one are shared out between two tests, every other one each.
class SuspendingRefusals : public ::testing::TestWithParam<std::tuple<size_t, GLECMA_FaultKind, int>> {};

TEST_P(SuspendingRefusals, EveryAllocationRefusedInTurn) {
  const auto & program = suspending[std::get<0>(GetParam())];
  refuse_every_allocation(program.source, std::get<1>(GetParam()), program.expect, "out;", std::get<2>(GetParam()));
}

INSTANTIATE_TEST_SUITE_P(Programs, SuspendingRefusals,
    ::testing::Combine(::testing::Range(size_t{0}, sizeof(suspending) / sizeof(suspending[0])),
        ::testing::Values(GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM), ::testing::Values(0, 1)));

// A sweep over the two kinds of refusal, a test each, so that neither fills a torture arm by itself.
class RunRefusals : public ::testing::TestWithParam<GLECMA_FaultKind> {};
INSTANTIATE_TEST_SUITE_P(Kinds, RunRefusals, ::testing::Values(GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM));

// The mapped arguments object of a function with more parameters than the interpreter keeps flags for in its own frame:
// every one is mapped, a repeated name is not, and a refusal of the longer list is the run's.
TEST(Run, AMappedArgumentsObjectOfManyParametersMapsThemAll) {
  Machine m;
  std::string params, values;
  for (int i = 0; i < 600; i++) {
    params += std::string(i != 0 ? "," : "") + "p" + std::to_string(i);
    values += std::string(i != 0 ? "," : "") + std::to_string(i);
  }
  const std::string source = "function f(" + params + ", p0) { arguments[599] = 'a'; p300 = 'b'; arguments[0] = 'c';"
                             " return [arguments.length, p599, arguments[300], p0, arguments[600], p598].join(); }"
                             " f(" + values + ",'last');";
  EXPECT_EQ(Eval(m, source), "601,a,b,last,last,598");
}

// Lists a program can make long, each built by a loop of the engine: none may run out of the handles of one scope.
TEST(Run, LongListsOfEveryKindRun) {
  if (under_torture()) {
    GTEST_SKIP() << "thousands of items under a collection at every point take hours; what is held is the handle cap";
  }
  const int n = 3000;
  std::string names, numbers, keys, holes, subs, fields, lets, sum, cases, pattern;
  for (int i = 0; i < n; i++) {
    const std::string k = std::to_string(i);
    const char * const c = i != 0 ? "," : "";
    names += c + ("p" + k);
    numbers += c + k;
    keys += c + ("k" + k + ":" + k);
    subs += "${" + k + "}|";
    fields += "f" + k + " = " + k + "; ";
    lets += "let v" + k + " = " + k + "; ";
    sum += c + ("v" + k);
    cases += "case " + k + ": return " + k + "; ";
  }
  const std::string total = std::to_string(n);
  const std::pair<std::string, std::string> programs[] = {
      {"(function () { 'use strict'; return arguments.length; })(" + numbers + ")", total},
      {"(function () { return arguments[2999]; })(" + numbers + ")", "2999"},
      {"(function (a) { a = 'x'; return arguments[0]; })(" + numbers + ")", "x"},
      {"(function (" + names + ") { return p2999; })(" + numbers + ")", "2999"},
      {"(function (...r) { return r.length; })(" + numbers + ")", total},
      {"(function () { return arguments.length; }).apply(null, new Array(3000))", total},
      {"(function () { return arguments.length; }).bind(null, " + numbers + ")()", total},
      {"new Function('" + names + "', 'return p2999')(" + numbers + ")", "2999"},
      {"Math.max(..." "[" + numbers + "])", "2999"},
      {"[" + numbers + "].length", total},
      {"Object.keys({" + keys + "}).length", total},
      {"(function (t) { return t.length; })`" + subs + "`", std::to_string(n + 1)},
      {"`" + subs + "`.length > 9000", "true"},
      {"var [" + names + "] = [" + numbers + "]; p2999", "2999"},
      {"var {" + keys.substr(0, 0) + "...rest} = {" + keys + "}; Object.keys(rest).length", total},
      {"class C { " + fields + "} new C().f2999", "2999"},
      {lets + "[" + sum + "].reduce((a, b) => a + b)", std::to_string((long long)n * (n - 1) / 2)},
      {"(function () { " + lets + "return (function () { return [" + sum + "].reduce((a, b) => a + b); })(); })()",
          std::to_string((long long)n * (n - 1) / 2)},
      {"(function (x) { switch (x) { " + cases + "} })(2999)", "2999"},
      {"class B { constructor() { this.n = arguments.length; } } class D extends B {} new D(" + numbers + ").n", total},
      {"Reflect.construct(function () { this.n = arguments.length; }, new Array(3000)).n", total},
      {"var re = new RegExp(Array.from({length: 3000}, (_, i) => '(?<g' + i + '>a?)').join('')); Object.keys(re.exec('a').groups).length", total},
      {"var re = new RegExp('(a)?'.repeat(3000), 'gd'); re.exec('aaa').indices.length", std::to_string(n + 1)},
      {"'a'.replace(new RegExp('(b)?'.repeat(3000) + 'a'), (...m) => m.length)", std::to_string(n + 3)},
      {"'xax'.split(new RegExp('(b)?'.repeat(3000) + 'a')).length", std::to_string(n + 2)},
      {"var s = ''; for (var i = 0; i < 3000; i++) s += 'm' + i + '(){} static #p' + i + ' = 1; #q' + i + '; '; eval('(class { ' + s + '})').name", ""},
      {"var s = ''; for (var i = 0; i < 3000; i++) s += 'yield ' + i + ';'; [...new Function('return function* () {' + s + '}')()()].length", total},
      {"Object.keys(Object.fromEntries(Object.entries({" + keys + "}))).length", total},
      {"var done = 0; Promise.all([" + numbers + "]).then(v => done = v.length); Promise.allSettled([" + numbers + "]).then(v => done += v.length); 1", "1"},
      {"Reflect.ownKeys(Object.assign({}, {" + keys + "}, 'abc'.repeat(3000))).length > 9000", "true"},
      {"var o = {" + keys + "}; var c = 0; for (var k in o) c++; c", total},
      {"var t = new Int8Array([" + numbers + "]); Object.keys(t).length + t.toSorted().length", std::to_string(2 * n)},
      {"Object.getOwnPropertyNames(new Proxy(Object.freeze([" + numbers + "]), {})).length", std::to_string(n + 1)},
      {"var a = new Array(9000).fill(1); var p = new Proxy(a, {}); Object.freeze(p); Object.isFrozen(p)", "true"},
      {"var a = new Array(9000).fill(1); Object.freeze(a); Object.isFrozen(a)", "true"},
      {"var o = {" + keys + "}; Object.seal(o); Object.isSealed(o)", "true"},
      {"'x'.repeat(9000).split(/(y)?x/).length", "18001"},
      {"var m = /" + std::string("()(y)?") + "/g; 'x'.repeat(9000).replace(/(y)?x/g, '$1').length", "0"},
      {"JSON.parse(JSON.stringify([" + numbers + "], null, 1)).length", total},
      {"JSON.parse(JSON.stringify({" + keys + "}), (k, v) => v).k2999", "2999"},
      {"Error.stackTraceLimit = 9000; (function f(n) { return n ? f(n - 1) : new Error().stack.split('\\n').length; })(3000) > 3000", "true"},
      {"eval('" + lets + "'); v2999 = 1", "1"},
      {"eval('var " + names + "'); typeof p2999", "undefined"},
      {"(function () { eval('var " + names + "'); return typeof p2999; })()", "undefined"},
      {"var fs = []; for (let " + names + ", i = 0; i < 2; i++) { fs.push(() => i + String(p2999)); } fs[1]()", "1undefined"},
      {"var p = new Proxy({}, {ownKeys: () => Object.keys({" + keys + "}), getOwnPropertyDescriptor: () => ({value: 1, enumerable: true, configurable: true})}); Object.keys(p).length", total},
      {"Object.keys(Object.defineProperties({}, Object.getOwnPropertyDescriptors({" + keys + "}))).length", total},
      {"Array.from(new Set([" + numbers + "])).concat([" + numbers + "]).sort().join().length > 9000", "true"},
      {"[].splice.call([], 0, 0, " + numbers + "); String.fromCharCode(" + numbers + ").length", total},
  };
  for (const auto & program : programs) {
    Machine m;
    SCOPED_TRACE(program.first.substr(0, 60));
    EXPECT_EQ(Eval(m, program.first), program.second);
  }
}

// ---- Clauses the inventory names this file for ------------------------------------------------

// Clause 10.2.4.1: one %ThrowTypeError% a realm, frozen, with a length of 0 and an empty name, and it is what every
// poisoned accessor is.
TEST(Run, TheThrowTypeErrorFunctionIsOneFrozenFunction) {
  Machine m;
  EXPECT_EQ(Eval(m,
      "var P = Function.prototype;\n"
      "var c = Object.getOwnPropertyDescriptor(P, 'caller'), a = Object.getOwnPropertyDescriptor(P, 'arguments');\n"
      "var u = Object.getOwnPropertyDescriptor((function () { 'use strict'; return arguments; })(), 'callee');\n"
      "var t = u.get; var thrown = 0; try { t(); } catch (e) { thrown = e instanceof TypeError ? 1 : 2; }\n"
      "[c.get === t, c.set === t, a.get === t, a.set === t, u.set === t, t.length, t.name === '',\n"
      " Object.isFrozen(t), Object.isExtensible(t), Object.getPrototypeOf(t) === P, thrown].join()"),
      "true,true,true,true,true,0,true,true,false,true,1");
}

// Clause 10.4.4: what unlinks an index of a mapped arguments object from its parameter, and what does not.
TEST(Run, TheMappingOfAnArgumentsObjectEndsWhereTheClausesEndIt) {
  const std::pair<const char *, const char *> programs[] = {
      {"(function (a) { arguments[0] = 2; var x = a; a = 3; return [x, arguments[0]].join(); })(1)", "2,3"},
      {"(function (a) { delete arguments[0]; arguments[0] = 2; return [a, arguments[0]].join(); })(1)", "1,2"},
      {"(function (a) { Object.defineProperty(arguments, 0, {value: 5}); var x = a; a = 7;"
       " return [x, arguments[0]].join(); })(1)", "5,7"},
      {"(function (a) { Object.defineProperty(arguments, 0, {writable: false}); a = 7; return [a, arguments[0]].join(); })(1)",
          "7,1"},
      {"(function (a) { Object.defineProperty(arguments, 0, {value: 4, writable: false}); var x = a; a = 7;"
       " return [x, arguments[0]].join(); })(1)", "4,4"},
      {"(function (a) { Object.defineProperty(arguments, 0, {get() { return 9; }, configurable: true}); a = 7;"
       " return [a, arguments[0]].join(); })(1)", "7,9"},
      {"(function (a) { Object.defineProperty(arguments, 0, {enumerable: false}); a = 7; return [arguments[0],"
       " Object.keys(arguments).length].join(); })(1)", "7,0"},
      {"(function (a) { Object.freeze(arguments); a = 7; return [a, arguments[0]].join(); })(1)", "7,1"},
      {"(function (a, b) { b = 7; return [arguments.length, arguments[1]].join(); })(1)", "1,"},
  };
  for (const auto & program : programs) {
    Machine m;
    SCOPED_TRACE(program.first);
    EXPECT_EQ(Eval(m, program.first), program.second);
  }
}

// Clause 10.4.7: Object.prototype takes no prototype but the null it has.
TEST(Run, ObjectPrototypeIsAnImmutablePrototypeObject) {
  Machine m;
  EXPECT_EQ(Eval(m,
      "var P = Object.prototype, kinds = [];\n"
      "try { Object.setPrototypeOf(P, {}); } catch (e) { kinds.push(e instanceof TypeError); }\n"
      "try { P.__proto__ = {}; } catch (e) { kinds.push(e instanceof TypeError); }\n"
      "[Reflect.setPrototypeOf(P, {}), Reflect.setPrototypeOf(P, null), Object.getPrototypeOf(P), kinds.join(),"
      " Object.isExtensible(P)].join(';')"),
      "false;true;;true,true;true");
}

// Clause B.3.5: a var in a for-in head of sloppy code may have an initializer, evaluated once before the object.
TEST(Run, AForInInitializerOfAnnexBRunsOnceBeforeTheObject) {
  Machine m;
  EXPECT_EQ(Eval(m,
      "var log = [];\n"
      "for (var k = (log.push('init'), 'i') in (log.push('object:' + k), {a: 1, b: 2})) log.push(k);\n"
      "for (var z = (log.push('empty'), 'kept') in {}) {}\n"
      "log.push(z); log.join()"),
      "init,object:i,a,b,empty,kept");
}

// Clause B.3.9 (web compatibility): a call as an assignment target in sloppy code is made, and then a ReferenceError,
// before the right-hand side is evaluated.
TEST(Run, ACallAsAnAssignmentTargetIsAReferenceErrorAfterTheCall) {
  const char * const targets[] = {"f() = g()", "f() += g()", "f()++", "++f()", "for (f() in {a: 1}) g()",
      "for (f() of [1]) g()"};
  for (const char * target : targets) {
    Machine m;
    SCOPED_TRACE(target);
    EXPECT_EQ(Eval(m, std::string("var log = [], n = 'none'; function f() { log.push('f'); } function g() { log.push('g'); }"
        " try { ") + target + "; } catch (e) { n = e.constructor.name; } log.join() + ';' + n"),
        "f;ReferenceError");
  }
}

// Clause B.2: the additional properties of the built-ins, one use of each family (escape and unescape at length are in
// test_global.cpp, the Date methods in test_date.cpp).
TEST(Run, TheAdditionalBuiltInPropertiesOfAnnexB) {
  Machine m;
  EXPECT_EQ(Eval(m,
      "var o = {}, p = {x: 1};\n"
      "o.__proto__ = p; var proto = Object.getPrototypeOf(o) === p && o.__proto__ === p;\n"
      "o.__defineGetter__('g', function () { return this.x + 1; });\n"
      "var seen; o.__defineSetter__('s', function (v) { seen = v; }); o.s = 4;\n"
      "[proto, o.g, seen, typeof o.__lookupGetter__('g'), typeof o.__lookupSetter__('s'), o.__lookupGetter__('s'),\n"
      " 'abcdef'.substr(-3, 2), 'a'.anchor('\"'), 'a'.bold(), 'a'.link('u'), 'ab'.trimLeft === 'ab'.trimStart,\n"
      " 'ab'.trimRight === String.prototype.trimEnd, escape('a b\\u0100'), unescape('%u0100%20').length].join()"),
      "true,2,4,function,function,,de,<a name=\"&quot;\">a</a>,<b>a</b>,<a href=\"u\">a</a>,true,true,a%20b%u0100,2");
}

// A host's call of a script function: a run of its own, with the arguments of the slot array and `this` undefined, which
// sloppy code sees as the global object (clause 10.2.1.2).
TEST(Run, AHostCallsAScriptFunction) {
  Machine m;
  const Ran made = m.Run("(function (a, b) { return String(a * 10 + b) + (this === globalThis) + arguments.length; });");
  ASSERT_EQ(made.result, GRCORE_OK);
  GLECMA_Handle function = hold(m.w.agent, made.value), arguments = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_slots_new(m.w.agent, 2, &arguments, nullptr), GLECMA_OK);
  GLECMA_Value words = GLECMA_UNDEFINED;
  ASSERT_EQ(glecma_handle_get(m.w.agent, arguments, &words), GLECMA_OK);
  ASSERT_EQ(glecma_slots_set(m.w.agent, arguments, 0, glecma_number_from_int32(4)), GLECMA_OK);
  ASSERT_EQ(glecma_slots_set(m.w.agent, arguments, 1, glecma_number_from_int32(2)), GLECMA_OK);
  for (GLECMA_Handle with : {arguments, static_cast<GLECMA_Handle>(GLECMA_NO_HANDLE)}) {
    ASSERT_EQ(glecma_run_prepare_call(m.w.agent, function, GLECMA_NO_HANDLE, with, nullptr), GLECMA_OK);
    GRCORE_Outcome outcome;
    ASSERT_EQ(grcore_run(m.w.ctx, glecma_agent_entry, m.w.agent, &outcome), GRCORE_OK);
    EXPECT_EQ(m.Describe(glecma_agent_root(m.w.agent, GLECMA_ROOT_RUN_RESULT)), with == arguments ? "42true2" : "NaNtrue0");
  }
  // What is no script function is refused.
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  EXPECT_NE(glecma_run_prepare_call(m.w.agent, arguments, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, &failure), GLECMA_OK);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// ---- Proper tail calls (clause 15.10) ----------------------------------------------------------

namespace {

// The bytes the guest stack had to hold at most (its buffer only grows) after running `source`.
size_t high_water(Copies<Machine> & machines, const std::string & source, const std::string & want) {
  return machines.step([&](Machine & m, StepResult & result) {
    EXPECT_EQ(Eval(m, source), want) << source;
    result.n[0] = grcore_stack_bytes_capacity(grcore_context_stack(m.w.ctx));
  }).n[0];
}

// `body` is a strict function f(n) that recurses from a tail position until n is 0 and then yields 'end'.
std::string recursion(const std::string & body, int n) {
  return "'use strict';\n" + body + "\nf(" + std::to_string(n) + ");";
}

const char * const kTailForms[] = {
    "function f(n) { return n === 0 ? 'end' : f(n - 1); }",
    "function f(n) { if (n === 0) return 'end'; return f(n - 1); }",
    "function f(n) { return n === 0 && 'end' || f(n - 1); }",
    "function f(n) { return n !== 0 ? n > 0 && f(n - 1) : 'end'; }",
    "function f(n) { return (n === 0 ? 'end' : null) ?? f(n - 1); }",
    "function f(n) { return n === 0 ? 'end' : (n, f(n - 1)); }",
    "function f(n) { return n === 0 ? 'end' : f?.(n - 1); }",
    "const f = (n) => n === 0 ? 'end' : f(n - 1);",
    "const o = { m(n) { return n === 0 ? 'end' : this.m(n - 1); } }; function f(n) { return o.m(n); }",
    "function f(n) { return n === 0 ? 'end' : f(...[n - 1]); }",
    "function f(strings, n) { if (n === undefined) { n = strings; } return n === 0 ? 'end' : f`${n - 1}`; }",
    "function f(n) { return n === 0 ? 'end' : g(n - 1); } function g(n) { return f(n); }",
    "function f(n) { switch (n) { case 0: return 'end'; default: return f(n - 1); } }",
    "function f(n) { for (;;) { if (n === 0) return 'end'; return f(n - 1); } }",
    "function f(n) { try { if (n === 0) return 'end'; throw 0; } catch (e) { return f(n - 1); } }",
    "function f(n) { try { } finally { if (n !== 0) return f(n - 1); } return 'end'; }",
    "function f(n) { return n === 0 ? 'end' : f.call(null, n - 1); }",
    "function f(n) { return n === 0 ? 'end' : f.apply(null, [n - 1]); }",
    "function g(k, n) { return n === 0 ? 'end' : f(n - 1); } const b = g.bind(null, 1); function f(n) { return b(n); }",
};

}  // namespace

// Tail calls through every way a frame is replaced, with every allocation refused in turn: the answer, or the memory
// unwind with nothing left on the stack. A refusal before the old frame is dropped is retried from it.
TEST_P(RunRefusals, EveryAllocationOfTailCallsRefusedInTurn) {
  const std::string program =
      "'use strict'; function f(n, ...rest) { return n === 0 ? rest.length : f(...[n - 1, 'a', 'b']); } "
      "function g(n) { return n === 0 ? '' + f(3) : h.call({}, n - 1); } const h = g.bind(null); "
      "function t(s, n) { return n === undefined ? g(3) : t`${undefined}`; } t(0, 1) + [f(2)].length;";
  refuse_every_allocation(program, GetParam(), "21");
}

// A `with` over an object whose every step is script: unscopables, a getter and a setter, and a call that takes the
// object as `this`.
const char kWith[] =
    "var k = 0; var o = { get [Symbol.unscopables]() { k++; return { hidden: true }; }, "
    "get a() { return this.b + 1; }, set a(v) { this.b = v; }, b: 1, c: 1, f() { return this.b; }, hidden: 'o' }; "
    "var hidden = 'g'; var r = ''; with (o) { a += 1; var v = f(); c++; delete c; r = v + hidden + typeof c + a; "
    "(function () { r += b; u = `${a}`; })(); } r + u + (k > 0);";

TEST(Run, AWithRunsItsObjectsOwnSteps) {
  Machine m;
  EXPECT_EQ(Eval(m, kWith), "3gundefined4" "3" "4true");
  Machine strict;
  EXPECT_EQ(Eval(strict,
                "var o = {p: 1}, got = 'none'; with (o) { var f = function () { 'use strict'; try { gone = 1; } catch (e) "
                "{ got = e.name; } }; } f(); got;"),
      "ReferenceError");
}

TEST_P(RunRefusals, EveryAllocationOfAWithRefusedInTurn) {
  refuse_every_allocation(kWith, GetParam(), "3gundefined434true");
}

// ---- The text `eval` and a dynamic function compile --------------------------------------------

// Calls `code` through indirect eval or Function and answers "ok" or the error's name, with its code checked.
void expect_cap(Machine & m, const std::string & call, GLECMA_ErrorCode code) {
  m.keep_pending = true;
  Ran r = m.Run(call);
  ASSERT_EQ(r.result, GRCORE_ERR_GUEST) << call;
  GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
  ASSERT_TRUE(glecma_error_kind(m.w.agent, r.thrown, &kind)) << call;
  EXPECT_EQ(kind, GLECMA_ERROR_RANGE) << call;
  EXPECT_EQ(glecma_error_code(m.w.agent, r.thrown), static_cast<uint32_t>(code)) << call;
}

TEST(Run, AFrontEndCapMetAtRunTimeIsACatchableRangeErrorNamingIt) {
  // Each row: the cap, the text at the cap and the text one past it, evaluated by both forms.
  const struct {
    uint64_t GLECMA_Limits::*member;
    uint64_t cap;
    const char * within;
    const char * past;
    GLECMA_ErrorCode code;
  } rows[] = {
      // Function reads the assembled function's text, so the cap leaves room for what it puts around the body.
      {&GLECMA_Limits::source_units, 64, "1 + 1 /* 0123456789 */",
          "1 + 1 /* 012345678901234567890123456789012345678901234567890123456789 */",
          GLECMA_ERROR_CODE_CAP_SOURCE_UNITS},
      {&GLECMA_Limits::tokens, 40, "1+1+1", "1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1+1", GLECMA_ERROR_CODE_CAP_TOKENS},
      {&GLECMA_Limits::literal_length, 24, "'0123456789'", "'0123456789012345678901234567890'",
          GLECMA_ERROR_CODE_CAP_LITERAL_LENGTH},
      {&GLECMA_Limits::nesting, 12, "[[1]]", "[[[[[[[[[[[[[[1]]]]]]]]]]]]]]", GLECMA_ERROR_CODE_CAP_NESTING},
      {&GLECMA_Limits::nodes, 24, "1+1", "[1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1]",
          GLECMA_ERROR_CODE_CAP_NODES},
  };
  for (const auto & row : rows) {
    for (const std::string form : {"eval", "(0, eval)", "Function"}) {
      Machine m;
      m.w.agent->run_limits.*row.member = row.cap;
      EXPECT_EQ(Eval(m, form + "(\"" + row.within + "\"); 'ok';"), "ok") << form << " " << row.within;
      EXPECT_EQ(Eval(m, "var r; try { " + form + "(\"" + row.past + "\"); r = 'ok'; } catch (e) { r = e.name; } r;"),
          "RangeError")
          << form << " " << row.past;
      expect_cap(m, form + "(\"" + row.past + "\");", row.code);
    }
  }
}

// The public way a host holds run-time text to less than the defaults (or more): set on the options, read at attach.
TEST(Run, AHostSetsTheCapsOnTextCompiledAtRunTime) {
  auto world = [](const GLECMA_Limits * limits) {
    WorldConfig c;
    c.engine_options = [limits](GRCORE_Options * o) {
      EXPECT_EQ(glecma_engine_set_run_time_limits(o, limits), GLECMA_OK);
    };
    return c;
  };
  GLECMA_Limits tight = GLECMA_LIMITS_INIT;
  tight.literal_length = 24;
  const std::string past = "'0123456789012345678901234567890'";
  for (const std::string form : {"eval", "(0, eval)", "Function"}) {
    Machine held(world(&tight));
    expect_cap(held, form + "(\"" + past + "\");", GLECMA_ERROR_CODE_CAP_LITERAL_LENGTH);
  }
  // The host's own source is not held to them, and a NULL gives the defaults back.
  Machine source(world(&tight));
  EXPECT_EQ(Eval(source, past + ".length;"), "31");
  Machine none(world(nullptr));
  EXPECT_EQ(Eval(none, "eval(\"" + past + "\").length;"), "31");
  // A struct of an older size sets the members it has.
  GLECMA_Limits older = GLECMA_LIMITS_INIT;
  older.size = static_cast<uint32_t>(offsetof(GLECMA_Limits, literal_length));
  older.literal_length = 1;
  Machine partial(world(&older));
  EXPECT_EQ(Eval(partial, "eval(\"" + past + "\").length;"), "31");
  // A cap met only when a function of the text is compiled, at its first call, holds too.
  GLECMA_Limits shallow = GLECMA_LIMITS_INIT;
  shallow.function_depth = 2;
  Machine depth(world(&shallow));
  expect_cap(depth, "(0, eval)('(function () { return function () { return function () {}; }; })')()()();",
      GLECMA_ERROR_CODE_CAP_FUNCTION_DEPTH);
  // Native stack: the smaller of the host's cap and what the context has left.
  GLECMA_Limits flat = GLECMA_LIMITS_INIT;
  flat.native_stack_bytes = 8u * 1024u;
  WorldConfig both = world(&flat);
  both.engine_options = [&flat](GRCORE_Options * o) {
    EXPECT_EQ(glecma_engine_set_run_time_limits(o, &flat), GLECMA_OK);
    EXPECT_EQ(grcore_options_set_native_stack_bytes(o, 512u * 1024u), GRCORE_OK);
  };
  Machine narrow(both);
  const std::string deep = std::string(200, '[') + "1" + std::string(200, ']');
  expect_cap(narrow, "(0, eval)('" + deep + "');", GLECMA_ERROR_CODE_CAP_NATIVE_STACK);
  // Refusals.
  GRCORE_Options * o = nullptr;
  ASSERT_EQ(grcore_options_create(nullptr, &o), GRCORE_OK);
  EXPECT_EQ(glecma_engine_set_run_time_limits(nullptr, &tight), GLECMA_ERR_INVALID);
  GLECMA_Limits small = GLECMA_LIMITS_INIT;
  small.size = 4;
  EXPECT_EQ(glecma_engine_set_run_time_limits(o, &small), GLECMA_ERR_INVALID);
  grcore_options_destroy(o);
}

// What the context's native limit word leaves is what the compile inside a run may use.
TEST(Run, RunTimeTextIsCompiledInTheNativeStackTheContextLeaves) {
  auto world = [](uint64_t bytes) {
    WorldConfig c;
    c.engine_options = [bytes](GRCORE_Options * o) { (void)grcore_options_set_native_stack_bytes(o, bytes); };
    return c;
  };
  // Arrays nested to the parser's nesting cap, less what Function and the script around them take.
  const std::string deep = std::string(250, '[') + "1" + std::string(250, ']');
  const std::string call = "var t = '" + deep + "'; (0, eval)(t).length + Function('return ' + t)().length;";
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
  // The default grant: the parse of this text takes near half of it, and how near depends on the compiler's frames. This
  // is the release build's claim; a sanitizer's frames are larger, and the default cap on the stack stays what it is.
  Machine wide(world(1024u * 1024u));
  EXPECT_EQ(Eval(wide, call), "2");
#endif
  Machine narrow(world(16u * 1024u));
  expect_cap(narrow, call, GLECMA_ERROR_CODE_CAP_NATIVE_STACK);
}

#if !defined(_WIN32)
// Runs `body` on a thread whose whole stack is `bytes`.
static void OnThreadOf(size_t bytes, const std::function<void()> & body) {
  pthread_attr_t attr;
  ASSERT_EQ(pthread_attr_init(&attr), 0);
  ASSERT_EQ(pthread_attr_setstacksize(&attr, bytes), 0);
  pthread_t thread;
  ASSERT_EQ(pthread_create(&thread, &attr,
                [](void * arg) -> void * {
                  (*static_cast<const std::function<void()> *>(arg))();
                  return nullptr;
                },
                const_cast<std::function<void()> *>(&body)),
      0);
  pthread_join(thread, nullptr);
  pthread_attr_destroy(&attr);
}

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
static constexpr size_t kStackScale = 4; // a sanitizer's frames are several times larger
#else
static constexpr size_t kStackScale = 1;
#endif

#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
// As above, the release build's frames.
/* The smallest native stack the library supports with its default limits: a thread of 1 MiB whose context grants
 * 896 KiB of it. Every text the parser's nesting cap admits is read and compiled inside a run there, and one level
 * past the cap meets that cap and not the stack. */
TEST(Run, TheNestingCapIsCompiledAtRunTimeOnTheSmallestSupportedStack) {
  auto repeat = [](const std::string & open, const std::string & mid, const std::string & close, size_t n) {
    std::string out;
    for (size_t i = 0; i < n; i++) {
      out += open;
    }
    out += mid;
    for (size_t i = 0; i < n; i++) {
      out += close;
    }
    return out;
  };
  const struct {
    const char * open;
    const char * mid;
    const char * close;
    const char * tail;
  } shapes[] = {
      {"(", "1", ")", ""}, {"[", "1", "]", ""}, {"({a:", "1", "})", ""}, {"() => ", "1", "", ""}, {"f(", "1", ")", ""},
      {"`${", "1", "}`", ""}, {"[", "x", "]", " = [1]"}, {"(a = ", "1", ") => 0", ""},
      {"function f() {", "", "}", ""}, {"class A { m() {", "", "}}", ""}, {"{", "", "}", ""}, {"if (1) ", "1;", "", ""},
  };
  OnThreadOf(1024u * 1024u, [&] {
    WorldConfig c;
    c.engine_options = [](GRCORE_Options * o) {
      EXPECT_EQ(grcore_options_set_native_stack_bytes(o, 896u * 1024u), GRCORE_OK);
    };
    for (const auto & shape : shapes) {
      auto text = [&](size_t n) { return repeat(shape.open, shape.mid, shape.close, n) + shape.tail; };
      size_t low = 1, high = 400;
      while (low + 1 < high) {
        const size_t middle = (low + high) / 2;
        (Parse(text(middle), false).result == GLECMA_OK ? low : high) = middle;
      }
      ASSERT_GT(low, 40u) << shape.open;
      for (const std::string form : {"(0, eval)", "eval", "Function"}) {
        Machine m(c);
        // Function reads its text inside a function in parentheses, which takes a few levels of the cap.
        const size_t depth = form == "Function" ? low - 5 : low;
        EXPECT_EQ(Eval(m, "var r = 'ok'; try { " + form + "(\"" + text(depth) + "\"); } catch (e) { if (e.name === "
                          "'RangeError' || e.name === 'SyntaxError') r = e.name; } r;"),
            "ok")
            << form << " " << shape.open << " " << depth;
        expect_cap(m, form + "(\"" + text(low + 1) + "\");", GLECMA_ERROR_CODE_CAP_NESTING);
      }
    }
  });
}
#endif

// A script recurses to the engine's depth cap on a thread with a small native stack: a call pushes a guest frame.
TEST(Run, AScriptRecursesToTheDepthCapOnASmallNativeStack) {
  OnThreadOf(kStackScale * 128u * 1024u, [&] {
    Machine m;
    EXPECT_EQ(Eval(m, "var n = 0; function r() { n++; r(); } try { r(); } catch (e) { e.name; }"), "RangeError");
    EXPECT_EQ(Eval(m, "n > 9000;"), "true");
  });
}
#endif

TEST(Run, CompilingRunTimeTextIsChargedByItsLengthWhateverTheResult) {
  auto fuel = [](const std::string & text) {
    Machine m;
    EXPECT_EQ(Eval(m, "1;"), "1");
    const uint64_t before = grcore_context_fuel_used(m.w.ctx);
    (void)m.Run("try { (0, eval)('" + text + "'); } catch (e) {}");
    return grcore_context_fuel_used(m.w.ctx) - before;
  };
  // Both pad to one length; neither runs anything, and one is refused at its last character.
  const std::string pad(100000, ' ');
  const uint64_t compiles = fuel("0;" + pad + ";");
  const uint64_t refused = fuel("0;" + pad + ")");
  // Sixteen work units to a fuel, taken by the whole poll interval of 4096; the rest is the instruction's own cost.
  EXPECT_GE(compiles, pad.size() / 4096u * 256u);
  EXPECT_LT(compiles > refused ? compiles - refused : refused - compiles, 512u)
      << "compiled " << compiles << " refused " << refused;
}

// Fuel is a property of the program, not of what the engine has kept: the second compile of one text is charged as the
// first was.
TEST(Run, AFirstAndARepeatedCompileOfOneTextAreChargedAlike) {
  for (const char * call : {"(0, eval)(text);", "Function('a', text);"}) {
    Machine m;
    const std::string body = "var x = 0;" + std::string(40000, ' ') + "x = x + 1;";
    EXPECT_EQ(Eval(m, "var text = '" + body + "'; 1;"), "1");
    uint64_t spent[3];
    for (uint64_t & one : spent) {
      const uint64_t before = grcore_context_fuel_used(m.w.ctx);
      (void)m.Run(call);
      one = grcore_context_fuel_used(m.w.ctx) - before;
    }
    EXPECT_GE(spent[0], body.size() / 4096u * 256u) << call;
    EXPECT_EQ(spent[0], spent[1]) << call;
    EXPECT_EQ(spent[1], spent[2]) << call;
  }
}

TEST(Run, EachEvalAndDynamicFunctionCallMakesItsOwnEvaluation) {
  Machine m;
  // One text twice: the same site gives two template objects. One function called twice gives one.
  EXPECT_EQ(Eval(m, "function t(s) { return s; } var text = 't`x`'; String((0, eval)(text) === (0, eval)(text));"),
      "false");
  EXPECT_EQ(Eval(m, "var f = Function('return t`y`'), g = Function('return t`y`'); (f() === g()) + ' ' + (f() === f());"),
      "false true");
}

TEST_P(RunRefusals, EveryAllocationOfRunTimeCompilesRefusedInTurn) {
  refuse_every_allocation("var f = Function('a', 'return function () { return a + 1; }'); f(1)() + (0, eval)('var q = 3; q') + "
                          "(function () { var z = 1; return eval('var w = z; { function h() {} } w'); })() - 1;",
      GetParam(), "5");
}

// Under the heap's collection torture every allocation collects and every collection walks the stack, so the deep
// recursions there are shallower: still far past what the stack first holds, which is what shows a frame was kept.
int depth(int plain, int tortured) {
  return under_torture() ? tortured : plain;
}

TEST(Run, ATailCallTakesTheCallersPlaceOnTheGuestStack) {
  Copies<Machine> machines = machine_copies();
  for (const char * form : kTailForms) {
    const size_t shallow = high_water(machines, recursion(form, 40), "end");
    const size_t deep = high_water(machines, recursion(form, depth(100000, 600)), "end");
    EXPECT_EQ(shallow, deep) << form;
  }
}

TEST(Run, ATailCallCountsTheFramesItDropped) {
  Machine m;
  FrameTrace t;
  ASSERT_EQ(frame_trace_attach(m.w.agent, &t), GLECMA_OK);
  EXPECT_EQ(Eval(m, recursion("function f(n) { for (var i = 0; i < 1; i++) {} return n === 0 ? 'end' : f(n - 1); }", 300)),
      "end");
  EXPECT_GE(t.max_elided, 299u);
  EXPECT_LE(t.max_frames, 3u);
}

TEST(Run, ACallOutsideATailPositionKeepsItsCaller) {
  const char * const kept[] = {
      "function f(n) { return n === 0 ? 'end' : '' + f(n - 1); }",
      "function f(n) { try { return n === 0 ? 'end' : f(n - 1); } catch (e) { throw e; } }",
      "function f(n) { try { return n === 0 ? 'end' : f(n - 1); } finally { } }",
      "function f(n) { try { throw 0; } catch (e) { return n === 0 ? 'end' : f(n - 1); } finally { } }",
      "function f(n) { for (const x of [1]) { return n === 0 ? 'end' : f(n - 1); } }",
  };
  Copies<Machine> machines = machine_copies();
  for (const char * form : kept) {
    EXPECT_LT(high_water(machines, recursion(form, 10), "end"), high_water(machines, recursion(form, depth(2000, 600)), "end")) << form;
  }
  // Sloppy code has no tail position.
  const std::string sloppy = "function f(n) { return n === 0 ? 'end' : f(n - 1); }";
  EXPECT_LT(high_water(machines, sloppy + " f(10);", "end"), high_water(machines, sloppy + " f(" + std::to_string(depth(2000, 600)) + ");", "end"));
}

TEST(Run, ATailCallOutOfAConstructorKeepsTheObjectItMade) {
  Machine m;
  EXPECT_EQ(Eval(m, "'use strict'; function g() { return 1; } function F() { this.x = 7; return g(); } new F().x;"), "7");
  EXPECT_EQ(Eval(m, "'use strict'; function g() { return { x: 8 }; } function F() { this.x = 7; return g(); } new F().x;"),
      "8");
  EXPECT_EQ(Eval(m, "class A {} class B extends A { constructor() { super(); this.y = 2; return (() => undefined)(); } } "
                    "new B().y;"),
      "2");
}

TEST(Run, ATailCallToANativeReturnsItsValue) {
  Machine m;
  EXPECT_EQ(Eval(m, "'use strict'; function f(x) { return TypeError(x); } f('a').message + f('b').message;"), "ab");
  EXPECT_EQ(Eval(m, "'use strict'; function f() { return null(); } try { f(); 'no'; } catch (e) { e.constructor.name; }"),
      "TypeError");
  EXPECT_EQ(Eval(m, "'use strict'; class C {} function f() { return C(); } try { f(); 'no'; } catch (e) "
                    "{ e.constructor.name; }"),
      "TypeError");
}

/* ---- The copies the sweeps run on (tests/machine_copies.h) ------------------------------------------------ */

TEST(MachineCopies, AStepLeavesNothingToTheNext) {
  Copies<Machine> machines = machine_copies();
  uint64_t live[2] = {};
  for (uint64_t & bytes : live) {
    const StepResult r = machines.step([](Machine & m, StepResult & out) {
      out.n[0] = m.w.allocator.live();
      out.text = m.Run("globalThis.seen = typeof seen + 'x'; seen").text;
    });
    EXPECT_EQ(r.text, "undefinedx");
    bytes = r.n[0];
  }
  EXPECT_EQ(live[0], live[1]);
}

#if !defined(_WIN32)
TEST(MachineCopies, AStepThatFailsOrCrashesFailsItsTest) {
  // Each arm is a process that runs one such step and exits with whether its test then failed. Its machines are gone by
  // then: a checker that looks for leaks as a process exits puts its own status in place of the one asked for.
  const auto exit_with_failure = [](void (*planted)(Machine &, StepResult &)) {
    {
      Copies<Machine> machines = machine_copies();
      (void)machines.step(planted);
    }
    std::_Exit(::testing::Test::HasFailure() ? 21 : 0);
  };
  EXPECT_EXIT(exit_with_failure([](Machine &, StepResult &) { ADD_FAILURE() << "planted"; }), ::testing::ExitedWithCode(21), "");
  EXPECT_EXIT(exit_with_failure([](Machine &, StepResult &) { std::_Exit(3); }), ::testing::ExitedWithCode(21), "");
  EXPECT_EXIT(exit_with_failure([](Machine &, StepResult &) { raise(SIGKILL); }), ::testing::ExitedWithCode(21), "");
}
#endif

// A fuel scope the host opened around a run ends it in the limit result wherever the fuel runs out: at a poll of the
// frame, and inside a kernel, which an operator or a routine of a built-in called. The agent runs again afterwards.
TEST(Run, AFuelScopeThatRunsOutInsideAKernelEndsTheRunInTheLimit) {
  const char * const programs[] = {
      "for (;;) {}",
      "s + s;",
      "s < t;",
      "s === t;",
      "+s;",
      "parseFloat(s);",
      "Number(s);",
      "var o = {valueOf: function () { return s + s; }}; o + 1;",
      "(function f(n) { return n > 0 ? f(n - 1) : s + s; })(5);",
      "try { s + s; } catch (e) { 'caught'; } finally { for (;;) {} }",
  };
  for (const char * program : programs) {
    Machine m;
    ASSERT_EQ(Eval(m, "var s = '1', t; while (s.length < 1048576) { s = s + s; } t = '1' + s; s = s + '1'; 'made';"), "made");
    for (uint64_t fuel : {1000u, 20000u, 60000u}) {
      uint64_t scope = 0;
      ASSERT_EQ(grcore_context_fuel_scope_open(m.w.ctx, fuel, GRCORE_SCOPE_POLICY_UNWIND, &scope), GRCORE_OK);
      Ran r = m.Run(program);
      EXPECT_EQ(r.result, GRCORE_ERR_LIMIT) << program << " with " << fuel;
      EXPECT_NE(r.reason, GLECMA_REASON_INTERNAL) << program;
      (void)grcore_context_fuel_scope_close(m.w.ctx, scope);
      EXPECT_EQ(Eval(m, "'again';"), "again") << program << " with " << fuel;
    }
  }
}

// A context is not tied to the thread a script ended on: another acquires it and runs the next script in the same
// realm, whose jobs run there too, and the first takes it back.
TEST(Run, AScriptRunsOnAnotherThreadAfterOneHasEnded) {
  Machine m;
  ASSERT_EQ(Eval(m, "var log = ['a']; Promise.resolve().then(function () { log.push('b'); }); 'first';"), "first");
  ASSERT_EQ(grcore_context_release(m.w.ctx), GRCORE_OK);
  std::string there;
  std::thread([&] {
    ASSERT_EQ(grcore_context_acquire(m.w.ctx), GRCORE_OK);
    there = Eval(m, "Promise.resolve().then(function () { log.push('d'); }); log.push('c'); log.join();");
    EXPECT_EQ(grcore_context_release(m.w.ctx), GRCORE_OK);
  }).join();
  EXPECT_EQ(there, "a,b,c");
  ASSERT_EQ(grcore_context_acquire(m.w.ctx), GRCORE_OK);
  EXPECT_EQ(Eval(m, "log.join();"), "a,b,c,d");
}

// Each allocation a script makes, refused in turn, across the instructions that allocate and the kernels that make
// objects of their own: error objects, symbols, bound functions, code made at run time and BigInt results. A refusal
// as out of memory either leaves the run unaffected or ends it with the memory unwind, which nothing catches; a budget
// refusal that the host answers by raising the budget leaves the answer what it was. A machine is made for each place,
// so a run takes the first place, the last and one in each stride between; GLECMA_TEST_DENSE=1 takes every place.
TEST(Run, EveryAllocationOfAScriptRefusedInTurn) {
  const char * dense = std::getenv("GLECMA_TEST_DENSE");
  const bool torture = std::getenv("GRHEAP_TORTURE") != nullptr || std::getenv("GRHEAP_MARK_TORTURE") != nullptr;
  const uint64_t stride = dense != nullptr && std::strcmp(dense, "0") != 0 ? 1 : torture ? 211 : 17;
  const char * scripts[] = {
      "var o = {a: 1, 'b': [1, 2, 3]}; o.c = 'x' + o.a; var [p, ...q] = o.b; var {a, ...rest} = o; var s = [...q, ...'yz'];"
      " `${o.c}${q.length}${s.length}${p}${Object.keys(rest).join()}`;",
      "var r = []; for (let i = 0; i < 3; i++) { r.push(function () { return arguments.length + i; }); }"
      " var k = ''; for (var n in {x: 1, y: 2}) k += n; k + r[0](1) + r[2](1, 2) + /a+b/.test('aab');",
      "class A { #v = 1; static s = 2; get v() { return this.#v; } m() { return 10; } }"
      " class B extends A { m() { return super.m() + 1; } } var b = new B(); '' + b.v + b.m() + A.s;",
      "var out = ''; try { null.x; } catch (e) { out += e.name; } try { undefinedName; } catch (e) { out += e.name; }"
      " try { throw new RangeError('m', {cause: 1}); } catch (e) { out += e.message + e.cause; } out;",
      "var s = Symbol('d'); var o = {[s]: 1}; function f(x, y) { return this.z + x + y; } var g = f.bind({z: 'z'}, 'a');"
      " var h = g.bind(null, 'b'); String(s) + o[s] + h() + new (function C(v) { this.v = v; }.bind(null, 4))().v;",
      "var x = 123456789012345678901234567890n; var y = x * x + 7n; var z = (y / x) ** 2n; String(-z % 1000000n) + "
      "(x << 70n > y) + BigInt('99999999999999999999') + (y & x);",
      "var k = eval('var t = 5; (function () { return t + 1; })')(); var F = Function('a', 'return a + ' + k);"
      " eval('({q: F(1)})').q + (0, eval)('`r${2}`');",
      "function* g() { var a = yield 1; yield a + 1; } var it = g(); it.next(); var v = it.next(5).value;"
      " var m = new Map([[1, {}]]); var w = new Set('ab'); var p = new Proxy({}, {get: function () { return 3; }});"
      " '' + v + m.size + w.size + p.any + [3, 1, 2].sort().join('') + JSON.stringify(JSON.parse('{\"a\":[1]}'));",
  };
  for (const char * source : scripts) {
    SCOPED_TRACE(source);
    std::string expected;
    {
      Machine m;
      expected = Eval(m, source);
    }
    for (GLECMA_FaultKind kind : {GLECMA_FAULT_OOM, GLECMA_FAULT_BUDGET}) {
      uint64_t unwound = 0;
      // The places are those below a count found by running: a place past the end is one whose fault never fired.
      // After the first such the last place is found by halving, and taken.
      uint64_t below = 0, past = 0;  // every place up to `below` is one, and `past` (once found) is not
      auto place = [&](uint64_t n) {
        Machine m;
        const Ran r = m.Run(source, false, kind, n);
        const bool fired = m.fault_left == 0;
        if (r.result == GRCORE_OK) {
          ASSERT_EQ(r.outcome, GRCORE_OUTCOME_FINISHED) << "kind " << kind << " n " << n;
          ASSERT_EQ(r.text, expected) << "kind " << kind << " n " << n;
        }
        else {
          ASSERT_EQ(grcore_context_unwind_reason(m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY)
              << "kind " << kind << " n " << n << " result " << r.result;
          ASSERT_EQ(grcore_stack_frame_count(grcore_context_stack(m.w.ctx)), 0u) << "n " << n;
          unwound++;
        }
        (fired ? below : past) = n;
      };
      for (uint64_t n = 1; past == 0 && n <= 20000 && !HasFailure(); n += stride) {
        place(n);
      }
      while (past > below + 1 && !HasFailure()) {
        place(below + (past - below) / 2);
      }
      EXPECT_GT(past, 0u) << "kind " << kind;
      EXPECT_GT(below, 0u) << "kind " << kind;
      if (kind == GLECMA_FAULT_OOM) {
        EXPECT_GT(unwound, 0u);
      }
    }
  }
}

// The interpreter's setup refused at each allocation it makes, then asked again: a key takes one registration, so the
// next ask goes on from the key that was refused. An agent once kept refusing every run from then on.
TEST(Run, ASetupRefusedPartWayIsFinishedByTheNextAsk) {
  uint64_t refused = 0;
  for (size_t n = 0;; n++) {
    ASSERT_LT(n, 200u);
    World w;
    w.allocator.reset();
    w.allocator.fail_at(n);
    const GLECMA_Result r = glecma_interp_setup(w.agent, nullptr);
    const bool reached = w.allocator.calls() > n;
    w.allocator.fail_at(SIZE_MAX);
    if (r != GLECMA_OK) {
      refused++;
      ASSERT_EQ(glecma_interp_setup(w.agent, nullptr), GLECMA_OK) << "refusal " << n;
    }
    if (!reached) {
      break;
    }
  }
  EXPECT_GT(refused, 3u);
}
