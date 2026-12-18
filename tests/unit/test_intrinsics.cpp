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

/**
 * @file
 *
 * The privileged instructions (the Intrinsic family): each against a hand-assembled built-in unit, which only an
 * image-origin seal lets the verifier accept.
 */

#include "../privileged_rig.h"

#include "object/function.h"

#include <cmath>

using namespace glecma_test;

namespace {

int64_t site(Asm & s, GLECMA_SiteKind kind) {
  return static_cast<int64_t>(s.site(kind));
}

// Runs the unit and answers its Number result.
double run_number(PrivRig & r, Asm & s) {
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome = GRCORE_OUTCOME_PAUSED;
  EXPECT_EQ(r.run(record, &outcome), GRCORE_OK);
  EXPECT_TRUE(glecma_value_is_number(r.result()));
  return glecma_number_value(r.result());
}

}  // namespace

TEST(Intrinsics, GetNamesAnIntrinsicOfTheCurrentRealm) {
  PrivRig r;
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_IntrinsicGet, {0, GLECMA_INTRINSIC_OBJECT_PROTOTYPE});
  s.emit(GLECMA_OP_Return, {0});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome), GRCORE_OK) << "reason " << glecma_interp_reason(r.w.agent);
  EXPECT_TRUE(glecma_value_is_object(r.result()));
}

TEST(Intrinsics, HasBrandSaysWhatBrandAnObjectIs) {
  PrivRig r;
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_NewObject, {0, site(s, GLECMA_SITE_LITERAL)});
  s.emit(GLECMA_OP_IntrinsicHasBrand, {1, 0, 0});  // an ordinary object
  s.emit(GLECMA_OP_IntrinsicHasBrand, {2, 0, 2});  // not an error
  s.emit(GLECMA_OP_StrictEqual, {3, 1, 2, site(s, GLECMA_SITE_COMPARISON)});
  s.emit(GLECMA_OP_Return, {1});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome), GRCORE_OK);
  EXPECT_EQ(r.result(), GLECMA_TRUE);
}

TEST(Intrinsics, ToLengthClampsAndConverts) {
  struct Case {
    double in;
    double out;
  } cases[] = {{3.7, 3}, {-5, 0}, {0, 0}, {1e300, 9007199254740991.0}, {NAN, 0}, {INFINITY, 9007199254740991.0}};
  for (const Case & c : cases) {
    PrivRig r;
    Asm s;
    uint64_t bits;
    std::memcpy(&bits, &c.in, sizeof(bits));
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadConst, {0, s.number(bits)});
    s.emit(GLECMA_OP_IntrinsicToLength, {1, 0});
    s.emit(GLECMA_OP_Return, {1});
    EXPECT_EQ(run_number(r, s), c.out) << c.in;
  }
  {
    // A string is converted as ToNumber converts it.
    PrivRig r;
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadConst, {0, s.string("12")});
    s.emit(GLECMA_OP_IntrinsicToLength, {1, 0});
    s.emit(GLECMA_OP_Return, {1});
    EXPECT_EQ(run_number(r, s), 12.0);
  }
}

TEST(Intrinsics, ThrowRaisesTheErrorOfTheCode) {
  PrivRig r;
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_IntrinsicThrow, {3, 0, 0});  // not callable: a TypeError
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  EXPECT_EQ(r.run(record, &outcome), GRCORE_ERR_GUEST);
  GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
  EXPECT_TRUE(glecma_error_kind(r.w.agent, r.pending(), &kind));
  EXPECT_EQ(kind, GLECMA_ERROR_TYPE);
}

TEST(Intrinsics, ObjectOperationsDefineHaveAndDelete) {
  PrivRig r;
  Asm t;
  t.emit(GLECMA_OP_Entry);
  t.emit(GLECMA_OP_NewObject, {0, site(t, GLECMA_SITE_LITERAL)});
  t.emit(GLECMA_OP_LoadConst, {1, t.string("k")});
  t.emit(GLECMA_OP_LoadInt, {2, 41});
  t.emit(GLECMA_OP_IntrinsicCreateDataPropertyOrThrow, {0, 1, 2});
  t.emit(GLECMA_OP_IntrinsicHasProperty, {3, 0, 1});
  t.emit(GLECMA_OP_IntrinsicDeletePropertyOrThrow, {0, 1});
  t.emit(GLECMA_OP_IntrinsicHasProperty, {4, 0, 1});
  t.emit(GLECMA_OP_StrictEqual, {5, 3, 4, site(t, GLECMA_SITE_COMPARISON)});  // true !== false
  t.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(t);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome), GRCORE_OK);
  EXPECT_EQ(r.result(), GLECMA_TRUE);
}

TEST(Intrinsics, GetMethodAnswersUndefinedForAbsentAndThrowsForANonFunction) {
  {
    PrivRig r;
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_NewObject, {0, site(s, GLECMA_SITE_LITERAL)});
    s.emit(GLECMA_OP_LoadConst, {1, s.string("missing")});
    s.emit(GLECMA_OP_IntrinsicGetMethod, {2, 0, 1});
    s.emit(GLECMA_OP_Return, {2});
    GLECMA_Handle record = r.install(s);
    GRCORE_Outcome outcome;
    ASSERT_EQ(r.run(record, &outcome), GRCORE_OK);
    EXPECT_EQ(r.result(), GLECMA_UNDEFINED);
  }
  {
    PrivRig r;
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_NewObject, {0, site(s, GLECMA_SITE_LITERAL)});
    s.emit(GLECMA_OP_LoadConst, {1, s.string("k")});
    s.emit(GLECMA_OP_LoadInt, {2, 5});
    s.emit(GLECMA_OP_IntrinsicCreateDataPropertyOrThrow, {0, 1, 2});
    s.emit(GLECMA_OP_IntrinsicGetMethod, {3, 0, 1});
    s.emit(GLECMA_OP_Return, {3});
    GLECMA_Handle record = r.install(s);
    GRCORE_Outcome outcome;
    EXPECT_EQ(r.run(record, &outcome), GRCORE_ERR_GUEST);
    GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
    EXPECT_TRUE(glecma_error_kind(r.w.agent, r.pending(), &kind));
    EXPECT_EQ(kind, GLECMA_ERROR_TYPE);
  }
}

TEST(Intrinsics, ToPrimitiveOfAnObjectWithoutItsRoutineEndsWithTheUnsupportedReason) {
  PrivRig r;
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_NewObject, {0, site(s, GLECMA_SITE_LITERAL)});
  s.emit(GLECMA_OP_IntrinsicToPrimitive, {1, 0, 0});
  s.emit(GLECMA_OP_Return, {1});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  EXPECT_EQ(r.run(record, &outcome), GRCORE_ERR_LIMIT);
  EXPECT_EQ(glecma_interp_reason(r.w.agent), GLECMA_REASON_UNSUPPORTED);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
