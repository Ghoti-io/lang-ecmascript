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

// Watches (src/object/watch.c): set and clear for a write watch and for a
// read watch, the `watches` option, which counts both, and the one watch
// hook, reached once per access of its kind by each route: [[Set]],
// [[DefineOwnProperty]] and [[Delete]] for a write; the ordinary [[Get]] and
// [[GetOwnProperty]] for a read.

#include "../driver.h"
#include "../script_machine.h"

#include "object/elements.h"
#include "object/object_internal.h"

#include <vector>

using namespace glecma_test;

namespace {

struct Seen {
  uint32_t access;
  GLECMA_Value object, key, before, after;
};

// The hook: records every access it is given. The object and the key are kept
// in a slot array, which the heap traces: the operation may move them after
// the hook returns. The hook allocates nothing; a slot store is no GC point.
struct Watcher {
  static constexpr uint32_t ROOM = 64; // accesses between two takes
  GLECMA_Agent * agent = nullptr;
  GLECMA_Handle kept = GLECMA_NO_HANDLE;
  std::vector<Seen> seen;
  static void hook(void * user, GLECMA_Agent * agent, const GLECMA_WatchAccess * a) {
    EXPECT_EQ(a->reserved, 0u);
    auto * w = static_cast<Watcher *>(user);
    uint32_t at = static_cast<uint32_t>(w->seen.size());
    ASSERT_LT(at, ROOM);
    EXPECT_EQ(glecma_slots_set(agent, w->kept, 2 * at, a->object), GLECMA_OK);
    EXPECT_EQ(glecma_slots_set(agent, w->kept, 2 * at + 1, a->key), GLECMA_OK);
    w->seen.push_back({a->access, GLECMA_UNDEFINED, GLECMA_UNDEFINED, a->before, a->after});
  }
  // In a scope that outlives the watcher's use.
  void install(GLECMA_Agent * a) {
    agent = a;
    ASSERT_EQ(glecma_slots_new(a, 2 * ROOM, &kept, nullptr), GLECMA_OK);
    GLECMA_InternalHooks h{};
    h.size = sizeof(h);
    h.watch = &Watcher::hook;
    h.watch_user = this;
    ASSERT_EQ(glecma_agent_set_internal_hooks(a, &h), GLECMA_OK);
  }
  // The accesses since the last take, their objects and keys where they are
  // now.
  std::vector<Seen> take() {
    std::vector<Seen> s;
    s.swap(seen);
    for (uint32_t i = 0; i < s.size(); i++) {
      EXPECT_EQ(glecma_slots_get(agent, kept, 2 * i, &s[i].object), GLECMA_OK);
      EXPECT_EQ(glecma_slots_get(agent, kept, 2 * i + 1, &s[i].key), GLECMA_OK);
    }
    return s;
  }
};

bool watch(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, uint32_t access) {
  bool found = false;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_watch_set(a, o, k, access, &found, &f), GLECMA_OK) << (f.message ? f.message : "");
  return found;
}

bool unwatch(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, uint32_t access) {
  bool cleared = false;
  EXPECT_EQ(glecma_watch_clear(a, o, k, access, &cleared, nullptr), GLECMA_OK);
  return cleared;
}

uint32_t bits_of(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  return glecma_object_peek(a, get(a, o), get(a, k), &v).watch;
}

// One access seen: its kind, object, key and values.
void expect_one(GLECMA_Agent * a, const std::vector<Seen> & s, uint32_t access, GLECMA_Handle o, GLECMA_Handle k,
    GLECMA_Value before, GLECMA_Value after, const char * what) {
  ASSERT_EQ(s.size(), 1u) << what;
  EXPECT_EQ(s[0].access, access) << what;
  EXPECT_EQ(s[0].object, get(a, o)) << what;
  EXPECT_EQ(s[0].key, get(a, k)) << what;
  EXPECT_EQ(s[0].before, before) << what;
  EXPECT_EQ(s[0].after, after) << what;
}

GLECMA_Value n(int32_t i) {
  return glecma_number_from_int32(i);
}

GLECMA_PropertyDescriptor empty_desc() {
  GLECMA_PropertyDescriptor d{};
  d.fields = 0;
  return d;
}

}  // namespace

