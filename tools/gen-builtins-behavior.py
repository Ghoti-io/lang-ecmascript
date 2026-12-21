#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
#
# Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License version 3
# as published by the Free Software Foundation.
#
# Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
# General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
"""Programs that exercise the built-ins the property tables hold, for the differential with Node.

A program calls built functions over a pool of operands (primitives, arrays with holes, objects whose getters,
valueOf and toString log that they were asked, functions that log), reads the descriptor of built properties and of the
own properties of what a call made, lists a result's enumerable keys, and orders jobs through Promise. Each logs what
it saw into one string; the program's last expression is a promise of that string, so the jobs the program queued have
run. The same seed gives the same programs. Only names the tables hold are used
(tests/data-edition-properties.tsv, rows marked built), so a program of this generator never asks this library for
something it has not built.

Some programs hand a built a proxy whose every trap records that it ran, and with what, before it forwards: the trace
then holds which internal methods the built used and in what order. The fixed programs include one over every internal
method, and one whose traps lie in each way an invariant of the edition refuses.

Usage: gen-builtins-behavior.py --out DIR --count N --seed S [--root DIR]
"""
import argparse
import os
import random

HERE = os.path.dirname(os.path.abspath(__file__))

# Operands, as source. A logging operand says which of its members was asked for, so the order of the asking is in the trace.
OPERANDS = (
    "undefined", "null", "true", "false", "0", "-0", "1", "2.5", "NaN", "Infinity", "-1", '""', '"abc"', '"12"', '"-3"',
    "10n", "({})", "[1, 2, 3]", "[, 2]", '[]', 'new Error("m")', "new Number(5)", 'new String("ab")', "new Boolean(false)",
    "Symbol.iterator", "Symbol.toPrimitive",
    '({valueOf: function () { __log("valueOf"); return 2; }, toString: function () { __log("toString"); return "k"; }})',
    '({get length() { __log("length"); return 2; }, get 0() { __log("0"); return "a"; }, 1: "b"})',
    '({get name() { __log("name"); return "N"; }, get message() { __log("message"); return "M"; }})',
    '({get then() { __log("then"); return function (r) { __log("called"); r(7); }; }})',
    # One of each mode: a sloppy function has own caller and arguments, a strict one has not.
    '(function f(a, b) { __log("fn " + arguments.length); return a; })',
    '(function () { "use strict"; __log("this " + typeof this); return this; })',
    '(function g() { __log("caller " + typeof g.caller + " " + (g.arguments === null)); return 1; })',
    '({[Symbol.toPrimitive]: function (hint) { __log("hint " + hint); return 3; }})',
)

# How a result is written into the trace. It uses only what the tables hold.
def prune(root, built):
    """The program's first lines: delete every configurable own property of the objects the programs touch that the tables do not hold, so that both engines offer
    the same surface and a conversion that falls back on a method takes the same path in each."""
    keep = {}
    for holder, prop in built:
        keep.setdefault(holder, []).append(prop)
    lines = ["if (typeof Reflect === \"object\") {", "  var __keep = ["]
    for holder in sorted(keep):
        if holder == "globalThis":
            continue
        # The restricted properties of Function.prototype (clause 10.2.4) are the edition's and in no property table.
        extra = ['"caller"', '"arguments"'] if holder == "Function.prototype" else []
        # The stack extension's two properties, which the tables hold and the edition's inventory does not.
        extra += ['"captureStackTrace"', '"stackTraceLimit"'] if holder == "Error" else []
        lines.append("    [%s, [%s]]," % (holder, ", ".join(keep[holder] + extra)))
    lines += ["  ];",
              "  for (var __h = 0; __h < __keep.length; __h++) {",
              "    var __o = __keep[__h][0], __ks = Reflect.ownKeys(__o);",
              "    for (var __k = 0; __k < __ks.length; __k++) {",
              "      var __key = __ks[__k];",
              "      var __kept = __key === \"length\" || __key === \"name\";",
              "      for (var __j = 0; __j < __keep[__h][1].length; __j++) if (__keep[__h][1][__j] === __key) __kept = true;",
              "      if (!__kept) delete __o[__key];",
              "    }",
              "  }",
              "}"]
    return "\n".join(lines) + "\n"


