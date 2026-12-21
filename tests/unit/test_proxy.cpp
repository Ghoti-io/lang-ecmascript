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

// The Proxy exotic object (clause 10.5), Reflect (clause 28.1) and Proxy (clause 28.2): one test for each invariant of
// each trap. Each invariant test has the refusal, with the error's own message so that another refusal cannot pass for
// it, and an answer of the same trap that the invariant allows.

#include "../script_machine.h"

#include <gtest/gtest.h>

using namespace glecma_test;

namespace {

// Runs `body`, which assigns `r`; an exception becomes "Name: message".
std::string Js(const std::string & body) {
  Machine m;
  return Eval(m, "var r; try { " + body + " } catch (e) { r = e.constructor.name + ': ' + e.message; } String(r);");
}

const char * const revoked = "TypeError: Cannot perform an operation on a proxy that has been revoked";

std::string TypeErr(const char * message) {
  return std::string("TypeError: ") + message;
}

// A frozen property, an accessor without a getter and one without a setter, and a configurable property.
const std::string target =
    "var t = {c: 1}; Object.defineProperty(t, 'f', {value: 1}); "
    "Object.defineProperty(t, 'g', {set: function (v) {}}); Object.defineProperty(t, 's', {get: function () { return 1; }}); ";
const std::string closed = "var n = {c: 1}; Object.preventExtensions(n); ";

}  // namespace

/* ---- [[GetPrototypeOf]] ------------------------------------------------------------------------------------------ */

TEST(ProxyInvariant, GetPrototypeOfGivesAnObjectOrNull) {
  EXPECT_EQ(Js("r = Object.getPrototypeOf(new Proxy({}, {getPrototypeOf: function () { return 1; }}));"),
      TypeErr("proxy getPrototypeOf trap returned neither an object nor null"));
  EXPECT_EQ(Js("r = Object.getPrototypeOf(new Proxy({}, {getPrototypeOf: function () { return null; }}));"), "null");
}

TEST(ProxyInvariant, GetPrototypeOfAgreesWithANonExtensibleTarget) {
  EXPECT_EQ(Js(closed + "r = Object.getPrototypeOf(new Proxy(n, {getPrototypeOf: function () { return Array.prototype; }}));"),
      TypeErr("proxy getPrototypeOf trap disagrees with a non-extensible target"));
  EXPECT_EQ(Js(closed + "r = Object.getPrototypeOf(new Proxy(n, {getPrototypeOf: function () { return Object.prototype; }})) "
               "=== Object.prototype;"),
      "true");
}

/* ---- [[SetPrototypeOf]] ------------------------------------------------------------------------------------------ */

TEST(ProxyInvariant, SetPrototypeOfAgreesWithANonExtensibleTarget) {
  EXPECT_EQ(Js(closed + "var p = new Proxy(n, {setPrototypeOf: function () { return true; }}); "
               "Object.setPrototypeOf(p, Array.prototype);"),
      TypeErr("proxy setPrototypeOf trap returned true for another prototype of a non-extensible target"));
  EXPECT_EQ(Js(closed + "var p = new Proxy(n, {setPrototypeOf: function () { return true; }}); "
               "r = Reflect.setPrototypeOf(p, Object.prototype) + ' ' + Reflect.setPrototypeOf(new Proxy(n, "
               "{setPrototypeOf: function () { return 0; }}), Array.prototype);"),
      "true false");
  // The trap's false is Object.setPrototypeOf's TypeError, and the target keeps its prototype.
  EXPECT_EQ(Js("var t = {}; var p = new Proxy(t, {setPrototypeOf: function () { return false; }}); "
               "try { Object.setPrototypeOf(p, null); r = 'no'; } catch (e) { r = e.constructor.name + ' ' + "
               "(Object.getPrototypeOf(t) === Object.prototype); }"),
      "TypeError true");
}

/* ---- [[IsExtensible]] and [[PreventExtensions]] ------------------------------------------------------------------ */

TEST(ProxyInvariant, IsExtensibleAnswersAsTheTargetDoes) {
  const std::string message = "proxy isExtensible trap disagrees with the target";
  EXPECT_EQ(Js("r = Object.isExtensible(new Proxy({}, {isExtensible: function () { return false; }}));"),
      TypeErr(message.c_str()));
  EXPECT_EQ(Js(closed + "r = Object.isExtensible(new Proxy(n, {isExtensible: function () { return true; }}));"),
      TypeErr(message.c_str()));
  EXPECT_EQ(Js(closed + "r = [Object.isExtensible(new Proxy(n, {isExtensible: function () { return ''; }})), "
               "Object.isExtensible(new Proxy({}, {isExtensible: function () { return 1; }}))].join();"),
      "false,true");
}

