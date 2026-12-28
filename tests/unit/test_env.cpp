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

// Environment Records (clause 9.1) and PrivateEnvironment Records (clause
// 9.2): the five kinds and the private one as heap types, their operations'
// answers, bindings reached by index, and the object and global records'
// operations when the binding object delegates (each operation and each
// stage, against the same steps on an object that answers in C).

#include "../agent_fixture.h"
#include "../driver.h"

#include "bigint/bigint.h"
#include "env/env.h"
#include "object/private.h"

#include <functional>
#include <set>
#include <string>
#include <vector>

using namespace glecma_test;

namespace {

struct Fx {
  World & w;
  GLECMA_Agent * a;
  Driver d;
  explicit Fx(World & world) : w(world), a(world.agent), d(world.agent) {}

  using Fn = std::function<GLECMA_Result(GLECMA_Outcome *)>;

  Ans run(Kind k, const Fn & fn) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_outcome_prepare(a, &o, &f), GLECMA_OK);
    GLECMA_Result r = fn(&o);
    EXPECT_EQ(r, GLECMA_OK) << (f.message ? f.message : "");
    if (r != GLECMA_OK) {
      return Ans{};
    }
    return d.finish(o, k);
  }
  // The error kind a THREW answer carries, cleared; -1 when it did not throw.
  int threw(const Ans & ans) {
    if (ans.c != GLECMA_THREW) {
      return -1;
    }
    GLECMA_Value pending = glecma_agent_root(a, GLECMA_ROOT_PENDING_EXCEPTION);
    GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
    EXPECT_TRUE(glecma_error_kind(a, pending, &kind)) << "the thrown value is not an error";
    EXPECT_EQ(glecma_agent_set_root(a, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED), GLECMA_OK);
    return static_cast<int>(kind);
  }
  bool yes(const Fn & fn) {
    Ans r = run(Kind::Bool, fn);
    EXPECT_EQ(r.c, GLECMA_DONE);
    return r.b;
  }
  GLECMA_Value val(const Fn & fn) {
    Ans r = run(Kind::Value, fn);
    EXPECT_EQ(r.c, GLECMA_DONE);
    return r.c == GLECMA_DONE ? get(a, r.v) : GLECMA_ABSENT;
  }
  int err(Kind k, const Fn & fn) {
    Ans r = run(k, fn);
    return threw(r);
  }
};

GLECMA_Handle decl(Fx & f, GLECMA_Handle outer = GLECMA_NO_HANDLE) {
  GLECMA_Handle e = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_env_new_declarative(f.a, outer, &e, nullptr), GLECMA_OK);
  return e;
}

}  // namespace

/* ---- The heap types ------------------------------------------------------- */

TEST(Environments, FiveKindsAndThePrivateOneAreHeapTypes) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle obj = new_object(a), fn = new_object(a);
  GLECMA_Handle d = decl(f), o, g, m, fe, p;
  ASSERT_EQ(glecma_env_new_object(a, obj, false, d, &o, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_env_new_global(a, obj, obj, &g, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_env_new_module(a, g, &m, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_env_new_function(a, fn, GLECMA_NO_HANDLE, false, GLECMA_NO_HANDLE, m, &fe, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_private_env_new(a, GLECMA_NO_HANDLE, &p, nullptr), GLECMA_OK);
  const GLECMA_EnvKind kinds[] = {GLECMA_ENV_DECLARATIVE, GLECMA_ENV_OBJECT, GLECMA_ENV_GLOBAL, GLECMA_ENV_MODULE,
      GLECMA_ENV_FUNCTION};
  const GLECMA_Handle hs[] = {d, o, g, m, fe};
  std::set<const GRHEAP_Type *> types;
  for (int i = 0; i < 5; i++) {
    GLECMA_EnvKind k = GLECMA_ENV_KIND_COUNT;
    EXPECT_TRUE(glecma_value_is_env(a, get(a, hs[i]), &k));
    EXPECT_EQ(k, kinds[i]);
    EXPECT_EQ(grheap_type_of(w.heap, glecma_value_cell(get(a, hs[i]))), glecma_env_type(kinds[i]));
    types.insert(glecma_env_type(kinds[i]));
    EXPECT_NE(glecma_env_kind_name(kinds[i]), nullptr);
  }
  EXPECT_EQ(types.size(), 5u) << "five heap types, not one with a tag";
  EXPECT_FALSE(glecma_value_is_env(a, get(a, obj), nullptr));
  EXPECT_FALSE(glecma_value_is_env(a, get(a, p), nullptr));
  EXPECT_TRUE(glecma_value_is_private_env(a, get(a, p)));
  EXPECT_EQ(grheap_type_of(w.heap, glecma_value_cell(get(a, p))), glecma_private_env_type());
  EXPECT_EQ(glecma_env_kind_name(GLECMA_ENV_KIND_COUNT), nullptr);
  // The outer chain: an environment is reachable from the one inside it.
  GLECMA_Handle out;
  ASSERT_EQ(glecma_env_outer(a, o, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, out), get(a, d));
  ASSERT_EQ(glecma_env_outer(a, d, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, out), GLECMA_NULL);
  // A refused outer changes nothing.
  GLECMA_Handle bad;
  GLECMA_Failure fail = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_env_new_declarative(a, obj, &bad, &fail), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_env_new_object(a, num(a, 1), false, GLECMA_NO_HANDLE, &bad, &fail), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_env_new_global(a, obj, num(a, 1), &bad, &fail), GLECMA_ERR_INVALID);
}

TEST(Environments, TheyAreHeldByTheirInnerEnvironmentAcrossCollections) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  {
    Scope s(a);
    GLECMA_Handle outer = decl(f);
    GLECMA_Handle x = name_key(a, "x");
    ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_create_mutable_binding(a, outer, x, false, o, nullptr); }));
    ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_initialize_binding(a, outer, x, num(a, 7), o, nullptr); }));
    GLECMA_Handle in = decl(f, outer);
    // Only the inner record is rooted; the outer is reached through it.
    ASSERT_EQ(glecma_agent_set_root(a, GLECMA_ROOT_RUN_RESULT, get(a, in)), GLECMA_OK);
  }
  for (int i = 0; i < 3; i++) {
    collect(w);
  }
  Scope s(a);
  GLECMA_Handle inner = hold(a, glecma_agent_root(a, GLECMA_ROOT_RUN_RESULT));
  GLECMA_Handle outer;
  ASSERT_EQ(glecma_env_outer(a, inner, &outer, nullptr), GLECMA_OK);
  EXPECT_EQ(f.val([&](GLECMA_Outcome * o) {
    return glecma_env_get_binding_value(a, outer, name_key(a, "x"), false, o, nullptr);
  }), glecma_number_from_int32(7));
  ASSERT_EQ(glecma_agent_set_root(a, GLECMA_ROOT_RUN_RESULT, GLECMA_UNDEFINED), GLECMA_OK);
}

