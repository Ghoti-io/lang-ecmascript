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

// The refusal sweeps (CAP-11): every allocation an operation of the object
// model makes, refused in turn, answers out of memory or a limit that names
// `memory`, leaves nothing allocated and leaves the object, its shape and its
// key order as the reference model has them before the operation. The
// operations are the generated sequences of the differential (test_objdiff);
// each step is tried again under one kind of refusal at a time, from the
// refusal of its first allocation to the first attempt that is not refused,
// and then the step stands (model and engine advance together):
//
//   - the context allocator's NULL, at the nth call of the step;
//   - the page provider's refusal of the nth mapping;
//   - the heap's nth object allocation refused as out of memory;
//   - the heap's nth object allocation refused by the memory budget (the
//     budget is squeezed for one probe, so the context's refusal count rises
//     as it does for a real refusal);
//   - a memory budget of what is in use plus 0, 1, 4 KiB, 64 KiB and 1 MiB
//     bytes, which the heap's real accounting refuses at its own granularity.
//
// A second test drives one operation into each of the three refusals a host
// must tell apart (the allocator's NULL, a cap and the budget).

#include "../objdiff.h"

#include <ghoti.io/runtime-core/b/budget.h>

using namespace glecma_test;
using namespace glecma_objdiff;

namespace {

struct Counts {
  uint64_t refusals[6] = {0, 0, 0, 0, 0, 0};
  uint64_t steps[6] = {0, 0, 0, 0, 0, 0};
};

const Injector::Kind kinds[] = {Injector::ALLOCATOR, Injector::PAGES, Injector::OBJECT_OOM, Injector::OBJECT_BUDGET,
    Injector::HEADROOM};
const size_t headrooms[] = {0, 1, 4096, 65536, 1048576};
const char * const kind_names[] = {"none", "allocator", "pages", "object OOM", "object budget", "headroom"};

// What a refusal must leave as it was: the open scopes and the handles. (The
// objects it allocated and the representation it had begun to change are not
// part of the state: the state is what the model compares, and the heap is a
// collected one, so an object nothing reaches is not held.)
struct Footing {
  uint32_t depth;
  uint64_t handles;
  static Footing of(World & w) {
    return {glecma_scope_depth(w.agent), w.stats().handles};
  }
  bool operator==(const Footing & o) const {
    return depth == o.depth && handles == o.handles;
  }
};

void sweep(const Setting & s, int sequences, int steps, Counts * counts) {
  for (int seq = 0; seq < sequences; seq++) {
    WorldConfig c = steady();
    c.reserve = 0;
    World w(c);
    Scope scope(w.agent);
    Engine e(w);
    const int objects = 6;
    setup_world(w, s, e, objects, nullptr, 0);
    ASSERT_FALSE(::testing::Test::HasFailure()) << s.name << ": setup";
    Run run(e, 20261215u + static_cast<uint32_t>(seq) * 6007u, objects);
    make_pool(w, e, run, objects);
    Injector inj;
    inj.w = &w;
    for (int i = 0; i < steps; i++) {
      const Injector::Kind kind = kinds[(i + seq) % 5];
      Run::Saved saved = run.save();
      Footing footing = Footing::of(w);
      run.inject = &inj;
      size_t attempt = 0;
      for (;; attempt++) {
        inj.kind = kind;
        inj.n = kind == Injector::HEADROOM ? headrooms[attempt] : attempt + 1u;
        run.restore(saved);
        uint64_t refusals_before = grcore_context_memory_refusals(w.ctx);
        run.step();
        ASSERT_FALSE(::testing::Test::HasFailure())
            << s.name << ", sequence " << seq << ", step " << i << ", " << kind_names[kind] << " " << inj.n << ": "
            << run.trace.str();
        if (run.refused == GLECMA_OK) {
          break;
        }
        counts->refusals[kind]++;
        // What kind of refusal it was, by result, failure record and count.
        bool budget = kind == Injector::OBJECT_BUDGET || kind == Injector::HEADROOM;
        EXPECT_EQ(run.refused, budget ? GLECMA_ERR_LIMIT : GLECMA_ERR_OOM) << run.trace.str();
        if (budget) {
          EXPECT_GT(grcore_context_memory_refusals(w.ctx), refusals_before) << run.trace.str();
        } else {
          EXPECT_EQ(grcore_context_memory_refusals(w.ctx), refusals_before) << run.trace.str();
        }
        // Nothing changed: the state is the model's from before the step,
        // and nothing is left allocated.
        run.compare_all();
        EXPECT_TRUE(Footing::of(w) == footing) << "a refused step leaked or left a scope; " << run.trace.str();
        ASSERT_FALSE(::testing::Test::HasFailure())
            << s.name << ", sequence " << seq << ", step " << i << ", " << kind_names[kind] << " " << inj.n << ": "
            << run.trace.str();
        if (kind == Injector::HEADROOM && attempt + 1u == sizeof(headrooms) / sizeof(headrooms[0])) {
          // Every headroom refused; the step runs unrefused below.
          run.inject = nullptr;
          run.restore(saved);
          run.step();
          run.inject = &inj;
          break;
        }
        ASSERT_LT(attempt, 4096u) << "a step that is refused at every allocation: " << run.trace.str();
      }
      counts->steps[kind]++;
      run.inject = nullptr;
      run.compare_all();
      if (::testing::Test::HasFailure()) {
        FAIL() << s.name << ", sequence " << seq << ", step " << i << ": " << run.trace.str();
      }
      run.inject = &inj;
      if (i % 40 == 39) {
        collect(w);
      }
    }
  }
}

}  // namespace

