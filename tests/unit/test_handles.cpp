// SPDX-License-Identifier: LGPL-3.0-only
//
// Handle scopes: a handle is a scope serial and an index in one 64-bit
// scalar; its serial is checked on every use, in this (release) build as in
// every other; a closed scope's handle and another agent's are refused and
// never read; serials are never reused; the `handles` and
// `handle_scope_depth` caps accept exactly the cap.

#include "../agent_fixture.h"

#include <gtest/gtest.h>

#include <set>
#include <thread>
#include <vector>

using namespace glecma_test;

TEST(Handles, AHandleIsOneScalarAndZeroIsNone) {
  static_assert(sizeof(GLECMA_Handle) == 8, "a handle is one 64-bit scalar");
  World w(steady());
  GLECMA_Value v = GLECMA_NULL;
  EXPECT_EQ(glecma_handle_get(w.agent, GLECMA_NO_HANDLE, &v), GLECMA_ERR_INVALID);
  Scope scope(w.agent);
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(1.5), &h, nullptr), GLECMA_OK);
  EXPECT_NE(h, GLECMA_NO_HANDLE);
  EXPECT_EQ(glecma_number_value(get(w.agent, h)), 1.5);
  EXPECT_EQ(glecma_handle_get(w.agent, GLECMA_NO_HANDLE, &v), GLECMA_ERR_INVALID);
  EXPECT_EQ(v, GLECMA_NULL) << "a refused handle wrote its output";
}

TEST(Handles, AHandleWhoseScopeClosedIsRefusedAndNeverRead) {
  World w(steady());
  Scope outer(w.agent);
  ASSERT_EQ(glecma_scope_open(w.agent, nullptr), GLECMA_OK);
  GLECMA_Handle stale;
  ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &stale, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_scope_close(w.agent), GLECMA_OK);
  GLECMA_Value v = GLECMA_NULL;
  EXPECT_EQ(glecma_handle_get(w.agent, stale, &v), GLECMA_ERR_INVALID);
  EXPECT_EQ(v, GLECMA_NULL);
  EXPECT_EQ(glecma_handle_set(w.agent, stale, GLECMA_FALSE), GLECMA_ERR_INVALID);
  // A new scope takes the same place in the stack and the same index; the
  // stale handle still names nothing, because the serial differs.
  ASSERT_EQ(glecma_scope_open(w.agent, nullptr), GLECMA_OK);
  GLECMA_Handle fresh;
  ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_FALSE, &fresh, nullptr), GLECMA_OK);
  EXPECT_NE(fresh, stale);
  EXPECT_EQ(glecma_handle_get(w.agent, stale, &v), GLECMA_ERR_INVALID);
  EXPECT_EQ(v, GLECMA_NULL);
  EXPECT_EQ(get(w.agent, fresh), GLECMA_FALSE);
  ASSERT_EQ(glecma_scope_close(w.agent), GLECMA_OK);
}

TEST(Handles, AHandleOfAnotherAgentIsRefused) {
  World a(steady());
  World b(steady());
  Scope sa(a.agent);
  Scope sb(b.agent);
  GLECMA_Handle ha, hb;
  ASSERT_EQ(glecma_handle_new(a.agent, GLECMA_TRUE, &ha, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_handle_new(b.agent, GLECMA_FALSE, &hb, nullptr), GLECMA_OK);
  GLECMA_Value v = GLECMA_NULL;
  EXPECT_EQ(glecma_handle_get(a.agent, hb, &v), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_handle_get(b.agent, ha, &v), GLECMA_ERR_INVALID);
  EXPECT_EQ(v, GLECMA_NULL);
  EXPECT_EQ(get(a.agent, ha), GLECMA_TRUE);
  EXPECT_EQ(get(b.agent, hb), GLECMA_FALSE);
}

TEST(Handles, AnIndexPastTheScopesHandlesIsRefused) {
  World w(steady());
  Scope scope(w.agent);
  GLECMA_Handle h;
  ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &h, nullptr), GLECMA_OK);
  GLECMA_Value v = GLECMA_NULL;
  EXPECT_EQ(glecma_handle_get(w.agent, h + 1, &v), GLECMA_ERR_INVALID);
  EXPECT_EQ(v, GLECMA_NULL);
}