TEST(ProxyInvariant, PreventExtensionsIsTrueOnlyForANonExtensibleTarget) {
  EXPECT_EQ(Js("var t = {}; var p = new Proxy(t, {preventExtensions: function () { return true; }}); "
               "try { Object.preventExtensions(p); r = 'no'; } catch (e) { r = e.message + ' ' + Object.isExtensible(t); }"),
      "proxy preventExtensions trap returned true for an extensible target true");
  EXPECT_EQ(Js(closed + "r = [Reflect.preventExtensions(new Proxy(n, {preventExtensions: function () { return true; }})), "
               "Reflect.preventExtensions(new Proxy({}, {preventExtensions: function () { return false; }}))].join();"),
      "true,false");
}

/* ---- [[GetOwnProperty]] ------------------------------------------------------------------------------------------ */

static std::string Gopd(const std::string & setup, const std::string & on, const std::string & answer,
    const std::string & key) {
  return Js(setup + "var d = Object.getOwnPropertyDescriptor(new Proxy(" + on +
      ", {getOwnPropertyDescriptor: function () { return " + answer + "; }}), '" + key +
      "'); r = d === undefined ? 'absent' : [d.value, d.writable, d.enumerable, d.configurable].join();");
}

TEST(ProxyInvariant, GetOwnPropertyGivesAnObjectOrUndefined) {
  EXPECT_EQ(Gopd("", "{}", "null", "x"),
      TypeErr("proxy getOwnPropertyDescriptor trap returned neither an object nor undefined"));
  EXPECT_EQ(Gopd("", "{}", "{value: 2, configurable: true}", "x"), "2,false,false,true");
}

TEST(ProxyInvariant, GetOwnPropertyDoesNotHideANonConfigurableProperty) {
  EXPECT_EQ(Gopd(target, "t", "undefined", "f"),
      TypeErr("proxy getOwnPropertyDescriptor trap hides a non-configurable property"));
  EXPECT_EQ(Gopd(target, "t", "undefined", "c"), "absent");
}

TEST(ProxyInvariant, GetOwnPropertyDoesNotHideAPropertyOfANonExtensibleTarget) {
  EXPECT_EQ(Gopd(closed, "n", "undefined", "c"),
      TypeErr("proxy getOwnPropertyDescriptor trap hides a property of a non-extensible target"));
  EXPECT_EQ(Gopd(closed, "n", "undefined", "x"), "absent");
}

TEST(ProxyInvariant, GetOwnPropertyReportsOnlyACompatibleDescriptor) {
  const std::string message = "proxy getOwnPropertyDescriptor trap returned a descriptor the target's property cannot have";
  EXPECT_EQ(Gopd(closed, "n", "{value: 1, configurable: true}", "x"), TypeErr(message.c_str()));
  EXPECT_EQ(Gopd(target, "t", "{value: 2}", "f"), TypeErr(message.c_str()));
  EXPECT_EQ(Gopd(target, "t", "{value: 1}", "f"), "1,false,false,false");
}

TEST(ProxyInvariant, GetOwnPropertyReportsNonConfigurableOnlyWhatIsSo) {
  const std::string message = "proxy getOwnPropertyDescriptor trap reports as non-configurable a property that is not";
  EXPECT_EQ(Gopd("", "{}", "{value: 1}", "x"), TypeErr(message.c_str()));
  EXPECT_EQ(Gopd(target, "t", "{value: 1, writable: true, enumerable: true}", "c"), TypeErr(message.c_str()));
  EXPECT_EQ(Gopd(target, "t", "{value: 1, writable: true, enumerable: true, configurable: true}", "c"),
      "1,true,true,true");
}

TEST(ProxyInvariant, GetOwnPropertyReportsNonWritableOnlyWhatIsSo) {
  const std::string setup = "var t = Object.defineProperty({}, 'w', {value: 1, writable: true}); ";
  EXPECT_EQ(Gopd(setup, "t", "{value: 1}", "w"),
      TypeErr("proxy getOwnPropertyDescriptor trap reports as non-writable a property that is writable"));
  EXPECT_EQ(Gopd(setup, "t", "{value: 1, writable: true}", "w"), "1,true,false,false");
}

/* ---- [[DefineOwnProperty]] --------------------------------------------------------------------------------------- */

// A trap that answers true and defines nothing: the answer is checked against the target as it is, and a refusal leaves
// the target untouched.
static std::string Define(const std::string & setup, const std::string & on, const std::string & key,
    const std::string & descriptor) {
  return Js(setup + "var p = new Proxy(" + on + ", {defineProperty: function () { return true; }}); "
      "r = Reflect.defineProperty(p, '" + key + "', " + descriptor + ");");
}

TEST(ProxyInvariant, DefineOwnPropertyAddsNothingToANonExtensibleTarget) {
  EXPECT_EQ(Define(closed, "n", "x", "{value: 1}"),
      TypeErr("proxy defineProperty trap returned true for a new property of a non-extensible target"));
  EXPECT_EQ(Define("", "{}", "x", "{value: 1, configurable: true}"), "true");
}