TEST(RefusalSweeps, EveryAllocationOfEveryOperationRefusedInTurnLeavesTheModelsState) {
  const int sequences = tortured() ? 1 : 3;
  const int steps = tortured() ? 40 : 160;
  const size_t picked[] = {0, 1, 3, 4, 6};  // defaults, every object a dictionary, fan-out of one, no inline slots, every element in a map
  Counts counts;
  for (size_t p : picked) {
    sweep(settings[p], sequences, steps, &counts);
    if (::testing::Test::HasFailure()) {
      return;
    }
  }
  // Each kind was exercised, and at least one step of each was refused: a
  // sweep that refuses nothing measures nothing.
  // (The page provider is asked for a mapping only when a step grows the heap
  // by a block, which these short steps seldom do, so its refusals are the
  // three-way test's and the heap tests' to count; it is swept all the same.)
  for (int k = 1; k <= 5; k++) {
    EXPECT_GT(counts.steps[k], 0u) << kind_names[k];
    if (k != Injector::PAGES) {
      EXPECT_GT(counts.refusals[k], 0u) << kind_names[k] << ": no step was ever refused";
    }
  }
}

/* ---- The three refusals a host tells apart ------------------------------------------------ */

// One operation, the making of a string of a megabyte, driven into the
// allocator's NULL, a cap (the string_units option) and the memory budget in
// turn. The three differ by result, by failure record and by the context's
// refusal count, each leaves the heap and the scope as they were, and the one
// that is the budget's succeeds when the budget is raised.
TEST(RefusalSweeps, OneOperationTellsTheAllocatorACapAndTheBudgetApart) {
  const size_t n = size_t(1) << 20;
  std::vector<uint8_t> units(n, 'x');
  GLECMA_Result results[3];
  std::string limits[3];
  uint64_t refusal_rise[3];
  for (int which = 0; which < 3; which++) {
    WorldConfig c = steady();
    c.reserve = 0;
    if (which == 2) {
      c.engine_options = [&](GRCORE_Options * o) {
        ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_STRING_UNITS, n - 1), GLECMA_OK);
      };
    }
    World w(c);
    Scope scope(w.agent);
    GLECMA_Handle warm;
    ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &warm, nullptr), GLECMA_OK);  // the handle stack exists
    Footing before = Footing::of(w);
    uint64_t objects = w.stats().live_objects;
    uint64_t refusals = grcore_context_memory_refusals(w.ctx);
    if (which == 0) {
      w.pages.fail = true;  // the allocator's NULL, as a mapping the provider refuses
    } else if (which == 1) {
      ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
    }
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    GLECMA_Handle s = GLECMA_NO_HANDLE;
    results[which] = glecma_string_from_latin1(w.agent, units.data(), n, &s, &f);
    w.pages.fail = false;
    limits[which] = f.limit == nullptr ? "(none)" : f.limit;
    refusal_rise[which] = grcore_context_memory_refusals(w.ctx) - refusals;
    EXPECT_EQ(s, GLECMA_NO_HANDLE) << which;
    EXPECT_TRUE(Footing::of(w) == before) << which;
    EXPECT_EQ(w.stats().live_objects, objects) << which << ": a refusal left an object behind";
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
    if (which == 1) {
      GLECMA_Failure g = GLECMA_FAILURE_INIT;
      EXPECT_EQ(glecma_string_from_latin1(w.agent, units.data(), n, &s, &g), GLECMA_OK)
          << "the budget raised, the same operation succeeds";
    }
  }
  EXPECT_EQ(results[0], GLECMA_ERR_OOM);
  EXPECT_EQ(limits[0], "(none)");
  EXPECT_EQ(refusal_rise[0], 0u) << "the allocator's NULL is not a budget refusal";
  EXPECT_EQ(results[1], GLECMA_ERR_LIMIT);
  EXPECT_EQ(limits[1], "memory") << "memory is no option's name";
  EXPECT_GT(refusal_rise[1], 0u);
  EXPECT_EQ(results[2], GLECMA_ERR_LIMIT);
  EXPECT_EQ(limits[2], "string_units") << "a cap names its option";
  EXPECT_EQ(refusal_rise[2], 0u) << "a cap is not a budget refusal";
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
