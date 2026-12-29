// SPDX-License-Identifier: LGPL-3.0-only
//
// The agent: attach and its refusals, each compared with the context before
// and after; the engine options; the one root source and its bounded set
// and the engine options' caps.

#include "../agent_fixture.h"
#include "../object_helpers.h"
#include "../second_engine.h"
#include "realm/realm.h"

#include <ghoti.io/runtime-core/b/roots.h>
#include <ghoti.io/runtime-core/b/snapshot.h>

#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>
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
  for (unsigned bits : {GLECMA_VALUE_ADDRESS_BITS, 47u}) {
    WorldConfig c = steady();
    c.address_bits = bits;
    World w(c);
    EXPECT_EQ(w.attached, GLECMA_OK) << bits;
  }
  // A range so narrow that the host's mappings cannot lie below it passes the
  // address check, and then cannot hold the realm table the agent allocates
  // on attach: the refusal is the allocator's (out of memory), with the
  // context as it was and the counters at zero when it is destroyed. Where a
  // pointer is eight bytes, mappings lie above 4 GiB, so 32 bits is such a
  // range; where it is four, 32 bits is every address and 16 bits is one.
  // Under Valgrind, which places the program's mappings low, that is no such range.
  const char * preload = std::getenv("LD_PRELOAD");
  if (preload == nullptr || std::strstr(preload, "vgpreload") == nullptr) {
    WorldConfig c = steady();
    c.attach = false;
    c.address_bits = sizeof(void *) == 8 ? 32u : 16u;
    World w(c);
    GLECMA_Agent * agent = nullptr;
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_agent_attach(w.ctx, &failure, &agent), GLECMA_ERR_OOM);
    EXPECT_EQ(agent, nullptr);
  }
}

// On a 32-bit target the heap's default range is the whole address space, 32
// bits, which the word's 48 cover.
TEST(Agent, TheHeapsDefaultAddressRangeIsAccepted) {
  World w(steady());
  EXPECT_EQ(w.attached, GLECMA_OK);
  EXPECT_EQ(grheap_address_bits(w.heap), sizeof(void *) == 8 ? 48u : 32u);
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
    ASSERT_LT(fail, 32u); // one allocation per registration, and the heap types are many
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
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_ENVIRONMENT_BINDINGS), "environment_bindings");
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_REALMS), "realms");
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_ENVIRONMENT_BINDINGS), UINT64_C(0x100000));
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_ENVIRONMENT_BINDINGS), UINT64_C(0x7FFFFF))
      << "an entry's index shares a word with its flags";
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_REALMS), UINT64_C(4096));
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_REALMS), UINT64_C(0x100000));
  // The guest stack's two caps (measured in notes; the interpreter's tests drive them: Run.TheCallDepthCap...).
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_CALL_DEPTH), "call_depth");
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_STACK_BYTES), "guest_stack_bytes");
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_CALL_DEPTH), UINT64_C(10000));
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_STACK_BYTES), UINT64_C(1) << 24);
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_CALL_DEPTH), UINT64_C(1) << 24);
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_STACK_BYTES), UINT64_C(1) << 40);
  // The edition's bound (Blocks.TheCapAcceptsExactlyTheCap drives it).
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_BUFFER_BYTES), "buffer_bytes");
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_BUFFER_BYTES), (UINT64_C(1) << 53) - 1);
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_BUFFER_BYTES), (UINT64_C(1) << 53) - 1);
  // Collections.TheCapIsExact drives it.
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_COLLECTION_ENTRIES), "collection_entries");
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_COLLECTION_ENTRIES), UINT64_C(1) << 26);
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_COLLECTION_ENTRIES), UINT64_C(1) << 30);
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

