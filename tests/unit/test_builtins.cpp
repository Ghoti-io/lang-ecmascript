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

// The property tables (src/builtins/builtins.def) against a fresh realm. Every populated intrinsic's own properties,
// read through the object model, are the table's rows in the table's order with the table's attributes, and the whole
// dump is the golden file's (tests/data-realm-properties.tsv): a property the tables do not list, or a row the loader
// dropped, fails here. The conditions of a row (a build option, a feature) are tested on a table of this file's own.
//
// `testBuiltins --dump <file>` writes the dump instead of comparing it.

#include "../agent_fixture.h"
#include "../object_helpers.h"

#include "builtins/builtins.h"
#include "key/key.h"
#include "object/islots.h"
#include "realm/realm.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace glecma_test;

namespace {

const char * g_dump_path = nullptr;

GLECMA_Handle make_realm(GLECMA_Agent * a, const GLECMA_FeatureSet * features = nullptr) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_realm_create(a, GLECMA_REALM_HOST_HELD, features, &h, &f), GLECMA_OK) << (f.reason ? f.reason : "");
  return h;
}

// The names the dump gives objects and symbols: an intrinsic by its name, the global object as GLOBAL. The objects and
// symbols are held by handle, because a collection that moves objects (the torture arms) changes their words; a lookup
// reads each handle's current word. The handles live in the scope that is open where the Names is made.
struct Names {
  GLECMA_Agent * agent;
  std::vector<std::pair<GLECMA_Handle, std::string>> objects;
  std::vector<std::pair<GLECMA_Handle, std::string>> symbols;
  Names(GLECMA_Agent * a, GLECMA_Handle realm) : agent(a) {
    for (unsigned i = 0; i < GLECMA_INTRINSIC_COUNT; i++) {
      GLECMA_Handle h;
      bool populated = false;
      EXPECT_EQ(glecma_realm_intrinsic(a, realm, static_cast<GLECMA_Intrinsic>(i), &h, &populated, nullptr), GLECMA_OK);
      if (populated) {
        objects.emplace_back(h, glecma_intrinsic_name(static_cast<GLECMA_Intrinsic>(i)));
      }
    }
    GLECMA_Handle g;
    EXPECT_EQ(glecma_realm_global_object(a, realm, &g, nullptr), GLECMA_OK);
    objects.emplace_back(g, "GLOBAL");
    for (unsigned w = 0; w < GLECMA_WELL_KNOWN_COUNT; w++) {
      GLECMA_Handle s;
      EXPECT_EQ(glecma_symbol_well_known(a, static_cast<GLECMA_WellKnown>(w), &s, nullptr), GLECMA_OK);
      symbols.emplace_back(s, std::string("@@") + glecma_well_known_description(static_cast<GLECMA_WellKnown>(w)));
    }
  }
  // The name of the object `v` is, or null.
  const std::string * object(GLECMA_Value v) const {
    for (const auto & o : objects) {
      if (get(agent, o.first) == v) {
        return &o.second;
      }
    }
    return nullptr;
  }
  std::string symbol(GLECMA_Value v) const {
    for (const auto & s : symbols) {
      if (get(agent, s.first) == v) {
        return s.second;
      }
    }
    return "@@unknown";
  }
};

std::string number_text(double d) {
  if (std::isnan(d)) {
    return "nan";
  }
  if (std::isinf(d)) {
    return d < 0 ? "-inf" : "inf";
  }
  std::ostringstream o;
  o << d;
  return o.str();
}

// An own data property's value, or undefined.
GLECMA_Value own_value(GLECMA_Agent * a, GLECMA_Handle object, const char * name) {
  GLECMA_Handle key = name_key(a, name);
  bool found = false;
  GLECMA_PropertyDescriptor d{};
  EXPECT_EQ(glecma_object_get_own_property(a, object, key, &found, &d, nullptr), GLECMA_OK);
  return found && (d.fields & GLECMA_DESC_VALUE) != 0 ? get(a, d.value) : GLECMA_UNDEFINED;
}

