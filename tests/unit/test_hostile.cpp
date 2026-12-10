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

// Hostile input: what a parse costs in memory as the input grows, and what a
// parse does when memory runs out. Doubling an input must double the memory a
// parse holds, within the factor `hostile_sweeps.h` states (never a power of
// the size); a parse that is refused for a limit must hold memory in
// proportion to the limit and not to the input; every allocation of every goal
// failing in turn must be an out-of-memory result with nothing leaked; and
// parses on separate threads of every goal must agree (meaningful under TSan,
// which `make test-tsan` runs). The wall-clock half of the doubling sweeps,
// time linear in the input and the cost per level flat in the depth of a nest,
// is `make test-timing`'s (tests/timing/timing_hostile.cpp): a ratio of
// wall-clock times moves with the load of the host, and `make test` asserts
// no such ratio.

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include <gtest/gtest.h>

#include <pthread.h>
#include <time.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "../hostile_sweeps.h"
#include "../parse_test_support.h"
#include "../test_deadline.h"
#include "../test_helpers.h"

using namespace glecma_hostile;

// The memory half of the doubling sweeps: memory per byte, counted exactly,
// stays within its factor as the input doubles. The time half, a ratio of
// wall-clock times, is `make test-timing`'s (tests/timing/timing_hostile.cpp).
TEST(Hostile, DoublingTheInputKeepsMemoryLinear) {
  glecma_test::Deadline deadline(std::chrono::seconds(Slow() ? 1500 : 300), "the doubling sweeps did not finish");
  double worst_time = 0, worst_memory = 0;
  const std::vector<Family> families = Families();
  for (const Family & family : families) {
    Sweep(family, Check::Memory, &worst_time, &worst_memory);
  }
  if (Verbose()) {
    std::printf("worst over %zu families: memory x%.2f (limit %.1f)\n", families.size(), worst_memory, kMemoryFactor);
  }
}

// ---- Memory held in proportion to the limit, not to the input -----------------------------

TEST(Hostile, AParseRefusedForALimitHoldsMemoryInProportionToTheLimitAndNotTheInput) {
  glecma_test::Deadline deadline(std::chrono::seconds(Slow() ? 600 : 120), "the limit sweeps did not finish");
  struct Case {
    const char * name;
    const char * limit;
    std::function<void(GLECMA_Limits *, uint64_t)> set;
    std::function<std::string(size_t)> make;  // an input that a cap of `cap` refuses, of a size that grows
  };
  const Case cases[] = {
    {"nodes", "nodes", [](GLECMA_Limits * l, uint64_t cap) { l->nodes = cap; },
        [](size_t n) { return Repeat("a;", n); }},
    {"tokens", "tokens", [](GLECMA_Limits * l, uint64_t cap) { l->tokens = cap; },
        [](size_t n) { return Repeat("a;", n); }},
    {"nesting", "nesting", [](GLECMA_Limits * l, uint64_t cap) { l->nesting = cap; },
        [](size_t n) { return Nest("(", "x", ")", n); }},
    {"literal_length", "literal_length", [](GLECMA_Limits * l, uint64_t cap) { l->literal_length = cap; },
        [](size_t n) { return "x = '" + Repeat("s", n) + "';"; }},
  };
  for (const Case & c : cases) {
    // The cap is fixed; the input grows 64 times past it. The memory a refused
    // parse held at its peak must not grow with the input.
    const uint64_t cap = c.limit == std::string("nesting") ? 50 : 4096;
    size_t smallest_peak = 0, largest_peak = 0;
    for (size_t factor : {size_t{4}, size_t{256}}) {
      const std::string text = c.make(static_cast<size_t>(cap) * factor);
      glecma_test::MeteringAllocator meter;
      GLECMA_Source * source = nullptr;
      GLECMA_Limits limits = GLECMA_LIMITS_INIT;
      // The source itself is not capped here (it is the input); the parse's cap is.
      ASSERT_EQ(glecma_source_create_utf8(text.data(), text.size(), nullptr, nullptr, nullptr, &source), GLECMA_OK);
      c.set(&limits, cap);
      GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
      options.limits = &limits;
      GLECMA_Failure failure = GLECMA_FAILURE_INIT;
      GLECMA_Tree * tree = nullptr;
      ASSERT_EQ(glecma_parse(source, &options, meter.get(), &failure, &tree), GLECMA_ERR_LIMIT) << c.name;
      EXPECT_STREQ(failure.limit, c.limit);
      EXPECT_EQ(tree, nullptr);
      EXPECT_EQ(meter.live_bytes(), 0u) << c.name;
      (factor == 4 ? smallest_peak : largest_peak) = meter.peak_bytes();
      glecma_source_release(source);
    }
    // A parse stops where the cap is: the input 64 times larger holds about the same memory (within the
    // slack of a table that has doubled, and four KiB).
    EXPECT_LE(largest_peak, smallest_peak * 2 + 4096) << c.name << ": " << smallest_peak << " then " << largest_peak;
  }
}

