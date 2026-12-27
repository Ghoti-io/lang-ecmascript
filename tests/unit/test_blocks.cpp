// SPDX-License-Identifier: LGPL-3.0-only
//
// Data blocks (src/buffer/block.h): the memory under a buffer, with no buffer
// object. Zeroed storage and its slack, the caps and which refusal is which,
// the one payer of a block's charge at every step (a context, the group's
// in-flight total, a region, a host), a block retained past its context and
// freed by a thread that made nothing, storage that never moves under a
// holder, an agent's table of the shared regions it has met, a host's operation table, the pressure on the collector, and the
// allocation fault that reaches blocks, handles and scopes.

#include "../agent_fixture.h"

#include "buffer/block.h"
#include "object/object.h"
#include "object/object_internal.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/charge.h>
#include <ghoti.io/runtime-core/b/region.h>
#include <ghoti.io/runtime-core/b/request.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

using namespace glecma_test;

namespace {

GLECMA_DataBlock * make(World & w, uint64_t length, uint64_t max = GLECMA_BLOCK_FIXED) {
  GLECMA_DataBlock * b = nullptr;
  EXPECT_EQ(glecma_block_new(w.agent, length, max, &b, nullptr), GLECMA_BLOCK_DONE);
  return b;
}

uint64_t external(const World & w) { return grcore_context_memory_external(w.ctx); }

bool all_are(const uint8_t * p, size_t from, size_t to, uint8_t value) {
  for (size_t i = from; i < to; i++) {
    if (p[i] != value) {
      return false;
    }
  }
  return true;
}

// What every engine block keeps, whatever was done to it.
void expect_sound(const GLECMA_DataBlock * b) {
  ASSERT_NE(b->base, nullptr);
  ASSERT_GE(b->capacity, b->length + GLECMA_BLOCK_PAD);
  EXPECT_TRUE(all_are(b->base, b->length, b->capacity, 0)) << "the slack is not zero";
  EXPECT_EQ(b->charged, b->capacity + sizeof(GLECMA_DataBlock));
}

// A resize as a buffer object makes it: the new block, if there is one, takes the old one's place.
GLECMA_BlockAnswer resize(World & w, GLECMA_DataBlock *& b, uint64_t length, uint64_t max,
    GLECMA_WorkPoll * poll = nullptr) {
  GLECMA_DataBlock * fresh = nullptr;
  GLECMA_BlockAnswer answer = glecma_block_resize(w.agent, b, length, max, poll, &fresh, nullptr);
  if (fresh != nullptr) {
    EXPECT_EQ(answer, GLECMA_BLOCK_DONE);
    GLECMA_DataBlock * old = b;
    b = fresh;
    glecma_block_let_go(old);
    glecma_block_release(old);
  }
  return answer;
}

// A second context with an agent, in the group of a world.
struct Neighbor {
  GRCORE_Context * ctx = nullptr;
  GRHEAP_Heap * heap = nullptr;
  GLECMA_Agent * agent = nullptr;
  explicit Neighbor(World & w, GRCORE_Capabilities granted = 0) {
    GRCORE_Options * options = nullptr;
    EXPECT_EQ(grcore_options_create(nullptr, &options), GRCORE_OK);
    EXPECT_EQ(grcore_options_set_capabilities(options, granted), GRCORE_OK);
    EXPECT_EQ(grcore_context_create(w.group, options, &ctx), GRCORE_OK);
    grcore_options_destroy(options);
    EXPECT_EQ(grheap_heap_create(ctx, nullptr, &heap), GRHEAP_OK);
    EXPECT_EQ(glecma_agent_attach(ctx, nullptr, &agent), GLECMA_OK);
  }
  ~Neighbor() { EXPECT_EQ(grcore_context_destroy(ctx), GRCORE_OK); }
};

WorldConfig deterministic() {
  WorldConfig c;
  c.master_seeded = true;
  c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(grcore_options_set_deterministic(o, true), GRCORE_OK); };
  return c;
}

/* ---- Making a block ---------------------------------------------------- */

TEST(Blocks, ANewBlockIsZeroAndItsContextPaysForItOnce) {
  World w;
  uint64_t group = grcore_group_memory_in_use(w.group);
  uint64_t in_use = grcore_context_memory_in_use(w.ctx);
  for (size_t length : {size_t{0}, size_t{1}, size_t{7}, size_t{4096}, size_t{1} << 20}) {
    GLECMA_DataBlock * b = make(w, length);
    expect_sound(b);
    EXPECT_EQ(b->length, length);
    EXPECT_EQ(b->capacity, length + GLECMA_BLOCK_PAD) << "a fixed length reserves nothing";
    EXPECT_TRUE(all_are(b->base, 0, length, 0));
    EXPECT_EQ(glecma_block_length(b, GLECMA_LENGTH_UNORDERED), length);
    EXPECT_EQ(glecma_block_length(b, GLECMA_LENGTH_SEQ_CST), length);
    EXPECT_EQ(external(w), b->charged);
    EXPECT_EQ(grcore_group_memory_in_use(w.group), group) << "the group pays for the block as well";
    glecma_block_let_go(b);
    EXPECT_EQ(external(w), 0u);
  }
  EXPECT_LE(grcore_context_memory_in_use(w.ctx), in_use);
}

TEST(Blocks, AResizableBlockHasWholeGranulesAndNotItsMaximum) {
  World w;
  size_t granule = test_page_granule();
  // A maximum far past what is touched; where size_t is 32 bits, the largest there is.
  const uint64_t far = std::min(UINT64_C(1) << 40, GLECMA_BLOCK_IMPOSSIBLE_BYTES - 1);
  GLECMA_DataBlock * b = make(w, 10, far);
  ASSERT_NE(b, nullptr);
  expect_sound(b);
  EXPECT_EQ(b->capacity, granule);
  glecma_block_let_go(b);
  b = make(w, granule - GLECMA_BLOCK_PAD, 3 * granule);
  EXPECT_EQ(b->capacity, granule);
  glecma_block_let_go(b);
  b = make(w, granule - GLECMA_BLOCK_PAD + 1, 3 * granule);
  EXPECT_EQ(b->capacity, 2 * granule) << "the pad is part of what is rounded";
  glecma_block_let_go(b);
}

TEST(Blocks, TheCapAcceptsExactlyTheCap) {
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_BUFFER_BYTES, 1000), GLECMA_OK);
  };
  World w(c);
  GLECMA_DataBlock * b = make(w, 1000);
  glecma_block_let_go(b);
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_DataBlock * none = nullptr;
  EXPECT_EQ(glecma_block_new(w.agent, 1001, GLECMA_BLOCK_FIXED, &none, &f), GLECMA_BLOCK_OVER_CAP);
  EXPECT_EQ(f.result, GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "buffer_bytes");
  EXPECT_EQ(glecma_block_new(w.agent, 1, 1001, &none, &f), GLECMA_BLOCK_OVER_CAP) << "the maximum is under the cap too";
  EXPECT_EQ(none, nullptr);
  b = make(w, 1, 1000);
  EXPECT_EQ(resize(w, b, 1000, 1000), GLECMA_BLOCK_DONE);
  EXPECT_EQ(b->length, 1000u);
  glecma_block_let_go(b);
}

