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

// The realm (clause 9.3): a heap object with a kind (host-held, or
// collectable and held weakly by the agent), its intrinsics table, global
// object, global environment and unit-record table; the ordinal counter that
// never repeats; the `realms` option; the realm table's one root slot; and the
// intrinsics list that generates the enum.

#include "../agent_fixture.h"
#include "../driver.h"

#include "env/env.h"
#include "realm/realm.h"
#include "unit/records.h"

#include <set>
#include <string>
#include <vector>

using namespace glecma_test;

namespace {

GLECMA_Handle make(GLECMA_Agent * a, GLECMA_RealmKind kind, const GLECMA_FeatureSet * features = nullptr) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_realm_create(a, kind, features, &h, &f), GLECMA_OK) << (f.reason ? f.reason : "");
  return h;
}

GLECMA_FeatureSet with_feature(const char * name) {
  GLECMA_FeatureSet s = GLECMA_FEATURE_SET_INIT;
  EXPECT_EQ(glecma_feature_set_add(&s, name), GLECMA_OK);
  return s;
}

// How many realms the heap-heavy tests make: the full count, and fewer under
// a collection at every allocation, where each creation costs a full mark.
int realm_count(int full) {
  return tortured() ? 24 : full;
}

}  // namespace

/* ---- The intrinsics list --------------------------------------------------------------------- */

TEST(Intrinsics, TheEnumIsTheListAndEveryRowIsNamed) {
  std::set<std::string> names;
  int populated = 0;
  for (int i = 0; i < GLECMA_INTRINSIC_COUNT; i++) {
    auto which = static_cast<GLECMA_Intrinsic>(i);
    const char * n = glecma_intrinsic_name(which);
    ASSERT_NE(n, nullptr) << i;
    EXPECT_EQ(n[0], '%') << n;
    EXPECT_TRUE(names.insert(n).second) << n << " twice";
    if (glecma_intrinsic_filled_by(which) == nullptr) {
      populated++;
    } else if (which == GLECMA_INTRINSIC_FOR_IN_ITERATOR_PROTOTYPE) {
      EXPECT_STREQ(glecma_intrinsic_filled_by(which), "never") << "no program can reach the object";
    } else {
      EXPECT_EQ(std::string(glecma_intrinsic_filled_by(which)).substr(0, 3), "M4 ") << n << " is pending for M4";
    }
  }
  EXPECT_EQ(names.size(), static_cast<size_t>(GLECMA_INTRINSIC_COUNT));
  EXPECT_EQ(populated, 117) << "what realm creation populates";
  EXPECT_EQ(glecma_intrinsic_name(GLECMA_INTRINSIC_COUNT), nullptr);
  EXPECT_STREQ(glecma_intrinsic_name(GLECMA_INTRINSIC_OBJECT_PROTOTYPE), "%Object.prototype%");
  EXPECT_STREQ(glecma_intrinsic_feature(GLECMA_INTRINSIC_INTRINSICS_TEST_ONLY), "intrinsics-test-only");
  EXPECT_EQ(glecma_intrinsic_feature(GLECMA_INTRINSIC_OBJECT_PROTOTYPE), nullptr);
  EXPECT_EQ(glecma_intrinsic_filled_by(GLECMA_INTRINSIC_ASYNC_FUNCTION_PROTOTYPE), nullptr);
  EXPECT_EQ(glecma_intrinsic_filled_by(GLECMA_INTRINSIC_ASYNC_FUNCTION), nullptr);
  EXPECT_NE(glecma_intrinsic_filled_by(GLECMA_INTRINSIC_DATE), nullptr) << "the constructor is of a later story";
  EXPECT_EQ(glecma_intrinsic_filled_by(GLECMA_INTRINSIC_REG_EXP), nullptr);
}

/* ---- Creation ---------------------------------------------------------------------------------- */

