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

// The Error family (clause 20.5) and the structured stack trace (documentation/design.md, "Stack traces"). The layout is
// V8's, checked against Node 22 where the two can be compared.

#include "../script_machine.h"

#include "object/error_stack.h"
#include "key/key.h"
#include "object/methods.h"

#include <gtest/gtest.h>

#include <algorithm>

using namespace glecma_test;

namespace {

// Whether a string begins with another. Array.prototype.join and the String methods are not built, so a program answers
// with a string and the test reads it here.
bool Begins(const std::string & s, const std::string & prefix) {
  return s.compare(0, prefix.size(), prefix) == 0;
}

// The value of `source` run by an indirect eval, or "THREW <name>".
std::string Ev(Machine & m, const std::string & source) {
  std::string quoted;
  for (char c : source) {
    if (c == '"' || c == '\\') {
      quoted += '\\';
    }
    quoted += c;
  }
  return Eval(m, "var r; try { r = String((0, eval)(\"" + quoted + "\")); } catch (e) { r = 'THREW ' + e.name; } r;");
}

// A field of one frame of the trace of the error object a script's completion value is.
std::string Field(Machine & m, GLECMA_Value error, uint32_t frame, GLECMA_TraceField field) {
  GLECMA_Handle h = hold(m.w.agent, error), trace = GLECMA_NO_HANDLE, value = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_error_trace(m.w.agent, h, &trace, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_trace_field(m.w.agent, trace, frame, field, &value, nullptr), GLECMA_OK);
  return Machine::Describe(get(m.w.agent, value));
}

uint32_t Frames(Machine & m, GLECMA_Value error) {
  GLECMA_Handle h = hold(m.w.agent, error), trace = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_error_trace(m.w.agent, h, &trace, nullptr), GLECMA_OK);
  return glecma_trace_frame_count(m.w.agent, trace);
}

uint32_t Flags(Machine & m, GLECMA_Value error, uint32_t frame) {
  return static_cast<uint32_t>(std::stoul(Field(m, error, frame, GLECMA_TRACE_FLAGS)));
}

} // namespace

TEST(Errors, TheFamilyTakesACause) {
  Machine m;
  EXPECT_EQ(Ev(m, "var e = new Error('m', {cause: 1}); var n = Object.getOwnPropertyNames(e); e.message + e.cause + n[0] + n[1] + n[2] + n.length"),
      "m1stackmessagecause3");
  EXPECT_EQ(Ev(m, "var e = new RangeError(undefined, {}); '' + (e.message === '') + ('cause' in e) + (e instanceof Error)"),
      "truefalsetrue");
  EXPECT_EQ(Ev(m, "var e = TypeError('t', {cause: undefined}); '' + Object.prototype.hasOwnProperty.call(e, 'cause') + String(e)"),
      "trueTypeError: t");
  EXPECT_EQ(Ev(m, "new Error('m', {get cause() { throw new SyntaxError(); }})"), "THREW SyntaxError");
}

TEST(Errors, AggregateErrorCollectsItsErrors) {
  Machine m;
  EXPECT_EQ(Ev(m, "var e = new AggregateError([1, 2], 'z', {cause: 3}); e.name + e.message + e.cause + e.errors.length + e.errors[0] + e.errors[1] + AggregateError.length"),
      "AggregateErrorz32122");
  EXPECT_EQ(Ev(m, "var n = Object.getOwnPropertyNames(AggregateError([], 'z')); n[0] + n[1] + n[2] + n.length"), "stackmessageerrors3");
  EXPECT_EQ(Ev(m, "var d = Object.getOwnPropertyDescriptor(new AggregateError([]), 'errors'); '' + d.writable + d.enumerable + d.configurable"),
      "truefalsetrue");
  EXPECT_EQ(Ev(m, "'' + (Object.getPrototypeOf(AggregateError) === Error) + (Object.getPrototypeOf(AggregateError.prototype) === Error.prototype)"),
      "truetrue");
  EXPECT_EQ(Ev(m, "new AggregateError(undefined)"), "THREW TypeError");
}

TEST(Errors, IsErrorAsksForTheBrand) {
  Machine m;
  EXPECT_EQ(Ev(m, "class M extends TypeError {} '' + Error.isError(new Error()) + Error.isError(new M()) + Error.isError(new AggregateError([])) + Error.isError({}) + Error.isError(Object.create(Error.prototype)) + Error.isError() + Error.isError(1)"),
      "truetruetruefalsefalsefalsefalse");
}