TEST(ProxyInvariant, DefineOwnPropertyFixesNoPropertyTheTargetLacks) {
  EXPECT_EQ(Define("", "{}", "x", "{value: 1, configurable: false}"),
      TypeErr("proxy defineProperty trap returned true for a non-configurable property the target lacks"));
  EXPECT_EQ(Define("", "{}", "x", "{value: 1}"), "true");
}

TEST(ProxyInvariant, DefineOwnPropertyAcceptsOnlyWhatTheTargetCouldTake) {
  EXPECT_EQ(Define(target, "t", "f", "{value: 2}"),
      TypeErr("proxy defineProperty trap returned true for a definition the target's property cannot take"));
  EXPECT_EQ(Define(target, "t", "f", "{value: 1}"), "true");
}

TEST(ProxyInvariant, DefineOwnPropertyFixesNoConfigurableProperty) {
  EXPECT_EQ(Define(target, "t", "c", "{configurable: false}"),
      TypeErr("proxy defineProperty trap returned true making non-configurable a configurable property"));
  EXPECT_EQ(Define(target, "t", "c", "{configurable: true}"), "true");
}

TEST(ProxyInvariant, DefineOwnPropertyLocksNoWritableNonConfigurableProperty) {
  const std::string setup = "var t = Object.defineProperty({}, 'w', {value: 1, writable: true}); ";
  EXPECT_EQ(Define(setup, "t", "w", "{writable: false}"),
      TypeErr("proxy defineProperty trap returned true making non-writable a writable non-configurable property"));
  EXPECT_EQ(Define(setup, "t", "w", "{writable: true}"), "true");
  // The trap's false is Object.defineProperty's TypeError.
  EXPECT_EQ(Js("Object.defineProperty(new Proxy({}, {defineProperty: function () {}}), 'x', {}); r = 'no';").substr(0, 9),
      "TypeError");
}

/* ---- [[HasProperty]] --------------------------------------------------------------------------------------------- */

static std::string Has(const std::string & setup, const std::string & on, const std::string & key) {
  return Js(setup + "r = '" + key + "' in new Proxy(" + on + ", {has: function () { return false; }});");
}

TEST(ProxyInvariant, HasPropertyDoesNotHideANonConfigurableProperty) {
  EXPECT_EQ(Has(target, "t", "f"), TypeErr("proxy has trap hides a non-configurable property"));
  EXPECT_EQ(Has(target, "t", "c"), "false");
}

TEST(ProxyInvariant, HasPropertyDoesNotHideAPropertyOfANonExtensibleTarget) {
  EXPECT_EQ(Has(closed, "n", "c"), TypeErr("proxy has trap hides a property of a non-extensible target"));
  EXPECT_EQ(Has(closed, "n", "x"), "false");
}

/* ---- [[Get]] and [[Set]] ----------------------------------------------------------------------------------------- */

static std::string Get(const std::string & key, const std::string & answer) {
  return Js(target + "r = new Proxy(t, {get: function () { return " + answer + "; }})." + key + ";");
}

TEST(ProxyInvariant, GetGivesTheValueOfAFrozenProperty) {
  const std::string message = "proxy get trap disagrees with a non-writable, non-configurable property";
  EXPECT_EQ(Get("f", "2"), TypeErr(message.c_str()));
  EXPECT_EQ(Get("f", "1"), "1");
  EXPECT_EQ(Get("c", "2"), "2");
  // SameValue: NaN is itself, and -0 is not +0.
  const std::string nan = "var t = Object.defineProperty({}, 'n', {value: NaN}); Object.defineProperty(t, 'z', {value: 0}); ";
  EXPECT_EQ(Js(nan + "r = new Proxy(t, {get: function () { return 0 / 0; }}).n;"), "NaN");
  EXPECT_EQ(Js(nan + "r = new Proxy(t, {get: function () { return -0; }}).z;"), TypeErr(message.c_str()));
}

TEST(ProxyInvariant, GetGivesUndefinedForAnAccessorWithoutAGetter) {
  EXPECT_EQ(Get("g", "2"),
      TypeErr("proxy get trap returned a value for a non-configurable accessor with no getter"));
  EXPECT_EQ(Get("g", "undefined"), "undefined");
}

static std::string Set(const std::string & key, const std::string & value) {
  return Js(target + "r = Reflect.set(new Proxy(t, {set: function () { return true; }}), '" + key + "', " + value + ");");
}

TEST(ProxyInvariant, SetChangesNoFrozenProperty) {
  EXPECT_EQ(Set("f", "2"), TypeErr("proxy set trap returned true for a non-writable, non-configurable property"));
  EXPECT_EQ(Set("f", "1"), "true");
  EXPECT_EQ(Set("c", "2"), "true");
  // A trap's false is a TypeError of strict code alone.
  EXPECT_EQ(Js("var p = new Proxy({}, {set: function () { return false; }}); p.x = 1; "
               "(function () { 'use strict'; p.x = 1; })(); r = 'no';").substr(0, 9),
      "TypeError");
}