// ---- Every allocation of every goal failing in turn --------------------------------------------

namespace {

struct Goal {
  const char * name;
  std::string text;
  uint32_t goal;
  uint32_t context;
  bool eval_context;
  bool valid;  // the program is valid for its goal: the unfailed run must be OK, and otherwise a syntax error
};

// Parses `text` for each way a source is made (UTF-8, UTF-16, a stream read in
// short pieces) through one allocator, and returns the result.
GLECMA_Result ParseWith(const Goal & g, int how, uint32_t internal, glecma_test::CountingAllocator * counting,
    GLECMA_Failure * failure) {
  GLECMA_Source * source = nullptr;
  GLECMA_Result made;
  std::vector<uint16_t> wide;
  GLECMA_Stream * stream = nullptr;
  OneByteReader reader{&g.text, 0};
  if (how == 0) {
    made = glecma_source_create_utf8(g.text.data(), g.text.size(), nullptr, counting->get(), failure, &source);
  } else if (how == 1) {
    for (unsigned char c : g.text) {
      wide.push_back(c);
    }
    made = glecma_source_create_utf16(wide.data(), wide.size(), nullptr, counting->get(), failure, &source);
  } else {
    made = glecma_stream_create_callback(&ReadOneByte, nullptr, &reader, counting->get(), &stream);
    if (made == GLECMA_OK) {
      made = glecma_source_create_stream(stream, GLECMA_ENCODING_UTF8, nullptr, counting->get(), failure, &source);
      glecma_stream_destroy(stream);
    }
  }
  if (made != GLECMA_OK) {
    EXPECT_EQ(source, nullptr);
    return made;
  }
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  options.goal = g.goal;
  options.context = g.context;
  GLECMA_EvalContext eval = GLECMA_EVAL_CONTEXT_INIT;
  GLECMA_PrivateName name;
  static const uint16_t kName[] = {'p'};
  name.units = kName;
  name.length = 1;
  name.reserved = 0;
  if (g.eval_context) {
    eval.flags = GLECMA_CONTEXT_NEW_TARGET | GLECMA_CONTEXT_SUPER_PROPERTY;
    eval.private_names = &name;
    eval.private_name_count = 1;
    options.eval_context = &eval;
  }
  GLECMA_Tree * tree = nullptr;
  GLECMA_Result r = glecma_parse_internal(source, &options, counting->get(), internal, failure, &tree);
  EXPECT_EQ(r == GLECMA_OK, tree != nullptr);
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  return r;
}

}  // namespace