PRELUDE = r'''
// Set while a result is written out: what the writing asks of a proxy is not the built-in's doing, and for-in over one is
// in an order the edition leaves to the engine.
var __quiet = 0;
function __fmt(v, depth) {
  __quiet++;
  try { return __fmtValue(v, depth); }
  finally { __quiet--; }
}
function __fmtValue(v, depth) {
  if (v === undefined) return "u";
  if (v === null) return "null";
  var t = typeof v;
  if (t === "string") return "s:" + v;
  if (t === "number") return "d:" + (v === 0 && 1 / v < 0 ? "-0" : v);
  if (t === "boolean") return "b:" + v;
  if (t === "bigint") return "g:" + BigInt.prototype.toString.call(v);
  if (t === "symbol") return "y";
  if (t === "function") return "f:" + v.name + "/" + v.length;
  if (v === globalThis) return "global";
  var s = "o:" + Object.prototype.toString.call(v);
  if (depth > 0) return s;
  var keys = "";
  for (var k in v) keys = keys + k + ",";
  if (Array.isArray(v)) {
    s = s + "[";
    for (var i = 0; i < v.length; i++) s = s + (i in v ? __fmt(v[i], 1) : "hole") + ";";
    s = s + "]";
  }
  return s + "{" + keys + "}";
}
function __own(o, k) {
  var d = Object.getOwnPropertyDescriptor(o, k);
  if (d === undefined) { __log("none"); return; }
  if (d.get !== undefined || d.set !== undefined) {
    __log("acc " + (d.get !== undefined) + " " + (d.set !== undefined) + " " + d.enumerable + " " + d.configurable);
  } else {
    __log("data " + d.writable + " " + d.enumerable + " " + d.configurable + " " + __fmt(d.value, 1));
  }
}
function __run(f) {
  try { __log(__fmt(f(), 0)); }
  catch (e) { __log("E:" + (e !== null && typeof e === "object" && typeof e.constructor === "function" ? e.constructor.name : __fmt(e, 1))); }
}
'''


# The trap recorder. A value is written without being asked anything, since asking a proxy would record a trap of its
# own: a primitive as itself, an object as its kind, and the descriptor a defineProperty trap is handed by its members
# (the engine made it, so reading them asks nothing).
RECORDER = r'''
function __brief(v) {
  if (v !== null && (typeof v === "object" || typeof v === "function")) return typeof v;
  if (typeof v === "symbol") return "y";
  return __fmt(v, 1);
}
var __traps = ["getPrototypeOf", "setPrototypeOf", "isExtensible", "preventExtensions", "getOwnPropertyDescriptor",
  "defineProperty", "has", "get", "set", "deleteProperty", "ownKeys", "apply", "construct"];
function __handler(lies) {
  var h = {};
  for (var i = 0; i < __traps.length; i++) {
    (function (name) {
      h[name] = function () {
        var line = name;
        for (var a = 1; a < arguments.length; a++) {
          line = line + " " + __brief(arguments[a]);
          if (name === "defineProperty" && a === 2) {
            for (var k in arguments[a]) line = line + " " + k + "=" + __brief(arguments[a][k]);
          }
        }
        if (__quiet === 0) __log(line);
        if (lies !== undefined && name in lies) return lies[name];
        return Reflect[name].apply(null, arguments);
      };
    })(__traps[i]);
  }
  return h;
}
function __proxy(target, lies) { return new Proxy(target, __handler(lies)); }
'''

