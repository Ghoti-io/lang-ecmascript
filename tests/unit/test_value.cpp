// SPDX-License-Identifier: LGPL-3.0-only
//
// The value word: every class round-trips through it, every NaN becomes one,
// the int32 form is never observable, the spare tag stays unused, and for
// every reference both this engine's codec and the conservative decoder name
// the cell while no non-reference is traced precisely.

#include "../agent_fixture.h"

#include <ghoti.io/lang-ecmascript/engine.h>
#include <ghoti.io/runtime-core/a/engine.h>

#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

using namespace glecma_test;

namespace {

uint64_t bits(double d) {
  uint64_t b;
  std::memcpy(&b, &d, sizeof(b));
  return b;
}

double from_bits(uint64_t b) {
  double d;
  std::memcpy(&d, &b, sizeof(d));
  return d;
}

// Restores the int32 form to its default when a test that forces it ends.
struct Int32Form {
  explicit Int32Form(bool on) { glecma_value_set_int32_form(on); }
  ~Int32Form() { glecma_value_set_int32_form(true); }
};

// Every class a word can hold, and nothing else.
enum class Class { Double, Int32, Undefined, Null, Boolean, Sentinel, Object, String, Symbol, BigInt, Spare, Invalid };

Class class_of(GLECMA_Value v) {
  int classes = 0;
  Class c = Class::Invalid;
  auto is = [&](bool b, Class k) {
    if (b) {
      classes++;
      c = k;
    }
  };
  is(glecma_value_is_double(v) && (v >> 48) != 0xFFF8u, Class::Double);
  is(glecma_value_is_int32(v), Class::Int32);
  is(glecma_value_is_undefined(v), Class::Undefined);
  is(glecma_value_is_null(v), Class::Null);
  is(glecma_value_is_boolean(v), Class::Boolean);
  is(glecma_value_is_sentinel(v), Class::Sentinel);
  is(glecma_value_is_object(v), Class::Object);
  is(glecma_value_is_string(v), Class::String);
  is(glecma_value_is_symbol(v), Class::Symbol);
  is(glecma_value_is_bigint(v), Class::BigInt);
  is(glecma_value_tag(v) == GLECMA_TAG_SPARE, Class::Spare);
  return classes == 1 ? c : Class::Invalid;
}

std::vector<double> double_classes() {
  std::vector<double> d = {0.0, -0.0, std::numeric_limits<double>::infinity(),
      -std::numeric_limits<double>::infinity(), std::numeric_limits<double>::denorm_min(),
      -std::numeric_limits<double>::denorm_min(), from_bits(0x000FFFFFFFFFFFFFull),
      from_bits(0x800FFFFFFFFFFFFFull), std::numeric_limits<double>::min(),
      std::numeric_limits<double>::max(), -std::numeric_limits<double>::max(), 0.5, -0.5, 1.5,
      2147483647.5, 2147483648.0, -2147483649.0, 4294967296.0, 9007199254740993.0,
      1e300, -1e-300, 3.141592653589793};
  return d;
}

// NaN payloads of every shape: quiet and signalling, both signs, the payload's
// extremes, the patterns that sit where the tags are, and a random spread.
std::vector<uint64_t> nan_patterns() {
  std::vector<uint64_t> p = {0x7FF8000000000000ull, 0xFFF8000000000000ull, 0x7FF0000000000001ull,
      0xFFF0000000000001ull, 0x7FFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, 0x7FF4000000000000ull,
      0xFFF9000000000005ull, 0xFFFA000000000000ull, 0xFFFB000000000000ull, 0xFFFC0000DEADBEE0ull,
      0xFFFD000000001230ull, 0xFFFE000000000000ull, 0xFFFF000000000010ull, 0x7FF8000000000001ull};
  std::mt19937_64 rng(42);
  for (int i = 0; i < 4096; i++) {
    uint64_t payload = rng() & 0x000FFFFFFFFFFFFFull;
    if (payload == 0) {
      payload = 1;
    }
    uint64_t sign = (rng() & 1) ? 0x8000000000000000ull : 0;
    p.push_back(sign | 0x7FF0000000000000ull | payload);
  }
  return p;
}

}  // namespace