TEST(Hostile, EveryAllocationOfEveryGoalMayFailWithNothingLeaked) {
  glecma_test::Deadline deadline(std::chrono::seconds(Slow() ? 900 : 180), "the allocation sweeps did not finish");
  // A program for each goal, valid, and for each a refused one: failing an
  // allocation before the refusal must still be an out-of-memory result.
  const std::string valid_script =
      "'use strict';\nlet [a, {b = 1, ...c}] = d;\nclass K extends L { static #p = 1; get x() { return this.#p; } static { q; } *m(...r) { for (const s of r) yield s; } }\n"
      "const f = async (u = 1, [v]) => { await u; return `t${v}u`; };\nx = (a, b) => a ? /re+(?<n>x)\\k<n>/giu.test(b) : { y, z: [1, 2], ...w };\n"
      "label: for (var m in n) { if (o) continue label; else break label; }\ntry { p } catch ({ q }) { r } finally { s }\n";
  const std::string valid_module =
      "import d, {a as b, 'c d' as e} from 'm' with {type: 'json'};\nimport * as ns from 'n';\nexport const k = await ns.load(import.meta.url);\n"
      "export {b as f, e as 'g h'};\nexport * as w from 'o';\nexport default class Z extends d { #p = 1; static { this.s = 1; } }\nexport function fn(x) { return x + b; }\n";
  const std::string valid_eval = "new.target; super.x; this.#p; var y = () => new.target; function g() { return arguments; }\n";
  const Goal goals[] = {
    {"script", valid_script, GLECMA_PARSE_SCRIPT, 0, false, true},
    {"script-refused", valid_script + "let a;\n", GLECMA_PARSE_SCRIPT, 0, false, false},
    {"strict-script", "function f(a) { return a + 1; } var x = f(2);\n", GLECMA_PARSE_SCRIPT, GLECMA_CONTEXT_STRICT, false, true},
    {"strict-script-refused", "var x = 010; with (x) {}\n", GLECMA_PARSE_SCRIPT, GLECMA_CONTEXT_STRICT, false, false},
    {"module", valid_module, GLECMA_PARSE_MODULE, 0, false, true},
    {"module-refused", valid_module + "export {nothing};\n", GLECMA_PARSE_MODULE, 0, false, false},
    {"direct-eval", valid_eval, GLECMA_PARSE_DIRECT_EVAL, 0, true, true},
    {"direct-eval-refused", valid_eval + "super();\n", GLECMA_PARSE_DIRECT_EVAL, 0, true, false},
    {"indirect-eval", "var a = 1; function f() { return a; }\n", GLECMA_PARSE_INDIRECT_EVAL, 0, false, true},
    {"indirect-eval-refused", "new.target;\n", GLECMA_PARSE_INDIRECT_EVAL, 0, false, false},
  };
  for (const Goal & g : goals) {
    for (uint32_t internal : {0u, static_cast<uint32_t>(GLECMA_PARSE_INTERNAL_CHECKING)}) {
      for (int how = 0; how < 3; how++) {
        size_t total = 0;
        GLECMA_Result expected;
        {
          glecma_test::CountingAllocator counting;
          GLECMA_Failure failure = GLECMA_FAILURE_INIT;
          expected = ParseWith(g, how, internal, &counting, &failure);
          total = counting.calls();
          EXPECT_EQ(counting.live(), 0u) << g.name;
          EXPECT_EQ(expected, g.valid ? GLECMA_OK : GLECMA_ERR_SYNTAX) << g.name << " " << (failure.message ? failure.message : "");
        }
        ASSERT_GT(total, 4u) << g.name;
        for (size_t i = 0; i < total; i++) {
          glecma_test::CountingAllocator counting;
          counting.fail_at(i);
          GLECMA_Failure failure = GLECMA_FAILURE_INIT;
          GLECMA_Result r = ParseWith(g, how, internal, &counting, &failure);
          EXPECT_EQ(r, GLECMA_ERR_OOM) << g.name << " (source " << how << ", builder " << internal << "), allocation "
                                       << i << " of " << total;
          EXPECT_EQ(counting.live(), 0u) << g.name << " allocation " << i;
        }
        // Past the last allocation nothing fails and the answer is the same.
        glecma_test::CountingAllocator counting;
        counting.fail_at(total);
        GLECMA_Failure failure = GLECMA_FAILURE_INIT;
        EXPECT_EQ(ParseWith(g, how, internal, &counting, &failure), expected) << g.name;
      }
    }
  }
}

