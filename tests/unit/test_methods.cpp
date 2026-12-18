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

// The essential internal methods through the method table, the three-way
// result, the routine ids, the operations of clause 7.3 and the descriptor
// operations of clause 6.2.6. Each Ordinary method's test names its clause.
// The test exotic type (driver.h) overrides every method; the driver
// performs what is delegated.

#include "../driver.h"

#include <functional>
#include <set>

using namespace glecma_test;

namespace {

GLECMA_Value v_of(GLECMA_Agent * agent, GLECMA_Handle h) {
  return get(agent, h);
}

GLECMA_Handle native(GLECMA_Agent * agent) {
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 1, "counting", counting_native};
  GLECMA_Handle f = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_native_function_new(agent, &entry, GLECMA_NO_HANDLE, &f, nullptr), GLECMA_OK);
  return f;
}

bool thrown_type_error(GLECMA_Agent * agent) {
  GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
  return glecma_error_kind(agent, glecma_agent_root(agent, GLECMA_ROOT_PENDING_EXCEPTION), &kind) &&
         kind == GLECMA_ERROR_TYPE;
}

}  // namespace

/* ---- The table and the routine ids ---------------------------------------------------------------- */

TEST(Routines, TheTableNamesEveryIdOnce) {
  std::set<uint32_t> seen;
  for (const RoutineRow & r : routine_table()) {
    EXPECT_TRUE(seen.insert(r.id).second) << r.name << " twice";
    EXPECT_STREQ(glecma_routine_name(r.id), r.name);
    EXPECT_GT(r.arity, 0u);
    EXPECT_NE(std::string(r.returned_by), "");
  }
  EXPECT_EQ(seen.size() + interpreter_routine_count(), static_cast<size_t>(GLECMA_ROUTINE_COUNT) - 1u);
  EXPECT_STREQ(glecma_routine_name(GLECMA_ROUTINE_NONE), "none");
  EXPECT_EQ(glecma_routine_name(GLECMA_ROUTINE_COUNT), nullptr);
}

TEST(Methods, TheOrdinaryTableIsComplete) {
  const GLECMA_ObjectMethods * m = glecma_ordinary_methods();
  EXPECT_EQ(m->size, sizeof(GLECMA_ObjectMethods));
  EXPECT_EQ(m->call, nullptr);
  EXPECT_EQ(m->construct, nullptr);
  GLECMA_ObjectMethods t{};
  t.size = sizeof(t);
  ASSERT_EQ(glecma_methods_fill(&t), GLECMA_OK);
  EXPECT_EQ(t.get, m->get);
  EXPECT_EQ(t.own_property_keys, m->own_property_keys);
  EXPECT_EQ(t.call, nullptr) << "the fill leaves [[Call]] unset";
  t.size = sizeof(t) + 8u;
  EXPECT_EQ(glecma_methods_fill(&t), GLECMA_ERR_INVALID) << "another author's size";
  EXPECT_EQ(glecma_methods_fill(nullptr), GLECMA_ERR_INVALID);
}

TEST(Methods, RegistrationRefusesAnIncompleteTableOrAnotherTableForAnIdentity) {
  World w;
  Scope scope(w.agent);
  GLECMA_ObjectMethods t{};
  t.size = sizeof(t);
  GLECMA_ObjectTypeIdentity id{0, 0, "a test type", 1};
  uint32_t type = 0;
  EXPECT_EQ(glecma_object_type_register_methods(w.agent, &id, &t, &type, nullptr), GLECMA_ERR_INVALID);
  static GLECMA_ObjectMethods filled{};
  filled.size = sizeof(filled);
  ASSERT_EQ(glecma_methods_fill(&filled), GLECMA_OK);
  ASSERT_EQ(glecma_object_type_register_methods(w.agent, &id, &filled, &type, nullptr), GLECMA_OK);
  uint32_t again = 0;
  EXPECT_EQ(glecma_object_type_register_methods(w.agent, &id, &filled, &again, nullptr), GLECMA_OK);
  EXPECT_EQ(again, type);
  EXPECT_EQ(glecma_object_type_register_methods(w.agent, &id, glecma_ordinary_methods(), &again, nullptr),
      GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_methods_of(w.agent, v_of(w.agent, new_object(w.agent, GLECMA_NO_HANDLE, type))), &filled);
  EXPECT_EQ(glecma_methods_of(w.agent, glecma_number_from_int32(1)), nullptr);
}

