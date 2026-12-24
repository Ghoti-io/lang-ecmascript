// SPDX-License-Identifier: LGPL-3.0-only
//
// ArrayBuffer objects (src/object/buffer_object.h) and the element layer
// (src/buffer/element.h, convert.h): the object's end and its block's payer,
// detachment and its key, resizing through the object, the pressure of
// buffers that are dropped, what an image refuses; then every kind's bits to
// a value and back, a NaN's payload, the mask, accesses with no room, copies
// that overlap, and a shared region read and written by two threads.

#include "../agent_fixture.h"
#include "../object_helpers.h"

#include "buffer/convert.h"
#include "buffer/element.h"
#include "object/buffer_object.h"
#include "object/function.h"
#include "object/object.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/region.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-heap/image.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

using namespace glecma_test;

namespace {

GLECMA_Handle make(World & w, uint64_t length, uint64_t max = GLECMA_BLOCK_FIXED) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_BlockAnswer answer = GLECMA_BLOCK_OOM;
  EXPECT_EQ(glecma_array_buffer_create(w.agent, GLECMA_NO_HANDLE, length, max, &h, &answer, nullptr), GLECMA_OK);
  EXPECT_EQ(answer, GLECMA_BLOCK_DONE);
  return h;
}

GLECMA_DataBlock * block_of(World & w, GLECMA_Handle h) { return glecma_buffer_block(w.agent, get(w.agent, h)); }

uint64_t external(const World & w) { return grcore_context_memory_external(w.ctx); }

double as_double(uint64_t bits) {
  double d;
  std::memcpy(&d, &bits, sizeof(d));
  return d;
}

uint64_t bits_of(double d) {
  uint64_t bits;
  std::memcpy(&bits, &d, sizeof(bits));
  return bits;
}

/* ---- The object -------------------------------------------------------- */

TEST(Buffers, ABufferIsAnOrdinaryObjectWithABlock) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle proto = new_object(w.agent);
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_BlockAnswer answer = GLECMA_BLOCK_OOM;
  ASSERT_EQ(glecma_array_buffer_create(w.agent, proto, 10, 20, &h, &answer, nullptr), GLECMA_OK);
  ASSERT_EQ(answer, GLECMA_BLOCK_DONE);
  EXPECT_TRUE(glecma_value_is_array_buffer(w.agent, get(w.agent, h)));
  EXPECT_FALSE(glecma_value_is_array_buffer(w.agent, get(w.agent, proto)));
  EXPECT_FALSE(glecma_value_is_array_buffer(w.agent, GLECMA_UNDEFINED));
  EXPECT_EQ(glecma_buffer_max_length(w.agent, get(w.agent, h)), 20u);
  EXPECT_EQ(block_of(w, h)->length, 10u);
  EXPECT_TRUE(put(w.agent, h, name_key(w.agent, "x"), 5));
  EXPECT_TRUE(put(w.agent, h, index_key(w.agent, 3), 6)) << "an index of a buffer is an ordinary property";
  EXPECT_EQ(get_value(w.agent, h, index_key(w.agent, 3)), glecma_number_from_int32(6));
  EXPECT_EQ(block_of(w, h)->base[3], 0);
  EXPECT_EQ(glecma_buffer_block(w.agent, get(w.agent, proto)), nullptr);
  EXPECT_EQ(glecma_buffer_max_length(w.agent, get(w.agent, proto)), GLECMA_BLOCK_FIXED);
}

TEST(Buffers, CollectingABufferFreesItsBlock) {
  World w;
  {
    Scope scope(w.agent);
    GLECMA_Handle kept = make(w, 5000);
    {
      Scope inner(w.agent);
      make(w, 7000);
      GLECMA_Handle bare = make(w, 100);
      GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
      ASSERT_EQ(glecma_buffer_detach(w.agent, bare, nullptr, &out, nullptr), GLECMA_OK);
    }
    EXPECT_GT(external(w), 12000u);
    collect(w);
    EXPECT_EQ(external(w), block_of(w, kept)->charged) << "the dropped buffer's block is still paid for";
    EXPECT_EQ(block_of(w, kept)->length, 5000u);
  }
  collect(w);
  EXPECT_EQ(external(w), 0u);
}

TEST(Buffers, ABlockRetainedPastItsBufferIsPaidForInFlight) {
  World w;
  GLECMA_DataBlock * b = nullptr;
  uint64_t group = grcore_group_memory_in_use(w.group);
  {
    Scope scope(w.agent);
    GLECMA_Handle h = make(w, 5000);
    b = block_of(w, h);
    std::memset(b->base, 0x5A, 5000);
    glecma_block_retain(b);
  }
  collect(w);
  EXPECT_EQ(b->payer, GLECMA_PAYER_IN_FLIGHT);
  EXPECT_EQ(external(w), 0u) << "the context still pays for a block it cannot reach";
  EXPECT_EQ(grcore_group_memory_in_use(w.group), group + b->charged);
  EXPECT_EQ(b->base[4999], 0x5A);
  glecma_block_release(b);
  EXPECT_EQ(grcore_group_memory_in_use(w.group), group);
}