// A write watch: once per successful [[Set]] (on the object, and with the
// object as the receiver after a walk up another chain), [[DefineOwnProperty]]
// (an empty descriptor included) and [[Delete]], through the internal methods
// and through the storage-level C forms; never for a read or a refused write.
TEST(WriteWatch, OncePerWriteRouteAndNeverForAReadOrARefusal) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  Watcher watcher;
  watcher.install(a);
  GLECMA_Handle o = new_object(a), x = name_key(a, "x"), y = name_key(a, "y"), z = name_key(a, "z");
  ASSERT_TRUE(put(a, o, x, 1));
  ASSERT_TRUE(define(a, o, y, data_desc(num(a, 7), false, true, false)));
  ASSERT_TRUE(put(a, o, z, 9));
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_WRITE));
  ASSERT_TRUE(watch(a, o, y, GLECMA_WATCH_WRITE));
  EXPECT_EQ(glecma_watch_count(a), 2u);
  EXPECT_TRUE(watcher.take().empty()) << "setting a watch is no access";

  // Reads: nothing.
  EXPECT_EQ(get(a, d.getp(o, x, o).v), n(1));
  EXPECT_TRUE(d.gop(o, x).found);
  EXPECT_TRUE(d.has(o, x).b);
  EXPECT_EQ(get_value(a, o, x), n(1));
  EXPECT_TRUE(watcher.take().empty());
  // A write to an unwatched key of the watched object: nothing.
  EXPECT_TRUE(d.setp(o, z, num(a, 10), o).b);
  EXPECT_TRUE(watcher.take().empty());

  EXPECT_TRUE(d.setp(o, x, num(a, 2), o).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(1), n(2), "[[Set]]");
  EXPECT_TRUE(set_value(a, o, x, num(a, 3)));
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(2), n(3), "the storage set");
  // [[Set]] on another object, the watched one the receiver: at the end of a
  // chain with no x, and past a writable x on the way.
  GLECMA_Handle bare = new_object(a), holder = new_object(a);
  ASSERT_TRUE(put(a, holder, x, 50));
  EXPECT_TRUE(d.setp(bare, x, num(a, 4), o).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(3), n(4), "[[Set]] with the watched receiver");
  EXPECT_TRUE(d.setp(holder, x, num(a, 5), o).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(4), n(5), "[[Set]] past a writable x");
  EXPECT_EQ(get_value(a, holder, x), n(50));

  EXPECT_TRUE(d.define(o, x, data_desc(num(a, 6))).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(5), n(6), "[[DefineOwnProperty]]");
  EXPECT_TRUE(d.define(o, x, empty_desc()).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(6), n(6), "an empty descriptor");
  EXPECT_TRUE(define(a, o, x, data_desc(num(a, 8))));
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(6), n(8), "the storage define");
  GLECMA_Handle fn = GLECMA_NO_HANDLE;
  static const GLECMA_Native accessor = {sizeof(GLECMA_Native), 0, "accessor", counting_native};
  ASSERT_EQ(glecma_native_function_new(a, &accessor, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
  EXPECT_TRUE(d.define(o, x, accessor_desc(fn, fn)).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(8), GLECMA_ABSENT, "data to accessor");
  EXPECT_EQ(bits_of(a, o, x), GLECMA_WATCH_WRITE) << "a reconfiguration keeps the watch";
  uint64_t calls = native_calls();
  EXPECT_TRUE(d.setp(o, x, num(a, 1), o).b);
  EXPECT_EQ(native_calls(), calls + 1u);
  EXPECT_TRUE(watcher.take().empty()) << "a setter's call is not a write of the property";
  EXPECT_TRUE(d.define(o, x, data_desc(num(a, 9))).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, GLECMA_ABSENT, n(9), "accessor to data");

  // Refused writes: y is neither writable nor configurable.
  EXPECT_FALSE(d.setp(o, y, num(a, 1), o).b);
  EXPECT_FALSE(set_value(a, o, y, num(a, 1)));
  EXPECT_FALSE(d.define(o, y, data_desc(num(a, 1), false, true, false)).b);
  EXPECT_FALSE(d.del(o, y).b);
  EXPECT_FALSE(del_prop(a, o, y));
  EXPECT_TRUE(watcher.take().empty()) << "a refused write";
  // The same value again is a successful define: told.
  EXPECT_TRUE(d.define(o, y, data_desc(num(a, 7), false, true, false)).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, y, n(7), n(7), "a define that changes nothing");

  // [[Delete]]: told, and the watch ends with the property.
  EXPECT_TRUE(d.del(o, x).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(9), GLECMA_ABSENT, "[[Delete]]");
  EXPECT_EQ(glecma_watch_count(a), 1u);
  EXPECT_FALSE(unwatch(a, o, x, GLECMA_WATCH_WRITE)) << "the watch ended with the property";
  ASSERT_TRUE(put(a, o, x, 1));
  EXPECT_EQ(bits_of(a, o, x), 0u) << "a property added again is not watched";
  EXPECT_TRUE(d.setp(o, x, num(a, 2), o).b);
  EXPECT_TRUE(watcher.take().empty());
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_WRITE));
  EXPECT_TRUE(del_prop(a, o, x));
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(2), GLECMA_ABSENT, "the storage delete");
  EXPECT_EQ(glecma_watch_count(a), 1u);
}

