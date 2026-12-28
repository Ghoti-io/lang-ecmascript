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

// The compiler: every program of a corpus compiles to units the verifier seals (the compile entry seals every
// unit, so every compiled function has been through the verifier); where a binding lives is read from the dump;
// a feature set naming a missing feature is refused before any work; the recursion bound; what is not lowered
// yet is refused by name.

#include "compile/compile.h"
#include "../compile_mode.h"

#include "../parse_test_support.h"
#include "../test_helpers.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using glecma_test::Parse;
using glecma_test::Parsed;
using glecma_test::ParseModule;

namespace {

struct Compiled {
  GLECMA_Result result = GLECMA_OK;
  GLECMA_Failure failure = {};
  GLECMA_Unit * unit = nullptr;
  std::string dump;
  ~Compiled() { glecma_unit_release(unit); }
};

void CompileText(const std::string & source, Compiled & out, const GLECMA_Limits * compile_limits = nullptr,
    const GLECMA_FeatureSet * features = nullptr, bool strict = false) {
  Parsed p = Parse(source, strict);
  ASSERT_EQ(p.result, GLECMA_OK) << source;
  out.failure.size = sizeof(out.failure);
  out.result = glecma_test_compile_eager(p.tree, nullptr, features, compile_limits, &out.failure, &out.unit);
  if (out.result == GLECMA_OK) {
    char * text = nullptr;
    size_t size = 0;
    ASSERT_EQ(glecma_unit_dump(out.unit, glecma_allocator_default(), &text, &size), GLECMA_OK);
    out.dump.assign(text, size);
    free(text);
  }
}

bool Has(const std::string & dump, const char * text) {
  return dump.find(text) != std::string::npos;
}

// What a compiled program must contain, found in the dump of its unit tree.
struct Case {
  const char * source;
  const char * expect; // a fragment the dump holds, or NULL
};

const Case corpus[] = {
    {"var a = 1; let b = 2; a + b;", "InitGlobal"},
    {"function f(x, y) { return x + y; } f(1, 2);", "CreateClosure"},
    {"function mk() { var n = 0; return function() { n = n + 1; return n; }; } var c = mk(); c();", "StoreEnv"},
    {"function g(a) { arguments[0] = 2; return a; } g(1);", "CreateMappedArguments"},
    {"function g(a) { 'use strict'; arguments[0] = 2; return a; } g(1);", "CreateUnmappedArguments"},
    {"for (let i = 0; i < 3; i++) { var fns = function() { return i; }; }", "CopyScope"},
    {"var s = 0; for (var i = 0; i < 10; i++) { if (i == 5) continue; if (i > 7) break; s += i; } s;", "JumpLoop"},
    {"try { throw 1; } catch (e) { e; }", "handlers"},
    {"switch (3) { case 1: 1; break; case 3: 3; default: 4; }", "StrictEqual"},
    {"var o = { a: 1, m() { return this.a; }, get g() { return 1; } }; o.m();", "DefineMethod"},
    {"`a${1}b` + String.raw`x${2}`; debugger;", "Debugger"},
    {"x: for (;;) { break x; }", "JumpLoop"},
    {"let t = 1; { let t = 2; } function h() { return t; }", "LoadGlobal"},
    {"function f() { return typeof zzz + typeof f; }", "LoadGlobalForTypeof"},
    {"function f(a = 1, b) { return a; }", "JumpIfNotUndefined"},
    {"var a = [1, , 2, ...[3]]; var o = {...a, ['k' + 1]: 2, 3: 4};", "ArrayHole"},
    {"function f() { return 1; } function f() { return 2; }", "CreateClosure"},
    {"a?.b.c; a?.(); a?.[0];", "JumpIfNullish"},
    {"function f() { 'use strict'; return this; }", "LoadThis"},
    {"var x = 10n ** 2n; x = 0x1Fn;", "bigint"},
    {"var o = {}; with (o) { x = y; var z = typeof w; delete v; f(); u += 1; }", "LoadNameForCall"},
};

} // namespace

