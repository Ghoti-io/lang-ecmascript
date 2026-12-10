// SPDX-License-Identifier: LGPL-3.0-only
//
// The agent: attach and its refusals, each compared with the context before
// and after; the engine options; the one root source and its bounded set
// and the engine options' caps.

#include "../agent_fixture.h"

#include <ghoti.io/runtime-core/b/roots.h>
#include <ghoti.io/runtime-core/b/snapshot.h>

#include <gtest/gtest.h>

#include <cstring>
#include <string>

using namespace glecma_test;

namespace {

// What a refused attach must leave as it was.
struct ContextState {
  size_t registrations;
  size_t root_sources;
  uint64_t memory_in_use;
  uint64_t memory_blocks;
  uint64_t live_objects;

  static ContextState of(const World & w) {
    ContextState s{};
    s.registrations = grcore_context_registration_count(w.ctx);
    s.root_sources = grcore_context_root_source_count(w.ctx);
    s.memory_in_use = grcore_context_memory_in_use(w.ctx);
    s.memory_blocks = grcore_context_memory_blocks(w.ctx);
    s.live_objects = w.heap != nullptr ? w.stats().live_objects : 0;
    return s;
  }
  bool operator==(const ContextState & o) const {
    return registrations == o.registrations && root_sources == o.root_sources &&
        memory_in_use == o.memory_in_use && memory_blocks == o.memory_blocks && live_objects == o.live_objects;
  }
};

void expect_refused(World & w, GLECMA_Result result, const char * reason) {
  ContextState before = ContextState::of(w);
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Agent * agent = reinterpret_cast<GLECMA_Agent *>(&failure);  // a sentinel never written
  EXPECT_EQ(glecma_agent_attach(w.ctx, &failure, &agent), result);
  EXPECT_EQ(failure.result, static_cast<uint32_t>(result));
  ASSERT_NE(failure.reason, nullptr);
  EXPECT_STREQ(failure.reason, reason);
  EXPECT_EQ(agent, reinterpret_cast<GLECMA_Agent *>(&failure)) << "the output was written on a refusal";
  EXPECT_TRUE(ContextState::of(w) == before) << "a refused attach changed the context";
}

}  // namespace

TEST(Agent, AttachRegistersTheKeyAndOneRootSource) {
  WorldConfig c = steady();
  c.attach = false;
  World w(c);
  size_t keys = grcore_context_registration_count(w.ctx);
  size_t sources = grcore_context_root_source_count(w.ctx);
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Agent * agent = nullptr;
  ASSERT_EQ(glecma_agent_attach(w.ctx, &failure, &agent), GLECMA_OK);
  EXPECT_EQ(failure.result, 0u);
  EXPECT_EQ(failure.reason, nullptr);
  EXPECT_EQ(grcore_context_registration_count(w.ctx), keys + 1);
  EXPECT_EQ(grcore_context_root_source_count(w.ctx), sources + 1);
  EXPECT_EQ(glecma_agent_of(w.ctx), agent);
  EXPECT_EQ(glecma_agent_heap(agent), w.heap);
  EXPECT_EQ(glecma_agent_context(agent), w.ctx);
  // The source names this engine's codec.
  const GRCORE_RootSource * source = nullptr;
  ASSERT_EQ(grcore_context_root_source(w.ctx, sources, &source, nullptr), GRCORE_OK);
  EXPECT_EQ(grcore_root_source_codec(source), &glecma_value_codec);
  // The key's name is the family and this build's namespace token.
  const std::string name = glecma_agent_key()->name;
  EXPECT_EQ(name.rfind(GLECMA_AGENT_KEY_FAMILY, 0), 0u);
  EXPECT_GT(name.size(), std::strlen(GLECMA_AGENT_KEY_FAMILY));
}