// A read watch: once per ordinary [[Get]] (on the object, and on an object
// whose chain finds the property on the watched one) and [[GetOwnProperty]]
// (and HasOwnProperty, which is a call of it), through the internal methods
// and the storage forms; never for a write, or for [[HasProperty]] or a
// [[Set]], whose look at the property is a step inside them.
TEST(ReadWatch, OncePerReadRouteAndNeverForAWrite) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  Watcher watcher;
  watcher.install(a);
  GLECMA_Handle o = new_object(a), x = name_key(a, "x"), g = name_key(a, "g");
  ASSERT_TRUE(put(a, o, x, 1));
  GLECMA_Handle fn = GLECMA_NO_HANDLE;
  static const GLECMA_Native accessor = {sizeof(GLECMA_Native), 0, "accessor", counting_native};
  ASSERT_EQ(glecma_native_function_new(a, &accessor, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
  ASSERT_TRUE(define(a, o, g, accessor_desc(fn, GLECMA_NO_HANDLE)));
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_READ));
  ASSERT_TRUE(watch(a, o, g, GLECMA_WATCH_READ));
  GLECMA_Handle child = new_object(a, o);

  EXPECT_EQ(get(a, d.getp(o, x, o).v), n(1));
  expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, x, n(1), n(1), "[[Get]]");
  EXPECT_EQ(get_value(a, o, x), n(1));
  expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, x, n(1), n(1), "the storage get");
  EXPECT_EQ(get(a, d.getp(child, x, child).v), n(1));
  expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, x, n(1), n(1), "[[Get]] up the chain");
  EXPECT_TRUE(d.gop(o, x).found);
  expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, x, n(1), n(1), "[[GetOwnProperty]]");
  bool found = false;
  GLECMA_PropertyDescriptor desc{};
  ASSERT_EQ(glecma_object_get_own_property(a, o, x, &found, &desc, nullptr), GLECMA_OK);
  EXPECT_TRUE(found);
  expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, x, n(1), n(1), "the storage [[GetOwnProperty]]");
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_op_has_own_property(a, o, x, &out, nullptr), GLECMA_OK);
  EXPECT_TRUE(d.finish(out, Kind::Bool).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, x, n(1), n(1), "HasOwnProperty");
  // An accessor: the read is told before the getter runs, with no value.
  uint64_t calls = native_calls();
  (void)d.getp(o, g, o);
  EXPECT_EQ(native_calls(), calls + 1u);
  expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, g, GLECMA_ABSENT, GLECMA_ABSENT, "a getter's [[Get]]");

  // Steps inside other methods, and writes: nothing.
  EXPECT_TRUE(d.has(o, x).b);
  EXPECT_TRUE(d.has(child, x).b);
  EXPECT_TRUE(d.setp(o, x, num(a, 2), o).b);
  EXPECT_TRUE(d.setp(child, x, num(a, 3), child).b);
  EXPECT_TRUE(d.define(o, x, data_desc(num(a, 4))).b);
  EXPECT_TRUE(watcher.take().empty());
  EXPECT_EQ(get_value(a, child, x), n(3)) << "the child's own x";
  EXPECT_TRUE(watcher.take().empty());
  EXPECT_TRUE(d.del(o, x).b);
  EXPECT_TRUE(watcher.take().empty()) << "a delete is no read";
  EXPECT_EQ(glecma_watch_count(a), 1u) << "the read watch ended with its property";
}