TEST(CompileCorpus, EveryProgramCompilesAndSeals) {
  for (const Case & c : corpus) {
    Compiled out;
    CompileText(c.source, out);
    ASSERT_EQ(out.result, GLECMA_OK) << c.source << ": " << (out.failure.message ? out.failure.message : "");
    ASSERT_NE(out.unit, nullptr);
    EXPECT_NE(out.unit->code, nullptr) << "the root unit is sealed";
    if (c.expect != nullptr) {
      EXPECT_TRUE(Has(out.dump, c.expect)) << c.source << " should contain " << c.expect << "\n" << out.dump;
    }
    // Every unit of the tree is sealed (verified), and the nested ones follow their parents.
    const GLECMA_Unit ** list = nullptr;
    uint32_t count = 0;
    ASSERT_EQ(glecma_unit_list(out.unit, glecma_allocator_default(), &list, &count), GLECMA_OK);
    for (uint32_t i = 0; i < count; i++) {
      EXPECT_NE(list[i]->code, nullptr) << c.source;
    }
    free(list);
  }
}

TEST(CompilePlacement, OnlyCodeAWithReachesLooksNamesUpAtRunTime) {
  Compiled plain;
  CompileText("var g; function f(a) { var b = a + g; return function () { return b + a + h; }; } f(1);", plain);
  ASSERT_EQ(plain.result, GLECMA_OK);
  for (const char * dynamic : {"LoadName", "ResolveName", "StoreResolved", "LoadResolved", "DeleteName", "EnterWith"}) {
    EXPECT_FALSE(Has(plain.dump, dynamic)) << dynamic << "\n" << plain.dump;
  }
  // Inside `with`, a name declared between the `with` and its use keeps its static home.
  Compiled inside;
  CompileText("with ({}) { let k = 1; (function () { return k; })(); }", inside);
  ASSERT_EQ(inside.result, GLECMA_OK);
  EXPECT_TRUE(Has(inside.dump, "EnterWith")) << inside.dump;
  EXPECT_FALSE(Has(inside.dump, "LoadName ")) << inside.dump;
}