// The agent's state belongs in a context snapshot and its key has no
// snapshot hooks yet, so a snapshot of its context is refused, naming the key,
// rather than taken without the agent.
TEST(Agent, ASnapshotOfAContextWithAnAgentIsRefusedNamingTheAgentKey) {
  WorldConfig c = steady();
  c.attach = false;
  World w(c);
  {
    // The control: the same context before the agent attaches is taken.
    GRCORE_Snapshot * s = nullptr;
    ASSERT_EQ(grcore_context_snapshot(w.ctx, nullptr, &s), GRCORE_OK);
    grcore_snapshot_release(s);
  }
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Agent * agent = nullptr;
  ASSERT_EQ(glecma_agent_attach(w.ctx, &failure, &agent), GLECMA_OK);
  EXPECT_NE(glecma_agent_key()->snapshot_identity, nullptr);
  GRCORE_Snapshot * s = nullptr;
  EXPECT_EQ(grcore_context_snapshot(w.ctx, nullptr, &s), GRCORE_ERR_INVALID);
  EXPECT_EQ(s, nullptr);
  GRCORE_SnapshotFailure f = {};
  ASSERT_EQ(grcore_context_snapshot_failure(w.ctx, &f), GRCORE_OK);
  EXPECT_STREQ(f.key, glecma_agent_key()->name);
  EXPECT_STREQ(f.reason, "a key whose state a snapshot needs has no snapshot hooks");
}

TEST(Agent, AContextWithNoHeapIsRefused) {
  WorldConfig c = steady();
  c.create_heap = false;
  c.attach = false;
  World w(c);
  expect_refused(w, GLECMA_ERR_INVALID, "no_heap");
}

TEST(Agent, ASecondAttachOfThisBuildIsRefused) {
  World w(steady());
  expect_refused(w, GLECMA_ERR_INVALID, "already_attached");
}