// A script's reads of a watched property, an element, what a Proxy reads of its target and a regular expression's
// lastIndex, plain and through built-ins that have a fast path over a dense array or an unchanged intrinsic, are told
// alike with the fast paths on and off: a watch ends the shape a fast path reads by.
TEST(ReadWatch, ScriptReadsAreToldAlikeOnTheFastAndGeneralPaths) {
  std::vector<std::vector<GLECMA_Value>> told;
  for (bool general : {false, true}) {
    glecma_test::Machine m;
    GLECMA_Agent * a = m.w.agent;
    glecma_agent_set_slow_paths_only(a, general);
    Scope scope(a);
    EXPECT_EQ(glecma_test::Eval(m, "var o = {a: 1}, x = [2, 3], t = [4], p = new Proxy(t, {}), re = /a/g;"
        " function run() { var s = 0; for (var i = 0; i < 2; i++) { s += o.a + x[0] + p[0]; s += x.indexOf(2) + +x.includes(2);"
        " x.join(); re.test('a'); re.lastIndex = 0; } return s; } run();"), "16");
    GLECMA_Handle global = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_realm_global_object(a, m.realm, &global, nullptr), GLECMA_OK);
    Watcher watcher;
    watcher.install(a);
    for (const auto & [name, key] : {std::pair<const char *, const char *>{"o", "a"}, {"x", "0"}, {"t", "0"}, {"re", "lastIndex"}}) {
      const GLECMA_Handle object = hold(a, get_value(a, global, name_key(a, name)));
      ASSERT_TRUE(watch(a, object, name_key(a, key), GLECMA_WATCH_READ)) << name;
    }
    EXPECT_EQ(glecma_test::Eval(m, "run();"), "16");
    std::vector<GLECMA_Value> values;
    for (const Seen & seen : watcher.take()) {
      values.push_back(seen.before);
    }
    EXPECT_GE(values.size(), 14u) << general;
    told.push_back(values);
  }
  EXPECT_EQ(told[0], told[1]);
}

// A type whose [[IsExtensible]] is its own but whose [[GetOwnProperty]] is
// the Ordinary one: the Ordinary [[DefineOwnProperty]] then asks the object's
// [[GetOwnProperty]] through the table, as a step, which a read watch is not
// told of (the C path, which reads the storage, tells it nothing either).
namespace {
GLECMA_Result own_is_extensible(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  return glecma_ordinary_is_extensible(agent, object, out, failure);
}
}  // namespace

TEST(ReadWatch, AStepInsideAMethodIsNotARead) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  Watcher watcher;
  watcher.install(a);
  static GLECMA_ObjectMethods table = [] {
    GLECMA_ObjectMethods t{};
    t.size = sizeof(t);
    t.is_extensible = own_is_extensible;
    EXPECT_EQ(glecma_methods_fill(&t), GLECMA_OK);
    return t;
  }();
  GLECMA_ObjectTypeIdentity identity{0, 0, "lang-ecmascript test own is-extensible", 1};
  uint32_t type = 0;
  ASSERT_EQ(glecma_object_type_register_methods(a, &identity, &table, &type, nullptr), GLECMA_OK);
  GLECMA_Handle o = GLECMA_NO_HANDLE, x = name_key(a, "x");
  ASSERT_EQ(glecma_object_new(a, type, GLECMA_NO_HANDLE, &o, nullptr), GLECMA_OK);
  ASSERT_TRUE(put(a, o, x, 1));
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_READ));
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_WRITE));
  EXPECT_TRUE(d.define(o, x, data_desc(num(a, 2))).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(1), n(2), "the define, and no read inside it");
  EXPECT_TRUE(d.setp(o, x, num(a, 3), o).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(2), n(3), "the set, and no read inside it");
  EXPECT_TRUE(d.gop(o, x).found);
  expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, x, n(3), n(3), "[[GetOwnProperty]] itself");
}

