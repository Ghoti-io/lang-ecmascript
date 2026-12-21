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

// The layer-1 fast paths of the built-ins (the `fast` column of src/builtins/builtins.def) against the general path.
//
// A fast path completes the call or declines before anything observable has happened. The differential runs each
// program twice, once as the engine runs it and once with the agent forced to the general path (slow paths only), and
// the two must end in the same value or the same error. A program in the table is chosen so that the fast path takes
// some of its calls and declines others (a receiver it must refuse, a chain that changes the answer, an own property
// that is an accessor), because a differential over calls the fast path always takes, or always declines, cannot see a
// disagreement. The fast path's own counter proves each half took the path the half is for.

#include "../script_machine.h"

#include "builtins/builtins.h"
#include "object/array.h"

using namespace glecma_test;

namespace {

struct Program {
  const char * name;
  const char * source;
  bool expect_taken; // the engine's run takes the fast path at least once
};

// Each program ends in a string that summarizes everything it observed.
const Program programs[] = {
    // Object.prototype.hasOwnProperty
    {"has-own-string-key",
        "var o = {a: 1, b: undefined}; [o.hasOwnProperty('a'), o.hasOwnProperty('b'), o.hasOwnProperty('c'),"
        " o.hasOwnProperty('toString')].join();",
        true},
    {"has-own-symbol-key",
        "var s = Symbol('s'), t = Symbol('t'), o = {}; o[s] = 1; [o.hasOwnProperty(s), o.hasOwnProperty(t),"
        " o.hasOwnProperty(Symbol.iterator)].join();",
        true},
    {"has-own-index-and-length",
        "var a = [1, 2]; var r = [a.hasOwnProperty('0'), a.hasOwnProperty('2'), a.hasOwnProperty('length'),"
        " a.hasOwnProperty(0), a.hasOwnProperty(5)]; r.join();",
        true},
    {"has-own-accessor-property",
        "var n = 0; var o = {get g() { n++; return 1; }}; var r = o.hasOwnProperty('g'); r + ':' + n;", true},
    {"has-own-key-with-script-tostring",
        "var log = []; var k = {toString() { log.push('k'); return 'a'; }}; var o = {a: 1};"
        " var r = o.hasOwnProperty(k); r + ':' + log.join();",
        false},
    {"has-own-primitive-receiver",
        "var h = Object.prototype.hasOwnProperty; [h.call('abc', 'length'), h.call('abc', '1'), h.call(5, 'x'),"
        " h.call(true, 'x')].join();",
        false},
    {"has-own-bad-receiver",
        "var h = Object.prototype.hasOwnProperty, r = []; try { h.call(undefined, 'a'); } catch (e) { r.push(e instanceof TypeError); }"
        " try { h.call(null, 'a'); } catch (e) { r.push(e instanceof TypeError); } r.join();",
        false},
    {"has-own-key-conversion-before-receiver",
        "var log = []; var k = {toString() { log.push('key'); return 'a'; }}; var h = Object.prototype.hasOwnProperty;"
        " try { h.call(undefined, k); } catch (e) { log.push(e instanceof TypeError); } log.join();",
        false},
    {"has-own-after-delete-and-redefine",
        "var o = {a: 1}; var r = [o.hasOwnProperty('a')]; delete o.a; r.push(o.hasOwnProperty('a'));"
        " Object.defineProperty(o, 'a', {value: 1}); r.push(o.hasOwnProperty('a')); r.join();",
        true},
    {"has-own-on-prototype-chain",
        "function F() {} F.prototype.inherited = 1; var f = new F(); f.own = 1;"
        " [f.hasOwnProperty('own'), f.hasOwnProperty('inherited'), 'inherited' in f].join();",
        true},
    // Array.prototype.push
    {"push-one-value",
        "var a = []; var r = [a.push(1), a.push('x'), a.push(undefined)]; r.join() + '/' + a.join();", true},
    {"push-several-values",
        "var a = [1]; var r = a.push(2, 3, 4); r + '/' + a.join();", false},
    {"push-no-value", "var a = [1, 2]; var r = a.push(); r + '/' + a.join();", false},
    {"push-onto-a-long-array",
        "var a = []; for (var i = 0; i < 40; i++) a.push(i); a.length + '/' + a[39];", true},
    {"push-sees-an-indexed-setter-on-the-prototype",
        "var log = []; Object.defineProperty(Array.prototype, '1', {set(v) { log.push('set ' + v); }, configurable: true});"
        " var a = [0]; var r = a.push('x'); var out = r + '/' + a.length + '/' + log.join(); delete Array.prototype[1]; out;",
        false},
    {"push-sees-an-indexed-value-on-object-prototype",
        "Object.prototype[2] = 'inherited'; var a = [0, 1]; var r = a.push('own'); var s = r + '/' + a.join();"
        " delete Object.prototype[2]; s;",
        false},
    {"push-onto-an-array-whose-length-is-read-only",
        "var a = [1, 2]; Object.defineProperty(a, 'length', {writable: false}); var r;"
        " try { r = a.push(3); } catch (e) { r = e instanceof TypeError; } r + '/' + a.length + '/' + a.join();",
        false},
    {"push-onto-an-object",
        "var o = {length: 2}; var r = Array.prototype.push.call(o, 'x'); r + '/' + o.length + '/' + o[2];", false},
    {"push-onto-a-primitive",
        "var r = []; try { Array.prototype.push.call(undefined, 1); } catch (e) { r.push(e instanceof TypeError); }"
        " r.push(Array.prototype.push.call('ab', 1) === undefined); r.join();",
        false},
    {"push-onto-an-array-with-an-accessor-length-prototype",
        "function A() {} A.prototype = []; var a = new A(); var r = a.push(1); r + '/' + a.length + '/' + a[0];", false},
};

struct Result {
  std::string text;
  uint64_t taken = 0;
};

Result run(const Program & p, bool general_only) {
  Machine m;
  glecma_agent_set_slow_paths_only(m.w.agent, general_only);
  Ran r = m.Run(p.source);
  Result out;
  out.text = r.result == GRCORE_OK ? "value " + r.text : "threw " + m.ThrownText(r.thrown);
  out.taken = glecma_builtins_fast_taken(m.w.agent);
  return out;
}

}  // namespace