TEST(Buffers, ABlockThatCannotBeHadLeavesNoObjectAndIsAnAnswer) {
  World w;
  Scope scope(w.agent);
  for (int i = 0; i < 2; i++) {
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    GLECMA_BlockAnswer answer = GLECMA_BLOCK_DONE;
    ASSERT_EQ(glecma_array_buffer_create(w.agent, GLECMA_NO_HANDLE, GLECMA_BLOCK_IMPOSSIBLE_BYTES, GLECMA_BLOCK_FIXED,
                  &h, &answer, nullptr),
        GLECMA_OK);
    EXPECT_EQ(answer, GLECMA_BLOCK_IMPOSSIBLE);
    EXPECT_EQ(h, GLECMA_NO_HANDLE);
  }
  // Every small allocation of the operation, refused: the answer is out of memory or the RangeError, and the same call
  // then succeeds.
  int refused = 0, impossible = 0;
  for (uint64_t n = 1; n < 100; n++) {
    ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, GLECMA_FAULT_OOM, n), GLECMA_OK);
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    GLECMA_BlockAnswer answer = GLECMA_BLOCK_DONE;
    GLECMA_Result r = glecma_array_buffer_create(w.agent, GLECMA_NO_HANDLE, 100, GLECMA_BLOCK_FIXED, &h, &answer, nullptr);
    if (r == GLECMA_OK && answer == GLECMA_BLOCK_DONE) {
      break;
    }
    EXPECT_EQ(h, GLECMA_NO_HANDLE);
    refused += r != GLECMA_OK;
    impossible += r == GLECMA_OK;
    EXPECT_EQ(r == GLECMA_OK, glecma_agent_alloc_fault_hit_block(w.agent));
  }
  ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, GLECMA_FAULT_NONE, 0), GLECMA_OK);
  EXPECT_GE(refused, 2);
  EXPECT_EQ(impossible, 1);
  collect(w);
  EXPECT_LE(external(w), 200u + sizeof(GLECMA_DataBlock));
}

/* ---- Detaching --------------------------------------------------------- */