# Targets a recorder stands in front of. None is an Error: its `stack` is an extension, a data property in one engine and
# an accessor in the other.
TARGETS = (
    "({a: 1, b: [2], length: 2, 0: 3, 1: 4})", "[1, 2, 3]", "[, 2]", "new Boolean(true)", "new String('ab')",
    "({get x() { __log('x'); return 1; }, message: 'm', name: 'N'})",
    '(function f(a, b) { "use strict"; return arguments.length; })',
    "Object.freeze({a: 1, b: 2})", "Object.preventExtensions([1])",
)

# Each internal method, on the proxy `p`.
PROXY_OPERATIONS = (
    "Object.getPrototypeOf(p)", "Reflect.setPrototypeOf(p, null)", "Object.isExtensible(p)",
    "Reflect.preventExtensions(p)", "Object.getOwnPropertyDescriptor(p, 'a')",
    "Reflect.defineProperty(p, 'a', {value: 9, configurable: true})", "'a' in p", "p.a", "Reflect.set(p, 'a', 8)",
    "delete p.a", "Reflect.ownKeys(p)", "Object.keys(p)", "Object.freeze(p)", "Object.isSealed(p)",
    "Object.assign({}, p)", "Object.entries(p)", "Array.isArray(p)", "Object.prototype.toString.call(p)",
    "p instanceof Object", "Object.create(p).a", "typeof p", "p(1, 2)", "new p(1)",
)

# The answers that break an invariant, or keep it, over a fixed, a closed and an open target.
LIES = (
    "{getPrototypeOf: 1}", "{getPrototypeOf: null}", "{getPrototypeOf: Array.prototype}", "{setPrototypeOf: true}",
    "{isExtensible: true}", "{isExtensible: false}", "{preventExtensions: true}",
    "{getOwnPropertyDescriptor: undefined}", "{getOwnPropertyDescriptor: 1}",
    "{getOwnPropertyDescriptor: {value: 1, configurable: true}}", "{getOwnPropertyDescriptor: {value: 1}}",
    "{getOwnPropertyDescriptor: {value: 2, writable: true}}", "{defineProperty: true}", "{has: false}",
    "{get: 2}", "{set: true}", "{deleteProperty: true}", "{ownKeys: []}", "{ownKeys: ['a']}", "{ownKeys: ['a', 'a']}",
    "{ownKeys: [1]}", "{ownKeys: ['a', 'b', 'c']}", "{ownKeys: 1}", "{construct: 1}",
)
LIED_TO = (
    "Object.defineProperty({}, 'a', {value: 1})", "Object.preventExtensions({a: 1, b: 2})", "({a: 1})",
    "Object.defineProperty({}, 'a', {value: 1, writable: true})",
    "Object.defineProperty({}, 'a', {get: undefined})", '(function () { "use strict"; })',
)


def read_built(root):
    """(callables, data): the built functions as (source expression, key) and the built properties as (holder, key)."""
    holders = {"Global": "globalThis", "%StringIteratorPrototype%": "Object.getPrototypeOf(String.prototype[Symbol.iterator].call(''))",
               "%ArrayIteratorPrototype%": "Object.getPrototypeOf([][Symbol.iterator]())",
               "Iterator.prototype": "Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]()))"}
    skip_owner = ("%AsyncIteratorPrototype%", "%AsyncFromSyncIteratorPrototype%", "%GeneratorPrototype%",
                  "%AsyncGeneratorPrototype%", "GeneratorFunction.prototype.prototype", "AsyncGeneratorFunction.prototype.prototype",
                  "GeneratorFunction.prototype", "AsyncGeneratorFunction.prototype", "AsyncFunction.prototype")
    functions, data = [], []
    with open(os.path.join(root, "tests", "data-edition-properties.tsv"), encoding="utf-8") as handle:
        next(handle)
        for line in handle:
            clause, owner, key, role, attrs, length, group, status = line.rstrip("\n").split("\t")
            if status != "built" or owner in skip_owner:
                continue
            holder = holders.get(owner, owner)
            prop = "Symbol." + key[2:] if key.startswith("@@") else '"%s"' % key
            data.append((holder, prop))
            if role == "DATA" and length != "-" and not (owner == "Global" and key in ("eval", "Function")):
                functions.append(("%s[%s]" % (holder, prop), owner, key))
    return functions, data