std::string class_of(const Names & names, GLECMA_Agent * a, GLECMA_Value v) {
  if (v == GLECMA_UNDEFINED) {
    return "undefined";
  }
  if (glecma_value_is_number(v)) {
    return "num " + number_text(glecma_number_value(v));
  }
  if (glecma_value_is_string(v)) {
    return "str " + string_of(v);
  }
  if (glecma_value_is_symbol(v)) {
    return "sym " + names.symbol(v);
  }
  if (const std::string * name = names.object(v)) {
    return "obj " + *name;
  }
  if (glecma_is_callable(a, v)) {
    Scope scope(a);
    GLECMA_Handle f = hold(a, v);
    std::ostringstream o;
    o << "fn name=" << string_of(own_value(a, f, "name")) << " length=" << number_text(glecma_number_value(own_value(a, f, "length")))
      << " ctor=" << (glecma_is_constructor(a, v) ? 1 : 0);
    return o.str();
  }
  return "object";
}

struct Prop {
  std::string key;
  std::string attrs;
  std::string value;
};

std::string key_text(const Names & names, GLECMA_Value k) {
  return glecma_value_is_symbol(k) ? names.symbol(k) : string_of(k);
}

std::vector<Prop> own_props(const Names & names, GLECMA_Agent * a, GLECMA_Handle object) {
  std::vector<Prop> out;
  Scope outer(a);
  GLECMA_Handle keys;
  EXPECT_EQ(glecma_object_own_keys(a, object, &keys, nullptr), GLECMA_OK);
  uint32_t n = 0;
  (void)glecma_slots_value_words(get(a, keys), &n);
  for (uint32_t i = 0; i < n; i++) {
    Scope scope(a);
    GLECMA_Value kv = GLECMA_UNDEFINED;
    (void)glecma_slots_get(a, keys, i, &kv);
    GLECMA_Handle key = hold(a, kv);
    bool found = false;
    GLECMA_PropertyDescriptor d{};
    EXPECT_EQ(glecma_object_get_own_property(a, object, key, &found, &d, nullptr), GLECMA_OK);
    Prop p;
    p.key = key_text(names, get(a, key));
    bool accessor = (d.fields & (GLECMA_DESC_GET | GLECMA_DESC_SET)) != 0;
    p.attrs = std::string(accessor ? "-" : (d.writable ? "w" : "-")) + (d.enumerable ? "e" : "-") +
        (d.configurable ? "c" : "-");
    p.value = accessor ? "accessor" : class_of(names, a, get(a, d.value));
    out.push_back(p);
  }
  return out;
}

// The dump: GLOBAL first, then the other populated intrinsics by name; each an OBJ line, then its properties in order.
std::vector<std::string> dump_realm(GLECMA_Agent * a, GLECMA_Handle realm) {
  Names names(a, realm);
  std::vector<std::pair<std::string, GLECMA_Handle>> objects;
  for (const auto & kv : names.objects) {
    objects.emplace_back(kv.second, kv.first);
  }
  std::sort(objects.begin(), objects.end(), [](const auto & x, const auto & y) {
    if ((x.first == "GLOBAL") != (y.first == "GLOBAL")) {
      return x.first == "GLOBAL";
    }
    return x.first < y.first;
  });
  std::vector<std::string> lines;
  for (const auto & entry : objects) {
    Scope scope(a);
    GLECMA_Handle o = entry.second;
    GLECMA_Handle proto;
    EXPECT_EQ(glecma_object_get_prototype(a, o, &proto, nullptr), GLECMA_OK);
    GLECMA_Value pv = get(a, proto);
    std::string pname = glecma_value_is_object(pv) ? class_of(names, a, pv).substr(4) : "null";
    lines.push_back("OBJ\t" + entry.first + "\tproto=" + pname + "\tcallable=" +
        (glecma_is_callable(a, get(a, o)) ? "1" : "0") + "\tctor=" + (glecma_is_constructor(a, get(a, o)) ? "1" : "0"));
    for (const Prop & p : own_props(names, a, o)) {
      lines.push_back("P\t" + entry.first + "\t" + p.key + "\t" + p.attrs + "\t" + p.value);
    }
  }
  return lines;
}

std::vector<std::string> read_lines(const char * path) {
  std::ifstream file(path);
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(file, line)) {
    lines.push_back(line);
  }
  return lines;
}

// The well-known symbol a "@@name" key names.
GLECMA_Value well_known(GLECMA_Agent * a, const char * key) {
  for (unsigned wk = 0; wk < GLECMA_WELL_KNOWN_COUNT; wk++) {
    if (std::string("Symbol.") + (key + 2) == glecma_well_known_description(static_cast<GLECMA_WellKnown>(wk))) {
      GLECMA_Handle s = GLECMA_NO_HANDLE;
      EXPECT_EQ(glecma_symbol_well_known(a, static_cast<GLECMA_WellKnown>(wk), &s, nullptr), GLECMA_OK);
      return get(a, s);
    }
  }
  ADD_FAILURE() << "no well-known symbol " << key;
  return GLECMA_UNDEFINED;
}