/* ---- Declarative records (clause 9.1.1.1) --------------------------------------------------- */

TEST(Environments, DeclarativeBindingsFollowClause9111) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle e = decl(f), x = name_key(a, "x"), y = name_key(a, "y"), c = name_key(a, "c");
  GLECMA_Failure fail = GLECMA_FAILURE_INIT;
  auto has = [&](GLECMA_Handle n) {
    return f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_binding(a, e, n, o, nullptr); });
  };
  EXPECT_FALSE(has(x));
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_create_mutable_binding(a, e, x, true, o, nullptr); }));
  EXPECT_TRUE(has(x));
  // Uninitialized: a read is a ReferenceError whatever S is; a set too.
  for (bool s : {false, true}) {
    EXPECT_EQ(f.err(Kind::Value, [&](GLECMA_Outcome * o) { return glecma_env_get_binding_value(a, e, x, s, o, nullptr); }),
        GLECMA_ERROR_REFERENCE);
    EXPECT_EQ(f.err(Kind::Bool, [&](GLECMA_Outcome * o) { return glecma_env_set_mutable_binding(a, e, x, num(a, 1), s, o, nullptr); }),
        GLECMA_ERROR_REFERENCE);
  }
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_initialize_binding(a, e, x, num(a, 1), o, nullptr); }));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * o) { return glecma_env_get_binding_value(a, e, x, true, o, nullptr); }),
      glecma_number_from_int32(1));
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_set_mutable_binding(a, e, x, num(a, 2), true, o, nullptr); }));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * o) { return glecma_env_get_binding_value(a, e, x, true, o, nullptr); }),
      glecma_number_from_int32(2));
  // Initializing twice, and creating a name that exists, are the clauses' assertions.
  EXPECT_EQ(glecma_env_initialize_binding(a, e, x, num(a, 3), nullptr, &fail), GLECMA_ERR_INVALID);
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  EXPECT_EQ(glecma_env_initialize_binding(a, e, x, num(a, 3), &o, &fail), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_env_create_mutable_binding(a, e, x, false, &o, &fail), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_env_get_binding_value(a, e, y, false, &o, &fail), GLECMA_ERR_INVALID) << "a name it does not have";
  // Immutable: sloppy ignores, strict (by S or by the binding) throws a TypeError.
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_create_immutable_binding(a, e, c, false, oo, nullptr); }));
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_initialize_binding(a, e, c, num(a, 9), oo, nullptr); }));
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_set_mutable_binding(a, e, c, num(a, 10), false, oo, nullptr); }));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_get_binding_value(a, e, c, false, oo, nullptr); }),
      glecma_number_from_int32(9));
  EXPECT_EQ(f.err(Kind::Bool, [&](GLECMA_Outcome * oo) { return glecma_env_set_mutable_binding(a, e, c, num(a, 10), true, oo, nullptr); }),
      GLECMA_ERROR_TYPE);
  GLECMA_Handle sc = name_key(a, "sc");
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_create_immutable_binding(a, e, sc, true, oo, nullptr); }));
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_initialize_binding(a, e, sc, num(a, 1), oo, nullptr); }));
  EXPECT_EQ(f.err(Kind::Bool, [&](GLECMA_Outcome * oo) { return glecma_env_set_mutable_binding(a, e, sc, num(a, 2), false, oo, nullptr); }),
      GLECMA_ERROR_TYPE) << "a strict binding is strict whatever S is";
  // A missing binding: strict is a ReferenceError; sloppy makes a deletable one (step 1).
  EXPECT_EQ(f.err(Kind::Bool, [&](GLECMA_Outcome * oo) { return glecma_env_set_mutable_binding(a, e, y, num(a, 5), true, oo, nullptr); }),
      GLECMA_ERROR_REFERENCE);
  EXPECT_FALSE(has(y));
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_set_mutable_binding(a, e, y, num(a, 5), false, oo, nullptr); }));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_get_binding_value(a, e, y, false, oo, nullptr); }),
      glecma_number_from_int32(5));
  // Delete: only a binding made deletable.
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_delete_binding(a, e, c, oo, nullptr); }));
  EXPECT_TRUE(has(c));
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_delete_binding(a, e, x, oo, nullptr); }));
  EXPECT_FALSE(has(x));
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_delete_binding(a, e, y, oo, nullptr); }));
  // this, super and with are absent; GetThisBinding is never used.
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_has_this_binding(a, e, oo, nullptr); }));
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_has_super_binding(a, e, oo, nullptr); }));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_with_base_object(a, e, oo, nullptr); }), GLECMA_UNDEFINED);
  EXPECT_EQ(glecma_env_get_this_binding(a, e, &o, &fail), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_env_has_binding(a, num(a, 1), x, &o, &fail), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_env_has_binding(a, e, num(a, 1), &o, &fail), GLECMA_ERR_INVALID) << "a name that is not a String";
}

/* ---- Function records (clause 9.1.1.3) ------------------------------------------------------------- */

TEST(Environments, FunctionRecordsKeepThisSuperAndNewTarget) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle proto = new_object(a), home = new_object(a, proto), fn = new_object(a), nt = new_object(a);
  GLECMA_Handle e, arrow, none;
  ASSERT_EQ(glecma_env_new_function(a, fn, nt, false, home, GLECMA_NO_HANDLE, &e, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_env_new_function(a, fn, GLECMA_NO_HANDLE, true, home, e, &arrow, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_env_new_function(a, fn, GLECMA_NO_HANDLE, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, &none, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_env_this_status(a, e), GLECMA_THIS_UNINITIALIZED);
  EXPECT_EQ(glecma_env_this_status(a, arrow), GLECMA_THIS_LEXICAL);
  GLECMA_Handle got;
  ASSERT_EQ(glecma_env_function_object(a, e, &got, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, got), get(a, fn));
  ASSERT_EQ(glecma_env_new_target(a, e, &got, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, got), get(a, nt));
  ASSERT_EQ(glecma_env_new_target(a, arrow, &got, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, got), GLECMA_UNDEFINED);
  // HasThisBinding, HasSuperBinding.
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_this_binding(a, e, o, nullptr); }));
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_this_binding(a, arrow, o, nullptr); }));
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_super_binding(a, e, o, nullptr); }));
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_super_binding(a, arrow, o, nullptr); }));
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_super_binding(a, none, o, nullptr); }));
  // GetThisBinding before BindThisValue is a ReferenceError; BindThisValue twice too.
  EXPECT_EQ(f.err(Kind::Value, [&](GLECMA_Outcome * o) { return glecma_env_get_this_binding(a, e, o, nullptr); }),
      GLECMA_ERROR_REFERENCE);
  GLECMA_Handle self = new_object(a);
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_bind_this_value(a, e, self, o, nullptr); }));
  EXPECT_EQ(glecma_env_this_status(a, e), GLECMA_THIS_INITIALIZED);
  EXPECT_EQ(f.val([&](GLECMA_Outcome * o) { return glecma_env_get_this_binding(a, e, o, nullptr); }), get(a, self));
  EXPECT_EQ(f.err(Kind::Bool, [&](GLECMA_Outcome * o) { return glecma_env_bind_this_value(a, e, self, o, nullptr); }),
      GLECMA_ERROR_REFERENCE);
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Failure fail = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_env_bind_this_value(a, arrow, self, &o, &fail), GLECMA_ERR_INVALID) << "a lexical this has none to bind";
  EXPECT_EQ(glecma_env_get_this_binding(a, arrow, &o, &fail), GLECMA_ERR_INVALID);
  // GetSuperBase: the home object's prototype, or undefined.
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_get_super_base(a, e, oo, nullptr); }), get(a, proto));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_get_super_base(a, none, oo, nullptr); }), GLECMA_UNDEFINED);
  // A function record is a declarative record too.
  GLECMA_Handle v = name_key(a, "v");
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_create_mutable_binding(a, e, v, false, oo, nullptr); }));
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_initialize_binding(a, e, v, num(a, 4), oo, nullptr); }));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_get_binding_value(a, e, v, false, oo, nullptr); }),
      glecma_number_from_int32(4));
}

