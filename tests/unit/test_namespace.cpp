// SPDX-License-Identifier: LGPL-3.0-only
//
// Copyright (C) 2026 Corey Pennycuff
//
// This file is part of Ghoti.io Lang-ecmascript.
//
// Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
// modify it under the terms of the GNU Lesser General Public License version 3
// as published by the Free Software Foundation.
//
// Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
// General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// The module namespace exotic object (clauses 10.4.6 and 28.3). Every internal method is tested through two resolvers
// of the test's own: one whose record is a declarative environment, and one whose record is plain C storage, as a
// host's module record is. Reflect and Proxy over a namespace object are tested with scripts.

#include "../script_machine.h"

#include "object/namespace.h"

#include <gtest/gtest.h>

#include <map>

using namespace glecma_test;

namespace {

std::string ascii(GLECMA_Value v) {
  return Machine::Describe(v);
}

GLECMA_Handle text(GLECMA_Agent * a, const std::string & s) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>(s.data()), s.size(), &h, nullptr), GLECMA_OK);
  return h;
}

// A source of bindings: what a test does to the record behind a namespace object.
struct Source {
  virtual ~Source() = default;
  virtual void create(Machine & m, const std::vector<std::string> & names) = 0;
  virtual void initialize(Machine & m, const std::string & name, double value) = 0;
  virtual void change(Machine & m, const std::string & name, double value) = 0;
  virtual const GLECMA_BindingResolver * resolver() = 0;
  virtual GLECMA_Handle record(Machine & m) = 0;
  virtual void * context() {
    return nullptr;
  }
};

/* ---- A record that is a declarative environment ------------------------------------------------------------------ */