// Indexed properties: a watch puts the elements in the map, and each route
// reaches it; the truncate primitive's deletes are deletes.
TEST(Watches, AnElementIsWatchedByTheSameRoutes) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  Watcher watcher;
  watcher.install(a);
  GLECMA_Handle o = new_object(a);
  for (int i = 0; i < 4; i++) {
    ASSERT_TRUE(put(a, o, index_key(a, static_cast<uint64_t>(i)), i));
  }
  GLECMA_Handle k2 = index_key(a, 2), k3 = index_key(a, 3);
  ASSERT_TRUE(watch(a, o, k2, GLECMA_WATCH_READ));
  ASSERT_TRUE(watch(a, o, k2, GLECMA_WATCH_WRITE));
  ASSERT_TRUE(watch(a, o, k3, GLECMA_WATCH_WRITE));
  EXPECT_EQ(glecma_elements_form(get(a, o)), GLECMA_ELEMENTS_SPARSE);
  EXPECT_EQ(get(a, d.getp(o, k2, o).v), n(2));
  expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, k2, n(2), n(2), "an element's [[Get]]");
  EXPECT_TRUE(d.setp(o, k2, num(a, 20), o).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, k2, n(2), n(20), "an element's [[Set]]");
  EXPECT_TRUE(d.define(o, k2, data_desc(num(a, 21))).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, k2, n(20), n(21), "an element's define");
  EXPECT_TRUE(d.setp(o, index_key(a, 1), num(a, 10), o).b);
  EXPECT_TRUE(watcher.take().empty()) << "an unwatched element";
  uint64_t length = 0;
  glecma_elements_truncate(a, o, 3, &length, nullptr);
  EXPECT_EQ(length, 3u);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, k3, n(3), GLECMA_ABSENT, "a truncated element");
  EXPECT_EQ(glecma_watch_count(a), 2u);
  EXPECT_TRUE(d.del(o, k2).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, k2, n(21), GLECMA_ABSENT, "an element's [[Delete]]");
  EXPECT_EQ(glecma_watch_count(a), 0u);
}

// SetIntegrityLevel and TestIntegrityLevel of a watched object take the
// clauses' steps: each key's [[GetOwnProperty]] (frozen) and
// [[DefineOwnProperty]] reach its watches once.
TEST(Watches, IntegrityLevelsReachTheWatchesKeyByKey) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  Watcher watcher;
  watcher.install(a);
  GLECMA_Handle o = new_object(a), x = name_key(a, "x"), y = name_key(a, "y");
  ASSERT_TRUE(put(a, o, x, 1));
  ASSERT_TRUE(put(a, o, y, 2));
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_WRITE));
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_READ));
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_op_set_integrity_level(a, o, GLECMA_INTEGRITY_SEALED, &out, nullptr), GLECMA_OK);
  EXPECT_TRUE(d.finish(out, Kind::Bool).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(1), n(1), "sealed: a define of x");
  out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_op_set_integrity_level(a, o, GLECMA_INTEGRITY_FROZEN, &out, nullptr), GLECMA_OK);
  EXPECT_TRUE(d.finish(out, Kind::Bool).b);
  std::vector<Seen> s = watcher.take();
  ASSERT_EQ(s.size(), 2u);
  EXPECT_EQ(s[0].access, GLECMA_WATCH_READ);
  EXPECT_EQ(s[1].access, GLECMA_WATCH_WRITE);
  GLECMA_PropertyDescriptor dx = d.gop(o, x).d;
  EXPECT_FALSE(dx.writable);
  EXPECT_FALSE(dx.configurable);
  (void)watcher.take();
  out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_op_test_integrity_level(a, o, GLECMA_INTEGRITY_FROZEN, &out, nullptr), GLECMA_OK);
  EXPECT_TRUE(d.finish(out, Kind::Bool).b);
  expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, x, n(1), n(1), "TestIntegrityLevel: a read of x");
}