std::string attrs_text(uint8_t attrs, bool accessor) {
  return std::string(accessor ? "-" : ((attrs & GLECMA_PROP_W) != 0 ? "w" : "-")) + ((attrs & GLECMA_PROP_E) != 0 ? "e" : "-") +
      ((attrs & GLECMA_PROP_C) != 0 ? "c" : "-");
}

}  // namespace

TEST(Builtins, TheRealmHoldsTheGoldenProperties) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle realm = make_realm(w.agent);
  std::vector<std::string> now = dump_realm(w.agent, realm);
  if (g_dump_path != nullptr) {
    std::ofstream out(g_dump_path);
    for (const std::string & l : now) {
      out << l << "\n";
    }
    return;
  }
  std::vector<std::string> golden = read_lines("tests/data-realm-properties.tsv");
  ASSERT_FALSE(golden.empty()) << "tests/data-realm-properties.tsv is missing or empty";
  for (size_t i = 0; i < std::min(now.size(), golden.size()); i++) {
    ASSERT_EQ(now[i], golden[i]) << "line " << (i + 1);
  }
  EXPECT_EQ(now.size(), golden.size());
}

// Every populated intrinsic's own properties are its table's rows: the keys in the table's order after the ones a
// function or an exotic object has from its creation, with the table's attributes. A row of a conditioned build or
// realm that is absent is absent from the table's side too.
TEST(Builtins, EveryTableIsItsObjectsOwnPropertiesInOrder) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle realm = make_realm(a);
  Names names(a, realm);
  size_t checked = 0;
  for (unsigned i = 0; i <= GLECMA_INTRINSIC_COUNT; i++) {
    Scope each(a);
    GLECMA_Handle holder;
    std::string intrinsic;
    if (i == GLECMA_INTRINSIC_COUNT) {
      ASSERT_EQ(glecma_realm_global_object(a, realm, &holder, nullptr), GLECMA_OK);
      intrinsic = "GLOBAL";
    } else {
      bool populated = false;
      ASSERT_EQ(glecma_realm_intrinsic(a, realm, static_cast<GLECMA_Intrinsic>(i), &holder, &populated, nullptr), GLECMA_OK);
      if (!populated) {
        continue;
      }
      intrinsic = glecma_intrinsic_name(static_cast<GLECMA_Intrinsic>(i));
    }
    // What the table lists for it.
    std::vector<const GLECMA_PropertyRow *> listed;
    for (size_t r = 0; r < glecma_builtin_row_count; r++) {
      const GLECMA_PropertyRow * row = &glecma_builtin_rows[r];
      if (row->type != GLECMA_ROW_OBJECT && row->owner == i && row->key != nullptr) {
        // An accessor's second half adds no key.
        if (row->type == GLECMA_ROW_FUNCTION && row->role == GLECMA_ROLE_SETTER && !listed.empty() &&
            std::strcmp(listed.back()->key, row->key) == 0) {
          continue;
        }
        listed.push_back(row);
      }
    }
    std::vector<Prop> actual = own_props(names, a, holder);
    // The properties the object has from its creation: a function's `length` and `name`, an array's and a String
    // object's `length`.
    size_t skip = glecma_is_callable(a, get(a, holder)) ? 2u : (!actual.empty() && actual[0].key == "length" ? 1u : 0u);
    std::vector<const GLECMA_PropertyRow *> expected;
    for (const GLECMA_PropertyRow * row : listed) {
      if (row->type == GLECMA_ROW_VALUE && row->vkind == GLECMA_VK_CREATION_NUMBER) {
        continue;
      }
      expected.push_back(row);
    }
    // OrdinaryOwnPropertyKeys (clause 10.1.11.1) puts the strings before the symbols, whichever row came first.
    std::stable_partition(expected.begin(), expected.end(), [](const GLECMA_PropertyRow * row) {
      return !(row->key[0] == '@' && row->key[1] == '@');
    });
    // A function row whose own `length` and `name` are not the table's keys: they are the creation's.
    ASSERT_EQ(actual.size() - std::min(skip, actual.size()), expected.size()) << intrinsic;
    for (size_t k = 0; k < expected.size(); k++) {
      const Prop & p = actual[skip + k];
      const GLECMA_PropertyRow * row = expected[k];
      EXPECT_EQ(p.key, row->key[0] == '@' && row->key[1] == '@' ? names.symbol(well_known(a, row->key)) : std::string(row->key))
          << intrinsic << " property " << k;
      bool accessor = (row->type == GLECMA_ROW_FUNCTION && row->role != GLECMA_ROLE_DATA) ||
          (row->type == GLECMA_ROW_VALUE && row->vkind == GLECMA_VK_THROWER);
      EXPECT_EQ(p.attrs, attrs_text(row->attrs, accessor)) << intrinsic << " " << row->key;
      checked++;
    }
  }
  EXPECT_GT(checked, 100u);
}