// Every entry of the test exotic type is reached through dispatch, and each
// routine id is returned by the C routine its row names and performed by
// the driver, with the arity its row gives (the driver checks it).
static void every_id_is_returned_and_performed(bool image) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  if (image) {
    d.use_image(w.ctx);
  }
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle k = name_key(a, "p");
  GLECMA_Handle v = num(a, 5);
  GLECMA_Handle setter = native(a);
  struct Case {
    uint32_t mask;
    GLECMA_Routine want;
    std::function<GLECMA_Result(GLECMA_Handle x, GLECMA_Outcome *)> run;
    Kind kind = Kind::Bool; // what the operation answers
  };
  auto plain = [&](GLECMA_Handle x) {
    EXPECT_TRUE(define(a, x, k, data_desc(num(a, 1))));
  };
  std::vector<Case> cases = {
      {0, GLECMA_ROUTINE_CALL_SETTER, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         EXPECT_TRUE(define(a, x, k, accessor_desc(GLECMA_NO_HANDLE, setter)));
         return glecma_obj_set(a, x, k, v, x, o, nullptr);
       }},
      {1u << X_GOP, GLECMA_ROUTINE_ORDINARY_GET,
          [&](GLECMA_Handle x, GLECMA_Outcome * o) { return glecma_ordinary_get(a, x, k, x, o, nullptr); },
          Kind::Value},
      {1u << X_GPO, GLECMA_ROUTINE_ORDINARY_GET_PARENT,
          [&](GLECMA_Handle x, GLECMA_Outcome * o) { return glecma_ordinary_get(a, x, k, x, o, nullptr); },
          Kind::Value},
      {1u << X_GOP, GLECMA_ROUTINE_ORDINARY_HAS,
          [&](GLECMA_Handle x, GLECMA_Outcome * o) { return glecma_obj_has_property(a, x, k, o, nullptr); }},
      {1u << X_GPO, GLECMA_ROUTINE_ORDINARY_HAS_PARENT,
          [&](GLECMA_Handle x, GLECMA_Outcome * o) { return glecma_obj_has_property(a, x, k, o, nullptr); }},
      {1u << X_GOP, GLECMA_ROUTINE_ORDINARY_SET,
          [&](GLECMA_Handle x, GLECMA_Outcome * o) { return glecma_obj_set(a, x, k, v, x, o, nullptr); }},
      {1u << X_GPO, GLECMA_ROUTINE_ORDINARY_SET_PARENT,
          [&](GLECMA_Handle x, GLECMA_Outcome * o) { return glecma_obj_set(a, x, k, v, x, o, nullptr); }},
      {1u << X_GOP, GLECMA_ROUTINE_SET_RECEIVER, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         GLECMA_Handle holder = new_object(a);
         return glecma_obj_set(a, holder, k, v, x, o, nullptr);
       }},
      {1u << X_GOP, GLECMA_ROUTINE_ORDINARY_DEFINE, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         GLECMA_PropertyDescriptor dd = data_desc(v);
         return glecma_obj_define_own_property(a, x, k, &dd, o, nullptr);
       }},
      {1u << X_EXT, GLECMA_ROUTINE_ORDINARY_DEFINE_EXTENSIBLE, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         plain(x);
         GLECMA_PropertyDescriptor dd = data_desc(v);
         return glecma_obj_define_own_property(a, x, k, &dd, o, nullptr);
       }},
      {1u << X_GOP, GLECMA_ROUTINE_ORDINARY_DELETE, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         plain(x);
         return glecma_obj_delete(a, x, k, o, nullptr);
       }},
      {1u << X_SET, GLECMA_ROUTINE_SET_OR_THROW,
          [&](GLECMA_Handle x, GLECMA_Outcome * o) { return glecma_op_set(a, x, k, v, true, o, nullptr); }},
      {1u << X_DEFINE, GLECMA_ROUTINE_CREATE_DATA_PROPERTY_OR_THROW, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         return glecma_op_create_data_property_or_throw(a, x, k, v, o, nullptr);
       }},
      {1u << X_DEFINE, GLECMA_ROUTINE_DEFINE_PROPERTY_OR_THROW, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         GLECMA_PropertyDescriptor dd = data_desc(v);
         return glecma_op_define_property_or_throw(a, x, k, &dd, o, nullptr);
       }},
      {1u << X_DELETE, GLECMA_ROUTINE_DELETE_PROPERTY_OR_THROW, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         plain(x);
         return glecma_op_delete_property_or_throw(a, x, k, o, nullptr);
       }},
      {1u << X_GOP, GLECMA_ROUTINE_HAS_OWN_PROPERTY,
          [&](GLECMA_Handle x, GLECMA_Outcome * o) { return glecma_op_has_own_property(a, x, k, o, nullptr); }},
      {1u << X_PREVENT, GLECMA_ROUTINE_SET_INTEGRITY_LEVEL, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         plain(x);
         return glecma_op_set_integrity_level(a, x, GLECMA_INTEGRITY_FROZEN, o, nullptr);
       }},
      {1u << X_KEYS, GLECMA_ROUTINE_SET_INTEGRITY_LEVEL_KEYS, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         plain(x);
         return glecma_op_set_integrity_level(a, x, GLECMA_INTEGRITY_SEALED, o, nullptr);
       }},
      {1u << X_GOP, GLECMA_ROUTINE_SET_INTEGRITY_LEVEL_AT, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         plain(x);
         return glecma_op_set_integrity_level(a, x, GLECMA_INTEGRITY_FROZEN, o, nullptr);
       }},
      {1u << X_EXT, GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         return glecma_op_test_integrity_level(a, x, GLECMA_INTEGRITY_SEALED, o, nullptr);
       }},
      {1u << X_KEYS, GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL_KEYS, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         plain(x);
         EXPECT_EQ(glecma_object_prevent_extensions(a, x, nullptr), GLECMA_OK);
         return glecma_op_test_integrity_level(a, x, GLECMA_INTEGRITY_SEALED, o, nullptr);
       }},
      {1u << X_GOP, GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL_AT, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         plain(x);
         EXPECT_EQ(glecma_object_prevent_extensions(a, x, nullptr), GLECMA_OK);
         return glecma_op_test_integrity_level(a, x, GLECMA_INTEGRITY_FROZEN, o, nullptr);
       }},
      // An environment's operation on a binding object whose [[HasProperty]]
      // delegates: the routine that resumes it (story 7; tests/unit/test_env.cpp
      // runs every operation and stage).
      {1u << X_HAS, GLECMA_ROUTINE_ENV_OP, [&](GLECMA_Handle x, GLECMA_Outcome * o) {
         plain(x);
         GLECMA_Handle env = GLECMA_NO_HANDLE;
         EXPECT_EQ(glecma_env_new_object(a, x, false, GLECMA_NO_HANDLE, &env, nullptr), GLECMA_OK);
         return glecma_env_set_mutable_binding(a, env, name_key(a, "env_op_name"), num(a, 5), false, o, nullptr);
       }},
  };
  ASSERT_EQ(cases.size(), routine_table().size());
  for (const Case & c : cases) {
    SCOPED_TRACE(glecma_routine_name(c.want));
    Scope each(a);
    // The same steps on an exotic object answering in C, then on one whose
    // masked method delegates: the routine is returned, and performing it
    // gives the answer the C path gave, with the same effects.
    d.delegate_mask = 0;
    GLECMA_Handle base = new_object(a);
    GLECMA_Handle in_c = d.new_exotic(base);
    GLECMA_Outcome oc = GLECMA_OUTCOME_INIT;
    ASSERT_EQ(c.run(in_c, &oc), GLECMA_OK);
    Ans want = d.finish(oc, c.kind);
    GLECMA_Handle base2 = new_object(a);
    GLECMA_Handle x = d.new_exotic(base2);
    d.delegate_mask = c.mask;
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    uint64_t before = d.routine_calls[c.want];
    ASSERT_EQ(c.run(x, &o), GLECMA_OK);
    ASSERT_EQ(o.completion, GLECMA_DELEGATE);
    EXPECT_EQ(o.routine, static_cast<uint32_t>(c.want));
    Ans got = d.finish(o, c.kind);
    EXPECT_EQ(d.routine_calls[c.want], before + 1u);
    EXPECT_EQ(got.c, want.c);
    if (c.kind == Kind::Bool) {
      EXPECT_EQ(got.b, want.b);
    } else {
      EXPECT_EQ(get(a, got.v), get(a, want.v));
    }
    d.delegate_mask = 0;
    Ans kx = d.keys(x), kc = d.keys(in_c);
    EXPECT_EQ(list_length(a, kx.v), list_length(a, kc.v));
    Ans ex = d.ext(x), ec = d.ext(in_c);
    EXPECT_EQ(ex.b, ec.b);
  }
  // An id no case reached is a failure, not a silence: every routine id the
  // table names was returned and performed at least once above.
  // The ids an instruction of the interpreter returns are the interpreter's tests'.
  for (const RoutineRow & row : routine_table()) {
    EXPECT_GT(d.routine_calls[row.id], 0u) << "routine " << row.name << " was never reached by any case";
    if (image) {
      EXPECT_GT(d.image_calls[row.id], 0u) << "routine " << row.name << " was never performed by the image";
    }
  }
  // The two entries no case above passes through, reached as themselves.
  d.delegate_mask = 0;
  GLECMA_Handle y = d.new_exotic();
  EXPECT_TRUE(d.spo(y, new_object(a)).b);
  EXPECT_EQ(get(a, d.getp(y, k, y).v), GLECMA_UNDEFINED);
  for (int m = 0; m < X_CALL; m++) {
    EXPECT_GT(d.exotic_entries[m], 0u) << exotic_name(m) << " was never reached through dispatch";
  }
}