TEST(ProxyInvariant, SetStoresNothingThroughAnAccessorWithoutASetter) {
  EXPECT_EQ(Set("s", "2"), TypeErr("proxy set trap returned true for a non-configurable accessor with no setter"));
  EXPECT_EQ(Set("g", "2"), "true");
}

/* ---- [[Delete]] -------------------------------------------------------------------------------------------------- */

static std::string Delete(const std::string & setup, const std::string & on, const std::string & key) {
  return Js(setup + "r = delete new Proxy(" + on + ", {deleteProperty: function () { return true; }})." + key + ";");
}

TEST(ProxyInvariant, DeleteDoesNotReportANonConfigurablePropertyGone) {
  EXPECT_EQ(Delete(target, "t", "f"), TypeErr("proxy deleteProperty trap returned true for a non-configurable property"));
  EXPECT_EQ(Delete(target, "t", "c"), "true");
  EXPECT_EQ(Delete(target, "t", "absent"), "true");
}

TEST(ProxyInvariant, DeleteDoesNotReportAPropertyOfANonExtensibleTargetGone) {
  EXPECT_EQ(Delete(closed, "n", "c"),
      TypeErr("proxy deleteProperty trap returned true for a property of a non-extensible target"));
  EXPECT_EQ(Delete(closed, "n", "x"), "true");
}

/* ---- [[OwnPropertyKeys]] ----------------------------------------------------------------------------------------- */

static std::string Keys(const std::string & setup, const std::string & on, const std::string & answer) {
  return Js(setup + "r = Reflect.ownKeys(new Proxy(" + on + ", {ownKeys: function () { return " + answer +
      "; }})).join();");
}

TEST(ProxyInvariant, OwnKeysGivesAnObject) {
  EXPECT_EQ(Keys("", "{}", "'ab'").substr(0, 9), "TypeError");
  EXPECT_EQ(Keys("", "{}", "{length: 2, 0: 'a', 1: 'b'}"), "a,b");
}

TEST(ProxyInvariant, OwnKeysGivesStringsAndSymbols) {
  EXPECT_EQ(Keys("", "{}", "[1]"), TypeErr("proxy ownKeys trap returned an element that is not a string or a symbol"));
  EXPECT_EQ(Keys("", "{}", "['1', Symbol.iterator].slice === undefined ? ['1'] : ['1']"), "1");
}

TEST(ProxyInvariant, OwnKeysGivesEachKeyOnce) {
  EXPECT_EQ(Keys("", "{}", "['a', 'a']"), TypeErr("proxy ownKeys trap returned a key twice"));
  EXPECT_EQ(Keys("var s = Symbol(); ", "{}", "[s, s]"), TypeErr("proxy ownKeys trap returned a key twice"));
  // Two symbols of one description are two keys, and "__proto__" is a key like any other.
  EXPECT_EQ(Keys("", "{}", "[Symbol('d'), Symbol('d'), '__proto__', 'toString']").substr(0, 4), "Type");
  EXPECT_EQ(Js("r = Reflect.ownKeys(new Proxy({}, {ownKeys: function () { return [Symbol('d'), Symbol('d'), "
               "'__proto__', 'toString']; }})).length;"),
      "4");
}

TEST(ProxyInvariant, OwnKeysListsEveryNonConfigurableProperty) {
  EXPECT_EQ(Keys(target, "t", "['c', 'g', 's']"),
      TypeErr("proxy ownKeys trap result lacks a non-configurable property"));
  EXPECT_EQ(Keys(target, "t", "['s', 'g', 'f', 'more']"), "s,g,f,more");
}

TEST(ProxyInvariant, OwnKeysListsEveryPropertyOfANonExtensibleTarget) {
  EXPECT_EQ(Keys(closed, "n", "[]"), TypeErr("proxy ownKeys trap result lacks a property of a non-extensible target"));
  EXPECT_EQ(Keys(closed, "n", "['c']"), "c");
}

TEST(ProxyInvariant, OwnKeysAddsNoKeyToANonExtensibleTarget) {
  EXPECT_EQ(Keys(closed, "n", "['c', 'd']"),
      TypeErr("proxy ownKeys trap result has a key a non-extensible target lacks"));
}

/* ---- [[Call]] and [[Construct]] ---------------------------------------------------------------------------------- */

TEST(ProxyInvariant, ConstructTrapGivesAnObject) {
  EXPECT_EQ(Js("function F() {} r = new (new Proxy(F, {construct: function () { return 1; }}))();"),
      TypeErr("proxy construct trap returned a value that is not an object"));
  EXPECT_EQ(Js("function F() {} r = new (new Proxy(F, {construct: function () { return {v: 7}; }}))().v;"), "7");
}

