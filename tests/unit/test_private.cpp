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

// Private names and private elements (clauses 6.2.12, 7.3.26 to 7.3.31), and
// the seam in PrivateFieldAdd and PrivateMethodOrAccessorAdd: a host type
// whose descriptor refuses, and the agent's row, asked with the realm before
// the object and only about host objects.

#include "../driver.h"

#include "object/host.h"
#include "object/private.h"
#include "string/str.h"

#include <cstring>
#include <tuple>

using namespace glecma_test;

namespace {

GLECMA_Handle private_name(GLECMA_Agent * agent, const char * description) {
  GLECMA_Handle d = GLECMA_NO_HANDLE, n = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(description),
                std::strlen(description), &d, nullptr),
      GLECMA_OK);
  EXPECT_EQ(glecma_private_name_new(agent, d, &n, nullptr), GLECMA_OK);
  return n;
}

bool threw_type_error(GLECMA_Agent * agent, const GLECMA_Outcome & out) {
  GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
  return out.completion == GLECMA_THREW &&
         glecma_error_kind(agent, glecma_agent_root(agent, GLECMA_ROOT_PENDING_EXCEPTION), &kind) &&
         kind == GLECMA_ERROR_TYPE;
}

GLECMA_Outcome field_add(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle n, GLECMA_Handle v,
    GLECMA_Handle realm = GLECMA_NO_HANDLE) {
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  EXPECT_EQ(glecma_private_field_add(a, realm, o, n, v, &out, nullptr), GLECMA_OK);
  return out;
}

GLECMA_Outcome pget(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle n) {
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  EXPECT_EQ(glecma_private_get(a, o, n, &out, nullptr), GLECMA_OK);
  return out;
}

GLECMA_Outcome pset(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle n, GLECMA_Handle v) {
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  EXPECT_EQ(glecma_private_set(a, o, n, v, &out, nullptr), GLECMA_OK);
  return out;
}

// The agent's row: records what it was asked, answers `allow`. The realm and
// the object are kept in a slot array, which the heap traces: the add may move
// them after the row returns.
struct Seam {
  bool allow = true;
  int asked = 0;
  GLECMA_Agent * agent = nullptr;
  GLECMA_Handle kept = GLECMA_NO_HANDLE;
  static bool ask(void * user, GLECMA_Agent * agent, GLECMA_Value realm, GLECMA_Value object) {
    auto * s = static_cast<Seam *>(user);
    s->asked++;
    EXPECT_EQ(glecma_slots_set(agent, s->kept, 0, realm), GLECMA_OK);
    EXPECT_EQ(glecma_slots_set(agent, s->kept, 1, object), GLECMA_OK);
    return s->allow;
  }
  GLECMA_Value at(uint32_t i) const {
    GLECMA_Value v = GLECMA_HOLE;
    EXPECT_EQ(glecma_slots_get(agent, kept, i, &v), GLECMA_OK);
    return v;
  }
  GLECMA_Value realm() const { return at(0); }
  GLECMA_Value object() const { return at(1); }
  // In a scope that outlives the seam's use.
  void install(GLECMA_Agent * a) {
    agent = a;
    ASSERT_EQ(glecma_slots_new(a, 2, &kept, nullptr), GLECMA_OK);
    GLECMA_InternalHooks hooks{};
    hooks.size = sizeof(hooks);
    hooks.can_add_private_element = &Seam::ask;
    hooks.can_add_private_element_user = this;
    ASSERT_EQ(glecma_agent_set_internal_hooks(a, &hooks), GLECMA_OK);
  }
};

GLECMA_HostType host_type(const char * name, uint32_t flags) {
  GLECMA_HostType t{};
  t.header = GRCORE_HostType GRCORE_HOST_TYPE_INIT(name, 1);
  t.header.slot_count = 1;
  t.header.byte_count = 8;
  t.table.table_size = sizeof(GLECMA_HostTable);
  t.table.flags = flags;
  t.table.methods.size = sizeof(GLECMA_ObjectMethods);
  return t;
}

}  // namespace

