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

// The adversarial harness over the built-ins: the hostile operands of every class that applies to the built functions
// (tests/adversarial_operands.h) are driven through every function row of the property tables
// (src/builtins/builtins.def), so a story that adds a row is attacked by the same file in the same commit.
//
//   * every built-in under hostile receivers and arguments, with a fuel budget and a memory limit, ends in an answer or
//     in the limit result, never anything else;
//   * a row marked effect_free writes nothing to an object that existed before the call (the write check);
//   * every step of a call, refused for memory in turn, pauses and then ends in the answer of the unrefused call (a
//     kernel's RETRY_MEMORY leaves nothing changed, so the retried step answers the same);
//   * every allocation of a call failing in turn ends the run with the limit result or the unrefused answer, and the
//     agent still runs afterwards (the allocation-failure smoke);
//   * a terminate request during a long built-in stops the run, and the heap verifies and the agent runs again after the
//     request is cleared;
//   * with every configurable property of the intrinsics the built-ins read replaced by an accessor that throws, every
//     built-in still answers.
//
// The sweeps have many thousands of places (an operand, a receiver, a refused step, a failed allocation). A run takes a
// spread of them: every program, and in each the first place, the last and every few between, the same ones each time.
// GLECMA_TEST_DENSE=1 (`make test-adversarial-dense`, in `make test-full`) takes every place. Each sweep prints how many
// places it took of how many there are, and the dense target fails unless the two are equal (tools/check-dense.py).
//
// The suite makes a heap, so `make test-torture` and `make test-mark-torture` run it in both torture modes.

#include "../adversarial_operands.h"
#include "../machine_copies.h"

#include "builtins/builtins.h"
#include "object/methods.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-core/a/activation.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <set>

using namespace glecma_test;

namespace {

// Under the heap's collection torture every allocation collects and a machine costs a hundred times as much, so the
// sweeps take a sample: every `stride`th row, operand and step. The plain run takes them all.
bool under_torture() {
  return std::getenv("GRHEAP_TORTURE") != nullptr || std::getenv("GRHEAP_MARK_TORTURE") != nullptr;
}

size_t stride() {
  return under_torture() ? 23 : 1;
}

bool dense() {
  const char * v = std::getenv("GLECMA_TEST_DENSE");
  return v != nullptr && v[0] != '\0' && std::strcmp(v, "0") != 0;
}

// One place in how many a run takes of a sweep that is neither dense nor under torture. Torture has its own strides,
// over the rows and the steps, and takes every operand of the rows it takes.
constexpr size_t OPERAND_STRIDE = 6;
constexpr size_t STEP_STRIDE = 9;
constexpr size_t ALLOCATION_STRIDE = 9;

size_t taken(size_t sample_stride) {
  return dense() || under_torture() ? 1 : sample_stride;
}

// Whether a sweep over `count` places takes place `i`: the first, the last and each `every`th. `phase` moves the ones
// between, so that programs swept alike do not all take the same places.
bool takes(size_t i, size_t count, size_t every, size_t phase) {
  return i == 0 || i + 1 == count || (i + phase) % every == 0;
}

// A sweep whose count of places is found by running it: `run(i)` runs place i and says whether there was one, which is
// true of the places below the count and of none past it. It runs place 0, each `every`th and the last, which it finds
// by halving between the last one taken and the first past the end. Returns the count; `ran` adds up the places run.
template <class Run>
size_t sweep_places(size_t every, size_t limit, size_t & ran, Run run) {
  size_t from = 0, to = 0;  // every place below `from` is one, and `to` is not
  for (;; to += every) {
    if (to >= limit) {
      to = limit;
      break;
    }
    if (::testing::Test::HasFailure() || !run(to)) {
      break;
    }
    ran++;
    from = to + 1;
  }
  while (from < to && !::testing::Test::HasFailure()) {
    const size_t mid = from + (to - from) / 2;
    if (run(mid)) {
      ran++;
      from = mid + 1;
    } else {
      to = mid;
    }
  }
  return from;
}

// GLECMA_TEST_PART="i/n" runs part i (from 0) of n: of each sweep's units (a row, or a row and a program) every n-th,
// starting at the i-th, so that n processes share the sweeps and between them take each unit once. Unset, one part.
struct Part {
  size_t index = 0, count = 1;
};

Part part_from(const char * v) {
  Part out;
  if (v == nullptr || v[0] == '\0') {
    return out;
  }
  char * end = nullptr;
  const unsigned long long i = std::strtoull(v, &end, 10);
  const unsigned long long n = *end == '/' ? std::strtoull(end + 1, &end, 10) : 0;
  if (*end != '\0' || i >= n) {
    std::fprintf(stderr, "GLECMA_TEST_PART must be \"i/n\" with i below n, not \"%s\"\n", v);
    std::exit(2);
  }
  out.index = static_cast<size_t>(i);
  out.count = static_cast<size_t>(n);
  return out;
}

const Part & part() {
  static const Part p = part_from(std::getenv("GLECMA_TEST_PART"));
  return p;
}

bool split() {
  return part().count > 1;
}

// Whether this process runs unit `id` of the `count` units of a sweep, saying so when the sweeps are split:
// tools/check-dense.py fails a split run in which a unit was taken twice or not at all.
bool my_unit(const char * sweep, size_t id, size_t count) {
  if (id % part().count != part().index) {
    return false;
  }
  if (split()) {
    std::printf("adversarial-unit: %s %zu of %zu\n", sweep, id, count);
  }
  return true;
}

// What tools/check-dense.py reads: a dense run that says it took fewer places than there are fails.
void report_places(const char * sweep, size_t ran, size_t count) {
  std::printf("adversarial-places: %s %zu of %zu\n", sweep, ran, count);
}

const GLECMA_PropertyRow * row_at(size_t i) {
  return &glecma_builtin_rows[i];
}

// The function rows a program can reach: every one owned by an object, in table order (a sample of them under torture).
std::vector<const GLECMA_PropertyRow *> function_rows() {
  std::vector<const GLECMA_PropertyRow *> out;
  for (size_t i = 0; i < glecma_builtin_row_count; i++) {
    const GLECMA_PropertyRow * r = row_at(i);
    if (r->type == GLECMA_ROW_FUNCTION && r->owner != static_cast<uint16_t>(GLECMA_INTRINSIC_COUNT + 1)) {
      out.push_back(r);
    }
  }
  std::vector<const GLECMA_PropertyRow *> sample;
  for (size_t i = 0; i < out.size(); i += stride()) {
    sample.push_back(out[i]);
  }
  return sample;
}

// A machine whose global `__h` is the object that holds a row's property.
struct RowMachine {
  Machine m;
  bool reachable = false;

