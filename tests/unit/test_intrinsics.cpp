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

#include "../driver.h"
#include "../privileged_rig.h"

#include "builtins/image.h"
#include "key/key.h"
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

namespace {

// An object whose valueOf is the test native (1000 plus its argument count), or with no method at all.
GLECMA_Handle ObjectWithValueOf(GLECMA_Agent * a, bool with_method) {
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "valueOf", counting_native};
  GLECMA_Handle object = new_object(a);
  if (with_method) {
    GLECMA_Handle fn = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
    EXPECT_TRUE(define(a, object, name_key(a, "valueOf"), data_desc(fn)));
  }
  return object;
}

GRCORE_Result RunConversion(PrivRig & r, uint32_t opcode, int64_t hint, bool with_method) {
  GLECMA_Handle object = ObjectWithValueOf(r.w.agent, with_method);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {0});
  if (opcode == GLECMA_OP_IntrinsicToPrimitive) {
    s.emit(opcode, {1, 0, hint});
  } else {
    s.emit(opcode, {1, 0});
  }
  s.emit(GLECMA_OP_Return, {1});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  GRCORE_Result result = r.run(record, &outcome, object);
  if (result == GRCORE_ERR_LIMIT) {
    GLECMA_InterpStats st = glecma_interp_stats(r.w.agent);
    ADD_FAILURE() << "ended with reason " << glecma_interp_reason(r.w.agent) << " at opcode " << st.unsupported_opcode
                  << " offset " << st.unsupported_offset;
  }
  return result;
}

}  // namespace

TEST(Intrinsics, TheImageLoadsAndRegistersItsRoutines) {
  PrivRig r;
  GLECMA_Failure failure = {};
  failure.size = sizeof(failure);
  ASSERT_EQ(glecma_builtin_image_register(r.w.agent, r.realm, &failure), GLECMA_OK)
      << (failure.message != nullptr ? failure.message : "");
}

TEST(Intrinsics, ToPrimitiveOfAnObjectRunsTheImagesRoutine) {
  for (int64_t hint : {0, 1, 2}) {
    PrivRig r;
    ASSERT_EQ(RunConversion(r, GLECMA_OP_IntrinsicToPrimitive, hint, true), GRCORE_OK) << hint;
    EXPECT_EQ(glecma_number_value(r.result()), 1000.0) << hint;
    EXPECT_GT(glecma_interp_stats(r.w.agent).delegates, 0u);
  }
}

TEST(Intrinsics, ToPrimitiveOfAnObjectWithNoMethodThrowsATypeError) {
  PrivRig r;
  ASSERT_EQ(RunConversion(r, GLECMA_OP_IntrinsicToPrimitive, 1, false), GRCORE_ERR_GUEST);
  GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
  EXPECT_TRUE(glecma_error_kind(r.w.agent, r.pending(), &kind));
  EXPECT_EQ(kind, GLECMA_ERROR_TYPE);
}

TEST(Intrinsics, ToLengthAndToPropertyKeyOfAnObjectRunTheImagesRoutines) {
  {
    PrivRig r;
    ASSERT_EQ(RunConversion(r, GLECMA_OP_IntrinsicToLength, 0, true), GRCORE_OK);
    EXPECT_EQ(glecma_number_value(r.result()), 1000.0);
  }
  {
    PrivRig r;
    ASSERT_EQ(RunConversion(r, GLECMA_OP_IntrinsicToPropertyKey, 0, true), GRCORE_OK);
    EXPECT_TRUE(glecma_value_is_string(r.result()));
  }
}

TEST(Intrinsics, WellKnownAnswersTheAgentsSymbol) {
  PrivRig r;
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_IntrinsicWellKnown, {0, GLECMA_WELL_KNOWN_ITERATOR});
  s.emit(GLECMA_OP_Return, {0});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome), GRCORE_OK);
  GLECMA_Handle expected = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_symbol_well_known(r.w.agent, GLECMA_WELL_KNOWN_ITERATOR, &expected, nullptr), GLECMA_OK);
  GLECMA_Value want = GLECMA_UNDEFINED;
  ASSERT_EQ(glecma_handle_get(r.w.agent, expected, &want), GLECMA_OK);
  EXPECT_EQ(r.result(), want);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