TEST(RootSource, TheAgentRootSlotsAreElevenAndOnlyTheRealmTableStartsFilled) {
  World w(steady());
  ASSERT_EQ(static_cast<int>(GLECMA_ROOT_COUNT), 11);
  const char * names[] = {"realm_table", "well_known_symbols", "job_queue", "pending_exception", "run_result",
      "persistent_table", "entry_realm", "kept_alive", "script_exception", "joining", "async_waits"};
  for (int i = 0; i < GLECMA_ROOT_COUNT; i++) {
    auto slot = static_cast<GLECMA_RootSlot>(i);
    EXPECT_STREQ(glecma_root_slot_name(slot), names[i]);
    if (slot == GLECMA_ROOT_REALM_TABLE) {
      EXPECT_TRUE(glecma_value_is_object(glecma_agent_root(w.agent, slot))) << "the table is made at attach";
    } else {
      EXPECT_EQ(glecma_agent_root(w.agent, slot), GLECMA_UNDEFINED);
    }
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
      ASSERT_EQ(glecma_agent_set_root(w.agent, GLECMA_ROOT_JOB_QUEUE, get(w.agent, table)), GLECMA_OK);
    }
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    uint64_t agent_slots = 0, handle_slots = 0;
    glecma_agent_root_counts(w.agent, &agent_slots, &handle_slots);
    EXPECT_EQ(agent_slots, 11u) << objects << " objects";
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

// Every slot a later story fills (the job queue, the run result, the persistent
// table, the pending exception) keeps its own value across collections and
// allocations, each rewritten on its own; the one the engine always fills (the
// realm table) still names a live object after them.
TEST(RootSource, AValueInEachFillableRootSlotIsKeptAndRewrittenOnItsOwn) {
  World w;
  const GLECMA_RootSlot fillable[] = {GLECMA_ROOT_JOB_QUEUE, GLECMA_ROOT_RUN_RESULT, GLECMA_ROOT_PERSISTENT_TABLE,
      GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_ROOT_KEPT_ALIVE, GLECMA_ROOT_SCRIPT_EXCEPTION, GLECMA_ROOT_JOINING};
  {
    Scope scope(w.agent);
    for (size_t i = 0; i < 7; i++) {
      GLECMA_Handle h;
      ASSERT_EQ(glecma_slots_new(w.agent, 2, &h, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_slots_set(w.agent, h, 1, glecma_number(100.0 + static_cast<double>(i))), GLECMA_OK);
      ASSERT_EQ(glecma_agent_set_root(w.agent, fillable[i], get(w.agent, h)), GLECMA_OK);
    }
  }
  for (int round = 0; round < 4; round++) {
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    Scope scope(w.agent);
    GLECMA_Handle h;
    ASSERT_EQ(glecma_slots_new(w.agent, 1, &h, nullptr), GLECMA_OK);  // a GC point
  }
  Scope scope(w.agent);
  for (size_t i = 0; i < 7; i++) {
    GLECMA_Handle h;
    ASSERT_EQ(glecma_handle_new(w.agent, glecma_agent_root(w.agent, fillable[i]), &h, nullptr), GLECMA_OK);
    GLECMA_Value x = GLECMA_UNDEFINED;
    ASSERT_EQ(glecma_slots_get(w.agent, h, 1, &x), GLECMA_OK) << glecma_root_slot_name(fillable[i]);
    EXPECT_EQ(glecma_number_value(x), 100.0 + static_cast<double>(i)) << glecma_root_slot_name(fillable[i]);
  }
  EXPECT_TRUE(glecma_value_is_object(glecma_agent_root(w.agent, GLECMA_ROOT_REALM_TABLE)));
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


// Story 1's refusals, against the complete agent (the one that now allocates
// its realm table before it registers): each is its result, its named reason
// and no change, and the same context takes an agent once the cause is gone.
TEST(Agent, EveryRefusalOfAttachStillNamesItsReasonAndChangesNothing) {
  {
    WorldConfig c = steady();
    c.attach = false;
    c.create_heap = false;
    World w(c);
    expect_refused(w, GLECMA_ERR_INVALID, "no_heap");
  }
  {
    WorldConfig c = steady();
    c.attach = false;
    c.address_bits = 56;
    World w(c);
    expect_refused(w, GLECMA_ERR_UNSUPPORTED, "address_range");
  }
  {
    WorldConfig c = steady();
    c.attach = false;
    c.mode = GRHEAP_MODE_ARENA;
    World w(c);
    expect_refused(w, GLECMA_ERR_UNSUPPORTED, "heap_mode");
  }
  {
    World w(steady());
    expect_refused(w, GLECMA_ERR_INVALID, "already_attached");
    // The attached agent is untouched by the refusal: it still allocates and has its table.
    EXPECT_EQ(glecma_realm_live_count(w.agent), 0u);
    Scope scope(w.agent);
    GLECMA_Handle r;
    EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &r, nullptr), GLECMA_OK);
  }
  {
    static const GRCORE_Key other = GRCORE_KEY_INIT(GLECMA_AGENT_KEY_FAMILY "ghotiio_lang_ecmascript_7",
        GRCORE_CARDINALITY_ONE, GRCORE_PHASE_NONE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    static int value = 1;
    WorldConfig c = steady();
    c.attach = false;
    World w(c);
    ASSERT_EQ(grcore_context_register(w.ctx, &other, &value), GRCORE_OK);
    expect_refused(w, GLECMA_ERR_INVALID, "another_build");
  }
  {
    WorldConfig c = steady();
    c.attach = false;
    c.engine_options = [](GRCORE_Options * o) {
      const char junk[5] = {1, 2, 3, 4, 5};
      ASSERT_EQ(grcore_options_set_keyed(o, glecma_agent_key(), junk, sizeof(junk)), GRCORE_OK);
    };
    World w(c);
    expect_refused(w, GLECMA_ERR_INVALID, "options");
  }
  // After a refusal for a cause that goes away, the same context attaches and its agent works.
  {
    WorldConfig c = steady();
    c.attach = false;
    World w(c);
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_agent_attach(w.ctx, &failure, &w.agent), GLECMA_OK);
    EXPECT_EQ(glecma_realm_live_count(w.agent), 0u);
  }
}

namespace {
std::vector<std::pair<int, bool>> * other_order = nullptr;
void record_destroy(GRCORE_Context * context, void * value) {
  if (other_order != nullptr) {
    other_order->push_back({*static_cast<int *>(value), glecma_agent_of(context) != nullptr});
  }
}
}  // namespace

// Another engine's registrations (one before the agent, one after it) and its
// heap type holding words of this engine, beside a realm and its parts: the
// context's destruction runs the destructors in reverse registration order
// (the later registration first, the agent between the two) and the counting
// allocator ends at zero, which the world checks.
TEST(Agent, TeardownBesideAnotherEnginesRegistrationsAndHeapTypesRunsInReverseOrder) {
  static const GRCORE_Key before_key = GRCORE_KEY_INIT("another engine, before", GRCORE_CARDINALITY_ONE,
      GRCORE_PHASE_NONE, record_destroy, nullptr, nullptr, nullptr, nullptr, nullptr);
  static const GRCORE_Key after_key = GRCORE_KEY_INIT("another engine, after", GRCORE_CARDINALITY_ONE,
      GRCORE_PHASE_NONE, record_destroy, nullptr, nullptr, nullptr, nullptr, nullptr);
  static int before_id = 1, after_id = 2;
  std::vector<std::pair<int, bool>> order;
  other_order = &order;
  {
    WorldConfig c = steady();
    c.attach = false;
    World w(c);
    ASSERT_EQ(grcore_context_register(w.ctx, &before_key, &before_id), GRCORE_OK);
    ASSERT_EQ(glecma_agent_attach(w.ctx, nullptr, &w.agent), GLECMA_OK);
    ASSERT_EQ(grcore_context_register(w.ctx, &after_key, &after_id), GRCORE_OK);
    SecondEngine second(w, 4);
    {
      Scope scope(w.agent);
      GLECMA_Handle r1 = GLECMA_NO_HANDLE, r2 = GLECMA_NO_HANDLE, g;
      ASSERT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &r1, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_COLLECTABLE, nullptr, &r2, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_realm_global_object(w.agent, r1, &g, nullptr), GLECMA_OK);
      SecondPair * p = second.make(0, 7);
      grheap_store_word(w.heap, p, &p->foreign, get(w.agent, g));
    }
    collect(w);
    EXPECT_EQ(glecma_realm_live_count(w.agent), 1u);
    SecondPair * p = second.at(0);
    ASSERT_NE(p, nullptr);
    EXPECT_TRUE(glecma_value_is_object(p->foreign)) << "the other engine's pair kept this engine's object";
  }
  other_order = nullptr;
  ASSERT_EQ(order.size(), 2u);
  EXPECT_EQ(order[0].first, 2) << "the later registration is torn down first";
  EXPECT_TRUE(order[0].second) << "the agent is still there for it";
  EXPECT_EQ(order[1].first, 1);
  EXPECT_FALSE(order[1].second) << "the agent, registered after it, was torn down before it";
}