TEST(Errors, EveryFieldOfAFrameIsCaptured) {
  Machine m;
  Ran r = m.Run("function f() {\n  return new Error('x');\n}\nf();\n");
  ASSERT_EQ(r.outcome, GRCORE_OUTCOME_FINISHED);
  ASSERT_EQ(Frames(m, r.value), 2u);
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_FUNCTION_NAME), "f");
  EXPECT_NE(Field(m, r.value, 0, GLECMA_TRACE_SCRIPT_ID), "0");
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_SCRIPT_ID), Field(m, r.value, 1, GLECMA_TRACE_SCRIPT_ID));
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_SCRIPT_URL), "");
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_SOURCE_MAP_URL), "");
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_LINE), "2");
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_COLUMN), "10"); // the `new` expression's: a construct has a position of its own
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_SOURCE_OFFSET), "24");
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_FUNCTION_START), "0");
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_REALM), "?");
  EXPECT_EQ(Flags(m, r.value, 0), 0u);
  EXPECT_EQ(Field(m, r.value, 1, GLECMA_TRACE_FUNCTION_NAME), "");
  EXPECT_EQ(Field(m, r.value, 1, GLECMA_TRACE_LINE), "4");
  EXPECT_EQ(Flags(m, r.value, 1), GLECMA_TRACE_TOP_LEVEL);
  // The reserved point for asynchronous parent frames is there and empty.
  GLECMA_Handle h = hold(m.w.agent, r.value), trace = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_error_trace(m.w.agent, h, &trace, nullptr), GLECMA_OK);
  GLECMA_Value parent = GLECMA_NULL;
  ASSERT_EQ(glecma_slots_get(m.w.agent, trace, GLECMA_TRACE_ASYNC_PARENT, &parent), GLECMA_OK);
  EXPECT_TRUE(glecma_value_is_undefined(parent));
}

TEST(Errors, TheFlagsSayWhatAFrameIs) {
  Machine m;
  Ran r = m.Run("var e;\nfunction C() { e = (0, eval)('(function g() { return new Error(); })()'); }\nnew C();\ne;\n");
  ASSERT_EQ(r.outcome, GRCORE_OUTCOME_FINISHED);
  ASSERT_EQ(Frames(m, r.value), 5u);
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_FUNCTION_NAME), "g");
  EXPECT_EQ(Flags(m, r.value, 0), GLECMA_TRACE_EVAL);
  EXPECT_EQ(Flags(m, r.value, 1), GLECMA_TRACE_EVAL);
  EXPECT_EQ(Field(m, r.value, 2, GLECMA_TRACE_FUNCTION_NAME), "eval");
  EXPECT_EQ(Flags(m, r.value, 2), GLECMA_TRACE_NATIVE | GLECMA_TRACE_BUILTIN);
  EXPECT_EQ(Field(m, r.value, 3, GLECMA_TRACE_FUNCTION_NAME), "C");
  EXPECT_EQ(Flags(m, r.value, 3), GLECMA_TRACE_CONSTRUCTOR);
  EXPECT_EQ(Flags(m, r.value, 4), GLECMA_TRACE_TOP_LEVEL);
}

TEST(Errors, ACallbackOfABuiltInHasTheBuiltInUnderIt) {
  Machine m;
  Ran r = m.Run("function cb() { throw new TypeError('in'); }\nvar e;\ntry { Object.groupBy([1], cb); } catch (x) { e = x; }\ne;\n");
  ASSERT_EQ(r.outcome, GRCORE_OUTCOME_FINISHED);
  ASSERT_EQ(Frames(m, r.value), 3u);
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_FUNCTION_NAME), "cb");
  EXPECT_EQ(Field(m, r.value, 1, GLECMA_TRACE_FUNCTION_NAME), "Object.groupBy");
  EXPECT_EQ(Flags(m, r.value, 1), GLECMA_TRACE_NATIVE | GLECMA_TRACE_BUILTIN);
  EXPECT_EQ(Field(m, r.value, 1, GLECMA_TRACE_LINE), "0");
  EXPECT_EQ(Field(m, r.value, 2, GLECMA_TRACE_FUNCTION_NAME), "");
  // The same through the string, and for a built-in that is a kernel with no frame of its own.
  const std::string grouped = Ev(m, "var s; try { Object.groupBy([1], function cb() { throw new TypeError('in'); }); } catch (x) { s = x.stack; } s");
  EXPECT_TRUE(Begins(grouped, "TypeError: in\n    at cb (<anonymous>:1:")) << grouped;
  EXPECT_NE(grouped.find("\n    at Object.groupBy (native)\n"), std::string::npos) << grouped;
  const std::string kernel = Ev(m, "var s; try { Symbol.prototype.toString.call(1); } catch (x) { s = x.stack; } s");
  EXPECT_NE(kernel.find("\n    at Symbol.toString (native)\n"), std::string::npos) << kernel;
}