TEST(Proxy, IsCallableAndConstructibleAsItsTargetIs) {
  EXPECT_EQ(Js("r = typeof new Proxy({}, {apply: function () { return 1; }});"), "object");
  EXPECT_EQ(Js("new Proxy({}, {apply: function () { return 1; }})(); r = 'no';").substr(0, 9), "TypeError");
  EXPECT_EQ(Js("var a = new Proxy(x => x, {construct: function () { return {}; }}); new a(); r = 'no';").substr(0, 9),
      "TypeError");
  EXPECT_EQ(Js("var a = new Proxy(x => x, {}); r = typeof a + a(3);"), "function3");
}

TEST(Proxy, TrapsReceiveTheHandlerTheTargetAndTheArguments) {
  EXPECT_EQ(Js("var log = ''; var t = function () {}; var h = {apply: function (a, self, args) { "
               "log = [this === h, a === t, self.n, args.length, args[0], args[1], Array.isArray(args)].join(); }}; "
               "new Proxy(t, h).call({n: 5}, 1, 2); r = log;"),
      "true,true,5,2,1,2,true");
  EXPECT_EQ(Js("var seen; var t = function () {}; var p = new Proxy(t, {construct: function (a, args, nt) { "
               "seen = [a === t, args.length, nt === p].join(); return {}; }}); new p(1, 2, 3); r = seen;"),
      "true,3,true");
  // A property key is a String or a Symbol, an array index too.
  EXPECT_EQ(Js("var seen = []; var p = new Proxy([], {get: function (t, k, receiver) { seen.push(typeof k + ':' + "
               "String(k) + ':' + (receiver === p)); return 0; }}); p[0]; p.x; p[Symbol.iterator]; r = seen.join();"),
      "string:0:true,string:x:true,symbol:Symbol(Symbol.iterator):true");
}

/* ---- Revocation and traps that are no function ------------------------------------------------------------------- */

// Each operation, the trap it looks up, and a target it applies to.
struct Operation {
  const char * trap;
  const char * operation;
};
static const Operation operations[] = {
    {"getPrototypeOf", "Reflect.getPrototypeOf(p)"},
    {"setPrototypeOf", "Reflect.setPrototypeOf(p, null)"},
    {"isExtensible", "Reflect.isExtensible(p)"},
    {"preventExtensions", "Reflect.preventExtensions(p)"},
    {"getOwnPropertyDescriptor", "Reflect.getOwnPropertyDescriptor(p, 'x')"},
    {"defineProperty", "Reflect.defineProperty(p, 'x', {value: 1, configurable: true})"},
    {"has", "'x' in p"},
    {"get", "p.x"},
    {"set", "p.x = 1"},
    {"deleteProperty", "delete p.x"},
    {"ownKeys", "Reflect.ownKeys(p)"},
    {"apply", "p()"},
    {"construct", "new p()"},
};

TEST(Proxy, ARevokedProxyRefusesEveryOperation) {
  for (const Operation & o : operations) {
    SCOPED_TRACE(o.trap);
    EXPECT_EQ(Js(std::string("var v = Proxy.revocable(function () {}, {}); var p = v.proxy; v.revoke(); v.revoke(); ") +
                  o.operation + "; r = 'no';"),
        revoked);
  }
}

TEST(Proxy, ATrapThatIsNoFunctionIsATypeError) {
  for (const Operation & o : operations) {
    SCOPED_TRACE(o.trap);
    EXPECT_EQ(Js(std::string("var p = new Proxy(function () {}, {") + o.trap + ": 1}); " + o.operation + "; r = 'no';")
                  .substr(0, 9),
        "TypeError");
  }
}

// The handler and the target are read before the trap is looked up (clauses 10.5.1 to 10.5.13, their first steps), so
// a proxy revoked by the lookup or by the trap still finishes the operation it was in, and refuses the next.
TEST(Proxy, ATrapThatRevokesItsOwnProxyFinishesItsOperation) {
  for (const Operation & o : operations) {
    SCOPED_TRACE(o.trap);
    const std::string name = o.trap;
    const std::string answer = name == "getPrototypeOf" ? "null" : name == "isExtensible" ? "true"
        : name == "preventExtensions" || name == "getOwnPropertyDescriptor" ? "undefined"
        : name == "ownKeys" ? "['length', 'name', 'arguments', 'caller', 'prototype']" : name == "construct" ? "{}" : "false";
    const std::string body = "var v; var h = {" + name + ": function () { v.revoke(); return " + answer +
        "; }}; v = Proxy.revocable(function () {}, h); var p = v.proxy; " + o.operation + "; var first = 'done'; " +
        o.operation + "; r = 'no';";
    EXPECT_EQ(Js("var first; try { " + body + " } catch (e) { r = first + ' ' + e.message; }"),
        "done Cannot perform an operation on a proxy that has been revoked");
    // Revoked while the handler is asked for the trap, which is then absent: the operation reaches the target. Two come
    // back to the proxy and find it revoked: a [[Set]], whose receiver it is (OrdinarySetWithOwnDescriptor), and a
    // [[Construct]], whose new target it is (GetPrototypeFromConstructor).
    const char * then = name == "set" || name == "construct" ? revoked : "done";
    EXPECT_EQ(Js("var first; var v; var h = {get " + name + "() { v.revoke(); return undefined; }}; "
                 "v = Proxy.revocable(function () {}, h); var p = v.proxy; " + o.operation + "; first = 'done'; r = first;"),
        then);
  }
}