  static WorldConfig granted(WorldConfig config) {
    config.capabilities = GRCORE_CAPABILITIES_ALL;
    return config;
  }

  RowMachine(const GLECMA_PropertyRow * row, const WorldConfig & config = WorldConfig()) : m(granted(config)) {
    GLECMA_Agent * a = m.w.agent;
    GLECMA_Handle holder = GLECMA_NO_HANDLE, global = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_global_object(a, m.realm, &global, nullptr), GLECMA_OK);
    if (row->owner == GLECMA_INTRINSIC_COUNT) {
      holder = global;
    } else {
      bool populated = false;
      EXPECT_EQ(glecma_realm_intrinsic(a, m.realm, static_cast<GLECMA_Intrinsic>(row->owner), &holder, &populated, nullptr),
          GLECMA_OK);
      if (!populated) {
        return;
      }
    }
    Define("__h", holder);
    reachable = true;
  }

  void Define(const char * name, GLECMA_Handle value) {
    GLECMA_Handle global = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
    GLECMA_PropertyDescriptor d{};
    d.fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    d.writable = d.enumerable = d.configurable = true;
    d.value = value;
    bool ok = false;
    ASSERT_EQ(glecma_object_define_own_property(m.w.agent, global, name_key(m.w.agent, name), &d, &ok, nullptr), GLECMA_OK);
    ASSERT_TRUE(ok);
  }
};

// Source that reads the row's function out of its holder into `__f`.
std::string read_function(const GLECMA_PropertyRow * row) {
  std::string key = row->key;
  std::string prop = key.rfind("@@", 0) == 0 ? "Symbol." + key.substr(2) : "\"" + key + "\"";
  if (row->role == GLECMA_ROLE_DATA) {
    return "var __f = __h[" + prop + "];";
  }
  return std::string("var __f = Object.getOwnPropertyDescriptor(__h, ") + prop + ")." +
      (row->role == GLECMA_ROLE_GETTER ? "get" : "set") + ";";
}

// The call of `__f` on operand `thisv` with the arguments, and the answer reduced to a word: the typeof of the value,
// or the error's constructor name.
std::string call_program(const GLECMA_PropertyRow * row, const std::string & thisv, const std::string & args) {
  return read_function(row) +
      " var __r; try { var __v = __f.call(" + thisv + (args.empty() ? "" : ", " + args) + "); __r = 'v ' + typeof __v; }"
      " catch (e) { __r = 'e ' + (e !== null && typeof e === 'object' && e.constructor ? e.constructor.name : typeof e); }"
      " __r;";
}