// The module record (clause 16.2.1.7.2, ParseModule): every import and export entry, and each request once.
TEST(CompileModule, TheUnitDescribesItsImportsAndExports) {
  Parsed p = ParseModule(
      "import d, {a as b, 'c d' as e} from 'm'; import * as ns from 'n' with { type: 'json' }; import {f} from 'm';"
      "export {b, f as g, ns, local}; export * from 'n'; export * as all from 'm'; export {h as i, j} from 'o';"
      "let local; export var [q, {x: y} = {}] = []; export function fn() {} export default 1;");
  ASSERT_EQ(p.result, GLECMA_OK);
  GLECMA_Unit * unit = nullptr;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_test_compile(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK)
      << (failure.message ? failure.message : "");
  auto name = [&](uint32_t i) {
    std::string out;
    if (i == GLECMA_NO_INDEX) {
      return std::string("-");
    }
    for (uint32_t j = 0; j < unit->names[i].length; j++) {
      out += static_cast<char>(unit->names[i].units[j]);
    }
    return out;
  };
  std::string got;
  for (uint32_t i = 0; i < unit->module_request_count; i++) {
    const GLECMA_ModuleRequest & r = unit->module_requests[i];
    got += name(r.specifier);
    for (uint32_t j = 0; j < r.attribute_count; j++) {
      const GLECMA_ModuleAttribute & a = unit->module_attributes[r.attribute_first + j];
      got += " " + name(a.key) + "=" + name(a.value);
    }
    got += ";";
  }
  // `n` with its attribute and `n` without are two requests; `m` is asked for three times and is one.
  EXPECT_EQ(got, "m;n type=json;n;o;");
  got.clear();
  for (uint32_t i = 0; i < unit->module_entry_count; i++) {
    const GLECMA_ModuleEntry & e = unit->module_entries[i];
    got += std::to_string(e.kind) + " " +
        (e.request == GLECMA_NO_INDEX ? std::string("-") : std::to_string(e.request)) + " " + name(e.name) + " " +
        name(e.local) + ";";
  }
  EXPECT_EQ(got,
      "0 0 default d;0 0 a b;0 0 c d e;1 1 - ns;0 0 f f;"
      // An import passed on is the other module's (indirect), except a namespace, which is a local binding.
      "3 0 b a;3 0 g f;2 - ns ns;2 - local local;"
      "5 2 - -;4 0 all -;3 3 i h;3 3 j j;"
      "2 - q q;2 - y y;2 - fn fn;2 - default *default*;");
  EXPECT_EQ(unit->kind, static_cast<uint32_t>(GLECMA_UNITKIND_MODULE));
  EXPECT_EQ(unit->flags & GLECMA_UNIT_ASYNC, 0u);
  // The record is read back from the serialized unit.
  uint8_t * bytes = nullptr;
  size_t size = 0;
  ASSERT_EQ(glecma_unit_serialize(unit, GLECMA_SERIAL_CACHE, nullptr, &bytes, &size, &failure), GLECMA_OK);
  GLECMA_Unit * loaded = nullptr;
  GLECMA_VerifyError verify;
  ASSERT_EQ(glecma_unit_deserialize(bytes, size, GLECMA_ORIGIN_COMPILER, nullptr, nullptr, &loaded, &verify, &failure),
      GLECMA_OK)
      << (failure.message ? failure.message : "");
  ASSERT_EQ(loaded->module_entry_count, unit->module_entry_count);
  EXPECT_EQ(std::memcmp(loaded->module_entries, unit->module_entries,
                sizeof(*unit->module_entries) * unit->module_entry_count),
      0);
  EXPECT_EQ(loaded->module_request_count, unit->module_request_count);
  EXPECT_EQ(loaded->module_attribute_count, unit->module_attribute_count);
  glecma_allocator_default()->free_fn(glecma_allocator_default()->ctx, bytes);
  glecma_unit_release(loaded);
  glecma_unit_release(unit);
  // Every allocation of the compile refused in turn: out of memory, and nothing left held.
  size_t total = 0;
  {
    glecma_test::CountingAllocator counting;
    ASSERT_EQ(glecma_test_compile(p.tree, counting.get(), nullptr, nullptr, &failure, &unit), GLECMA_OK);
    total = counting.calls();
    glecma_unit_release(unit);
    EXPECT_EQ(counting.live(), 0u);
  }
  ASSERT_GT(total, 10u);
  for (size_t i = 0; i < total; i++) {
    glecma_test::CountingAllocator counting;
    counting.fail_at(i);
    unit = nullptr;
    EXPECT_EQ(glecma_test_compile(p.tree, counting.get(), nullptr, nullptr, &failure, &unit), GLECMA_ERR_OOM)
        << "allocation " << i << " of " << total;
    EXPECT_EQ(unit, nullptr);
    EXPECT_EQ(counting.live(), 0u) << i;
  }
}

TEST(CompilePlacement, OnlyCodeADirectEvalReachesLooksNamesUpAtRunTime) {
  // A function beside one that calls eval keeps every static home; a strict function with eval keeps its own too.
  for (const char * source : {"var g; (function () { eval(''); }); function f(a) { var b = a + g; return function () "
                              "{ return b + a + h; }; } f(1);",
           "'use strict'; function f(a) { var b = a; eval(''); return b; } f(1);"}) {
    Compiled out;
    CompileText(source, out);
    ASSERT_EQ(out.result, GLECMA_OK) << source;
    for (const char * dynamic : {"LoadName ", "ResolveName", "StoreResolved", "DeclareEval", "VarEnv"}) {
      EXPECT_FALSE(Has(out.dump, dynamic)) << dynamic << "\n" << out.dump;
    }
  }
  // Under a sloppy function's eval, a name the eval could declare is looked up when it runs.
  Compiled out;
  CompileText("var g; function f() { eval(''); return g; }", out);
  ASSERT_EQ(out.result, GLECMA_OK);
  EXPECT_TRUE(Has(out.dump, "DirectEval")) << out.dump;
  EXPECT_TRUE(Has(out.dump, "LoadName ")) << out.dump;
}