TEST(Proxy, IsNotAFunctionWithoutNewAndTakesObjectsOnly) {
  EXPECT_EQ(Js("Proxy({}, {});"), TypeErr("Constructor Proxy requires 'new'"));
  EXPECT_EQ(Js("new Proxy(1, {});").substr(0, 9), "TypeError");
  EXPECT_EQ(Js("new Proxy({}, null);").substr(0, 9), "TypeError");
  EXPECT_EQ(Js("Proxy.revocable({}, 'h');").substr(0, 9), "TypeError");
  EXPECT_EQ(Js("var v = Proxy.revocable({a: 1}, {}); r = [Object.keys(v).join(), v.proxy.a, v.revoke.length, "
               "v.revoke.name === '', v.revoke()].join();"),
      "proxy,revoke,1,0,true,");
}

TEST(Proxy, IsArrayLooksThroughAChainOfProxies) {
  EXPECT_EQ(Js("var p = new Proxy(new Proxy([], {}), {}); r = [Array.isArray(p), Object.prototype.toString.call(p)].join();"),
      "true,[object Array]");
  EXPECT_EQ(Js("var v = Proxy.revocable([], {}); var p = new Proxy(v.proxy, {}); v.revoke(); r = Array.isArray(p);"),
      revoked);
  EXPECT_EQ(Js("var v = Proxy.revocable([], {}); v.revoke(); r = Object.prototype.toString.call(v.proxy);"), revoked);
}

/* ---- Recursion --------------------------------------------------------------------------------------------------- */

// A chain of proxies is walked a guest frame at a level, with no C recursion (Eval asserts that no poll saw a declared
// C segment), so the call-depth cap bounds it as it bounds plain recursion: the deepest chain an operation gets through
// is as long as the deepest recursion, and one proxy more is the same catchable RangeError.
TEST(Proxy, AChainIsBoundedByTheGuestDepthAlone) {
  const uint64_t cap = 100;
  WorldConfig config;
  config.engine_options = [=](GRCORE_Options * o) {
    ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_CALL_DEPTH, cap), GLECMA_OK);
  };
  auto run = [&](const std::string & body) {
    Machine m(config);
    return Eval(m, "var r; try { " + body + " } catch (e) { r = e.constructor.name; } String(r);");
  };
  // The script is one frame of the cap; `f(n)` is n + 1 more, and a chain of n proxies n more.
  const std::string f = "function f(n) { return n ? f(n - 1) : 'ok'; } ";
  EXPECT_EQ(run(f + "r = f(" + std::to_string(cap - 2) + ");"), "ok");
  EXPECT_EQ(run(f + "r = f(" + std::to_string(cap - 1) + ");"), "RangeError");
  auto chain = [&](uint64_t n, const std::string & operation) {
    return run("var p = {v: 'ok'}; for (var i = 0; i < " + std::to_string(n) + "; i++) p = new Proxy(p, {}); r = " +
        operation + ";");
  };
  // An operator of the language holds no frame of its own.
  for (const char * operation : {"p.v", "'v' in p && 'ok'", "delete p.v && 'ok'"}) {
    SCOPED_TRACE(operation);
    EXPECT_EQ(chain(cap - 1, operation), "ok");
    EXPECT_EQ(chain(cap, operation), "RangeError");
  }
  // A built-in function is one frame more, as it is over a recursion.
  for (const char * operation : {"Reflect.isExtensible(p) && 'ok'", "Object.getPrototypeOf(p) === Object.prototype && 'ok'"}) {
    SCOPED_TRACE(operation);
    EXPECT_EQ(chain(cap - 2, operation), "ok");
    EXPECT_EQ(chain(cap - 1, operation), "RangeError");
  }
  // A [[Set]] walks the chain down, and then, the chain being its receiver, walks it again from the bottom: it is as
  // deep as both walks.
  EXPECT_EQ(chain(cap / 3, "Reflect.set(p, 'w', 1) && 'ok'"), "ok");
  EXPECT_EQ(chain(cap / 2 + 2, "Reflect.set(p, 'w', 1) && 'ok'"), "RangeError");
  // IsArray walks a chain in a loop, and takes no frame at all.
  EXPECT_EQ(run("var p = []; for (var i = 0; i < 5000; i++) p = new Proxy(p, {}); r = Array.isArray(p);"), "true");
}

/* ---- Other places a proxy stands ---------------------------------------------------------------------------------- */