TEST(Buffers, ADetachedBufferHasNoBytesAndKeepsItsMaximum) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle h = make(w, 10, 20);
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  for (int i = 0; i < 2; i++) {
    ASSERT_EQ(glecma_buffer_detach(w.agent, h, nullptr, &out, nullptr), GLECMA_OK);
    EXPECT_EQ(out.completion, GLECMA_DONE) << "the edition has no step that refuses a buffer detached already";
    EXPECT_EQ(block_of(w, h), nullptr);
  }
  EXPECT_EQ(external(w), 0u);
  EXPECT_EQ(glecma_buffer_max_length(w.agent, get(w.agent, h)), 20u);
  EXPECT_EQ(glecma_buffer_resize(w.agent, h, 5, nullptr, nullptr), GLECMA_BLOCK_REFUSED);
  GLECMA_Witness none = glecma_witness_of_block(block_of(w, h), GLECMA_LENGTH_SEQ_CST);
  EXPECT_TRUE(none.out_of_bounds);
  EXPECT_EQ(none.length, 0u);
  GLECMA_DataBlock * taken = nullptr;
  ASSERT_EQ(glecma_buffer_take(w.agent, h, nullptr, &taken, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(taken, nullptr);
}

TEST(Buffers, ADetachMustPresentTheBlocksKey) {
  World w;
  Scope scope(w.agent);
  static int key, other;
  std::vector<uint8_t> bytes(64, 1);
  int released = 0;
  GLECMA_DataBlockOps ops{};
  ops.struct_size = sizeof(ops);
  ops.release = [](void * user, void *, size_t) { ++*static_cast<int *>(user); };
  ops.detach_key = &key;
  GLECMA_DataBlock * b = nullptr;
  ASSERT_EQ(glecma_block_new_host(w.agent, &ops, &released, bytes.data(), 32, 64, &b, nullptr), GLECMA_BLOCK_DONE);
  GLECMA_Handle h;
  ASSERT_EQ(glecma_array_buffer_of_block(w.agent, GLECMA_NO_HANDLE, b, GLECMA_BLOCK_FIXED, &h, nullptr), GLECMA_OK);
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  for (const void * wrong : {static_cast<const void *>(nullptr), static_cast<const void *>(&other)}) {
    ASSERT_EQ(glecma_buffer_detach(w.agent, h, wrong, &out, nullptr), GLECMA_OK);
    ASSERT_EQ(out.completion, GLECMA_THREW);
    EXPECT_EQ(glecma_error_code(w.agent, glecma_agent_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION)),
        static_cast<uint32_t>(GLECMA_ERROR_CODE_BUFFER_DETACH_KEY));
    GLECMA_DataBlock * taken = b;
    ASSERT_EQ(glecma_buffer_take(w.agent, h, wrong, &taken, &out, nullptr), GLECMA_OK);
    EXPECT_EQ(out.completion, GLECMA_THREW);
    EXPECT_EQ(taken, nullptr);
    EXPECT_EQ(block_of(w, h), b) << "a refused detach changed the buffer";
  }
  ASSERT_EQ(glecma_buffer_detach(w.agent, h, &key, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(out.completion, GLECMA_DONE);
  EXPECT_EQ(released, 1);
  ASSERT_EQ(glecma_buffer_detach(w.agent, h, &other, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(out.completion, GLECMA_DONE) << "with no block there is no key to compare";
  // An engine block's key is undefined.
  h = make(w, 1);
  ASSERT_EQ(glecma_buffer_detach(w.agent, h, &other, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(out.completion, GLECMA_THREW);
}

TEST(Buffers, ATakenBlockIsTheTakersAndInFlight) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle h = make(w, 100);
  GLECMA_DataBlock * b = block_of(w, h);
  std::memset(b->base, 9, 100);
  GLECMA_DataBlock * taken = nullptr;
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_buffer_take(w.agent, h, nullptr, &taken, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(taken, b);
  EXPECT_EQ(block_of(w, h), nullptr);
  EXPECT_EQ(taken->payer, GLECMA_PAYER_IN_FLIGHT);
  EXPECT_EQ(external(w), 0u);
  ASSERT_EQ(glecma_block_adopt(w.agent, taken), GLECMA_BLOCK_DONE);
  GLECMA_Handle again;
  ASSERT_EQ(glecma_array_buffer_of_block(w.agent, GLECMA_NO_HANDLE, taken, GLECMA_BLOCK_FIXED, &again, nullptr), GLECMA_OK);
  EXPECT_EQ(external(w), b->charged);
  EXPECT_EQ(block_of(w, again)->base[99], 9);
  EXPECT_EQ(glecma_buffer_move_out(w.agent, get(w.agent, again)), b);
  EXPECT_EQ(external(w), b->charged) << "a move changes no payer";
  EXPECT_EQ(glecma_buffer_move_out(w.agent, get(w.agent, again)), nullptr);
  glecma_block_let_go(b);
}

/* ---- Resizing ---------------------------------------------------------- */

TEST(Buffers, ResizingABufferWhoseBlockIsHeldGivesItANewOne) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle h = make(w, 100, 1 << 20);
  GLECMA_DataBlock * b = block_of(w, h);
  std::memset(b->base, 7, 100);
  EXPECT_EQ(glecma_buffer_resize(w.agent, h, 50, nullptr, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_EQ(glecma_buffer_resize(w.agent, h, 1 << 19, nullptr, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_EQ(block_of(w, h), b) << "no other holds it, so it is the block that grows";
  EXPECT_EQ(b->base[49], 7);
  EXPECT_EQ(b->base[50], 0) << "what a shrink gave up came back";
  glecma_block_retain(b);
  EXPECT_EQ(glecma_buffer_resize(w.agent, h, 1 << 20, nullptr, nullptr), GLECMA_BLOCK_DONE);
  GLECMA_DataBlock * fresh = block_of(w, h);
  ASSERT_NE(fresh, b);
  EXPECT_EQ(fresh->base[49], 7);
  EXPECT_EQ(fresh->length, size_t{1} << 20);
  EXPECT_EQ(b->length, size_t{1} << 19);
  EXPECT_EQ(b->payer, GLECMA_PAYER_IN_FLIGHT);
  EXPECT_EQ(external(w), fresh->charged);
  glecma_block_release(b);
}

TEST(Buffers, ABufferDetachedWhileItsResizeCopiesStaysDetached) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle h = make(w, 1 << 20, 1 << 22);
  GLECMA_DataBlock * b = block_of(w, h);
  glecma_block_retain(b);
  struct Ctx {
    GLECMA_Agent * agent;
    GLECMA_Handle buffer;
    int polls;
  } ctx{w.agent, h, 0};
  GLECMA_WorkPoll poll{};
  poll.context = &ctx;
  poll.work = [](void * p, uint64_t) {
    auto * c = static_cast<Ctx *>(p);
    if (c->polls++ == 1) {
      GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
      EXPECT_EQ(glecma_buffer_detach(c->agent, c->buffer, nullptr, &out, nullptr), GLECMA_OK);
    }
    return true;
  };
  EXPECT_EQ(glecma_buffer_resize(w.agent, h, 1 << 22, &poll, nullptr), GLECMA_BLOCK_DONE);
  EXPECT_GT(ctx.polls, 1) << "the copy did not poll, so this sees nothing";
  EXPECT_EQ(block_of(w, h), nullptr);
  EXPECT_EQ(external(w), 0u);
  EXPECT_EQ(gcu_atomic_size_load(&b->refs), 1u);
  glecma_block_release(b);
}

/* ---- The collector ----------------------------------------------------- */

TEST(Buffers, DroppedBuffersAreCollectedBeforeTheyFillTheMachine) {
  World w(steady());
  uint64_t most = 0;
  for (int i = 0; i < 4096; i++) {
    Scope scope(w.agent);
    make(w, 1 << 20);
    most = std::max(most, external(w));
  }
  EXPECT_LT(most, UINT64_C(64) << 20);
  EXPECT_GE(glecma_external_stats(w.agent).pressed, 100u);
}

TEST(Buffers, AdoptedBuffersPressTheCollectorToo) {
  World w(steady());
  GRCORE_Context * ctx = nullptr;
  GRHEAP_Heap * heap = nullptr;
  GLECMA_Agent * sender = nullptr;
  ASSERT_EQ(grcore_context_create(w.group, nullptr, &ctx), GRCORE_OK);
  ASSERT_EQ(grheap_heap_create(ctx, nullptr, &heap), GRHEAP_OK);
  ASSERT_EQ(glecma_agent_attach(ctx, nullptr, &sender), GLECMA_OK);
  uint64_t most = 0;
  for (int i = 0; i < 512; i++) {
    GLECMA_DataBlock * b = nullptr;
    ASSERT_EQ(glecma_block_new(sender, 1 << 20, GLECMA_BLOCK_FIXED, &b, nullptr), GLECMA_BLOCK_DONE);
    glecma_block_to_flight(b);
    Scope scope(w.agent);
    ASSERT_EQ(glecma_block_adopt(w.agent, b), GLECMA_BLOCK_DONE);
    GLECMA_Handle h;
    ASSERT_EQ(glecma_array_buffer_of_block(w.agent, GLECMA_NO_HANDLE, b, GLECMA_BLOCK_FIXED, &h, nullptr), GLECMA_OK);
    most = std::max(most, external(w));
  }
  EXPECT_LT(most, UINT64_C(64) << 20);
  EXPECT_GE(glecma_external_stats(w.agent).pressed, 10u);
  EXPECT_EQ(grcore_context_destroy(ctx), GRCORE_OK);
}

// A buffer over a region is of the other brand, and its end is the table's to see.
TEST(Buffers, CollectingASharedBufferLetsGoOfItsRegion) {
  WorldConfig c;
  c.capabilities = GRCORE_CAPABILITY_SHARED_MEMORY;
  World w(c);
  {
    Scope scope(w.agent);
    GLECMA_Handle h = GLECMA_NO_HANDLE, again = GLECMA_NO_HANDLE;
    GLECMA_BlockAnswer answer = GLECMA_BLOCK_IMPOSSIBLE;
    ASSERT_EQ(glecma_shared_buffer_create(w.agent, GLECMA_NO_HANDLE, 40, 90, &h, &answer, nullptr), GLECMA_OK);
    ASSERT_EQ(answer, GLECMA_BLOCK_DONE);
    EXPECT_TRUE(glecma_value_is_shared_buffer(w.agent, get(w.agent, h)));
    EXPECT_FALSE(glecma_value_is_array_buffer(w.agent, get(w.agent, h)));
    EXPECT_TRUE(glecma_value_is_ordinary_object(w.agent, get(w.agent, h)));
    EXPECT_EQ(glecma_buffer_max_length(w.agent, get(w.agent, h)), 90u);
    // Another object over the region: one block, so the two are the same memory.
    GLECMA_DataBlock * block = nullptr;
    ASSERT_EQ(glecma_shared_block_of(w.agent, glecma_buffer_block(w.agent, get(w.agent, h))->region, &block, nullptr), GLECMA_BLOCK_DONE);
    ASSERT_EQ(glecma_shared_buffer_of_block(w.agent, GLECMA_NO_HANDLE, block, 90, &again, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_buffer_block(w.agent, get(w.agent, again)), glecma_buffer_block(w.agent, get(w.agent, h)));
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    glecma_shared_blocks_sweep(w.agent);
    EXPECT_EQ(grcore_group_region_count(w.group), 1u);
  }
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  glecma_shared_blocks_sweep(w.agent);
  EXPECT_EQ(grcore_group_region_count(w.group), 0u);
  // One that dies with its context.
  Scope scope(w.agent);
  GLECMA_Handle last = GLECMA_NO_HANDLE;
  GLECMA_BlockAnswer answer = GLECMA_BLOCK_IMPOSSIBLE;
  ASSERT_EQ(glecma_shared_buffer_create(w.agent, GLECMA_NO_HANDLE, 40, GLECMA_BLOCK_FIXED, &last, &answer, nullptr), GLECMA_OK);
}

/* ---- Images ------------------------------------------------------------ */

TEST(Buffers, ABlockThatBytesCannotMakeAgainRefusesTheImage) {
  for (int which = 0; which < 3; which++) {
    World w;
    std::vector<uint8_t> bytes(64, 1);
    static int key;
    GLECMA_DataBlockOps ops{};
    ops.struct_size = sizeof(ops);
    ops.release = [](void *, void *, size_t) {};
    ops.detach_key = &key;
    {
      Scope scope(w.agent);
      GLECMA_DataBlock * b = nullptr;
      if (which == 0) {
        ASSERT_EQ(glecma_block_new(w.agent, 32, GLECMA_BLOCK_FIXED, &b, nullptr), GLECMA_BLOCK_DONE);
      } else if (which == 1) {
        ASSERT_EQ(glecma_block_new_host(w.agent, &ops, nullptr, bytes.data(), 32, 64, &b, nullptr), GLECMA_BLOCK_DONE);
      } else {
        GRCORE_Region * region = nullptr;
        ASSERT_EQ(grcore_region_create(w.group, 100, 100, &region), GRCORE_OK);
        ASSERT_EQ(glecma_shared_block_of(w.agent, region, &b, nullptr), GLECMA_BLOCK_DONE);
        grcore_region_release(region);
      }
      GLECMA_Handle h;
      ASSERT_EQ((which == 2 ? glecma_shared_buffer_of_block : glecma_array_buffer_of_block)(w.agent, GLECMA_NO_HANDLE, b,
                    GLECMA_BLOCK_FIXED, &h, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_agent_set_root(w.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(w.agent, h)), GLECMA_OK);
    }
    GRHEAP_Image * image = nullptr;
    GRHEAP_Result r = grheap_image_take(w.heap, nullptr, &image);
    if (which == 0) {
      EXPECT_EQ(r, GRHEAP_OK) << "the control";
      grheap_image_release(image);
      continue;
    }
    EXPECT_EQ(r, GRHEAP_ERR_INVALID);
    ASSERT_NE(glecma_buffer_block(w.agent, glecma_agent_root(w.agent, GLECMA_ROOT_PERSISTENT_TABLE)), nullptr)
        << "a refused take changed the object";
  }
}

/* ---- Bits and values --------------------------------------------------- */

TEST(BufferElements, EveryNaNIsTheOneNaNOnceItIsAValue) {
  const uint64_t one = glecma_number(std::numeric_limits<double>::quiet_NaN());
  int seen = 0;
  for (uint64_t sign : {UINT64_C(0), UINT64_C(1) << 63}) {
    // Quiet and signaling, the payload's ends, and every value of the bits a tagged word is told by.
    for (uint64_t top = 0; top < 0x10000 / 0x8; top++) {
      const uint64_t bits = sign | UINT64_C(0x7FF0000000000000) | (top << 39) | (top == 0 ? 1u : 0x7Fu);
      ASSERT_TRUE(std::isnan(as_double(bits)));
      ASSERT_EQ(glecma_raw_to_number(GLECMA_KIND_FLOAT64, bits), one) << std::hex << bits;
      seen++;
    }
    for (uint32_t payload : {UINT32_C(1), UINT32_C(0x3FFFFF), UINT32_C(0x400000), UINT32_C(0x7FFFFF), UINT32_C(0x5A5A5A)}) {
      ASSERT_EQ(glecma_raw_to_number(GLECMA_KIND_FLOAT32, (sign >> 32) | UINT32_C(0x7F800000) | payload), one);
      seen++;
    }
    for (uint32_t payload = 1; payload < 0x400; payload++) {
      ASSERT_EQ(glecma_raw_to_number(GLECMA_KIND_FLOAT16, (sign >> 48) | 0x7C00u | payload), one);
      seen++;
    }
  }
  EXPECT_GT(seen, 18000);
  EXPECT_TRUE(glecma_value_is_number(one));
}

TEST(BufferElements, EachKindReadsWhatItsBitsAre) {
  struct Row {
    GLECMA_ElementKind kind;
    uint64_t bits;
    double value;
  };
  const Row rows[] = {{GLECMA_KIND_INT8, 0x80, -128}, {GLECMA_KIND_INT8, 0x7F, 127}, {GLECMA_KIND_UINT8, 0xFF, 255},
      {GLECMA_KIND_UINT8_CLAMPED, 0xFF, 255}, {GLECMA_KIND_INT16, 0x8000, -32768}, {GLECMA_KIND_UINT16, 0xFFFF, 65535},
      {GLECMA_KIND_INT32, 0x80000000u, -2147483648.0}, {GLECMA_KIND_UINT32, 0xFFFFFFFFu, 4294967295.0},
      {GLECMA_KIND_FLOAT16, 0x3C00, 1}, {GLECMA_KIND_FLOAT16, 0x0001, std::ldexp(1.0, -24)},
      {GLECMA_KIND_FLOAT16, 0xFC00, -std::numeric_limits<double>::infinity()}, {GLECMA_KIND_FLOAT32, 0x3F800000, 1},
      {GLECMA_KIND_FLOAT32, 0x00000001, std::ldexp(1.0, -149)}, {GLECMA_KIND_FLOAT64, bits_of(0.1), 0.1}};
  for (const Row & r : rows) {
    EXPECT_EQ(glecma_number_value(glecma_raw_to_number(r.kind, r.bits)), r.value) << r.kind;
    EXPECT_EQ(glecma_value_to_raw(r.kind, glecma_number(r.value)), r.bits) << r.kind;
  }
  EXPECT_EQ(bits_of(glecma_number_value(glecma_raw_to_number(GLECMA_KIND_FLOAT16, 0x8000))), bits_of(-0.0));
  EXPECT_EQ(bits_of(glecma_number_value(glecma_raw_to_number(GLECMA_KIND_FLOAT32, 0x80000000u))), bits_of(-0.0));
  World w;
  Scope scope(w.agent);
  bool lossless = false;
  GLECMA_Handle h;
  ASSERT_EQ(glecma_raw_to_value(w.agent, GLECMA_KIND_BIGINT64, UINT64_MAX, &h, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_bigint_value_to_int64(get(w.agent, h), &lossless), -1);
  EXPECT_TRUE(lossless);
  EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_BIGINT64, get(w.agent, h)), UINT64_MAX);
  EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_BIGUINT64, get(w.agent, h)), UINT64_MAX) << "modulo 2^64";
  ASSERT_EQ(glecma_raw_to_value(w.agent, GLECMA_KIND_BIGUINT64, UINT64_MAX, &h, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_bigint_value_to_uint64(get(w.agent, h), &lossless), UINT64_MAX);
  EXPECT_TRUE(lossless);
  ASSERT_EQ(glecma_raw_to_value(w.agent, GLECMA_KIND_INT8, 0xFF, &h, nullptr), GLECMA_OK);
  EXPECT_EQ(get(w.agent, h), glecma_number_from_int32(-1));
}

TEST(BufferElements, ANumberIsStoredModuloTheWidthOrClampedToEven) {
  struct Row {
    double value;
    uint32_t uint32;
    uint8_t clamped;
  };
  const double inf = std::numeric_limits<double>::infinity();
  const Row rows[] = {{0.0, 0, 0}, {-0.0, 0, 0}, {std::nan(""), 0, 0}, {inf, 0, 255}, {-inf, 0, 0}, {0.5, 0, 0},
      {1.5, 1, 2}, {2.5, 2, 2}, {254.5, 254, 254}, {253.5, 253, 254}, {254.50000000000003, 254, 255}, {255.0, 255, 255},
      {255.5, 255, 255}, {256.0, 256, 255}, {-1.0, 0xFFFFFFFFu, 0}, {-1.9, 0xFFFFFFFFu, 0}, {4294967296.0, 0, 255},
      {4294967297.5, 1, 255}, {-4294967297.5, 0xFFFFFFFFu, 0}, {9007199254740992.0, 0, 255},
      {9007199254740994.0, 2, 255}, {-9007199254740994.0, 0xFFFFFFFEu, 0}, {std::ldexp(1.0, 84), 0, 255},
      {std::ldexp(4294967297.0, 30), 0x40000000u, 255}, {0.49999999999999994, 0, 0}};
  for (const Row & r : rows) {
    const GLECMA_Value v = glecma_number(r.value);
    EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_UINT32, v), r.uint32) << r.value;
    EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_INT32, v), r.uint32) << r.value;
    EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_INT16, v), r.uint32 & 0xFFFFu) << r.value;
    EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_UINT16, v), r.uint32 & 0xFFFFu) << r.value;
    EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_INT8, v), r.uint32 & 0xFFu) << r.value;
    EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_UINT8, v), r.uint32 & 0xFFu) << r.value;
    EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_UINT8_CLAMPED, v), r.clamped) << r.value;
  }
  // Rounded once: through a float, this would be a tie and go down.
  EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_FLOAT16, glecma_number(1.0 + std::ldexp(1.0, -11) + std::ldexp(1.0, -40))), 0x3C01u);
  EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_FLOAT32, glecma_number(1e300)), 0x7F800000u);
  // What was not converted stores nothing, and is not read as a pointer.
  EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_FLOAT64, GLECMA_UNDEFINED), 0u);
  EXPECT_EQ(glecma_value_to_raw(GLECMA_KIND_BIGINT64, glecma_number_from_int32(1)), 0u);
}