// Agents of separate contexts on separate threads share nothing: each makes
// realms, errors and bindings, and collects. Written now for the thread
// sanitizer, which runs it in the heavy set; under the plain build it checks
// that the answers do not depend on the interleaving.
TEST(Agent, AgentsOnSeparateThreadsShareNothing) {
  const int threads = 4;
  std::vector<std::thread> pool;
  std::vector<uint64_t> sums(threads, 0);
  std::atomic<int> failures{0};
  for (int t = 0; t < threads; t++) {
    pool.emplace_back([&, t] {
      WorldConfig c = steady();
      World w(c);
      Scope scope(w.agent);
      GLECMA_Agent * a = w.agent;
      uint64_t sum = 0;
      for (int i = 0; i < 6; i++) {
        Scope each(a);
        GLECMA_Handle r;
        if (glecma_realm_create(a, i % 2 == 0 ? GLECMA_REALM_HOST_HELD : GLECMA_REALM_COLLECTABLE, nullptr, &r,
                nullptr) != GLECMA_OK) {
          failures++;
          continue;
        }
        sum += glecma_realm_ordinal(a, r);
        GLECMA_Handle g, k, e;
        if (glecma_realm_global_object(a, r, &g, nullptr) != GLECMA_OK) {
          failures++;
          continue;
        }
        k = name_key(a, "shared");
        if (!put(a, g, k, i + t)) {
          failures++;
        }
        if (glecma_realm_global_env(a, r, &e, nullptr) != GLECMA_OK) {
          failures++;
        }
        if (grheap_collect(w.heap) != GRHEAP_OK) {
          failures++;
        }
      }
      sums[t] = sum;
    });
  }
  for (std::thread & th : pool) {
    th.join();
  }
  EXPECT_EQ(failures.load(), 0);
  for (int t = 0; t < threads; t++) {
    EXPECT_EQ(sums[t], 21u) << "ordinals 1 to 6 in each agent, whatever the other threads did";
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