TEST(Handles, SerialsAreNeverReusedWithinAnAgentOrAcrossAgents) {
  std::set<uint64_t> serials;
  World a(steady());
  World b(steady());
  for (int i = 0; i < 20000; i++) {
    for (GLECMA_Agent * agent : {a.agent, b.agent}) {
      Scope scope(agent);
      GLECMA_Handle h;
      ASSERT_EQ(glecma_handle_new(agent, GLECMA_TRUE, &h, nullptr), GLECMA_OK);
      EXPECT_TRUE(serials.insert(h >> GLECMA_HANDLE_INDEX_BITS).second) << "serial reused at " << i;
    }
  }
}

TEST(Handles, SerialsAreDistinctAcrossThreads) {
  std::vector<std::vector<uint64_t>> got(4);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; t++) {
    threads.emplace_back([&got, t] {
      World w(steady());
      for (int i = 0; i < 5000; i++) {
        Scope scope(w.agent);
        GLECMA_Handle h;
        EXPECT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &h, nullptr), GLECMA_OK);
        got[t].push_back(h >> GLECMA_HANDLE_INDEX_BITS);
      }
    });
  }
  for (auto & th : threads) {
    th.join();
  }
  std::set<uint64_t> all;
  for (auto & v : got) {
    for (uint64_t s : v) {
      EXPECT_TRUE(all.insert(s).second);
    }
  }
  EXPECT_EQ(all.size(), 20000u);
}

TEST(Handles, ScopesNestAndAnEscapedHandleOutlivesItsScope) {
  World w(steady());
  Scope outer(w.agent);
  GLECMA_Handle keep;
  ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_NULL, &keep, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_scope_open(w.agent, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_scope_depth(w.agent), 2u);
  GLECMA_Handle inner_a, inner_b;
  ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(1.0), &inner_a, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(2.0), &inner_b, nullptr), GLECMA_OK);
  GLECMA_Handle escaped = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_scope_close_escape(w.agent, inner_b, &escaped, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_scope_depth(w.agent), 1u);
  EXPECT_EQ(glecma_number_value(get(w.agent, escaped)), 2.0);
  EXPECT_EQ(get(w.agent, keep), GLECMA_NULL);
  GLECMA_Value v;
  EXPECT_EQ(glecma_handle_get(w.agent, inner_a, &v), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_handle_get(w.agent, inner_b, &v), GLECMA_ERR_INVALID);
}

TEST(Handles, EscapeIsRefusedWithoutAParentOrForAHandleNotOfTheTopScope) {
  World w(steady());
  ASSERT_EQ(glecma_scope_open(w.agent, nullptr), GLECMA_OK);
  GLECMA_Handle h, out = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &h, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_scope_close_escape(w.agent, h, &out, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_scope_depth(w.agent), 1u) << "a refused escape closed the scope";
  ASSERT_EQ(glecma_scope_open(w.agent, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_scope_close_escape(w.agent, h, &out, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_scope_depth(w.agent), 2u);
  EXPECT_EQ(out, GLECMA_NO_HANDLE);
  ASSERT_EQ(glecma_scope_close(w.agent), GLECMA_OK);
  ASSERT_EQ(glecma_scope_close(w.agent), GLECMA_OK);
  EXPECT_EQ(glecma_scope_close(w.agent), GLECMA_ERR_INVALID) << "no scope is open";
}

TEST(Handles, AHandleNeedsAnOpenScope) {
  World w(steady());
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &h, &f), GLECMA_ERR_INVALID);
  EXPECT_EQ(h, GLECMA_NO_HANDLE);
}

TEST(Handles, TheHandlesCapIsAcceptedExactlyAndOnePastIsRefused) {
  for (uint64_t cap : {1u, 5u, 300u}) {
    WorldConfig c = steady();
    c.engine_options = [cap](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_HANDLES, cap), GLECMA_OK); };
    World w(c);
    Scope scope(w.agent);
    std::vector<GLECMA_Handle> hs;
    for (uint64_t i = 0; i < cap; i++) {
      GLECMA_Handle h;
      ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(static_cast<double>(i)), &h, nullptr), GLECMA_OK) << i;
      hs.push_back(h);
    }
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    GLECMA_Handle over = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &over, &f), GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "handles");
    EXPECT_EQ(over, GLECMA_NO_HANDLE);
    for (uint64_t i = 0; i < cap; i++) {
      EXPECT_EQ(glecma_number_value(get(w.agent, hs[i])), static_cast<double>(i)) << "a refusal changed a handle";
    }
    // A nested scope has its own count.
    Scope inner(w.agent);
    GLECMA_Handle h;
    EXPECT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &h, nullptr), GLECMA_OK);
  }
}