TEST(CompilePlacement, CapturedBindingsLiveInEnvironmentsAndOthersInSlots) {
  Compiled out;
  CompileText("function f(a, b) { var c = a; var d = b; return function() { return c; }; }", out);
  ASSERT_EQ(out.result, GLECMA_OK);
  // c is captured; a, b and d are not (parameters are slots 0 and 1; d a slot of its own).
  EXPECT_TRUE(Has(out.dump, "\"c\" env 0 var")) << out.dump;
  EXPECT_TRUE(Has(out.dump, "\"d\" slot")) << out.dump;
  EXPECT_FALSE(Has(out.dump, "\"a\" env")) << out.dump;
  EXPECT_FALSE(Has(out.dump, "\"b\" env")) << out.dump;
}

TEST(CompilePlacement, AFunctionWithAMappedArgumentsObjectKeepsItsParametersInAnEnvironment) {
  Compiled out;
  CompileText("function f(a, b) { return arguments.length + a; }", out);
  ASSERT_EQ(out.result, GLECMA_OK);
  EXPECT_TRUE(Has(out.dump, "\"a\" env 0 param")) << out.dump;
  EXPECT_TRUE(Has(out.dump, "\"b\" env 1 param")) << out.dump;
  Compiled strict;
  CompileText("function f(a, b) { 'use strict'; return arguments.length + a; }", strict);
  ASSERT_EQ(strict.result, GLECMA_OK);
  EXPECT_FALSE(Has(strict.dump, "\"a\" env")) << "an unmapped arguments object maps nothing: " << strict.dump;
}

TEST(CompilePlacement, LexicalSlotsStartUninitializedAndTdzChecksAreElidedOnlyWhereTheOrderShowsIt) {
  Compiled out;
  CompileText("function f() { let x = 1; return x; }", out);
  ASSERT_EQ(out.result, GLECMA_OK);
  EXPECT_FALSE(Has(out.dump, "CheckTdz")) << "a read after the initialization needs no check: " << out.dump;
  Compiled early;
  CompileText("function f() { function g() { return x; } let x = 1; return g(); }", early);
  ASSERT_EQ(early.result, GLECMA_OK);
  EXPECT_TRUE(Has(early.dump, "LoadEnvChecked")) << "a hoisted closure reads before the order shows: " << early.dump;
  Compiled before;
  CompileText("function f() { x; let x = 1; }", before);
  ASSERT_EQ(before.result, GLECMA_OK);
  EXPECT_TRUE(Has(before.dump, "CheckTdz")) << before.dump;
}

TEST(CompileLiterals, TemplateSitesAreNumberedPerUnit) {
  Compiled out;
  CompileText("function f() { return t`a${1}b`; } function g() { return t`c` + t`d`; } t`e`;", out);
  ASSERT_EQ(out.result, GLECMA_OK);
  const GLECMA_Unit ** list = nullptr;
  uint32_t count = 0;
  ASSERT_EQ(glecma_unit_list(out.unit, glecma_allocator_default(), &list, &count), GLECMA_OK);
  ASSERT_EQ(count, 3u);
  EXPECT_EQ(list[0]->site_count, 1u);
  uint32_t total = 0;
  for (uint32_t i = 1; i < count; i++) {
    total += list[i]->site_count;
  }
  EXPECT_EQ(total, 3u);
  free(list);
}

