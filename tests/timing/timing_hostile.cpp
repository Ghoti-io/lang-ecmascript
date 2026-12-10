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

// The wall-clock half of the hostile-input sweeps: doubling an input must
// double the time a parse takes, and the depth of a nest must not change the
// cost per level (the cover grammars aside, whose cost per byte may grow with
// the depth and no faster), each within the factor `hostile_sweeps.h` states.
// These are ratios of wall-clock times, and a loaded host can push one past
// its factor with no defect present, so they run in `make test-timing`, meant
// for a quiet host, and never in `make test`, whose hostile suite asserts the
// memory half of the same sweeps (counted exactly, the same under any load).
// Planted defects 134 and 135 make a parse quadratic and fail this gate.

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "../hostile_sweeps.h"
#include "../test_deadline.h"

using namespace glecma_hostile;

TEST(HostileTiming, DoublingTheInputKeepsTimeLinear) {
  glecma_test::Deadline deadline(std::chrono::seconds(Slow() ? 1500 : 300), "the doubling sweeps did not finish");
  double worst_time = 0, worst_memory = 0;
  const std::vector<Family> families = Families();
  for (const Family & family : families) {
    Sweep(family, Check::Time, &worst_time, &worst_memory);
  }
  if (Verbose()) {
    std::printf("worst over %zu families: time x%.2f (limit %.1f)\n", families.size(), worst_time, kTimeFactor);
  }
}

TEST(HostileTiming, DoublingTheDepthWithinTheCapKeepsTheCostPerLevelFlatOrLinearForTheCoverGrammars) {
  glecma_test::Deadline deadline(std::chrono::seconds(Slow() ? 600 : 120), "the depth sweeps did not finish");
  const size_t levels = Slow() ? 2048 : 16384;
  const Shape shapes[] = {
    {"parenthesis", false, [](size_t d, size_t r) { return Repeat(Nest("(", "x", ")", d) + ";\n", r); }},
    {"arrow-candidate", true, [](size_t d, size_t r) { return Repeat(Nest("(a, b = ", "x", ", c) => 0", d) + ";\n", r); }},
    {"arrow-body", false, [](size_t d, size_t r) { return Repeat(Nest("a => ", "x", "", d) + ";\n", r); }},
    {"async-arrow-candidate", true, [](size_t d, size_t r) { return Repeat(Nest("async (a = ", "x", ") => 0", d) + ";\n", r); }},
    {"array", false, [](size_t d, size_t r) { return Repeat(Nest("[", "x", "]", d) + ";\n", r); }},
    {"array-pattern", true, [](size_t d, size_t r) { return Repeat(Nest("[", "x", "]", d) + " = y;\n", r); }},
    {"object-pattern", true, [](size_t d, size_t r) { return Repeat(Nest("[{a: ", "x", "}]", d) + " = y;\n", r); }},
    {"call", false, [](size_t d, size_t r) { return Repeat(Nest("f(", "x", ")", d) + ";\n", r); }},
    {"template", false, [](size_t d, size_t r) { return Repeat(Nest("`${", "x", "}`", d) + ";\n", r); }},
    {"function", false, [](size_t d, size_t r) { return Repeat("{" + Nest("function f() {", "", "}", d) + "}\n", r); }},
    {"class", false, [](size_t d, size_t r) { return Repeat("{" + Nest("class A { m() {", "", "}}", d / 2) + "}\n", r); }},
    {"block-scopes", false, [](size_t d, size_t r) { return Repeat("{" + Nest("{ let a; ", "", "}", d) + "}\n", r); }},
  };
  for (const Shape & shape : shapes) {
    // The deepest nest the default limits accept, found by bisection.
    size_t low = 6, high = 1024;
    while (low + 1 < high) {
      const size_t middle = (low + high) / 2;
      const std::string text = shape.make(middle, 1);
      GLECMA_Source * source = nullptr;
      ASSERT_EQ(glecma_source_create_utf8(text.data(), text.size(), nullptr, nullptr, nullptr, &source), GLECMA_OK);
      GLECMA_Tree * tree = nullptr;
      GLECMA_Result r = glecma_parse(source, nullptr, nullptr, nullptr, &tree);
      (r == GLECMA_OK ? low : high) = middle;
      glecma_tree_destroy(tree);
      glecma_source_release(source);
    }
    std::vector<size_t> depths = {6, 12, 25, 50};
    depths.push_back(low);
    std::vector<double> per_byte;
    for (size_t depth : depths) {
      const std::string text = shape.make(depth, std::max<size_t>(levels / depth, 1));
      double best = 1e300;
      for (int r = 0; r < 3; r++) {
        GLECMA_Source * source = nullptr;
        ASSERT_EQ(glecma_source_create_utf8(text.data(), text.size(), nullptr, nullptr, nullptr, &source), GLECMA_OK);
        GLECMA_Failure failure = GLECMA_FAILURE_INIT;
        GLECMA_Tree * tree = nullptr;
        const double begin = Now();
        GLECMA_Result result = glecma_parse(source, nullptr, nullptr, &failure, &tree);
        const double end = Now();
        ASSERT_EQ(result, GLECMA_OK) << shape.name << " at depth " << depth << ": "
                                     << (failure.message != nullptr ? failure.message : "?") << " at "
                                     << failure.location.offset;
        glecma_tree_destroy(tree);
        glecma_source_release(source);
        best = std::min(best, end - begin);
      }
      per_byte.push_back(best / static_cast<double>(text.size()));
    }
    const double growth = per_byte.back() / per_byte.front();
    const double depth_growth = static_cast<double>(depths.back()) / static_cast<double>(depths.front());
    // The cost per byte divided by the depth, at the deepest over the shallowest: 1 when the cost per
    // byte is proportional to the depth, and more when it is worse than that.
    const double beyond_linear = growth / depth_growth;
    if (Verbose()) {
      std::printf("depth %-22s deepest %3zu: cost per byte x%.2f of the depth-6 cost (depth x%.1f)%s\n", shape.name,
          depths.back(), growth, depth_growth, shape.cover ? "  [cover grammar]" : "");
    }
    if (shape.cover) {
      EXPECT_LE(beyond_linear, kTimeFactor) << shape.name << ": the cost per byte grew faster than the depth";
    } else {
      EXPECT_LE(growth, kTimeFactor) << shape.name << ": the cost per byte grew with the depth of the nest";
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