/* ---- Module records (clause 9.1.1.5) ---------------------------------------------------------------- */

TEST(Environments, ModuleImportsAreLiveIndirectBindings) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle exporter, importer;
  ASSERT_EQ(glecma_env_new_module(a, GLECMA_NO_HANDLE, &exporter, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_env_new_module(a, GLECMA_NO_HANDLE, &importer, nullptr), GLECMA_OK);
  GLECMA_Handle live = name_key(a, "live"), alias = name_key(a, "alias"), later = name_key(a, "later");
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_create_mutable_binding(a, exporter, live, false, o, nullptr); }));
  // An import of a binding that is still uninitialized: a ReferenceError, then the value.
  ASSERT_EQ(glecma_env_create_import_binding(a, importer, alias, exporter, live, nullptr), GLECMA_OK);
  EXPECT_EQ(f.err(Kind::Value, [&](GLECMA_Outcome * o) { return glecma_env_get_binding_value(a, importer, alias, true, o, nullptr); }),
      GLECMA_ERROR_REFERENCE);
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_initialize_binding(a, exporter, live, num(a, 1), o, nullptr); }));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * o) { return glecma_env_get_binding_value(a, importer, alias, true, o, nullptr); }),
      glecma_number_from_int32(1));
  // The import sees every later write of the exporter: a live view, not a copy.
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_set_mutable_binding(a, exporter, live, num(a, 2), true, o, nullptr); }));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * o) { return glecma_env_get_binding_value(a, importer, alias, true, o, nullptr); }),
      glecma_number_from_int32(2));
  // The import is immutable and strict: a set is a TypeError, whatever S is.
  EXPECT_EQ(f.err(Kind::Bool, [&](GLECMA_Outcome * o) { return glecma_env_set_mutable_binding(a, importer, alias, num(a, 3), false, o, nullptr); }),
      GLECMA_ERROR_TYPE);
  // An import with no target yet reads as a ReferenceError.
  ASSERT_EQ(glecma_env_create_import_binding(a, importer, later, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
  EXPECT_EQ(f.err(Kind::Value, [&](GLECMA_Outcome * o) { return glecma_env_get_binding_value(a, importer, later, true, o, nullptr); }),
      GLECMA_ERROR_REFERENCE);
  // Refusals: a name it has, a target without the name, a record that is not a module.
  GLECMA_Failure fail = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_env_create_import_binding(a, importer, alias, exporter, live, &fail), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_env_create_import_binding(a, importer, name_key(a, "q"), exporter, name_key(a, "missing"), &fail), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_env_binding_count(a, importer), 2u) << "a refused import left nothing behind";
  GLECMA_Handle d = decl(f);
  EXPECT_EQ(glecma_env_create_import_binding(a, d, name_key(a, "r"), exporter, live, &fail), GLECMA_ERR_INVALID);
  // this is undefined, and a module record has it; DeleteBinding is never used.
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_this_binding(a, importer, o, nullptr); }));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * o) { return glecma_env_get_this_binding(a, importer, o, nullptr); }), GLECMA_UNDEFINED);
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  EXPECT_EQ(glecma_env_delete_binding(a, importer, alias, &o, &fail), GLECMA_ERR_INVALID);
}

/* ---- Slots: bindings reached by an index -------------------------------------------------------------- */

TEST(Environments, ABindingKeepsItsIndexThroughGrowthAndDeletion) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle e = decl(f);
  const int n = 300;
  std::vector<uint32_t> slot(n);
  for (int i = 0; i < n; i++) {
    Scope s(a);
    GLECMA_Handle name = name_key(a, "b" + std::to_string(i));
    ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_create_mutable_binding(a, e, name, true, o, nullptr); }));
    bool found = false;
    ASSERT_EQ(glecma_env_find_slot(a, e, name, &found, &slot[i], nullptr), GLECMA_OK);
    ASSERT_TRUE(found);
    ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_slot_initialize(a, e, slot[i], num(a, i), o, nullptr); }));
  }
  EXPECT_EQ(glecma_env_binding_count(a, e), static_cast<uint32_t>(n));
  EXPECT_GE(glecma_env_table_capacity(a, e), static_cast<uint32_t>(n));
  collect(w);
  // Every index read after the growths names the same binding and its value.
  for (int i = 0; i < n; i++) {
    Scope s(a);
    EXPECT_EQ(f.val([&](GLECMA_Outcome * o) { return glecma_env_slot_get(a, e, slot[i], o, nullptr); }),
        glecma_number_from_int32(i));
    GLECMA_Handle name;
    ASSERT_EQ(glecma_env_slot_name(a, e, slot[i], &name, nullptr), GLECMA_OK);
    EXPECT_EQ(string_of(get(a, name)), "b" + std::to_string(i));
  }
  // A set by index is what a set by name sees.
  {
    Scope s(a);
    ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_slot_set(a, e, slot[5], num(a, 500), true, o, nullptr); }));
    EXPECT_EQ(f.val([&](GLECMA_Outcome * o) {
      return glecma_env_get_binding_value(a, e, name_key(a, "b5"), true, o, nullptr);
    }), glecma_number_from_int32(500));
  }
  // Deleting leaves the others where they were; a new binding takes the free index.
  for (int i = 0; i < n; i += 3) {
    Scope s(a);
    ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) {
      return glecma_env_delete_binding(a, e, name_key(a, "b" + std::to_string(i)), o, nullptr);
    }));
  }
  for (int i = 0; i < n; i++) {
    Scope s(a);
    GLECMA_Handle name;
    GLECMA_Failure fail = GLECMA_FAILURE_INIT;
    if (i % 3 == 0) {
      EXPECT_EQ(glecma_env_slot_name(a, e, slot[i], &name, &fail), GLECMA_ERR_INVALID) << "a deleted index holds nothing";
      continue;
    }
    EXPECT_EQ(f.val([&](GLECMA_Outcome * o) { return glecma_env_slot_get(a, e, slot[i], o, nullptr); }),
        i == 5 ? glecma_number_from_int32(500) : glecma_number_from_int32(i));
  }
  uint32_t before = glecma_env_table_capacity(a, e);
  {
    Scope s(a);
    GLECMA_Handle fresh = name_key(a, "fresh");
    ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_create_mutable_binding(a, e, fresh, true, o, nullptr); }));
    bool found;
    uint32_t at = 0;
    ASSERT_EQ(glecma_env_find_slot(a, e, fresh, &found, &at, nullptr), GLECMA_OK);
    EXPECT_TRUE(found);
    EXPECT_EQ(at, slot[297]) << "the most recently freed index is the first reused";
  }
  EXPECT_EQ(glecma_env_table_capacity(a, e), before) << "no growth for a binding that fits a free index";
  bool init = true;
  uint32_t flags = 0;
  EXPECT_TRUE(glecma_env_slot_info(a, e, slot[1], &init, &flags));
  EXPECT_TRUE(init);
  EXPECT_EQ(flags, GLECMA_BINDING_MUTABLE | GLECMA_BINDING_DELETABLE);
  EXPECT_FALSE(glecma_env_slot_info(a, e, 100000u, &init, &flags));
}

