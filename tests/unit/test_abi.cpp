// SPDX-License-Identifier: LGPL-3.0-only
//
// The size-first structs and the counted source: what the size-first change made. A
// caller compiled against a shorter struct keeps working when a member is
// added, and a source is read, retained and released from any thread.

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

// What a caller built before any member followed the header would declare.
struct HeaderOnlyLimits {
  uint32_t size;
  uint32_t reserved;
};
struct HeaderOnlyFailure {
  uint32_t size;
  uint32_t result;
};

constexpr unsigned char kCanary = 0xA5;

// A header-only struct followed by canaries, so a write past the declared
// size is seen.
template <typename Header>
struct Guarded {
  Header header;
  unsigned char canary[256];
  Guarded() {
    std::memset(this, 0, sizeof(*this));
    std::memset(canary, kCanary, sizeof(canary));
  }
  bool intact() const {
    for (unsigned char c : canary) {
      if (c != kCanary) {
        return false;
      }
    }
    return true;
  }
};

}  // namespace

TEST(AbiLimits, DefaultWritesOnlyWhatTheCallersSizeDeclares) {
  Guarded<HeaderOnlyLimits> g;
  g.header.size = sizeof(HeaderOnlyLimits);
  ASSERT_EQ(glecma_limits_default(reinterpret_cast<GLECMA_Limits *>(&g)),
      GLECMA_OK);
  EXPECT_TRUE(g.intact()) << "a member beyond the declared size was written";
}

TEST(AbiLimits, AMemberBeyondTheCallersSizeTakesItsDefault) {
  // A caller that predates source_units asks for a 20-unit text; the cap is
  // the default, not whatever follows its struct.
  Guarded<HeaderOnlyLimits> g;
  g.header.size = sizeof(HeaderOnlyLimits);
  std::memset(g.canary, 0, sizeof(g.canary));  // a zero cap if it were read
  GLECMA_Source * source = nullptr;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_source_create_utf8("abcdefghijklmnopqrst", 20,
                reinterpret_cast<GLECMA_Limits *>(&g), nullptr, &failure,
                &source),
      GLECMA_OK);
  glecma_source_release(source);
}

TEST(AbiLimits, ASizeBelowTheHeaderIsInvalid) {
  GLECMA_Limits limits = GLECMA_LIMITS_INIT;
  limits.size = 4;
  EXPECT_EQ(glecma_limits_default(&limits), GLECMA_ERR_INVALID);
  GLECMA_Source * source = nullptr;
  EXPECT_EQ(glecma_source_create_utf8("a", 1, &limits, nullptr, nullptr,
                &source),
      GLECMA_ERR_INVALID);
  EXPECT_EQ(source, nullptr);
}

TEST(AbiLimits, TheInitializerNamesItsSizeAndTheDefaults) {
  GLECMA_Limits limits = GLECMA_LIMITS_INIT;
  EXPECT_EQ(limits.size, sizeof(GLECMA_Limits));
  EXPECT_EQ(limits.reserved, 0u);
  EXPECT_EQ(limits.source_units, GLECMA_LIMIT_SOURCE_UNITS_DEFAULT);
}

TEST(AbiFailure, IsWrittenOnlyWithinTheCallersSize) {
  Guarded<HeaderOnlyFailure> g;
  g.header.size = sizeof(HeaderOnlyFailure);
  GLECMA_Source * source = nullptr;
  // Ill-formed UTF-8 would write a message and a location in a full record.
  ASSERT_EQ(glecma_source_create_utf8("a\xC0", 2, nullptr, nullptr,
                reinterpret_cast<GLECMA_Failure *>(&g), &source),
      GLECMA_ERR_CORRUPT);
  EXPECT_EQ(g.header.result, static_cast<uint32_t>(GLECMA_ERR_CORRUPT));
  EXPECT_TRUE(g.intact()) << "a member beyond the declared size was written";
}