// clause 6.2.12: a private name is compared by identity and holds its description.
TEST(PrivateNames, IdentityAndDescription) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle x = private_name(a, "x"), y = private_name(a, "x");
  EXPECT_NE(get(a, x), get(a, y));
  EXPECT_TRUE(glecma_value_is_private_name(a, get(a, x)));
  EXPECT_FALSE(glecma_value_is_private_name(a, get(a, new_object(a))));
  EXPECT_EQ(string_of(glecma_private_name_description(a, get(a, x))), "x");
  EXPECT_FALSE(glecma_value_is_ordinary_object(a, get(a, x)));
  GLECMA_Handle bad = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_private_name_new(a, num(a, 1), &bad, nullptr), GLECMA_ERR_INVALID);
  GLECMA_Handle bare = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_private_name_new(a, GLECMA_NO_HANDLE, &bare, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_private_name_description(a, get(a, bare)), GLECMA_UNDEFINED);
}

// clause 7.3.27 PrivateFieldAdd; clause 7.3.26 PrivateElementFind: a second
// add is a TypeError and changes nothing; private elements are no
// properties, and a non-extensible or frozen object still takes one (the
// clause checks no extensibility).
TEST(PrivateElements, FieldAddFindsAndRefusesASecondAdd) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle o = new_object(a), n = private_name(a, "f"), m = private_name(a, "g");
  ASSERT_TRUE(put(a, o, name_key(a, "visible"), 1));
  EXPECT_EQ(field_add(a, o, n, num(a, 5)).completion, GLECMA_DONE);
  EXPECT_EQ(glecma_private_element_count(a, get(a, o)), 1u);
  GLECMA_PrivateElement e{};
  ASSERT_TRUE(glecma_private_element_find(a, get(a, o), get(a, n), &e));
  EXPECT_EQ(e.kind, GLECMA_PRIVATE_FIELD);
  EXPECT_EQ(e.value, glecma_number_from_int32(5));
  EXPECT_FALSE(glecma_private_element_find(a, get(a, o), get(a, m), &e));
  EXPECT_TRUE(threw_type_error(a, field_add(a, o, n, num(a, 6))));
  ASSERT_TRUE(glecma_private_element_find(a, get(a, o), get(a, n), &e));
  EXPECT_EQ(e.value, glecma_number_from_int32(5)) << "the refused add changed the element";
  EXPECT_EQ(list_length(a, d.keys(o).v), 1u) << "a private element is not a property";
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_op_set_integrity_level(a, o, GLECMA_INTEGRITY_FROZEN, &out, nullptr), GLECMA_OK);
  ASSERT_TRUE(d.finish(out, Kind::Bool).b);
  EXPECT_EQ(field_add(a, o, m, num(a, 7)).completion, GLECMA_DONE);
  EXPECT_EQ(glecma_private_element_count(a, get(a, o)), 2u);
  // Many elements: the list grows.
  for (int i = 0; i < 20; i++) {
    Scope each(a);
    EXPECT_EQ(field_add(a, o, private_name(a, "many"), num(a, i)).completion, GLECMA_DONE);
  }
  EXPECT_EQ(glecma_private_element_count(a, get(a, o)), 22u);
  ASSERT_TRUE(glecma_private_element_find(a, get(a, o), get(a, m), &e));
  EXPECT_EQ(e.value, glecma_number_from_int32(7));
}

