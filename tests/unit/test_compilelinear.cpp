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
// What the compiler produces grows in proportion to the source: for each family of programs a repeated unit of source
// is compiled at N, 2N and 4N repetitions (eager, so every function is compiled), and the size of the serialized
// unit and the number of allocations the compile made, both counted exactly and never timed, must grow by no more
// than a factor of 2.5 (a quadratic family grows by 4, and an operand that widens once costs the 0.25) when the source doubles, from 2048 repetitions on (below that a table or an operand width steps up once, which is a constant and not
// growth: a switch of 1,300 cases costs twice the allocations per case that one of 1,200 does, and stays there). A compile that was quadratic in some shape (a jump table built by
// scanning, a constant pool searched linearly and rebuilt, a handler table copied per entry) doubles its figure
// growth to four, and is found here by name of the family. The wall-clock half is the timing suites'.

#include "compile/compile.h"
#include "../compile_mode.h"

#include "../parse_test_support.h"
#include "../test_helpers.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using glecma_test::Parse;
using glecma_test::Parsed;

namespace {

struct Family {
  const char * name;
  std::string (*make)(size_t n);
};

std::string Repeat(size_t n, const std::string & unit) {
  std::string out;
  out.reserve(n * unit.size());
  for (size_t i = 0; i < n; i++) {
    out += unit;
  }
  return out;
}

std::string Numbered(size_t n, const char * pre, const char * post) {
  std::string out;
  for (size_t i = 0; i < n; i++) {
    out += pre + std::to_string(i) + post;
  }
  return out;
}

const Family kFamilies[] = {
    {"statements", [](size_t n) { return Repeat(n, "x = x + 1; y = x * 2;\n"); }},
    {"declarations", [](size_t n) { return Numbered(n, "var v", " = 1; let l"); }},  // fixed up below
    {"functions", [](size_t n) { return Numbered(n, "function f", "(a, b) { return a + b; }\n"); }},
    {"nested-closures-in-sequence", [](size_t n) { return Numbered(n, "(function () { var q = ", "; return function () { return q; }; });\n"); }},
    {"long-expression", [](size_t n) { return "var s = 0" + Repeat(n, " + s") + ";"; }},
    {"object-literal", [](size_t n) { return "var o = {" + Numbered(n, "k", ": 1, ") + "};"; }},
    {"array-literal", [](size_t n) { return "var a = [" + Repeat(n, "1, 'x', ") + "];"; }},
    {"if-else-chain", [](size_t n) { return "var r; if (0) r = 0;" + Numbered(n, "else if (x == ", ") r = 1;\n"); }},
    {"switch", [](size_t n) { return "switch (x) {" + Numbered(n, "case ", ": y = 1; break;\n") + "}"; }},
    {"try-catch-in-sequence", [](size_t n) { return Repeat(n, "try { a(); } catch (e) { b(e); } finally { c(); }\n"); }},
    {"loops-in-sequence", [](size_t n) { return Repeat(n, "for (var i = 0; i < 3; i++) { if (i) continue; else break; }\n"); }},
    {"labels", [](size_t n) { return Numbered(n, "L", ": for (;;) { break L"); }},  // fixed up below
    {"template", [](size_t n) { return "var t = `" + Repeat(n, "a${x}b") + "`;"; }},
    {"destructuring", [](size_t n) { return "var {" + Numbered(n, "p", ", ") + "...r} = o;"; }},
    {"class-members", [](size_t n) { return "class K {" + Numbered(n, "m", "() { return 1; }\n") + "}"; }},
    {"private-names", [](size_t n) { return "class K {" + Numbered(n, "#p", " = 1;\n") + "}"; }},
    {"parameters", [](size_t n) { return "function f(" + Numbered(n, "p", ", ") + "z) { return z; }"; }},
    {"arguments-to-a-call", [](size_t n) { return "f(" + Repeat(n, "1, ") + "2);"; }},
    {"closure-captures", [](size_t n) { return "function f() {" + Numbered(n, "var c", " = 1;\n") + "return function () { return [" + Numbered(n, "c", ", ") + "0]; }; }"; }},
    {"string-literals", [](size_t n) { return "var s = [" + Numbered(n, "'str", "', ") + "];"; }},
};

struct Measure {
  size_t bytes = 0;
  size_t allocations = 0;
};

bool MeasureOf(const std::string & source, Measure * out) {
  Parsed p = Parse(source, false);
  if (p.result != GLECMA_OK) {
    ADD_FAILURE() << "the program does not parse: " << source.substr(0, 120);
    return false;
  }
  glecma_test::CountingAllocator counting;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Unit * unit = nullptr;
  GLECMA_Result r = glecma_test_compile_eager(p.tree, counting.get(), nullptr, nullptr, &failure, &unit);
  if (r != GLECMA_OK) {
    ADD_FAILURE() << "the compile ended " << r << ": " << (failure.message ? failure.message : "");
    return false;
  }
  out->allocations = counting.calls();
  uint8_t * bytes = nullptr;
  size_t size = 0;
  EXPECT_EQ(glecma_unit_serialize(unit, GLECMA_SERIAL_CACHE, nullptr, &bytes, &size, &failure), GLECMA_OK);
  out->bytes = size;
  glecma_allocator_default()->free_fn(glecma_allocator_default()->ctx, bytes);
  glecma_unit_release(unit);
  EXPECT_EQ(counting.live(), 0u);
  return true;
}

}  // namespace

TEST(CompileLinear, DoublingTheSourceNoMoreThanDoublesWhatTheCompilerMakes) {
  const double kFactor = 2.5;
  for (const Family & f : kFamilies) {
    std::string name = f.name;
    // A nest of operators or of else-ifs is bounded by the compiler's native stack, which is a limit and not growth:
    // those two families are measured below it.
    size_t base = name == "if-else-chain" ? 16 : name == "long-expression" ? 256 : 2048;
    size_t top = name == "if-else-chain" ? 128 : name == "long-expression" ? 1024 : base * 4;
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
    // A sanitizer's frames are several times larger, so the same stack holds a shallower nest.
    if (name == "if-else-chain" || name == "long-expression") {
      top /= 2;
    }
#endif
    Measure last;
    bool have = false;
    for (size_t n = base; n <= top; n *= 2) {
      std::string source = f.make(n);
      if (name == "declarations") {
        source = Numbered(n, "var v", " = 1;\n");
      } else if (name == "labels") {
        source.clear();
        for (size_t i = 0; i < n; i++) {
          source += "L" + std::to_string(i) + ": for (;;) { break L" + std::to_string(i) + "; }\n";
        }
      }
      Measure m;
      if (!MeasureOf(source, &m)) {
        FAIL() << name << " at " << n;
      }
      if (have) {
        double grown_bytes = double(m.bytes) / double(last.bytes);
        double grown_calls = double(m.allocations) / double(last.allocations);
        EXPECT_LT(grown_bytes, kFactor) << name << ": serialized bytes " << last.bytes << " -> " << m.bytes << " at " << n;
        EXPECT_LT(grown_calls, kFactor) << name << ": allocations " << last.allocations << " -> " << m.allocations << " at " << n;
      }
      last = m;
      have = true;
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
