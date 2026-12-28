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

// The invariant checker (clause 6.1.7.3): seen to pass over the ordinary
// methods, and seen to fail on each kind of liar the test exotic type can
// plant, with its control (the same steps, no lie) passing.

#include "../driver.h"

using namespace glecma_test;

namespace {

struct Check {
  GLECMA_Agent * a;
  GLECMA_Handle record;
  explicit Check(GLECMA_Agent * agent) : a(agent), record(hold(agent, GLECMA_UNDEFINED)) {}
  std::string operator()(GLECMA_Handle o) {
    uint32_t n = 0;
    const char * message = nullptr;
    EXPECT_EQ(glecma_invariants_check(a, record, o, &n, &message, nullptr), GLECMA_OK);
    return n == 0 ? "" : message;
  }
};

// The steps every liar case shares: a non-configurable, non-writable
// property and a configurable one, then the object made non-extensible.
GLECMA_Handle prepared(Driver & d, Check & check) {
  GLECMA_Agent * a = d.agent;
  GLECMA_Handle x = d.new_exotic();
  EXPECT_TRUE(define(a, x, name_key(a, "fixed"), data_desc(num(a, 1), false, true, false)));
  EXPECT_TRUE(define(a, x, name_key(a, "loose"), data_desc(num(a, 2))));
  EXPECT_EQ(check(x), "");
  EXPECT_TRUE(d.prevent(x).b);
  EXPECT_EQ(check(x), "");
  return x;
}

}  // namespace

TEST(Invariants, TheOrdinaryMethodsKeepThem) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  Check check(a);
  GLECMA_Handle o = new_object(a), x = d.new_exotic(o);
  for (GLECMA_Handle t : {o, x}) {
    EXPECT_EQ(check(t), "");
    EXPECT_TRUE(define(a, t, name_key(a, "n"), data_desc(num(a, 1), true, true, false)));
    EXPECT_EQ(check(t), "");
    EXPECT_TRUE(d.define(t, name_key(a, "n"), data_desc(num(a, 2), false, true, false)).b);
    EXPECT_EQ(check(t), "") << "a non-configurable writable property may become non-writable";
    EXPECT_TRUE(d.del(t, name_key(a, "n")).b == false);
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    ASSERT_EQ(glecma_op_set_integrity_level(a, t, GLECMA_INTEGRITY_FROZEN, &out, nullptr), GLECMA_OK);
    EXPECT_TRUE(d.finish(out, Kind::Bool).b);
    EXPECT_EQ(check(t), "");
    collect(w);
    EXPECT_EQ(check(t), "") << "the record survives a collection";
  }
  // Undetermined facts conclude nothing: an exotic object that delegates
  // everything is checked without being driven.
  d.delegate_mask = (1u << X_CALL) - 1u;
  EXPECT_EQ(check(x), "");
  d.delegate_mask = 0;
}

TEST(Invariants, ANonConfigurablePropertyReportedAbsentIsCaught) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  Check check(w.agent);
  GLECMA_Handle x = prepared(d, check);
  EXPECT_EQ(check(x), "") << "the control";
  d.lie = 1;
  EXPECT_EQ(check(x), "A property seen non-configurable was reported absent");
  d.lie = 0;
}

TEST(Invariants, ExtensibleAfterNotIsCaught) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  Check check(w.agent);
  GLECMA_Handle x = prepared(d, check);
  d.lie = 2;
  EXPECT_EQ(check(x), "[[IsExtensible]] answered true after answering false");
  d.lie = 0;
}

TEST(Invariants, ADuplicateKeyIsCaught) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  Check check(w.agent);
  GLECMA_Handle x = prepared(d, check);
  d.lie = 3;
  EXPECT_EQ(check(x), "[[OwnPropertyKeys]] named a key twice");
  d.lie = 0;
}

TEST(Invariants, AKeyGainedByANonExtensibleObjectIsCaught) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  Check check(w.agent);
  GLECMA_Handle x = prepared(d, check);
  d.lie = 4;
  EXPECT_EQ(check(x), "A non-extensible object gained a key");
  d.lie = 0;
}