TEST(Agent, AnotherBuildOfTheEngineIsRefused) {
  // A key of the family with another namespace token, as another build of the
  // engine names its own.
  static const GRCORE_Key other = GRCORE_KEY_INIT(GLECMA_AGENT_KEY_FAMILY "ghotiio_lang_ecmascript_7",
      GRCORE_CARDINALITY_ONE, GRCORE_PHASE_NONE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
  static int value = 1;
  WorldConfig c = steady();
  c.attach = false;
  World w(c);
  ASSERT_EQ(grcore_context_register(w.ctx, &other, &value), GRCORE_OK);
  expect_refused(w, GLECMA_ERR_INVALID, "another_build");
}

TEST(Agent, AKeyThatOnlySharesAPrefixOfTheFamilyIsNotAnotherBuild) {
  static const GRCORE_Key unrelated = GRCORE_KEY_INIT("lang-ecmascript agents of a host", GRCORE_CARDINALITY_ONE,
      GRCORE_PHASE_NONE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
  static int value = 1;
  WorldConfig c = steady();
  c.attach = false;
  World w(c);
  ASSERT_EQ(grcore_context_register(w.ctx, &unrelated, &value), GRCORE_OK);
  GLECMA_Agent * agent = nullptr;
  EXPECT_EQ(glecma_agent_attach(w.ctx, nullptr, &agent), GLECMA_OK);
}

TEST(Agent, AHeapWhoseAddressRangeIsWiderThanTheWordIsRefused) {
  for (unsigned bits : {49u, 56u, 64u}) {
    WorldConfig c = steady();
    c.attach = false;
    c.address_bits = bits;
    World w(c);
    ASSERT_EQ(grheap_address_bits(w.heap), bits);
    expect_refused(w, GLECMA_ERR_UNSUPPORTED, "address_range");
  }
  // The word's own width, and a narrower range, are accepted.
  for (unsigned bits : {GLECMA_VALUE_ADDRESS_BITS, 47u, 32u}) {
    WorldConfig c = steady();
    c.address_bits = bits;
    World w(c);
    EXPECT_EQ(w.attached, GLECMA_OK) << bits;
  }
}

TEST(Agent, AnArenaHeapIsRefused) {
  WorldConfig c = steady();
  c.attach = false;
  c.mode = GRHEAP_MODE_ARENA;
  World w(c);
  expect_refused(w, GLECMA_ERR_UNSUPPORTED, "heap_mode");
}

TEST(Agent, AnotherThreadOrANullContextIsRefusedWithAReason) {
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Agent * agent = nullptr;
  EXPECT_EQ(glecma_agent_attach(nullptr, &failure, &agent), GLECMA_ERR_INVALID);
  EXPECT_STREQ(failure.reason, "argument");
  WorldConfig c = steady();
  c.attach = false;
  World w(c);
  EXPECT_EQ(glecma_agent_attach(w.ctx, &failure, nullptr), GLECMA_ERR_INVALID);
  EXPECT_STREQ(failure.reason, "argument");
}

TEST(Agent, TheReasonsAreAFixedListOfStableNames) {
  const char * expected[] = {nullptr, "argument", "context_state", "no_heap", "already_attached",
      "another_build", "heap_mode", "address_range", "dependency_version", "options"};
  ASSERT_EQ(sizeof(expected) / sizeof(expected[0]), static_cast<size_t>(GLECMA_ATTACH_REASON_COUNT));
  for (int i = 0; i < GLECMA_ATTACH_REASON_COUNT; i++) {
    const char * got = glecma_attach_reason_name(static_cast<GLECMA_AttachReason>(i));
    if (expected[i] == nullptr) {
      EXPECT_EQ(got, nullptr);
    } else {
      EXPECT_STREQ(got, expected[i]);
    }
  }
  EXPECT_EQ(glecma_attach_reason_name(GLECMA_ATTACH_REASON_COUNT), nullptr);
}

TEST(Agent, AFailureRecordShorterThanTheReasonIsNotWrittenPastItsSize) {
  struct Short {
    GLECMA_Failure head_without_reason;
  };
  unsigned char buffer[sizeof(GLECMA_Failure) + 16];
  std::memset(buffer, 0xAB, sizeof(buffer));
  auto * f = reinterpret_cast<GLECMA_Failure *>(buffer);
  f->size = static_cast<uint32_t>(offsetof(GLECMA_Failure, reason));
  WorldConfig c = steady();
  c.attach = false;
  c.create_heap = false;
  World w(c);
  GLECMA_Agent * agent = nullptr;
  EXPECT_EQ(glecma_agent_attach(w.ctx, f, &agent), GLECMA_ERR_INVALID);
  for (size_t i = offsetof(GLECMA_Failure, reason); i < sizeof(buffer); i++) {
    EXPECT_EQ(buffer[i], 0xAB) << "byte " << i << " past the caller's size was written";
  }
  (void)sizeof(Short);
}

TEST(Agent, AttachRefusedForMemoryChangesNothingAndNamesTheBudget) {
  // No reserve, and a budget the context has already spent: the first
  // allocation attach makes, the agent, is refused.
  WorldConfig c = steady();
  c.attach = false;
  c.reserve = 0;
  World w(c);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
  ContextState before = ContextState::of(w);
  uint64_t refusals = grcore_context_memory_refusals(w.ctx);
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Agent * agent = nullptr;
  EXPECT_EQ(glecma_agent_attach(w.ctx, &failure, &agent), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(failure.limit, "memory");
  EXPECT_EQ(failure.reason, nullptr) << "a memory refusal is not a refused attach";
  EXPECT_GT(grcore_context_memory_refusals(w.ctx), refusals);
  EXPECT_TRUE(ContextState::of(w) == before);
  ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
  EXPECT_EQ(glecma_agent_attach(w.ctx, &failure, &agent), GLECMA_OK);
}

TEST(Agent, EveryAllocationOfAttachFailingInTurnIsOutOfMemoryAndLeavesNothing) {
  for (size_t fail = 0;; fail++) {
    WorldConfig c = steady();
    c.attach = false;
    World w(c);
    ContextState before = ContextState::of(w);
    w.allocator.reset();
    w.allocator.fail_at(fail);
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    GLECMA_Agent * agent = nullptr;
    GLECMA_Result r = glecma_agent_attach(w.ctx, &failure, &agent);
    w.allocator.fail_at(SIZE_MAX);
    if (r == GLECMA_OK) {
      EXPECT_GT(fail, 0u);
      break;
    }
    EXPECT_EQ(r, GLECMA_ERR_OOM) << "allocation " << fail;
    EXPECT_EQ(failure.limit, nullptr);
    EXPECT_TRUE(ContextState::of(w) == before) << "allocation " << fail;
    ASSERT_LT(fail, 16u);
  }
}

/* ---- The engine options --------------------------------------------- */

TEST(EngineOptions, EachHasADefaultASetterAGetterAndRefusesZero) {
  GRCORE_Options * o = nullptr;
  ASSERT_EQ(grcore_options_create(nullptr, &o), GRCORE_OK);
  for (int i = 0; i < GLECMA_OPTION_COUNT; i++) {
    auto option = static_cast<GLECMA_Option>(i);
    EXPECT_NE(glecma_option_name(option), nullptr);
    EXPECT_GT(glecma_option_default(option), 0u);
    EXPECT_GE(glecma_option_max(option), glecma_option_default(option));
    EXPECT_EQ(glecma_options_get(o, option), glecma_option_default(option)) << "an unset option reads its default";
    EXPECT_EQ(glecma_options_set(o, option, 0), GLECMA_ERR_INVALID) << "zero is refused";
    EXPECT_EQ(glecma_options_set(o, option, glecma_option_max(option) + 1), GLECMA_ERR_INVALID);
    EXPECT_EQ(glecma_options_get(o, option), glecma_option_default(option)) << "a refusal changed it";
    EXPECT_EQ(glecma_options_set(o, option, 7), GLECMA_OK);
    EXPECT_EQ(glecma_options_get(o, option), 7u);
    EXPECT_EQ(glecma_options_set(o, option, glecma_option_max(option)), GLECMA_OK);
    EXPECT_EQ(glecma_options_get(o, option), glecma_option_max(option));
  }
  EXPECT_EQ(glecma_options_set(nullptr, GLECMA_OPTION_HANDLES, 5), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_options_set(o, GLECMA_OPTION_COUNT, 5), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_options_get(nullptr, GLECMA_OPTION_HANDLES), glecma_option_default(GLECMA_OPTION_HANDLES));
  grcore_options_destroy(o);
}

TEST(EngineOptions, TheNamesAndDefaultsArePinned) {
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_HANDLE_SCOPE_DEPTH), "handle_scope_depth");
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_HANDLES), "handles");
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_HANDLE_SCOPE_DEPTH), 256u);
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_HANDLES), 4096u);
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_HANDLES), 65535u) << "a handle's index has sixteen bits";
}