TEST(AbiFailure, ASizeBelowTheHeaderIsInvalidAndWritesNothing) {
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  failure.size = 4;
  failure.result = 77;
  GLECMA_Source * source = nullptr;
  EXPECT_EQ(glecma_source_create_utf8("a", 1, nullptr, nullptr, &failure,
                &source),
      GLECMA_ERR_INVALID);
  EXPECT_EQ(failure.result, 77u);
  EXPECT_EQ(source, nullptr);
}

TEST(AbiFailure, TheInitializerNamesItsSizeAndIsZeroElsewhere) {
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  EXPECT_EQ(failure.size, sizeof(GLECMA_Failure));
  EXPECT_EQ(failure.result, 0u);
  EXPECT_EQ(failure.message, nullptr);
  EXPECT_EQ(failure.limit, nullptr);
  EXPECT_EQ(failure.location.offset, 0u);
}

// The layout rules: the members sit where a caller built
// earlier expects them.
TEST(AbiLayout, SizeFirstAndFixedWidth) {
  EXPECT_EQ(offsetof(GLECMA_Limits, size), 0u);
  EXPECT_EQ(offsetof(GLECMA_Limits, source_units), 8u);
  EXPECT_EQ(offsetof(GLECMA_Failure, size), 0u);
  EXPECT_EQ(offsetof(GLECMA_Failure, result), 4u);
  EXPECT_EQ(sizeof(GLECMA_Location), 3 * sizeof(size_t));
}

// The rule and the feature name were appended to the failure record, and
// two caps to the limits, after every member that was already there.
TEST(AbiLayout, RuleAndFeatureAreAppendedAtTheEnd) {
  EXPECT_EQ(offsetof(GLECMA_Failure, rule),
      offsetof(GLECMA_Failure, limit) + sizeof(const char *));
  EXPECT_EQ(offsetof(GLECMA_Failure, reserved),
      offsetof(GLECMA_Failure, rule) + sizeof(uint32_t));
  EXPECT_EQ(offsetof(GLECMA_Failure, feature),
      offsetof(GLECMA_Failure, reserved) + sizeof(uint32_t));
  // The attach refusal's reason was appended after the feature name, with no
  // padding between them on any target the suite builds for.
  EXPECT_EQ(offsetof(GLECMA_Failure, reason),
      offsetof(GLECMA_Failure, feature) + GLECMA_FEATURE_NAME_MAX);
  EXPECT_EQ(sizeof(GLECMA_Failure),
      offsetof(GLECMA_Failure, reason) + sizeof(const char *));
  EXPECT_EQ(sizeof(GLECMA_Failure) % alignof(GLECMA_Failure), 0u);
  EXPECT_EQ(offsetof(GLECMA_Limits, tokens),
      offsetof(GLECMA_Limits, source_units) + sizeof(uint64_t));
  EXPECT_EQ(offsetof(GLECMA_Limits, literal_length),
      offsetof(GLECMA_Limits, tokens) + sizeof(uint64_t));
  // The parser's three caps follow, in the order they were added.
  EXPECT_EQ(offsetof(GLECMA_Limits, nesting),
      offsetof(GLECMA_Limits, literal_length) + sizeof(uint64_t));
  EXPECT_EQ(offsetof(GLECMA_Limits, nodes),
      offsetof(GLECMA_Limits, nesting) + sizeof(uint64_t));
  EXPECT_EQ(offsetof(GLECMA_Limits, native_stack_bytes),
      offsetof(GLECMA_Limits, nodes) + sizeof(uint64_t));
  // Then the code unit's five.
  EXPECT_EQ(offsetof(GLECMA_Limits, instruction_bytes),
      offsetof(GLECMA_Limits, native_stack_bytes) + sizeof(uint64_t));
  EXPECT_EQ(offsetof(GLECMA_Limits, constants),
      offsetof(GLECMA_Limits, instruction_bytes) + sizeof(uint64_t));
  EXPECT_EQ(offsetof(GLECMA_Limits, slots),
      offsetof(GLECMA_Limits, constants) + sizeof(uint64_t));
  EXPECT_EQ(offsetof(GLECMA_Limits, handlers),
      offsetof(GLECMA_Limits, slots) + sizeof(uint64_t));
  EXPECT_EQ(offsetof(GLECMA_Limits, function_depth),
      offsetof(GLECMA_Limits, handlers) + sizeof(uint64_t));
  // And the nesting of a JSON text.
  EXPECT_EQ(offsetof(GLECMA_Limits, json_nesting),
      offsetof(GLECMA_Limits, function_depth) + sizeof(uint64_t));
  // Then the three of a RegExp object's pattern.
  EXPECT_EQ(offsetof(GLECMA_Limits, regexp_units),
      offsetof(GLECMA_Limits, json_nesting) + sizeof(uint64_t));
  EXPECT_EQ(offsetof(GLECMA_Limits, regexp_groups),
      offsetof(GLECMA_Limits, regexp_units) + sizeof(uint64_t));
  EXPECT_EQ(offsetof(GLECMA_Limits, regexp_program),
      offsetof(GLECMA_Limits, regexp_groups) + sizeof(uint64_t));
  EXPECT_EQ(sizeof(GLECMA_Limits), 128u);
  // The parse options gain the goal and its context at the end.
  EXPECT_EQ(offsetof(GLECMA_ParseOptions, goal),
      offsetof(GLECMA_ParseOptions, features) + sizeof(void *));
  EXPECT_EQ(offsetof(GLECMA_ParseOptions, context),
      offsetof(GLECMA_ParseOptions, goal) + sizeof(uint32_t));
  EXPECT_EQ(sizeof(GLECMA_Failure), offsetof(GLECMA_Failure, limit) +
      sizeof(const char *) + 8 + GLECMA_FEATURE_NAME_MAX + sizeof(const char *));
  // ... and the eval context at the very end.
  EXPECT_EQ(offsetof(GLECMA_ParseOptions, eval_context),
      offsetof(GLECMA_ParseOptions, context) + sizeof(uint32_t));
}

