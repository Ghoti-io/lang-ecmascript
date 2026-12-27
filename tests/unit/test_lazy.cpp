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

// Compiling a function on its first call (M3 story 3b): the eager mode and the lazy mode agree on the results, the
// fuel, the record numbers and the poll identities; the constant a function leaves holds all its compile needs; the
// tree is gone after the script is compiled; a compiler cap is the function's own catchable RangeError at its first
// call, in both modes; a refused allocation retries the calling instruction; a poll can end a long compile.

#include "../agent_fixture.h"
#include "../driver.h"
#include "../frame_trace.h"
#include "../parse_test_support.h"

#include "agent/agent_internal.h"
#include "compile/compile.h"
#include "interp/interp.h"
#include "object/function.h"
#include "realm/realm.h"
#include "unit/frame.h"
#include "unit/records.h"
#include "unit/script.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <gtest/gtest.h>

#include <malloc.h>

#include <array>
#include <iterator>
#include <vector>
#include <cmath>
#include <cstring>
#include <string>
#include <tuple>
#include <vector>

using namespace glecma_test;

namespace {

using Identity = std::array<uint8_t, GLECMA_IDENTITY_SIZE>;

std::string describe(GLECMA_Value v) {
  char b[64];
  if (glecma_value_is_number(v)) {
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

// A key that records the identity of every poll that reaches it, pausing at every Nth.
struct Watcher {
  uint64_t every = 0;
  uint64_t seen = 0;
  uint64_t unwind_at = 0; // the poll to vote the end at, 0 for none
  uint64_t pause_at = 0;  // the one poll to pause at, 0 for none
  std::vector<GLECMA_PollIdentity> identities;
};

void watcher_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  auto * w = static_cast<Watcher *>(value);
  w->seen++;
  GRCORE_Stack * stack = grcore_context_stack(context);
  GLECMA_PollIdentity id{};
  if (glecma_frame_poll_identity(stack, grcore_stack_top(stack), &id)) {
    w->identities.push_back(id);
  }
  if (w->unwind_at != 0 && w->seen == w->unwind_at) {
    (void)grcore_pollcall_vote(call, GRCORE_VERDICT_UNWIND);
  } else if (w->pause_at != 0 && w->seen == w->pause_at) {
    (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
  } else if (w->every != 0 && w->seen % w->every == 0) {
    (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
  }
}

const GRCORE_Key watcher_key = GRCORE_KEY_INIT("test lazy watcher", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr,
    watcher_poll, nullptr, nullptr, nullptr, nullptr);

// An allocator that fills every block it frees with 0xDD before releasing it, and counts them: a tree (or anything else
// of the compile's) read after it is gone reads garbage, and under ASan reads freed memory.
struct PoisonAllocator {
  GLECMA_Allocator vtable;
  size_t poisoned = 0;
  size_t live = 0;
  PoisonAllocator() {
    vtable.ctx = this;
    vtable.malloc_fn = [](void * c, size_t n) -> void * {
      void * p = std::malloc(n == 0 ? 1 : n);
      if (p != nullptr) static_cast<PoisonAllocator *>(c)->live++;
      return p;
    };
    vtable.calloc_fn = [](void * c, size_t n, size_t m) -> void * {
      void * p = std::calloc(n == 0 ? 1 : n, m == 0 ? 1 : m);
      if (p != nullptr) static_cast<PoisonAllocator *>(c)->live++;
      return p;
    };
    vtable.realloc_fn = [](void * c, void * old, size_t n) -> void * {
      void * p = std::realloc(old, n == 0 ? 1 : n);
      if (p != nullptr && old == nullptr) static_cast<PoisonAllocator *>(c)->live++;
      return p;
    };
    vtable.free_fn = [](void * c, void * p) {
      if (p == nullptr) return;
      auto * self = static_cast<PoisonAllocator *>(c);
      #if defined(_WIN32)
      std::memset(p, 0xDD, _msize(p));
#else
      std::memset(p, 0xDD, malloc_usable_size(p));
#endif
      self->poisoned++;
      self->live--;
      std::free(p);
    };
  }
};

struct Seen {
  GRCORE_Result result = GRCORE_OK;
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  std::string text;
  bool threw = false;
  GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
  bool is_error = false;
  uint32_t code = 0;
  uint64_t fuel = 0;
  GLECMA_InterpStats stats{};
  std::vector<GLECMA_PollIdentity> identities;
  uint32_t first_result = 0;
  uint64_t pauses = 0;
  GLECMA_Result compiled = GLECMA_OK;
  std::string compile_message;
  uint64_t group_refusals = 0;
  uint64_t polls_seen = 0;       // the polls the watcher saw
  GRCORE_UnwindReason unwind = GRCORE_UNWIND_NONE;
  size_t frames_left = 0;        // the guest frames left on the stack when the run ended
};

struct Options {
  uint32_t mode = GLECMA_COMPILE_LAZY;
  const GLECMA_Limits * limits = nullptr;
  uint64_t pause_every = 0;
  uint64_t unwind_at = 0;
  uint64_t pause_at = 0;                // pause once, at this poll
  GLECMA_FaultKind fault = GLECMA_FAULT_NONE; // refuse the fault_at-th allocation of the run
  uint64_t fault_at = 0;
  uint64_t group_headroom = UINT64_MAX; // a group memory limit that far above what the script's start has charged
  bool free_tree_and_source = false;    // the tree and the caller's source reference are gone before the run
  bool trace = false;
  PoisonAllocator * poison = nullptr; // parse and compile through it
  FrameTrace * frames = nullptr;
};

// Compiles `source` in a world of its own and runs it, resuming every pause (a memory pause is answered by lifting the
// group's limit).
Seen run(const std::string & source, const Options & o = Options()) {
  Seen out;
  WorldConfig config = steady();
  if (o.fault != GLECMA_FAULT_NONE) {
    config.reserve = 0; // nothing behind the budget, so its refusal is a refusal
  }
  World w(config);
  Scope scope(w.agent);
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_realm_set_current(w.agent, realm, nullptr), GLECMA_OK);
  Parsed p = o.poison == nullptr ? Parse(source) : Parsed();
  if (o.poison != nullptr) {
    EXPECT_EQ(glecma_source_create_utf8(source.data(), source.size(), nullptr, nullptr, &p.failure, &p.source), GLECMA_OK);
    GLECMA_ParseOptions popt = GLECMA_PARSE_OPTIONS_INIT;
    p.result = glecma_parse(p.source, &popt, &o.poison->vtable, &p.failure, &p.tree);
  }
  EXPECT_EQ(p.result, GLECMA_OK) << source;
  GLECMA_Unit * unit = nullptr;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  out.compiled = glecma_compile_mode(p.tree, o.mode, o.poison != nullptr ? &o.poison->vtable : nullptr, nullptr, o.limits,
      &failure, &unit);
  out.compile_message = failure.message != nullptr ? failure.message : "";
  if (out.compiled != GLECMA_OK) {
    return out;
  }
  if (o.free_tree_and_source) {
    glecma_tree_destroy(p.tree);
    p.tree = nullptr;
    glecma_source_release(p.source);
    p.source = nullptr;
  }
  GLECMA_Handle record = GLECMA_NO_HANDLE;
  Identity id{};
  std::memcpy(id.data(), unit->identity, id.size());
  EXPECT_EQ(glecma_unit_record_bind(w.agent, realm, id.data(), unit->ordinal, &record, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_unit_record_install(w.agent, record, unit, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_run_prepare_script(w.agent, record, GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
  Watcher watcher;
  watcher.every = o.pause_every;
  watcher.unwind_at = o.unwind_at;
  watcher.pause_at = o.pause_at;
  FrameTrace local;
  FrameTrace * trace = o.frames != nullptr ? o.frames : &local;
  if (o.pause_every != 0 || o.unwind_at != 0 || o.pause_at != 0 || o.trace || o.frames != nullptr) {
    EXPECT_EQ(glecma_interp_setup(w.agent, nullptr), GLECMA_OK);
    GRCORE_RequestKind kind;
    GRCORE_Port * port = nullptr;
    EXPECT_EQ(grcore_context_request_kind(w.ctx, &watcher_key, &kind), GRCORE_OK);
    EXPECT_EQ(grcore_context_port(w.ctx, &port), GRCORE_OK);
    EXPECT_EQ(grcore_context_register(w.ctx, &watcher_key, &watcher), GRCORE_OK);
    EXPECT_EQ(grcore_port_post(port, kind), GRCORE_OK);
    grcore_port_release(port);
    if (o.frames != nullptr || o.trace) {
      EXPECT_EQ(frame_trace_attach(w.agent, trace), GLECMA_OK);
    }
  }
  if (o.group_headroom != UINT64_MAX) {
    EXPECT_EQ(grcore_group_set_memory_limit(w.group, grcore_group_memory_in_use(w.group) + o.group_headroom), GRCORE_OK);
  }
  if (o.fault != GLECMA_FAULT_NONE) {
    EXPECT_EQ(grcore_context_set_memory_bytes(w.ctx, uint64_t{1} << 40), GRCORE_OK); // a budget only the fault meets
    EXPECT_EQ(glecma_agent_set_alloc_fault(w.agent, o.fault, o.fault_at), GLECMA_OK);
  }
  uint64_t memory_limit = grcore_context_memory_limit(w.ctx);
  out.result = grcore_run(w.ctx, glecma_agent_entry, w.agent, &out.outcome);
  while (out.result == GRCORE_OK && out.outcome == GRCORE_OUTCOME_PAUSED) {
    out.pauses++;
    if (o.fault != GLECMA_FAULT_NONE) {
      grcore_context_set_memory_bytes(w.ctx, memory_limit); // the host's answer to a pause for memory: more of it
    }
    if (o.group_headroom != UINT64_MAX) {
      EXPECT_EQ(grcore_group_set_memory_limit(w.group, GRCORE_UNLIMITED), GRCORE_OK);
    }
    out.result = grcore_resume(w.ctx, &out.outcome);
  }
  if (o.fault != GLECMA_FAULT_NONE) {
    (void)glecma_agent_set_alloc_fault(w.agent, GLECMA_FAULT_NONE, 0);
  }
  out.group_refusals = grcore_group_memory_refusals(w.group);
  out.polls_seen = watcher.seen;
  out.unwind = grcore_context_unwind_reason(w.ctx);
  out.frames_left = grcore_stack_frame_count(grcore_context_stack(w.ctx));
  GLECMA_Value value = glecma_agent_root(w.agent, GLECMA_ROOT_RUN_RESULT);
  GLECMA_Value thrown = glecma_agent_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION);
  out.threw = out.result == GRCORE_ERR_GUEST;
  GLECMA_Value shown = out.threw ? thrown : value;
  out.is_error = glecma_error_kind(w.agent, shown, &out.kind);
  out.code = glecma_error_code(w.agent, shown);
  out.text = out.is_error ? "error kind " + std::to_string(static_cast<int>(out.kind)) : describe(shown);
  (void)glecma_agent_set_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
  out.fuel = grcore_context_fuel_used(w.ctx);
  out.stats = glecma_interp_stats(w.agent);
  out.identities = watcher.identities;
  glecma_unit_release(unit);
  return out;
}

// Programs both compilers build, none of which needs a built-in.
const char * const kCorpus[] = {
    "function f(x, y) { return x + y; } f(3, 4);",
    "function fact(n) { return n < 2 ? 1 : n * fact(n - 1); } fact(10);",
    "function a() { var x = 1; function b() { var y = 20; function c() { return x + y; } return c(); } return b(); } a();",
    "function a() { var x = 1; function b() { var y = 20; function c() { var z = 300; return function() { return x + y + z; }; } "
    "return c()(); } return b(); } a();",
    "function mk() { var n = 0; return function() { n = n + 1; return n; }; } var c = mk(); c(); c(); c();",
    "var add = (a, b) => a + b; add(20, 22);",
    "function outer() { var x = 5; var f = () => x * 2; x = 6; return f(); } outer();",
    "var a, b, c; for (let i = 0; i < 3; i++) { var f = function() { return i; }; if (i == 0) a = f; if (i == 1) b = f; "
    "if (i == 2) c = f; } a() * 100 + b() * 10 + c();",
    "var o = { get x() { return 5; }, set x(v) { this.y = v; }, m(a) { return a + 1; } }; o.x = 2; o.x + o.m(2) + o.y;",
    "function g() { return x; } let x = 1; g();",
    "function g() { return x; } g(); let x = 1;",
    "function o() { function g() { return x; } try { g(); } catch (e) { return 'tdz'; } let x = 1; return 'no'; } o();",
    "{ function g() { return x; } var r; try { g(); r = 'no'; } catch (e) { r = 'tdz'; } let x = 1; r + g(); }",
    "const k = 1; function f() { k = 2; } f();",
    "function t() { return typeof v; var v = 1; } t();",
    "function F(a) { this.a = a; } F.prototype.get = function() { return this.a; }; var o = new F(7); o.get();",
    "var r = (function() { return (function() { return 3; })() + 4; })(); r;",
    "function never() { return 1; } function called() { return 2; } called();",
    "function g() { try { throw 5; } catch (e) { return function() { return e; }; } } g()();",
    "function m() { return arguments.length + arguments[0]; } m(10, 20, 30);",
    "function s() { 'use strict'; return this === undefined; } s();",
    "var out = 0; function add(n) { out = out + n; } for (var i = 0; i < 5; i++) { add(i); } out;",
    "function even(n) { return n == 0 ? true : odd(n - 1); } function odd(n) { return n == 0 ? false : even(n - 1); } even(10);",
    "var f = function named(n) { return n < 1 ? 0 : n + named(n - 1); }; f(4);",
    "function a() { return b(); } function b() { return c(); } function c() { return d(); } function d() { return 'deep'; } a();",
    "{ function inner() { return 9; } inner(); }",
    "function thrower() { throw 'boom'; } var m; try { thrower(); } catch (e) { m = e; } m;",
    "function f() { return x; } f();",
    "function f(a, b) { return a + b; } f.length;",
    // Story 5: destructuring, parameters, spread, iteration, templates and BigInt operators; the polls inside a getter, a
    // coercion, an iterator step and a callback are the programs' own.
    "var { a, b: [c, d = 4] = [3], ...r } = { a: 1, x: 7, y: 8 }; a + c + d + r.x + r.y;",
    "var n = 0; var o = { get a() { n++; return undefined; } }; var { a = 5 } = o; a + n;",
    "function f(a, b = a + 1, ...r) { return a + b + r.length; } f(1) + f(1, 5, 7, 8);",
    "function f({ a, b } = { a: 1, b: 2 }, [c] = [3]) { return a + b + c; } f();",
    "function s() { var t = 0; for (var i = 0; i < arguments.length; i++) { t += arguments[i]; } return t; } s(...mk(), 4); "
    "function mk() { var o = { 0: 1, 1: 2, length: 2 }; return ({ [Symbol.iterator]() { var i = 0; return { next() { return "
    "{ value: o[i], done: i++ >= o.length }; } }; } }); }",
    "var log = 0; var it = { [Symbol.iterator]() { var i = 0; return { next() { log += 1; return { value: i, done: ++i > 3 }; }, "
    "return() { log += 100; return {}; } }; } }; var [x] = it; for (var v of it) { break; } log;",
    "var k = 0; for (var p in { a: 1, b: 2, c: 3 }) { k++; } k;",
    "function tag(s, v) { return s.raw[0] + v + s[1]; } tag`a${1}b` + tag`c${2}d`;",
    "var o = { valueOf() { return 3n; } }; (o * 2n + 1n) ** 3n >> 1n;",
    "var g = 0; try { for (var q of { [Symbol.iterator]() { return { next() { return { value: 1, done: false }; }, return() { g++; "
    "return {}; } }; } }) { throw 1; } } catch (e) { } g;",
    "'use strict'; function f(n) { return n === 0 ? 'end' : f(n - 1); } const g = (n) => n > 0 && g(n - 1) || f(n); "
    "function o(n) { return o.p?.(n) ?? (0, f(n)); } g(5) + o(4);",
    "var o = { a: 1, m() { return this.a; } }, b = 2; with (o) { let k = 3; var h = function () { a += b + k; u = a; return m(); }; "
    "} h() + u + (typeof nothing);",
    "var x = 1; function f(a) { var b = 2; eval('var c = a + b; x += c; { function h() { return c; } }'); "
    "return function () { return b + c + x + h(); }; } f(3)() + x + eval('let y = x; y');",
    "class P { constructor() {} #x() { return 1; } m() { return eval('eval(\"this.#x()\")'); } } "
    "new P().m() + (function (p = eval('var q = 2'), r = () => q) { eval('var s = 1'); return r() + s; })() + "
    "(function self() { return eval('typeof self'); })();",
};

TEST(Lazy, EveryProgramRunsTheSameInBothModes) {
  for (const char * source : kCorpus) {
    for (uint64_t every : {0u, 1u, 3u}) {
      Options eager, lazy;
      eager.mode = GLECMA_COMPILE_EAGER;
      lazy.mode = GLECMA_COMPILE_LAZY;
      eager.pause_every = lazy.pause_every = every;
      FrameTrace te, tl;
      eager.frames = &te;
      lazy.frames = &tl;
      Seen e = run(source, eager);
      Seen l = run(source, lazy);
      ASSERT_EQ(e.compiled, GLECMA_OK) << source;
      ASSERT_EQ(l.compiled, GLECMA_OK) << source;
      SCOPED_TRACE(std::string(source) + " paused every " + std::to_string(every));
      EXPECT_EQ(e.result, l.result);
      EXPECT_EQ(e.outcome, l.outcome);
      EXPECT_EQ(e.text, l.text);
      EXPECT_EQ(e.threw, l.threw);
      EXPECT_EQ(e.code, l.code);
      EXPECT_EQ(e.fuel, l.fuel) << "a compile charges no fuel";
      EXPECT_EQ(e.stats.instructions, l.stats.instructions);
      for (int k = 0; k < GLECMA_POLLED_COUNT; k++) {
        if (k == GLECMA_POLLED_RUNTIME) {
          continue; // a compile's polls are runtime polls: counted apart, never an identity
        }
        EXPECT_EQ(e.stats.polls[k], l.stats.polls[k]) << "poll kind " << k;
      }
      EXPECT_EQ(e.stats.frames_pushed, l.stats.frames_pushed);
      EXPECT_EQ(e.pauses, l.pauses);
      ASSERT_EQ(e.identities.size(), l.identities.size());
      for (size_t i = 0; i < e.identities.size(); i++) {
        EXPECT_EQ(e.identities[i].record, l.identities[i].record) << "poll " << i;
        EXPECT_EQ(e.identities[i].offset, l.identities[i].offset) << "poll " << i;
        EXPECT_EQ(e.identities[i].step, l.identities[i].step) << "poll " << i;
      }
      EXPECT_EQ(FrameTrace::first_difference(te, tl), -1) << "the frames at the polls";
      // Text compiled at run time (here by eval) is compiled lazily whatever mode compiled the script.
      if (std::strstr(source, "eval(") == nullptr) {
        EXPECT_EQ(e.stats.function_compiles, 0u);
      }
    }
  }
}

// Story 5's programs, with the values they must give, paused at every poll and not: the pause lands inside a getter, a
// default, a coercion, an iterator step and a spread, and the answer is the same.
TEST(Lazy, TheStory5ProgramsGiveTheirValuesWhateverTheyArePausedAt) {
  struct Case {
    const char * source;
    const char * value;
  };
  const Case cases[] = {
      {"var { a, b: [c, d = 4] = [3], ...r } = { a: 1, x: 7, y: 8 }; a + c + d + r.x + r.y;", "23"},
      {"var n = 0; var o = { get a() { n++; return undefined; } }; var { a = 5 } = o; a + n;", "6"},
      {"function f(a, b = a + 1, ...r) { return a + b + r.length; } f(1) + f(1, 5, 7, 8);", "11"},
      {"function f({ a, b } = { a: 1, b: 2 }, [c] = [3]) { return a + b + c; } f();", "6"},
      {"var k = 0; for (var p in { a: 1, b: 2, c: 3 }) { k++; } k;", "3"},
      {"function tag(s, v) { return s.raw[0] + v + s[1]; } tag`a${1}b` + tag`c${2}d`;", "a1bc2d"},
      {"var o = { valueOf() { return 3n; } }; (o * 2n + 1n) ** 3n >> 1n === 171n;", "true"},
  };
  for (const Case & c : cases) {
    for (uint64_t every : {0u, 1u, 3u}) {
      for (uint32_t mode : {GLECMA_COMPILE_EAGER, GLECMA_COMPILE_LAZY}) {
        Options o;
        o.mode = mode;
        o.pause_every = every;
        Seen s = run(c.source, o);
        SCOPED_TRACE(std::string(c.source) + " paused every " + std::to_string(every));
        ASSERT_EQ(s.compiled, GLECMA_OK);
        EXPECT_FALSE(s.threw);
        EXPECT_EQ(s.text, c.value);
      }
    }
  }
}

// The programs of story 5 for the sweeps below, each with the value it must give. Every group of the story's
// instructions is here, with the polls of the program falling inside a getter, a coercion (valueOf, toString), a
// default's call, an iterator step of an iterator written in the script (so a poll lands in its next) and the closing
// of an iterator; none needs a built-in object the world of this suite does not make.
const struct Story5Program {
  const char * source;
  const char * value;
} kStory5Programs[] = {
    // GetTemplateObject: one frozen object per site, the raw strings, a substitution coerced by a counting toString
    {"var n = 0; var o = { toString() { n++; return 'T'; } }; function tag(s, a, b) { return s.raw[0] + a + s[1] + b + n; } "
     "tag`x${o}y${2}`;",
        "xTy21"},
    {"function t(s) { return s; } function f() { return t`q`; } f() === f() && t`q` !== f() ? 'cached' : 'not';", "cached"},
    // CreateRestArray and the parameter scope of a list with an expression and a closure over a parameter
    {"function f(a, b = () => a, ...r) { var a = 3; return b() * 100 + a * 10 + r.length; } f(7, undefined, 1, 2);", "732"},
    {"function f(a, b = arguments.length) { return a * 10 + b; } f(4);", "41"},
    // GetIterator, IteratorStep, the done flag, the rest array and a default in an array pattern; a getter in an object
    // pattern with a default and an object rest
    {"var it = { [Symbol.iterator]() { var i = 0; return { next() { i++; return i > 4 ? { done: true } : { value: i, "
     "done: false }; } }; } }; var [a, b = 9, ...c] = it; var n = 0; var o = { get g() { n++; return undefined; }, k: 1, "
     "m: 2 }; var { g = 5, ...rest } = o; a * 100 + b * 10 + c.length + g + n + rest.k + rest.m;",
        "131"},
    // ArraySpread and the spread argument list over an iterator whose next is a script function
    {"var it = { [Symbol.iterator]() { var i = 0; return { next() { i++; return { value: i, done: i > 3 }; } }; } }; "
     "function s() { return arguments.length * 10 + arguments[2]; } s(...it, ...it) + [...it, ...it].length;",
        "69"},
    // IteratorClose on a break, on a throw (the body's error kept), and not on a finished iterator
    {"var c = 0; function mk(n) { return { [Symbol.iterator]() { var i = 0; return { next() { i++; return { value: i, "
     "done: i > n }; }, return() { c += 10; return {}; } }; } }; } for (var v of mk(5)) { if (v == 2) break; } "
     "var m = 0; try { for (var v of mk(5)) { throw 1; } } catch (e) { m = e; } for (var v of mk(2)) { } var [x] = mk(1); "
     "var [y, z] = mk(1); c * 10 + m;",
        "301"},
    // ForInPrepare and ForInNext with an inherited key, a shadowed key and a key deleted during the walk
    {"var p = { a: 1, b: 2 }; function P() { } P.prototype = p; var o = new P(); o.b = 3; o.c = 4; var k = ''; for (var q in o) { k += q; "
     "if (q == 'b') delete o.c; } k;",
        "ba"},
    // BigInt operators through a valueOf, comparison and mixing refused
    {"var o = { valueOf() { return 3n; } }; var r = (o * 2n + 1n) ** 3n >> 1n === 171n; var e = 0; try { 1n + 1; } "
     "catch (x) { e = 1; } r && e && 7n / 2n === 3n && -7n % 3n === -1n && (1n << 70n) > (1n << 69n) && 2n < 3;",
        "true"},
    // CheckGlobalBinding: the right-hand side runs, the ReferenceError comes after it, and a name it creates stays
    {"'use strict'; var r = ''; try { uq = (r += 'a', 1); } catch (e) { r += 'E'; } r + (typeof uq);", "aEundefined"},
    // a call as an assignment target: the call runs, then the ReferenceError
    {"var r = 0; function f() { r++; return 1; } try { f() = (r += 100); } catch (e) { r += 10; } r;", "11"},
};

// Story 6's programs: classes. Every step of a class that can run script (a computed key's coercion, a getter, a setter,
// a constructor, a method) is in the polls these are paused at, and every allocation of the class definition is
// refused in turn by the sweep below.
const Story5Program kStory6Programs[] = {
    {"class A { constructor(x) { this.x = x; } m() { return this.x + 1; } get g() { return this.x * 2; } set g(v) { this.x = v; } "
     "static s() { return 5; } } var a = new A(3); a.g = a.g + a.m(); a.x + A.s();",
        "15"},
    {"var n = 0; var k = { toString() { n++; return 'm'; } }; class B { [k]() { return n; } static [k]() { return n + 10; } } "
     "new B().m() + B.m();",
        "14"},
    {"var C = class { static name2() { return C.name; } }; var D = class Inner { static who() { return Inner.name; } }; "
     "C.name2() + D.who() + (function () { try { C(); } catch (e) { return e instanceof TypeError ? '!' : '?'; } })();",
        "CInner!"},
    {"class P { constructor() { return { tag: 'o' }; } } class Q { constructor() { this.v = 1; return 7; } } new P().tag + new Q().v;",
        "o1"},
    {"var r = ''; try { class T { [T]() { } } } catch (e) { r += e instanceof ReferenceError ? 'R' : '?'; } "
     "class U { static f() { try { U = 1; } catch (e) { return e instanceof TypeError ? 'T' : '?'; } } } r + U.f();",
        "RT"},
    // Derived classes: super() through a default constructor and an arrow function, super properties with a getter, the
    // dead zone of `this`, and a result that replaces it.
    {"class A { constructor(x) { this.x = x; } get g() { return this.x * 2; } m() { return 'A' + this.x; } } "
     "class B extends A { m() { return 'B' + super.m(); } get g() { return super.g + 1; } } "
     "class C extends B { constructor() { var f = () => super(4); f(); } } var c = new C(); c.m() + c.g;",
        "BA49"},
    {"class A { } class D extends A { constructor() { try { this.q; } catch (e) { var r = e instanceof ReferenceError; } super(); "
     "this.r = r; } } class E extends A { constructor() { super(); return { o: 5 }; } } new D().r + new E().o;",
        "6"},
    // Fields: an initializer that runs a getter, a computed key's coercion, a derived class's fields after super(), and the
    // private names (a field, a method, an accessor whose setter is script, and a brand check).
    {"var n = 0; var k = { toString() { n++; return 'kk'; } }; class A { get g() { return 4; } f = this.g + n; [k] = 3; } "
     "class B extends A { h = this.f + 1; constructor() { super(); this.i = this.h + this.kk; } } var b = new B(); b.i + ':' + n;",
        "9:1"},
    {"class P { #x = 1; static #c = 0; #m() { return this.#x + 1; } get #a() { return this.#x * 10; } set #a(v) { this.#x = v; } "
     "run() { this.#a = this.#m(); P.#c += this.#a; return P.#c + (#x in this); } } new P().run();",
        "21"},
    {"var log = ''; class S { static a = (log += 'a', 1); static { log += 'b' + this.a; } static #p = 2; static q() { return S.#p; } } "
     "log + S.q();",
        "ab12"},
};

std::vector<Story5Program> story_programs() {
  std::vector<Story5Program> all(std::begin(kStory5Programs), std::end(kStory5Programs));
  all.insert(all.end(), std::begin(kStory6Programs), std::end(kStory6Programs));
  return all;
}

// Pausing once, at each poll in turn, leaves every answer unchanged: the resume lands at every dispatch step of every
// program, including inside a getter, a coercion, an iterator step and the closing of an iterator.
TEST(Lazy, ThePauseAtEachPollOfTheStory5ProgramsLeavesTheAnswerUnchanged) {
  for (const auto & program : story_programs()) {
    Options base;
    base.trace = true;
    Seen b = run(program.source, base);
    ASSERT_EQ(b.compiled, GLECMA_OK) << program.source;
    ASSERT_FALSE(b.threw) << program.source;
    ASSERT_EQ(b.text, program.value) << program.source;
    ASSERT_GE(b.polls_seen, 1u) << program.source;
    for (uint32_t mode : {GLECMA_COMPILE_EAGER, GLECMA_COMPILE_LAZY}) {
      for (uint64_t k = 1; k <= b.polls_seen; k++) {
        Options o;
        o.mode = mode;
        o.pause_at = k;
        Seen s = run(program.source, o);
        EXPECT_EQ(s.text, b.text) << "paused at poll " << k << " of " << b.polls_seen << ": " << program.source;
        EXPECT_EQ(s.pauses, 1u) << "paused at poll " << k << ": " << program.source;
        EXPECT_EQ(s.stats.instructions, b.stats.instructions) << "paused at poll " << k << ": " << program.source;
      }
    }
  }
}

// Every allocation of every program of story 5 refused in turn, as a budget refusal and as an out-of-memory refusal:
// each run ends with the right answer (a budget refusal pauses for memory and the step runs again, losing no value) or
// with the memory unwind, nothing left on the stack and nothing a script could catch. The sweep goes on until a refusal
// number is past the run's last allocation, so it covers all of them. No finish of a story-5 instruction allocates (they
// store words and slots); this sweep is what sees a finish that began to: a lost value, a step run twice, or a catchable
// error where memory ran out.
class EveryAllocationRefused : public ::testing::TestWithParam<std::tuple<size_t, GLECMA_FaultKind>> {};

TEST_P(EveryAllocationRefused, IsAPauseOrTheMemoryUnwind) {
  const Story5Program program = story_programs()[std::get<0>(GetParam())];
  const GLECMA_FaultKind kind = std::get<1>(GetParam());
  uint64_t unwound = 0, paused = 0;
  bool past = false;
  for (uint64_t n = 1; n <= 20000 && !past; n++) {
    Options o;
    o.fault = kind;
    o.fault_at = n;
    Seen s = run(program.source, o);
    SCOPED_TRACE("allocation " + std::to_string(n) + ": " + program.source);
    if (s.result == GRCORE_OK) {
      EXPECT_EQ(s.text, program.value);
      if (s.pauses == 0) {
        past = true;
      } else {
        paused++;
      }
    } else {
      EXPECT_FALSE(s.threw) << "an allocation failure is never a catchable error";
      EXPECT_EQ(s.unwind, GRCORE_UNWIND_OUT_OF_MEMORY) << "result " << s.result << " outcome " << s.outcome;
      EXPECT_EQ(s.frames_left, 0u);
      unwound++;
    }
  }
  EXPECT_TRUE(past) << "the sweep never got past the allocations of: " << program.source;
  if (kind == GLECMA_FAULT_BUDGET) {
    // What a native allocates in its own C frame, or an instruction in its finish, ends the run whichever refused it.
    EXPECT_GT(paused, 10 * unwound) << program.source;
  } else {
    EXPECT_GT(unwound, 0u) << program.source;
    EXPECT_EQ(paused, 0u) << program.source;
  }
}

INSTANTIATE_TEST_SUITE_P(Story5Programs, EveryAllocationRefused,
    ::testing::Combine(::testing::Range(size_t{0}, story_programs().size()),
        ::testing::Values(GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM)));

TEST(Lazy, AFreeLexicalNameStillChecksItsInitializationInTheFunctionCompiledAlone) {
  for (uint32_t mode : {GLECMA_COMPILE_EAGER, GLECMA_COMPILE_LAZY}) {
    Options o;
    o.mode = mode;
    Seen s = run("function o() { function g() { return x; } try { g(); } catch (e) { return 'tdz'; } let x = 1; return 'no'; } o();", o);
    EXPECT_EQ(s.result, GRCORE_OK);
    EXPECT_EQ(s.text, "tdz") << "mode " << mode;
  }
}

TEST(Lazy, ARecordIsNumberedAtTheFirstCallNotAtTheClosure) {
  // Created in the order a, b, c; first called in the order c, a. The script is record 1.
  const char * source = "function a() { return 1; } function b() { return 2; } function c() { return 3; } c(); a(); c();";
  for (uint32_t mode : {GLECMA_COMPILE_EAGER, GLECMA_COMPILE_LAZY}) {
    Options o;
    o.mode = mode;
    o.pause_every = 1;
    Seen s = run(source, o);
    std::vector<uint64_t> numbers;
    for (const auto & id : s.identities) {
      if (numbers.empty() || numbers.back() != id.record) {
        numbers.push_back(id.record);
      }
    }
    // entry of the script (1), entry of c (2), back in the script (1), entry of a (3), the script (1), c again (2), ...
    ASSERT_GE(numbers.size(), 4u) << "mode " << mode;
    EXPECT_EQ(numbers[0], 1u);
    EXPECT_EQ(numbers[1], 2u) << "c is the first function called: it is numbered 2";
    bool saw_three = false;
    for (uint64_t n : numbers) {
      saw_three = saw_three || n == 3u;
      EXPECT_LE(n, 3u) << "b was never called, so it has no record: nothing is numbered 4";
    }
    EXPECT_TRUE(saw_three) << "a is the second: 3";
  }
}

TEST(Lazy, OnlyTheFunctionsCalledAreCompiled) {
  Options o;
  o.mode = GLECMA_COMPILE_LAZY;
  Seen s = run("function never() { return 1; } function twice() { return 2; } twice(); twice(); never2 = 0;", o);
  EXPECT_EQ(s.stats.function_compiles, 1u) << "twice is compiled once, never not at all";
  Seen all = run("function a() { return b() + c(); } function b() { return 1; } function c() { return 2; } a();", o);
  EXPECT_EQ(all.stats.function_compiles, 3u);
  Options eager;
  eager.mode = GLECMA_COMPILE_EAGER;
  EXPECT_EQ(run("function a() { return 1; } a();", eager).stats.function_compiles, 0u);
}

TEST(Lazy, TheScriptRecordKeepsTheSourceAfterTheTreeAndTheCallersReferenceAreGone) {
  Options o;
  o.free_tree_and_source = true;
  Seen s = run("function mk(n) { return function() { return n + 1; }; } mk(41)();", o);
  ASSERT_EQ(s.compiled, GLECMA_OK);
  EXPECT_EQ(s.result, GRCORE_OK);
  EXPECT_EQ(s.text, "42");
  EXPECT_EQ(s.stats.function_compiles, 2u);
}

// The one test the poisoned-tree check runs under ASan: the tree of the script is destroyed (every block of it filled
// with 0xDD and freed) before the first call, and every function is then compiled from the script record's source.
TEST(Lazy, NothingReadsTheTreeAfterTheScriptIsCompiled) {
  PoisonAllocator poison;
  Options o;
  o.poison = &poison;
  o.free_tree_and_source = true;
  Seen s = run("function mk(n) { var m = n * 2; return function(k) { return function() { return n + m + k; }; }; } "
               "var f = mk(1)(100); var g = mk(2)(200); f() + g();",
      o);
  ASSERT_EQ(s.compiled, GLECMA_OK);
  EXPECT_EQ(s.result, GRCORE_OK);
  EXPECT_EQ(s.text, "309");
  EXPECT_GE(s.stats.function_compiles, 3u);
  EXPECT_GT(poison.poisoned, 20u) << "the tree was destroyed through the poisoning allocator";
}

TEST(Lazy, ACompileIsTheFunctionsOwnUnitWithItsScriptAndLevel) {
  Parsed p = Parse("function f() { return function g() { return 1; }; } f();");
  GLECMA_Unit * unit = nullptr;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_compile(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK);
  ASSERT_NE(unit->script, nullptr);
  EXPECT_EQ(unit->level, 1u);
  uint32_t uncompiled = 0;
  for (uint32_t i = 0; i < unit->constant_count; i++) {
    uncompiled += unit->constants[i].type == GLECMA_CONSTANT_UNCOMPILED ? 1u : 0u;
  }
  EXPECT_EQ(uncompiled, 1u);
  const GLECMA_Uncompiled * f = nullptr;
  for (uint32_t i = 0; i < unit->constant_count; i++) {
    if (unit->constants[i].type == GLECMA_CONSTANT_UNCOMPILED) {
      f = &unit->constants[i].u.uncompiled;
    }
  }
  ASSERT_NE(f, nullptr);
  EXPECT_EQ(f->level, 2u);
  EXPECT_EQ(f->ordinal, 1u);
  EXPECT_EQ(f->kind, static_cast<uint32_t>(GLECMA_FNKIND_FUNCTION));
  EXPECT_NE(f->flags & GLECMA_FNCTX_DECLARATION, 0u);
  GLECMA_Unit * made = nullptr;
  ASSERT_EQ(glecma_compile_function(unit, f, nullptr, nullptr, &failure, &made), GLECMA_OK);
  EXPECT_EQ(made->ordinal, 1u);
  EXPECT_EQ(made->level, 2u);
  EXPECT_EQ(made->script, unit->script);
  EXPECT_EQ(made->source_start, f->start);
  EXPECT_EQ(made->source_end, f->end);
  // Its own function (g) is an uncompiled constant with the next ordinal and level.
  const GLECMA_Uncompiled * g = nullptr;
  for (uint32_t i = 0; i < made->constant_count; i++) {
    if (made->constants[i].type == GLECMA_CONSTANT_UNCOMPILED) {
      g = &made->constants[i].u.uncompiled;
    }
  }
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->ordinal, 2u);
  EXPECT_EQ(g->level, 3u);
  EXPECT_EQ(g->flags & GLECMA_FNCTX_DECLARATION, 0u) << "a function expression";
  glecma_unit_release(made);
  glecma_unit_release(unit);
}

// ---- The two paths compile the same function ----------------------------------------------------------------------

bool same_text(const GLECMA_UString & a, const GLECMA_UString & b) {
  return a.length == b.length && (a.length == 0 || std::memcmp(a.units, b.units, a.length * sizeof(uint16_t)) == 0);
}

// Whether the unit the eager path made and the unit the lazy path made are the same function; `why` names the first
// difference.
bool same_function(const GLECMA_Unit * e, const GLECMA_Unit * l, std::string * why) {
  auto differ = [&](const char * what) {
    *why = what;
    return false;
  };
  if (e->kind != l->kind) return differ("kind");
  if (e->flags != l->flags) return differ("flags");
  if (e->ordinal != l->ordinal) return differ("ordinal");
  if (e->level != l->level) return differ("level");
  if (e->source_start != l->source_start || e->source_end != l->source_end) return differ("source range");
  if (e->param_count != l->param_count || e->formal_length != l->formal_length) return differ("parameters");
  if (e->slot_count != l->slot_count || std::memcmp(e->slot_types, l->slot_types, e->slot_count) != 0) {
    return differ("slots");
  }
  if (e->code_size != l->code_size || std::memcmp(e->bytes, l->bytes, e->code_size) != 0) return differ("code");
  if (e->name_count != l->name_count) return differ("name count");
  for (uint32_t i = 0; i < e->name_count; i++) {
    if (!same_text(e->names[i], l->names[i])) return differ("a name");
  }
  if (e->scope_count != l->scope_count) return differ("scope count");
  for (uint32_t i = 0; i < e->scope_count; i++) {
    const GLECMA_UnitScope & a = e->scopes[i];
    const GLECMA_UnitScope & b = l->scopes[i];
    if (a.kind != b.kind || a.parent != b.parent || a.start != b.start || a.end != b.end ||
        a.binding_count != b.binding_count) {
      return differ("a scope");
    }
    for (uint32_t k = 0; k < a.binding_count; k++) {
      if (a.bindings[k].name != b.bindings[k].name || a.bindings[k].index != b.bindings[k].index ||
          a.bindings[k].home != b.bindings[k].home || a.bindings[k].tdz != b.bindings[k].tdz ||
          a.bindings[k].kind != b.bindings[k].kind) {
        return differ("a binding");
      }
    }
  }
  if (e->handler_count != l->handler_count ||
      (e->handler_count != 0 && std::memcmp(e->handlers, l->handlers, e->handler_count * sizeof(e->handlers[0])) != 0)) {
    return differ("handlers");
  }
  if (e->position_count != l->position_count) return differ("positions");
  for (uint32_t i = 0; i < e->position_count; i++) {
    if (std::memcmp(&e->positions[i], &l->positions[i], sizeof(e->positions[i])) != 0) return differ("a position");
  }
  if (e->site_count != l->site_count || e->feedback_count != l->feedback_count) return differ("sites");
  if (e->constant_count != l->constant_count) return differ("constant count");
  for (uint32_t i = 0; i < e->constant_count; i++) {
    const GLECMA_Constant & a = e->constants[i];
    const GLECMA_Constant & b = l->constants[i];
    if (a.type == GLECMA_CONSTANT_UNIT) {
      if (b.type != GLECMA_CONSTANT_UNCOMPILED) return differ("a function constant is not uncompiled");
      const GLECMA_Uncompiled & u = b.u.uncompiled;
      if (u.ordinal != a.u.unit->ordinal || u.kind != a.u.unit->kind || u.formal_length != a.u.unit->formal_length ||
          u.level != a.u.unit->level || u.compiler_cap != 0 || u.start > u.end) {
        return differ("the constant of a compiled function");
      }
      continue;
    }
    if (a.type != b.type) return differ("a constant's type");
    if (a.type == GLECMA_CONSTANT_UNCOMPILED) {
      const GLECMA_Uncompiled & x = a.u.uncompiled;
      const GLECMA_Uncompiled & y = b.u.uncompiled;
      if (x.start != y.start || x.end != y.end || x.kind != y.kind || x.flags != y.flags || x.summary != y.summary ||
          x.free_count != y.free_count || x.ordinal != y.ordinal || x.level != y.level ||
          x.formal_length != y.formal_length) {
        return differ("an uncompiled constant");
      }
      for (uint32_t k = 0; k < x.free_count; k++) {
        if (std::memcmp(&x.free[k], &y.free[k], sizeof(x.free[k])) != 0) return differ("a free binding");
      }
    } else if (a.type == GLECMA_CONSTANT_NUMBER && a.u.number_bits != b.u.number_bits) {
      return differ("a number");
    } else if (a.type == GLECMA_CONSTANT_STRING && !same_text(a.u.string, b.u.string)) {
      return differ("a string");
    }
  }
  return true;
}

// Compiles every function of `lazy`, as the first call would, and requires each to be the unit `eager` holds.
void compare_tree(const GLECMA_Unit * eager, const GLECMA_Unit * lazy, int depth, uint32_t * count) {
  std::string why;
  ASSERT_TRUE(same_function(eager, lazy, &why)) << why << " in unit of ordinal " << eager->ordinal;
  ++*count;
  for (uint32_t i = 0; i < eager->constant_count; i++) {
    if (eager->constants[i].type != GLECMA_CONSTANT_UNIT) {
      continue;
    }
    GLECMA_Unit * made = nullptr;
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    GLECMA_Result r = glecma_compile_function(lazy, &lazy->constants[i].u.uncompiled, nullptr, nullptr, &failure, &made);
    ASSERT_EQ(r, GLECMA_OK) << (failure.message ? failure.message : "") << " compiling ordinal "
                            << lazy->constants[i].u.uncompiled.ordinal;
    compare_tree(eager->constants[i].u.unit, made, depth + 1, count);
    glecma_unit_release(made);
    if (::testing::Test::HasFatalFailure()) {
      return;
    }
  }
}

TEST(Lazy, TheTwoPathsMakeTheSameUnitFunctionForFunction) {
  uint32_t total = 0;
  std::vector<std::string> sources(std::begin(kCorpus), std::end(kCorpus));
  // Shapes the closures of a run do not all reach: every kind of free binding and every nesting of scopes.
  for (const char * extra : {
           "var g1 = 1; let g2 = 2; const g3 = 3; function gf() {} function a() { return g1 + g2 + g3 + gf(); }",
           "function a(p) { var v = 1; let l = 2; const c = 3; return function() { return p + v + l + c + function() { return p; }(); }; }",
           "function a() { { let b = 1; { let c = 2; return () => b + c; } } }",
           "function a() { return function() { return arguments.length; }; }",
           "function a() { return () => arguments.length; }",
           "function a() { try { throw 1; } catch (e) { return () => e; } }",
           "function a() { for (let i = 0; i < 2; i++) { var f = () => i; } return f; }",
           "function a() { return function self() { return self; }; }",
           "function a() { 'use strict'; return function() { return this; }; }",
           "var o = { m() { return () => this; }, get g() { return () => 1; }, set s(v) { return function() {}; } };",
           "function a() { return b; function b() { return a; } }",
           "function a() { return () => () => () => 1; }",
           "function a() { x = 1; return function() { return x; }; } var x;",
           "function a() { if (true) { function inner() { return 1; } } return inner; }",
           "function a(x, x2) { function inner() { return x2; } return inner; }",
           "function a() { return typeof q + typeof (() => q); }",
       }) {
    sources.push_back(extra);
  }
  for (const std::string & source : sources) {
    Parsed p = Parse(source);
    ASSERT_EQ(p.result, GLECMA_OK) << source;
    GLECMA_Unit *eager = nullptr, *lazy = nullptr;
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_compile_mode(p.tree, GLECMA_COMPILE_EAGER, nullptr, nullptr, nullptr, &failure, &eager), GLECMA_OK)
        << source << ": " << (failure.message ? failure.message : "");
    ASSERT_EQ(glecma_compile_mode(p.tree, GLECMA_COMPILE_LAZY, nullptr, nullptr, nullptr, &failure, &lazy), GLECMA_OK)
        << source;
    SCOPED_TRACE(source);
    compare_tree(eager, lazy, 0, &total);
    glecma_unit_release(eager);
    glecma_unit_release(lazy);
    if (::testing::Test::HasFatalFailure()) {
      return;
    }
  }
  EXPECT_GT(total, 60u) << "the corpus holds enough functions for the equality to mean something";
}

// ---- The caps ---------------------------------------------------------------------------------------------------

// A script that calls `big` inside a try, and answers the error it raised (or its own answer).
std::string guarded(const std::string & definition) {
  return definition + " var r; try { r = big(); } catch (e) { r = e; } r;";
}

std::string statements(int n, const char * each) {
  std::string s;
  for (int i = 0; i < n; i++) {
    s += each;
  }
  return s;
}

// The measure of `big` the cap counts, from the eager unit made without a limit.
struct Measure {
  uint32_t bytes = 0, constants = 0, slots = 0, handlers = 0;
};

Measure measure_of(const std::string & source) {
  Measure m;
  Parsed p = Parse(source);
  GLECMA_Unit * unit = nullptr;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_compile_mode(p.tree, GLECMA_COMPILE_EAGER, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK);
  if (unit == nullptr) {
    return m;
  }
  for (uint32_t i = 0; i < unit->constant_count; i++) {
    if (unit->constants[i].type == GLECMA_CONSTANT_UNIT) {
      const GLECMA_Unit * f = unit->constants[i].u.unit;
      m.bytes = f->code_size;
      m.constants = std::max({f->constant_count, f->name_count, f->site_count, f->scope_count, f->feedback_count});
      m.slots = f->slot_count;
      m.handlers = f->handler_count;
    }
  }
  glecma_unit_release(unit);
  return m;
}

struct CapCase {
  const char * name;
  uint32_t cap;
  std::string source;
  uint32_t measure; // the function's own measure of what the cap counts
  uint64_t GLECMA_Limits::*field;
};

void expect_cap_in_both_modes(const char * name, const std::string & source, uint64_t GLECMA_Limits::*field, uint64_t bound,
    uint32_t cap, int expected_result) {
  SCOPED_TRACE(name);
  for (uint32_t mode : {GLECMA_COMPILE_EAGER, GLECMA_COMPILE_LAZY}) {
    SCOPED_TRACE(mode == GLECMA_COMPILE_EAGER ? "eager" : "lazy");
    // At the bound the function compiles and runs; one below it, calling it is the RangeError, and the script ran on.
    GLECMA_Limits at = GLECMA_LIMITS_INIT;
    at.*field = bound;
    Options o;
    o.mode = mode;
    o.limits = &at;
    Seen ok = run(source, o);
    ASSERT_EQ(ok.compiled, GLECMA_OK) << "at the bound: " << ok.compile_message;
    EXPECT_EQ(ok.result, expected_result);
    EXPECT_FALSE(ok.is_error) << "at the bound the function runs: " << ok.text;
    GLECMA_Limits under = GLECMA_LIMITS_INIT;
    under.*field = bound - 1;
    o.limits = &under;
    Seen over = run(source, o);
    ASSERT_EQ(over.compiled, GLECMA_OK) << "a cap of one function never fails the script: " << over.compile_message;
    EXPECT_EQ(over.result, GRCORE_OK) << "the RangeError is catchable";
    ASSERT_TRUE(over.is_error);
    EXPECT_EQ(over.kind, GLECMA_ERROR_RANGE);
    EXPECT_EQ(over.code, static_cast<uint32_t>(GLECMA_ERROR_CODE_CAP_BASE + cap));
  }
}

TEST(Lazy, EachCompilerCapIsACatchableRangeErrorAtTheFunctionsFirstCallInBothModes) {
  {
    std::string source = guarded("function big() { var a = 0; " + statements(40, "a = a + 1; ") + " return a; }");
    Measure m = measure_of(source);
    ASSERT_GT(m.bytes, 0u);
    expect_cap_in_both_modes("instruction_bytes", source, &GLECMA_Limits::instruction_bytes, m.bytes,
        GLECMA_CAP_INSTRUCTION_BYTES, GRCORE_OK);
  }
  {
    // Distinct numbers: one constant each.
    std::string body = "var a = 0; ";
    for (int i = 0; i < 40; i++) {
      body += "a = a + " + std::to_string(i) + ".5; ";
    }
    std::string source = guarded("function big() { " + body + " return a; }");
    Measure m = measure_of(source);
    ASSERT_GT(m.constants, 20u);
    expect_cap_in_both_modes("constants", source, &GLECMA_Limits::constants, m.constants, GLECMA_CAP_CONSTANTS, GRCORE_OK);
  }
  {
    std::string body;
    for (int i = 0; i < 30; i++) {
      body += "var v" + std::to_string(i) + " = " + std::to_string(i) + "; ";
    }
    std::string source = guarded("function big() { " + body + " return v29; }");
    Measure m = measure_of(source);
    ASSERT_GE(m.slots, 30u);
    expect_cap_in_both_modes("slots", source, &GLECMA_Limits::slots, m.slots, GLECMA_CAP_SLOTS, GRCORE_OK);
  }
  {
    std::string body = "var a = 0; ";
    for (int i = 0; i < 6; i++) {
      body += "try { a = a + 1; } catch (e) { a = a + 2; } ";
    }
    std::string source = guarded("function big() { " + body + " return a; }");
    Measure m = measure_of(source);
    ASSERT_GE(m.handlers, 6u);
    expect_cap_in_both_modes("handlers", source, &GLECMA_Limits::handlers, m.handlers, GLECMA_CAP_HANDLERS, GRCORE_OK);
  }
  {
    // A chain of nested functions, the deepest at level 1 + depth: reached by calling down the chain.
    const int depth = 6;
    std::string open, close = "()";
    std::string source = "function big() { return f1(); function f1() { return f2(); function f2() { return f3(); "
                         "function f3() { return f4(); function f4() { return f5(); function f5() { return 'down'; } } } } } }";
    source = guarded(source);
    // big is level 2 and f5 is level 7: the limit 7 holds them, 6 refuses f5 at its first call.
    expect_cap_in_both_modes("function_depth", source, &GLECMA_Limits::function_depth, 7, GLECMA_CAP_FUNCTION_DEPTH,
        GRCORE_OK);
    (void)depth;
  }
}

TEST(Lazy, ACapMetByTheScriptItselfFailsTheCompileInBothModes) {
  GLECMA_Limits tight = GLECMA_LIMITS_INIT;
  tight.instruction_bytes = 8;
  for (uint32_t mode : {GLECMA_COMPILE_EAGER, GLECMA_COMPILE_LAZY}) {
    Options o;
    o.mode = mode;
    o.limits = &tight;
    Seen s = run("var a = 1; a = a + 1; a = a + 2; a = a + 3; function f() {}", o);
    EXPECT_EQ(s.compiled, GLECMA_ERR_LIMIT);
  }
}

TEST(Lazy, AnEagerCapIsRecordedInTheConstantAndAnotherFunctionIsUnaffected) {
  std::string big = "function big() { var a = 0; " + statements(40, "a = a + 1; ") + " return a; }";
  std::string source = big + " function small() { return 2; } small();";
  Measure m = measure_of(big + " ");
  Parsed p = Parse(source);
  GLECMA_Limits at = GLECMA_LIMITS_INIT;
  at.instruction_bytes = m.bytes - 1;
  GLECMA_Unit * unit = nullptr;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_compile_mode(p.tree, GLECMA_COMPILE_EAGER, nullptr, nullptr, &at, &failure, &unit), GLECMA_OK)
      << (failure.message ? failure.message : "");
  uint32_t capped = 0, compiled = 0;
  for (uint32_t i = 0; i < unit->constant_count; i++) {
    if (unit->constants[i].type == GLECMA_CONSTANT_UNCOMPILED) {
      EXPECT_EQ(unit->constants[i].u.uncompiled.compiler_cap, static_cast<uint32_t>(GLECMA_CAP_INSTRUCTION_BYTES));
      capped++;
    } else if (unit->constants[i].type == GLECMA_CONSTANT_UNIT) {
      compiled++;
    }
  }
  EXPECT_EQ(capped, 1u);
  EXPECT_EQ(compiled, 1u);
  glecma_unit_release(unit);
}

// ---- Memory and polls -------------------------------------------------------------------------------------------

TEST(Lazy, ARefusedAllocationOfTheGroupRetriesTheCallingInstruction) {
  const char * source = "function a(n) { return n + 1; } function b(n) { return a(n) * 2; } function c(n) { return b(n) + a(n); } "
                        "c(1) + c(2) + c(3);";
  Options eager;
  eager.mode = GLECMA_COMPILE_EAGER;
  Seen base = run(source, eager);
  ASSERT_EQ(base.result, GRCORE_OK);
  uint64_t refused_runs = 0;
  for (uint64_t headroom = 0; headroom <= 4096; headroom = headroom < 64 ? headroom + 1 : headroom * 2) {
    Options o;
    o.mode = GLECMA_COMPILE_LAZY;
    o.group_headroom = headroom;
    Seen s = run(source, o);
    SCOPED_TRACE("headroom " + std::to_string(headroom));
    EXPECT_EQ(s.result, GRCORE_OK);
    EXPECT_EQ(s.text, base.text) << "no value was lost across the retry";
    if (s.stats.polls[GLECMA_POLLED_ALLOCATION] != 0) {
      refused_runs++;
      EXPECT_GT(s.pauses, 0u);
      EXPECT_GT(s.stats.allocation_retries, 0u);
      EXPECT_GT(s.group_refusals, 0u);
    }
  }
  EXPECT_GT(refused_runs, 0u) << "some headroom made the compile of a function the refused allocation";
}

TEST(Lazy, AGroupRefusalIsTheAllocationPollNotAnEndInMemory) {
  // The group's counting allocator refuses nothing the run asks for until the limit is set; with no headroom at all
  // the very first compile is refused, the instruction takes the allocation poll, and the answer is the same.
  Options o;
  o.group_headroom = 0;
  Seen s = run("function f() { return 6 * 7; } f();", o);
  EXPECT_EQ(s.result, GRCORE_OK);
  EXPECT_EQ(s.text, "42");
  EXPECT_GT(s.stats.polls[GLECMA_POLLED_ALLOCATION], 0u);
}

TEST(Lazy, ACompileTakesZeroWorkPollsAtTheInterval) {
  // A function of a few thousand nodes: its compile polls more than once, and charges the fuel its run costs and no more.
  std::string body = "var a = 0; " + statements(2500, "a = a + 1; ") + " return a;";
  std::string source = "function big() { " + body + " } big();";
  Options eager, lazy;
  eager.mode = GLECMA_COMPILE_EAGER;
  lazy.mode = GLECMA_COMPILE_LAZY;
  Seen e = run(source, eager);
  Seen l = run(source, lazy);
  ASSERT_EQ(l.result, GRCORE_OK);
  EXPECT_EQ(l.text, e.text);
  EXPECT_EQ(l.fuel, e.fuel) << "a compile charges no fuel";
  EXPECT_GE(l.stats.compile_polls, 2u);
  EXPECT_EQ(l.stats.runtime_polls, e.stats.runtime_polls + l.stats.compile_polls);
}

TEST(Lazy, ATerminateRequestStopsALongCompile) {
  std::string body = "var a = 0; " + statements(2500, "a = a + 1; ") + " return a;";
  std::string source = "function big() { " + body + " } big();";
  Options o;
  o.mode = GLECMA_COMPILE_LAZY;
  o.unwind_at = 2; // the entry poll is the first; the compile's first poll is the second
  Seen s = run(source, o);
  EXPECT_NE(s.result, GRCORE_OK) << "the run was ended";
  EXPECT_EQ(s.stats.function_compiles, 1u);
  EXPECT_GE(s.stats.compile_polls, 1u);
  EXPECT_LT(s.stats.compile_polls, 2u) << "the compile stopped at the poll that ended it";
  EXPECT_EQ(s.stats.frames_pushed, 1u) << "big never ran";
}

TEST(Lazy, AConstructTheCompilerDoesNotBuildYetEndsTheRunAtTheFirstCall) {
  // Lazy mode finds an unbuilt construct (here an `import()`) when it compiles the function, at its first call.
  Options o;
  o.mode = GLECMA_COMPILE_LAZY;
  Seen s = run("function g() { return import('a'); } var a = 1; a;", o);
  EXPECT_EQ(s.compiled, GLECMA_OK) << "never called, never compiled";
  EXPECT_EQ(s.text, "1");
  Seen called = run("function g() { return import('a'); } g();", o);
  EXPECT_EQ(called.compiled, GLECMA_OK);
  EXPECT_NE(called.result, GRCORE_OK);
  EXPECT_EQ(called.stats.function_compiles, 1u);
}

TEST(Lazy, AScriptDeclaresMoreGlobalNamesThanAScopeHoldsHandlesFor) {
  // Each declaration's handles are released before the next: the number of names a script declares is not bounded by
  // the handles of one scope (some thousands of var, let and function names once ended the run with the internal
  // reason).
  std::string source;
  for (int i = 0; i < 3000; i++) {
    source += "var v" + std::to_string(i) + "; let l" + std::to_string(i) + " = 1; function f" + std::to_string(i) + "() {}\n";
  }
  source += "v2999 === undefined && l2999 + l0;";
  Options o;
  o.mode = GLECMA_COMPILE_LAZY;
  Seen s = run(source, o);
  EXPECT_EQ(s.result, GRCORE_OK);
  EXPECT_EQ(s.text, "2");
}

TEST(Lazy, EveryKindOfFunctionIsReadAgainAsTheKindItsTextSpells) {
  // A generator, an async function, an async generator and an async arrow record the kind their text spells, so the
  // function read again at its first call is the function the first parse read (it was recorded as a plain function,
  // and the read refused it as a different one). The compiler does not build them yet, so the compile ends the run
  // there rather than at a failed read.
  struct Row {
    const char * source;
    uint32_t kind;
  };
  const Row rows[] = {
      {"function* g() { return 1; }", GLECMA_FNKIND_GENERATOR},
      {"async function f() { return 1; }", GLECMA_FNKIND_ASYNC_FUNCTION},
      {"async function* h() { return 1; }", GLECMA_FNKIND_ASYNC_GENERATOR},
      {"var a = async () => 1;", GLECMA_FNKIND_ASYNC_ARROW},
      {"var a = async x => x;", GLECMA_FNKIND_ASYNC_ARROW},
      {"var a = function* () {};", GLECMA_FNKIND_GENERATOR},
      {"var a = async function () {};", GLECMA_FNKIND_ASYNC_FUNCTION},
      {"var a = () => 1;", GLECMA_FNKIND_ARROW},
  };
  for (const Row & row : rows) {
    Parsed p = Parse(row.source);
    GLECMA_Unit * unit = nullptr;
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_compile(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK) << row.source;
    const GLECMA_Uncompiled * f = nullptr;
    for (uint32_t i = 0; i < unit->constant_count; i++) {
      if (unit->constants[i].type == GLECMA_CONSTANT_UNCOMPILED) {
        f = &unit->constants[i].u.uncompiled;
      }
    }
    ASSERT_NE(f, nullptr) << row.source;
    EXPECT_EQ(f->kind, row.kind) << row.source;
    GLECMA_Unit * made = nullptr;
    GLECMA_Failure again = GLECMA_FAILURE_INIT;
    GLECMA_Result r = glecma_compile_function(unit, f, nullptr, nullptr, &again, &made);
    if (row.kind == GLECMA_FNKIND_ARROW) {
      EXPECT_EQ(r, GLECMA_OK) << row.source;
    } else {
      EXPECT_NE(r, GLECMA_ERR_INTERNAL) << row.source << ": the function read again as another one";
    }
    if (made != nullptr) {
      glecma_unit_release(made);
    }
    glecma_unit_release(unit);
  }
}

}  // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