/* ---- The environment_bindings option ----------------------------------------------------------------- */

TEST(Environments, TheBindingCapIsAcceptedAndOneMoreRefusedWithNothingChanged) {
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_ENVIRONMENT_BINDINGS), "environment_bindings");
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * opts) {
    ASSERT_EQ(glecma_options_set(opts, GLECMA_OPTION_ENVIRONMENT_BINDINGS, glecma_option_max(GLECMA_OPTION_ENVIRONMENT_BINDINGS) + 1),
        GLECMA_ERR_INVALID);
    ASSERT_EQ(glecma_options_set(opts, GLECMA_OPTION_ENVIRONMENT_BINDINGS, 5), GLECMA_OK);
  };
  World w(c);
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle e = decl(f);
  for (int i = 0; i < 5; i++) {
    Scope s(a);
    ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) {
      return glecma_env_create_mutable_binding(a, e, name_key(a, "n" + std::to_string(i)), false, o, nullptr);
    })) << i;
  }
  GLECMA_Failure fail = GLECMA_FAILURE_INIT;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  uint32_t cap = glecma_env_table_capacity(a, e);
  EXPECT_EQ(glecma_env_create_mutable_binding(a, e, name_key(a, "over"), false, &o, &fail), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(fail.limit, "environment_bindings");
  EXPECT_EQ(glecma_env_binding_count(a, e), 5u);
  EXPECT_EQ(glecma_env_table_capacity(a, e), cap);
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_has_binding(a, e, name_key(a, "over"), oo, nullptr); }));
  // Another record has its own count; a delete makes room in this one.
  GLECMA_Handle other = decl(f);
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_create_mutable_binding(a, other, name_key(a, "o"), false, oo, nullptr); }));
  GLECMA_Handle n0 = name_key(a, "n0");
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_delete_binding(a, e, n0, oo, nullptr); })) << "not deletable";
  // A sloppy set of a missing name creates a binding: the cap refuses that too.
  GLECMA_Handle extra = name_key(a, "extra");
  EXPECT_EQ(glecma_env_set_mutable_binding(a, e, extra, num(a, 1), false, &o, &fail), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(fail.limit, "environment_bindings");
  // An import binding counts as one.
  GLECMA_Handle m;
  ASSERT_EQ(glecma_env_new_module(a, GLECMA_NO_HANDLE, &m, nullptr), GLECMA_OK);
  for (int i = 0; i < 5; i++) {
    Scope s(a);
    ASSERT_EQ(glecma_env_create_import_binding(a, m, name_key(a, "i" + std::to_string(i)), GLECMA_NO_HANDLE,
                  GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
  }
  EXPECT_EQ(glecma_env_create_import_binding(a, m, name_key(a, "i5"), GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, &fail), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(fail.limit, "environment_bindings");
  EXPECT_EQ(glecma_env_binding_count(a, m), 5u);
}

/* ---- PrivateEnvironment Records (clause 9.2) ------------------------------------------------------- */

TEST(Environments, PrivateEnvironmentsResolveThroughTheirOuters) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle outer, inner;
  ASSERT_EQ(glecma_private_env_new(a, GLECMA_NO_HANDLE, &outer, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_private_env_new(a, outer, &inner, nullptr), GLECMA_OK);
  auto text = [&](const char * s) {
    GLECMA_Handle h;
    EXPECT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>(s), strlen(s), &h, nullptr), GLECMA_OK);
    return h;
  };
  GLECMA_Handle n1, n2, n3;
  ASSERT_EQ(glecma_private_name_new(a, text("#a"), &n1, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_private_name_new(a, text("#b"), &n2, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_private_name_new(a, text("#a"), &n3, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_private_env_add(a, outer, n1, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_private_env_add(a, inner, n2, nullptr), GLECMA_OK);
  GLECMA_Failure fail = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_private_env_add(a, inner, n2, &fail), GLECMA_ERR_INVALID) << "the same description twice";
  EXPECT_EQ(glecma_private_env_add(a, inner, num(a, 1), &fail), GLECMA_ERR_INVALID) << "not a private name";
  EXPECT_EQ(glecma_private_env_count(a, inner), 1u);
  EXPECT_EQ(glecma_private_env_count(a, outer), 1u);
  // The inner record shadows: the same description in it resolves to its own name.
  ASSERT_EQ(glecma_private_env_add(a, inner, n3, nullptr), GLECMA_OK) << "outer's description, shadowed";
  GLECMA_Handle got;
  ASSERT_EQ(glecma_private_env_resolve(a, inner, text("#a"), &got, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, got), get(a, n3));
  ASSERT_EQ(glecma_private_env_resolve(a, inner, text("#b"), &got, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, got), get(a, n2));
  ASSERT_EQ(glecma_private_env_resolve(a, outer, text("#a"), &got, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, got), get(a, n1));
  EXPECT_EQ(glecma_private_env_resolve(a, outer, text("#b"), &got, &fail), GLECMA_ERR_INVALID) << "an inner name is not outside";
  GLECMA_Handle up;
  ASSERT_EQ(glecma_private_env_outer(a, inner, &up, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, up), get(a, outer));
  ASSERT_EQ(glecma_private_env_outer(a, outer, &up, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, up), GLECMA_NULL);
  // Many names: the list grows, and a collection moves them without losing one.
  GLECMA_Handle big;
  ASSERT_EQ(glecma_private_env_new(a, GLECMA_NO_HANDLE, &big, nullptr), GLECMA_OK);
  for (int i = 0; i < 40; i++) {
    Scope s(a);
    GLECMA_Handle nm;
    std::string d = "#n" + std::to_string(i);
    ASSERT_EQ(glecma_private_name_new(a, text(d.c_str()), &nm, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_private_env_add(a, big, nm, nullptr), GLECMA_OK);
  }
  collect(w);
  for (int i = 0; i < 40; i++) {
    Scope s(a);
    std::string d = "#n" + std::to_string(i);
    ASSERT_EQ(glecma_private_env_resolve(a, big, text(d.c_str()), &got, nullptr), GLECMA_OK);
    EXPECT_EQ(string_of(glecma_private_name_description(a, get(a, got))), d);
  }
}

/* ---- Object and global records, and what a binding object delegates -------------------------------- */

namespace {

struct OpCase {
  const char * label;
  Kind kind;
  bool global;                                              // the global record, else an object record
  bool with;                                                // an object record for `with`
  std::function<void(Fx &, GLECMA_Handle x)> setup;         // the binding object's state
  std::function<GLECMA_Result(Fx &, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle v, GLECMA_Outcome *)> run;
};

GLECMA_Handle unscopables_key(Fx & f) {
  GLECMA_Handle k;
  EXPECT_EQ(glecma_symbol_well_known(f.a, GLECMA_WELL_KNOWN_UNSCOPABLES, &k, nullptr), GLECMA_OK);
  return k;
}

}  // namespace

// Every operation of an object record and of the global record that touches the
// binding object, run on an object that answers in C and on one whose methods
// delegate (each alone, and all together): the answers, the thrown kinds and
// the object left behind agree.
static void every_operation_answers_the_same(bool image) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  if (image) {
    f.d.use_image(w.ctx);
  }
  GLECMA_Agent * a = w.agent;
  Driver & d = f.d;
  auto plain = [&](Fx &, GLECMA_Handle x) { // p = 1 (configurable, writable), no z
    ASSERT_TRUE(put(a, x, name_key(a, "p"), 1));
  };
  auto locked = [&](Fx &, GLECMA_Handle x) { // p non-configurable, non-writable, non-enumerable
    ASSERT_TRUE(define(a, x, name_key(a, "p"), data_desc(num(a, 1), false, false, false)));
  };
  auto blocked = [&](Fx & fx, GLECMA_Handle x) { // an unscopables object blocking p
    ASSERT_TRUE(put(a, x, name_key(a, "p"), 1));
    GLECMA_Handle u = new_object(a);
    ASSERT_TRUE(put(a, u, name_key(a, "p"), 1));
    ASSERT_TRUE(define(a, x, unscopables_key(fx), data_desc(u)));
  };
  auto sealed = [&](Fx & fx, GLECMA_Handle x) {
    plain(fx, x);
    EXPECT_EQ(glecma_object_prevent_extensions(a, x, nullptr), GLECMA_OK);
  };
  auto name_p = [&] { return name_key(a, "p"); };
  auto name_z = [&] { return name_key(a, "z"); };
  std::vector<OpCase> cases;
  auto add = [&](const char * label, Kind k, bool global, bool with, std::function<void(Fx &, GLECMA_Handle)> setup,
                 std::function<GLECMA_Result(Fx &, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome *)> run) {
    cases.push_back(OpCase{label, k, global, with, std::move(setup), std::move(run)});
  };
  // Object records.
  for (bool with : {false, true}) {
    for (int which = 0; which < 3; which++) {
      auto setup = which == 0 ? std::function<void(Fx &, GLECMA_Handle)>(plain)
                   : which == 1 ? std::function<void(Fx &, GLECMA_Handle)>(blocked)
                                : std::function<void(Fx &, GLECMA_Handle)>([](Fx &, GLECMA_Handle) {});
      add(with ? "with: has" : "object: has", Kind::Bool, false, with, setup,
          [&](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
            return glecma_env_has_binding(fx.a, env, n, o, nullptr);
          });
    }
  }
  for (bool strict : {false, true}) {
    for (int which = 0; which < 3; which++) {
      auto setup = which == 0 ? std::function<void(Fx &, GLECMA_Handle)>(plain)
                   : which == 1 ? std::function<void(Fx &, GLECMA_Handle)>(locked)
                                : std::function<void(Fx &, GLECMA_Handle)>([](Fx &, GLECMA_Handle) {});
      add("object: set", Kind::Bool, false, false, setup,
          [strict](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle v, GLECMA_Outcome * o) {
            return glecma_env_set_mutable_binding(fx.a, env, n, v, strict, o, nullptr);
          });
      add("object: get", Kind::Value, false, false, setup,
          [strict](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
            return glecma_env_get_binding_value(fx.a, env, n, strict, o, nullptr);
          });
    }
  }
  add("object: initialize", Kind::Bool, false, false, plain,
      [](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle v, GLECMA_Outcome * o) {
        return glecma_env_initialize_binding(fx.a, env, n, v, o, nullptr);
      });
  add("object: delete (configurable)", Kind::Bool, false, false, plain,
      [](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
        return glecma_env_delete_binding(fx.a, env, n, o, nullptr);
      });
  add("object: delete (locked)", Kind::Bool, false, false, locked,
      [](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
        return glecma_env_delete_binding(fx.a, env, n, o, nullptr);
      });
  for (bool deletable : {false, true}) {
    add("object: create mutable", Kind::Bool, false, false, [](Fx &, GLECMA_Handle) {},
        [deletable](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
          return glecma_env_create_mutable_binding(fx.a, env, n, deletable, o, nullptr);
        });
    add("object: create mutable over a locked property", Kind::Bool, false, false, locked,
        [deletable](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
          return glecma_env_create_mutable_binding(fx.a, env, n, deletable, o, nullptr);
        });
  }
  // Global records: the composite's operations that reach the global object.
  for (int which = 0; which < 4; which++) {
    auto setup = which == 0 ? std::function<void(Fx &, GLECMA_Handle)>(plain)
                 : which == 1 ? std::function<void(Fx &, GLECMA_Handle)>(locked)
                 : which == 2 ? std::function<void(Fx &, GLECMA_Handle)>(sealed)
                              : std::function<void(Fx &, GLECMA_Handle)>([](Fx &, GLECMA_Handle) {});
    add("global: has", Kind::Bool, true, false, setup,
        [](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
          return glecma_env_has_binding(fx.a, env, n, o, nullptr);
        });
    add("global: delete", Kind::Bool, true, false, setup,
        [](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
          return glecma_env_delete_binding(fx.a, env, n, o, nullptr);
        });
    add("global: set", Kind::Bool, true, false, setup,
        [](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle v, GLECMA_Outcome * o) {
          return glecma_env_set_mutable_binding(fx.a, env, n, v, false, o, nullptr);
        });
    add("global: get", Kind::Value, true, false, setup,
        [](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
          return glecma_env_get_binding_value(fx.a, env, n, false, o, nullptr);
        });
    add("global: restricted", Kind::Bool, true, false, setup,
        [](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
          return glecma_env_has_restricted_global_property(fx.a, env, n, o, nullptr);
        });
    add("global: can declare var", Kind::Bool, true, false, setup,
        [](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
          return glecma_env_can_declare_global_var(fx.a, env, n, o, nullptr);
        });
    add("global: can declare function", Kind::Bool, true, false, setup,
        [](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
          return glecma_env_can_declare_global_function(fx.a, env, n, o, nullptr);
        });
    for (bool deletable : {false, true}) {
      add("global: create var", Kind::Bool, true, false, setup,
          [deletable](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle, GLECMA_Outcome * o) {
            return glecma_env_create_global_var_binding(fx.a, env, n, deletable, o, nullptr);
          });
      add("global: create function", Kind::Bool, true, false, setup,
          [deletable](Fx & fx, GLECMA_Handle env, GLECMA_Handle n, GLECMA_Handle v, GLECMA_Outcome * o) {
            return glecma_env_create_global_function_binding(fx.a, env, n, v, deletable, o, nullptr);
          });
    }
  }
  struct Names {
    bool present;
  };
  const uint32_t masks[] = {0u, 1u << X_HAS, 1u << X_GET, 1u << X_SET, 1u << X_DEFINE, 1u << X_GOP, 1u << X_EXT,
      1u << X_DELETE, (1u << X_HAS) | (1u << X_GET) | (1u << X_SET) | (1u << X_DEFINE) | (1u << X_GOP) | (1u << X_EXT) |
                          (1u << X_DELETE)};
  std::set<int> stages_reached;
  for (const OpCase & c : cases) {
    for (int target = 0; target < 2; target++) { // the name that exists (p), the one that does not (z)
      std::string trace;
      struct Result {
        int c;
        bool b;
        GLECMA_Value v;
        int thrown;
        std::string state;
      };
      std::vector<Result> results;
      for (uint32_t mask : masks) {
        Scope each(a);
        d.delegate_mask = 0;
        GLECMA_Handle base = new_object(a);
        GLECMA_Handle x = d.new_exotic(base);
        c.setup(f, x);
        GLECMA_Handle env;
        if (c.global) {
          ASSERT_EQ(glecma_env_new_global(a, x, x, &env, nullptr), GLECMA_OK);
        } else {
          ASSERT_EQ(glecma_env_new_object(a, x, c.with, GLECMA_NO_HANDLE, &env, nullptr), GLECMA_OK);
        }
        GLECMA_Handle n = target == 0 ? name_p() : name_z();
        GLECMA_Handle v = num(a, 77);
        d.delegate_mask = mask;
        uint64_t calls_before = d.routine_calls[GLECMA_ROUTINE_ENV_OP];
        Ans r = f.run(c.kind, [&](GLECMA_Outcome * o) { return c.run(f, env, n, v, o); });
        d.delegate_mask = 0;
        Result res{r.c, r.b, r.c == GLECMA_DONE && c.kind == Kind::Value ? get(a, r.v) : GLECMA_ABSENT, f.threw(r), ""};
        if (mask != 0 && d.routine_calls[GLECMA_ROUTINE_ENV_OP] != calls_before) {
          stages_reached.insert(static_cast<int>(mask));
        }
        // The object left behind: p's value and attributes, z's presence.
        for (int k = 0; k < 2; k++) {
          GLECMA_Handle key = k == 0 ? name_p() : name_z();
          Ans g = d.gop(x, key);
          res.state += g.found ? "[" + std::to_string(glecma_value_is_int32(get(a, g.d.value)) ? glecma_value_int32(get(a, g.d.value)) : -1) +
                                     (g.d.writable ? "w" : "-") + (g.d.enumerable ? "e" : "-") +
                                     (g.d.configurable ? "c" : "-") + "]"
                               : "[absent]";
        }
        Ans ext = d.ext(x);
        res.state += ext.b ? "ext" : "sealed";
        results.push_back(res);
      }
      for (size_t i = 1; i < results.size(); i++) {
        SCOPED_TRACE(std::string(c.label) + (target == 0 ? " on p" : " on z") + " mask " + std::to_string(masks[i]));
        EXPECT_EQ(results[i].c, results[0].c);
        EXPECT_EQ(results[i].b, results[0].b);
        EXPECT_EQ(results[i].v, results[0].v);
        EXPECT_EQ(results[i].thrown, results[0].thrown);
        EXPECT_EQ(results[i].state, results[0].state);
      }
    }
  }
  // The routine was reached: the delegating runs did go through ENV_OP.
  EXPECT_GT(d.routine_calls[GLECMA_ROUTINE_ENV_OP], 20u);
  if (image) {
    EXPECT_GT(d.image_calls[GLECMA_ROUTINE_ENV_OP], 20u);
  }
  EXPECT_GE(stages_reached.size(), 5u) << "most masks reached the routine";
}

TEST(Environments, EveryOperationAnswersTheSameWhenTheBindingObjectDelegates) {
  every_operation_answers_the_same(false);
}

// The same runs with ENV_OP performed by the image's routine, run in the interpreter.
TEST(Environments, EveryOperationAnswersTheSameWithTheImagesEnvOp) {
  every_operation_answers_the_same(true);
}

// A throw inside a later stage of a delegated operation is the operation's, and
// the pending exception is the engine's own error.
TEST(Environments, AThrowFromABindingObjectIsTheOperationsOwn) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle x = f.d.new_exotic(new_object(a));
  GLECMA_Handle e;
  ASSERT_EQ(glecma_env_new_object(a, x, false, GLECMA_NO_HANDLE, &e, nullptr), GLECMA_OK);
  f.d.throw_mask = 1u << X_HAS;
  GLECMA_Handle n = name_key(a, "p");
  Ans r = f.run(Kind::Bool, [&](GLECMA_Outcome * o) { return glecma_env_has_binding(a, e, n, o, nullptr); });
  EXPECT_EQ(r.c, GLECMA_THREW);
  EXPECT_EQ(f.threw(r), GLECMA_ERROR_TYPE);
  f.d.throw_mask = 0;
  r = f.run(Kind::Bool, [&](GLECMA_Outcome * o) { return glecma_env_has_binding(a, e, n, o, nullptr); });
  EXPECT_EQ(r.c, GLECMA_DONE);
}

TEST(Environments, TheGlobalRecordIsTheCompositeOfItsTwoRecords) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle g = new_object(a), self = new_object(a), e;
  ASSERT_EQ(glecma_env_new_global(a, g, self, &e, nullptr), GLECMA_OK);
  GLECMA_Handle orec, drec, th;
  ASSERT_EQ(glecma_env_global_object_record(a, e, &orec, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_env_global_declarative_record(a, e, &drec, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_env_global_this_value(a, e, &th, nullptr), GLECMA_OK);
  GLECMA_EnvKind k;
  ASSERT_TRUE(glecma_value_is_env(a, get(a, orec), &k));
  EXPECT_EQ(k, GLECMA_ENV_OBJECT);
  ASSERT_TRUE(glecma_value_is_env(a, get(a, drec), &k));
  EXPECT_EQ(k, GLECMA_ENV_DECLARATIVE);
  EXPECT_EQ(get(a, th), get(a, self));
  GLECMA_Handle bo;
  bool with = true;
  ASSERT_EQ(glecma_env_binding_object(a, e, &bo, &with, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, bo), get(a, g));
  EXPECT_FALSE(with);
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_this_binding(a, e, o, nullptr); }));
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_super_binding(a, e, o, nullptr); }));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * o) { return glecma_env_get_this_binding(a, e, o, nullptr); }), get(a, self));
  // Lexical bindings go to the declarative record; var and function bindings to the object.
  GLECMA_Handle lex = name_key(a, "lex"), v = name_key(a, "v"), fn = name_key(a, "fn");
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_create_mutable_binding(a, e, lex, false, o, nullptr); }));
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_initialize_binding(a, e, lex, num(a, 1), o, nullptr); }));
  bool has = false;
  ASSERT_EQ(glecma_env_has_lexical_declaration(a, e, lex, &has, nullptr), GLECMA_OK);
  EXPECT_TRUE(has);
  EXPECT_EQ(get_value(a, g, lex), GLECMA_UNDEFINED) << "a lexical binding is no property of the global object";
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Failure fail = GLECMA_FAILURE_INIT;
  EXPECT_EQ(f.err(Kind::Bool, [&](GLECMA_Outcome * oo) { return glecma_env_create_mutable_binding(a, e, lex, false, oo, nullptr); }),
      GLECMA_ERROR_TYPE) << "a second lexical declaration of the name";
  EXPECT_EQ(f.err(Kind::Bool, [&](GLECMA_Outcome * oo) { return glecma_env_create_immutable_binding(a, e, lex, true, oo, nullptr); }),
      GLECMA_ERROR_TYPE);
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_can_declare_global_var(a, e, v, oo, nullptr); }));
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_create_global_var_binding(a, e, v, false, oo, nullptr); }));
  EXPECT_EQ(get_value(a, g, v), GLECMA_UNDEFINED);
  Ans own = f.d.gop(g, v);
  EXPECT_TRUE(own.found) << "a var is an own property of the global object";
  EXPECT_TRUE(own.d.writable && own.d.enumerable && !own.d.configurable);
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_create_global_var_binding(a, e, v, true, oo, nullptr); }));
  EXPECT_FALSE(f.d.gop(g, v).d.configurable) << "a second var reuses the binding";
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_create_global_function_binding(a, e, fn, num(a, 3), true, oo, nullptr); }));
  EXPECT_EQ(get_value(a, g, fn), glecma_number_from_int32(3));
  EXPECT_TRUE(f.d.gop(g, fn).d.configurable);
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_get_binding_value(a, e, fn, false, oo, nullptr); }),
      glecma_number_from_int32(3));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_get_binding_value(a, e, lex, false, oo, nullptr); }),
      glecma_number_from_int32(1));
  // Restricted: a non-configurable property cannot be shadowed by a lexical declaration.
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_has_restricted_global_property(a, e, v, oo, nullptr); }));
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_has_restricted_global_property(a, e, fn, oo, nullptr); }));
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_has_restricted_global_property(a, e, name_key(a, "nothing"), oo, nullptr); }));
  // The lexical binding shadows a global property of the same name for reads and sets.
  ASSERT_TRUE(put(a, g, lex, 100));
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_get_binding_value(a, e, lex, false, oo, nullptr); }),
      glecma_number_from_int32(1));
  // A deleted global property is gone from HasBinding; a lexical one deletes by its flag.
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_delete_binding(a, e, fn, oo, nullptr); }));
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_has_binding(a, e, fn, oo, nullptr); }));
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_delete_binding(a, e, name_key(a, "never"), oo, nullptr); })) << "step 5: true for a name that is not there";
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_delete_binding(a, e, lex, oo, nullptr); })) << "made non-deletable";
  EXPECT_EQ(glecma_env_get_this_binding(a, num(a, 1), &o, &fail), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_env_can_declare_global_var(a, new_object(a), v, &o, &fail), GLECMA_ERR_INVALID);
  GLECMA_Handle objenv;
  ASSERT_EQ(glecma_env_new_object(a, g, true, GLECMA_NO_HANDLE, &objenv, nullptr), GLECMA_OK);
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_with_base_object(a, objenv, oo, nullptr); }), get(a, g))
      << "WithBaseObject of a with record";
  EXPECT_EQ(f.val([&](GLECMA_Outcome * oo) { return glecma_env_with_base_object(a, e, oo, nullptr); }), GLECMA_UNDEFINED);
  EXPECT_EQ(glecma_env_create_immutable_binding(a, objenv, v, true, &o, &fail), GLECMA_ERR_INVALID)
      << "never used for an object record";
}