// What a run ended in, for comparing: the program's word, or the way the run ended.
std::string answer_of(const Ran & r) {
  if (r.result == GRCORE_OK && r.outcome == GRCORE_OUTCOME_FINISHED) {
    return r.text;
  }
  if (r.result == GRCORE_ERR_GUEST) {
    return "threw";
  }
  // The outcome is written only for a run that did not fail.
  return r.result == GRCORE_OK ? std::string("paused") : "stopped result " + std::to_string(r.result);
}

struct Budget {
  uint64_t scope = 0;
  GRCORE_Context * ctx;

  Budget(Machine & m, uint64_t fuel) : ctx(m.w.ctx) {
    EXPECT_EQ(grcore_context_fuel_scope_open(ctx, fuel, GRCORE_SCOPE_POLICY_UNWIND, &scope), GRCORE_OK);
  }
  ~Budget() {
    (void)grcore_context_fuel_scope_close(ctx, scope);
  }
};

// The agent still answers.
void expect_usable(Machine & m, const std::string & what) {
  Ran r = m.Run("'again';");
  EXPECT_EQ(r.result, GRCORE_OK) << what;
  EXPECT_EQ(r.text, "again") << what;
}

std::string label(const GLECMA_PropertyRow * row) {
  return std::string(row->row_id) + " (" + row->key + ")";
}

}  // namespace

TEST(Adversarial, ASampleOfASweepTakesTheFirstPlaceAndTheLastAndOneInEachStride) {
  for (size_t every : {size_t{1}, OPERAND_STRIDE, STEP_STRIDE}) {
    for (size_t count = 0; count < 64; count++) {
      std::set<size_t> found, known;
      size_t ran = 0;
      EXPECT_EQ(sweep_places(every, 1000, ran, [&](size_t i) {
        if (i < count) {
          found.insert(i);
        }
        return i < count;
      }), count);
      EXPECT_EQ(ran, found.size()) << "a place was run twice";
      for (size_t i = 0; i < count; i++) {
        if (takes(i, count, every, 5)) {
          known.insert(i);
        }
      }
      for (const std::set<size_t> * taken_places : {&found, &known}) {
        if (count == 0) {
          continue;
        }
        EXPECT_EQ(taken_places->count(0), 1u) << count << " by " << every;
        EXPECT_EQ(taken_places->count(count - 1), 1u) << count << " by " << every;
        size_t before = 0;
        for (size_t i : *taken_places) {
          EXPECT_LE(i - before, every) << count << " by " << every;
          before = i;
        }
      }
    }
  }
}

TEST(Adversarial, EveryBuiltInUnderHostileOperandsEndsInAnAnswerOrTheLimitResult) {
  const std::vector<std::string> ops(
      glecma_adversarial_operands, glecma_adversarial_operands + GLECMA_ADVERSARIAL_OPERANDS);
  size_t calls = 0, stopped = 0, ran_places = 0, places = 0, index = 0;
  const std::vector<const GLECMA_PropertyRow *> rows = function_rows();
  for (const GLECMA_PropertyRow * row : rows) {
    const size_t phase = index++;
    if (!my_unit("operands", phase, rows.size())) {
      continue;
    }
    WorldConfig config;
    config.memory = 64u * 1024u * 1024u;
    std::unique_ptr<RowMachine> r;
    // Each operand as the receiver with two others as arguments, and each as the only argument of a plain receiver.
    for (size_t i = 0; i < ops.size(); i++) {
      places += 2;
      if (!takes(i, ops.size(), taken(OPERAND_STRIDE), phase)) {
        continue;
      }
      const std::string a = ops[(i * 7 + 3) % ops.size()], b = ops[(i * 11 + 5) % ops.size()];
      for (const std::string & program :
          {call_program(row, ops[i], a + ", " + b), call_program(row, "({length: 3, 0: 'a'})", ops[i])}) {
        if (!r) {
          r = std::make_unique<RowMachine>(row, config);
          r->m.resume_pauses = false;
        }
        if (!r->reachable) {
          places -= 2;  // a row no program reaches has no places
          break;
        }
        ran_places++;
        Ran ran;
        {
          Budget budget(r->m, 400000);
          ran = r->m.Run(program);
        }
        calls++;
        const bool finished = ran.result == GRCORE_OK && ran.outcome == GRCORE_OUTCOME_FINISHED;
        stopped += finished ? 0 : 1;
        // The program catches what the call throws, so a run that does not finish was stopped by a limit: the fuel
        // budget (an unwind) or the memory limit (a pause).
        EXPECT_TRUE(finished || (ran.result == GRCORE_OK && ran.outcome == GRCORE_OUTCOME_PAUSED) ||
            ran.result == GRCORE_ERR_LIMIT)
            << label(row) << ": " << program << " ended " << answer_of(ran);
        EXPECT_NE(ran.reason, GLECMA_REASON_INTERNAL) << label(row) << ": " << program;
        if (!finished) {
          r.reset();  // a stopped run is not reused
        }
      }
    }
  }
  // A part holds too few rows for figures over all of them.
  if (!split()) {
    EXPECT_GT(calls, under_torture() ? 20u : 1000u);
    EXPECT_LT(stopped * 10, calls) << "most calls end in an answer";
  }
  report_places("operands", ran_places, places);
}