// The function rows: the function a row defines has the row's name and length, and is a constructor exactly when the
// row is a CTOR.
TEST(Builtins, FunctionRowsGiveTheirNameLengthAndConstructorness) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle realm = make_realm(a);
  Names names(a, realm);
  size_t checked = 0;
  for (size_t r = 0; r < glecma_builtin_row_count; r++) {
    const GLECMA_PropertyRow * row = &glecma_builtin_rows[r];
    if (row->type != GLECMA_ROW_FUNCTION || row->owner == GLECMA_INTRINSIC_COUNT + 1u || row->role != GLECMA_ROLE_DATA) {
      continue;
    }
    Scope each(a);
    GLECMA_Handle holder;
    if (row->owner == GLECMA_INTRINSIC_COUNT) {
      ASSERT_EQ(glecma_realm_global_object(a, realm, &holder, nullptr), GLECMA_OK);
    } else {
      ASSERT_EQ(glecma_realm_intrinsic(a, realm, static_cast<GLECMA_Intrinsic>(row->owner), &holder, nullptr, nullptr), GLECMA_OK);
    }
    GLECMA_Handle key;
    if (row->key[0] == '@') {
      ASSERT_EQ(glecma_key_from_symbol(a, hold(a, well_known(a, row->key)), &key, nullptr), GLECMA_OK);
    } else {
      key = name_key(a, row->key);
    }
    bool found = false;
    GLECMA_PropertyDescriptor d{};
    ASSERT_EQ(glecma_object_get_own_property(a, holder, key, &found, &d, nullptr), GLECMA_OK);
    ASSERT_TRUE(found) << row->row_id;
    GLECMA_Value fn = get(a, d.value);
    ASSERT_TRUE(glecma_is_callable(a, fn)) << row->row_id;
    GLECMA_Handle f = hold(a, fn);
    EXPECT_EQ(string_of(own_value(a, f, "name")), row->name) << row->row_id;
    EXPECT_EQ(glecma_number_value(own_value(a, f, "length")), static_cast<double>(row->length)) << row->row_id;
    EXPECT_EQ(glecma_is_constructor(a, fn), row->kind == GLECMA_FKIND_CTOR || row->kind == GLECMA_FKIND_KCTOR) << row->row_id;
    checked++;
  }
  EXPECT_GT(checked, 50u);
}

TEST(Builtins, EveryFunctionRowStatesItsEffects) {
  size_t functions = 0;
  for (size_t r = 0; r < glecma_builtin_row_count; r++) {
    const GLECMA_PropertyRow * row = &glecma_builtin_rows[r];
    if (row->type == GLECMA_ROW_FUNCTION) {
      functions++;
      EXPECT_NE(row->effect_free, GLECMA_EFFECT_UNSTATED) << row->row_id;
    }
  }
  EXPECT_EQ(functions, glecma_builtin_count());
}

TEST(Builtins, NoProductionRowIsConditioned) {
  for (size_t r = 0; r < glecma_builtin_row_count; r++) {
    EXPECT_EQ(glecma_builtin_rows[r].build_option, nullptr) << r;
    EXPECT_EQ(glecma_builtin_rows[r].feature, nullptr) << r;
  }
}

/* ---- The conditions of a row, on a table of the test's own ------------------------------------------------------ */