// Set and clear: a watch already set changes nothing; each kind is its own
// watch and the count holds both; the descriptors and key order stay those of
// an unwatched twin, which keeps its shape; clearing what is not set says so.
TEST(Watches, SetAndClearEachKind) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  Watcher watcher;
  watcher.install(a);
  GLECMA_Handle x = name_key(a, "x"), y = name_key(a, "y"), s = symbol_key(a, "s");
  GLECMA_Handle o = new_object(a), twin = new_object(a);
  for (GLECMA_Handle t : {o, twin}) {
    ASSERT_TRUE(put(a, t, y, 1));
    ASSERT_TRUE(define(a, t, x, data_desc(num(a, 2), false, true, true)));
    ASSERT_TRUE(put(a, t, s, 3));
  }
  GLECMA_Handle shared = hold(a, shape_of(a, twin));
  ASSERT_EQ(shape_of(a, o), get(a, shared));
  auto same_as_twin = [&](const char * what) {
    EXPECT_EQ(list_length(a, d.keys(o).v), 3u) << what;
    for (uint32_t i = 0; i < 3; i++) {
      GLECMA_Handle mine = arg(a, d.keys(o).v, i), theirs = arg(a, d.keys(twin).v, i);
      EXPECT_EQ(get(a, mine), get(a, theirs)) << what;
    }
    for (GLECMA_Handle k : {x, y, s}) {
      Ans p = d.gop(o, k), q = d.gop(twin, k);
      EXPECT_EQ(p.d.fields, q.d.fields) << what;
      EXPECT_EQ(p.d.writable, q.d.writable) << what;
      EXPECT_EQ(p.d.enumerable, q.d.enumerable) << what;
      EXPECT_EQ(p.d.configurable, q.d.configurable) << what;
      EXPECT_EQ(get(a, p.d.value), get(a, q.d.value)) << what;
    }
    EXPECT_EQ(shape_of(a, twin), get(a, shared)) << what << ": the twin left its shape";
  };

  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_WRITE));
  EXPECT_NE(shape_of(a, o), get(a, shared));
  EXPECT_EQ(glecma_object_watch_bits(a, o), GLECMA_WATCH_WRITE);
  EXPECT_EQ(glecma_object_watch_bits(a, twin), 0u);
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_WRITE));
  EXPECT_EQ(glecma_watch_count(a), 1u) << "set twice is one watch";
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_READ));
  ASSERT_TRUE(watch(a, o, s, GLECMA_WATCH_READ));
  EXPECT_EQ(glecma_watch_count(a), 3u);
  EXPECT_EQ(bits_of(a, o, x), GLECMA_WATCH_WRITE | GLECMA_WATCH_READ);
  EXPECT_EQ(bits_of(a, o, y), 0u);
  same_as_twin("set");
  (void)watcher.take();
  // The twin, on the shape the watched object left, reaches no hook.
  EXPECT_TRUE(d.define(twin, x, data_desc(num(a, 2), false, true, true)).b);
  (void)d.getp(twin, s, twin);
  EXPECT_TRUE(watcher.take().empty());

  EXPECT_TRUE(unwatch(a, o, x, GLECMA_WATCH_WRITE));
  EXPECT_EQ(bits_of(a, o, x), GLECMA_WATCH_READ);
  EXPECT_EQ(glecma_watch_count(a), 2u);
  EXPECT_FALSE(unwatch(a, o, x, GLECMA_WATCH_WRITE));
  EXPECT_FALSE(unwatch(a, o, y, GLECMA_WATCH_READ));
  EXPECT_TRUE(d.define(o, x, data_desc(num(a, 2), false, true, true)).b);
  EXPECT_TRUE(watcher.take().empty()) << "a cleared write watch";
  EXPECT_TRUE(unwatch(a, o, x, GLECMA_WATCH_READ));
  EXPECT_TRUE(unwatch(a, o, s, GLECMA_WATCH_READ));
  EXPECT_EQ(glecma_watch_count(a), 0u);
  EXPECT_EQ(glecma_object_watch_bits(a, o), 0u);
  (void)d.getp(o, s, o);
  EXPECT_TRUE(watcher.take().empty());
  same_as_twin("cleared");

  // No such property: nothing set. Not one kind, or not an object: refused.
  EXPECT_FALSE(watch(a, o, name_key(a, "absent"), GLECMA_WATCH_WRITE));
  EXPECT_EQ(glecma_watch_count(a), 0u);
  bool found = false;
  EXPECT_EQ(glecma_watch_set(a, o, x, 0, &found, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_watch_set(a, o, x, GLECMA_WATCH_WRITE | GLECMA_WATCH_READ, &found, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_watch_set(a, num(a, 1), x, GLECMA_WATCH_WRITE, &found, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_watch_set(a, o, num(a, 1), GLECMA_WATCH_WRITE, &found, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_watch_clear(a, o, x, 4, &found, nullptr), GLECMA_ERR_INVALID);

  // With no hook, a watched access runs as any other.
  GLECMA_InternalHooks none{};
  none.size = sizeof(none);
  ASSERT_EQ(glecma_agent_set_internal_hooks(a, &none), GLECMA_OK);
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_READ));
  EXPECT_EQ(get(a, d.getp(o, x, o).v), n(2));
  EXPECT_TRUE(watcher.seen.empty());
}

// The watches option: write and read counted alike; the cap accepted, one
// past it refused naming the option with nothing changed; a clear makes room.
TEST(Watches, TheCapCountsBothKinds) {
  EXPECT_STREQ(glecma_option_name(GLECMA_OPTION_WATCHES), "watches");
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * opts) {
    ASSERT_EQ(glecma_options_set(opts, GLECMA_OPTION_WATCHES, UINT64_C(0x10001)), GLECMA_ERR_INVALID);
    ASSERT_EQ(glecma_options_set(opts, GLECMA_OPTION_WATCHES, 0), GLECMA_ERR_INVALID);
    ASSERT_EQ(glecma_options_set(opts, GLECMA_OPTION_WATCHES, 3), GLECMA_OK);
  };
  World w(c);
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle o = new_object(a), x = name_key(a, "x"), y = name_key(a, "y");
  ASSERT_TRUE(put(a, o, x, 1));
  ASSERT_TRUE(put(a, o, y, 2));
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_WRITE));
  ASSERT_TRUE(watch(a, o, x, GLECMA_WATCH_READ));
  ASSERT_TRUE(watch(a, o, y, GLECMA_WATCH_READ));
  EXPECT_EQ(glecma_watch_count(a), 3u);
  ASSERT_TRUE(watch(a, o, y, GLECMA_WATCH_READ)) << "one already set, at the cap";
  bool found = true;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_watch_set(a, o, y, GLECMA_WATCH_WRITE, &found, &f), GLECMA_ERR_LIMIT);
  EXPECT_STREQ(f.limit, "watches");
  EXPECT_EQ(bits_of(a, o, y), GLECMA_WATCH_READ);
  EXPECT_EQ(glecma_watch_count(a), 3u);
  EXPECT_TRUE(unwatch(a, o, x, GLECMA_WATCH_READ));
  ASSERT_TRUE(watch(a, o, y, GLECMA_WATCH_WRITE));
  EXPECT_EQ(glecma_watch_count(a), 3u);
}