TEST(BufferElements, TheKindsAreTheTablesOwn) {
  const uint8_t widths[] = {1, 1, 1, 2, 2, 4, 4, 8, 8, 2, 4, 8};
  ASSERT_EQ(static_cast<size_t>(GLECMA_KIND_COUNT), sizeof(widths));
  for (int k = 0; k < GLECMA_KIND_COUNT; k++) {
    EXPECT_EQ(glecma_kind_width(static_cast<GLECMA_ElementKind>(k)), widths[k]) << k;
    EXPECT_EQ(glecma_kind_is_big(static_cast<GLECMA_ElementKind>(k)), k == 7 || k == 8) << k;
  }
#define GLECMA_ELEMENT_KIND(id, name, constructor, bytes, big) EXPECT_EQ(glecma_kind_is_big(GLECMA_KIND_##id), big) << name;
#include "buffer/kinds.def"
#undef GLECMA_ELEMENT_KIND
}

/* ---- Addresses --------------------------------------------------------- */

// A position no check let through is the first one under the policy on, and itself with the policy off, for every width
// and at both ends of a short buffer; one in range is itself under both.
TEST(BufferElements, APositionPastTheBufferIsMaskedUnderThePolicyAndOnlyUnderIt) {
  for (bool masking : {true, false}) {
    WorldConfig c;
    c.engine_options = [masking](GRCORE_Options * o) {
      ASSERT_EQ(grcore_options_set_index_masking(o, masking), GRCORE_OK);
    };
    World w(c);
    Scope scope(w.agent);
    for (size_t length : {size_t{8}, size_t{13}, size_t{4096}}) {
      GLECMA_Witness v = glecma_witness_of_block(block_of(w, make(w, length)), GLECMA_LENGTH_UNORDERED);
      for (size_t width : {1u, 2u, 4u, 8u}) {
        const size_t starts = length - width + 1;
        for (size_t p : {size_t{0}, starts / 2, starts - 1}) {
          EXPECT_EQ(glecma_buffer_probe(w.agent, &v, p, width), p);
        }
        for (size_t p : {starts, starts + 1, length, length + 100, size_t{1} << 30, SIZE_MAX / 2}) {
          EXPECT_EQ(glecma_buffer_probe(w.agent, &v, p, width), masking ? 0u : p) << width << " of " << length;
        }
      }
    }
  }
}