def read_absent(root):
    """holder -> the string keys the other engine has there that this library does not: properties of the edition not
    built yet, which a pruned program cannot delete when they are not configurable, and Node's Symbol.dispose pair,
    which the edition does not have."""
    absent = {"Symbol": ['"dispose"', '"asyncDispose"']}
    with open(os.path.join(root, "tests", "data-edition-properties.tsv"), encoding="utf-8") as handle:
        next(handle)
        for line in handle:
            _clause, owner, key, _role, _attrs, _length, _group, status = line.rstrip("\n").split("\t")
            if status != "built" and not key.startswith("@@"):
                absent.setdefault(owner, []).append('"%s"' % key)
    return absent


def program(rng, functions, data, pruned):
    lines = []
    for _ in range(rng.randint(3, 7)):
        kind = rng.random()
        if kind < 0.15:
            expr, owner, key = rng.choice(functions)
            args = ["__proxy(%s)" % rng.choice(TARGETS) if rng.random() < 0.6 else rng.choice(OPERANDS)
                    for _ in range(rng.randint(0, 3))]
            this = "__proxy(%s)" % rng.choice(TARGETS) if rng.random() < 0.7 else rng.choice(OPERANDS)
            lines.append("__run(function () { return (%s).call(%s); });" % (expr, ", ".join([this] + args)))
        elif kind < 0.6:
            expr, owner, key = rng.choice(functions)
            this = rng.choice(OPERANDS)
            args = [rng.choice(OPERANDS) for _ in range(rng.randint(0, 3))]
            if owner == "Global" or rng.random() < 0.15:
                lines.append("__run(function () { return new (%s)(%s); });" % (expr, ", ".join(args)))
            lines.append("__run(function () { return (%s).call(%s); });" % (expr, ", ".join([this] + args)))
        elif kind < 0.75:
            holder, prop = rng.choice(data)
            lines.append("__run(function () { __own(%s, %s); });" % (holder, prop))
        elif kind < 0.85:
            key = rng.choice(('"message"', '"name"', '"cause"', '"length"', '"0"'))
            args = rng.choice(OPERANDS)
            ctor = rng.choice(("Error", "TypeError", "Array", "Object", "String", "Number", "Boolean"))
            lines.append("__run(function () { __own(new %s(%s, {cause: 1}), %s); });" % (ctor, args, key))
        else:
            a, b = rng.choice(OPERANDS), rng.choice(OPERANDS)
            lines.append('__jobs = __jobs.then(function () { __log("t1"); return Promise.resolve(%s); })'
                         '.then(function (v) { __log("t2 " + __fmt(v, 1)); });' % a)
            lines.append('Promise.resolve(%s).then(function (v) { __log("u1 " + __fmt(v, 1)); }, '
                         'function (e) { __log("u2"); });' % b)
    return (pruned + PRELUDE + RECORDER + "var __jobs = Promise.resolve();\n" + "\n".join(lines) +
            "\nfor (var __i = 0; __i < 40; __i++) __jobs = __jobs.then(function () {});\n"
            "__jobs.then(function () { return __t; }, function (e) { return __t + \"REJECTED\"; });\n")


# The fixed programs, run whatever the seed: every intrinsic's own keys in their order with their attributes, and the
# order Object.keys and Object.entries give. `__o` is the object asked about. The global object is asked name by name
# (`__wanted`): a host adds to it, and the edition gives its properties no order.
OWN_KEYS = r'''__run(function () {
  var names = __wanted === null ? Object.getOwnPropertyNames(__o) : __wanted;
  var symbols = Object.getOwnPropertySymbols(__o);
  for (var i = 0; i < names.length; i++) {
    var wanted = true;
    for (var s = 0; s < __skip.length; s++) wanted = wanted && __skip[s] !== names[i];
    if (wanted) { __log(names[i]); __own(__o, names[i]); }
  }
  for (var k = 0; __wanted === null && k < symbols.length; k++) { __log(symbols[k].description); __own(__o, symbols[k]); }
  return 0;
});'''