/* ---- The iteration protocol's general path ------------------------------------------------------------------ */

namespace {

struct IterState {
  int next_index = 0;
  int limit = 3;
  int closes = 0;
  bool close_throws = false;
  bool close_answers_primitive = false;
};

IterState & iter() {
  static IterState state;
  return state;
}

GLECMA_Handle ResultObject(GLECMA_Agent * a, bool done, int32_t value) {
  GLECMA_Handle o = new_object(a);
  EXPECT_TRUE(define(a, o, name_key(a, "done"), data_desc(hold(a, glecma_value_from_bool(done)))));
  EXPECT_TRUE(define(a, o, name_key(a, "value"), data_desc(num(a, value))));
  return o;
}

GLECMA_Result NextNative(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  int i = iter().next_index++;
  GLECMA_Handle o = ResultObject(a, i >= iter().limit, i);
  return glecma_done_value(a, out, get(a, o), failure);
}

GLECMA_Result ReturnNative(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  iter().closes++;
  if (iter().close_throws) {
    return glecma_throw_type_error(a, out, "close failed", failure);
  }
  if (iter().close_answers_primitive) {
    return glecma_done_value(a, out, glecma_number_from_int32(1), failure);
  }
  GLECMA_Handle o = new_object(a);
  return glecma_done_value(a, out, get(a, o), failure);
}

GLECMA_Handle NativeFn(GLECMA_Agent * a, GLECMA_NativeFn fn, const char * name) {
  static GLECMA_Native entries[4];
  static int used = 0;
  GLECMA_Native & e = entries[used++ % 4];
  e = {sizeof(GLECMA_Native), 0, name, fn};
  GLECMA_Handle f = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_native_function_new(a, &e, GLECMA_NO_HANDLE, &f, nullptr), GLECMA_OK);
  return f;
}

GLECMA_Result IteratorMethod(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Handle it = new_object(a);
  EXPECT_TRUE(define(a, it, name_key(a, "next"), data_desc(NativeFn(a, NextNative, "next"))));
  EXPECT_TRUE(define(a, it, name_key(a, "return"), data_desc(NativeFn(a, ReturnNative, "return"))));
  return glecma_done_value(a, out, get(a, it), failure);
}

// An iterable whose @@iterator is the native above.
GLECMA_Handle Iterable(PrivRig & r) {
  GLECMA_Agent * a = r.w.agent;
  GLECMA_Handle o = new_object(a);
  GLECMA_Handle symbol = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_symbol_well_known(a, GLECMA_WELL_KNOWN_ITERATOR, &symbol, nullptr), GLECMA_OK);
  EXPECT_TRUE(define(a, o, symbol, data_desc(NativeFn(a, IteratorMethod, "iterator"))));
  return o;
}

}  // namespace

TEST(Intrinsics, AnIteratorIsSteppedToItsEndThroughTheImagesRoutines) {
  PrivRig r;
  iter() = IterState();
  GLECMA_Handle iterable = Iterable(r);
  Asm s;
  int done = s.label(), loop = s.label();
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {0});
  s.emit(GLECMA_OP_GetIterator, {1, 2, 0});
  s.emit(GLECMA_OP_LoadInt, {4, 0});
  s.bind(loop);
  s.emit(GLECMA_OP_IteratorStep, {3, 1, 2, done});
  s.emit(GLECMA_OP_Add, {4, 4, 3, site(s, GLECMA_SITE_ARITHMETIC)});
  s.emit(GLECMA_OP_JumpLoop, {loop});
  s.bind(done);
  s.emit(GLECMA_OP_Return, {4});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome, iterable), GRCORE_OK);
  EXPECT_EQ(glecma_number_value(r.result()), 3.0); // 0 + 1 + 2
  EXPECT_EQ(iter().closes, 0);                       // a finished iterator is not closed
}