namespace {

// Every object a call could write: the holders of the rows and the operands, as handles, and a description of each one's
// own properties: the keys, the descriptor bits and, for a primitive value, the value; for an object value which of the
// tracked objects it is, or "other object".
struct Tracked {
  Machine & m;
  std::vector<GLECMA_Handle> objects;

  explicit Tracked(Machine & machine) : m(machine) {
  }

  void Add(GLECMA_Handle h) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    if (glecma_handle_get(m.w.agent, h, &v) == GLECMA_OK && glecma_value_is_object(v)) {
      objects.push_back(h);
    }
  }

  std::string Which(GLECMA_Value v) {
    for (size_t i = 0; i < objects.size(); i++) {
      if (get(m.w.agent, objects[i]) == v) {
        return "#" + std::to_string(i);
      }
    }
    return "other object";
  }

  std::string Value(GLECMA_Handle h) {
    if (h == GLECMA_NO_HANDLE) {
      return "-";
    }
    GLECMA_Value v = get(m.w.agent, h);
    return glecma_value_is_object(v) ? Which(v) : Machine::Describe(v);
  }

  std::string Snapshot() {
    std::string out;
    for (size_t i = 0; i < objects.size(); i++) {
      GLECMA_Agent * a = m.w.agent;
      Scope scope(a);
      GLECMA_Handle keys = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
      if (glecma_object_own_keys(a, objects[i], &keys, nullptr) != GLECMA_OK) {
        out += "#" + std::to_string(i) + " has no ordinary keys\n";
        continue;
      }
      uint32_t n = 0;
      EXPECT_EQ(glecma_slots_length(a, keys, &n), GLECMA_OK);
      bool extensible = false;
      EXPECT_EQ(glecma_object_get_prototype(a, objects[i], &proto, nullptr), GLECMA_OK);
      EXPECT_EQ(glecma_object_is_extensible(a, objects[i], &extensible, nullptr), GLECMA_OK);
      out += "#" + std::to_string(i) + (extensible ? "" : " frozen") + " proto " + Value(proto) + ":";
      for (uint32_t k = 0; k < n; k++) {
        Scope inner(a);
        GLECMA_Value kv = GLECMA_UNDEFINED;
        EXPECT_EQ(glecma_slots_get(a, keys, k, &kv), GLECMA_OK);
        GLECMA_Handle key = hold(a, kv);
        bool found = false;
        GLECMA_PropertyDescriptor d{};
        if (glecma_object_get_own_property(a, objects[i], key, &found, &d, nullptr) != GLECMA_OK || !found) {
          out += " ?";
          continue;
        }
        out += " " + (glecma_value_is_string(kv) ? Machine::Describe(kv) : std::string("@")) + "=" +
            ((d.fields & GLECMA_DESC_VALUE) != 0 ? Value(d.value) + (d.writable ? "w" : "") : "accessor" + Value(d.get) + Value(d.set)) +
            (d.enumerable ? "e" : "") + (d.configurable ? "c" : "") + ";";
      }
      out += "\n";
    }
    return out;
  }
};

// Whether an operand's own script writes to an object: an accessor or a conversion that changes a length.
bool writes_by_itself(const std::string & operand) {
  for (const char * write : {".push(", "o.length = 0", "a.length = 1", "b.resize(0)", "b.grow(16)"}) {
    if (operand.find(write) != std::string::npos) {
      return true;
    }
  }
  return false;
}

}  // namespace