TEST(BufferElements, AnAccessWithNoRoomTouchesThePadAndNoBuffer) {
  World w;
  Scope scope(w.agent);
  GLECMA_Witness detached = glecma_witness_of_block(nullptr, GLECMA_LENGTH_UNORDERED);
  GLECMA_Witness empty = glecma_witness_of_block(block_of(w, make(w, 0)), GLECMA_LENGTH_UNORDERED);
  GLECMA_Witness three = glecma_witness_of_block(block_of(w, make(w, 3)), GLECMA_LENGTH_UNORDERED);
  EXPECT_FALSE(empty.out_of_bounds);
  EXPECT_EQ(glecma_buffer_probe(w.agent, &detached, 0, 1), SIZE_MAX);
  EXPECT_EQ(glecma_buffer_probe(w.agent, &empty, 5, 1), SIZE_MAX);
  EXPECT_EQ(glecma_buffer_probe(w.agent, &three, 0, 4), SIZE_MAX);
  EXPECT_EQ(glecma_buffer_probe(w.agent, &three, 2, 1), 2u);
  glecma_raw_store(w.agent, &three, 0, 8, UINT64_MAX);
  EXPECT_EQ(glecma_raw_load(w.agent, &three, 0, 1), 0u);
  EXPECT_EQ(glecma_raw_load(w.agent, &three, 2, 1), 0u);
}