TEST(Blocks, ALengthNoAddressSpaceHoldsIsImpossibleOnEveryHost) {
  World w;
  GLECMA_DataBlock * none = nullptr;
  size_t calls = w.allocator.calls();
  EXPECT_EQ(glecma_block_new(w.agent, GLECMA_BLOCK_IMPOSSIBLE_BYTES, GLECMA_BLOCK_FIXED, &none, nullptr),
      GLECMA_BLOCK_IMPOSSIBLE);
  EXPECT_EQ(glecma_block_new(w.agent, GLECMA_BUFFER_BYTES_MAX, GLECMA_BLOCK_FIXED, &none, nullptr),
      GLECMA_BLOCK_IMPOSSIBLE);
  EXPECT_EQ(glecma_block_new(w.agent, 0, GLECMA_BLOCK_IMPOSSIBLE_BYTES, &none, nullptr), GLECMA_BLOCK_IMPOSSIBLE);
  EXPECT_EQ(w.allocator.calls(), calls) << "no allocation is tried";
  GLECMA_DataBlock * b = make(w, 0, GLECMA_BLOCK_IMPOSSIBLE_BYTES - 1);
  glecma_block_let_go(b);
}

TEST(Blocks, EveryRefusalScriptSeesHasItsCode) {
  EXPECT_EQ(glecma_block_error_code(GLECMA_BLOCK_OVER_CAP), GLECMA_ERROR_CODE_BUFFER_BYTES);
  EXPECT_EQ(glecma_block_error_code(GLECMA_BLOCK_IMPOSSIBLE), GLECMA_ERROR_CODE_BUFFER_IMPOSSIBLE);
  EXPECT_EQ(glecma_block_error_code(GLECMA_BLOCK_REFUSED), GLECMA_ERROR_CODE_BUFFER_RESIZE_REFUSED);
}

/* ---- Refusals ---------------------------------------------------------- */

TEST(Blocks, AnAllocatorThatRefusesTheBytesIsAnAnswerAndNotTheEnd) {
  World w;
  uint64_t charged = external(w);
  uint64_t refusals = grcore_context_memory_refusals(w.ctx);
  w.allocator.fail_over(1 << 20);
  GLECMA_DataBlock * none = nullptr;
  uint64_t since = glecma_external_stats(w.agent).since_gc;
  EXPECT_EQ(glecma_block_new(w.agent, 4 << 20, GLECMA_BLOCK_FIXED, &none, nullptr), GLECMA_BLOCK_IMPOSSIBLE);
  EXPECT_EQ(none, nullptr);
  EXPECT_EQ(external(w), charged) << "the refused block is still charged";
  EXPECT_EQ(grcore_context_memory_refusals(w.ctx), refusals) << "the budget refused nothing";
  EXPECT_EQ(glecma_external_stats(w.agent).blocks_refused, 1u);
  EXPECT_LE(glecma_external_stats(w.agent).since_gc, since) << "bytes that were never had count as pressure";
  GLECMA_DataBlock * b = make(w, 1000);
  glecma_block_let_go(b);
  w.allocator.reset();
  // One refusal in passing is no refusal: a collection and a second try come first.
  w.allocator.fail_at(w.allocator.calls() + 1);
  b = make(w, 4 << 20);
  glecma_block_let_go(b);
}

TEST(Blocks, ABudgetThatIsShortIsTheSameAnswerAndTheReserveIsNotUsed) {
  for (uint64_t missing : {UINT64_C(1), UINT64_C(100) << 10, UINT64_C(1) << 20}) {
    World w;
    const uint64_t length = 4 << 20;
    const uint64_t cost = length + GLECMA_BLOCK_PAD + sizeof(GLECMA_DataBlock);
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    uint64_t limit = grcore_context_memory_in_use(w.ctx) + cost - missing;
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, limit), GRCORE_OK);
    uint64_t refusals = grcore_context_memory_refusals(w.ctx);
    GLECMA_DataBlock * b = nullptr;
    EXPECT_EQ(glecma_block_new(w.agent, length, GLECMA_BLOCK_FIXED, &b, nullptr), GLECMA_BLOCK_IMPOSSIBLE) << missing;
    EXPECT_EQ(grcore_context_memory_refusals(w.ctx), refusals);
    EXPECT_FALSE(grcore_context_request_pending(w.ctx, GRCORE_REQUEST_MEMORY)) << "the program would be stopped";
    EXPECT_EQ(glecma_external_stats(w.agent).blocks_refused, 1u);
    EXPECT_EQ(external(w), 0u);
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, limit + missing), GRCORE_OK);
    ASSERT_EQ(glecma_block_new(w.agent, length, GLECMA_BLOCK_FIXED, &b, nullptr), GLECMA_BLOCK_DONE) << missing;
    EXPECT_FALSE(grcore_context_request_pending(w.ctx, GRCORE_REQUEST_MEMORY)) << "it fits exactly";
    glecma_block_let_go(b);
  }
}

TEST(Blocks, AnArmedFaultRefusesBothTriesAndSaysItHitABlock) {
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_OOM, GLECMA_FAULT_BUDGET}) {
    World w;
    // The header is asked first, and only an allocator can refuse it.
    uint64_t bytes = 1;
    if (kind == GLECMA_FAULT_OOM) {
      GLECMA_Failure f = GLECMA_FAILURE_INIT;
      GLECMA_DataBlock * none = nullptr;
      ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, kind, 1), GLECMA_OK);
      EXPECT_EQ(glecma_block_new(w.agent, 100, GLECMA_BLOCK_FIXED, &none, &f), GLECMA_BLOCK_OOM);
      EXPECT_EQ(f.result, GLECMA_ERR_OOM);
      EXPECT_FALSE(glecma_agent_alloc_fault_hit_block(w.agent)) << "a header is no block's bytes";
      bytes = 2;
    }
    GLECMA_DataBlock * none = nullptr;
    ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, kind, bytes), GLECMA_OK);
    EXPECT_EQ(glecma_block_new(w.agent, 100, GLECMA_BLOCK_FIXED, &none, nullptr), GLECMA_BLOCK_IMPOSSIBLE);
    EXPECT_TRUE(glecma_agent_alloc_fault_hit_block(w.agent));
    EXPECT_EQ(external(w), 0u);
    GLECMA_DataBlock * b = make(w, 100, 100000);
    memset(b->base, 5, 100);
    ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, kind, 1), GLECMA_OK);
    EXPECT_FALSE(glecma_agent_alloc_fault_hit_block(w.agent)) << "arming forgets the last one";
    uint64_t charged = external(w);
    EXPECT_EQ(resize(w, b, 90000, 100000), GLECMA_BLOCK_IMPOSSIBLE);
    EXPECT_EQ(b->length, 100u);
    EXPECT_EQ(external(w), charged);
    EXPECT_TRUE(all_are(b->base, 0, 100, 5));
    expect_sound(b);
    EXPECT_EQ(resize(w, b, 90000, 100000), GLECMA_BLOCK_DONE);
    glecma_block_let_go(b);
  }
}