TEST(CompileEntry, AFeatureTheBuildLacksIsRefusedBeforeAnyWork) {
  Parsed p = Parse("var x = 1;");
  ASSERT_EQ(p.result, GLECMA_OK);
  GLECMA_FeatureSet features = GLECMA_FEATURE_SET_INIT;
  ASSERT_EQ(glecma_feature_set_add(&features, "decorators"), GLECMA_OK);
  // An allocator that counts proves nothing was compiled: it is never asked for memory.
  struct Count {
    size_t calls = 0;
  } count;
  GLECMA_Allocator a = {};
  a.ctx = &count;
  a.malloc_fn = [](void * ctx, size_t size) -> void * { static_cast<Count *>(ctx)->calls++; return malloc(size); };
  a.calloc_fn = [](void * ctx, size_t n, size_t size) -> void * { static_cast<Count *>(ctx)->calls++; return calloc(n, size); };
  a.realloc_fn = [](void * ctx, void * ptr, size_t size) -> void * { static_cast<Count *>(ctx)->calls++; return realloc(ptr, size); };
  a.free_fn = [](void *, void * ptr) { free(ptr); };
  GLECMA_Failure failure = {};
  failure.size = sizeof(failure);
  GLECMA_Unit * unit = nullptr;
  GLECMA_Result r = glecma_test_compile_eager(p.tree, &a, &features, nullptr, &failure, &unit);
  EXPECT_EQ(count.calls, 0u);
  EXPECT_EQ(r, GLECMA_ERR_UNSUPPORTED);
  EXPECT_EQ(unit, nullptr);
  EXPECT_STREQ(failure.feature, "decorators");
}

TEST(CompileEntry, TheUnitHeaderRecordsTheFeatureSet) {
  Parsed p = Parse("var x = 1;");
  ASSERT_EQ(p.result, GLECMA_OK);
  GLECMA_FeatureSet empty = GLECMA_FEATURE_SET_INIT;
  GLECMA_Unit * unit = nullptr;
  GLECMA_Failure failure = {};
  failure.size = sizeof(failure);
  ASSERT_EQ(glecma_test_compile_eager(p.tree, nullptr, &empty, nullptr, &failure, &unit), GLECMA_OK);
  EXPECT_EQ(unit->features.count, 0u);
  glecma_unit_release(unit);
}

namespace {

std::string Nested(unsigned depth) {
  std::string s = "var x = ";
  for (unsigned i = 0; i < depth; i++) {
    s += "[";
  }
  s += "1";
  for (unsigned i = 0; i < depth; i++) {
    s += "]";
  }
  return s + ";";
}

// The smallest native_stack_bytes (to a granule) at which a program of `depth` compiles.
uint64_t SmallestStack(const Parsed & p) {
  uint64_t lo = 1024, hi = uint64_t(1) << 30;
  while (hi - lo > 64) {
    uint64_t mid = lo + (hi - lo) / 2;
    GLECMA_Limits limits = GLECMA_LIMITS_INIT;
    limits.native_stack_bytes = mid;
    GLECMA_Failure failure = {};
    failure.size = sizeof(failure);
    GLECMA_Unit * unit = nullptr;
    GLECMA_Result r = glecma_test_compile_eager(p.tree, nullptr, nullptr, &limits, &failure, &unit);
    glecma_unit_release(unit);
    if (r == GLECMA_OK) {
      hi = mid;
    } else {
      EXPECT_EQ(r, GLECMA_ERR_LIMIT);
      lo = mid;
    }
  }
  return hi;
}

} // namespace