ORDERED = (
    "({b: 1, a: 2, 10: 3, 2: 4, [Symbol.iterator]: 5, c: 6})",
    '({"4294967295": 1, "4294967294": 2, "-1": 3, "01": 4, "1": 5, "1.5": 6, "0": 7})',
    "(function () { var o = {a: 1, b: 2, c: 3}; delete o.b; o.b = 4; o[5] = 5; return o; })()",
    "(function () { var o = []; o[3] = 1; o.z = 2; o[1] = 3; return o; })()",
    "(function () { var o = {x: 1}; Object.defineProperty(o, 'hidden', {value: 2}); o.y = 3; return o; })()",
    "new String('ab')",
    "(function (a, b) { return arguments; })(1, 2)",
)

LIST = r'''__run(function () {
  var keys = Object.keys(__o), entries = Object.entries(__o), names = Object.getOwnPropertyNames(__o);
  var out = "";
  for (var i = 0; i < keys.length; i++) out = out + keys[i] + "|";
  out = out + "/";
  for (var j = 0; j < entries.length; j++) out = out + entries[j][0] + "=" + __fmt(entries[j][1], 1) + "|";
  out = out + "/";
  for (var k = 0; k < names.length; k++) out = out + names[k] + "|";
  return out;
});'''


# The own `caller` and `arguments` of a sloppy plain function: its shape, what a read answers from where, and what a
# call through each built-in that calls back reveals. A name, or null, is written; never a function of the engine.
LEGACY_PRELUDE = r'''
function __who(c) { return c === null ? "null" : typeof c === "function" ? "fn " + c.name : typeof c; }
function __cal() { __log("caller " + __who(__cal.caller)); return 0; }
function __shape(f) {
  var names = Object.getOwnPropertyNames(f), out = "";
  for (var i = 0; i < names.length; i++) out = out + names[i] + ",";
  __log(out);
  __own(f, "caller");
  __own(f, "arguments");
}
'''
LEGACY_KINDS = (
    "function f(a) {}", "function (a, b) {}", "Function('return 1')", "function (a = 1) {}", "function (...r) {}",
    "function () { 'use strict'; }", "() => 1", "({m() {}}).m", "function* () {}", "async function () {}",
    "async () => 1", "(class C {})", "(class C { m() {} }).prototype.m", "(function () {}).bind(1)", "Object.keys",
)
# Each is the body of a sloppy function `outer`, which the callee's `caller` is read under.
LEGACY_CALLS = (
    "__cal()", "__cal.call(null)", "__cal.apply(null, [1])", "__cal.apply(null, {length: 1})",
    "Reflect.apply(__cal, null, [])", "Reflect.construct(__cal, [])", "new __cal()", "__cal.bind(null)()",
    "new Proxy(__cal, {})()", "new Proxy(__cal, {apply: function trap(t) { return t(); }})()", "eval('__cal()')",
    "(0, eval)('__cal()')", "Function('return __cal()')()", "__cal(...[1])", "__cal`x`",
    "Object.groupBy([1], __cal)", "new Promise(__cal)", "String({toString: __cal})", "Number({valueOf: __cal})",
    "+{valueOf: __cal}", "`${{toString: __cal}}`", "({}) instanceof ({[Symbol.hasInstance]: __cal})",
    "Object.defineProperty({}, 'a', {get: __cal}).a", "Object.defineProperty({}, 'a', {set: __cal}).a = 1",
    "new Proxy({}, {get: __cal}).x", "'x' in new Proxy({}, {has: __cal})",
    "Reflect.get(Object.defineProperty({}, 'a', {get: __cal}), 'a')",
    "Object.assign({}, Object.defineProperty({}, 'a', {get: __cal, enumerable: true}))",
    "Object.entries(Object.defineProperty({}, 'a', {get: __cal, enumerable: true}))",
    "Object.defineProperties({}, Object.defineProperty({}, 'a', {get: __cal, enumerable: true}))",
    "new Error({toString: __cal})", "Symbol({toString: __cal})", "Array.prototype.push.call({length: {valueOf: __cal}}, 1)",
    "Array.prototype.join.call({length: 1, 0: {toString: __cal}})", "(() => __cal())()", "({m() { return __cal(); }}).m()",
    "(function* () { __cal(); })().next()", "(function () { 'use strict'; return __cal(); })()",
    "(function () { 'use strict'; return __cal.call(null); })()", "(function () { 'use strict'; return (() => __cal())(); })()",
)
LEGACY_ARGUMENTS = (
    "function a(x, y) { return a.arguments; } return a(1, 2, 3);", "function a(x, y) { return a.arguments; } return a(1);",
    "function a(x) { x = 9; return a.arguments; } return a(1);",
    "function a(x) { arguments[0] = 7; return [a.arguments[0], x]; } return a(1);",
    "function a(x) { var q = a.arguments; q[0] = 7; return [x, a.arguments[0], q === a.arguments]; } return a(1);",
    "function a(x) { var k = () => x; x = 5; return a.arguments; } return a(1);",
    "function a(x, ...r) { return a.arguments; } return a(1, 2, 3);",
    "function a() { var n = Object.getOwnPropertyNames(a.arguments); return n; } return a(1, 2);",
    "function a(x) { if (x > 0) return [a(x - 1), a.arguments[0]]; return a.arguments[0]; } return a(2);",
    "function a(x) { return a.arguments; } a(1); return [a.arguments, a.caller];",
    "function a(x) { var q = a.arguments; return [Object.prototype.toString.call(q), q.callee === a, q.length]; } return a(1);",
    "function a(x) { var s = ''; for (var v of a.arguments) s += v; for (v of arguments) s += v; return s; } return a(1, 2);",
    "function a(x) { 'use strict'; __own(arguments, Symbol.iterator); return [...arguments]; } return a(1, 2);",
    "function a(x) { __own(arguments, Symbol.iterator); __own(a.arguments, Symbol.iterator); } return a(1, 2);",
    "function a(x) { function x() {} return [typeof arguments[0], typeof a.arguments[0]]; } return a(1);",
    "function a(x) { function x() {} return typeof a.arguments[0]; } return a(1);",
    "function a(x) { function x() {} (() => x)(); return typeof a.arguments[0]; } return a(1);",
    "function a(x) { function x() {} arguments[0] = 5; return x; } return a(1);",
    "function a(x) { function x() {} x = 6; return arguments[0]; } return a(1);",
    "function a(x, x) { function x() {} return [typeof arguments[0], typeof arguments[1]]; } return a(1, 2);",
    "function a(x, y) { function y() {} return [typeof arguments[1], arguments.length, typeof y]; } return a(1);",
    "function a(x) { function x() {} eval('x = 4'); return arguments[0]; } return a(1);",
    "function a(x) { 'use strict'; function x() {} return [typeof arguments[0], typeof x]; } return a(1);",
    "function a(x, ...r) { function x() {} return [typeof arguments[0], typeof x]; } return a(1);",
    "function* a(x) { function x() {} yield typeof arguments[0]; } return a(1).next().value;",
    "function a(x) { a.caller = 1; return [a.caller === null, delete a.caller]; } return a(1);",
    "function a() { Object.defineProperty(a, 'caller', {value: null}); return 1; } function b() { return a(); } return b();",
)