TEST(Realms, BothKindsAreBuiltWithTheirPartsAndDistinctOrdinals) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  EXPECT_EQ(glecma_realm_live_count(a), 0u);
  GLECMA_Handle held = make(a, GLECMA_REALM_HOST_HELD), weak = make(a, GLECMA_REALM_COLLECTABLE);
  EXPECT_TRUE(glecma_value_is_realm(a, get(a, held)));
  EXPECT_FALSE(glecma_value_is_realm(a, get(a, new_object(a))));
  EXPECT_EQ(glecma_realm_kind(a, held), GLECMA_REALM_HOST_HELD);
  EXPECT_EQ(glecma_realm_kind(a, weak), GLECMA_REALM_COLLECTABLE);
  EXPECT_EQ(glecma_realm_ordinal(a, held), 1u);
  EXPECT_EQ(glecma_realm_ordinal(a, weak), 2u);
  EXPECT_EQ(glecma_realm_live_count(a), 2u);
  EXPECT_EQ(glecma_realm_held_count(a), 1u);
  EXPECT_EQ(grheap_type_of(w.heap, glecma_value_cell(get(a, held))), glecma_realm_type());
  for (GLECMA_Handle r : {held, weak}) {
    GLECMA_Handle g, e, units, cell;
    ASSERT_EQ(glecma_realm_global_object(a, r, &g, nullptr), GLECMA_OK);
    EXPECT_TRUE(glecma_value_is_object(get(a, g)));
    ASSERT_EQ(glecma_realm_global_env(a, r, &e, nullptr), GLECMA_OK);
    GLECMA_EnvKind k;
    ASSERT_TRUE(glecma_value_is_env(a, get(a, e), &k));
    EXPECT_EQ(k, GLECMA_ENV_GLOBAL);
    GLECMA_Handle bo;
    ASSERT_EQ(glecma_env_binding_object(a, e, &bo, nullptr, nullptr), GLECMA_OK);
    EXPECT_EQ(get(a, bo), get(a, g)) << "the global environment's object record is the global object";
    GLECMA_Handle th;
    ASSERT_EQ(glecma_env_global_this_value(a, e, &th, nullptr), GLECMA_OK);
    EXPECT_EQ(get(a, th), get(a, g));
    ASSERT_EQ(glecma_realm_units(a, r, &units, nullptr), GLECMA_OK);
    EXPECT_EQ(grheap_type_of(w.heap, glecma_value_cell(get(a, units))), glecma_unit_table_type());
    EXPECT_EQ(glecma_unit_table_count(a, units), 0u) << "M3 s2 fills it";
    ASSERT_EQ(glecma_realm_no_indexed_cell(a, r, &cell, nullptr), GLECMA_OK);
    EXPECT_TRUE(glecma_cell_value_valid(a, get(a, cell)));
    EXPECT_EQ(glecma_cell_value_kind(a, get(a, cell)), GLECMA_CELL_NO_INDEXED_PROTOTYPE);
    EXPECT_EQ(glecma_realm_ordinal(a, r) != 0, true);
  }
  // The two realms share nothing they own.
  GLECMA_Handle g1, g2, p1, p2;
  ASSERT_EQ(glecma_realm_global_object(a, held, &g1, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_global_object(a, weak, &g2, nullptr), GLECMA_OK);
  EXPECT_NE(get(a, g1), get(a, g2));
  bool populated = false;
  ASSERT_EQ(glecma_realm_intrinsic(a, held, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &p1, &populated, nullptr), GLECMA_OK);
  EXPECT_TRUE(populated);
  ASSERT_EQ(glecma_realm_intrinsic(a, weak, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &p2, &populated, nullptr), GLECMA_OK);
  EXPECT_NE(get(a, p1), get(a, p2));
  // The host-defined word is the host's.
  GLECMA_Handle hd;
  ASSERT_EQ(glecma_realm_host_defined(a, held, &hd, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, hd), GLECMA_UNDEFINED);
  ASSERT_EQ(glecma_realm_set_host_defined(a, held, num(a, 42), nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_host_defined(a, held, &hd, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, hd), glecma_number_from_int32(42));
  // Refusals: not a realm, no open scope's output.
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, nullptr, &f), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_realm_create(a, static_cast<GLECMA_RealmKind>(7), nullptr, &hd, &f), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_realm_drop(a, g1, &f), GLECMA_ERR_INVALID) << "not a realm";
  EXPECT_EQ(glecma_realm_drop(a, weak, &f), GLECMA_ERR_INVALID) << "not host-held";
  EXPECT_EQ(glecma_realm_ordinals_drawn(a), 2u) << "a refusal draws nothing";
}