// The global object holds the program's own variables, so it is compared apart from them: only the objects the call was
// given and the intrinsics.
TEST(Adversarial, ARowMarkedEffectFreeWritesNothingToAnObjectThatExisted) {
  const std::vector<std::string> ops(
      glecma_adversarial_operands, glecma_adversarial_operands + GLECMA_ADVERSARIAL_OPERANDS);
  size_t checked = 0, ran_places = 0, places = 0, index = 0;
  std::vector<const GLECMA_PropertyRow *> effect_free_rows;
  for (const GLECMA_PropertyRow * row : function_rows()) {
    if (row->effect_free == GLECMA_EFFECT_YES) {
      effect_free_rows.push_back(row);
    }
  }
  for (const GLECMA_PropertyRow * row : effect_free_rows) {
    const size_t phase = index++;
    if (!my_unit("effect-free", phase, effect_free_rows.size())) {
      continue;
    }
    for (size_t i = 0; i < ops.size(); i += under_torture() ? 7 : 1) {
      places += writes_by_itself(ops[i]) ? 0 : 1;
      if (!takes(i, ops.size(), taken(OPERAND_STRIDE), phase)) {
        continue;
      }
      // An operand whose own conversion writes (a valueOf that pushes, a getter that truncates) is left out: that write
      // is the script's, not the built-in's.
      if (writes_by_itself(ops[i])) {
        continue;
      }
      WorldConfig config;
      config.memory = 64u * 1024u * 1024u;
      RowMachine r(row, config);
      if (!r.reachable) {
        places--;
        break;
      }
      ran_places++;
      r.m.resume_pauses = false;  // a call past the memory limit stays paused, and is not compared
      std::string a = ops[(i * 7 + 3) % ops.size()], b = ops[(i * 11 + 5) % ops.size()];
      for (std::string * arg : {&a, &b}) {
        if (writes_by_itself(*arg)) {
          *arg = "({})";
        }
      }
      // The operands are made first, in an array, so they exist before the call that might write them.
      Ran made = r.m.Run("var __ops = [" + ops[i] + ", " + a + ", " + b + "]; " + read_function(row) + " 'made';");
      ASSERT_EQ(made.text, "made") << label(row);
      GLECMA_Agent * agent = r.m.w.agent;
      Tracked t(r.m);
      GLECMA_Handle global = GLECMA_NO_HANDLE;
      ASSERT_EQ(glecma_realm_global_object(agent, r.m.realm, &global, nullptr), GLECMA_OK);
      GLECMA_GetResult array{};
      ASSERT_EQ(glecma_object_get(agent, global, name_key(agent, "__ops"), global, &array, nullptr), GLECMA_OK);
      t.Add(array.handle);
      for (uint32_t k = 0; k < 3; k++) {
        GLECMA_GetResult element{};
        ASSERT_EQ(glecma_object_get(agent, array.handle, index_key(agent, k), array.handle, &element, nullptr), GLECMA_OK);
        if (element.handle != GLECMA_NO_HANDLE) {
          t.Add(element.handle);
        }
      }
      std::set<uint16_t> owners;
      for (const GLECMA_PropertyRow * other : function_rows()) {
        owners.insert(other->owner);
      }
      for (uint16_t owner : owners) {
        if (owner == GLECMA_INTRINSIC_COUNT) {
          continue;  // the global object: the program's own variables are on it
        }
        GLECMA_Handle holder = GLECMA_NO_HANDLE;
        bool populated = false;
        ASSERT_EQ(glecma_realm_intrinsic(agent, r.m.realm, static_cast<GLECMA_Intrinsic>(owner), &holder, &populated, nullptr),
            GLECMA_OK);
        if (populated) {
          t.Add(holder);
        }
      }
      const std::string before = t.Snapshot();
      Ran ran;
      {
        Budget budget(r.m, 200000);
        ran = r.m.Run("try { __f.call(__ops[0], __ops[1], __ops[2]); } catch (e) {} 'called';");
      }
      if (ran.result != GRCORE_OK || ran.outcome != GRCORE_OUTCOME_FINISHED) {
        continue;
      }
      checked++;
      EXPECT_EQ(t.Snapshot(), before) << label(row) << " is marked effect_free and wrote, on " << ops[i] << ", " << a
                                      << ", " << b;
    }
  }
  if (!split()) {
    EXPECT_GT(checked, under_torture() ? 4u : 100u);
  }
  report_places("effect-free", ran_places, places);
}

namespace {

// The programs of the allocation sweeps: every row on a receiver and an argument that make it allocate.
std::vector<std::string> sweep_programs(const GLECMA_PropertyRow * row) {
  return {call_program(row, "[1, 2, 3]", "'a'"), call_program(row, "'abc'", "2"),
      call_program(row, "({a: 1})", "({b: 'c'})")};
}

// The allocation sweeps make a realm for every step of every row, so they grow with the tables. Each runs a block of the
// rows, every row in one, and the torture arms run the blocks in shards.
constexpr size_t SWEEP_BLOCKS = 16;

std::vector<const GLECMA_PropertyRow *> block_rows(size_t block) {
  const std::vector<const GLECMA_PropertyRow *> rows = function_rows();
  std::vector<const GLECMA_PropertyRow *> out;
  for (size_t i = block; i < rows.size(); i += SWEEP_BLOCKS) {
    out.push_back(rows[i]);
  }
  return out;
}

Copies<RowMachine> row_machines(const GLECMA_PropertyRow * row, const WorldConfig & config = WorldConfig()) {
  return Copies<RowMachine>([row, config] { return std::make_unique<RowMachine>(row, config); });
}

// The unrefused answer.
std::string answer(Copies<RowMachine> & machines, const std::string & program) {
  return machines.step([&](RowMachine & r, StepResult & out) { out.text = answer_of(r.m.Run(program)); }).text;
}

class AdversarialSweep : public ::testing::TestWithParam<size_t> {};

}  // namespace