// The structs the goals added: size first, fixed-width members, and no padding the
// compiler chose (contract 22), on a host with 8-byte pointers and one with 4-byte ones.
TEST(AbiLayout, TheGoalsStructsAreSizeFirstWithNoPadding) {
  EXPECT_EQ(offsetof(GLECMA_EvalContext, size), 0u);
  EXPECT_EQ(offsetof(GLECMA_EvalContext, flags), 4u);
  EXPECT_EQ(offsetof(GLECMA_EvalContext, private_name_count), 8u);
  EXPECT_EQ(offsetof(GLECMA_EvalContext, reserved), 12u);
  EXPECT_EQ(offsetof(GLECMA_EvalContext, private_names), 16u);
  EXPECT_EQ(sizeof(GLECMA_EvalContext), 16u + sizeof(void *));
  EXPECT_EQ(offsetof(GLECMA_PrivateName, units), 0u);
  EXPECT_EQ(offsetof(GLECMA_PrivateName, length), sizeof(void *));
  EXPECT_EQ(offsetof(GLECMA_PrivateName, reserved), sizeof(void *) + 4u);
  EXPECT_EQ(sizeof(GLECMA_PrivateName), sizeof(void *) + 8u);
  EXPECT_EQ(offsetof(GLECMA_DynamicFunction, size), 0u);
  EXPECT_EQ(offsetof(GLECMA_DynamicFunction, kind), 4u);
  EXPECT_EQ(offsetof(GLECMA_DynamicFunction, parameters), 8u);
  EXPECT_EQ(sizeof(GLECMA_DynamicFunction), 8u + 2 * sizeof(void *));
  EXPECT_EQ(offsetof(GLECMA_FunctionContext, size), 0u);
  EXPECT_EQ(offsetof(GLECMA_FunctionContext, kind), 4u);
  EXPECT_EQ(offsetof(GLECMA_FunctionContext, start), 8u);
  EXPECT_EQ(offsetof(GLECMA_FunctionContext, end), 16u);
  EXPECT_EQ(offsetof(GLECMA_FunctionContext, flags), 24u);
  EXPECT_EQ(offsetof(GLECMA_FunctionContext, private_name_count), 28u);
  EXPECT_EQ(offsetof(GLECMA_FunctionContext, private_names), 32u);
  EXPECT_EQ(offsetof(GLECMA_FunctionContext, features), 32u + sizeof(void *));
  EXPECT_EQ(sizeof(GLECMA_FunctionContext), 32u + 2 * sizeof(void *));
}