TEST(CompileEntry, TheRecursionIsBoundedByNativeStackBytesAtTheBoundAndOneLevelPast) {
  GLECMA_Limits parse_limits = GLECMA_LIMITS_INIT;
  parse_limits.nesting = 100000;
  parse_limits.native_stack_bytes = uint64_t(256) << 20;
  parse_limits.nodes = uint64_t(1) << 30;
  Parsed shallow = Parse(Nested(200), false, 0, &parse_limits);
  Parsed deep = Parse(Nested(201), false, 0, &parse_limits);
  // The parse runs on this thread, whose stack is 2 MiB on Windows: 600 levels fit it.
  Parsed deeper = Parse(Nested(600), false, 0, &parse_limits);
  ASSERT_EQ(shallow.result, GLECMA_OK);
  ASSERT_EQ(deep.result, GLECMA_OK);
  ASSERT_EQ(deeper.result, GLECMA_OK);
  uint64_t at = SmallestStack(shallow);
  uint64_t past = SmallestStack(deep);
  uint64_t far = SmallestStack(deeper);
  EXPECT_GT(past, at) << "one more level needs more stack";
  // At the bound it compiles; one level past it, the same limit refuses, naming the field.
  GLECMA_Limits limits = GLECMA_LIMITS_INIT;
  limits.native_stack_bytes = at;
  GLECMA_Failure failure = {};
  failure.size = sizeof(failure);
  GLECMA_Unit * unit = nullptr;
  ASSERT_EQ(glecma_test_compile_eager(shallow.tree, nullptr, nullptr, &limits, &failure, &unit), GLECMA_OK);
  glecma_unit_release(unit);
  unit = nullptr;
  limits.native_stack_bytes = past - 128;
  GLECMA_Result r = glecma_test_compile_eager(deep.tree, nullptr, nullptr, &limits, &failure, &unit);
  EXPECT_EQ(r, GLECMA_ERR_LIMIT);
  EXPECT_EQ(unit, nullptr);
  ASSERT_NE(failure.limit, nullptr);
  EXPECT_STREQ(failure.limit, "native_stack_bytes");
  double per_level = double(far - at) / 400.0;
  printf("compile stack: %.1f bytes per level of array nesting (bound %llu at 200 levels, %llu at 600)\n", per_level,
      (unsigned long long)at, (unsigned long long)far);
  EXPECT_GT(per_level, 0.0);
}

// ModuleRequestsEqual (clause 16.2.1.3): two requests are one when they ask for the same specifier with the same
// attributes, in whatever order they are written.
TEST(CompileModule, RequestsAreTheSameWhateverTheOrderOfTheirAttributes) {
  std::string source = "import x from 'm' with {a: '1', b: '2'}; import y from 'm' with {b: '2', a: '1'};"
      "import z from 'm' with {a: '2', b: '2'}; import w from 'm' with {a: '1'};";
  // More modules and names than any table starts with.
  for (int i = 0; i < 70; i++) {
    const std::string n = std::to_string(i);
    source += "import v" + n + " from 'module" + n + "' with {k" + n + ": 'v'}; import u" + n + " from 'module" + n + "' with {k" + n + ": 'v'};";
  }
  Parsed p = ParseModule(source);
  ASSERT_EQ(p.result, GLECMA_OK);
  GLECMA_Unit * unit = nullptr;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_test_compile(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK)
      << (failure.message ? failure.message : "");
  EXPECT_EQ(unit->module_request_count, 3u + 70u);
  EXPECT_EQ(unit->module_entry_count, 4u + 140u);
  // The two orders are the first request, the other values the second, the one attribute the third.
  EXPECT_EQ(unit->module_entries[0].request, unit->module_entries[1].request);
  EXPECT_NE(unit->module_entries[0].request, unit->module_entries[2].request);
  EXPECT_NE(unit->module_entries[0].request, unit->module_entries[3].request);
  for (uint32_t i = 0; i < 70; i++) {
    EXPECT_EQ(unit->module_entries[4 + 2 * i].request, 3u + i);
    EXPECT_EQ(unit->module_entries[5 + 2 * i].request, 3u + i);
  }
  glecma_unit_release(unit);
}