TEST(ValueWord, EveryDoubleClassRoundTrips) {
  for (bool form : {true, false}) {
    Int32Form f(form);
    for (double d : double_classes()) {
      GLECMA_Value v = glecma_number(d);
      ASSERT_TRUE(glecma_value_is_number(v)) << d;
      EXPECT_EQ(bits(glecma_number_value(v)), bits(d)) << "the bits of " << d << " changed";
      Class c = class_of(v);
      EXPECT_TRUE(c == Class::Double || c == Class::Int32) << d;
    }
  }
}

TEST(ValueWord, EveryNaNPayloadBecomesTheOneCanonicalNaN) {
  for (uint64_t pattern : nan_patterns()) {
    double d = from_bits(pattern);
    ASSERT_TRUE(std::isnan(d));
    GLECMA_Value v = glecma_number(d);
    EXPECT_EQ(v, GLECMA_VALUE_CANONICAL_NAN) << std::hex << pattern;
    EXPECT_EQ(class_of(v), Class::Double);
  }
}

TEST(ValueWord, NegativeZeroIsNeverAnInt32AndPositiveZeroIsDistinct) {
  GLECMA_Value nz = glecma_number(-0.0);
  GLECMA_Value pz = glecma_number(0.0);
  EXPECT_FALSE(glecma_value_is_int32(nz));
  EXPECT_TRUE(std::signbit(glecma_number_value(nz)));
  EXPECT_FALSE(std::signbit(glecma_number_value(pz)));
  EXPECT_NE(nz, pz);
  EXPECT_FALSE(glecma_number_same_value(nz, pz));
  EXPECT_TRUE(glecma_number_same_value_zero(nz, pz));
  EXPECT_TRUE(glecma_number_equal(nz, pz));
}

TEST(ValueWord, TheInt32BoundsAndTheirNeighbours) {
  Int32Form f(true);
  const double in[] = {0.0, 1.0, -1.0, 2147483647.0, -2147483648.0};
  for (double d : in) {
    GLECMA_Value v = glecma_number(d);
    EXPECT_TRUE(glecma_value_is_int32(v)) << d;
    EXPECT_EQ(glecma_number_value(v), d);
  }
  const double out[] = {2147483648.0, -2147483649.0, 0.5, -0.0, 1e10};
  for (double d : out) {
    EXPECT_FALSE(glecma_value_is_int32(glecma_number(d))) << d;
  }
  EXPECT_EQ(glecma_value_int32(glecma_number_from_int32(INT32_MIN)), INT32_MIN);
  EXPECT_EQ(glecma_value_int32(glecma_number_from_int32(INT32_MAX)), INT32_MAX);
}

TEST(ValueWord, BooleansUndefinedNullAndEverySentinelAreDistinctClasses) {
  EXPECT_EQ(class_of(GLECMA_UNDEFINED), Class::Undefined);
  EXPECT_EQ(class_of(GLECMA_NULL), Class::Null);
  EXPECT_EQ(class_of(GLECMA_TRUE), Class::Boolean);
  EXPECT_EQ(class_of(GLECMA_FALSE), Class::Boolean);
  EXPECT_EQ(glecma_value_from_bool(true), GLECMA_TRUE);
  EXPECT_EQ(glecma_value_from_bool(false), GLECMA_FALSE);
  for (GLECMA_Value s : {GLECMA_UNINITIALIZED, GLECMA_HOLE, GLECMA_ABSENT}) {
    EXPECT_EQ(class_of(s), Class::Sentinel);
    EXPECT_FALSE(glecma_value_is_number(s));
    EXPECT_FALSE(glecma_value_is_reference(s));
  }
  // No sentinel equals a script value of any class.
  std::vector<GLECMA_Value> script = {GLECMA_UNDEFINED, GLECMA_NULL, GLECMA_TRUE, GLECMA_FALSE,
      glecma_number(0.0), glecma_number(-0.0), glecma_number(NAN), glecma_number(1.0)};
  for (GLECMA_Value s : {GLECMA_UNINITIALIZED, GLECMA_HOLE, GLECMA_ABSENT}) {
    for (GLECMA_Value v : script) {
      EXPECT_NE(s, v);
    }
  }
}