TEST(BuiltinFast, EveryProgramEndsTheSameOnBothPaths) {
  uint64_t engaged = 0;
  for (const Program & p : programs) {
    Result fast = run(p, false), general = run(p, true);
    EXPECT_EQ(fast.text, general.text) << p.name;
    EXPECT_EQ(general.taken, 0u) << p.name << ": a fast path ran with the agent set to the general path only";
    if (p.expect_taken) {
      EXPECT_GT(fast.taken, 0u) << p.name << ": the fast path took no call, so the differential saw nothing";
    }
    engaged += fast.taken;
  }
  EXPECT_GT(engaged, 50u);
}

// The programs fix the answers too: a table that only compared two runs of one wrong answer would pass.
TEST(BuiltinFast, TheAnswersAreTheSpecificationsOwn) {
  struct Case {
    const char * name;
    const char * answer;
  };
  const Case cases[] = {
      {"has-own-string-key", "value true,true,false,false"},
      {"has-own-symbol-key", "value true,false,false"},
      {"has-own-index-and-length", "value true,false,true,true,false"},
      {"has-own-accessor-property", "value true:0"},
      {"has-own-key-with-script-tostring", "value true:k"},
      {"has-own-primitive-receiver", "value true,true,false,false"},
      {"has-own-bad-receiver", "value true,true"},
      {"has-own-key-conversion-before-receiver", "value key,true"},
      {"push-one-value", "value 1,2,3/1,x,"},
      {"push-several-values", "value 4/1,2,3,4"},
      {"push-no-value", "value 2/1,2"},
      {"push-onto-a-long-array", "value 40/39"},
      {"push-sees-an-indexed-setter-on-the-prototype", "value 2/2/set x"},
      {"push-sees-an-indexed-value-on-object-prototype", "value 3/0,1,own"},
      {"push-onto-an-array-whose-length-is-read-only", "value true/2/1,2"},
      {"push-onto-an-object", "value 3/3/x"},
  };
  for (const Case & c : cases) {
    const Program * found = nullptr;
    for (const Program & p : programs) {
      if (std::string(p.name) == c.name) {
        found = &p;
      }
    }
    ASSERT_NE(found, nullptr) << c.name;
    EXPECT_EQ(run(*found, false).text, c.answer) << c.name;
  }
}

// Object.preventExtensions is not built yet, so the differential has no non-extensible array to push onto; the condition
// is tested on the model's own predicate until it is (it moves into the differential with that built-in).
TEST(BuiltinFast, ANonExtensibleReceiverIsDeclined) {
  Machine m;
  GLECMA_Agent * a = m.w.agent;
  GLECMA_Handle array = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_intrinsic(a, m.realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &proto, nullptr, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_array_create(a, 0, proto, &array, nullptr), GLECMA_OK);
  EXPECT_TRUE(glecma_object_fast_append_ok(a, get(a, array)));
  ASSERT_EQ(glecma_object_prevent_extensions(a, array, nullptr), GLECMA_OK);
  EXPECT_FALSE(glecma_object_fast_append_ok(a, get(a, array)));
  glecma_agent_set_slow_paths_only(a, true);
  GLECMA_Handle other = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_array_create(a, 0, proto, &other, nullptr), GLECMA_OK);
  EXPECT_FALSE(glecma_object_fast_append_ok(a, get(a, other))) << "slow paths only declines everything";
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