// clause 7.3.30 PrivateGet and clause 7.3.31 PrivateSet, over a field, a
// method and an accessor: the accessor's getter and setter are the call form
// with the object as receiver, never called here.
TEST(PrivateElements, GetAndSetByKind) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  static const GLECMA_Native counting = {sizeof(GLECMA_Native), 1, "accessor", counting_native};
  GLECMA_Handle fn = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_native_function_new(a, &counting, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
  GLECMA_Handle o = new_object(a), field = private_name(a, "field"), method = private_name(a, "method"),
                acc = private_name(a, "acc"), getonly = private_name(a, "getonly"), setonly = private_name(a, "setonly"),
                absent = private_name(a, "absent");
  EXPECT_EQ(field_add(a, o, field, num(a, 1)).completion, GLECMA_DONE);
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_private_method_or_accessor_add(a, GLECMA_NO_HANDLE, o, method, GLECMA_PRIVATE_METHOD, fn,
                GLECMA_NO_HANDLE, &out, nullptr),
      GLECMA_OK);
  EXPECT_EQ(out.completion, GLECMA_DONE);
  for (auto [name, g, s] : {std::tuple{acc, fn, fn}, std::tuple{getonly, fn, GLECMA_NO_HANDLE},
           std::tuple{setonly, GLECMA_NO_HANDLE, fn}}) {
    out = GLECMA_OUTCOME_INIT;
    ASSERT_EQ(glecma_private_method_or_accessor_add(a, GLECMA_NO_HANDLE, o, name, GLECMA_PRIVATE_ACCESSOR, g, s,
                  &out, nullptr),
        GLECMA_OK);
    EXPECT_EQ(out.completion, GLECMA_DONE);
  }
  out = GLECMA_OUTCOME_INIT;
  EXPECT_EQ(glecma_private_method_or_accessor_add(a, GLECMA_NO_HANDLE, o, field, GLECMA_PRIVATE_FIELD, fn,
                GLECMA_NO_HANDLE, &out, nullptr),
      GLECMA_ERR_INVALID);
  out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_private_method_or_accessor_add(a, GLECMA_NO_HANDLE, o, method, GLECMA_PRIVATE_METHOD, fn,
                GLECMA_NO_HANDLE, &out, nullptr),
      GLECMA_OK);
  EXPECT_TRUE(threw_type_error(a, out)) << "clause 7.3.28 step 4";

  GLECMA_Outcome g = pget(a, o, field);
  ASSERT_EQ(g.completion, GLECMA_DONE);
  EXPECT_EQ(get(a, g.value), glecma_number_from_int32(1));
  g = pget(a, o, method);
  ASSERT_EQ(g.completion, GLECMA_DONE);
  EXPECT_EQ(get(a, g.value), get(a, fn));
  uint64_t calls = native_calls();
  g = pget(a, o, acc);
  ASSERT_EQ(g.completion, GLECMA_DELEGATE);
  EXPECT_EQ(g.routine, static_cast<uint32_t>(GLECMA_ROUTINE_NONE));
  EXPECT_EQ(get(a, g.value), get(a, fn));
  EXPECT_EQ(get(a, g.receiver), get(a, o));
  EXPECT_EQ(native_calls(), calls) << "the getter was called here";
  EXPECT_EQ(get(a, d.finish(g, Kind::Value).v), glecma_number_from_int32(1000));
  EXPECT_TRUE(threw_type_error(a, pget(a, o, setonly))) << "step 5";
  EXPECT_TRUE(threw_type_error(a, pget(a, o, absent))) << "step 2";

  EXPECT_EQ(pset(a, o, field, num(a, 9)).completion, GLECMA_DONE);
  EXPECT_EQ(get(a, pget(a, o, field).value), glecma_number_from_int32(9));
  EXPECT_TRUE(threw_type_error(a, pset(a, o, method, num(a, 1)))) << "step 4.a";
  EXPECT_TRUE(threw_type_error(a, pset(a, o, getonly, num(a, 1)))) << "step 5.b";
  EXPECT_TRUE(threw_type_error(a, pset(a, o, absent, num(a, 1)))) << "step 2";
  GLECMA_Outcome s = pset(a, o, acc, num(a, 4));
  ASSERT_EQ(s.completion, GLECMA_DELEGATE);
  EXPECT_EQ(get(a, s.value), get(a, fn));
  EXPECT_EQ(get(a, s.receiver), get(a, o));
  EXPECT_EQ(list_length(a, s.arguments), 1u);
  EXPECT_EQ(get(a, arg(a, s.arguments, 0)), glecma_number_from_int32(4));
  EXPECT_EQ(native_calls(), calls + 1u);
  EXPECT_EQ(get(a, d.finish(s, Kind::Value).v), glecma_number_from_int32(5));
}

