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
 * The built-in mode of the compiler: what the dialect lowers to, what its units carry, and that a source that is
 * not the image's cannot spell an intrinsic.
 */

#include "compile/compile.h"
#include "../compile_mode.h"
#include "unit/unit.h"

#include "../parse_test_support.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <string>
#include <vector>

using glecma_test::Parse;
using glecma_test::Parsed;

namespace {

struct Built {
  GLECMA_Result result = GLECMA_OK;
  GLECMA_Failure failure = {};
  GLECMA_Unit * unit = nullptr;
  std::string dump;
  ~Built() { glecma_unit_release(unit); }
};

void Build(const std::string & source, Built & out) {
  Parsed p = Parse(source, false, GLECMA_PARSE_INTERNAL_BUILTIN);
  ASSERT_EQ(p.result, GLECMA_OK) << source;
  out.failure.size = sizeof(out.failure);
  out.result = glecma_compile_builtin(p.tree, nullptr, nullptr, &out.failure, &out.unit);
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

}  // namespace

TEST(BuiltinCompile, EachIntrinsicLowersToItsInstruction) {
  struct Case {
    const char * call;
    const char * op;
  } cases[] = {
      {"%ToObject(a)", "IntrinsicToObject"},
      {"%TypeOf(a)", "IntrinsicTypeOf"},
      {"%IsArray(a)", "IntrinsicIsArray"},
      {"%ToLength(a)", "IntrinsicToLength"},
      {"%ToPropertyKey(a)", "IntrinsicToPropertyKey"},
      {"%ToPrimitive(a, 1)", "IntrinsicToPrimitive"},
      {"%GetMethod(a, b)", "IntrinsicGetMethod"},
      {"%CreateDataPropertyOrThrow(a, b, c)", "IntrinsicCreateDataPropertyOrThrow"},
      {"%DefinePropertyOrThrow(a, b, c, 7)", "IntrinsicDefinePropertyOrThrow"},
      {"%DeletePropertyOrThrow(a, b)", "IntrinsicDeletePropertyOrThrow"},
      {"%HasProperty(a, b)", "IntrinsicHasProperty"},
      {"%OwnKeys(a)", "IntrinsicOwnKeys"},
      {"%HasBrand(a, 1)", "IntrinsicHasBrand"},
      {"%GetSlot(a, 1, 0)", "IntrinsicGetSlot"},
      {"%SetSlot(a, 1, 0, b)", "IntrinsicSetSlot"},
      {"%Call(a, b, c, d)", "IntrinsicCall"},
      {"%Call(a, b)", "IntrinsicCall"},
      {"%Construct(a, b, c)", "IntrinsicConstruct"},
      {"%TailCall(a, b, c)", "IntrinsicTailCall"},
      {"%Get(\"%Object.prototype%\")", "IntrinsicGet"},
      {"%CurrentRealm()", "IntrinsicCurrentRealm"},
      {"%FunctionRealm(a)", "IntrinsicFunctionRealm"},
      {"%ResumeGenerator(a, 0, b)", "IntrinsicResumeGenerator"},
      {"%EnqueueJob(a, b, c)", "IntrinsicEnqueueJob"},
      {"%CallHook(2, a)", "IntrinsicCallHook"},
      {"%Throw(\"NOT_CALLABLE\")", "IntrinsicThrow"},
      {"%CallHostOperation(0, a, b)", "CallHostOperation"},
      {"%string_concat(a, b)", "KernelCall"},
      {"typeof a", "IntrinsicTypeOf"}, // the dialect's typeof is the edition's Type(v), not the operator of a program
  };
  for (const auto & c : cases) {
    Built b;
    Build(std::string("\"use strict\"; function _f(a, b, c, d) { return ") + c.call + "; }", b);
    ASSERT_EQ(b.result, GLECMA_OK) << c.call << ": " << (b.failure.message ? b.failure.message : "");
    EXPECT_TRUE(Has(b.dump, c.op)) << c.call << "\n" << b.dump;
  }
}

TEST(BuiltinCompile, ARoutineIsPrivilegedWithAVisibilityAndNoLocation) {
  Built b;
  Build("\"use strict\"; function Visible(a) { return %ToObject(a); } function _hidden(a) { return %ToLength(a); }", b);
  ASSERT_EQ(b.result, GLECMA_OK) << (b.failure.message ? b.failure.message : "");
  const GLECMA_Unit ** list = nullptr;
  uint32_t count = 0;
  ASSERT_EQ(glecma_unit_list(b.unit, glecma_allocator_default(), &list, &count), GLECMA_OK);
  ASSERT_EQ(count, 3u);
  for (uint32_t i = 0; i < count; i++) {
    EXPECT_EQ(list[i]->privileged, 1u) << i;
    // The table's one entry, of no kind: there is no location to break on.
    ASSERT_EQ(list[i]->position_count, 1u) << i;
    EXPECT_EQ(list[i]->positions[0].kind, static_cast<uint32_t>(GLECMA_LOCATION_NONE)) << i;
    EXPECT_EQ(list[i]->positions[0].source_offset, 0u) << i;
  }
  EXPECT_EQ(list[0]->visibility, static_cast<uint32_t>(GLECMA_VISIBILITY_PRIVATE_HELPER));
  EXPECT_EQ(list[1]->visibility, static_cast<uint32_t>(GLECMA_VISIBILITY_PUBLIC_BUILTIN));
  EXPECT_EQ(list[2]->visibility, static_cast<uint32_t>(GLECMA_VISIBILITY_PRIVATE_HELPER));
  free(list);
}

TEST(BuiltinCompile, TheDialectRefusesWhatARoutineHasNoFrameFor) {
  const char * refused[] = {
      "function f() { return x; }",                                  // a global
      "function f() { return function () {}; }",                     // a closure
      "function f(a) { return () => a; }",                           // an arrow
      "function f() { return %NoSuchIntrinsic(1); }",                // a name that is neither
      "function f(a) { return %ToObject(a, a); }",                   // the wrong argument count
      "function f(a) { return %ToPrimitive(a, a); }",                // an id that is not an id
      "function f(a) { return %Get(\"%No.such%\"); }",              // an intrinsic not in the list
      "function f(a) { return %Throw(\"NO_SUCH_ERROR\"); }",        // an error not in the list
      "function f(a) { return %Call(...a); }",                       // a spread
      "function f() { return %ToObject; }",                          // an intrinsic name that is not called
      "function f(a) { return a + %ToObject; }",
      "function f(a) { return %ToObject.length; }",
      "function f(a) { return new %ToObject(a); }",
      "function f(a) { %ToObject = a; }",
      "function f(a) { %ToObject++; }",
      "function f(a) { [%ToObject] = a; }",
      "function f(a) { return %ToObject`x`; }",
      "function f(a) { return %GetSlot(a, 700, 0); }",               // an id past the instruction's range
      "function f(a) { return %HasBrand(a, -1); }",
      "function f(a) { return %ToPrimitive(a, 9); }",
      "function f(a) { return typeof %ToObject; }",
      "function f(a) { return delete %ToObject; }",
  };
  for (const char * source : refused) {
    const std::string text = std::string("\"use strict\"; ") + source;
    // What the dialect's grammar already refuses is a parse error, and never reaches the compiler.
    Parsed p = Parse(text, false, GLECMA_PARSE_INTERNAL_BUILTIN);
    if (p.result != GLECMA_OK) {
      EXPECT_EQ(p.result, GLECMA_ERR_SYNTAX) << source;
      continue;
    }
    Built b;
    Build(text, b);
    EXPECT_NE(b.result, GLECMA_OK) << source;
    EXPECT_NE(b.result, GLECMA_ERR_INTERNAL) << source; // a refusal of the source, not a fault of the compiler
  }
}

TEST(BuiltinCompile, ASourceThatIsNotTheImagesCannotSpellAnIntrinsic) {
  // The tokenizer reads `%Name` as one token only in the built-in mode: in a script it is a remainder operator.
  const char * sources[] = {"%ToObject(1)", "var a = %ToObject(1);", "function f(a) { return %ToLength(a); }"};
  for (const char * source : sources) {
    Parsed p = Parse(source);
    EXPECT_NE(p.result, GLECMA_OK) << source;
    Parsed q = Parse(source, true);
    EXPECT_NE(q.result, GLECMA_OK) << source;
  }
  // A tree of the built-in mode is not one the ordinary compiler lowers: the intrinsic is refused there.
  Parsed p = Parse("\"use strict\"; function f(a) { return %ToObject(a); }", false, GLECMA_PARSE_INTERNAL_BUILTIN);
  ASSERT_EQ(p.result, GLECMA_OK);
  GLECMA_Unit * unit = nullptr;
  GLECMA_Failure failure = {};
  failure.size = sizeof(failure);
  EXPECT_NE(glecma_test_compile_eager(p.tree, nullptr, nullptr, nullptr, &failure, &unit), GLECMA_OK);
  EXPECT_EQ(unit, nullptr);
}

TEST(BuiltinCompile, AKernelCallLowersWithItsStatusSlot) {
  Built b;
  Build("\"use strict\"; function _f(a, b) { return %string_concat(a, b); }", b);
  ASSERT_EQ(b.result, GLECMA_OK) << (b.failure.message ? b.failure.message : "");
  EXPECT_TRUE(Has(b.dump, "KernelCall"));
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