// The room a run is given past what its prepared script holds grows from nothing, so the first allocation that does not
// fit moves through the run one step at a time. A refused step pauses for memory; the host raises the budget, resumes and
// compares. A refusal outside a step (nothing can be retried there) ends the run with the memory unwind, nothing left.
TEST_P(AdversarialSweep, EveryStepRefusedForMemoryInTurnRetriesToTheUnrefusedAnswer) {
  size_t paused = 0, retried = 0, swept = 0, ran_places = 0, places = 0;
  WorldConfig config;
  config.reserve = 0;  // nothing behind the budget, so its refusal is a refusal
  const size_t all_rows = function_rows().size();
  size_t at_row = GetParam();  // the row's place among all of them
  for (const GLECMA_PropertyRow * row : block_rows(GetParam())) {
    const size_t unit = at_row * 3;
    at_row += SWEEP_BLOCKS;
    Copies<RowMachine> machines = row_machines(row, config);
    size_t which = 0;
    for (const std::string & program : sweep_programs(row)) {
      if (under_torture() && program != sweep_programs(row)[0]) {
        break;
      }
      if (!my_unit("refused-steps", unit + which++, all_rows * 3)) {
        continue;
      }
      if (!machines.original().reachable) {
        break;
      }
      const std::string expected = answer(machines, program);
      swept++;
      // Runs the program with `room` past what it was prepared with, and says whether that was not enough.
      auto refused_at = [&](uint64_t room) {
        const StepResult out = machines.step([&](RowMachine & r, StepResult & result) {
          r.m.room = room;
          Ran ran = r.m.Run(program);
          result.n[0] = glecma_interp_stats(r.m.w.agent).allocation_retries;
          result.n[1] = r.m.pauses != 0 ? 1 : 0;
          if (ran.result == GRCORE_OK || ran.reason == GLECMA_REASON_UNSUPPORTED) {
            EXPECT_EQ(answer_of(ran), expected) << label(row) << " with room " << room << ": " << program;
            // Room for the whole run, or work not built yet reached with room to spare.
            result.n[2] = r.m.pauses == 0 ? 1 : 0;
          } else {
            EXPECT_EQ(grcore_context_unwind_reason(r.m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY)
                << label(row) << " with room " << room << ": " << program;
            EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(r.m.w.ctx)), 0u) << label(row) << " with room " << room;
          }
        });
        retried += out.n[0];
        paused += out.n[1];
        return out.n[2] == 0;
      };
      // The rooms of the dense sweep: every 64 bytes to 4 KiB, then an eighth more each time.
      auto more = [](uint64_t room) { return room < 4096 ? uint64_t{64} : room / 8; };
      if (under_torture()) {
        for (uint64_t room = 0; !HasFailure(); room += more(room) * 11) {
          ASSERT_LT(room, 64u * 1024u * 1024u) << label(row) << ": " << program;
          if (!refused_at(room)) {
            break;
          }
        }
        continue;
      }
      std::vector<uint64_t> rooms;
      for (uint64_t room = 0; room < 64u * 1024u * 1024u; room += more(room)) {
        rooms.push_back(room);
      }
      const size_t count = sweep_places(taken(STEP_STRIDE), rooms.size(), ran_places,
          [&](size_t i) { return refused_at(rooms[i]); });
      ASSERT_LT(count, rooms.size()) << label(row) << ": " << program;
      places += count;
    }
  }
  // A block of the torture arms' sample, or of a part, may hold no row a program reaches.
  EXPECT_TRUE(swept > 0 || under_torture() || split());
  if (!split()) {
    EXPECT_GE(paused, swept == 0 ? 0u : under_torture() ? 1u : 100u / taken(STEP_STRIDE));
    EXPECT_GE(retried, swept == 0 ? 0u : under_torture() ? 1u : 100u / taken(STEP_STRIDE));
  }
  if (!under_torture()) {
    report_places("refused-steps", ran_places, places);
  }
}