TEST(Realms, TheIntrinsicsTableHoldsWhatTheListSaysAndNothingElse) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle r = make(a, GLECMA_REALM_HOST_HELD);
  GLECMA_Handle objproto;
  bool pop = false;
  ASSERT_EQ(glecma_realm_intrinsic(a, r, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &objproto, &pop, nullptr), GLECMA_OK);
  for (int i = 0; i < GLECMA_INTRINSIC_COUNT; i++) {
    Scope each(a);
    auto which = static_cast<GLECMA_Intrinsic>(i);
    GLECMA_Handle h;
    ASSERT_EQ(glecma_realm_intrinsic(a, r, which, &h, &pop, nullptr), GLECMA_OK) << glecma_intrinsic_name(which);
    bool expected = glecma_intrinsic_filled_by(which) == nullptr && glecma_intrinsic_feature(which) == nullptr;
    EXPECT_EQ(pop, expected) << glecma_intrinsic_name(which);
    EXPECT_EQ(glecma_value_is_object(get(a, h)), expected) << glecma_intrinsic_name(which);
    if (!expected) {
      EXPECT_EQ(get(a, h), GLECMA_UNDEFINED) << glecma_intrinsic_name(which);
    }
  }
  // The populated ones are what the object model needs: %Object.prototype% has a
  // null prototype; %Function.prototype% and each error prototype have the
  // right ones; each native error prototype's own prototype is %Error.prototype%.
  GLECMA_Handle proto, errproto, fnproto;
  ASSERT_EQ(glecma_object_get_prototype(a, objproto, &proto, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, proto), GLECMA_NULL);
  ASSERT_EQ(glecma_realm_intrinsic(a, r, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &fnproto, &pop, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_object_get_prototype(a, fnproto, &proto, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, proto), get(a, objproto));
  ASSERT_EQ(glecma_realm_intrinsic(a, r, GLECMA_INTRINSIC_ERROR_PROTOTYPE, &errproto, &pop, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_object_get_prototype(a, errproto, &proto, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, proto), get(a, objproto));
  const GLECMA_Intrinsic natives[] = {GLECMA_INTRINSIC_EVAL_ERROR_PROTOTYPE, GLECMA_INTRINSIC_RANGE_ERROR_PROTOTYPE,
      GLECMA_INTRINSIC_REFERENCE_ERROR_PROTOTYPE, GLECMA_INTRINSIC_SYNTAX_ERROR_PROTOTYPE,
      GLECMA_INTRINSIC_TYPE_ERROR_PROTOTYPE, GLECMA_INTRINSIC_URI_ERROR_PROTOTYPE};
  for (GLECMA_Intrinsic n : natives) {
    GLECMA_Handle p;
    ASSERT_EQ(glecma_realm_intrinsic(a, r, n, &p, &pop, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_object_get_prototype(a, p, &proto, nullptr), GLECMA_OK);
    EXPECT_EQ(get(a, proto), get(a, errproto)) << glecma_intrinsic_name(n);
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Handle h;
  EXPECT_EQ(glecma_realm_intrinsic(a, r, GLECMA_INTRINSIC_COUNT, &h, &pop, &f), GLECMA_ERR_INVALID);
}

TEST(Realms, AConditionedRowIsInstalledOnlyWhenTheRealmsFeatureSetHasIt) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_FeatureSet on = with_feature("intrinsics-test-only"), other = with_feature("something-else");
  GLECMA_Handle with = make(a, GLECMA_REALM_HOST_HELD, &on), without = make(a, GLECMA_REALM_HOST_HELD, &other),
                none = make(a, GLECMA_REALM_HOST_HELD);
  EXPECT_TRUE(glecma_realm_has_feature(a, with, "intrinsics-test-only"));
  EXPECT_FALSE(glecma_realm_has_feature(a, without, "intrinsics-test-only"));
  EXPECT_TRUE(glecma_realm_has_feature(a, without, "something-else"));
  EXPECT_FALSE(glecma_realm_has_feature(a, none, "something-else"));
  bool pop = true;
  GLECMA_Handle h;
  ASSERT_EQ(glecma_realm_intrinsic(a, with, GLECMA_INTRINSIC_INTRINSICS_TEST_ONLY, &h, &pop, nullptr), GLECMA_OK);
  EXPECT_TRUE(pop);
  EXPECT_TRUE(glecma_value_is_object(get(a, h)));
  for (GLECMA_Handle r : {without, none}) {
    ASSERT_EQ(glecma_realm_intrinsic(a, r, GLECMA_INTRINSIC_INTRINSICS_TEST_ONLY, &h, &pop, nullptr), GLECMA_OK);
    EXPECT_FALSE(pop);
    EXPECT_EQ(get(a, h), GLECMA_UNDEFINED);
  }
  // A realm keeps its own copy of the set: the caller's may change afterwards.
  on.count = 0;
  EXPECT_TRUE(glecma_realm_has_feature(a, with, "intrinsics-test-only"));
}

// The realm options for extensions: every extension is on in a realm made without options, a realm made with an
// extension off has it off and the others on, and each realm keeps its own.
TEST(Realms, AnExtensionIsOnUnlessTheRealmsOptionsTurnItOff) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  ASSERT_GE(static_cast<int>(GLECMA_EXTENSION_COUNT), 2);
  for (unsigned i = 0; i < GLECMA_EXTENSION_COUNT; i++) {
    EXPECT_NE(glecma_extension_name(static_cast<GLECMA_Extension>(i)), nullptr);
  }
  EXPECT_EQ(glecma_extension_name(GLECMA_EXTENSION_COUNT), nullptr);
  GLECMA_Handle plain = make(a, GLECMA_REALM_HOST_HELD);
  for (unsigned i = 0; i < GLECMA_EXTENSION_COUNT; i++) {
    EXPECT_TRUE(glecma_realm_extension_enabled(a, plain, static_cast<GLECMA_Extension>(i))) << i;
  }
  for (unsigned off = 0; off < GLECMA_EXTENSION_COUNT; off++) {
    GLECMA_RealmOptions o = GLECMA_REALM_OPTIONS_INIT;
    o.extensions_off = 1u << off;
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_realm_create_with(a, GLECMA_REALM_HOST_HELD, nullptr, &o, &h, nullptr), GLECMA_OK);
    for (unsigned i = 0; i < GLECMA_EXTENSION_COUNT; i++) {
      EXPECT_EQ(glecma_realm_extension_enabled(a, h, static_cast<GLECMA_Extension>(i)), i != off) << off << " " << i;
    }
  }
  EXPECT_TRUE(glecma_realm_extension_enabled(a, plain, GLECMA_EXTENSION_STACK)) << "a realm keeps its own options";
  EXPECT_FALSE(glecma_realm_extension_enabled(a, plain, GLECMA_EXTENSION_COUNT));
  // A record of the wrong size, or one naming an extension the build lacks, is refused with nothing created.
  const uint64_t drawn = glecma_realm_ordinals_drawn(a);
  GLECMA_RealmOptions wrong = GLECMA_REALM_OPTIONS_INIT, beyond = GLECMA_REALM_OPTIONS_INIT;
  wrong.size = 4;
  beyond.extensions_off = 1u << GLECMA_EXTENSION_COUNT;
  GLECMA_Handle none = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_realm_create_with(a, GLECMA_REALM_HOST_HELD, nullptr, &wrong, &none, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_realm_create_with(a, GLECMA_REALM_HOST_HELD, nullptr, &beyond, &none, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_realm_ordinals_drawn(a), drawn);
}

/* ---- The NO_INDEXED_PROTOTYPE cell --------------------------------------------------------------- */

TEST(Realms, TheNoIndexedCellIsBoundToEachRealmsObjectPrototype) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle r1 = make(a, GLECMA_REALM_HOST_HELD), r2 = make(a, GLECMA_REALM_HOST_HELD);
  GLECMA_Handle c1, c2, o1, o2;
  ASSERT_EQ(glecma_realm_no_indexed_cell(a, r1, &c1, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_no_indexed_cell(a, r2, &c2, nullptr), GLECMA_OK);
  EXPECT_NE(get(a, c1), get(a, c2));
  bool pop;
  ASSERT_EQ(glecma_realm_intrinsic(a, r1, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &o1, &pop, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_intrinsic(a, r2, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &o2, &pop, nullptr), GLECMA_OK);
  // A named property is no indexed one.
  ASSERT_TRUE(put(a, o1, name_key(a, "named"), 1));
  EXPECT_TRUE(glecma_cell_value_valid(a, get(a, c1)));
  uint64_t before = glecma_cell_store_count(GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED);
  ASSERT_TRUE(put(a, o1, index_key(a, 3), 1));
  EXPECT_FALSE(glecma_cell_value_valid(a, get(a, c1))) << "an element on the realm's Object.prototype";
  EXPECT_TRUE(glecma_cell_value_valid(a, get(a, c2))) << "the other realm's cell is its own";
  EXPECT_EQ(glecma_cell_store_count(GLECMA_CELL_STORE_NO_INDEXED_PROTOTYPE_ELEMENT_DEFINED) - before, 1u);
  // An element on the global object, which is no prototype named by the cell, changes nothing.
  GLECMA_Handle g2;
  ASSERT_EQ(glecma_realm_global_object(a, r2, &g2, nullptr), GLECMA_OK);
  ASSERT_TRUE(put(a, g2, index_key(a, 1), 1));
  EXPECT_TRUE(glecma_cell_value_valid(a, get(a, c2)));
  ASSERT_TRUE(put(a, o2, index_key(a, 0), 1));
  EXPECT_FALSE(glecma_cell_value_valid(a, get(a, c2)));
}

/* ---- The current realm and the errors -------------------------------------------------------------- */

TEST(Realms, AnErrorTakesItsPrototypeFromTheCurrentRealm) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle none;
  ASSERT_EQ(glecma_realm_error_prototype(a, GLECMA_ERROR_TYPE, &none, nullptr), GLECMA_OK);
  EXPECT_EQ(none, GLECMA_NO_HANDLE) << "no current realm, no prototype";
  GLECMA_Handle bare;
  ASSERT_EQ(glecma_error_new(a, GLECMA_ERROR_TYPE, "x", &bare, nullptr), GLECMA_OK) << "an error with no realm still exists";
  GLECMA_Handle r1 = make(a, GLECMA_REALM_HOST_HELD), r2 = make(a, GLECMA_REALM_HOST_HELD);
  GLECMA_Handle cur;
  ASSERT_EQ(glecma_realm_current(a, &cur, nullptr), GLECMA_OK);
  EXPECT_EQ(cur, GLECMA_NO_HANDLE);
  const struct { GLECMA_ErrorKind kind; GLECMA_Intrinsic proto; } rows[] = {
      {GLECMA_ERROR_PLAIN, GLECMA_INTRINSIC_ERROR_PROTOTYPE}, {GLECMA_ERROR_EVAL, GLECMA_INTRINSIC_EVAL_ERROR_PROTOTYPE},
      {GLECMA_ERROR_RANGE, GLECMA_INTRINSIC_RANGE_ERROR_PROTOTYPE},
      {GLECMA_ERROR_REFERENCE, GLECMA_INTRINSIC_REFERENCE_ERROR_PROTOTYPE},
      {GLECMA_ERROR_SYNTAX, GLECMA_INTRINSIC_SYNTAX_ERROR_PROTOTYPE}, {GLECMA_ERROR_TYPE, GLECMA_INTRINSIC_TYPE_ERROR_PROTOTYPE},
      {GLECMA_ERROR_URI, GLECMA_INTRINSIC_URI_ERROR_PROTOTYPE}};
  for (GLECMA_Handle r : {r1, r2}) {
    ASSERT_EQ(glecma_realm_set_current(a, r, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_realm_current(a, &cur, nullptr), GLECMA_OK);
    EXPECT_EQ(get(a, cur), get(a, r));
    for (const auto & row : rows) {
      Scope each(a);
      GLECMA_Handle e, p, want;
      bool pop;
      ASSERT_EQ(glecma_error_new(a, row.kind, "m", &e, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_object_get_prototype(a, e, &p, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_realm_intrinsic(a, r, row.proto, &want, &pop, nullptr), GLECMA_OK);
      EXPECT_EQ(get(a, p), get(a, want)) << "kind " << row.kind;
      GLECMA_Handle viaq;
      ASSERT_EQ(glecma_realm_error_prototype(a, row.kind, &viaq, nullptr), GLECMA_OK);
      EXPECT_EQ(get(a, viaq), get(a, want));
      GLECMA_ErrorKind k;
      EXPECT_TRUE(glecma_error_kind(a, get(a, e), &k));
      EXPECT_EQ(k, row.kind);
    }
  }
  // The current realm is held by the table: it survives with no other reference.
  GLECMA_Handle dropped = make(a, GLECMA_REALM_HOST_HELD);
  ASSERT_EQ(glecma_realm_set_current(a, dropped, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_drop(a, dropped, nullptr), GLECMA_OK);
  collect(w);
  ASSERT_EQ(glecma_realm_current(a, &cur, nullptr), GLECMA_OK);
  ASSERT_NE(cur, GLECMA_NO_HANDLE);
  EXPECT_TRUE(glecma_value_is_realm(a, get(a, cur)));
  ASSERT_EQ(glecma_realm_set_current(a, GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_current(a, &cur, nullptr), GLECMA_OK);
  EXPECT_EQ(cur, GLECMA_NO_HANDLE);
}

/* ---- Ordinals and the cap ------------------------------------------------------------------------------ */

TEST(Realms, NoOrdinalIsRepeatedAcrossCreateDropCreate) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  std::set<uint64_t> seen;
  uint64_t last = 0;
  for (int round = 0; round < 6; round++) {
    uint64_t kept = 0;
    {
      Scope s(a);
      for (int i = 0; i < 3; i++) {
        GLECMA_Handle r = make(a, i == 2 ? GLECMA_REALM_COLLECTABLE : GLECMA_REALM_HOST_HELD);
        uint64_t ord = glecma_realm_ordinal(a, r);
        EXPECT_TRUE(seen.insert(ord).second) << "ordinal " << ord << " repeated";
        EXPECT_GT(ord, last);
        last = ord;
        if (i == 0) {
          kept = ord;
          ASSERT_EQ(glecma_realm_drop(a, r, nullptr), GLECMA_OK);
        }
      }
    }
    collect(w);
    EXPECT_EQ(glecma_realm_held_count(a), static_cast<uint32_t>(round) + 1u) << "one host-held realm is left each round";
    EXPECT_EQ(glecma_realm_live_count(a), static_cast<uint32_t>(round) + 1u);
    (void)kept;
  }
  EXPECT_EQ(glecma_realm_ordinals_drawn(a), 18u);
  EXPECT_EQ(*seen.rbegin(), 18u);
}

TEST(Realms, TheRealmsOptionCapsLiveRealmsNotOrdinals) {
  EXPECT_GE(glecma_option_default(GLECMA_OPTION_REALMS), 1000u) << "the default allows a thousand live realms";
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * opts) {
    ASSERT_EQ(glecma_options_set(opts, GLECMA_OPTION_REALMS, glecma_option_max(GLECMA_OPTION_REALMS) + 1), GLECMA_ERR_INVALID);
    ASSERT_EQ(glecma_options_set(opts, GLECMA_OPTION_REALMS, 3), GLECMA_OK);
  };
  World w(c);
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Handle over;
  {
    Scope s(a);
    make(a, GLECMA_REALM_HOST_HELD);
    make(a, GLECMA_REALM_COLLECTABLE);
    make(a, GLECMA_REALM_HOST_HELD);
    uint64_t drawn = glecma_realm_ordinals_drawn(a);
    EXPECT_EQ(drawn, 3u);
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &over, &f), GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "realms");
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_COLLECTABLE, nullptr, &over, &f), GLECMA_ERR_LIMIT)
        << "a collectable realm counts too";
    EXPECT_EQ(glecma_realm_ordinals_drawn(a), drawn) << "a refusal draws no ordinal";
    EXPECT_EQ(glecma_realm_live_count(a), 3u);
  }
  // The collectable one is collected: a place is free, and the ordinal is new.
  collect(w);
  EXPECT_EQ(glecma_realm_live_count(a), 2u);
  uint64_t fourth;
  {
    Scope s(a);
    GLECMA_Handle d = make(a, GLECMA_REALM_HOST_HELD);
    fourth = glecma_realm_ordinal(a, d);
    EXPECT_EQ(fourth, 4u) << "the ordinal 2 of the collected realm is not reused";
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &over, &f), GLECMA_ERR_LIMIT);
    // Dropping a host-held realm and collecting it frees its place too.
    ASSERT_EQ(glecma_realm_drop(a, d, nullptr), GLECMA_OK);
  }
  collect(w);
  EXPECT_EQ(glecma_realm_live_count(a), 2u);
  {
    Scope s(a);
    GLECMA_Handle e = make(a, GLECMA_REALM_COLLECTABLE);
    EXPECT_EQ(glecma_realm_ordinal(a, e), 5u);
  }
}