TEST(Environments, TheWithRecordHonorsUnscopables) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle bo = new_object(a), u = new_object(a);
  GLECMA_Handle p = name_key(a, "p"), q = name_key(a, "q");
  ASSERT_TRUE(put(a, bo, p, 1));
  ASSERT_TRUE(put(a, bo, q, 2));
  ASSERT_TRUE(put(a, u, p, 1));
  ASSERT_TRUE(put(a, u, q, 0));
  ASSERT_TRUE(define(a, bo, unscopables_key(f), data_desc(u)));
  GLECMA_Handle with_env, plain_env;
  ASSERT_EQ(glecma_env_new_object(a, bo, true, GLECMA_NO_HANDLE, &with_env, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_env_new_object(a, bo, false, GLECMA_NO_HANDLE, &plain_env, nullptr), GLECMA_OK);
  EXPECT_FALSE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_binding(a, with_env, p, o, nullptr); })) << "blocked";
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_binding(a, with_env, q, o, nullptr); })) << "a falsy entry does not block";
  EXPECT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_binding(a, plain_env, p, o, nullptr); })) << "only a with record reads it";
  // An unscopables that is not an object blocks nothing.
  ASSERT_TRUE(put(a, bo, unscopables_key(f), 5));
}

/* ---- The environment_bindings default ------------------------------------------------------------ */