// Every width at every offset of a small buffer, ordinary and shared, against a model of bytes.
TEST(BufferElements, AnAccessAtAnyOffsetIsItsBytes) {
  World w;
  Scope scope(w.agent);
  GRCORE_Region * region = nullptr;
  ASSERT_EQ(grcore_region_create(w.group, 40, 40, &region), GRCORE_OK);
  GLECMA_DataBlock * shared = nullptr;
  ASSERT_EQ(glecma_shared_block_of(w.agent, region, &shared, nullptr), GLECMA_BLOCK_DONE);
  grcore_region_release(region);
  GLECMA_DataBlock * plain = block_of(w, make(w, 40));
  for (GLECMA_DataBlock * b : {plain, shared}) {
    GLECMA_Witness v = glecma_witness_of_block(b, GLECMA_LENGTH_SEQ_CST);
    EXPECT_EQ(v.shared, b == shared);
    EXPECT_EQ(v.length, 40u);
    std::vector<uint8_t> model(40, 0);
    uint64_t next = UINT64_C(0x0123456789ABCDEF);
    for (size_t width : {1u, 2u, 4u, 8u}) {
      for (size_t at = 0; at + width <= 40; at++) {
        next = next * UINT64_C(6364136223846793005) + 1442695040888963407u;
        glecma_raw_store(w.agent, &v, at, width, next);
        const uint8_t b1 = static_cast<uint8_t>(next);
        const uint16_t b2 = static_cast<uint16_t>(next);
        const uint32_t b4 = static_cast<uint32_t>(next);
        const void * from = width == 1 ? static_cast<const void *>(&b1) : width == 2 ? static_cast<const void *>(&b2)
            : width == 4 ? static_cast<const void *>(&b4) : static_cast<const void *>(&next);
        std::memcpy(&model[at], from, width);
        ASSERT_EQ(std::memcmp(b->base, model.data(), 40), 0) << width << " at " << at;
        const uint64_t mask = width == 8 ? UINT64_MAX : (UINT64_C(1) << (8 * width)) - 1;
        ASSERT_EQ(glecma_raw_load(w.agent, &v, at, width), next & mask) << width << " at " << at;
      }
    }
    for (size_t width : {1u, 2u, 4u, 8u}) {
      glecma_raw_fill(w.agent, &v, 8, 24 / width, width, UINT64_C(0x1122334455667788));
      glecma_raw_fill(w.agent, &v, 8, 0, width, 0);
      for (size_t at = 8; at < 32; at += width) {
        const uint64_t mask = width == 8 ? UINT64_MAX : (UINT64_C(1) << (8 * width)) - 1;
        ASSERT_EQ(glecma_raw_load(w.agent, &v, at, width), UINT64_C(0x1122334455667788) & mask);
      }
      ASSERT_EQ(std::memcmp(b->base, model.data(), 8), 0);
      ASSERT_EQ(std::memcmp(b->base + 32, model.data() + 32, 8), 0);
    }
  }
  glecma_block_let_go(shared);
}