def legacy_programs(pruned):
    shapes = "\n".join("__run(function () { __shape(%s); });" % ("(" + kind + ")") for kind in LEGACY_KINDS)
    calls = "\n".join("__run(function () { (function outer() { %s; })(); });" % call for call in LEGACY_CALLS)
    args = "\n".join("__run(function () { %s });" % body for body in LEGACY_ARGUMENTS)
    return [pruned + PRELUDE + LEGACY_PRELUDE + body + "\nPromise.resolve().then(function () { return __t; });\n"
            for body in (shapes, calls, args)]


def fixed_programs(data, pruned, absent):
    holders = {}
    for holder, prop in data:
        holders.setdefault(holder, []).append(prop)
    bodies = []
    for holder in sorted(holders):
        # Reflect too: it has no key but the names and its tag, and engines create them in different orders.
        wanted = ("[%s]" % ", ".join(p for p in holders[holder] if p.startswith('"'))
                  if holder in ("globalThis", "Reflect") else "null")
        skip = ", ".join(absent.get(holder, []))
        bodies.append("var __o = %s, __wanted = %s, __skip = [%s];\n%s" % (holder, wanted, skip, OWN_KEYS))
    bodies += ["var __o = %s;\n%s" % (source, LIST) for source in ORDERED]
    for target in TARGETS:
        bodies.append("\n".join("__run(function () { var p = __proxy(%s); return %s; });" % (target, operation)
                                for operation in PROXY_OPERATIONS))
    for target in LIED_TO:
        bodies.append("\n".join("__run(function () { var p = __proxy(%s, %s); return %s; });" % (target, lie, operation)
                                for lie in LIES for operation in PROXY_OPERATIONS if _asks(lie, operation)))
    return [pruned + PRELUDE + RECORDER + body + "\nPromise.resolve().then(function () { return __t; });\n"
            for body in bodies]