TEST_P(AdversarialSweep, EveryAllocationFailingInTurnEndsInTheLimitResultAndTheAgentStillRuns) {
  size_t failures = 0, swept = 0, ran_places = 0, places = 0;
  const size_t all_rows = function_rows().size();
  size_t at_row = GetParam();
  for (const GLECMA_PropertyRow * row : block_rows(GetParam())) {
    const size_t unit = at_row;
    at_row += SWEEP_BLOCKS;
    if (!my_unit("failed-allocations", unit, all_rows)) {
      continue;
    }
    const std::string program = sweep_programs(row)[0];
    Copies<RowMachine> machines = row_machines(row);
    if (!machines.original().reachable) {
      continue;
    }
    const std::string expected = answer(machines, program);
    swept++;
    // Fails the run's allocation `at`, and says whether the run made that many.
    auto failed_at = [&](uint64_t at) {
      const StepResult out = machines.step([&](RowMachine & r, StepResult & result) {
        Ran ran = r.m.Run(program, false, GLECMA_FAULT_OOM, at);
        if (answer_of(ran) == expected && ran.reason == GLECMA_REASON_NONE) {
          return;  // past the last allocation
        }
        result.n[0] = 1;
        EXPECT_TRUE(ran.result != GRCORE_OK || ran.outcome != GRCORE_OUTCOME_FINISHED) << label(row) << " at " << at;
        EXPECT_EQ(grcore_context_unwind_reason(r.m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << label(row) << " at " << at;
        expect_usable(r.m, label(row));
      });
      failures += out.n[0];
      return out.n[0] != 0;
    };
    constexpr uint64_t LAST = 4000;  // no program of the sweep makes this many
    if (under_torture()) {
      for (uint64_t at = 1; at < LAST && !HasFailure() && failed_at(at); at += 101) {
      }
      continue;
    }
    const size_t count =
        sweep_places(taken(ALLOCATION_STRIDE), LAST - 1, ran_places, [&](size_t i) { return failed_at(i + 1); });
    EXPECT_LT(count, LAST - 1) << label(row) << ": " << program;
    places += count;
  }
  EXPECT_TRUE(swept > 0 || under_torture() || split());
  if (!split()) {
    EXPECT_GE(failures, swept == 0 ? 0u : under_torture() ? 1u : 100u / taken(ALLOCATION_STRIDE));
  }
  if (!under_torture()) {
    report_places("failed-allocations", ran_places, places);
  }
}

INSTANTIATE_TEST_SUITE_P(Rows, AdversarialSweep, ::testing::Range(size_t{0}, SWEEP_BLOCKS));

namespace {

struct Terminator {
  uint64_t at = 0, seen = 0;
};

void terminator_poll(GRCORE_Context * context, void * value, GRCORE_PollCall *) {
  auto * t = static_cast<Terminator *>(value);
  if (++t->seen == t->at) {
    (void)grcore_context_terminate(context);
  }
}

const GRCORE_Key terminator_key = GRCORE_KEY_INIT("test terminator", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, nullptr,
    terminator_poll, nullptr, nullptr, nullptr, nullptr);

void install(Machine & m, Terminator & t) {
  GRCORE_RequestKind kind;
  GRCORE_Port * port = nullptr;
  ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
  ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &terminator_key, &kind), GRCORE_OK);
  ASSERT_EQ(grcore_context_port(m.w.ctx, &port), GRCORE_OK);
  ASSERT_EQ(grcore_context_register(m.w.ctx, &terminator_key, &t), GRCORE_OK);
  ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
  grcore_port_release(port);
}

}  // namespace

TEST(Adversarial, ATerminateDuringALongBuiltInStopsTheRunAndTheHeapVerifies) {
  // A join over a long array polls at its back edge; the terminate arrives in the middle of it.
  for (uint64_t at : {50u, 500u, 2000u}) {
    WorldConfig config;
    config.verify = 2;
    Machine m(config);
    Terminator t;
    t.at = at;
    install(m, t);
    Ran r = m.Run("var a = []; for (var i = 0; i < 4000; i++) a.push('x'); var s = a.join('-'); s.length;");
    EXPECT_EQ(r.result, GRCORE_ERR_LIMIT) << at;
    EXPECT_GE(t.seen, at);
    // The stopped run never goes on, even when the host runs the context again without preparing anything.
    GRCORE_Outcome outcome = GRCORE_OUTCOME_PAUSED;
    EXPECT_EQ(grcore_run(m.w.ctx, glecma_agent_entry, m.w.agent, &outcome), GRCORE_OK) << at;
    EXPECT_EQ(outcome, GRCORE_OUTCOME_FINISHED) << at;
    EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(m.w.ctx)), 0u) << at;
    EXPECT_EQ(glecma_agent_root(m.w.agent, GLECMA_ROOT_RUN_RESULT), GLECMA_UNDEFINED) << at;
    EXPECT_LE(t.seen, at + 2u) << "the run stops within a poll of the request";
    expect_usable(m, "after terminate at " + std::to_string(at));
  }
}