TEST(Routines, EveryIdIsReturnedAndPerformed) {
  every_id_is_returned_and_performed(false);
}

// The same cases with each routine performed by the image's routine, run in the interpreter.
TEST(Routines, EveryIdIsPerformedByTheImagesRoutine) {
  every_id_is_returned_and_performed(true);
}

/* ---- The Ordinary methods (clause 10.1) ---------------------------------------------------------- */

// clause 10.1.1.1 OrdinaryGetPrototypeOf; clause 10.1.2.1 OrdinarySetPrototypeOf.
TEST(OrdinaryMethods, GetAndSetPrototypeOf) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle p = new_object(a), o = new_object(a, p);
  EXPECT_EQ(v_of(a, d.gpo(o).v), v_of(a, p));
  EXPECT_EQ(v_of(a, d.gpo(p).v), GLECMA_NULL);
  EXPECT_FALSE(d.spo(p, o).b) << "a cycle";
  EXPECT_TRUE(d.spo(o, hold(a, GLECMA_NULL)).b);
  EXPECT_EQ(glecma_object_prevent_extensions(a, o, nullptr), GLECMA_OK);
  EXPECT_TRUE(d.spo(o, hold(a, GLECMA_NULL)).b) << "step 4: the same prototype";
  EXPECT_FALSE(d.spo(o, p).b) << "step 5: not extensible";
  // Step 8.c.i: the walk stops at an object whose [[GetPrototypeOf]] is not
  // the ordinary one, so no cycle is found through it.
  GLECMA_Handle b = new_object(a);
  GLECMA_Handle x = d.new_exotic(b);
  GLECMA_Handle top = new_object(a, x);
  EXPECT_TRUE(d.spo(b, top).b);
  EXPECT_EQ(v_of(a, d.gpo(b).v), v_of(a, top));
}

// clause 10.1.3.1 OrdinaryIsExtensible; clause 10.1.4.1 OrdinaryPreventExtensions.
TEST(OrdinaryMethods, IsExtensibleAndPreventExtensions) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Handle o = new_object(w.agent);
  EXPECT_TRUE(d.ext(o).b);
  EXPECT_TRUE(d.prevent(o).b);
  EXPECT_FALSE(d.ext(o).b);
  EXPECT_TRUE(d.prevent(o).b) << "always true";
}