TEST(Blocks, TheFaultReachesTheGrowthOfTheHandleAndScopeStacks) {
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_OOM, GLECMA_FAULT_BUDGET}) {
    WorldConfig c = steady();
    c.reserve = 0; // or the reserve serves the probe that stands for a refused budget
    World w(c);
    GLECMA_Result refused = kind == GLECMA_FAULT_OOM ? GLECMA_ERR_OOM : GLECMA_ERR_LIMIT;
    ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, kind, 1), GLECMA_OK);
    size_t opened = 0;
    GLECMA_Result r = GLECMA_OK;
    while (opened < 200 && (r = glecma_scope_open(w.agent, nullptr)) == GLECMA_OK) {
      opened++;
    }
    EXPECT_EQ(r, refused) << "no growth of the scope stack met the fault";
    ASSERT_EQ(glecma_scope_open(w.agent, nullptr), GLECMA_OK) << "a refused growth changed the stack";
    ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, kind, 1), GLECMA_OK);
    size_t made = 0;
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    while (made < 4096 && (r = glecma_handle_new(w.agent, glecma_number(static_cast<double>(made)), &h, nullptr)) == GLECMA_OK) {
      made++;
    }
    EXPECT_EQ(r, refused) << "no growth of the handle stack met the fault";
    ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(7.0), &h, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_number_value(get(w.agent, h)), 7.0);
    for (size_t i = 0; i <= opened; i++) {
      ASSERT_EQ(glecma_scope_close(w.agent), GLECMA_OK);
    }
  }
}

/* ---- Resizing ---------------------------------------------------------- */

TEST(Blocks, WhatAShrinkGivesUpIsZeroWhenItComesBack) {
  World w;
  const uint64_t max = 1 << 20;
  GLECMA_DataBlock * b = make(w, 5000, max);
  uint32_t state = 1;
  for (int i = 0; i < 400; i++) {
    state = state * 1103515245u + 12345u;
    size_t length = (state >> 8) % (i % 3 == 0 ? 300u : static_cast<uint32_t>(max) + 1u);
    memset(b->base, 0xAB, b->length);
    size_t kept = b->length < length ? b->length : length;
    ASSERT_EQ(resize(w, b, length, max), GLECMA_BLOCK_DONE);
    ASSERT_EQ(b->length, length);
    expect_sound(b);
    ASSERT_TRUE(all_are(b->base, 0, kept, 0xAB));
    ASSERT_TRUE(all_are(b->base, kept, length, 0)) << "a growth showed old bytes";
    ASSERT_EQ(external(w), b->charged);
  }
  glecma_block_let_go(b);
  EXPECT_EQ(external(w), 0u);
}

TEST(Blocks, GrowingAByteAtATimeCopiesEachByteABoundedNumberOfTimes) {
  World w(steady());
  const size_t max = 1 << 20;
  GLECMA_DataBlock * b = make(w, 0, max);
  size_t moves = 0;
  for (size_t n = 1; n <= max; n++) {
    size_t before = b->capacity;
    ASSERT_EQ(resize(w, b, n, max), GLECMA_BLOCK_DONE);
    moves += b->capacity != before;
  }
  EXPECT_LE(moves, 60u);
  EXPECT_LE(b->capacity, max + GLECMA_BLOCK_PAD + test_page_granule()) << "more than the maximum was reserved";
  glecma_block_let_go(b);
}

TEST(Blocks, AGrowthThatCannotHaveItsSlackTakesTheExactSize) {
  World w(steady());
  size_t granule = test_page_granule();
  GLECMA_DataBlock * b = make(w, 100 * granule, 1000 * granule);
  ASSERT_EQ(b->capacity, 101 * granule);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx) + granule), GRCORE_OK);
  EXPECT_EQ(resize(w, b, 101 * granule, 1000 * granule), GLECMA_BLOCK_DONE);
  EXPECT_EQ(b->capacity, 102 * granule);
  EXPECT_EQ(resize(w, b, 102 * granule, 1000 * granule), GLECMA_BLOCK_IMPOSSIBLE);
  EXPECT_EQ(b->length, 101 * granule);
  glecma_block_let_go(b);
}

TEST(Blocks, AShrinkGivesGranulesBackAndIsNeverRefused) {
  World w(steady());
  size_t granule = test_page_granule();
  GLECMA_DataBlock * b = make(w, 10 * granule, 20 * granule);
  uint64_t before = external(w);
  ASSERT_EQ(resize(w, b, granule, 20 * granule), GLECMA_BLOCK_DONE);
  EXPECT_EQ(before - external(w), 9 * granule);
  expect_sound(b);
  // An allocator that will not take it back: the capacity stays, and what was given up is zero.
  ASSERT_EQ(resize(w, b, 10 * granule, 20 * granule), GLECMA_BLOCK_DONE);
  memset(b->base, 9, b->length);
  size_t capacity = b->capacity;
  w.allocator.fail_over(0);
  EXPECT_EQ(resize(w, b, 100, 20 * granule), GLECMA_BLOCK_DONE);
  w.allocator.reset();
  EXPECT_EQ(b->capacity, capacity);
  EXPECT_EQ(b->length, 100u);
  expect_sound(b);
  glecma_block_let_go(b);
  EXPECT_EQ(external(w), 0u);
}

/* ---- Others that hold a block ------------------------------------------- */

TEST(Blocks, ABlockAnotherHoldsNeverMoves) {
  World w;
  size_t granule = test_page_granule();
  const uint64_t max = 64 * granule;
  for (uint64_t length : {uint64_t{40} * granule, uint64_t{10}}) {
    GLECMA_DataBlock * b = make(w, 4 * granule, max);
    memset(b->base, 0x5A, b->length);
    GLECMA_DataBlock * held = b;
    const uint8_t * base = held->base;
    size_t held_length = held->length;
    glecma_block_retain(held);
    ASSERT_EQ(resize(w, b, length, max), GLECMA_BLOCK_DONE);
    ASSERT_NE(b, held) << "the holder's storage was resized";
    EXPECT_EQ(held->base, base);
    EXPECT_TRUE(all_are(base, 0, held_length, 0x5A)) << "the holder's bytes changed";
    size_t kept = length < held_length ? length : held_length;
    EXPECT_TRUE(all_are(b->base, 0, kept, 0x5A));
    EXPECT_TRUE(all_are(b->base, kept, length, 0));
    expect_sound(b);
    EXPECT_EQ(held->payer, GLECMA_PAYER_IN_FLIGHT) << "the context pays for a block it let go";
    EXPECT_EQ(external(w), b->charged);
    EXPECT_EQ(grcore_group_memory_in_flight(w.group), held->charged);
    glecma_block_release(held);
    EXPECT_EQ(grcore_group_memory_in_flight(w.group), 0u);
    glecma_block_let_go(b);
  }
  // Inside the capacity nothing moves, so the block itself grows.
  GLECMA_DataBlock * b = make(w, 10, max);
  GLECMA_DataBlock * held = b;
  glecma_block_retain(held);
  ASSERT_EQ(resize(w, b, 100, max), GLECMA_BLOCK_DONE);
  EXPECT_EQ(b, held);
  glecma_block_release(held);
  glecma_block_let_go(b);
}