GLECMA_Result env_read(GLECMA_Agent * agent, void *, GLECMA_Handle record, GLECMA_Handle name, uint32_t,
    GLECMA_BindingState * state, GLECMA_Handle * value, GLECMA_Failure * failure) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result r = glecma_outcome_prepare(agent, &o, failure);
  if (r == GLECMA_OK) {
    r = glecma_env_get_binding_value(agent, record, name, true, &o, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  if (o.completion == GLECMA_THREW) {
    // The binding is in its dead zone: the namespace object throws its own error.
    *state = GLECMA_BINDING_UNINITIALIZED;
    return glecma_agent_set_root(agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
  }
  *state = GLECMA_BINDING_VALUE;
  *value = o.value;
  return GLECMA_OK;
}

struct EnvironmentSource : Source {
  GLECMA_Handle env = GLECMA_NO_HANDLE;
  void create(Machine & m, const std::vector<std::string> & names) override {
    GLECMA_Agent * a = m.w.agent;
    ASSERT_EQ(glecma_env_new_declarative(a, GLECMA_NO_HANDLE, &env, nullptr), GLECMA_OK);
    for (const std::string & n : names) {
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      ASSERT_EQ(glecma_outcome_prepare(a, &o, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_env_create_mutable_binding(a, env, name_key(a, n.c_str()), false, &o, nullptr), GLECMA_OK);
    }
  }
  void initialize(Machine & m, const std::string & name, double value) override {
    GLECMA_Agent * a = m.w.agent;
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    ASSERT_EQ(glecma_outcome_prepare(a, &o, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_env_initialize_binding(a, env, name_key(a, name.c_str()), num(a, value), &o, nullptr), GLECMA_OK);
  }
  void change(Machine & m, const std::string & name, double value) override {
    GLECMA_Agent * a = m.w.agent;
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    ASSERT_EQ(glecma_outcome_prepare(a, &o, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_env_set_mutable_binding(a, env, name_key(a, name.c_str()), num(a, value), true, &o, nullptr),
        GLECMA_OK);
  }
  const GLECMA_BindingResolver * resolver() override {
    static const GLECMA_BindingResolver r = {sizeof(GLECMA_BindingResolver), env_read};
    return &r;
  }
  GLECMA_Handle record(Machine &) override {
    return env;
  }
};

/* ---- A record that is plain C storage ---------------------------------------------------------------------------- */

struct Cell {
  bool initialized = false;
  double value = 0;
};
using Store = std::map<std::string, Cell>;

GLECMA_Result store_read(GLECMA_Agent * agent, void * context, GLECMA_Handle, GLECMA_Handle name, uint32_t,
    GLECMA_BindingState * state, GLECMA_Handle * value, GLECMA_Failure * failure) {
  GLECMA_Value key = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, name, &key);
  const std::string n = glecma_key_is_index(key) ? std::to_string(glecma_key_index(key)) : ascii(key);
  const Cell & cell = static_cast<Store *>(context)->at(n);
  *state = cell.initialized ? GLECMA_BINDING_VALUE : GLECMA_BINDING_UNINITIALIZED;
  return cell.initialized ? glecma_handle_new(agent, glecma_number(cell.value), value, failure) : GLECMA_OK;
}

struct StoreSource : Source {
  Store cells;
  void create(Machine &, const std::vector<std::string> & names) override {
    for (const std::string & n : names) {
      cells[n] = Cell();
    }
  }
  void initialize(Machine &, const std::string & name, double value) override {
    cells.at(name) = Cell{true, value};
  }
  void change(Machine &, const std::string & name, double value) override {
    cells.at(name).value = value;
  }
  const GLECMA_BindingResolver * resolver() override {
    static const GLECMA_BindingResolver r = {sizeof(GLECMA_BindingResolver), store_read};
    return &r;
  }
  GLECMA_Handle record(Machine & m) override {
    return hold(m.w.agent, GLECMA_UNDEFINED);
  }
  void * context() override {
    return &cells;
  }
};

/* ---- The namespace object ---------------------------------------------------------------------------------------- */

struct Namespace {
  Machine m;
  std::unique_ptr<Source> source;
  GLECMA_Handle ns = GLECMA_NO_HANDLE;

  // The exports in the order given, "b" and "a" initialized to 1 and 2 and the others left in their dead zone.
  Namespace(std::unique_ptr<Source> s, const std::vector<std::string> & names = {"b", "a", "aa", "Z", "_z"})
      : source(std::move(s)) {
    GLECMA_Agent * a = m.w.agent;
    source->create(m, names);
    uint32_t id = 0;
    EXPECT_EQ(glecma_binding_resolver_register(a, source->resolver(), source->context(), &id, nullptr), GLECMA_OK);
    std::vector<GLECMA_Handle> handles;
    for (const std::string & n : names) {
      handles.push_back(text(a, n));
    }
    EXPECT_EQ(glecma_namespace_create(a, id, source->record(m), handles.data(),
                  static_cast<uint32_t>(handles.size()), &ns, nullptr),
        GLECMA_OK);
    GLECMA_Handle global = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_realm_global_object(a, m.realm, &global, nullptr), GLECMA_OK);
    EXPECT_TRUE(define(a, global, name_key(a, "ns"), data_desc(ns)));
  }

  std::string js(const std::string & body) {
    return Eval(m, "var r; try { " + body + " } catch (e) { r = e.constructor.name + ': ' + e.message; } String(r);");
  }
};

const char * const dead_zone = "ReferenceError: Cannot access a binding before initialization";

class ModuleNamespace : public ::testing::TestWithParam<bool> {
protected:
  static std::unique_ptr<Source> make() {
    if (GetParam()) {
      return std::make_unique<StoreSource>();
    }
    return std::make_unique<EnvironmentSource>();
  }
};

}  // namespace

TEST_P(ModuleNamespace, KeysAreTheExportsSortedByCodeUnitThenTheToStringTag) {
  Namespace n(make());
  GLECMA_Agent * a = n.m.w.agent;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_obj_own_property_keys(a, n.ns, &o, nullptr), GLECMA_OK);
  ASSERT_EQ(o.completion, GLECMA_DONE);
  uint32_t count = 0;
  const GLECMA_Value * keys = glecma_slots_value_words(get(a, o.value), &count);
  ASSERT_EQ(count, 6u);
  std::string names;
  for (uint32_t i = 0; i < 5; i++) {
    names += ascii(keys[i]) + " ";
  }
  EXPECT_EQ(names, "Z _z a aa b ");
  EXPECT_TRUE(glecma_key_is_symbol(keys[5]));
  // No binding is read to list them: every one of these is in its dead zone.
  EXPECT_EQ(n.js("r = [Reflect.ownKeys(ns).length, Object.getOwnPropertyNames(ns).join(' ')].join();"),
      "6,Z _z a aa b");
}

TEST_P(ModuleNamespace, ThePrototypeIsNullAndTheObjectIsNotExtensible) {
  Namespace n(make());
  EXPECT_EQ(n.js("r = [Object.getPrototypeOf(ns) === null, Reflect.setPrototypeOf(ns, null), "
                 "Reflect.setPrototypeOf(ns, {}), Reflect.isExtensible(ns), Reflect.preventExtensions(ns)].join();"),
      "true,true,false,false,true");
  EXPECT_EQ(n.js("Object.setPrototypeOf(ns, {}); r = 'no';").substr(0, 9), "TypeError");
}

TEST_P(ModuleNamespace, AnExportReadsAsAWritableLookingPropertyAndIsLive) {
  Namespace n(make());
  n.source->initialize(n.m, "a", 2);
  EXPECT_EQ(n.js("var d = Object.getOwnPropertyDescriptor(ns, 'a'); "
                 "r = [d.value, d.writable, d.enumerable, d.configurable, ns.a, Reflect.get(ns, 'a')].join();"),
      "2,true,true,false,2,2");
  n.source->change(n.m, "a", 41);
  EXPECT_EQ(n.js("r = [ns.a, Object.getOwnPropertyDescriptor(ns, 'a').value].join();"), "41,41");
  EXPECT_EQ(n.js("r = [ns.absent, ns.toString, Object.getOwnPropertyDescriptor(ns, 'absent'), 'a' in ns, "
                 "'absent' in ns, Symbol.toStringTag in ns, ns[Symbol.toStringTag]].join();"),
      ",,,true,false,true,Module");
  EXPECT_EQ(n.js("var d = Object.getOwnPropertyDescriptor(ns, Symbol.toStringTag); "
                 "r = [d.value, d.writable, d.enumerable, d.configurable, Object.prototype.toString.call(ns)].join();"),
      "Module,false,false,false,[object Module]");
}

TEST_P(ModuleNamespace, ABindingInItsDeadZoneIsAReferenceErrorUntilItIsInitialized) {
  Namespace n(make());
  EXPECT_EQ(n.js("r = ns.b;"), dead_zone);
  EXPECT_EQ(n.js("r = Object.getOwnPropertyDescriptor(ns, 'b');"), dead_zone);
  EXPECT_EQ(n.js("r = Reflect.defineProperty(ns, 'b', {});"), dead_zone);
  EXPECT_EQ(n.js("r = Object.keys(ns);"), dead_zone);
  EXPECT_EQ(n.js("r = ['b' in ns, Reflect.set(ns, 'b', 1), Reflect.deleteProperty(ns, 'b')].join();"),
      "true,false,false");
  // Defined, initialized and changed after the namespace object was made: each read sees the record as it then is.
  n.source->initialize(n.m, "b", 1);
  EXPECT_EQ(n.js("r = ns.b;"), "1");
  n.source->change(n.m, "b", 9);
  EXPECT_EQ(n.js("r = ns.b;"), "9");
}

TEST_P(ModuleNamespace, DefineSucceedsOnlyWhereItChangesNothing) {
  Namespace n(make());
  n.source->initialize(n.m, "a", 2);
  EXPECT_EQ(n.js("function d(desc) { return Reflect.defineProperty(ns, 'a', desc); } "
                 "r = [d({}), d({value: 2}), d({writable: true, enumerable: true, configurable: false}), d({value: 3}), "
                 "d({writable: false}), d({enumerable: false}), d({configurable: true}), d({get: function () {}}), "
                 "Reflect.defineProperty(ns, 'absent', {}), Reflect.defineProperty(ns, Symbol(), {value: 1}), "
                 "Reflect.defineProperty(ns, Symbol.toStringTag, {value: 'Module'}), "
                 "Reflect.defineProperty(ns, Symbol.toStringTag, {value: 'M'})].join();"),
      "true,true,true,false,false,false,false,false,false,false,true,false");
  EXPECT_EQ(n.js("Object.defineProperty(ns, 'a', {value: 3}); r = 'no';").substr(0, 9), "TypeError");
  EXPECT_EQ(n.js("r = ns.a;"), "2");
}

TEST_P(ModuleNamespace, NothingIsSetOrDeleted) {
  Namespace n(make());
  n.source->initialize(n.m, "a", 2);
  EXPECT_EQ(n.js("r = [Reflect.set(ns, 'a', 5), Reflect.set(ns, 'absent', 5), Reflect.set(ns, Symbol.toStringTag, 5), "
                 "Reflect.deleteProperty(ns, 'a'), Reflect.deleteProperty(ns, 'absent'), "
                 "Reflect.deleteProperty(ns, Symbol.toStringTag), Reflect.deleteProperty(ns, Symbol()), ns.a].join();"),
      "false,false,false,false,true,false,true,2");
  EXPECT_EQ(n.js("(function () { 'use strict'; ns.a = 1; })(); r = 'no';").substr(0, 9), "TypeError");
  EXPECT_EQ(n.js("(function () { 'use strict'; delete ns.a; })(); r = 'no';").substr(0, 9), "TypeError");
  EXPECT_EQ(n.js("ns.a = 1; r = [delete ns.a, delete ns.absent, ns.a].join();"), "false,true,2");
}

TEST_P(ModuleNamespace, SealedButNeverFrozen) {
  Namespace n(make(), {"a"});
  n.source->initialize(n.m, "a", 2);
  EXPECT_EQ(n.js("r = [Object.isSealed(ns), Object.isFrozen(ns), Object.seal(ns) === ns].join();"), "true,false,true");
  EXPECT_EQ(n.js("Object.freeze(ns); r = 'no';").substr(0, 9), "TypeError");
}

TEST_P(ModuleNamespace, AProxyOverOneKeepsItsInvariants) {
  Namespace n(make(), {"a", "b"});
  n.source->initialize(n.m, "a", 2);
  EXPECT_EQ(n.js("var p = new Proxy(ns, {}); r = [p.a, 'b' in p, Reflect.set(p, 'a', 3), Object.getPrototypeOf(p), "
                 "Reflect.isExtensible(p), Object.prototype.toString.call(p)].join();"),
      "2,true,false,,false,[object Module]");
  EXPECT_EQ(n.js("r = new Proxy(ns, {}).b;"), dead_zone);
  EXPECT_EQ(n.js("r = Reflect.getPrototypeOf(new Proxy(ns, {getPrototypeOf: function () { return {}; }}));"),
      "TypeError: proxy getPrototypeOf trap disagrees with a non-extensible target");
  EXPECT_EQ(n.js("r = new Proxy(ns, {has: function () { return false; }}); r = 'a' in r;"),
      "TypeError: proxy has trap hides a non-configurable property");
  // An export looks writable, so a trap may answer another value for it.
  EXPECT_EQ(n.js("r = new Proxy(ns, {get: function () { return 'other'; }}).a;"), "other");
  // The check of a trap's keys asks the target for each property, which reads the binding.
  const std::string omits = "r = new Proxy(ns, {ownKeys: function () { return ['a', Symbol.toStringTag]; }}); "
      "r = Reflect.ownKeys(r);";
  EXPECT_EQ(n.js(omits), dead_zone);
  n.source->initialize(n.m, "b", 1);
  EXPECT_EQ(n.js(omits), "TypeError: proxy ownKeys trap result lacks a non-configurable property");
}

INSTANTIATE_TEST_SUITE_P(Resolvers, ModuleNamespace, ::testing::Bool(),
    [](const ::testing::TestParamInfo<bool> & p) { return p.param ? "CStorage" : "Environment"; });

TEST(ModuleNamespaceNames, AreOrderedAsStringsAndNotAsIndices) {
  Namespace n(std::make_unique<StoreSource>(), {"9", "10", "a", "1"});
  n.source->initialize(n.m, "10", 10);
  EXPECT_EQ(n.js("var k = Reflect.ownKeys(ns); r = [k[0], k[1], k[2], k[3], ns[10]].join();"), "1,10,9,a,10");
}

TEST(ModuleNamespaceNames, NoneAtAll) {
  Namespace n(std::make_unique<StoreSource>(), {});
  EXPECT_EQ(n.js("r = [Reflect.ownKeys(ns).length, Object.keys(ns).length, Object.isFrozen(ns)].join();"), "1,0,true");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