TEST(Hostile, EveryAllocationOfADynamicFunctionMayFailWithNothingLeaked) {
  glecma_test::Deadline deadline(std::chrono::seconds(Slow() ? 600 : 120), "the dynamic-function sweep did not finish");
  const struct {
    uint32_t kind;
    const char * parameters;
    const char * body;
  } cases[] = {
    {GLECMA_DYNFN_FUNCTION, "a, b = 1, ...c", "return a + b + c.length;"},
    {GLECMA_DYNFN_GENERATOR, "a", "yield a; yield* [1, 2];"},
    {GLECMA_DYNFN_ASYNC, "{a}, [b]", "await a; return b;"},
    {GLECMA_DYNFN_ASYNC_GENERATOR, "", "for await (const x of y) yield x;"},
    {GLECMA_DYNFN_FUNCTION, "a, a", "'use strict';"},  // refused
  };
  const GLECMA_Result expected_results[] = {GLECMA_OK, GLECMA_OK, GLECMA_OK, GLECMA_OK, GLECMA_ERR_SYNTAX};
  size_t case_index = 0;
  for (const auto & c : cases) {
    const GLECMA_Result want = expected_results[case_index++];
    auto run = [&](glecma_test::CountingAllocator * counting, GLECMA_Failure * failure) {
      GLECMA_Source * parameters = nullptr;
      GLECMA_Source * body = nullptr;
      GLECMA_Result r = glecma_source_create_utf8(c.parameters, std::strlen(c.parameters), nullptr, counting->get(), failure, &parameters);
      if (r == GLECMA_OK) {
        r = glecma_source_create_utf8(c.body, std::strlen(c.body), nullptr, counting->get(), failure, &body);
      }
      if (r == GLECMA_OK) {
        GLECMA_DynamicFunction function = GLECMA_DYNAMIC_FUNCTION_INIT;
        function.kind = c.kind;
        function.parameters = parameters;
        function.body = body;
        GLECMA_Tree * tree = nullptr;
        r = glecma_parse_dynamic_function(&function, nullptr, counting->get(), failure, &tree);
        EXPECT_EQ(r == GLECMA_OK, tree != nullptr);
        glecma_tree_destroy(tree);
      }
      glecma_source_release(parameters);
      glecma_source_release(body);
      return r;
    };
    size_t total = 0;
    GLECMA_Result expected;
    {
      glecma_test::CountingAllocator counting;
      GLECMA_Failure failure = GLECMA_FAILURE_INIT;
      expected = run(&counting, &failure);
      EXPECT_EQ(expected, want) << c.parameters << " | " << c.body;
      total = counting.calls();
      EXPECT_EQ(counting.live(), 0u);
    }
    ASSERT_GT(total, 4u);
    for (size_t i = 0; i < total; i++) {
      glecma_test::CountingAllocator counting;
      counting.fail_at(i);
      GLECMA_Failure failure = GLECMA_FAILURE_INIT;
      EXPECT_EQ(run(&counting, &failure), GLECMA_ERR_OOM) << c.parameters << " | " << c.body << " allocation " << i;
      EXPECT_EQ(counting.live(), 0u) << i;
    }
    glecma_test::CountingAllocator counting;
    counting.fail_at(total);
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    EXPECT_EQ(run(&counting, &failure), expected);
  }
}

// ---- Parses on separate threads ------------------------------------------------------------------

TEST(Hostile, ParsesOfEveryGoalOnSeparateThreadsOfSharedSourcesAgree) {
  glecma_test::Deadline deadline(std::chrono::seconds(Slow() ? 600 : 120), "the threaded parses did not finish");
  const std::string script = "class A { #p = 1; m() { return this.#p; } } let [a, b] = [1, 2]; x = (a, b) => a + b; `t${a}`;\n";
  const std::string module = "import a from 'm'; export const b = await a; export default class {}\n";
  GLECMA_Source * script_source = nullptr;
  GLECMA_Source * module_source = nullptr;
  ASSERT_EQ(glecma_source_create_utf8(script.data(), script.size(), nullptr, nullptr, nullptr, &script_source), GLECMA_OK);
  ASSERT_EQ(glecma_source_create_utf8(module.data(), module.size(), nullptr, nullptr, nullptr, &module_source), GLECMA_OK);
  // The options and limits are shared and only read.
  GLECMA_Limits limits = GLECMA_LIMITS_INIT;
  GLECMA_ParseOptions script_options = GLECMA_PARSE_OPTIONS_INIT;
  script_options.limits = &limits;
  GLECMA_ParseOptions module_options = script_options;
  module_options.goal = GLECMA_PARSE_MODULE;
  std::atomic<int> wrong{0};
  std::atomic<uint64_t> nodes{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; t++) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 200; i++) {
        const bool is_module = ((t + i) & 1) != 0;
        GLECMA_Source * source = is_module ? module_source : script_source;
        GLECMA_Tree * tree = nullptr;
        GLECMA_Failure failure = GLECMA_FAILURE_INIT;
        GLECMA_Result r = glecma_parse_internal(source, is_module ? &module_options : &script_options, nullptr,
            (i & 2) != 0 ? GLECMA_PARSE_INTERNAL_CHECKING : 0u, &failure, &tree);
        if (r != GLECMA_OK || tree == nullptr) {
          wrong++;
        } else {
          nodes += glecma_node_end(glecma_tree_root(tree));
        }
        glecma_tree_destroy(tree);
      }
    });
  }
  for (std::thread & th : threads) {
    th.join();
  }
  EXPECT_EQ(wrong.load(), 0);
  EXPECT_GT(nodes.load(), 0u);
  glecma_source_release(script_source);
  glecma_source_release(module_source);
}

int main(int argc, char * * argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