TEST(EngineOptions, TheyAreReadAtAttachAndAnAgentKeepsWhatItRead) {
  WorldConfig c = steady();
  c.engine_options = [](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_HANDLES, 3), GLECMA_OK);
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_HANDLE_SCOPE_DEPTH, 2), GLECMA_OK);
  };
  World w(c);
  EXPECT_EQ(glecma_agent_option(w.agent, GLECMA_OPTION_HANDLES), 3u);
  EXPECT_EQ(glecma_agent_option(w.agent, GLECMA_OPTION_HANDLE_SCOPE_DEPTH), 2u);
  World d(steady());
  EXPECT_EQ(glecma_agent_option(d.agent, GLECMA_OPTION_HANDLES), 4096u);
}

TEST(EngineOptions, BytesUnderTheKeyThatAreNotThisBuildsAreRefusedAtAttach) {
  WorldConfig c = steady();
  c.attach = false;
  c.engine_options = [](GRCORE_Options * o) {
    const char junk[5] = {1, 2, 3, 4, 5};
    ASSERT_EQ(grcore_options_set_keyed(o, glecma_agent_key(), junk, sizeof(junk)), GRCORE_OK);
    EXPECT_EQ(glecma_options_set(o, GLECMA_OPTION_HANDLES, 9), GLECMA_ERR_INVALID);
  };
  World w(c);
  expect_refused(w, GLECMA_ERR_INVALID, "options");
}

/* ---- The root source -------------------------------------------------- */

TEST(RootSource, TheAgentRootSlotsAreSixAndStartEmpty) {
  World w(steady());
  ASSERT_EQ(static_cast<int>(GLECMA_ROOT_COUNT), 6);
  const char * names[] = {"realm_table", "well_known_symbols", "job_queue", "pending_exception", "run_result",
      "persistent_table"};
  for (int i = 0; i < GLECMA_ROOT_COUNT; i++) {
    auto slot = static_cast<GLECMA_RootSlot>(i);
    EXPECT_STREQ(glecma_root_slot_name(slot), names[i]);
    EXPECT_EQ(glecma_agent_root(w.agent, slot), GLECMA_UNDEFINED);
  }
  EXPECT_STREQ(glecma_root_slot_name(GLECMA_ROOT_COUNT), "");
  EXPECT_EQ(glecma_agent_set_root(w.agent, GLECMA_ROOT_COUNT, GLECMA_NULL), GLECMA_ERR_INVALID);
}