// Each form of `export default` binds the name of its declaration, or *default* (clause 16.2.3).
TEST(CompileModule, ADefaultExportBindsItsDeclarationsName) {
  const struct {
    const char * source;
    const char * local;
  } rows[] = {
      {"export default function f() {}", "f"}, {"export default class C {}", "C"}, {"export default function () {}", "*default*"},
      {"export default class {}", "*default*"}, {"export default (class {});", "*default*"}, {"export default (function () {});", "*default*"},
      {"export default () => 1;", "*default*"}, {"export default async function () {}", "*default*"}, {"export default function* g() {}", "g"},
      {"export default (function named() {});", "*default*"}, {"export default 1 + 2;", "*default*"},
  };
  for (const auto & row : rows) {
    Parsed p = ParseModule(row.source);
    ASSERT_EQ(p.result, GLECMA_OK) << row.source;
    GLECMA_Unit * unit = nullptr;
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_test_compile_eager(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK)
        << row.source << ": " << (failure.message ? failure.message : "");
    ASSERT_EQ(unit->module_entry_count, 1u) << row.source;
    const GLECMA_ModuleEntry & e = unit->module_entries[0];
    ASSERT_NE(e.local, GLECMA_NO_INDEX) << row.source;
    std::string local;
    for (uint32_t i = 0; i < unit->names[e.local].length; i++) {
      local += static_cast<char>(unit->names[e.local].units[i]);
    }
    EXPECT_EQ(local, row.local) << row.source;
    glecma_unit_release(unit);
  }
}

// A module whose own code awaits is compiled as an async function's body (clause 16.2.1.6).
TEST(CompileModule, OnlyTheModulesOwnAwaitMakesItAsync) {
  const struct {
    const char * source;
    bool async;
  } rows[] = {
      {"await 1;", true}, {"for await (const x of y) {}", true}, {"if (a) { b(await c); }", true}, {"export const d = [await e];", true},
      {"async function f() { await 1; for await (const x of y) {} }", false}, {"(async () => { await 1; });", false}, {"for (const x of y) {}", false},
  };
  for (const auto & row : rows) {
    Parsed p = ParseModule(row.source);
    ASSERT_EQ(p.result, GLECMA_OK) << row.source;
    GLECMA_Unit * unit = nullptr;
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_test_compile(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK) << row.source;
    EXPECT_EQ((unit->flags & GLECMA_UNIT_ASYNC) != 0, row.async) << row.source;
    glecma_unit_release(unit);
  }
}

TEST(CompileModule, TheDumpShowsTheRecordAndTheConstants) {
  Parsed p = ParseModule("import a, * as b from 'm' with {k: 'v'}; export * from 'n'; export * as c from 'n'; export {d} from 'o'; export {a};"
      " var e = 1.5 + 0n; e`cooked${1}\\unicode`;");
  ASSERT_EQ(p.result, GLECMA_OK);
  GLECMA_Unit * unit = nullptr;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_test_compile_eager(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK);
  char * text = nullptr;
  size_t size = 0;
  ASSERT_EQ(glecma_unit_dump(unit, glecma_allocator_default(), &text, &size), GLECMA_OK);
  const std::string dump(text, size);
  free(text);
  for (const char * want : {" module ", "\nmodule\n  request 0 n", "=n", "\n  import request 0 name n", "\n  import-namespace request 0 local n",
           "\n  export-star request 1\n", "\n  export-namespace request 1 name n", "\n  export-from request 2 name n", "\n  export-from request 0 name n",
           "bigint 0x0", "number 0x3ff8000000000000"}) {
    EXPECT_TRUE(Has(dump, want)) << want << "\n" << dump;
  }
  // The template's strings, cooked and undefined, are read back from the serialized unit.
  uint8_t * bytes = nullptr;
  ASSERT_EQ(glecma_unit_serialize(unit, GLECMA_SERIAL_CACHE, nullptr, &bytes, &size, &failure), GLECMA_OK);
  GLECMA_Unit * loaded = nullptr;
  GLECMA_VerifyError verify;
  ASSERT_EQ(glecma_unit_deserialize(bytes, size, GLECMA_ORIGIN_COMPILER, nullptr, nullptr, &loaded, &verify, &failure), GLECMA_OK)
      << (failure.message ? failure.message : "");
  char * again = nullptr;
  size_t again_size = 0;
  ASSERT_EQ(glecma_unit_dump(loaded, glecma_allocator_default(), &again, &again_size), GLECMA_OK);
  EXPECT_EQ(std::string(again, again_size), dump);
  free(again);
  free(bytes);
  glecma_unit_release(loaded);
  glecma_unit_release(unit);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