// What a realm's seed will be drawn by (draw 1 + ordinal of the context's
// seed): under one master seed the agent's hash seed (draw 0) and each realm's
// draw are the same in every run, each realm's differs from the hash seed and
// from every other's, a collected realm's draw is not handed out again, and a
// host's hash seed replaces draw 0 alone.
TEST(Realms, TheOrdinalTiesEachRealmToADrawOfItsOwnBesideTheHashSeed) {
  auto draws = [](uint64_t master, const uint64_t * host_seed, uint64_t * out_hash) {
    WorldConfig c;
    c.master_seeded = true;
    c.master_seed = master;
    if (host_seed != nullptr) {
      uint64_t h = *host_seed;
      c.engine_options = [h](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set_hash_seed(o, h), GLECMA_OK); };
    }
    World w(c);
    Scope scope(w.agent);
    GLECMA_Agent * a = w.agent;
    *out_hash = glecma_agent_hash_seed(a);
    if (host_seed == nullptr) {
      EXPECT_EQ(*out_hash, grcore_context_seed_draw(w.ctx, 0));
    }
    std::vector<uint64_t> out;
    for (int i = 0; i < 4; i++) {
      GLECMA_Handle r = make(a, i == 1 ? GLECMA_REALM_COLLECTABLE : GLECMA_REALM_HOST_HELD);
      uint64_t ordinal = glecma_realm_ordinal(a, r);
      EXPECT_EQ(ordinal, static_cast<uint64_t>(i) + 1u) << "creation order alone decides it";
      out.push_back(grcore_context_seed_draw(w.ctx, 1u + ordinal));
    }
    return out;
  };
  uint64_t hash = 0, again = 0, other_hash = 0, hosted = 0;
  std::vector<uint64_t> first = draws(11, nullptr, &hash);
  std::vector<uint64_t> second = draws(11, nullptr, &again);
  std::vector<uint64_t> third = draws(12, nullptr, &other_hash);
  const uint64_t host = 0x5eed;
  std::vector<uint64_t> overridden = draws(11, &host, &hosted);
  EXPECT_EQ(hash, again);
  EXPECT_EQ(first, second) << "a supplied master seed reproduces every realm's draw";
  EXPECT_NE(hash, other_hash);
  EXPECT_NE(first, third);
  EXPECT_EQ(hosted, host);
  EXPECT_EQ(overridden, first) << "the host's hash seed changes no realm's draw";
  std::set<uint64_t> distinct(first.begin(), first.end());
  distinct.insert(hash);
  EXPECT_EQ(distinct.size(), 5u);
}