TEST(Errors, TheDefaultLayout) {
  Machine m;
  Ran r = m.Run("function f() {\n  return new RangeError('boom');\n}\nf().stack;\n");
  EXPECT_EQ(r.text, "RangeError: boom\n    at f (<anonymous>:2:10)\n    at <anonymous>:4:1");
  const std::string constructed = Ev(m, "new (function C() { this.s = new Error('c').stack; })().s");
  EXPECT_TRUE(Begins(constructed, "Error: c\n    at new C (")) << constructed;
  // The header is made when the error is: a later name changes nothing, and no getter runs.
  EXPECT_TRUE(Begins(Ev(m, "var e = new Error('m'); e.name = 'N'; e.stack"), "Error: m\n"));
  EXPECT_TRUE(Begins(Ev(m, "class N extends Error { get name() { throw 1; } } new N('q').stack"), "Error: q\n"));
  EXPECT_EQ(Ev(m, "var d = Object.getOwnPropertyDescriptor(new Error(), 'stack'); typeof d.value + d.writable + d.enumerable + d.configurable"),
      "stringtruefalsetrue");
}

TEST(Errors, AnErrorsOwnConstructorsAreNotFrames) {
  Machine m;
  Ran r = m.Run("class M extends Error { constructor() { super('d'); } }\nfunction g() { return new M(); }\ng();\n");
  ASSERT_EQ(Frames(m, r.value), 2u);
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_FUNCTION_NAME), "g");
  // As V8: a new target that no frame runs leaves no frame.
  EXPECT_TRUE(Begins(Ev(m, "var B = Error.bind(null, 'b'); new B().stack"), "Error: b\n    at "));
}

TEST(Errors, CaptureStackTrace) {
  Machine m;
  const std::string own = Ev(m, "var o = {name: 'Q', message: 'mm'}; (function k() { Error.captureStackTrace(o); })(); o.stack");
  EXPECT_TRUE(Begins(own, "Q: mm\n    at k (")) << own;
  const std::string skipped = Ev(m, "var o = {}; function skip() { Error.captureStackTrace(o, skip); } (function outer() { skip(); })(); o.stack");
  EXPECT_TRUE(Begins(skipped, "Error\n    at outer (")) << skipped;
  EXPECT_EQ(Ev(m, "var o = {}; Error.captureStackTrace(o, function() {}); o.stack"), "Error");
  EXPECT_EQ(Ev(m, "var o = {}; Error.captureStackTrace(o); var d = Object.getOwnPropertyDescriptor(o, 'stack'); '' + d.writable + d.enumerable + d.configurable + Error.captureStackTrace.length"),
      "truefalsetrue2");
  EXPECT_EQ(Ev(m, "Error.captureStackTrace(1)"), "THREW TypeError");
  EXPECT_EQ(Ev(m, "Error.captureStackTrace(Object.freeze({}))"), "THREW TypeError");
}

TEST(Errors, StackTraceLimit) {
  Machine m;
  EXPECT_EQ(Ev(m, "var d = Object.getOwnPropertyDescriptor(Error, 'stackTraceLimit'); '' + d.value + d.writable + d.enumerable + d.configurable"),
      "10truetruetrue");
  const std::string deep = "function deep(n) { return n === 0 ? new Error('d') : deep(n - 1); } ";
  const auto lines = [](const std::string & s) { return std::count(s.begin(), s.end(), '\n'); };
  EXPECT_EQ(lines(Ev(m, deep + "deep(30).stack")), 10);
  EXPECT_EQ(lines(Ev(m, deep + "Error.stackTraceLimit = 1.9; deep(30).stack")), 1);
  EXPECT_EQ(Ev(m, "Error.stackTraceLimit = 0; new Error('z').stack"), "Error: z");
  EXPECT_EQ(Ev(m, "Error.stackTraceLimit = -1; new Error('z').stack"), "Error: z");
  EXPECT_EQ(Ev(m, "Error.stackTraceLimit = 'x'; var e = new Error('z'); '' + e.stack + ('stack' in e)"), "undefinedtrue");
  EXPECT_EQ(Ev(m, "delete Error.stackTraceLimit; String(new Error('z').stack)"), "undefined");
}

TEST(Errors, TheEnginesOwnErrorsHaveAStack) {
  Machine m;
  Ran r = m.Run("var e;\ntry { (function h() { null.x; })(); } catch (x) { e = x; }\ne;\n");
  ASSERT_EQ(Frames(m, r.value), 2u);
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_FUNCTION_NAME), "h");
  EXPECT_EQ(Field(m, r.value, 0, GLECMA_TRACE_LINE), "2");
  EXPECT_EQ(Ev(m, "var s; try { null.x; } catch (x) { var n = Object.getOwnPropertyNames(x); s = n[0] + n[1] + n.length; } s"),
      "stackmessage2");
}