TEST(ValueWord, EachHeapTypeTagRoundTripsAnAddress) {
  World w(steady());
  Scope scope(w.agent);
  GLECMA_Handle h;
  ASSERT_EQ(glecma_slots_new(w.agent, 1, &h, nullptr), GLECMA_OK);
  void * cell = glecma_value_cell(get(w.agent, h));
  const uint64_t tags[] = {GLECMA_TAG_OBJECT, GLECMA_TAG_STRING, GLECMA_TAG_SYMBOL, GLECMA_TAG_BIGINT};
  const Class classes[] = {Class::Object, Class::String, Class::Symbol, Class::BigInt};
  for (int i = 0; i < 4; i++) {
    GLECMA_Value v = glecma_value_from_cell(tags[i], cell);
    EXPECT_EQ(class_of(v), classes[i]);
    EXPECT_TRUE(glecma_value_is_reference(v));
    EXPECT_FALSE(glecma_value_is_number(v));
    EXPECT_EQ(glecma_value_cell(v), cell);
  }
}

TEST(ValueWord, TheSpareTagIsReservedAndNothingMakesIt) {
  // The constructors make every class but the spare one.
  for (uint64_t pattern : nan_patterns()) {
    EXPECT_NE(class_of(glecma_number(from_bits(pattern))), Class::Spare);
  }
  for (double d : double_classes()) {
    EXPECT_NE(class_of(glecma_number(d)), Class::Spare);
  }
  // A word with it would be neither a number nor a reference, so nothing would
  // trace it and nothing would read it as a Number.
  GLECMA_Value spare = glecma_value_tagged(GLECMA_TAG_SPARE, 0);
  EXPECT_FALSE(glecma_value_is_reference(spare));
  EXPECT_FALSE(glecma_value_is_number(spare));
  EXPECT_EQ(class_of(spare), Class::Spare);
}

TEST(ValueWord, TheCodecIsTheReferenceTagTestAndTheAddressMask) {
  EXPECT_TRUE(grcore_value_codec_valid(&glecma_value_codec));
  EXPECT_EQ(glecma_value_codec.tag_mask, GLECMA_VALUE_REFERENCE_BITS);
  EXPECT_EQ(glecma_value_codec.tag_value, GLECMA_VALUE_REFERENCE_BITS);
  EXPECT_EQ(glecma_value_codec.mask, GLECMA_VALUE_ADDRESS_MASK);
  EXPECT_EQ(glecma_value_codec.shift, 0u);
  EXPECT_EQ(glecma_value_codec.base, 0u);
  // The engine descriptor's conservative decoder is the same address mask,
  // with no tag test.
  const GRCORE_EngineDescriptor * d = glecma_engine_descriptor();
  EXPECT_EQ(d->decoder.mask, GLECMA_VALUE_ADDRESS_MASK);
  EXPECT_EQ(d->decoder.shift, 0u);
  EXPECT_EQ(d->decoder.base, 0u);
}

namespace {

bool codec_test(const GRCORE_ValueCodec & c, uint64_t w) {
  return (w & c.tag_mask) == c.tag_value;
}
uint64_t codec_decode(const GRCORE_ValueCodec & c, uint64_t w) {
  return ((w & c.mask) >> c.shift) + c.base;
}

}  // namespace

// For every reference word over generated heaps, the codec's tag test passes
// and both it and the conservative decoder give the cell; for every word that
// is not a reference, the tag test fails, so precise tracing never reads one.
TEST(ValueWord, CodecAndConservativeDecoderAgreeOnEveryReferenceOverGeneratedHeaps) {
  const GRCORE_ConservativeDecoder & cons = glecma_engine_descriptor()->decoder;
  for (unsigned seed = 1; seed <= 4; seed++) {
    World w(steady());
    Scope scope(w.agent);
    std::mt19937 rng(seed);
    for (int i = 0; i < 400; i++) {
      GLECMA_Handle h;
      ASSERT_EQ(glecma_slots_new(w.agent, rng() % 64, &h, nullptr), GLECMA_OK);
      GLECMA_Value v = get(w.agent, h);
      uint64_t cell = (uint64_t)(uintptr_t)glecma_value_cell(v);
      for (uint64_t tag : {GLECMA_TAG_OBJECT, GLECMA_TAG_STRING, GLECMA_TAG_SYMBOL, GLECMA_TAG_BIGINT}) {
        GLECMA_Value r = glecma_value_from_cell(tag, (void *)(uintptr_t)cell);
        ASSERT_TRUE(codec_test(glecma_value_codec, r));
        ASSERT_EQ(codec_decode(glecma_value_codec, r), cell);
        ASSERT_EQ(((r & cons.mask) >> cons.shift) + cons.base, cell);
        ASSERT_TRUE(grheap_contains(w.heap, (void *)(uintptr_t)codec_decode(glecma_value_codec, r)));
      }
    }
  }
  std::mt19937_64 rng(7);
  for (int i = 0; i < 200000; i++) {
    double d = from_bits(rng());
    GLECMA_Value n = glecma_number(d);
    ASSERT_FALSE(codec_test(glecma_value_codec, n)) << std::hex << n;
  }
  for (GLECMA_Value v : {GLECMA_UNDEFINED, GLECMA_NULL, GLECMA_TRUE, GLECMA_FALSE, GLECMA_UNINITIALIZED,
           GLECMA_HOLE, GLECMA_ABSENT, glecma_number_from_int32(-1), glecma_number_from_int32(INT32_MIN),
           glecma_value_tagged(GLECMA_TAG_SPARE, 0x123450)}) {
    EXPECT_FALSE(codec_test(glecma_value_codec, v)) << std::hex << v;
  }
}