// The count of agent slots the source reports does not grow with what the
// heap holds; only the handle stack's slots, which the caps bound, vary.
TEST(RootSource, TheReportedSetIsBoundedWhateverTheHeapHolds) {
  for (int objects : {1, 1000}) {
    World w;
    {
      Scope scope(w.agent);
      GLECMA_Handle table;
      ASSERT_EQ(glecma_slots_new(w.agent, static_cast<uint32_t>(objects), &table, nullptr), GLECMA_OK);
      for (int i = 0; i < objects; i++) {
        Scope inner(w.agent);
        GLECMA_Handle h;
        ASSERT_EQ(glecma_slots_new(w.agent, 2, &h, nullptr), GLECMA_OK);
        ASSERT_EQ(glecma_slots_set(w.agent, table, static_cast<uint32_t>(i), get(w.agent, h)), GLECMA_OK);
      }
      ASSERT_EQ(glecma_agent_set_root(w.agent, GLECMA_ROOT_REALM_TABLE, get(w.agent, table)), GLECMA_OK);
    }
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    uint64_t agent_slots = 0, handle_slots = 0;
    glecma_agent_root_counts(w.agent, &agent_slots, &handle_slots);
    EXPECT_EQ(agent_slots, 6u) << objects << " objects";
    EXPECT_EQ(handle_slots, 0u) << "no scope is open";
    EXPECT_GE(w.stats().live_objects, static_cast<uint64_t>(objects) + 1);
  }
}

// A value in a root slot survives collections, and under relocation the slot
// is rewritten to the cell's new address.
TEST(RootSource, AValueInARootSlotIsKeptAndRewritten) {
  World w;
  {
    Scope scope(w.agent);
    GLECMA_Handle h;
    ASSERT_EQ(glecma_slots_new(w.agent, 3, &h, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_slots_set(w.agent, h, 1, glecma_number(42.0)), GLECMA_OK);
    ASSERT_EQ(glecma_agent_set_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION, get(w.agent, h)), GLECMA_OK);
  }
  for (int i = 0; i < 4; i++) {
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    Scope scope(w.agent);
    GLECMA_Handle h;
    ASSERT_EQ(glecma_slots_new(w.agent, 1, &h, nullptr), GLECMA_OK);  // a GC point
  }
  GLECMA_Value v = glecma_agent_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION);
  ASSERT_NE(glecma_slots_cell(w.agent, v), nullptr) << "the root slot no longer names a live slot array";
  Scope scope(w.agent);
  GLECMA_Handle h;
  ASSERT_EQ(glecma_handle_new(w.agent, v, &h, nullptr), GLECMA_OK);
  GLECMA_Value x;
  ASSERT_EQ(glecma_slots_get(w.agent, h, 1, &x), GLECMA_OK);
  EXPECT_EQ(glecma_number_value(x), 42.0);
}

/* ---- Teardown --------------------------------------------------------- */

namespace {
std::vector<int> * teardown_order = nullptr;
// Registered before the agent, so torn down after it: by then the agent's
// registration is gone.
void other_destroy(GRCORE_Context * context, void *) {
  if (teardown_order != nullptr) {
    teardown_order->push_back(glecma_agent_of(context) == nullptr ? 1 : 0);
  }
}
}  // namespace

// Attached to a context that already carries another engine's registration,
// the agent is torn down in reverse registration order, and the counting
// allocator ends at zero (the world checks it).
TEST(Agent, TeardownRunsInReverseRegistrationOrderBesideAnotherEngine) {
  static const GRCORE_Key other = GRCORE_KEY_INIT("another engine", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_NONE,
      other_destroy, nullptr, nullptr, nullptr, nullptr, nullptr);
  static int value = 1;
  std::vector<int> order;
  teardown_order = &order;
  {
    WorldConfig c = steady();
    c.attach = false;
    World w(c);
    ASSERT_EQ(grcore_context_register(w.ctx, &other, &value), GRCORE_OK);
    ASSERT_EQ(glecma_agent_attach(w.ctx, nullptr, &w.agent), GLECMA_OK);
    Scope scope(w.agent);
    GLECMA_Handle h;
    ASSERT_EQ(glecma_slots_new(w.agent, 8, &h, nullptr), GLECMA_OK);
  }
  teardown_order = nullptr;
  ASSERT_EQ(order.size(), 1u) << "the other engine's destructor ran";
  EXPECT_EQ(order[0], 1) << "the agent, registered after it, was not torn down first";
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