TEST(Blocks, AReaderOnAnotherThreadReadsWhatItRetainedThroughout) {
  World w(steady());
  size_t granule = test_page_granule();
  const uint64_t max = 64 * granule;
  GLECMA_DataBlock * b = make(w, 4 * granule, max);
  memset(b->base, 0x77, b->length);
  GLECMA_DataBlock * held = b;
  glecma_block_retain(held);
  const uint8_t * base = held->base;
  size_t length = held->length;
  std::atomic<bool> stop{false};
  std::atomic<int> rounds{0};
  std::atomic<bool> good{true};
  std::thread reader([&] {
    do {
      if (!all_are(base, 0, length, 0x77)) {
        good = false;
      }
      rounds++;
    } while (!stop);
    glecma_block_release(held); // this thread made nothing of the engine
  });
  while (rounds < 1) {
    std::this_thread::yield();
  }
  for (uint64_t n : {uint64_t{30} * granule, uint64_t{5}, uint64_t{50} * granule}) {
    ASSERT_EQ(resize(w, b, n, max), GLECMA_BLOCK_DONE);
  }
  int seen = rounds;
  while (rounds < seen + 2) {
    std::this_thread::yield();
  }
  glecma_block_let_go(b);
  stop = true;
  reader.join();
  EXPECT_TRUE(good);
  EXPECT_EQ(external(w), 0u);
  EXPECT_EQ(grcore_group_memory_in_flight(w.group), 0u);
}

TEST(Blocks, ACopyThatIsStoppedChangesNothing) {
  World w;
  GLECMA_DataBlock * b = make(w, 100000, 1000000);
  memset(b->base, 3, b->length);
  glecma_block_retain(b);
  struct Count {
    uint64_t units = 0;
    int left = 0;
  } count;
  GLECMA_WorkPoll poll{[](void * c, uint64_t units) {
                         auto * self = static_cast<Count *>(c);
                         self->units += units;
                         return self->left-- != 0;
                       },
      &count, false};
  count.left = 3;
  uint64_t charged = external(w);
  EXPECT_EQ(resize(w, b, 500000, 1000000, &poll), GLECMA_BLOCK_STOPPED);
  EXPECT_EQ(b->length, 100000u);
  EXPECT_EQ(external(w), charged);
  count = Count();
  count.left = -1;
  poll.aborted = false;
  GLECMA_DataBlock * held = b;
  EXPECT_EQ(resize(w, b, 500000, 1000000, &poll), GLECMA_BLOCK_DONE);
  EXPECT_EQ(count.units, 100000u) << "every byte copied is reported";
  glecma_block_release(held);
  glecma_block_let_go(b);
}

// The memory a group's base allocator frees last, and what the group's hold was at each free.
struct HoldWatch {
  GRCORE_Group * group = nullptr;
  const GRCORE_Allocator * under = nullptr;
  uint64_t least_hold = UINT64_MAX;
  bool watching = false;
};

TEST(Blocks, ABlockOutlivesItsContextAndAForeignThreadFreesItBeforeTheHoldGoes) {
  CountingAllocator memory;
  HoldWatch watch;
  watch.under = memory.get();
  GRCORE_Allocator a{};
  a.ctx = &watch;
  a.malloc_fn = [](void * c, size_t n) {
    auto * u = static_cast<HoldWatch *>(c)->under;
    return u->malloc_fn(u->ctx, n);
  };
  a.calloc_fn = [](void * c, size_t k, size_t n) {
    auto * u = static_cast<HoldWatch *>(c)->under;
    return u->calloc_fn(u->ctx, k, n);
  };
  a.realloc_fn = [](void * c, void * p, size_t n) {
    auto * u = static_cast<HoldWatch *>(c)->under;
    return u->realloc_fn(u->ctx, p, n);
  };
  a.free_fn = [](void * c, void * p) {
    auto * self = static_cast<HoldWatch *>(c);
    if (self->watching) {
      uint64_t holds = grcore_group_hold_count(self->group, GRCORE_GROUP_HOLD_DATA);
      self->least_hold = holds < self->least_hold ? holds : self->least_hold;
    }
    self->under->free_fn(self->under->ctx, p);
  };
  ASSERT_EQ(grcore_group_create(&a, nullptr, &watch.group), GRCORE_OK);
  GRCORE_Context * ctx = nullptr;
  GRHEAP_Heap * heap = nullptr;
  GLECMA_Agent * agent = nullptr;
  ASSERT_EQ(grcore_context_create(watch.group, nullptr, &ctx), GRCORE_OK);
  ASSERT_EQ(grheap_heap_create(ctx, nullptr, &heap), GRHEAP_OK);
  ASSERT_EQ(glecma_agent_attach(ctx, nullptr, &agent), GLECMA_OK);
  GLECMA_DataBlock * b = nullptr;
  ASSERT_EQ(glecma_block_new(agent, 1000, GLECMA_BLOCK_FIXED, &b, nullptr), GLECMA_BLOCK_DONE);
  memset(b->base, 0x42, 1000);
  glecma_block_retain(b);
  glecma_block_let_go(b);
  EXPECT_EQ(b->payer, GLECMA_PAYER_IN_FLIGHT);
  ASSERT_EQ(grcore_context_destroy(ctx), GRCORE_OK);
  EXPECT_EQ(grcore_group_destroy(watch.group), GRCORE_ERR_INVALID) << "a block is still held";
  bool good = false;
  watch.watching = true;
  std::thread last([&] {
    good = all_are(b->base, 0, 1000, 0x42);
    glecma_block_release(b);
  });
  last.join();
  watch.watching = false;
  EXPECT_TRUE(good);
  EXPECT_EQ(watch.least_hold, 1u) << "memory was freed after the group's hold was given back";
  EXPECT_EQ(grcore_group_destroy(watch.group), GRCORE_OK);
  EXPECT_EQ(memory.live(), 0u);
}

/* ---- The payer --------------------------------------------------------- */

TEST(Blocks, AtEveryStepExactlyOnePays) {
  World w;
  Neighbor n(w);
  GLECMA_DataBlock * b = make(w, 100000);
  uint64_t cost = b->charged;
  auto expect_paid = [&](uint64_t here, uint64_t there, uint64_t flight) {
    EXPECT_EQ(external(w), here);
    EXPECT_EQ(grcore_context_memory_external(n.ctx), there);
    EXPECT_EQ(grcore_group_memory_in_flight(w.group), flight);
    EXPECT_EQ(grcore_group_hold_count(w.group, GRCORE_GROUP_HOLD_DATA), flight == 0 ? 0u : 1u);
  };
  expect_paid(cost, 0, 0);
  EXPECT_EQ(glecma_block_adopt(n.agent, b), GLECMA_BLOCK_REFUSED) << "a context pays for it already";
  expect_paid(cost, 0, 0);
  glecma_block_to_flight(b);
  expect_paid(0, 0, cost);
  glecma_block_to_flight(b);
  expect_paid(0, 0, cost);
  ASSERT_EQ(grcore_context_set_memory_bytes(n.ctx, grcore_context_memory_in_use(n.ctx) + cost / 2), GRCORE_OK);
  EXPECT_EQ(glecma_block_adopt(n.agent, b), GLECMA_BLOCK_IMPOSSIBLE);
  EXPECT_FALSE(grcore_context_request_pending(n.ctx, GRCORE_REQUEST_MEMORY));
  expect_paid(0, 0, cost);
  ASSERT_EQ(grcore_context_set_memory_bytes(n.ctx, GRCORE_UNLIMITED), GRCORE_OK);
  uint64_t since = glecma_external_stats(n.agent).since_gc;
  EXPECT_EQ(glecma_block_adopt(n.agent, b), GLECMA_BLOCK_DONE);
  expect_paid(0, cost, 0);
  EXPECT_EQ(glecma_external_stats(n.agent).since_gc, since + cost) << "an adopted block presses the collector";
  glecma_block_let_go(b);
  expect_paid(0, 0, 0);
  // Of another group.
  World other;
  b = make(w, 10);
  glecma_block_to_flight(b);
  EXPECT_EQ(glecma_block_adopt(other.agent, b), GLECMA_BLOCK_REFUSED);
  glecma_block_release(b);
  expect_paid(0, 0, 0);
}