// clause 10.1.5.1 OrdinaryGetOwnProperty.
TEST(OrdinaryMethods, GetOwnProperty) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle o = new_object(a), g = native(a);
  ASSERT_TRUE(define(a, o, name_key(a, "x"), data_desc(num(a, 3), false, true, false)));
  ASSERT_TRUE(define(a, o, name_key(a, "y"), accessor_desc(g, GLECMA_NO_HANDLE, false, true)));
  Ans x = d.gop(o, name_key(a, "x"));
  ASSERT_TRUE(x.found);
  EXPECT_EQ(x.d.fields, 0x3Fu & ~(GLECMA_DESC_GET | GLECMA_DESC_SET));
  EXPECT_EQ(v_of(a, x.d.value), glecma_number_from_int32(3));
  EXPECT_FALSE(x.d.writable);
  EXPECT_TRUE(x.d.enumerable);
  EXPECT_FALSE(x.d.configurable);
  Ans y = d.gop(o, name_key(a, "y"));
  ASSERT_TRUE(y.found);
  EXPECT_TRUE(glecma_desc_is_accessor(&y.d));
  EXPECT_EQ(v_of(a, y.d.get), v_of(a, g));
  EXPECT_EQ(v_of(a, y.d.set), GLECMA_UNDEFINED);
  EXPECT_FALSE(d.gop(o, name_key(a, "z")).found);
}

// clause 10.1.6.1 OrdinaryDefineOwnProperty, clause 10.1.6.3
// ValidateAndApplyPropertyDescriptor, through an object whose
// [[GetOwnProperty]] and [[IsExtensible]] are its type's.
TEST(OrdinaryMethods, DefineOwnPropertyAsksTheObjectsOwnMethods) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle x = d.new_exotic();
  GLECMA_Handle k = name_key(a, "k");
  uint64_t gop = d.exotic_entries[X_GOP], ext = d.exotic_entries[X_EXT];
  EXPECT_TRUE(d.define(x, k, data_desc(num(a, 1), false, false, false)).b);
  EXPECT_EQ(d.exotic_entries[X_GOP], gop + 1u);
  EXPECT_EQ(d.exotic_entries[X_EXT], ext + 1u);
  EXPECT_FALSE(d.define(x, k, data_desc(num(a, 2), false, false, false)).b) << "a non-writable value changed";
  EXPECT_TRUE(d.define(x, k, data_desc(num(a, 1), false, false, false)).b) << "the same value";
  EXPECT_TRUE(d.prevent(x).b);
  EXPECT_FALSE(d.define(x, name_key(a, "new"), data_desc(num(a, 1))).b) << "step 2.a: not extensible";
  // The liar's current descriptor is undefined: validated against what it
  // reported, applied to its storage, which refuses nothing.
  d.lie = 1;
  EXPECT_FALSE(d.define(x, k, data_desc(num(a, 9))).b) << "absent and not extensible";
  d.lie = 0;
}

// clause 10.1.6.2 IsCompatiblePropertyDescriptor.
TEST(OrdinaryMethods, IsCompatiblePropertyDescriptor) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_PropertyDescriptor frozen = data_desc(num(a, 1), false, false, false);
  GLECMA_PropertyDescriptor other = data_desc(num(a, 2), false, false, false);
  EXPECT_TRUE(glecma_is_compatible_property_descriptor(a, true, &other, nullptr));
  EXPECT_FALSE(glecma_is_compatible_property_descriptor(a, false, &other, nullptr));
  EXPECT_FALSE(glecma_is_compatible_property_descriptor(a, true, &other, &frozen));
  EXPECT_TRUE(glecma_is_compatible_property_descriptor(a, true, &frozen, &frozen));
  GLECMA_PropertyDescriptor generic{};
  EXPECT_TRUE(glecma_is_compatible_property_descriptor(a, false, &generic, &frozen)) << "step 4: no fields";
  GLECMA_PropertyDescriptor acc = accessor_desc(GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, false, false);
  EXPECT_FALSE(glecma_is_compatible_property_descriptor(a, true, &acc, &frozen)) << "step 5.c: the kind";
}

// clause 10.1.7.1 OrdinaryHasProperty: a parent whose [[HasProperty]] is its
// type's is asked through it.
TEST(OrdinaryMethods, HasPropertyWalksThroughEachParentsOwnMethod) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle top = new_object(a);
  ASSERT_TRUE(put(a, top, name_key(a, "t"), 1));
  GLECMA_Handle x = d.new_exotic(top);
  GLECMA_Handle o = new_object(a, x);
  uint64_t before = d.exotic_entries[X_HAS];
  EXPECT_TRUE(d.has(o, name_key(a, "t")).b);
  EXPECT_EQ(d.exotic_entries[X_HAS], before + 1u);
  EXPECT_FALSE(d.has(o, name_key(a, "u")).b);
  d.throw_mask = 1u << X_HAS;
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_obj_has_property(a, o, name_key(a, "u"), &out, nullptr), GLECMA_OK);
  EXPECT_EQ(out.completion, GLECMA_THREW) << "the parent's throw passes up";
  EXPECT_TRUE(thrown_type_error(a));
  d.throw_mask = 0;
}