// The storage written past the object's own methods, as a defect in an
// exotic type would: a configurable property may go, a non-configurable one
// may not: its absence is seen in the key list first (and in its
// [[GetOwnProperty]], which ANonConfigurablePropertyReportedAbsentIsCaught
// shows alone).
TEST(Invariants, APropertyRemovedPastTheMethodsIsCaught) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  Check check(a);
  GLECMA_Handle x = prepared(d, check);
  EXPECT_EQ(glecma_object_remove_own_property(a, x, name_key(a, "loose"), nullptr), GLECMA_OK);
  EXPECT_EQ(check(x), "") << "a configurable property may go";
  EXPECT_EQ(glecma_object_remove_own_property(a, x, name_key(a, "fixed"), nullptr), GLECMA_OK);
  EXPECT_EQ(check(x), "[[OwnPropertyKeys]] omitted a key seen non-configurable");
}

TEST(Invariants, ARefusedRecordIsInvalid) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle o = new_object(a);
  GLECMA_Handle bad = num(a, 1);
  uint32_t n = 0;
  const char * m = nullptr;
  EXPECT_EQ(glecma_invariants_check(a, bad, o, &n, &m, nullptr), GLECMA_ERR_INVALID);
  GLECMA_Handle record = hold(a, GLECMA_UNDEFINED);
  EXPECT_EQ(glecma_invariants_check(a, record, num(a, 2), &n, &m, nullptr), GLECMA_ERR_INVALID);
}

TEST(Invariants, AChangedPrototypeOfANonExtensibleObjectIsCaught) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  Check check(w.agent);
  GLECMA_Handle x = prepared(d, check);
  d.lie = 5;
  EXPECT_EQ(check(x), "[[GetPrototypeOf]] of a non-extensible object changed");
  d.lie = 0;
}

// Each thing a non-configurable property may never do, planted by removing the property past the object's methods and
// defining it again. The control is the same removal and the same definition.
TEST(Invariants, EveryChangeToANonConfigurablePropertyIsCaught) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle one = num(a, 1), two = num(a, 2), f = d.new_exotic(), g = d.new_exotic(), key = name_key(a, "p");
  const auto plain = data_desc(one, false, false, false);
  const auto accessor = [&](GLECMA_Handle get_fn, GLECMA_Handle set_fn) {
    GLECMA_PropertyDescriptor desc = GLECMA_PROPERTY_DESCRIPTOR_INIT;
    desc.fields = GLECMA_DESC_GET | GLECMA_DESC_SET | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    desc.get = get_fn;
    desc.set = set_fn;
    return desc;
  };
  struct Row {
    GLECMA_PropertyDescriptor before, after;
    const char * message;
  };
  const Row rows[] = {
      {plain, plain, ""},
      {plain, data_desc(one, false, false, true), "A property seen non-configurable was reported configurable"},
      {plain, data_desc(one, false, true, false), "A property seen non-configurable changed [[Enumerable]]"},
      {plain, data_desc(one, true, false, false), "A non-configurable, non-writable property was reported writable"},
      {plain, data_desc(two, false, false, false), "A non-configurable, non-writable property changed its value"},
      {plain, accessor(GLECMA_NO_HANDLE, GLECMA_NO_HANDLE), "A property seen non-configurable changed its kind"},
      {accessor(f, g), accessor(f, g), ""},
      {accessor(f, g), accessor(g, g), "A non-configurable accessor changed its getter or setter"},
      {accessor(f, g), accessor(f, f), "A non-configurable accessor changed its getter or setter"},
  };
  for (const auto & row : rows) {
    Check check(a);
    GLECMA_Handle x = new_object(a);
    ASSERT_TRUE(define(a, x, key, row.before));
    EXPECT_EQ(check(x), "");
    ASSERT_EQ(glecma_object_remove_own_property(a, x, key, nullptr), GLECMA_OK);
    ASSERT_TRUE(define(a, x, key, row.after));
    EXPECT_EQ(check(x), row.message) << static_cast<int>(&row - rows);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