TEST(BufferElements, ACopyMovesOrRepeatsAsItsModeSays) {
  World w;
  Scope scope(w.agent);
  GRCORE_Region * region = nullptr;
  ASSERT_EQ(grcore_region_create(w.group, 32, 32, &region), GRCORE_OK);
  GLECMA_DataBlock * shared = nullptr;
  ASSERT_EQ(glecma_shared_block_of(w.agent, region, &shared, nullptr), GLECMA_BLOCK_DONE);
  grcore_region_release(region);
  GLECMA_DataBlock * plain = block_of(w, make(w, 32));
  GLECMA_DataBlock * other = block_of(w, make(w, 32));
  for (GLECMA_DataBlock * to : {plain, shared}) {
    for (GLECMA_DataBlock * from : {plain, shared, other}) {
      for (GLECMA_CopyMode mode : {GLECMA_COPY_MOVE, GLECMA_COPY_FORWARD}) {
        for (size_t d = 0; d <= 8; d++) {
          for (size_t s = 0; s <= 8; s++) {
            for (size_t bytes : {size_t{0}, size_t{1}, size_t{5}, size_t{20}}) {
              for (int i = 0; i < 32; i++) {
                to->base[i] = static_cast<uint8_t>(i + 1);
                from->base[i] = static_cast<uint8_t>(i + 1);
              }
              std::vector<uint8_t> source(from->base, from->base + 32), want(to->base, to->base + 32);
              std::vector<uint8_t> & read = mode == GLECMA_COPY_FORWARD && to == from ? want : source;
              for (size_t i = 0; i < bytes; i++) {
                want[d + i] = read[s + i];
              }
              GLECMA_Witness t = glecma_witness_of_block(to, GLECMA_LENGTH_UNORDERED);
              GLECMA_Witness f = glecma_witness_of_block(from, GLECMA_LENGTH_UNORDERED);
              glecma_raw_copy(w.agent, &t, d, &f, s, bytes, 1, mode);
              ASSERT_EQ(std::memcmp(to->base, want.data(), 32), 0)
                  << "to " << d << " from " << s << ", " << bytes << " bytes, mode " << mode;
            }
          }
        }
      }
    }
  }
  // Whole elements of a shared block.
  for (int i = 0; i < 32; i++) {
    shared->base[i] = static_cast<uint8_t>(i);
  }
  GLECMA_Witness v = glecma_witness_of_block(shared, GLECMA_LENGTH_UNORDERED);
  glecma_raw_copy(w.agent, &v, 8, &v, 0, 24, 8, GLECMA_COPY_FORWARD);
  EXPECT_EQ(std::memcmp(shared->base + 24, shared->base, 8), 0) << "each element is read after the one before is written";
  EXPECT_EQ(shared->base[31], 7);
  glecma_block_let_go(shared);
}