TEST(Intrinsics, AnIteratorLeftEarlyIsClosedAndTheClosingChecked) {
  for (int variant = 0; variant < 4; variant++) {
    PrivRig r;
    iter() = IterState();
    iter().close_throws = variant == 1;
    iter().close_answers_primitive = variant == 2;
    GLECMA_Handle iterable = Iterable(r);
    Asm s;
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_LoadThis, {0});
    s.emit(GLECMA_OP_GetIterator, {1, 2, 0});
    s.emit(GLECMA_OP_IteratorClose, {1, variant == 3 ? 1 : 0});
    s.emit(GLECMA_OP_LoadInt, {3, 7});
    s.emit(GLECMA_OP_Return, {3});
    GLECMA_Handle record = r.install(s);
    GRCORE_Outcome outcome;
    GRCORE_Result result = r.run(record, &outcome, iterable);
    EXPECT_EQ(iter().closes, 1) << variant;
    if (variant == 0 || variant == 3) {
      EXPECT_EQ(result, GRCORE_OK) << variant;
      EXPECT_EQ(glecma_number_value(r.result()), 7.0);
    } else {
      // The closing's own error is the completion unless a throw is already in hand (flag 1): variant 3 swallowed
      // a closer that did not throw, so it is only the plain case; the throwing and primitive closers fail.
      EXPECT_EQ(result, GRCORE_ERR_GUEST) << variant;
    }
  }
}

TEST(Intrinsics, ATrailingThrowCompletionSwallowsTheErrorsOfClosing) {
  PrivRig r;
  iter() = IterState();
  iter().close_throws = true;
  GLECMA_Handle iterable = Iterable(r);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {0});
  s.emit(GLECMA_OP_GetIterator, {1, 2, 0});
  s.emit(GLECMA_OP_IteratorClose, {1, 1});
  s.emit(GLECMA_OP_LoadInt, {3, 7});
  s.emit(GLECMA_OP_Return, {3});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome, iterable), GRCORE_OK);
  EXPECT_EQ(iter().closes, 1);
  EXPECT_EQ(glecma_number_value(r.result()), 7.0);
}

TEST(Intrinsics, AnObjectWithNoIteratorMethodIsNotIterable) {
  PrivRig r;
  iter() = IterState();
  GLECMA_Handle plain = new_object(r.w.agent);
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {0});
  s.emit(GLECMA_OP_GetIterator, {1, 2, 0});
  s.emit(GLECMA_OP_Return, {1});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome, plain), GRCORE_ERR_GUEST);
  GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
  EXPECT_TRUE(glecma_error_kind(r.w.agent, r.pending(), &kind));
  EXPECT_EQ(kind, GLECMA_ERROR_TYPE);
}

// The Proxy exotic object's delegation targets are stubs: a delegating override of the test host type that reaches
// one ends the run with the internal unsupported reason (limit result), never a value or a catchable error.
TEST(Intrinsics, AProxyDelegationStubEndsTheRunUnsupported) {
  PrivRig r;
  Driver d(r.w.agent);
  d.stub_get_routine = GLECMA_ROUTINE_PROXY_GET;
  GLECMA_Handle exotic = d.new_exotic();
  Asm s;
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {0});
  s.emit(GLECMA_OP_LoadConst, {1, s.string("p")});
  s.emit(GLECMA_OP_GetKeyed, {2, 0, 1, site(s, GLECMA_SITE_KEYED)});
  s.emit(GLECMA_OP_Return, {2});
  GLECMA_Handle record = r.install(s);
  GRCORE_Outcome outcome;
  EXPECT_EQ(r.run(record, &outcome, exotic), GRCORE_ERR_LIMIT);
  EXPECT_EQ(glecma_interp_reason(r.w.agent), GLECMA_REASON_UNSUPPORTED);
  EXPECT_EQ(r.pending(), GLECMA_UNDEFINED); // no handler could have caught it
}