TEST(Realms, TheOrdinalCounterEndsWithALimitNamingIt) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  make(a, GLECMA_REALM_HOST_HELD);
  EXPECT_EQ(glecma_realm_ordinals_set(a, 0), GLECMA_ERR_INVALID) << "the counter only rises";
  // UINT64_MAX is no ordinal: draw 1 + it would be draw 0, the hash seed's.
  EXPECT_EQ(glecma_realm_ordinals_set(a, UINT64_MAX), GLECMA_ERR_INVALID);
  ASSERT_EQ(glecma_realm_ordinals_set(a, UINT64_MAX - 2u), GLECMA_OK);
  GLECMA_Handle last = make(a, GLECMA_REALM_HOST_HELD);
  EXPECT_EQ(glecma_realm_ordinal(a, last), UINT64_MAX - 1u);
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Handle over;
  uint32_t live = glecma_realm_live_count(a);
  EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &over, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "realm_ordinals");
  EXPECT_EQ(glecma_realm_ordinals_drawn(a), UINT64_MAX - 1u);
  EXPECT_EQ(glecma_realm_live_count(a), live);
}

/* ---- Rooting and collection -------------------------------------------------------------------------------- */

TEST(Realms, TheReportedRootSetIsTheSameWithOneRealmAndWithAThousand) {
  uint64_t slots_one = 0, slots_many = 0, handles = 0;
  {
    World w;
    Scope scope(w.agent);
    make(w.agent, GLECMA_REALM_HOST_HELD);
    collect(w);
    glecma_agent_root_counts(w.agent, &slots_one, &handles);
  }
  {
    World w;
    {
      Scope scope(w.agent);
      for (int i = 0; i < realm_count(1000); i++) {
        Scope each(w.agent);
        make(w.agent, i % 2 == 0 ? GLECMA_REALM_HOST_HELD : GLECMA_REALM_COLLECTABLE);
      }
    }
    EXPECT_GE(glecma_realm_held_count(w.agent), static_cast<uint32_t>(realm_count(1000) / 2));
    collect(w);
    glecma_agent_root_counts(w.agent, &slots_many, &handles);
    EXPECT_EQ(handles, 0u);
  }
  EXPECT_EQ(slots_one, 11u);
  EXPECT_EQ(slots_many, slots_one) << "no root slot is added by realms";
  EXPECT_EQ(static_cast<int>(GLECMA_ROOT_COUNT), 11);
}