TEST(Environments, TheOptionsHaveTheirDocumentedDefaults) {
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_ENVIRONMENT_BINDINGS), UINT64_C(0x100000));
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_ENVIRONMENT_BINDINGS), UINT64_C(0x7FFFFF));
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_REALMS), "realms");
  EXPECT_EQ(glecma_option_default(GLECMA_OPTION_REALMS), UINT64_C(4096));
  EXPECT_EQ(glecma_option_max(GLECMA_OPTION_REALMS), UINT64_C(0x100000));
}

// ToBoolean of what @@unscopables holds (clause 9.1.1.2.1 step 6): every falsy kind lets the name be found, every other
// value blocks it.
TEST(Environments, AnUnscopablesEntryIsReadByToBoolean) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle bo = new_object(a), u = new_object(a), env;
  GLECMA_Handle p = name_key(a, "p");
  ASSERT_TRUE(put(a, bo, p, 1));
  ASSERT_TRUE(define(a, bo, unscopables_key(f), data_desc(u)));
  ASSERT_EQ(glecma_env_new_object(a, bo, true, GLECMA_NO_HANDLE, &env, nullptr), GLECMA_OK);
  GLECMA_Handle empty, text, zero, one;
  const uint32_t limb = 1;
  ASSERT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>(""), 0, &empty, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>("x"), 1, &text, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_bigint_from_limbs(a, false, &limb, 0, &zero, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_bigint_from_limbs(a, false, &limb, 1, &one, nullptr), GLECMA_OK);
  const struct {
    GLECMA_Handle value;
    bool found;
  } rows[] = {{empty, true}, {text, false}, {zero, true}, {one, false}, {hold(a, GLECMA_NULL), true}, {hold(a, GLECMA_UNDEFINED), true},
      {hold(a, GLECMA_FALSE), true}, {hold(a, GLECMA_TRUE), false}, {num(a, 0), true}, {num(a, -1), false}, {new_object(a), false}};
  for (const auto & row : rows) {
    ASSERT_TRUE(define(a, u, p, data_desc(row.value)));
    EXPECT_EQ(f.yes([&](GLECMA_Outcome * o) { return glecma_env_has_binding(a, env, p, o, nullptr); }), row.found)
        << static_cast<int>(&row - rows);
  }
  // An entry read from an object with its own behavior is asked of it, and answers alike.
  ASSERT_TRUE(define(a, u, p, data_desc(text)));
  ASSERT_TRUE(define(a, bo, unscopables_key(f), data_desc(f.d.new_exotic(u))));
  const Ans r = f.run(Kind::Bool, [&](GLECMA_Outcome * o) { return glecma_env_has_binding(a, env, p, o, nullptr); });
  EXPECT_EQ(r.c, GLECMA_DONE);
  EXPECT_FALSE(r.b);
}