// What only a private element holds survives collection and relocation.
TEST(PrivateElements, ElementsAreTraced) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle o = new_object(a), n = private_name(a, "held");
  {
    Scope inner(a);
    GLECMA_Handle v = new_object(a);
    EXPECT_TRUE(put(a, v, name_key(a, "mark"), 3));
    EXPECT_EQ(field_add(a, o, n, v).completion, GLECMA_DONE);
  }
  collect(w);
  for (int i = 0; i < 40; i++) {
    Scope churn(a);
    (void)new_object(a);
  }
  collect(w);
  GLECMA_PrivateElement e{};
  ASSERT_TRUE(glecma_private_element_find(a, get(a, o), get(a, n), &e));
  ASSERT_TRUE(glecma_value_is_ordinary_object(a, e.value));
  EXPECT_EQ(get_value(a, hold(a, e.value), name_key(a, "mark")), glecma_number_from_int32(3));
}

// The seam: a host type whose descriptor refuses; the agent's row, asked
// with the realm and then the object, about host objects only. A refusal is
// a TypeError and the object is unchanged.
TEST(PrivateElements, TheSeamRefusesAndLeavesTheObjectUnchanged) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  Seam seam;
  seam.install(a);
  static GLECMA_HostType refusing = host_type("test_refuses_private", GLECMA_HOST_REFUSES_PRIVATE);
  static GLECMA_HostType plain = host_type("test_allows_private", 0);
  uint32_t refusing_type = 0, plain_type = 0;
  ASSERT_EQ(glecma_host_type_register(a, &refusing.header, &refusing_type, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_host_type_register(a, &plain.header, &plain_type, nullptr), GLECMA_OK);
  GLECMA_Handle r = GLECMA_NO_HANDLE, h = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_host_object_new(a, refusing_type, GLECMA_NO_HANDLE, &r, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_host_object_new(a, plain_type, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_OK);
  GLECMA_Handle n = private_name(a, "p"), realm = new_object(a);
  ASSERT_TRUE(put(a, r, name_key(a, "k"), 1));

  // The type refuses: the row is not asked, and nothing changes.
  EXPECT_TRUE(threw_type_error(a, field_add(a, r, n, num(a, 1), realm)));
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_private_method_or_accessor_add(a, realm, r, n, GLECMA_PRIVATE_METHOD, num(a, 1),
                GLECMA_NO_HANDLE, &out, nullptr),
      GLECMA_OK);
  EXPECT_TRUE(threw_type_error(a, out));
  EXPECT_EQ(seam.asked, 0);
  EXPECT_EQ(glecma_private_element_count(a, get(a, r)), 0u);
  EXPECT_EQ(list_length(a, d.keys(r).v), 1u);
  EXPECT_TRUE(d.ext(r).b);

  // The row is asked about a host object the type allows, with the realm
  // first and the object second; false refuses, and nothing changes.
  seam.allow = false;
  EXPECT_TRUE(threw_type_error(a, field_add(a, h, n, num(a, 1), realm)));
  EXPECT_EQ(seam.asked, 1);
  EXPECT_EQ(seam.realm(), get(a, realm));
  EXPECT_EQ(seam.object(), get(a, h));
  EXPECT_EQ(glecma_private_element_count(a, get(a, h)), 0u);
  seam.allow = true;
  EXPECT_EQ(field_add(a, h, n, num(a, 2)).completion, GLECMA_DONE);
  EXPECT_EQ(seam.asked, 2);
  EXPECT_EQ(glecma_private_element_count(a, get(a, h)), 1u);
  EXPECT_EQ(field_add(a, h, private_name(a, "q"), num(a, 2)).completion, GLECMA_DONE)
      << "no realm: the row is given undefined";
  EXPECT_EQ(seam.realm(), GLECMA_UNDEFINED);

  // An object that is not a host object is never refused, and the row is
  // not asked about it (clause 7.3.29: only a host-defined exotic object).
  seam.allow = false;
  int asked = seam.asked;
  GLECMA_Handle o = new_object(a), x = d.new_exotic();
  EXPECT_EQ(field_add(a, o, n, num(a, 1), realm).completion, GLECMA_DONE);
  EXPECT_EQ(field_add(a, x, n, num(a, 1), realm).completion, GLECMA_DONE);
  EXPECT_EQ(seam.asked, asked);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