// clause 10.1.8.1 OrdinaryGet: a getter is never called here; the call is
// the delegate's call form, with the receiver and no arguments.
TEST(OrdinaryMethods, GetReturnsTheGetterCallAsACallFormDelegate) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle g = native(a), p = new_object(a), o = new_object(a, p), r = new_object(a);
  ASSERT_TRUE(define(a, p, name_key(a, "g"), accessor_desc(g, GLECMA_NO_HANDLE)));
  ASSERT_TRUE(define(a, p, name_key(a, "s"), accessor_desc(GLECMA_NO_HANDLE, g)));
  uint64_t calls = native_calls();
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_obj_get(a, o, name_key(a, "g"), r, &out, nullptr), GLECMA_OK);
  ASSERT_EQ(out.completion, GLECMA_DELEGATE);
  EXPECT_EQ(out.routine, static_cast<uint32_t>(GLECMA_ROUTINE_NONE));
  EXPECT_EQ(v_of(a, out.value), v_of(a, g));
  EXPECT_EQ(v_of(a, out.receiver), v_of(a, r));
  EXPECT_EQ(v_of(a, out.arguments), GLECMA_UNDEFINED);
  EXPECT_EQ(native_calls(), calls) << "nothing was called";
  Ans got = d.finish(out, Kind::Value);
  EXPECT_EQ(native_calls(), calls + 1u);
  EXPECT_EQ(v_of(a, got.v), glecma_number_from_int32(1000));
  EXPECT_EQ(v_of(a, d.getp(o, name_key(a, "s"), o).v), GLECMA_UNDEFINED) << "step 6: no getter";
  EXPECT_EQ(v_of(a, d.getp(o, name_key(a, "none"), o).v), GLECMA_UNDEFINED);
}

// clause 10.1.9.1 OrdinarySet and clause 10.1.9.2 OrdinarySetWithOwnDescriptor.
TEST(OrdinaryMethods, SetFollowsTheOwnDescriptorAndTheReceiver) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle s = native(a), p = new_object(a), o = new_object(a, p), k = name_key(a, "k");
  ASSERT_TRUE(define(a, p, name_key(a, "acc"), accessor_desc(GLECMA_NO_HANDLE, s)));
  ASSERT_TRUE(define(a, p, name_key(a, "ro"), data_desc(num(a, 1), false)));
  ASSERT_TRUE(define(a, p, name_key(a, "get_only"), accessor_desc(s, GLECMA_NO_HANDLE)));
  // Step 3: a setter is called (CALL_SETTER) and the answer is true.
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_obj_set(a, o, name_key(a, "acc"), num(a, 7), o, &out, nullptr), GLECMA_OK);
  ASSERT_EQ(out.completion, GLECMA_DELEGATE);
  EXPECT_EQ(out.routine, static_cast<uint32_t>(GLECMA_ROUTINE_CALL_SETTER));
  uint64_t calls = native_calls();
  EXPECT_TRUE(d.finish(out, Kind::Bool).b);
  EXPECT_EQ(native_calls(), calls + 1u);
  EXPECT_FALSE(d.setp(o, name_key(a, "get_only"), num(a, 1), o).b) << "step 3.b: no setter";
  EXPECT_FALSE(d.setp(o, name_key(a, "ro"), num(a, 1), o).b) << "step 2.a: not writable";
  EXPECT_FALSE(d.setp(o, k, num(a, 1), num(a, 4)).b) << "step 2.b: the receiver is not an object";
  EXPECT_TRUE(d.setp(o, k, num(a, 1), o).b) << "step 2.e: created on the receiver";
  EXPECT_EQ(get_value(a, o, k), glecma_number_from_int32(1));
  EXPECT_FALSE(d.gop(p, k).found);
  GLECMA_Handle r = new_object(a);
  ASSERT_TRUE(define(a, r, k, accessor_desc(s, s)));
  EXPECT_FALSE(d.setp(o, k, num(a, 2), r).b) << "step 2.d.i: the receiver's own accessor";
  // A receiver whose [[DefineOwnProperty]] is its type's is asked through it.
  GLECMA_Handle x = d.new_exotic();
  uint64_t defines = d.exotic_entries[X_DEFINE];
  EXPECT_TRUE(d.setp(o, k, num(a, 3), x).b);
  EXPECT_EQ(d.exotic_entries[X_DEFINE], defines + 1u);
  EXPECT_TRUE(d.setp(o, k, num(a, 4), x).b) << "step 2.d.iv: the value alone";
  EXPECT_EQ(get_value(a, x, k), glecma_number_from_int32(4));
}

// clause 10.1.10.1 OrdinaryDelete.
TEST(OrdinaryMethods, DeleteRemovesOnlyConfigurableProperties) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle x = d.new_exotic();
  ASSERT_TRUE(define(a, x, name_key(a, "c"), data_desc(num(a, 1))));
  ASSERT_TRUE(define(a, x, name_key(a, "n"), data_desc(num(a, 1), true, true, false)));
  EXPECT_TRUE(d.del(x, name_key(a, "absent")).b);
  EXPECT_TRUE(d.del(x, name_key(a, "c")).b);
  EXPECT_FALSE(d.gop(x, name_key(a, "c")).found);
  EXPECT_FALSE(d.del(x, name_key(a, "n")).b);
  EXPECT_TRUE(d.gop(x, name_key(a, "n")).found);
}

// clause 10.1.11.1 OrdinaryOwnPropertyKeys: indices ascending, then strings,
// then symbols, each in creation order.
TEST(OrdinaryMethods, OwnPropertyKeysOrder) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle o = new_object(a), sym = symbol_key(a, "s"), b = name_key(a, "b"), i2 = index_key(a, 2),
                i0 = index_key(a, 0);
  ASSERT_TRUE(put(a, o, sym, 1));
  ASSERT_TRUE(put(a, o, b, 1));
  ASSERT_TRUE(put(a, o, i2, 1));
  ASSERT_TRUE(put(a, o, i0, 1));
  Ans k = d.keys(o);
  ASSERT_EQ(list_length(a, k.v), 4u);
  EXPECT_EQ(v_of(a, arg(a, k.v, 0)), v_of(a, i0));
  EXPECT_EQ(v_of(a, arg(a, k.v, 1)), v_of(a, i2));
  EXPECT_EQ(v_of(a, arg(a, k.v, 2)), v_of(a, b));
  EXPECT_EQ(v_of(a, arg(a, k.v, 3)), v_of(a, sym));
}