namespace {

struct Seen {
  uint32_t calls = 0, frames = 0;
  bool realm = false;
  GLECMA_Result run = GLECMA_OK;
  GLECMA_Handle record = GLECMA_NO_HANDLE;
};

// A formatter of a host: it sees the frames and the realm, leaves every frame out, and tries to run a script.
GLECMA_Result host_formatter(GLECMA_Agent * agent, void * user, GLECMA_Handle realm, GLECMA_Handle header,
    GLECMA_Handle trace, GLECMA_Handle * out_string, GLECMA_Failure * failure) {
  Seen * seen = static_cast<Seen *>(user);
  seen->calls++;
  seen->frames = glecma_trace_frame_count(agent, trace);
  seen->realm = glecma_value_is_realm(agent, get(agent, realm));
  seen->run = glecma_run_prepare_script(agent, seen->record, GLECMA_NO_HANDLE, nullptr);
  GLECMA_Handle mark;
  GLECMA_Result r = glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>("host "), 5, &mark, failure);
  return r == GLECMA_OK ? glecma_string_concat(agent, mark, header, out_string, failure) : r;
}

} // namespace

TEST(Errors, AHostsFormatterMakesTheString) {
  Machine m;
  Seen seen;
  glecma_agent_set_stack_formatter(m.w.agent, host_formatter, &seen);
  Ran r = m.Run("function f() { return new Error('x').stack; }\nf();\n");
  EXPECT_EQ(r.text, "host Error: x");
  EXPECT_EQ(seen.calls, 1u);
  EXPECT_EQ(seen.frames, 2u);
  EXPECT_TRUE(seen.realm);
  EXPECT_EQ(seen.run, GLECMA_ERR_INVALID) << "a run prepared from inside the formatter must be refused";
  glecma_agent_set_stack_formatter(m.w.agent, nullptr, nullptr);
  EXPECT_TRUE(Begins(Ev(m, "new Error('x').stack"), "Error: x\n"));
}

// An error the engine throws while no run is in progress is formatted too, and then only the formatter's own refusal
// keeps it from preparing a run.
TEST(Errors, AFormatterCalledOutsideARunPreparesNone) {
  Machine m;
  Seen seen;
  Parsed p = Parse("1;", false);
  GLECMA_Unit * unit = nullptr;
  ASSERT_EQ(glecma_test_compile(p.tree, nullptr, nullptr, nullptr, nullptr, &unit), GLECMA_OK);
  m.units.push_back(unit);
  Identity id{};
  std::memcpy(id.data(), unit->identity, id.size());
  ASSERT_EQ(glecma_unit_record_bind(m.w.agent, m.realm, id.data(), unit->ordinal, &seen.record, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_unit_record_install(m.w.agent, seen.record, unit, nullptr), GLECMA_OK);
  GLECMA_Value frozen = m.Run("var o = Object.defineProperty({}, 'a', {value: 1});\no;\n").value;
  GLECMA_Handle object = hold(m.w.agent, frozen), key = GLECMA_NO_HANDLE, value = hold(m.w.agent, frozen);
  ASSERT_EQ(glecma_atom_from_latin1(m.w.agent, reinterpret_cast<const uint8_t *>("a"), 1, &key, nullptr), GLECMA_OK);
  glecma_agent_set_stack_formatter(m.w.agent, host_formatter, &seen);
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  GLECMA_Failure failure = {};
  failure.size = sizeof(failure);
  ASSERT_EQ(glecma_op_set(m.w.agent, object, key, value, true, &out, &failure), GLECMA_OK) << failure.message;
  EXPECT_EQ(out.completion, GLECMA_THREW);
  EXPECT_EQ(seen.calls, 1u);
  EXPECT_EQ(seen.run, GLECMA_ERR_INVALID) << "a run prepared from inside the formatter must be refused";
  glecma_agent_set_stack_formatter(m.w.agent, nullptr, nullptr);
  (void)glecma_agent_set_root(m.w.agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
}

TEST(Errors, TheExtensionOffLeavesTheEditionsProperties) {
  Machine m;
  GLECMA_RealmOptions options = GLECMA_REALM_OPTIONS_INIT;
  options.extensions_off = 1u << GLECMA_EXTENSION_STACK;
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_create_with(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &options, &realm, nullptr), GLECMA_OK);
  m.realm = realm;
  ASSERT_EQ(glecma_realm_set_current(m.w.agent, realm, nullptr), GLECMA_OK);
  EXPECT_EQ(Ev(m, "var a = Object.getOwnPropertyNames(Error), b = Object.getOwnPropertyNames(new Error('m')); a.length + a[0] + a[1] + a[2] + a[3] + b.length + b[0]"),
      "4lengthnameprototypeisError1message");
  EXPECT_EQ(Ev(m, "var s; try { null.x; } catch (x) { var n = Object.getOwnPropertyNames(x); s = n[0] + n.length; } s"), "message1");
  EXPECT_EQ(Ev(m, "var n = Object.getOwnPropertyNames(new AggregateError([])); n[0] + n.length"), "errors1");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