TEST(Handles, TheDepthCapIsAcceptedExactlyAndOnePastIsRefused) {
  for (uint64_t cap : {1u, 3u, 100u}) {
    WorldConfig c = steady();
    c.engine_options = [cap](GRCORE_Options * o) {
      ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_HANDLE_SCOPE_DEPTH, cap), GLECMA_OK);
    };
    World w(c);
    for (uint64_t i = 0; i < cap; i++) {
      ASSERT_EQ(glecma_scope_open(w.agent, nullptr), GLECMA_OK) << i;
    }
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_scope_open(w.agent, &f), GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "handle_scope_depth");
    EXPECT_EQ(glecma_scope_depth(w.agent), cap);
    for (uint64_t i = 0; i < cap; i++) {
      ASSERT_EQ(glecma_scope_close(w.agent), GLECMA_OK);
    }
  }
}

TEST(Handles, TheDefaultCapsHoldAFullStack) {
  World w(steady());
  uint64_t depth = glecma_agent_option(w.agent, GLECMA_OPTION_HANDLE_SCOPE_DEPTH);
  uint64_t per = 64;
  for (uint64_t d = 0; d < depth; d++) {
    ASSERT_EQ(glecma_scope_open(w.agent, nullptr), GLECMA_OK);
    for (uint64_t i = 0; i < per; i++) {
      GLECMA_Handle h;
      ASSERT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &h, nullptr), GLECMA_OK);
    }
  }
  EXPECT_EQ(glecma_scope_open(w.agent, nullptr), GLECMA_ERR_LIMIT);
  for (uint64_t d = 0; d < depth; d++) {
    ASSERT_EQ(glecma_scope_close(w.agent), GLECMA_OK);
  }
}

TEST(Handles, GrowingTheStackPastTheBudgetIsALimitNamingMemoryAndChangesNothing) {
  WorldConfig c = steady();
  c.reserve = 0;
  World w(c);
  Scope scope(w.agent);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
  uint64_t refusals = grcore_context_memory_refusals(w.ctx);
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &h, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "memory");
  EXPECT_GT(grcore_context_memory_refusals(w.ctx), refusals);
  EXPECT_EQ(h, GLECMA_NO_HANDLE);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
  EXPECT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &h, &f), GLECMA_OK);
}

TEST(Handles, GrowingTheStackWhenTheAllocatorFailsIsOutOfMemoryAndChangesNothing) {
  World w(steady());
  Scope scope(w.agent);
  w.allocator.reset();
  w.allocator.fail_at(0);
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &h, &f), GLECMA_ERR_OOM);
  EXPECT_EQ(f.limit, nullptr);
  EXPECT_EQ(h, GLECMA_NO_HANDLE);
  w.allocator.fail_at(SIZE_MAX);
  EXPECT_EQ(glecma_handle_new(w.agent, GLECMA_TRUE, &h, &f), GLECMA_OK);
  EXPECT_EQ(get(w.agent, h), GLECMA_TRUE);
}

TEST(Handles, AHandledValueSurvivesCollectionsAndRelocation) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle a;
  ASSERT_EQ(glecma_slots_new(w.agent, 4, &a, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_slots_set(w.agent, a, 3, glecma_number(7.25)), GLECMA_OK);
  for (int i = 0; i < 50; i++) {
    Scope inner(w.agent);
    GLECMA_Handle junk;
    ASSERT_EQ(glecma_slots_new(w.agent, 16, &junk, nullptr), GLECMA_OK);
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  }
  GLECMA_Value v;
  ASSERT_EQ(glecma_slots_get(w.agent, a, 3, &v), GLECMA_OK);
  EXPECT_EQ(glecma_number_value(v), 7.25);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