// A caller that declares the header of each size-first struct alone gets the defaults
// of the rest, and nothing is written past it.
TEST(AbiGoals, AHeaderOnlyStructIsTheDefaultsAndIsNotWrittenPast) {
  struct HeaderOnlyEval { uint32_t size; uint32_t flags; };
  Guarded<HeaderOnlyEval> eval;
  eval.header.size = sizeof(HeaderOnlyEval);
  eval.header.flags = 0xFFu;
  ASSERT_EQ(glecma_eval_context_default(reinterpret_cast<GLECMA_EvalContext *>(&eval)), GLECMA_OK);
  EXPECT_TRUE(eval.intact());
  EXPECT_EQ(eval.header.flags, 0u);
  struct HeaderOnlyOptions { uint32_t size; uint32_t reserved; };
  Guarded<HeaderOnlyOptions> options;
  options.header.size = sizeof(HeaderOnlyOptions);
  ASSERT_EQ(glecma_parse_options_default(reinterpret_cast<GLECMA_ParseOptions *>(&options)), GLECMA_OK);
  EXPECT_TRUE(options.intact());
}

TEST(SourceCount, RetainThenReleaseKeepsTheSourceUntilTheLastHolder) {
  GLECMA_Source * source = nullptr;
  ASSERT_EQ(glecma_source_create_utf8("ab\ncd", 5, nullptr, nullptr, nullptr,
                &source),
      GLECMA_OK);
  EXPECT_EQ(glecma_source_retain(source), source);
  glecma_source_release(source);  // the creator's hold
  EXPECT_EQ(glecma_source_code_points(source), 5u);  // still held by the retain
  glecma_source_release(source);
}

TEST(SourceCount, NullIsAccepted) {
  EXPECT_EQ(glecma_source_retain(nullptr), nullptr);
  glecma_source_release(nullptr);
}

// Retained, read and released from many threads at once; run under TSan by
// `make test-tsan`, and the last release is by the creating thread.
TEST(SourceCount, ManyThreadsRetainReadAndRelease) {
  std::string text;
  for (int i = 0; i < 4000; ++i) {
    text += "line \xC3\xA9 \xF0\x9F\x98\x80\n";
  }
  GLECMA_Source * source = nullptr;
  ASSERT_EQ(glecma_source_create_utf8(text.data(), text.size(), nullptr,
                nullptr, nullptr, &source),
      GLECMA_OK);
  const size_t points = glecma_source_code_points(source);
  std::atomic<int> bad{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    GLECMA_Source * mine = glecma_source_retain(source);
    threads.emplace_back([mine, points, &bad] {
      for (int i = 0; i < 200; ++i) {
        GLECMA_Source * again = glecma_source_retain(mine);
        GLECMA_Location location;
        if (glecma_source_code_points(again) != points ||
            glecma_source_location(again, 13 * 7, &location) != GLECMA_OK) {
          bad++;
        }
        glecma_source_release(again);
      }
      glecma_source_release(mine);
    });
  }
  glecma_source_release(source);  // the creator lets go while they run
  for (std::thread & thread : threads) {
    thread.join();
  }
  EXPECT_EQ(bad.load(), 0);
}

TEST(EngineName, CarriesTheBuildsBranchToken) {
  const GRCORE_EngineDescriptor * d = glecma_engine_descriptor();
  ASSERT_NE(d, nullptr);
  const std::string name = d->name;
  EXPECT_EQ(name, std::string("ecmascript") + GHOTIIO_LANG_ECMASCRIPT_BRANCH);
  EXPECT_GT(name.size(), std::string("ecmascript").size());
}

int main(int argc, char * * argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