// A generated sequence of stores, loads and comparisons answers the same with
// the int32 form forced on and forced off: which form holds a Number is never
// observable.
TEST(ValueWord, TheInt32FormIsNeverObservable) {
  auto run = [](bool form) {
    Int32Form f(form);
    World w(steady());
    Scope scope(w.agent);
    std::mt19937 rng(99);
    const uint32_t n = 64;
    GLECMA_Handle a;
    EXPECT_EQ(glecma_slots_new(w.agent, n, &a, nullptr), GLECMA_OK);
    std::vector<uint64_t> answers;
    const double pool[] = {0.0, -0.0, 1.0, -1.0, 2147483647.0, -2147483648.0, 2147483648.0, 0.5, NAN,
        INFINITY, -INFINITY, 3.0, 3.0000000000000004, 1e-320};
    for (int step = 0; step < 20000; step++) {
      uint32_t i = rng() % n;
      uint32_t j = rng() % n;
      switch (rng() % 4) {
        case 0: {
          double d = pool[rng() % (sizeof(pool) / sizeof(pool[0]))];
          if (rng() % 3 == 0) {
            d = static_cast<double>(static_cast<int32_t>(rng()));
          }
          EXPECT_EQ(glecma_slots_set(w.agent, a, i, glecma_number(d)), GLECMA_OK);
          break;
        }
        case 1: {
          GLECMA_Value x, y;
          EXPECT_EQ(glecma_slots_get(w.agent, a, i, &x), GLECMA_OK);
          EXPECT_EQ(glecma_slots_get(w.agent, a, j, &y), GLECMA_OK);
          if (glecma_value_is_number(x) && glecma_value_is_number(y)) {
            answers.push_back((glecma_number_equal(x, y) ? 1u : 0u) | (glecma_number_same_value(x, y) ? 2u : 0u) |
                (glecma_number_same_value_zero(x, y) ? 4u : 0u));
          }
          break;
        }
        case 2: {
          GLECMA_Value x;
          EXPECT_EQ(glecma_slots_get(w.agent, a, i, &x), GLECMA_OK);
          if (glecma_value_is_number(x)) {
            answers.push_back(bits(glecma_number_value(x)));
          }
          break;
        }
        default: {
          GLECMA_Value x;
          EXPECT_EQ(glecma_slots_get(w.agent, a, i, &x), GLECMA_OK);
          EXPECT_EQ(glecma_slots_set(w.agent, a, j, x), GLECMA_OK);
          break;
        }
      }
    }
    return answers;
  };
  std::vector<uint64_t> on = run(true);
  std::vector<uint64_t> off = run(false);
  ASSERT_FALSE(on.empty());
  EXPECT_EQ(on, off);
}

TEST(ValueWord, TheNumberComparisonsFollowTheirClauses) {
  for (bool form : {true, false}) {
    Int32Form f(form);
    GLECMA_Value nan = glecma_number(NAN);
    GLECMA_Value one = glecma_number(1.0);
    GLECMA_Value one_double = glecma_double_bits(1.0);  // the double form of an integral value
    // Number::equal (clause 6.1.6.1.13).
    EXPECT_FALSE(glecma_number_equal(nan, nan));
    EXPECT_TRUE(glecma_number_equal(one, one_double));
    // Number::sameValue (clause 6.1.6.1.14).
    EXPECT_TRUE(glecma_number_same_value(nan, nan));
    EXPECT_TRUE(glecma_number_same_value(one, one_double));
    // Number::sameValueZero (clause 6.1.6.1.15).
    EXPECT_TRUE(glecma_number_same_value_zero(nan, nan));
    EXPECT_FALSE(glecma_number_same_value_zero(one, nan));
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