TEST(Realms, ACollectableRealmItsIntrinsicsAndItsUnitTableAreCollected) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  // One round first, so what the agent keeps for good (atoms' table, shapes) exists.
  for (int round = 0; round < 3; round++) {
    {
      Scope s(a);
      GLECMA_Handle r = make(a, GLECMA_REALM_COLLECTABLE);
      GLECMA_Handle g;
      ASSERT_EQ(glecma_realm_global_object(a, r, &g, nullptr), GLECMA_OK);
      ASSERT_TRUE(put(a, g, name_key(a, "x"), 1));
      EXPECT_EQ(glecma_realm_live_count(a), 1u);
    }
    collect(w);
    collect(w);
    EXPECT_EQ(glecma_realm_live_count(a), 0u) << "round " << round;
  }
  GRHEAP_Stats base = w.stats();
  for (int round = 0; round < 4; round++) {
    {
      Scope s(a);
      GLECMA_Handle r = make(a, GLECMA_REALM_COLLECTABLE);
      GLECMA_Handle g;
      ASSERT_EQ(glecma_realm_global_object(a, r, &g, nullptr), GLECMA_OK);
      ASSERT_TRUE(put(a, g, name_key(a, "x"), 1));
      EXPECT_GT(w.stats().live_objects, base.live_objects) << "a realm has many objects";
      collect(w);
      EXPECT_EQ(glecma_realm_live_count(a), 1u) << "a handle holds it";
    }
    collect(w);
    collect(w);
    EXPECT_EQ(glecma_realm_live_count(a), 0u);
    EXPECT_EQ(w.stats().live_objects, base.live_objects) << "its intrinsics, global object, environment, units and cell went with it";
  }
}