// Two agents over one region: aligned accesses of every kind are whole, and under a race detector none of the layer's
// accesses is a race.
TEST(BufferElements, TwoAgentsReadAndWriteOneRegion) {
  WorldConfig c;
  c.capabilities = GRCORE_CAPABILITY_SHARED_MEMORY;
  World w(c);
  GRCORE_Region * region = nullptr;
  ASSERT_EQ(grcore_region_create(w.group, 256, 256, &region), GRCORE_OK);
  GRCORE_Context * ctx = nullptr;
  GRHEAP_Heap * heap = nullptr;
  GLECMA_Agent * second = nullptr;
  GRCORE_Options * options = nullptr;
  ASSERT_EQ(grcore_options_create(nullptr, &options), GRCORE_OK);
  ASSERT_EQ(grcore_options_set_capabilities(options, c.capabilities), GRCORE_OK);
  ASSERT_EQ(grcore_context_create(w.group, options, &ctx), GRCORE_OK);
  grcore_options_destroy(options);
  ASSERT_EQ(grheap_heap_create(ctx, nullptr, &heap), GRHEAP_OK);
  ASSERT_EQ(glecma_agent_attach(ctx, nullptr, &second), GLECMA_OK);
  GLECMA_DataBlock * mine = nullptr;
  GLECMA_DataBlock * theirs = nullptr;
  ASSERT_EQ(glecma_shared_block_of(w.agent, region, &mine, nullptr), GLECMA_BLOCK_DONE);
  ASSERT_EQ(glecma_shared_block_of(second, region, &theirs, nullptr), GLECMA_BLOCK_DONE);
  grcore_region_release(region);
  auto work = [](const GLECMA_Agent * agent, const GLECMA_DataBlock * b, uint8_t mark, uint64_t * torn) {
    GLECMA_Witness v = glecma_witness_of_block(b, GLECMA_LENGTH_SEQ_CST);
    for (int round = 0; round < 200; round++) {
      for (int k = 0; k < GLECMA_KIND_COUNT; k++) {
        const size_t width = glecma_kind_width(static_cast<GLECMA_ElementKind>(k));
        const size_t lane = static_cast<size_t>(k) * 16; // a lane for each kind, so that widths do not mix
        const uint64_t all = UINT64_C(0x0101010101010101) * mark;
        const uint64_t mask = width == 8 ? UINT64_MAX : (UINT64_C(1) << (8 * width)) - 1;
        for (size_t at = 0; at + width <= 16; at += width) {
          glecma_raw_store(agent, &v, lane + at, width, all);
          const uint64_t got = glecma_raw_load(agent, &v, lane + at, width);
          *torn += got != (UINT64_C(0x0101010101010101) & mask) && got != (UINT64_C(0x0202020202020202) & mask);
        }
        glecma_raw_fill(agent, &v, lane, 16 / width, width, all);
        glecma_raw_copy(agent, &v, lane + 8, &v, lane, 8, width, GLECMA_COPY_MOVE);
      }
      // Unaligned: the bytes may be of both, and it is no race.
      for (size_t at = 200; at < 208; at++) {
        glecma_raw_store(agent, &v, at, 8, mark);
        (void)glecma_raw_load(agent, &v, at, 8);
      }
    }
  };
  uint64_t torn[2] = {0, 0};
  std::thread other([&] { work(second, theirs, 2, &torn[1]); });
  work(w.agent, mine, 1, &torn[0]);
  other.join();
  EXPECT_EQ(torn[0], 0u);
  EXPECT_EQ(torn[1], 0u);
  glecma_block_let_go(mine);
  glecma_block_let_go(theirs);
  EXPECT_EQ(grcore_context_destroy(ctx), GRCORE_OK);
}

}  // namespace
int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