// Each method of the exotic type that throws passes THREW up through the
// ordinary algorithms that asked it, with nothing changed and the value in
// the pending-exception slot.
TEST(OrdinaryMethods, AThrowFromAnyMethodPassesUp) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle k = name_key(a, "k");
  for (int m = 0; m < X_COUNT; m++) {
    SCOPED_TRACE(exotic_name(m));
    Scope each(a);
    GLECMA_Handle x = d.new_exotic();
    GLECMA_Handle o = new_object(a, x);
    d.throw_mask = 1u << m;
    (void)glecma_agent_set_root(a, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
    GLECMA_Completion c = GLECMA_DONE;
    switch (m) {
      case X_GPO: c = d.getp(o, k, o).c == GLECMA_THREW ? GLECMA_THREW : d.gpo(x).c; break;
      case X_SPO: c = d.spo(x, hold(a, GLECMA_NULL)).c; break;
      case X_EXT: c = d.define(x, k, data_desc(num(a, 1))).c; break;
      case X_PREVENT: {
        GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
        EXPECT_EQ(glecma_op_set_integrity_level(a, x, GLECMA_INTEGRITY_SEALED, &out, nullptr), GLECMA_OK);
        c = d.finish(out, Kind::Bool).c;
        break;
      }
      case X_GOP: c = d.getp(x, k, x).c; break;
      case X_DEFINE: c = d.setp(o, k, num(a, 1), x).c; break;
      case X_HAS: c = d.has(o, k).c; break;
      case X_GET: c = d.getp(o, k, o).c; break;
      case X_SET: c = d.setp(o, k, num(a, 1), o).c; break;
      case X_DELETE: c = d.del(x, k).c; break;
      case X_KEYS: {
        GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
        EXPECT_EQ(glecma_op_test_integrity_level(a, x, GLECMA_INTEGRITY_SEALED, &out, nullptr), GLECMA_OK);
        EXPECT_EQ(glecma_object_prevent_extensions(a, x, nullptr), GLECMA_OK);
        out = GLECMA_OUTCOME_INIT;
        EXPECT_EQ(glecma_op_test_integrity_level(a, x, GLECMA_INTEGRITY_SEALED, &out, nullptr), GLECMA_OK);
        c = d.finish(out, Kind::Bool).c;
        break;
      }
      case X_CALL: c = d.call(x, x, {}).c; break;
      default: {
        GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
        EXPECT_EQ(glecma_obj_construct(a, x, hold(a, GLECMA_UNDEFINED), x, &out, nullptr), GLECMA_OK);
        c = d.finish(out, Kind::Value).c;
        break;
      }
    }
    EXPECT_EQ(c, GLECMA_THREW);
    EXPECT_TRUE(thrown_type_error(a));
    d.throw_mask = 0;
    EXPECT_FALSE(d.gop(x, k).found) << "nothing was changed";
  }
}

/* ---- Operations on objects (clause 7.3) ---------------------------------------------------------------- */

// clause 7.3.4 Set with Throw; clause 7.3.6 CreateDataPropertyOrThrow; clause
// 7.3.8 DefinePropertyOrThrow; clause 7.3.9 DeletePropertyOrThrow: false is a
// TypeError.
TEST(Operations, TheOrThrowFormsThrowTypeErrorOnFalse) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle o = new_object(a), k = name_key(a, "k");
  ASSERT_TRUE(define(a, o, k, data_desc(num(a, 1), false, false, false)));
  auto run = [&](std::function<GLECMA_Result(GLECMA_Outcome *)> f) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(f(&out), GLECMA_OK);
    return d.finish(out, Kind::Bool);
  };
  EXPECT_EQ(run([&](GLECMA_Outcome * out) { return glecma_op_set(a, o, k, num(a, 2), true, out, nullptr); }).c,
      GLECMA_THREW);
  EXPECT_TRUE(thrown_type_error(a));
  Ans quiet = run([&](GLECMA_Outcome * out) { return glecma_op_set(a, o, k, num(a, 2), false, out, nullptr); });
  EXPECT_EQ(quiet.c, GLECMA_DONE);
  EXPECT_FALSE(quiet.b);
  EXPECT_EQ(run([&](GLECMA_Outcome * out) {
    return glecma_op_create_data_property_or_throw(a, o, k, num(a, 2), out, nullptr);
  }).c,
      GLECMA_THREW);
  Ans plain = run([&](GLECMA_Outcome * out) { return glecma_op_create_data_property(a, o, k, num(a, 2), out, nullptr); });
  EXPECT_EQ(plain.c, GLECMA_DONE);
  EXPECT_FALSE(plain.b);
  GLECMA_PropertyDescriptor change = data_desc(num(a, 3));
  EXPECT_EQ(run([&](GLECMA_Outcome * out) { return glecma_op_define_property_or_throw(a, o, k, &change, out, nullptr); }).c,
      GLECMA_THREW);
  EXPECT_EQ(run([&](GLECMA_Outcome * out) { return glecma_op_delete_property_or_throw(a, o, k, out, nullptr); }).c,
      GLECMA_THREW);
  GLECMA_Handle k2 = name_key(a, "k2");
  EXPECT_TRUE(run([&](GLECMA_Outcome * out) {
    return glecma_op_create_data_property_or_throw(a, o, k2, num(a, 2), out, nullptr);
  }).b);
  EXPECT_TRUE(run([&](GLECMA_Outcome * out) { return glecma_op_delete_property_or_throw(a, o, k2, out, nullptr); }).b);
}