/* ---- Shared blocks ------------------------------------------------------ */

WorldConfig sharing(WorldConfig c = WorldConfig()) {
  c.capabilities = GRCORE_CAPABILITY_SHARED_MEMORY;
  return c;
}

GLECMA_DataBlock * make_shared(GLECMA_Agent * agent, uint64_t length, uint64_t max = GLECMA_BLOCK_FIXED) {
  GLECMA_DataBlock * b = nullptr;
  EXPECT_EQ(glecma_shared_block_new(agent, length, max, &b, nullptr), GLECMA_BLOCK_DONE);
  return b;
}

const size_t kGranule = test_page_granule();

TEST(Blocks, ARegionChargesItsClusterAndNoContext) {
  World w(sharing());
  uint64_t group = grcore_group_memory_in_use(w.group);
  GLECMA_DataBlock * b = make_shared(w.agent, 100, 8 * kGranule);
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(external(w), 0u);
  EXPECT_GE(grcore_group_memory_in_use(w.group), group + kGranule);
  EXPECT_EQ(grcore_group_region_bytes(w.group), kGranule);
  EXPECT_EQ(b->base, grcore_region_data(b->region));
  EXPECT_EQ(glecma_block_length(b, GLECMA_LENGTH_UNORDERED), 100u);
  EXPECT_TRUE(all_are(b->base, 0, 100, 0));
  EXPECT_EQ(glecma_block_grow(w.agent, b, 5 * kGranule, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_EQ(glecma_block_length(b, GLECMA_LENGTH_SEQ_CST), 5 * kGranule);
  EXPECT_EQ(grcore_group_region_bytes(w.group), 5 * kGranule);
  EXPECT_EQ(external(w), 0u);
  EXPECT_EQ(glecma_block_grow(w.agent, b, 5 * kGranule, nullptr), GLECMA_BLOCK_DONE) << "its own length";
  EXPECT_EQ(glecma_block_grow(w.agent, b, 9 * kGranule, nullptr), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(glecma_block_grow(w.agent, b, 1, nullptr), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(glecma_block_length(b, GLECMA_LENGTH_SEQ_CST), 5 * kGranule);
  GLECMA_DataBlock * fresh = nullptr;
  EXPECT_EQ(glecma_block_resize(w.agent, b, 200, 1000, nullptr, &fresh, nullptr), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(glecma_block_adopt(w.agent, b), GLECMA_BLOCK_DONE);
  glecma_block_retain(b);
  glecma_block_let_go(b);
  EXPECT_EQ(b->payer, GLECMA_PAYER_REGION);
  glecma_block_let_go(b);
  ASSERT_EQ(grheap_reclaim(w.heap), GRHEAP_OK);
  glecma_shared_blocks_sweep(w.agent);
  EXPECT_EQ(grcore_group_region_count(w.group), 0u);
  EXPECT_EQ(grcore_group_region_bytes(w.group), 0u);
  EXPECT_EQ(grcore_context_region_count(w.ctx), 0u);
}

TEST(Blocks, ASharedBlockMayBeEmptyAndKeepsTheCap) {
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_BUFFER_BYTES, 5000), GLECMA_OK);
  };
  World w(c);
  GLECMA_DataBlock * none = nullptr;
  for (uint64_t max : {GLECMA_BLOCK_FIXED, UINT64_C(0)}) {
    GLECMA_DataBlock * empty = make_shared(w.agent, 0, max);
    ASSERT_NE(empty, nullptr);
    EXPECT_EQ(glecma_block_length(empty, GLECMA_LENGTH_SEQ_CST), 0u);
    glecma_block_let_go(empty);
  }
  GLECMA_DataBlock * b = make_shared(w.agent, 10, 5000);
  ASSERT_NE(b, nullptr);
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_shared_block_new(w.agent, 5001, GLECMA_BLOCK_FIXED, &none, &f), GLECMA_BLOCK_OVER_CAP);
  EXPECT_STREQ(f.limit, "buffer_bytes");
  EXPECT_EQ(glecma_shared_block_new(w.agent, 10, 5001, &none, nullptr), GLECMA_BLOCK_OVER_CAP);
  EXPECT_EQ(none, nullptr);
  EXPECT_EQ(glecma_block_grow(w.agent, b, 5000, nullptr), GLECMA_BLOCK_DONE);
  glecma_block_let_go(b);
  // A region a host made may have a larger maximum than the cap.
  GRCORE_Region * region = nullptr;
  ASSERT_EQ(grcore_region_create(w.group, 10, 9000, &region), GRCORE_OK);
  ASSERT_EQ(glecma_shared_block_of(w.agent, region, &b, nullptr), GLECMA_BLOCK_DONE);
  grcore_region_release(region);
  f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_block_grow(w.agent, b, 5001, &f), GLECMA_BLOCK_OVER_CAP);
  EXPECT_STREQ(f.limit, "buffer_bytes");
  EXPECT_EQ(glecma_block_length(b, GLECMA_LENGTH_SEQ_CST), 10u);
  EXPECT_EQ(glecma_block_grow(w.agent, b, 5000, nullptr), GLECMA_BLOCK_DONE);
  glecma_block_let_go(b);
}