// Runs every function row, after `tamper` has been applied, over a few receivers.
static void UnderTampering(const std::string & tamper, const char * what) {
  size_t calls = 0, places = 0, index = 0;
  const std::vector<const GLECMA_PropertyRow *> rows = function_rows();
  for (const GLECMA_PropertyRow * row : rows) {
    const size_t phase = index++;
    if (!my_unit(what, phase, rows.size())) {
      continue;
    }
    const std::vector<std::string> receivers = under_torture()
        ? std::vector<std::string>{"[1, 2]"}
        : std::vector<std::string>{"[1, 2]", "'abc'", "({length: 1, 0: 'a'})", "undefined", "5"};
    for (size_t i = 0; i < receivers.size(); i++) {
      const std::string & thisv = receivers[i];
      places++;
      if (!takes(i, receivers.size(), taken(OPERAND_STRIDE), phase)) {
        continue;
      }
      RowMachine r(row);  // the program takes what it needs before it tampers, so each tampering starts afresh
      if (!r.reachable) {
        places--;
        break;
      }
      r.m.resume_pauses = false;
      Budget budget(r.m, 4000000);
      Ran ran = r.m.Run(read_function(row) + tamper + " var __r; try { __go(__f, " + thisv +
          ", 'x'); __r = 'v'; } catch (e) { __r = 'e'; } __r;");
      calls++;
      // The answer, or the end of a run that reached work not built yet; nothing else.
      EXPECT_TRUE((ran.result == GRCORE_OK && ran.outcome == GRCORE_OUTCOME_FINISHED) ||
          (ran.result == GRCORE_ERR_LIMIT && ran.reason == GLECMA_REASON_UNSUPPORTED))
          << label(row) << " on " << thisv << ": " << answer_of(ran) << " reason " << static_cast<int>(ran.reason);
    }
  }
  if (!split()) {
    EXPECT_GT(calls, under_torture() ? 0u : 200u);
  }
  report_places(what, calls, places);
}

TEST(Adversarial, WithTheReadPropertiesReplacedByThrowingAccessorsEveryBuiltInStillAnswers) {
  // The replacement is made before each call; the call is reached through a bound function taken before it.
  const std::string tamper =
      "var __go = Function.prototype.call.bind(Function.prototype.call);"
      " var __protos = [Object.prototype, Function.prototype, Array.prototype, String.prototype, Error.prototype,"
      " Promise.prototype, Number.prototype, Boolean.prototype];"
      " var __keys = ['constructor', 'toString', 'valueOf', 'push', 'join', 'then', 'call', 'apply', 'bind', 'name', 'message'];"
      " for (var i = 0; i < __protos.length; i++) for (var j = 0; j < __keys.length; j++)"
      " Object.defineProperty(__protos[i], __keys[j], {get: function () { throw 'tampered'; }, configurable: true});";
  UnderTampering(tamper, "tampered");
}

// The same with the properties a built-in may read deleted, or replaced with a value of the wrong kind.
static std::string tamper_each(const std::string & change) {
  return "var __go = Function.prototype.call.bind(Function.prototype.call);"
      " var __protos = [Object.prototype, Function.prototype, Array.prototype, String.prototype, Error.prototype,"
      " Promise.prototype, Number.prototype, Boolean.prototype, RegExp.prototype, Map.prototype, Set.prototype,"
      " WeakMap.prototype, Date.prototype, Array, Promise, RegExp, Object.getPrototypeOf([].values()),"
      " Object.getPrototypeOf(Object.getPrototypeOf([].values())), Object.getPrototypeOf(Uint8Array.prototype)];"
      " var __keys = ['constructor', 'toString', 'valueOf', 'push', 'join', 'then', 'call', 'apply', 'bind', 'name', 'message',"
      " 'exec', 'flags', 'size', 'has', 'keys', 'add', 'set', 'get', 'next', 'return', 'resolve', 'values', 'toISOString',"
      " Symbol.iterator, Symbol.species, Symbol.toPrimitive, Symbol.toStringTag, Symbol.match, Symbol.replace, Symbol.split];"
      " for (var i = 0; i < __protos.length; i++) for (var j = 0; j < __keys.length; j++) { var __d = Object.getOwnPropertyDescriptor("
      "__protos[i], __keys[j]); if (__d && __d.configurable) " + change + "; }";
}

TEST(Adversarial, WithTheReadPropertiesDeletedEveryBuiltInStillAnswers) {
  UnderTampering(tamper_each("delete __protos[i][__keys[j]]"), "deleted");
}

TEST(Adversarial, WithTheReadPropertiesReplacedByValuesOfTheWrongKindEveryBuiltInStillAnswers) {
  UnderTampering(tamper_each("Object.defineProperty(__protos[i], __keys[j], {value: 7, writable: true, configurable: true})"),
      "replaced");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