TEST(Proxy, StandsAsAPrototypeAReceiverAnIterableAndAnArrayLike) {
  EXPECT_EQ(Js("var seen; var proto = new Proxy({}, {get: function (t, k, receiver) { seen = receiver; return k; }}); "
               "var o = Object.create(proto); r = o.abc + ' ' + (seen === o);"),
      "abc true");
  EXPECT_EQ(Js("var p = new Proxy([1, 2, 3], {}); var sum = 0; for (var x of p) sum += x; var a; "
               "r = sum + ' ' + (function () { return arguments.length; }).apply(null, p);"),
      "6 3");
  EXPECT_EQ(Js("var p = new Proxy({length: 2, 0: 'a', 1: 'b'}, {}); "
               "r = Reflect.apply(function (x, y) { return x + y; }, null, p);"),
      "ab");
  EXPECT_EQ(Js("class B { constructor() { this.b = 1; } } var P = new Proxy(B, {}); class D extends P {} "
               "var d = new D(); r = [d.b, d instanceof B, d instanceof D].join();"),
      "1,true,true");
  EXPECT_EQ(Js("var o = {a: 1}; var h = new Proxy({}, {get: function (t, trap) { return trap === 'get' ? "
               "function () { return 'meta'; } : undefined; }}); r = new Proxy(o, h).a;"),
      "meta");
}

/* ---- Truthful traps ------------------------------------------------------------------------------------------------ */

// Random operations on an object and on a proxy of its twin whose every trap forwards with Reflect: no invariant
// refuses a truthful answer, and the two stay the same object to every question. The generator is written in the
// program, so a failure is reproduced by the seed it prints.
// Twelve seeds of ten rounds, each a test of its own, so that a torture gate can cut the suite into arms
// (TORTURE_SHARDS_testProxy).
class ProxyTruthful : public ::testing::TestWithParam<int> {};

TEST_P(ProxyTruthful, TrapsAreNeverRefusedAndChangeNothing) {
  const std::string program =
      "var x = SEED; function rnd(n) { x = (x * 48271) % 2147483647; return x % n; } "
      "var keys = ['a', 'b', '0', 'length', Symbol.for('s')]; "
      "var handler = {}; var traps = Reflect.ownKeys(Reflect); "
      "for (var t of traps) if (t !== Symbol.toStringTag) handler[t] = Reflect[t]; "
      "function show(v) { if (v === undefined || v === null || typeof v !== 'object') return String(v); "
      "  var s = ''; for (var k of ['value', 'writable', 'enumerable', 'configurable', 'get', 'set']) "
      "  if (k in v) s += k + '=' + typeof v[k] + (typeof v[k] === 'function' ? '' : String(v[k])) + ' '; return s; } "
      "function getter() { return 7; } function setter(v) {} "
      "function step(o, op, k, v, flags) { switch (op) { "
      "  case 0: var d = {}; if (flags & 1) d.value = v; if (flags & 2) d.writable = !!(flags & 4); "
      "    if (flags & 8) d.enumerable = !!(flags & 16); if (flags & 32) d.configurable = !!(flags & 64); "
      "    if ((flags & 3) === 0 && flags & 128) { d.get = flags & 256 ? getter : undefined; "
      "      if (flags & 512) d.set = setter; } return Reflect.defineProperty(o, k, d); "
      "  case 1: return Reflect.deleteProperty(o, k); "
      "  case 2: return Reflect.get(o, k); "
      "  case 3: return Reflect.set(o, k, v); "
      "  case 4: return k in o; "
      "  case 5: return show(Reflect.getOwnPropertyDescriptor(o, k)); "
      "  case 6: return Reflect.ownKeys(o).length; "
      "  case 7: return Reflect.getPrototypeOf(o) === null; "
      "  case 8: return Reflect.setPrototypeOf(o, flags & 1 ? null : Object.prototype); "
      "  case 9: return flags % 16 === 0 ? Reflect.preventExtensions(o) : Reflect.isExtensible(o); "
      "  default: return flags % 8 === 0 ? (Object.freeze(o), 'frozen') : Object.isFrozen(o); } } "
      "var bad = ''; var done = 0; "
      "for (var round = 0; round < 10 && !bad; round++) { var plain = {}; var p = new Proxy({}, handler); "
      "  for (var i = 0; i < 60 && !bad; i++) { var op = rnd(11), k = keys[rnd(keys.length)], v = rnd(3), flags = rnd(1024); "
      "    var one, two; try { one = String(step(plain, op, k, v, flags)); } catch (e) { one = e.constructor.name; } "
      "    try { two = String(step(p, op, k, v, flags)); } catch (e) { two = e.constructor.name + ' ' + e.message; } "
      "    if (one !== two) bad = 'round ' + round + ' step ' + i + ' op ' + op + ': ' + one + ' / ' + two; done++; } } "
      "r = bad || done;";
  std::string body = program;
  body.replace(body.find("SEED"), 4, std::to_string(GetParam()));
  EXPECT_EQ(Js(body), "600");
}