// A global record's bindings by index are its declarative record's (clause 9.1.1.4), and InitializeBinding of a name it
// does not hold goes to the object record.
TEST(Environments, AGlobalRecordsSlotsAreItsLexicalBindings) {
  World w;
  Scope scope(w.agent);
  Fx f(w);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle g = new_object(a), e;
  ASSERT_EQ(glecma_env_new_global(a, g, g, &e, nullptr), GLECMA_OK);
  GLECMA_Handle m = name_key(a, "m"), c = name_key(a, "c"), n = name_key(a, "n"), v = name_key(a, "v");
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_create_mutable_binding(a, e, m, false, o, nullptr); }));
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_create_immutable_binding(a, e, c, true, o, nullptr); }));
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_create_immutable_binding(a, e, n, false, o, nullptr); }));
  EXPECT_EQ(glecma_env_binding_count(a, e), 3u);
  EXPECT_GE(glecma_env_table_capacity(a, e), 3u);
  auto set = [&](uint32_t slot, int value, bool strict) {
    return [&, slot, value, strict](GLECMA_Outcome * o) { return glecma_env_slot_set(a, e, slot, num(a, value), strict, o, nullptr); };
  };
  auto get_slot = [&](uint32_t slot) {
    return f.val([&](GLECMA_Outcome * o) { return glecma_env_slot_get(a, e, slot, o, nullptr); });
  };
  EXPECT_EQ(f.err(Kind::Bool, set(0, 1, false)), GLECMA_ERROR_REFERENCE) << "uninitialized";
  for (uint32_t slot = 0; slot < 3; slot++) {
    ASSERT_TRUE(f.yes([&](GLECMA_Outcome * o) { return glecma_env_slot_initialize(a, e, slot, num(a, 1), o, nullptr); }));
  }
  ASSERT_TRUE(f.yes(set(0, 9, true)));
  EXPECT_EQ(get_slot(0), glecma_number_from_int32(9));
  EXPECT_EQ(f.err(Kind::Bool, set(1, 2, false)), GLECMA_ERROR_TYPE) << "a strict constant throws from sloppy code";
  EXPECT_TRUE(f.yes(set(2, 2, false))) << "an assignment that sloppy code ignores";
  EXPECT_EQ(get_slot(2), glecma_number_from_int32(1));
  EXPECT_EQ(f.err(Kind::Bool, set(2, 2, true)), GLECMA_ERROR_TYPE);
  bool initialized = false;
  uint32_t flags = 0;
  EXPECT_TRUE(glecma_env_slot_info(a, e, 0, &initialized, &flags));
  EXPECT_TRUE(initialized);
  EXPECT_TRUE(flags & GLECMA_BINDING_MUTABLE);
  EXPECT_FALSE(glecma_env_slot_info(a, e, 3, &initialized, &flags));
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Failure fail = GLECMA_FAILURE_INIT;
  ASSERT_EQ(glecma_outcome_prepare(a, &o, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_env_slot_set(a, e, 3, num(a, 1), false, &o, &fail), GLECMA_ERR_INVALID);
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_create_global_var_binding(a, e, v, false, oo, nullptr); }));
  ASSERT_TRUE(f.yes([&](GLECMA_Outcome * oo) { return glecma_env_initialize_binding(a, e, v, num(a, 5), oo, nullptr); }));
  EXPECT_EQ(get_value(a, g, v), glecma_number_from_int32(5));
  EXPECT_EQ(glecma_env_binding_count(a, e), 3u) << "a var is a property, not a slot";
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