// The table holds each watched object by a traced reference: a collection
// moves it and the rows follow, and an object only a watch holds stays.
TEST(Watches, TheTableIsTraced) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  GLECMA_Agent * a = w.agent;
  Watcher watcher;
  watcher.install(a);
  GLECMA_Handle x = name_key(a, "x");
  {
    Scope inner(a);
    GLECMA_Handle gone = new_object(a);
    ASSERT_TRUE(put(a, gone, x, 1));
    ASSERT_TRUE(watch(a, gone, x, GLECMA_WATCH_WRITE));
  }
  std::vector<GLECMA_Handle> kept;
  for (int i = 0; i < 12; i++) {
    GLECMA_Handle o = new_object(a);
    ASSERT_TRUE(put(a, o, x, i));
    ASSERT_TRUE(watch(a, o, x, i % 2 ? GLECMA_WATCH_READ : GLECMA_WATCH_WRITE));
    kept.push_back(o);
  }
  collect(w);
  for (int i = 0; i < 40; i++) {
    Scope churn(a);
    (void)new_object(a);
  }
  collect(w);
  EXPECT_EQ(glecma_watch_count(a), 13u);
  for (int i = 0; i < 12; i++) {
    GLECMA_Handle o = kept[static_cast<size_t>(i)];
    if (i % 2) {
      (void)d.getp(o, x, o);
      expect_one(a, watcher.take(), GLECMA_WATCH_READ, o, x, n(i), n(i), "a read after collections");
    } else {
      EXPECT_TRUE(d.setp(o, x, num(a, 100), o).b);
      expect_one(a, watcher.take(), GLECMA_WATCH_WRITE, o, x, n(i), n(100), "a write after collections");
    }
    EXPECT_TRUE(unwatch(a, o, x, i % 2 ? GLECMA_WATCH_READ : GLECMA_WATCH_WRITE));
  }
  EXPECT_EQ(glecma_watch_count(a), 1u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