// clause 7.3.2 Get; clause 7.3.11 HasProperty; clause 7.3.12 HasOwnProperty.
TEST(Operations, GetHasAndHasOwnProperty) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle p = new_object(a), o = new_object(a, p), k = name_key(a, "k");
  ASSERT_TRUE(put(a, p, k, 4));
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_op_get(a, o, k, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(v_of(a, d.finish(out, Kind::Value).v), glecma_number_from_int32(4));
  out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_op_has_property(a, o, k, &out, nullptr), GLECMA_OK);
  EXPECT_TRUE(d.finish(out, Kind::Bool).b);
  out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_op_has_own_property(a, o, k, &out, nullptr), GLECMA_OK);
  EXPECT_FALSE(d.finish(out, Kind::Bool).b);
  out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_op_has_own_property(a, p, k, &out, nullptr), GLECMA_OK);
  EXPECT_TRUE(d.finish(out, Kind::Bool).b);
}

// clause 7.3.15 SetIntegrityLevel and clause 7.3.16 TestIntegrityLevel, on an
// ordinary object (in C) and through each method of an exotic one.
TEST(Operations, IntegrityLevelsThroughTheTable) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  for (uint32_t mask : {0u, 1u << X_PREVENT, 1u << X_KEYS, 1u << X_GOP, 1u << X_DEFINE, 1u << X_EXT}) {
    for (GLECMA_IntegrityLevel level : {GLECMA_INTEGRITY_SEALED, GLECMA_INTEGRITY_FROZEN}) {
      Scope each(a);
      d.delegate_mask = 0;
      GLECMA_Handle x = d.new_exotic(), o = new_object(a);
      for (GLECMA_Handle t : {x, o}) {
        ASSERT_TRUE(put(a, t, name_key(a, "a"), 1));
        ASSERT_TRUE(define(a, t, name_key(a, "g"), accessor_desc(GLECMA_NO_HANDLE, GLECMA_NO_HANDLE)));
      }
      d.delegate_mask = mask;
      for (GLECMA_Handle t : {x, o}) {
        GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
        ASSERT_EQ(glecma_op_test_integrity_level(a, t, level, &out, nullptr), GLECMA_OK);
        EXPECT_FALSE(d.finish(out, Kind::Bool).b);
        out = GLECMA_OUTCOME_INIT;
        ASSERT_EQ(glecma_op_set_integrity_level(a, t, level, &out, nullptr), GLECMA_OK);
        EXPECT_TRUE(d.finish(out, Kind::Bool).b);
        out = GLECMA_OUTCOME_INIT;
        ASSERT_EQ(glecma_op_test_integrity_level(a, t, level, &out, nullptr), GLECMA_OK);
        EXPECT_TRUE(d.finish(out, Kind::Bool).b);
      }
      d.delegate_mask = 0;
      Ans ax = d.gop(x, name_key(a, "a")), ao = d.gop(o, name_key(a, "a"));
      EXPECT_EQ(ax.d.writable, ao.d.writable);
      EXPECT_EQ(ax.d.configurable, ao.d.configurable);
      EXPECT_FALSE(ax.d.configurable);
      EXPECT_EQ(ax.d.writable, level == GLECMA_INTEGRITY_SEALED);
    }
  }
  d.delegate_mask = 0;
}

// clause 7.3.13 Call: a value that is not callable is a TypeError; clause
// 7.2.3 IsCallable and clause 7.2.4 IsConstructor read the table.
TEST(Operations, CallAndTheCallableTests) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle f = native(a), o = new_object(a), x = d.new_exotic();
  EXPECT_TRUE(glecma_is_callable(a, v_of(a, f)));
  EXPECT_FALSE(glecma_is_constructor(a, v_of(a, f)));
  EXPECT_FALSE(glecma_is_callable(a, v_of(a, o)));
  EXPECT_TRUE(glecma_is_callable(a, v_of(a, x)));
  EXPECT_TRUE(glecma_is_constructor(a, v_of(a, x)));
  EXPECT_FALSE(glecma_is_callable(a, glecma_number_from_int32(1)));
  EXPECT_EQ(d.call(o, o, {}).c, GLECMA_THREW);
  EXPECT_TRUE(thrown_type_error(a));
  EXPECT_EQ(v_of(a, d.call(f, o, {num(a, 5), num(a, 6)}).v), glecma_number_from_int32(7));
  // The call first: it may move the object the two words are read for.
  GLECMA_Handle in_c = d.call(x, o, {}).v;
  EXPECT_EQ(v_of(a, in_c), v_of(a, o)) << "the exotic [[Call]] in C";
  d.delegate_mask = 1u << X_CALL;
  GLECMA_Handle delegated = d.call(x, o, {}).v;
  EXPECT_EQ(v_of(a, delegated), v_of(a, o)) << "and delegated";
  d.delegate_mask = 0;
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  EXPECT_EQ(glecma_obj_call(a, o, o, hold(a, GLECMA_UNDEFINED), &out, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_obj_construct(a, f, hold(a, GLECMA_UNDEFINED), f, &out, nullptr), GLECMA_ERR_INVALID);
}

/* ---- Descriptors (clause 6.2.6) ---------------------------------------------------------------------- */