TEST(Blocks, AnAgentHasOneBlockForARegion) {
  World w(sharing());
  Neighbor n(w, GRCORE_CAPABILITY_SHARED_MEMORY);
  GLECMA_DataBlock * made = make_shared(w.agent, 64);
  ASSERT_NE(made, nullptr);
  GLECMA_DataBlock * again = nullptr;
  ASSERT_EQ(glecma_shared_block_of(w.agent, made->region, &again, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_EQ(again, made);
  EXPECT_EQ(grcore_context_region_count(w.ctx), 1u);
  GLECMA_DataBlock * theirs = nullptr;
  ASSERT_EQ(glecma_shared_block_of(n.agent, made->region, &theirs, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_NE(theirs, made);
  EXPECT_EQ(theirs->base, made->base);
  // Growth by one is seen by the other.
  GLECMA_DataBlock * wide = make_shared(n.agent, 8, 100);
  GLECMA_DataBlock * mine = nullptr;
  ASSERT_EQ(glecma_shared_block_of(w.agent, wide->region, &mine, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_EQ(glecma_block_grow(w.agent, mine, 90, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_EQ(glecma_block_length(wide, GLECMA_LENGTH_SEQ_CST), 90u);
  // A block a buffer still has outlives the sweep; one that nobody has does not.
  glecma_block_let_go(made);
  ASSERT_EQ(grheap_reclaim(w.heap), GRHEAP_OK);
  glecma_shared_blocks_sweep(w.agent);
  EXPECT_EQ(grcore_context_region_count(w.ctx), 2u);
  glecma_block_let_go(again);
  glecma_shared_blocks_sweep(w.agent);
  EXPECT_EQ(grcore_context_region_count(w.ctx), 2u) << "no collection has run since, so it need not look";
  ASSERT_EQ(grheap_reclaim(w.heap), GRHEAP_OK);
  glecma_shared_blocks_sweep(w.agent);
  EXPECT_EQ(grcore_context_region_count(w.ctx), 1u);
  EXPECT_EQ(grcore_group_region_count(w.group), 2u) << "the other agent has it";
  glecma_block_let_go(mine);
  glecma_block_let_go(wide);
  glecma_block_let_go(theirs);
}

TEST(Blocks, ARegionAContextMayNotAttachIsRefused) {
  World w; // granted nothing: it holds a region alone
  Neighbor n(w);
  World other;
  GLECMA_DataBlock * b = make_shared(w.agent, 64);
  ASSERT_NE(b, nullptr);
  GLECMA_DataBlock * none = nullptr;
  EXPECT_EQ(glecma_shared_block_of(n.agent, b->region, &none, nullptr), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(glecma_shared_block_of(other.agent, b->region, &none, nullptr), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(glecma_shared_block_of(w.agent, nullptr, &none, nullptr), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(none, nullptr);
  EXPECT_EQ(grcore_context_region_count(n.ctx), 0u);
  glecma_block_let_go(b);
}

// An agent that receives a region, drops it and allocates nothing else gives it back all the same: without that the
// cluster's limit refuses the agents beside it.
TEST(Blocks, RegionsCountTowardsTheCollectionsOfEveryAgentThatHasThem) {
  World w(sharing(steady()));
  Neighbor n(w, GRCORE_CAPABILITY_SHARED_MEMORY);
  const uint64_t mib = 1 << 20;
  ASSERT_EQ(grcore_group_set_memory_limit(w.group, 256 * mib), GRCORE_OK);
  uint64_t most = 0;
  for (int i = 0; i < 1000; i++) {
    GLECMA_DataBlock * mine = nullptr;
    ASSERT_EQ(glecma_shared_block_new(w.agent, mib, GLECMA_BLOCK_FIXED, &mine, nullptr), GLECMA_BLOCK_DONE) << i;
    GLECMA_DataBlock * theirs = nullptr;
    ASSERT_EQ(glecma_shared_block_of(n.agent, mine->region, &theirs, nullptr), GLECMA_BLOCK_DONE) << i;
    glecma_block_let_go(mine);
    glecma_block_let_go(theirs);
    most = std::max(most, grcore_group_region_bytes(w.group));
  }
  EXPECT_LE(most, 80 * mib);
  EXPECT_GE(glecma_external_stats(n.agent).pressed, 25u);
  EXPECT_LE(glecma_external_stats(n.agent).pressed, 40u);
  EXPECT_EQ(glecma_external_stats(w.agent).blocks_refused, 0u);
  // The growth counts for the agent that grows.
  uint64_t before = glecma_external_stats(n.agent).since_gc;
  ASSERT_LE(before, 31 * mib);
  uint64_t pressed = glecma_external_stats(n.agent).pressed;
  GLECMA_DataBlock * b = make_shared(n.agent, 0, 64 * mib);
  EXPECT_EQ(glecma_block_grow(n.agent, b, 40 * mib, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_EQ(glecma_external_stats(n.agent).pressed, pressed + 1);
  EXPECT_EQ(glecma_external_stats(n.agent).since_gc, 40 * mib);
  // What is held and in use raises the threshold, or an agent with a large region would collect for ever.
  ASSERT_EQ(grheap_collect(n.heap), GRHEAP_OK);
  pressed = glecma_external_stats(n.agent).pressed;
  GLECMA_DataBlock * next = make_shared(n.agent, 36 * mib);
  EXPECT_EQ(glecma_external_stats(n.agent).pressed, pressed);
  glecma_block_let_go(next);
  glecma_block_let_go(b);
}

// A source of region pages that refuses some of its calls.
struct Pages {
  int refuse_reserve = 0, refuse_commit = 0; // how many of the next calls
  int reserves = 0, commits = 0;
  GRCORE_RegionPages table{};
  Pages() {
    table.ctx = this;
    table.reserve = [](void * ctx, size_t size) -> void * {
      auto * p = static_cast<Pages *>(ctx);
      p->reserves++;
      if (p->refuse_reserve > 0) {
        p->refuse_reserve--;
        return nullptr;
      }
      const GRCORE_PageProvider * d = grcore_page_provider_default();
      return d->map(d->ctx, size);
    };
    table.commit = [](void * ctx, void *, size_t) {
      auto * p = static_cast<Pages *>(ctx);
      p->commits++;
      return p->refuse_commit > 0 ? (p->refuse_commit--, false) : true;
    };
    table.release = [](void *, void * at, size_t size) {
      const GRCORE_PageProvider * d = grcore_page_provider_default();
      d->unmap(d->ctx, at, size);
    };
  }
};

TEST(Blocks, PagesThatCannotBeHadAreOneAnswerAndATryAfterACollectionIsMade) {
  Pages pages;
  {
    World w(sharing(steady()));
    ASSERT_EQ(grcore_group_set_region_pages(w.group, &pages.table), GRCORE_OK);
    GLECMA_DataBlock * none = nullptr;
    const uint64_t group = grcore_group_memory_in_use(w.group);
    for (int * refuse : {&pages.refuse_reserve, &pages.refuse_commit}) {
      uint64_t collections = w.stats().collections;
      *refuse = 2;
      EXPECT_EQ(glecma_shared_block_new(w.agent, 100, 8 * kGranule, &none, nullptr), GLECMA_BLOCK_IMPOSSIBLE);
      EXPECT_EQ(*refuse, 0) << "the second try was not made";
      EXPECT_EQ(w.stats().collections, collections + 1);
      EXPECT_EQ(none, nullptr);
      EXPECT_EQ(grcore_group_memory_in_use(w.group), group);
      EXPECT_EQ(grcore_context_region_count(w.ctx), 0u);
    }
    EXPECT_EQ(glecma_external_stats(w.agent).blocks_refused, 2u);
    pages.refuse_reserve = 1;
    GLECMA_DataBlock * b = make_shared(w.agent, 100, 8 * kGranule);
    ASSERT_NE(b, nullptr);
    pages.refuse_commit = 2;
    const uint64_t bytes = grcore_group_region_bytes(w.group);
    EXPECT_EQ(glecma_block_grow(w.agent, b, 3 * kGranule, nullptr), GLECMA_BLOCK_IMPOSSIBLE);
    EXPECT_EQ(pages.refuse_commit, 0);
    EXPECT_EQ(glecma_block_length(b, GLECMA_LENGTH_SEQ_CST), 100u);
    EXPECT_EQ(grcore_group_region_bytes(w.group), bytes);
    pages.refuse_commit = 1;
    EXPECT_EQ(glecma_block_grow(w.agent, b, 3 * kGranule, nullptr), GLECMA_BLOCK_DONE);
    EXPECT_EQ(glecma_external_stats(w.agent).blocks_refused, 3u);
    // The cluster's limit: what the agent itself no longer uses makes the room.
    ASSERT_EQ(grcore_group_set_memory_limit(w.group, grcore_group_memory_in_use(w.group) + 2 * kGranule), GRCORE_OK);
    EXPECT_EQ(glecma_block_grow(w.agent, b, 8 * kGranule, nullptr), GLECMA_BLOCK_IMPOSSIBLE);
    EXPECT_EQ(glecma_shared_block_new(w.agent, 4 * kGranule, GLECMA_BLOCK_FIXED, &none, nullptr), GLECMA_BLOCK_IMPOSSIBLE);
    glecma_block_let_go(b);
    b = make_shared(w.agent, 4 * kGranule);
    glecma_block_let_go(b);
  }
  EXPECT_GT(pages.reserves, 0);
}

// Every small allocation beside the pages, refused in turn: an ordinary refusal with nothing left behind.
TEST(Blocks, ASharedBlocksSmallAllocationsAreRefusedAsSuch) {
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
    int small = 0, pages = 0;
    for (uint64_t at = 1;; at++) {
      World w(sharing(steady()));
      ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, kind, at), GLECMA_OK);
      GLECMA_DataBlock * b = nullptr;
      GLECMA_Failure f = GLECMA_FAILURE_INIT;
      GLECMA_BlockAnswer answer = glecma_shared_block_new(w.agent, 100, 200, &b, &f);
      if (answer == GLECMA_BLOCK_DONE) {
        glecma_block_let_go(b);
        break;
      }
      EXPECT_EQ(b, nullptr);
      EXPECT_EQ(grcore_context_region_count(w.ctx), 0u);
      EXPECT_EQ(grcore_group_region_count(w.group), 0u);
      if (answer == GLECMA_BLOCK_IMPOSSIBLE) {
        pages++;
      } else {
        small++;
        EXPECT_EQ(answer, kind == GLECMA_FAULT_OOM ? GLECMA_BLOCK_OOM : GLECMA_BLOCK_LIMIT);
        EXPECT_EQ(f.result, kind == GLECMA_FAULT_OOM ? GLECMA_ERR_OOM : GLECMA_ERR_LIMIT);
      }
      b = make_shared(w.agent, 100, 200); // and again: it works
      ASSERT_NE(b, nullptr);
      glecma_block_let_go(b);
    }
    EXPECT_EQ(pages, 1);
    EXPECT_EQ(small, kind == GLECMA_FAULT_OOM ? 2 : 1);
  }
  // The attachment itself: the context's own list is full, with a region a host attached, and the table is not.
  WorldConfig c = sharing(steady());
  c.reserve = 0;
  World w(c);
  std::vector<GLECMA_DataBlock *> live;
  for (int i = 0; i < 3; i++) {
    live.push_back(make_shared(w.agent, 1));
  }
  GRCORE_Region * region = nullptr;
  ASSERT_EQ(grcore_region_create(w.group, 1, 1, &region), GRCORE_OK);
  ASSERT_EQ(grcore_context_region_attach(w.ctx, region), GRCORE_OK);
  grcore_region_release(region);
  ASSERT_EQ(grcore_region_create(w.group, 1, 1, &region), GRCORE_OK);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
  GLECMA_DataBlock * none = nullptr;
  EXPECT_EQ(glecma_shared_block_of(w.agent, region, &none, nullptr), GLECMA_BLOCK_LIMIT);
  EXPECT_EQ(none, nullptr);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
  ASSERT_EQ(glecma_shared_block_of(w.agent, region, &none, nullptr), GLECMA_BLOCK_DONE);
  grcore_region_release(region);
  live.push_back(none);
  for (GLECMA_DataBlock * b : live) {
    glecma_block_let_go(b);
  }
}

// A block that others hold past its agent, freed by another thread.
TEST(Blocks, ASharedBlockOutlivesItsAgent) {
  World w(sharing());
  GLECMA_DataBlock * b = nullptr;
  {
    Neighbor n(w, GRCORE_CAPABILITY_SHARED_MEMORY);
    b = make_shared(n.agent, 64);
    ASSERT_NE(b, nullptr);
  }
  EXPECT_EQ(grcore_group_region_count(w.group), 1u);
  b->base[3] = 7;
  std::thread([&] { glecma_block_release(b); }).join();
  EXPECT_EQ(grcore_group_region_count(w.group), 0u);
}

/* ---- A host's table ----------------------------------------------------- */

struct HostMemory {
  std::vector<uint8_t> bytes;
  std::vector<uint8_t> moved;
  int released = 0;
  int resized = 0;
  bool refuse = false;
};

GLECMA_DataBlockOps host_ops() {
  GLECMA_DataBlockOps ops{};
  ops.struct_size = sizeof(ops);
  ops.release = [](void * user, void *, size_t) { static_cast<HostMemory *>(user)->released++; };
  ops.resize = [](void * user, GLECMA_DataBlock * block, size_t length) {
    auto * m = static_cast<HostMemory *>(user);
    m->resized++;
    if (m->refuse) {
      return GLECMA_BLOCK_REFUSED;
    }
    m->moved.assign(length + GLECMA_BLOCK_PAD, 0);
    memcpy(m->moved.data(), block->base, block->length < length ? block->length : length);
    EXPECT_FALSE(glecma_block_set_storage(block, m->moved.data(), 100, 99));
    EXPECT_FALSE(glecma_block_set_storage(block, nullptr, 0, 8));
    EXPECT_TRUE(glecma_block_set_storage(block, m->moved.data(), length, m->moved.size()));
    return GLECMA_BLOCK_DONE;
  };
  ops.grow = [](void * user, GLECMA_DataBlock *, size_t) {
    static_cast<HostMemory *>(user)->resized++;
    return GLECMA_BLOCK_DONE;
  };
  return ops;
}

TEST(Blocks, AHostsBlockIsResizedByItsTableAndMayMove) {
  World w;
  HostMemory m;
  m.bytes.assign(64, 0x11);
  GLECMA_DataBlockOps ops = host_ops();
  GLECMA_DataBlock * b = nullptr;
  ASSERT_EQ(glecma_block_new_host(w.agent, &ops, &m, m.bytes.data(), 50, 64, &b, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_EQ(external(w), 0u) << "a host pays for its own memory";
  EXPECT_EQ(resize(w, b, 5000, 10000), GLECMA_BLOCK_DONE);
  EXPECT_EQ(m.resized, 1) << "the table was not asked";
  EXPECT_EQ(b->base, m.moved.data());
  EXPECT_EQ(b->length, 5000u);
  EXPECT_TRUE(all_are(b->base, 0, 50, 0x11));
  m.refuse = true;
  EXPECT_EQ(resize(w, b, 10, 10000), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(m.resized, 2);
  EXPECT_EQ(b->length, 5000u);
  EXPECT_EQ(glecma_block_grow(w.agent, b, 6000, nullptr), GLECMA_BLOCK_REFUSED) << "it is not shared";
  EXPECT_EQ(m.resized, 2);
  EXPECT_EQ(m.released, 0);
  glecma_block_let_go(b);
  EXPECT_EQ(m.released, 1);
}

TEST(Blocks, AMemberPastTheTablesSizeIsAbsent) {
  World w;
  HostMemory m;
  m.bytes.assign(64, 0);
  GLECMA_DataBlockOps ops = host_ops();
  ops.struct_size = offsetof(GLECMA_DataBlockOps, resize);
  GLECMA_DataBlock * b = nullptr;
  ASSERT_EQ(glecma_block_new_host(w.agent, &ops, &m, m.bytes.data(), 0, 64, &b, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_EQ(resize(w, b, 10, 100), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(m.resized, 0);
  glecma_block_let_go(b);
  EXPECT_EQ(m.released, 1);
  // Storage or a table that breaks the rule stays the caller's.
  b = nullptr;
  EXPECT_EQ(glecma_block_new_host(w.agent, nullptr, &m, m.bytes.data(), 0, 64, &b, nullptr), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(glecma_block_new_host(w.agent, &ops, &m, m.bytes.data(), 0, 7, &b, nullptr), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(glecma_block_new_host(w.agent, &ops, &m, nullptr, 0, 64, &b, nullptr), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(glecma_block_new_host(w.agent, &ops, &m, m.bytes.data(), 65, 64, &b, nullptr), GLECMA_BLOCK_REFUSED);
  ops.struct_size = 0;
  EXPECT_EQ(glecma_block_new_host(w.agent, &ops, &m, m.bytes.data(), 0, 64, &b, nullptr), GLECMA_BLOCK_REFUSED);
  EXPECT_EQ(b, nullptr);
  EXPECT_EQ(m.released, 1);
}

/* ---- The collector ----------------------------------------------------- */

TEST(Blocks, ExternalBytesBringOnACollection) {
  World w(steady());
  const uint64_t mib = 1 << 20;
  uint64_t collections = w.stats().collections;
  std::vector<GLECMA_DataBlock *> live;
  for (int i = 0; i < 31; i++) {
    live.push_back(make(w, mib));
  }
  EXPECT_EQ(w.stats().collections, collections);
  EXPECT_EQ(glecma_external_stats(w.agent).since_gc, external(w));
  live.push_back(make(w, mib));
  EXPECT_EQ(w.stats().collections, collections + 1);
  EXPECT_EQ(glecma_external_stats(w.agent).pressed, 1u);
  EXPECT_EQ(glecma_external_stats(w.agent).since_gc, live.back()->charged) << "the count starts again";
  // What survived is the threshold once it is more than the constant.
  for (int i = 0; i < 32; i++) {
    live.push_back(make(w, 2 * mib));
  }
  uint64_t pressed = glecma_external_stats(w.agent).pressed;
  uint64_t survived = external(w);
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  ASSERT_EQ(glecma_external_stats(w.agent).since_gc, 0u);
  uint64_t taken = 0;
  while (glecma_external_stats(w.agent).pressed == pressed && taken < 3 * survived) {
    live.push_back(make(w, mib));
    taken += live.back()->charged;
  }
  EXPECT_GT(taken, survived);
  EXPECT_LT(taken, survived + 2 * (mib + 4096));
  for (GLECMA_DataBlock * b : live) {
    glecma_block_let_go(b);
  }
}

// How many times pressure collected while 100 blocks of a mebibyte were taken and dropped, with `between` run after each.
template <typename F>
std::vector<uint64_t> pressed_at(F between) {
  World w(deterministic());
  std::vector<uint64_t> at;
  for (uint64_t i = 0; i < 100; i++) {
    uint64_t pressed = glecma_external_stats(w.agent).pressed;
    GLECMA_DataBlock * b = make(w, 1 << 20);
    if (glecma_external_stats(w.agent).pressed != pressed) {
      at.push_back(i);
    }
    between(w);
    glecma_block_let_go(b);
  }
  return at;
}

TEST(Blocks, ADeterministicScheduleFollowsWhatWasAllocatedAlone) {
  std::vector<uint64_t> plain = pressed_at([](World &) {});
  EXPECT_EQ(plain.size(), 3u);
  // A collection that a budget or a host brings on decides nothing, and must not move the next one that does.
  EXPECT_EQ(pressed_at([](World & w) { ASSERT_EQ(grheap_reclaim(w.heap), GRHEAP_OK); }), plain);
  EXPECT_EQ(pressed_at([](World & w) {
    GLECMA_DataBlock * none = nullptr;
    ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, GLECMA_FAULT_BUDGET, 1), GLECMA_OK);
    ASSERT_EQ(glecma_block_new(w.agent, 100, GLECMA_BLOCK_FIXED, &none, nullptr), GLECMA_BLOCK_IMPOSSIBLE);
  }),
      plain);
}

// A list with one weak entry, whose object nothing else holds.
GLECMA_Handle weak_entry(World & w) {
  GLECMA_Handle list = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_weak_list_new(w.agent, glecma_cell_dependents_type(), 4, &list, nullptr), GLECMA_OK);
  Scope inner(w.agent);
  GLECMA_Handle object = GLECMA_NO_HANDLE, null = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_handle_new(w.agent, GLECMA_NULL, &null, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_object_new(w.agent, 0, null, &object, nullptr), GLECMA_OK);
  glecma_weak_list_append(w.agent, get(w.agent, list), get(w.agent, object));
  return list;
}

TEST(Blocks, ARefusalClearsNoWeakReferenceInADeterministicContextAndPressureDoes) {
  World w(deterministic());
  Scope scope(w.agent);
  GLECMA_Handle list = weak_entry(w);
  auto live = [&] { return glecma_weak_list_live(w.agent, get(w.agent, list)); };
  ASSERT_EQ(live(), 1u);
  GLECMA_DataBlock * none = nullptr;
  uint64_t collections = w.stats().collections;
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
    ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, kind, kind == GLECMA_FAULT_OOM ? 2 : 1), GLECMA_OK);
    ASSERT_EQ(glecma_block_new(w.agent, 100, GLECMA_BLOCK_FIXED, &none, nullptr), GLECMA_BLOCK_IMPOSSIBLE);
  }
  EXPECT_GE(w.stats().collections, collections + 2) << "nothing was collected, so this sees nothing";
  EXPECT_EQ(live(), 1u) << "when a weak reference clears depends on the host's memory";
  // An adoption the budget refuses collects as well.
  GLECMA_DataBlock * b = make(w, 1 << 20);
  glecma_block_to_flight(b);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx) + 100000), GRCORE_OK);
  EXPECT_EQ(glecma_block_adopt(w.agent, b), GLECMA_BLOCK_IMPOSSIBLE);
  EXPECT_EQ(live(), 1u);
  glecma_block_release(b);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
  b = make(w, GLECMA_EXTERNAL_PRESSURE_BYTES);
  EXPECT_EQ(live(), 0u) << "the pressure collection decides";
  glecma_block_let_go(b);
}

}  // namespace
int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