TEST(Realms, AHostHeldRealmIsKeptUntilTheHostDropsItAndThenIsCollected) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  auto round = [&]() {
    Scope s(a);
    GLECMA_Handle r = make(a, GLECMA_REALM_HOST_HELD);
    EXPECT_EQ(glecma_realm_held_count(a), 2u);
    ASSERT_EQ(glecma_realm_drop(a, r, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_kind(a, r), GLECMA_REALM_COLLECTABLE) << "dropped, it is held weakly";
    EXPECT_EQ(glecma_realm_held_count(a), 1u);
  };
  GRHEAP_Stats empty = w.stats();
  {
    Scope s(a);
    make(a, GLECMA_REALM_HOST_HELD);  // the one that stays
  }
  for (int i = 0; i < 3; i++) {
    collect(w);
  }
  EXPECT_EQ(glecma_realm_live_count(a), 1u) << "nothing but the table names it";
  EXPECT_EQ(glecma_realm_held_count(a), 1u);
  GRHEAP_Stats one = w.stats();
  EXPECT_GT(one.live_objects, empty.live_objects);
  for (int i = 0; i < 3; i++) {  // the first round makes what the agent keeps for good
    round();
    collect(w);
    collect(w);
    EXPECT_EQ(glecma_realm_live_count(a), 1u) << "the dropped one is collected, the held one is not";
    EXPECT_EQ(glecma_realm_held_count(a), 1u);
  }
  GRHEAP_Stats base = w.stats();
  round();
  collect(w);
  collect(w);
  EXPECT_EQ(w.stats().live_objects, base.live_objects) << "a dropped realm leaves nothing behind";
  // Dropping twice, or a realm the table does not hold, is refused.
  Scope s(a);
  GLECMA_Handle r = make(a, GLECMA_REALM_HOST_HELD);
  ASSERT_EQ(glecma_realm_drop(a, r, nullptr), GLECMA_OK);
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_realm_drop(a, r, &f), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_realm_kind(a, r), GLECMA_REALM_COLLECTABLE);
}