INSTANTIATE_TEST_SUITE_P(Seeds, ProxyTruthful,
    ::testing::Values(1, 7, 113, 4099, 20260, 65537, 250007, 999983, 5000011, 40000003, 700000001, 2000000011));

/* ---- Realms ------------------------------------------------------------------------------------------------------ */

// Runs `setup` in a second realm, gives the first realm's global object the second's global object as `B`, and runs
// `body` in the first.
static std::string InTwoRealms(const std::string & setup, const std::string & body) {
  Machine m;
  GLECMA_Handle first = m.realm, second = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
  m.realm = second;
  EXPECT_EQ(glecma_realm_set_current(m.w.agent, second, nullptr), GLECMA_OK);
  Eval(m, setup + " 0;");
  GLECMA_Handle theirs = GLECMA_NO_HANDLE, ours = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_realm_global_object(m.w.agent, second, &theirs, nullptr), GLECMA_OK);
  m.realm = first;
  EXPECT_EQ(glecma_realm_set_current(m.w.agent, first, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_realm_global_object(m.w.agent, first, &ours, nullptr), GLECMA_OK);
  EXPECT_TRUE(define(m.w.agent, ours, name_key(m.w.agent, "B"), data_desc(theirs)));
  return Eval(m, "var r; try { " + body + " } catch (e) { r = e.constructor.name + ': ' + e.message; } String(r);");
}

TEST(Realm, AScriptFunctionRunsInItsOwnRealm) {
  const std::string setup = "var mk = function () { return []; }; var self = function () { return this; }; "
      "var bad = function () { null.x; }; var keys = Object.keys; var Ctor = function () {};";
  EXPECT_EQ(InTwoRealms(setup, "r = [B.mk() instanceof B.Array, B.mk() instanceof Array, B.self() === B].join();"),
      "true,false,true");
  EXPECT_EQ(InTwoRealms(setup, "try { B.bad(); } catch (e) { r = [e instanceof B.TypeError, e instanceof TypeError].join(); }"),
      "true,false");
  EXPECT_EQ(InTwoRealms(setup, "r = [Object.getPrototypeOf(B.keys({})) === B.Array.prototype, "
                               "Object.getPrototypeOf(new B.Ctor()) === B.Ctor.prototype].join();"),
      "true,true");
  // The caller's realm is back after the call returns and after it throws.
  EXPECT_EQ(InTwoRealms(setup, "B.mk(); try { B.bad(); } catch (e) {} r = [[] instanceof Array, "
                               "Object.getPrototypeOf(Object.keys({})) === Array.prototype].join();"),
      "true,true");
}

// GetPrototypeFromConstructor (clause 10.1.14): a new target whose `prototype` is no object gives the intrinsic of its
// own realm, found through a bound function and a proxy (GetFunctionRealm, clause 7.3.24).
TEST(Realm, APrototypeThatIsNoObjectGivesTheIntrinsicOfTheNewTargetsRealm) {
  const std::string setup = "var N = new Function(); N.prototype = null;";
  const std::string targets = "var bound = B.N.bind(null); var wrapped = new Proxy(B.N, {}); var found = ''; "
      "for (var t of [B.N, bound, wrapped]) { found += ";
  EXPECT_EQ(InTwoRealms(setup, targets + "Object.getPrototypeOf(Reflect.construct(function () {}, [], t)) === "
                                         "B.Object.prototype; } r = found;"),
      "truetruetrue");
  EXPECT_EQ(InTwoRealms(setup, targets + "Object.getPrototypeOf(Reflect.construct(Error, [], t)) === "
                                         "B.Error.prototype; } r = found;"),
      "truetruetrue");
  EXPECT_EQ(InTwoRealms(setup, "var v; var p = Proxy.revocable(B.N, {get: function () { v.revoke(); }}); v = p; "
                               "Reflect.construct(Error, [], p.proxy);"),
      "TypeError: Cannot perform an operation on a proxy that has been revoked");
}

TEST(Realm, CallingAClassOfAnotherRealmThrowsThatRealmsTypeError) {
  const std::string setup = "var C = function () { return class {}; }();";
  EXPECT_EQ(InTwoRealms(setup, "try { B.C(); r = 'called'; } catch (e) { r = [e instanceof B.TypeError, "
                               "e instanceof TypeError].join(); } r += '/' + ([] instanceof Array);"),
      "true,false/true");
}

TEST(Realm, ObjectPrototypeKeepsItsNullPrototype) {
  EXPECT_EQ(InTwoRealms("", "r = [Reflect.setPrototypeOf(Object.prototype, {}), Reflect.setPrototypeOf(Object.prototype, null), "
                            "Reflect.setPrototypeOf(B.Object.prototype, {}), Object.getPrototypeOf(Object.prototype)].join();"),
      "false,true,false,");
  EXPECT_EQ(Js("Object.prototype.__proto__ = {}; r = 'set';").substr(0, 10), "TypeError:");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