def _asks(lie, operation):
    """Whether the operation is one that the lying trap answers, so that the program holds no pair that only repeats
    the truthful one."""
    trap = lie[1:lie.index(":")]
    return operation in ASKS[trap]


ASKS = {
    "getPrototypeOf": ("Object.getPrototypeOf(p)", "p instanceof Object"),
    "setPrototypeOf": ("Reflect.setPrototypeOf(p, null)",),
    "isExtensible": ("Object.isExtensible(p)", "Object.isSealed(p)"),
    "preventExtensions": ("Reflect.preventExtensions(p)", "Object.freeze(p)"),
    "getOwnPropertyDescriptor": ("Object.getOwnPropertyDescriptor(p, 'a')", "Object.keys(p)", "Object.assign({}, p)"),
    "defineProperty": ("Reflect.defineProperty(p, 'a', {value: 9, configurable: true})", "Object.freeze(p)"),
    "has": ("'a' in p",),
    "get": ("p.a", "Object.assign({}, p)"),
    "set": ("Reflect.set(p, 'a', 8)",),
    "deleteProperty": ("delete p.a",),
    "ownKeys": ("Reflect.ownKeys(p)", "Object.keys(p)", "Object.freeze(p)"),
    "construct": ("new p(1)",),
}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", required=True)
    ap.add_argument("--count", type=int, default=400)
    ap.add_argument("--seed", type=int, default=262)
    ap.add_argument("--root", default=os.path.dirname(HERE))
    args = ap.parse_args()
    functions, data = read_built(args.root)
    if not functions or not data:
        raise SystemExit("gen-builtins-behavior: the inventory holds nothing built")
    os.makedirs(args.out, exist_ok=True)
    pruned = prune(args.root, data)
    for i in range(args.count):
        rng = random.Random("%d:%d" % (args.seed, i))
        with open(os.path.join(args.out, "%06d.js" % i), "w", encoding="utf-8") as handle:
            handle.write(program(rng, functions, data, pruned))
    for i, text in enumerate(fixed_programs(data, pruned, read_absent(args.root)) + legacy_programs(pruned), args.count):
        with open(os.path.join(args.out, "%06d.js" % i), "w", encoding="utf-8") as handle:
            handle.write(text)


main()