TEST(Realms, TheWeakPartOfTheTableClearsWhatIsCollectedAndKeepsWhatIsHeld) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  const int n = realm_count(100);
  // Keep every third realm alive from a slot array in a root slot.
  GLECMA_Handle keep;
  ASSERT_EQ(glecma_slots_new(a, static_cast<uint32_t>(n), &keep, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_agent_set_root(a, GLECMA_ROOT_JOB_QUEUE, get(a, keep)), GLECMA_OK);
  int kept = 0;
  for (int i = 0; i < n; i++) {
    Scope s(a);
    GLECMA_Handle r = make(a, GLECMA_REALM_COLLECTABLE);
    if (i % 3 == 0) {
      GLECMA_Handle table = hold(a, glecma_agent_root(a, GLECMA_ROOT_JOB_QUEUE));
      ASSERT_EQ(glecma_slots_set(a, table, static_cast<uint32_t>(kept++), get(a, r)), GLECMA_OK);
    }
  }
  collect(w);
  collect(w);
  EXPECT_EQ(glecma_realm_live_count(a), static_cast<uint32_t>(kept));
  // The table goes on working after clearing: more realms fit, in the freed places.
  for (int i = 0; i < 10; i++) {
    Scope s(a);
    make(a, GLECMA_REALM_COLLECTABLE);
  }
  if (tortured()) {  // a collection at every allocation takes the unreferenced ones as they are made
    EXPECT_GE(glecma_realm_live_count(a), static_cast<uint32_t>(kept));
    EXPECT_LE(glecma_realm_live_count(a), static_cast<uint32_t>(kept) + 10u);
  } else {
    EXPECT_EQ(glecma_realm_live_count(a), static_cast<uint32_t>(kept) + 10u);
  }
  collect(w);
  collect(w);
  EXPECT_EQ(glecma_realm_live_count(a), static_cast<uint32_t>(kept));
  // The kept ones are still realms with their own ordinals, in creation order.
  GLECMA_Handle table = hold(a, glecma_agent_root(a, GLECMA_ROOT_JOB_QUEUE));
  uint64_t last = 0;
  for (int i = 0; i < kept; i++) {
    GLECMA_Value v;
    ASSERT_EQ(glecma_slots_get(a, table, static_cast<uint32_t>(i), &v), GLECMA_OK);
    ASSERT_TRUE(glecma_value_is_realm(a, v));
    GLECMA_Handle h = hold(a, v);
    EXPECT_GT(glecma_realm_ordinal(a, h), last);
    last = glecma_realm_ordinal(a, h);
  }
  ASSERT_EQ(glecma_agent_set_root(a, GLECMA_ROOT_JOB_QUEUE, GLECMA_UNDEFINED), GLECMA_OK);
}

/* ---- What two realms share --------------------------------------------------------------------------------- */

TEST(Realms, TwoRealmsOfOneAgentShareAtomsAndRegisteredSymbolsByContent) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle r1 = make(a, GLECMA_REALM_HOST_HELD), r2 = make(a, GLECMA_REALM_HOST_HELD);
  GLECMA_Handle g1, g2;
  ASSERT_EQ(glecma_realm_global_object(a, r1, &g1, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_global_object(a, r2, &g2, nullptr), GLECMA_OK);
  // The same name makes the same atom whichever realm asks, and a property of
  // each is found by it.
  GLECMA_Handle k1 = name_key(a, "shared"), k2 = name_key(a, "shared");
  EXPECT_EQ(get(a, k1), get(a, k2));
  ASSERT_TRUE(put(a, g1, k1, 1));
  ASSERT_TRUE(put(a, g2, k2, 2));
  EXPECT_EQ(get_value(a, g1, k2), glecma_number_from_int32(1));
  EXPECT_EQ(get_value(a, g2, k1), glecma_number_from_int32(2));
  // Symbol.for by content: one registry for the agent.
  GLECMA_Handle s1, s2, key = name_key(a, "registered");
  ASSERT_EQ(glecma_symbol_for(a, key, &s1, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_symbol_for(a, name_key(a, "registered"), &s2, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, s1), get(a, s2));
  EXPECT_TRUE(glecma_symbol_value_is_registered(get(a, s1)));
  // A symbol key on each realm's global object is the same property.
  ASSERT_TRUE(define(a, g1, s1, data_desc(num(a, 5))));
  EXPECT_EQ(get_value(a, g1, s2), glecma_number_from_int32(5));
  // The well-known symbols are the agent's, not a realm's.
  GLECMA_Handle wk1, wk2;
  ASSERT_EQ(glecma_symbol_well_known(a, GLECMA_WELL_KNOWN_ITERATOR, &wk1, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_symbol_well_known(a, GLECMA_WELL_KNOWN_ITERATOR, &wk2, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, wk1), get(a, wk2));
  // Intrinsics of the two realms are distinct objects.
  GLECMA_Handle p1, p2;
  bool pop;
  ASSERT_EQ(glecma_realm_intrinsic(a, r1, GLECMA_INTRINSIC_ERROR_PROTOTYPE, &p1, &pop, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_intrinsic(a, r2, GLECMA_INTRINSIC_ERROR_PROTOTYPE, &p2, &pop, nullptr), GLECMA_OK);
  EXPECT_NE(get(a, p1), get(a, p2));
}

/* ---- Realm creation under allocation failure ---------------------------------------------------------------- */

TEST(Realms, ARefusedCreationLeavesNoRealmNoOrdinalAndNothingLeaked) {
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * opts) { ASSERT_EQ(glecma_options_set(opts, GLECMA_OPTION_REALMS, 1), GLECMA_OK); };
  World w(c);
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle r = make(a, GLECMA_REALM_HOST_HELD);
  (void)r;
  collect(w);
  GRHEAP_Stats before = w.stats();
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_Handle over;
  for (int i = 0; i < 3; i++) {
    EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, nullptr, &over, &f), GLECMA_ERR_LIMIT);
  }
  EXPECT_EQ(glecma_realm_ordinals_drawn(a), 1u);
  collect(w);
  EXPECT_EQ(w.stats().live_objects, before.live_objects) << "a refused creation allocated nothing that stayed";
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