namespace {

GLECMA_Result test_fn(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  (void)arguments;
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

GLECMA_PropertyRow value_row(const char * key, const char * option, const char * feature) {
  GLECMA_PropertyRow row{};
  row.type = GLECMA_ROW_VALUE;
  row.owner = GLECMA_INTRINSIC_OBJECT_PROTOTYPE;
  row.key = key;
  row.attrs = GLECMA_PROP_W | GLECMA_PROP_C;
  row.vkind = GLECMA_VK_STRING;
  row.vstring = key;
  row.build_option = option;
  row.feature = feature;
  return row;
}

GLECMA_PropertyRow function_row(const char * key, const char * option, const char * feature) {
  GLECMA_PropertyRow row{};
  row.type = GLECMA_ROW_FUNCTION;
  row.owner = GLECMA_INTRINSIC_OBJECT_PROTOTYPE;
  row.key = key;
  row.name = key;
  row.attrs = GLECMA_PROP_W | GLECMA_PROP_C;
  row.kind = GLECMA_FKIND_NATIVE;
  row.slot = GLECMA_INTRINSIC_COUNT;
  row.effect_free = GLECMA_EFFECT_YES;
  row.build_option = option;
  row.feature = feature;
  return row;
}

bool has_own(GLECMA_Agent * a, GLECMA_Handle holder, const char * key) {
  GLECMA_Handle k = name_key(a, key);
  bool found = false;
  GLECMA_PropertyDescriptor d{};
  EXPECT_EQ(glecma_object_get_own_property(a, holder, k, &found, &d, nullptr), GLECMA_OK);
  return found;
}

}  // namespace

TEST(Builtins, ARowIsInstalledOnlyWhereItsBuildOptionAndFeatureAre) {
  const GLECMA_PropertyRow rows[] = {
      value_row("plainValue", nullptr, nullptr),
      value_row("optionValue", "test-option", nullptr),
      value_row("featureValue", nullptr, "intrinsics-test-only"),
      function_row("plainFunction", nullptr, nullptr),
      function_row("optionFunction", "test-option", nullptr),
      function_row("featureFunction", nullptr, "intrinsics-test-only"),
      function_row("bothFunction", "test-option", "intrinsics-test-only"),
  };
  static const GLECMA_Native entries[7] = {
      {sizeof(GLECMA_Native), 0, "plainFunction", test_fn}, {sizeof(GLECMA_Native), 0, "plainFunction", test_fn},
      {sizeof(GLECMA_Native), 0, "plainFunction", test_fn}, {sizeof(GLECMA_Native), 0, "plainFunction", test_fn},
      {sizeof(GLECMA_Native), 0, "plainFunction", test_fn}, {sizeof(GLECMA_Native), 0, "plainFunction", test_fn},
      {sizeof(GLECMA_Native), 0, "plainFunction", test_fn},
  };
  // The entries are by function row, in order: three of them here, so the array is read from its start.
  static const char * const with_option[] = {"test-option", nullptr};
  static const char * const without[] = {nullptr};
  GLECMA_FeatureSet features = GLECMA_FEATURE_SET_INIT;
  ASSERT_EQ(glecma_feature_set_add(&features, "intrinsics-test-only"), GLECMA_OK);

  struct Case {
    const GLECMA_FeatureSet * features;
    const char * const * options;
    std::vector<std::string> expect;
  };
  const Case cases[] = {
      {nullptr, without, {"plainValue", "plainFunction"}},
      {nullptr, with_option, {"plainValue", "optionValue", "plainFunction", "optionFunction"}},
      {&features, without, {"plainValue", "featureValue", "plainFunction", "featureFunction"}},
      {&features, with_option,
          {"plainValue", "optionValue", "featureValue", "plainFunction", "optionFunction", "featureFunction", "bothFunction"}},
  };
  const char * const all[] = {"plainValue", "optionValue", "featureValue", "plainFunction", "optionFunction",
      "featureFunction", "bothFunction"};
  for (const Case & c : cases) {
    World w;
    Scope scope(w.agent);
    GLECMA_Agent * a = w.agent;
    GLECMA_Handle realm = make_realm(a, c.features);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_builtins_install_rows(a, realm, rows, 7, entries, c.options, &f), GLECMA_OK) << (f.reason ? f.reason : "");
    GLECMA_Handle holder;
    ASSERT_EQ(glecma_realm_intrinsic(a, realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &holder, nullptr, nullptr), GLECMA_OK);
    for (const char * key : all) {
      bool want = std::find(c.expect.begin(), c.expect.end(), key) != c.expect.end();
      EXPECT_EQ(has_own(a, holder, key), want) << key;
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  for (int i = 1; i + 1 < argc; i++) {
    if (std::strcmp(argv[i], "--dump") == 0) {
      g_dump_path = argv[i + 1];
    }
  }
  return RUN_ALL_TESTS();
}