// clauses 6.2.6.1, 6.2.6.2 and 6.2.6.3; clause 6.2.6.6 CompletePropertyDescriptor.
TEST(Descriptors, KindsAndCompletion) {
  GLECMA_PropertyDescriptor g{};
  EXPECT_TRUE(glecma_desc_is_generic(&g));
  g.fields = GLECMA_DESC_ENUMERABLE;
  EXPECT_TRUE(glecma_desc_is_generic(&g));
  glecma_complete_property_descriptor(&g);
  EXPECT_TRUE(glecma_desc_is_data(&g)) << "a generic descriptor completes as data";
  EXPECT_EQ(g.fields, 0x33u);
  EXPECT_FALSE(g.writable);
  GLECMA_PropertyDescriptor acc{};
  acc.fields = GLECMA_DESC_SET;
  EXPECT_TRUE(glecma_desc_is_accessor(&acc));
  glecma_complete_property_descriptor(&acc);
  EXPECT_EQ(acc.fields, GLECMA_DESC_GET | GLECMA_DESC_SET | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE);
}

// clause 6.2.6.4 FromPropertyDescriptor: one data property per field, in the
// clause's order; clause 6.2.6.5 ToPropertyDescriptor's field checks.
TEST(Descriptors, FromAndToPropertyDescriptor) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_PropertyDescriptor desc = data_desc(num(a, 3), true, false, true);
  GLECMA_Handle o = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_from_property_descriptor(a, &desc, GLECMA_NO_HANDLE, &o, nullptr), GLECMA_OK);
  Ans k = d.keys(o);
  const char * names[] = {"value", "writable", "enumerable", "configurable"};
  ASSERT_EQ(list_length(a, k.v), 4u);
  for (uint32_t i = 0; i < 4; i++) {
    EXPECT_EQ(v_of(a, arg(a, k.v, i)), v_of(a, name_key(a, names[i])));
  }
  EXPECT_EQ(get_value(a, o, name_key(a, "enumerable")), GLECMA_FALSE);
  EXPECT_EQ(v_of(a, d.gpo(o).v), GLECMA_NULL);
  GLECMA_Handle none = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_from_property_descriptor(a, nullptr, GLECMA_NO_HANDLE, &none, nullptr), GLECMA_OK);
  EXPECT_EQ(v_of(a, none), GLECMA_UNDEFINED);
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  GLECMA_PropertyDescriptor bad = accessor_desc(num(a, 1), GLECMA_NO_HANDLE);
  ASSERT_EQ(glecma_to_property_descriptor_fields(a, &bad, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(out.completion, GLECMA_THREW) << "step 13: a getter that is not callable";
  GLECMA_PropertyDescriptor both = accessor_desc(native(a), GLECMA_NO_HANDLE);
  both.fields |= GLECMA_DESC_VALUE;
  out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_to_property_descriptor_fields(a, &both, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(out.completion, GLECMA_THREW) << "step 15";
  GLECMA_PropertyDescriptor good = accessor_desc(native(a), GLECMA_NO_HANDLE);
  out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_to_property_descriptor_fields(a, &good, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(out.completion, GLECMA_DONE);
}

/* ---- Errors, natives ------------------------------------------------------------------------------ */

// clause 20.5.5.5 TypeError, minimal: [[ErrorData]], the kind, and the
// message (writable, non-enumerable, configurable; clause 20.5.1.1 step 3).
TEST(Errors, AMinimalTypeError) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle e = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_error_new(a, GLECMA_ERROR_TYPE, "boom", &e, nullptr), GLECMA_OK);
  GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
  ASSERT_TRUE(glecma_error_kind(a, v_of(a, e), &kind));
  EXPECT_EQ(kind, GLECMA_ERROR_TYPE);
  EXPECT_FALSE(glecma_error_kind(a, v_of(a, new_object(a)), &kind));
  Ans m = d.gop(e, name_key(a, "message"));
  ASSERT_TRUE(m.found);
  EXPECT_TRUE(m.d.writable);
  EXPECT_FALSE(m.d.enumerable);
  EXPECT_TRUE(m.d.configurable);
  GLECMA_Handle bare = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_error_new(a, GLECMA_ERROR_RANGE, nullptr, &bare, nullptr), GLECMA_OK);
  EXPECT_FALSE(d.gop(bare, name_key(a, "message")).found);
  EXPECT_EQ(glecma_error_new(a, GLECMA_ERROR_KIND_COUNT, nullptr, &bare, nullptr), GLECMA_ERR_INVALID);
}

// clause 10.3.4 CreateBuiltinFunction's properties, and clause 10.3.1: the
// entry is read at every call, so a swap between two calls is seen.
TEST(NativeCalls, TheEntryIsReadAtEveryCall) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle f = native(a);
  Ans len = d.gop(f, name_key(a, "length"));
  ASSERT_TRUE(len.found);
  EXPECT_EQ(v_of(a, len.d.value), glecma_number_from_int32(1));
  EXPECT_FALSE(len.d.writable);
  EXPECT_FALSE(len.d.enumerable);
  EXPECT_TRUE(len.d.configurable);
  EXPECT_TRUE(d.gop(f, name_key(a, "name")).found);
  EXPECT_EQ(v_of(a, d.call(f, f, {num(a, 1)}).v), glecma_number_from_int32(2));
  static const GLECMA_Native minus = {sizeof(GLECMA_Native), 1, "minus",
      [](GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle args, GLECMA_Outcome * out,
          GLECMA_Failure * failure) {
        return glecma_done_value(agent, out,
            glecma_number_from_int32(-glecma_value_int32(get(agent, arg(agent, args, 0)))), failure);
      }};
  ASSERT_EQ(glecma_native_swap_entry(a, f, &minus, nullptr), GLECMA_OK);
  EXPECT_EQ(v_of(a, d.call(f, f, {num(a, 9)}).v), glecma_number_from_int32(-9));
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
