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
method, and one whose traps lie in each way an invariant of the edition refuses. The last programs are generated
interleavings of promise jobs.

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
    r'"\ud83d\ude00 \u00df\ud800"', '"NFD"', '"b"', '({[Symbol.replace]: function (s, r) { __log("replace " + typeof s + typeof r); return "R"; }, toString: function () { __log("toString"); return "b"; }})',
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
PRUNED_END = "// The end of the pruning: a program's id is of what follows, so that a property more or less leaves it alone."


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
              "}", PRUNED_END]
    return "\n".join(lines) + "\n"


PRELUDE = r'''
// Set while a result is written out: what the writing asks of a proxy is not the built-in's doing, and for-in over one is
// in an order the edition leaves to the engine.
var __quiet = 0;
var __fround = Math.fround;
function __near(v) { return typeof v === "number" ? __fround(v) : v; }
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


# What the pinned Node lacks of what this library has: no program calls it, and it is deleted like the rest that only one has.
NODE_LACKS = {
    "Iterator": ("concat",), "Math": ("sumPrecise",),
    "Map.prototype": ("getOrInsert", "getOrInsertComputed"), "WeakMap.prototype": ("getOrInsert", "getOrInsertComputed"),
    "Uint8Array": ("fromBase64", "fromHex"), "Uint8Array.prototype": ("toBase64", "setFromBase64", "toHex", "setFromHex"),
}


def read_built(root):
    """(callables, data): the built functions as (source expression, key) and the built properties as (holder, key)."""
    holders = {"Global": "globalThis", "%StringIteratorPrototype%": "Object.getPrototypeOf(String.prototype[Symbol.iterator].call(''))",
               "%ArrayIteratorPrototype%": "Object.getPrototypeOf([][Symbol.iterator]())",
               "%MapIteratorPrototype%": "Object.getPrototypeOf(new Map().keys())",
               "%SetIteratorPrototype%": "Object.getPrototypeOf(new Set().keys())",
               "%TypedArray%": "Object.getPrototypeOf(Int8Array)",
               "%TypedArray%.prototype": "Object.getPrototypeOf(Int8Array).prototype",
               "%IteratorHelperPrototype%": "Object.getPrototypeOf([][Symbol.iterator]().take(1))",
               "%WrapForValidIteratorPrototype%": "Object.getPrototypeOf(Iterator.from({next: 1}))",
               "%RegExpStringIteratorPrototype%": "Object.getPrototypeOf(/a/[Symbol.matchAll](''))",
               "GeneratorFunction": "Object.getPrototypeOf(function* () {}).constructor",
               "GeneratorFunction.prototype": "Object.getPrototypeOf(function* () {})",
               "%GeneratorPrototype%": "Object.getPrototypeOf(function* () {}).prototype",
               "AsyncGeneratorFunction": "Object.getPrototypeOf(async function* () {}).constructor",
               "AsyncGeneratorFunction.prototype": "Object.getPrototypeOf(async function* () {})",
               "AsyncFunction": "Object.getPrototypeOf(async function () {}).constructor",
               "AsyncFunction.prototype": "Object.getPrototypeOf(async function () {})",
               "%AsyncGeneratorPrototype%": "Object.getPrototypeOf(async function* () {}).prototype",
               "%AsyncIteratorPrototype%": "Object.getPrototypeOf(Object.getPrototypeOf(async function* () {}).prototype)"}
    skip_owner = ("%AsyncFromSyncIteratorPrototype%",)  # no program can reach it
    functions, data = [], []
    with open(os.path.join(root, "documentation", "builtins-catalog.tsv"), encoding="utf-8") as handle:
        done = {row[0]: row[1] for row in (line.rstrip("\n").split("\t") for line in handle) if len(row) > 4 and row[4] == "done"}
    with open(os.path.join(root, "tests", "data-edition-properties.tsv"), encoding="utf-8") as handle:
        rows = [line.rstrip("\n").split("\t") for line in handle][1:]
    # Every holder of a group the catalog says is done has an expression: one of the table above, or the name of a global with
    # what follows it. A group without a property at all is the namespace's, whose objects are made by modules.
    global_names = {row[2] for row in rows if row[1] == "Global"}
    lost = sorted({row[1] for row in rows if row[6] in done and row[1] not in holders and row[1] not in skip_owner
                   and row[1].split(".")[0] not in global_names})
    lost += sorted("the group " + group for group in done if group != "NS" and not any(row[6] == group and row[7] == "built" for row in rows))
    if lost:
        raise SystemExit("gen-builtins-behavior: built, and no program can name it: %s" % ", ".join(lost))
    regexp_built = any(row[6] == "RX" and row[7] == "built" for row in rows)
    for clause, owner, key, role, attrs, length, group, status in rows:
        if status != "built" or owner in skip_owner or key in NODE_LACKS.get(owner, ()):
            continue
        holder = holders.get(owner, owner)
        prop = "Symbol." + key[2:] if key.startswith("@@") else '"%s"' % key
        data.append((holder, prop))
        # An async generator's methods answer a rejected promise for a bad receiver, and Array.fromAsync for a bad
        # argument, which nobody would handle: the iterator programs and the promise programs call them.
        if role == "DATA" and length != "-" and owner != "%AsyncGeneratorPrototype%" and key != "fromAsync" and \
                not (owner == "Global" and key in ("eval", "Function")) and (owner, key) != ("Math", "random") and \
                (regexp_built or not (owner == "String.prototype" and key in ("match", "matchAll", "search"))):  # they make a RegExp of a pattern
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


# The functions of Math the edition lets an implementation approximate. V8 is often a unit in the last place away, so their
# results are compared as binary32; check-node-numbers holds ours to the exact value.
APPROXIMATE = frozenset(("acos", "acosh", "asin", "asinh", "atan", "atan2", "atanh", "cbrt", "cos", "cosh", "exp", "expm1",
                         "hypot", "log", "log10", "log1p", "log2", "pow", "sin", "sinh", "tan", "tanh"))


def result_of(owner, key, call):
    if (owner, key) in NOT_BY_CHANCE:
        return "0"  # the draws are made as for any other, so that the other programs stay as they are
    return "__near(%s)" % call if owner == "Math" and key in APPROXIMATE else call


# Calls left out of the programs made by chance, each compared elsewhere. The other engine differs on them for a reason
# that is not this comparison's: the strings Date.parse reads outside the Date Time String Format are each engine's own
# grammar (check-node-date compares what they agree on), and V8 13.6 still reads `global` where
# RegExp.prototype[@@replace] reads `flags` (clause 22.2.6.11; test262 holds it).
NOT_BY_CHANCE = frozenset((("Date", "parse"), ("RegExp.prototype", "@@replace")))


# How many arguments a function is given at most, where the rest are reserved for ECMA-402 (clauses 21.1.3.4, 22.1.3.12, 22.1.3.26
# and 22.1.3.27, and every other toLocaleString): Node reads them as locales and options, and this library leaves them alone.
MOST_ARGUMENTS = {"localeCompare": 1, "toLocaleLowerCase": 0, "toLocaleString": 0, "toLocaleUpperCase": 0}


def program(rng, functions, data, pruned):
    lines = []
    for _ in range(rng.randint(3, 7)):
        kind = rng.random()
        if kind < 0.15:
            expr, owner, key = rng.choice(functions)
            args = ["__proxy(%s)" % rng.choice(TARGETS) if rng.random() < 0.6 else rng.choice(OPERANDS)
                    for _ in range(rng.randint(0, 3))][:MOST_ARGUMENTS.get(key)]
            this = "__proxy(%s)" % rng.choice(TARGETS) if rng.random() < 0.7 else rng.choice(OPERANDS)
            lines.append("__run(function () { return %s; });" %
                         result_of(owner, key, "(%s).call(%s)" % (expr, ", ".join([this] + args))))
        elif kind < 0.6:
            expr, owner, key = rng.choice(functions)
            this = rng.choice(OPERANDS)
            args = [rng.choice(OPERANDS) for _ in range(rng.randint(0, 3))][:MOST_ARGUMENTS.get(key)]
            if owner == "Global" or rng.random() < 0.15:
                lines.append("__run(function () { return %s; });" %
                             result_of(owner, key, "new (%s)(%s)" % (expr, ", ".join(args))) if (owner, key) in NOT_BY_CHANCE
                             else "__run(function () { return new (%s)(%s); });" % (expr, ", ".join(args)))
            lines.append("__run(function () { return %s; });" %
                         result_of(owner, key, "(%s).call(%s)" % (expr, ", ".join([this] + args))))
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


# The fixed programs, run whatever the seed: every intrinsic's own keys with their attributes, sorted, since the edition
# gives the built-in properties no order and the engines differ in it; and the order Object.keys and Object.entries give. `__o` is the object asked about. The global object is asked name by name
# (`__wanted`): a host adds to it, and the edition gives its properties no order.
OWN_KEYS = r'''__run(function () {
  var names = __wanted === null ? Object.getOwnPropertyNames(__o) : __wanted;
  if (__wanted === null) names.sort();
  var symbols = Object.getOwnPropertySymbols(__o);
  symbols.sort(function (a, b) { return a.description < b.description ? -1 : 1; });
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
    "[1][Symbol.iterator]().forEach(__cal)", "[1][Symbol.iterator]().map(__cal).next()", "[1][Symbol.iterator]().reduce(__cal, 1)",
    "Iterator.from({next: __cal}).next()", "(function* () { yield* {[Symbol.iterator]: __cal}; })().next()",
    "(function () { 'use strict'; return __cal.call(null); })()", "(function () { 'use strict'; return (() => __cal())(); })()",
    "'abc'.replace('b', __cal)", "'abc'.replaceAll('b', __cal)", "String.fromCharCode({valueOf: __cal})", "String.fromCodePoint({valueOf: __cal})",
    "String.raw({raw: Object.defineProperty({length: 1}, 0, {get: __cal})})", "String.raw({raw: [1, 2]}, {toString: __cal})", "new String({toString: __cal})",
) + tuple("'a'.%s({[Symbol.%s]: __cal})" % names for names in (
    ("match", "match"), ("matchAll", "matchAll"), ("replace", "replace"), ("replaceAll", "replace"), ("search", "search"), ("split", "split"))) + tuple(
    # The receiver's conversion and an argument's, in every method.
    "String.prototype.%s.call(%s)" % (name, arguments)
    for name in ("anchor", "at", "charAt", "charCodeAt", "codePointAt", "concat", "endsWith", "includes", "indexOf", "isWellFormed", "lastIndexOf",
                 "localeCompare", "normalize", "padEnd", "padStart", "repeat", "replace", "replaceAll", "slice", "split", "startsWith", "substr", "substring",
                 "toLocaleLowerCase", "toLocaleUpperCase", "toLowerCase", "toUpperCase", "toWellFormed", "trim", "trimEnd", "trimStart")
    for arguments in ("{toString: __cal}", "'abc', {toString: __cal, valueOf: __cal}"))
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


# The iterator helpers over an iterator that logs every question it is asked, and that misbehaves as `opts` says. `__t` of
# a call is its value written out (an iterator result with its value) or what it threw.
ITERATOR_PRELUDE = r'''
function __it(values, opts) {
  var i = 0;
  var it = {
    get next() {
      __log("get next");
      return function () {
        __log("next" + arguments.length);
        if (opts.nextThrows === i) throw "NT";
        if (opts.notAnObject === i) return 1;
        var j = i++;
        if (j >= values.length) return {get done() { return true; }, get value() { __log("value of the end"); }};
        return {get done() { __log("done"); if (opts.doneThrows === j) throw "DT"; return false; },
          get value() { __log("value"); if (opts.valueThrows === j) throw "VT"; return values[j]; }};
      };
    },
    get return() {
      __log("get return");
      return opts.noReturn ? undefined : function () {
        __log("return" + arguments.length);
        if (opts.returnThrows) throw "RT";
        return opts.returnNotAnObject ? 1 : {};
      };
    }
  };
  Object.setPrototypeOf(it, opts.plain ? null : Iterator.prototype);
  return it;
}
function __show(r) {
  if (r === null || typeof r !== "object") return __fmt(r, 1);
  var s = "";
  if (Array.isArray(r)) { for (var k = 0; k < r.length; k++) s = s + __show(r[k]) + ","; return "[" + s + "]"; }
  return "done" in r ? "{" + __show(r.value) + "," + r.done + "}" : Object.prototype.toString.call(r);
}
function __try(f) {
  try { __log("= " + __show(f())); } catch (e) { __log("! " + (typeof e === "object" ? e.constructor.name : String(e))); }
}
'''
ITERATOR_OPTIONS = ("{}", "{noReturn: 1}", "{returnThrows: 1}", "{returnNotAnObject: 1}", "{nextThrows: 1}", "{doneThrows: 1}",
                    "{valueThrows: 1}", "{notAnObject: 1}")
ITERATOR_CHAINS = ("map(x => x * 2)", "filter(x => x % 2)", "take(2)", "drop(1)", "flatMap(x => [x, x + 10])")
ITERATOR_CALLBACKS = ("map", "filter", "flatMap", "some", "every", "find", "forEach", "reduce")
ITERATOR_LIMITS = ("0", "-0", "1.9", "-0.5", "-1", "NaN", "undefined", "Infinity", "-Infinity", "'2'", "1n", "Symbol()", "null", "1e300",
                   "{valueOf() { __log('valueOf'); return 1; }}", "{valueOf() { throw 'VO'; }}")
ITERATOR_SOURCES = ("1", "'ab'", "null", "undefined", "new String('ab')", "{}", "[1, 2]", "__it([1, 2], {})",
                    "__it([1, 2], {plain: 1})", "{next: 1}", "{[Symbol.iterator]: null, next() { return {done: true}; }}",
                    "{[Symbol.iterator]: 1}", "{[Symbol.iterator]() { return 1; }}", "(function* () { yield 5; })()", "(() => 1)",
                    "new Proxy({}, {getPrototypeOf() { __log('gpo'); return null; }, get(t, k) { __log(String(k)); }})")
ITERATOR_SINGLES = (
    # Entered again from its own callback, and across the kinds.
    "var h = __it([1, 2], {}).map(() => h.next()); __try(() => h.next()); __try(() => h.next());",
    "var h = __it([1, 2], {}).map(() => h.return()); __try(() => h.next()); __try(() => h.next());",
    "var H = Object.getPrototypeOf(__it([], {}).map(x => x)), G = Object.getPrototypeOf(function* () {}).prototype;"
    " var g = (function* () { yield 1; })(), h = __it([1], {}).map(x => x);"
    " for (var m of ['next', 'return', 'throw']) { __try(() => G[m].call(h)); if (m in H) __try(() => H[m].call(g)); }",
    "__try(() => Iterator()); __try(() => new Iterator()); __try(() => new (class A extends Iterator {})());"
    " __try(() => Object.getPrototypeOf(Reflect.construct(Iterator, [], function () {}.bind())) === Iterator.prototype);",
    "var P = Iterator.prototype, o = Object.create(P); __try(() => { 'use strict'; P.constructor = 1; }); o.constructor = 5;"
    " __own(o, 'constructor'); o[Symbol.toStringTag] = 'X'; __own(o, Symbol.toStringTag); __try(() => P[Symbol.toStringTag]);",
    # The constructors of generator functions.
    "var G = Object.getPrototypeOf(function* () {}).constructor, g = G('a', 'b', 'yield a; yield b; return this === globalThis');"
    " var i = g(1, 2); for (var k = 0; k < 4; k++) __try(() => i.next()); __log(g.name + g.length + String(g));"
    " __try(() => new g()); __try(() => G('yield', '')); __try(() => G('a = yield', '')); __try(() => G('/*', '*/){'));"
    " __try(() => G('return typeof anonymous')().next()); __try(() => Function('return typeof anonymous')());"
    " class S extends G {} __try(() => new S('yield 1') instanceof S);",
    "var A = Object.getPrototypeOf(async function* () {}).constructor, g = A('a', 'yield a; await a'); __log(g.name + g.length + String(g));"
    " __try(() => A('await 1', '')); __try(() => A('a = await 1', '')); __try(() => new g());",
    # An async generator's queue, and a bad receiver of each method.
    "var P = Object.getPrototypeOf(async function* () {}).prototype; for (let m of ['next', 'return', 'throw'])"
    " for (let r of [1, {}, (function* () {})()]) P[m].call(r).then(() => __log('no'), e => __log(m + e.constructor.name));",
    "async function* g() { try { __log('start'); var x = yield 1; __log('x' + x); yield Promise.resolve(2); yield 3; }"
    " finally { __log('fin'); await null; __log('fin2'); } } function see(n, p) { p.then(r => __log(n + __show(r)), e => __log(n + '!' + e)); }"
    " var i = g(); see('a', i.next('p')); see('b', i.next('q')); see('c', i.return('R')); see('d', i.next()); see('e', i.throw('T'));"
    " see('f', i.return(Promise.reject('J')));",
    "function sync(v) { return {[Symbol.iterator]() { return {next() { return {value: v, done: false}; },"
    " return() { __log('closed'); return {}; }}; }}; } (async function () { try { for await (var x of sync(Promise.reject('J'))) __log('never'); }"
    " catch (e) { __log('caught' + e); } for await (var y of sync(1)) { __log('y' + y); break; } })();",
)


# Every run of three requests made at once of each of four async generators: the order in which the generator's own
# lines and the answers are logged is the order of the jobs, tick for tick (the marks of a chain beside them are ticks). The
# oracle awaits a program's last value when its text says __jobs.
ASYNC_QUEUES = r'''
var __bodies = [
  async function* () { __log("s"); yield 1; __log("m"); yield 2; },
  async function* () { try { yield Promise.resolve(1); yield 2; } finally { __log("f"); await null; __log("g"); } },
  async function* () { try { yield 1; } catch (e) { __log("c" + e); yield 3; } return Promise.resolve(4); },
  async function* () { yield* (async function* () { try { yield 1; yield 2; } finally { __log("i"); } })(); }
];
var __requests = [
  function (g) { return g.next("n"); }, function (g) { return g.return("r"); }, function (g) { return g.throw("t"); },
  function (g) { return g.return(Promise.resolve("p")); }, function (g) { return g.return(Promise.reject("j")); }
];
async function __jobs(body, first, requests) {
  var a = __requests[first];
  __requests.length = requests;
  for (var b of __requests) for (var c of __requests) {
    var g = __bodies[body](), n = 0;
    for (var ask of [a, b, c]) (function (k) {
      ask(g).then(r => __log(k + __show(r)), e => __log(k + "!" + e));
    })(n++);
    for (var tick = 0; tick < 24; tick++) { await null; __log("."); }
    __log("|");
  }
  return __t;
}
'''


def iterator_programs(pruned):
    bodies = []
    for opts in ITERATOR_OPTIONS:
        lines = []
        for chain in ITERATOR_CHAINS:
            made = "var h = __it([1, 2, 3], %s).%s; " % (opts, chain)
            for steps in ("nnnnrn", "rnr", "nrnr"):
                lines.append(made + " ".join("__try(() => h.%s());" % {"n": "next", "r": "return"}[c] for c in steps))
            lines.append("__try(() => { for (var v of __it([1, 2, 3], %s).%s) { __log('v' + v); break; } });" % (opts, chain))
        for method in ITERATOR_CALLBACKS:
            call = "var r = __it([1, 2, 3], %s).%s(" % (opts, method)
            for callback in ("(...a) => { __log('cb' + __show(a)); throw 'CB'; }", "(...a) => { __log('cb' + __show(a)); return 1; }",
                             "(...a) => { __log('cb' + __show(a)); return 0; }", "1", ""):
                lines.append("__try(() => { %s%s); __log('made'); return typeof r === 'object' && r !== null ? r.next() : r; });" %
                             (call, callback))
        lines.append("__try(() => __it([1, 2, 3], %s).toArray());" % opts)
        for initial in (", 100", ", undefined", ""):
            lines.append("__try(() => __it([1, 2, 3], %s).reduce((a, b, c) => a + b + c%s));" % (opts, initial))
        lines.append("__try(() => __it([], %s).reduce((a, b) => a + b));" % opts)
        for outer in ("{}", "{returnThrows: 1}"):
            lines.append("var h = __it([1, 2], %s).flatMap(() => __it([7, 8], %s)); __try(() => h.next()); __try(() => h.return());"
                         " __try(() => h.next());" % (outer, opts))
        bodies.append(lines)
    bodies.append(["__try(() => { var h = __it([1, 2, 3], {}).%s(%s); __log('made'); return [h.next(), h.next()]; });" % (m, limit)
                   for limit in ITERATOR_LIMITS for m in ("take", "drop")])
    lines = []
    for source in ITERATOR_SOURCES:
        lines.append("__try(() => { var w = Iterator.from(%s); __log(w instanceof Iterator); return [w.next(), w.next()]; });" % source)
        lines.append("__try(() => Iterator.from(%s).return());" % source)
        lines.append("__try(() => { var h = __it([1, 2], {}).flatMap(() => (%s)); return [h.next(), h.next(), h.next()]; });" % source)
    bodies.append(lines)
    bodies.append(ITERATOR_SINGLES)
    # The last statement leaves the jobs time to run before the log is read.
    return [pruned + PRELUDE + ITERATOR_PRELUDE + "\n".join("(function () { %s })();" % line for line in lines) +
            "\nvar __jobs = Promise.resolve();\nfor (var __i = 0; __i < 40; __i++) __jobs = __jobs.then(function () {});\n"
            "__jobs.then(function () { return __t; });\n" for lines in bodies] + \
        [pruned + PRELUDE + ITERATOR_PRELUDE + ASYNC_QUEUES + "__jobs(%d, %d, %d);\n" % run
         for run in [(body, first, 5) for body in range(3) for first in range(5)] +
         # The last request, a return of a promise that rejects, reaches a delegating generator in the last program alone:
         # the other engine resumes the inner generator with `next` there (tests/data-node-builtins-differences.tsv).
         [(3, first, 4) for first in range(4)] + [(3, 0, 5)]]


def legacy_programs(pruned):
    shapes = "\n".join("__run(function () { __shape(%s); });" % ("(" + kind + ")") for kind in LEGACY_KINDS)
    calls = "\n".join("__run(function () { (function outer() { %s; })(); });" % call for call in LEGACY_CALLS)
    args = "\n".join("__run(function () { %s });" % body for body in LEGACY_ARGUMENTS)
    return [pruned + PRELUDE + LEGACY_PRELUDE + body + "\nPromise.resolve().then(function () { return __t; });\n"
            for body in (shapes, calls, args)]


# ---- Promises. A program makes promises of every kind, some settled later by a job, joins them, and writes what each
# handler is given, while one chain of jobs writes a bar as each of its jobs runs: the trace places every handler between
# two bars, so the two engines agree only when they run the same jobs in the same order.

PROMISE_PRELUDE = r'''
var __later = [], __bars = 0;
function __bar() { __log("|"); if (++__bars < 60) Promise.resolve().then(__bar); }
function __see(name, p) {
  try { p.then(function (v) { __log(name + "=" + __show(v)); }, function (e) { __log(name + "!" + __show(e)); }); }
  catch (e) { __log(name + " threw " + __show(e)); }
}
function __show(v) {
  if (v instanceof AggregateError) return v.message + __fmt(v.errors, 0);
  if (v instanceof Error) return v.constructor.name;
  if (v !== null && typeof v === "object" && "status" in v) return v.status + ":" + __show("value" in v ? v.value : v.reason);
  if (Array.isArray(v)) { var s = "["; for (var i = 0; i < v.length; i++) s = s + (i in v ? __show(v[i]) : "hole") + ";"; return s + "]"; }
  return __fmt(v, 0);
}
function __thenable(name, how, v) {
  return {then: function (f, r) {
    __log(name + ".then" + arguments.length);
    if (how === 0) f(v);
    else if (how === 1) r(v);
    else if (how === 2) throw v;
    else if (how === 3) { f(v); throw 0; }
    else if (how === 4) Promise.resolve().then(function () { f(v); });
    else { f(v); f(1); r(2); }
  }};
}
class Sub extends Promise {
  constructor(e) { super(e); __log("new Sub"); }
  then(a, b) { __log("Sub.then"); return super.then(a, b); }
}
class Plain extends Promise { static get [Symbol.species]() { __log("species"); return Promise; } }
class Own extends Promise { static resolve(v) { __log("Own.resolve"); return super.resolve(v); } }
function __iter(values, wrong) {
  var i = 0;
  return {[Symbol.iterator]: function () { return {
    next: function () { __log("next"); if (wrong === 1 && i === 1) throw "next"; return {done: i >= values.length, value: values[i++]}; },
    "return": function () { __log("return"); if (wrong === 2) throw "return"; return {}; }}; }};
}
'''


# `next` of a synchronous iterator throws under `for await`: the iterator failed, so nothing closes it.
FOR_AWAIT_NEXT_THROWS = r'''
(async function () { try { for await (var x of __iter([1, 2], 1)) __log("x " + x); } catch (e) { __log("c " + e); } })();
var __jobs = Promise.resolve(); for (var __i = 0; __i < 40; __i++) __jobs = __jobs.then(function () {});
__jobs.then(function () { return __t; });
'''


# A step of Array.fromAsync fails, the call of `next` or the value it answers: the function is rejected at once. In the
# second the value's rejection closes the iterator, by the async-from-sync iterator, once.
FROM_ASYNC_STEP_FAILS = r'''
Promise.resolve().then(__bar);
__see("a", Array.fromAsync(__iter([1, 2], 1)));
__see("b", Array.fromAsync(__iter([1, Promise.reject(2)], 0)));
__see("c", Array.fromAsync([Promise.reject(3)]));
var __jobs = Promise.resolve(); for (var __i = 0; __i < 40; __i++) __jobs = __jobs.then(function () {});
__jobs.then(function () { return __t; });
'''


def promise_program(rng, pruned):
    count = [0]
    made = []

    def value():
        choice = rng.randrange(8)
        if choice < 3 and made:
            return rng.choice(made)
        if choice == 3:
            count[0] += 1
            return "__thenable('t%d', %d, %s)" % (count[0], rng.randrange(6), rng.choice(made + ["'v'", "8"]))
        return rng.choice(("1", "'s'", "undefined", "null", "new Error('m')", "[1]"))

    def handler():
        count[0] += 1
        name = "h%d" % count[0]
        kind = rng.randrange(6)
        if kind == 0:
            return rng.choice(("undefined", "5", "null"))
        body = "__log('%s ' + __show(v)); " % name
        if kind == 1:
            body += "throw %s;" % value()
        elif kind == 2:
            body += "return %s;" % value()
        elif kind == 3:
            body += "return Promise.%s(%s);" % (rng.choice(("resolve", "reject")), value())
        elif kind == 4 and rng.random() < 0.7:
            body += "for (var i = 0; i < __later.length; i++) __later[i]('late');"
        elif kind == 5:
            return "async function (v) { %sreturn await %s; }" % (body, value())
        return "function (v) { %s}" % body

    def items():
        return "[%s]" % ", ".join(value() for _ in range(rng.randrange(4)))

    def iterable(wrongs=(0, 1, 2)):
        return items() if rng.random() < 0.7 else "__iter(%s, %d)" % (items(), rng.choice(wrongs))

    def constructor():
        return rng.choice(("Promise", "Promise", "Promise", "Sub", "Plain", "Own"))

    def expression():
        kind = rng.randrange(17)
        if kind < 2:
            return "%s.%s(%s)" % (constructor(), rng.choice(("resolve", "resolve", "reject")), value())
        if kind == 2:
            return "new %s(function (f, r) { %s(%s); %s })" % (
                constructor(), rng.choice("fr"), value(), rng.choice(("", "throw 9;", "f(3);")))
        if kind == 3:
            return "new %s(function (f, r) { __later[__later.length] = %s; })" % (constructor(), rng.choice("fr"))
        if kind < 7 and made:
            return "%s.then(%s, %s)" % (rng.choice(made), handler(), handler())
        if kind == 7 and made:
            return "%s.catch(%s)" % (rng.choice(made), handler())
        if kind < 10 and made:
            return "%s.finally(%s)" % (rng.choice(made), handler())
        if kind < 13:
            return "%s.%s(%s)" % (constructor(), rng.choice(("all", "allSettled", "any", "race")), iterable())
        if kind == 13:
            return "%s.try(%s, %s)" % (constructor(), handler(), value())
        if kind == 14:
            return ("(async function () { try { var a = await %s; __log('a ' + __show(a)); for await (var x of %s) __log('x ' + __show(x));"
                    " return %s; } catch (e) { __log('c ' + __show(e)); return await %s; } })()"
                    # A `next` that throws under `for await` is in one fixed program: the other engine then closes the iterator.
                    % (value(), iterable((0, 2)), value(), value()))
        if kind == 15:
            # Over values that fulfill and an iterator that does not fail. When a step fails the other engine closes the
            # iterator (one fixed program has that), and when the closing throws it never ends.
            values = ", ".join(rng.choice(("1", "'s'", "Promise.resolve(2)", "new Sub(function (f) { f(3); })",
                                           "__thenable('q', %d, 4)" % rng.choice((0, 3, 4, 5)))) for _ in range(rng.randrange(4)))
            return "Array.fromAsync(%s%s)" % (rng.choice(("[%s]", "__iter([%s], 0)")) % values, rng.choice(("", ", " + handler())))
        # A return of a promise that rejects is in one fixed program, for the other engine's sake as well.
        how = rng.choice(("next", "return", "throw"))
        return ("(function () { var g = (async function* () { yield %s; yield* %s; return %s; })(); __see('g1', g.next());"
                " __see('g2', g.next()); return g.%s(%s); })()"
                % (value(), items(), value(), how, "'back'" if how == "return" else value()))

    lines = ["Promise.resolve().then(__bar);"]
    for _ in range(rng.randrange(4, 12)):
        count[0] += 1
        name = "p%d" % count[0]
        lines.append("var %s = Promise.resolve(); try { %s = %s; } catch (e) { __log('E ' + __show(e)); }" % (name, name, expression()))
        lines.append("__see('%s', %s);" % (name, name))
        made.append(name)
    lines.append("Promise.resolve().then(function () { for (var i = 0; i < __later.length; i++) __later[i]('end'); });")
    return (pruned + PRELUDE + PROMISE_PRELUDE + "\n".join(lines) +
            "\nvar __jobs = Promise.resolve();\nfor (var __i = 0; __i < 80; __i++) __jobs = __jobs.then(function () {});\n"
            "__jobs.then(function () { return __t; });\n")


# A program that ends with an uncaught exception, marked `__throws`: the jobs it leaves write their trace into the
# exception's message, which `before` keeps as it was at the throw, so the host reads there, once the run has ended, which jobs ran in it
# and in what order. The drivers keep some 150 characters of a message.
THROWING = (
    # one job; jobs that add jobs; a job that throws; a rejection nobody handles
    "Promise.resolve().then(function () { __say('ran'); });",
    "Promise.resolve().then(function () { __say(1); Promise.resolve().then(function () { __say(3); }).then(function () { __say(4); }); });"
    " Promise.resolve().then(function () { __say(2); throw 5; }).catch(function (e) { __say('c' + e); });",
    "var p = Promise.resolve(); p.constructor = {[Symbol.species]: function (e) { e(function () { __say('out'); }, function () {}); }};"
    " p.then(function () { __say('in'); }); Promise.resolve().then(function () { __say('next'); });",
    # an async function on each side of its await, a thenable, a finally and an async generator
    "(async function () { __say('a'); await null; __say('b'); await null; __say('c'); })();"
    " Promise.resolve({then: function (f) { __say('t'); f(6); }}).finally(function () { __say('f'); }).then(__say);",
    "(async function () { for await (var x of (async function* () { yield 1; yield 2; })()) __say(x); __say('end'); })();",
    "Promise.all([1, Promise.resolve(2)]).then(function (v) { __say(v.length); }); Promise.race([]).then(__say);"
    " Promise.any([Promise.resolve(8)]).then(__say);",
)


def throwing_programs(pruned):
    head = pruned + "/*__throws*/ var __e = {message: '', before: ''}; function __say(x) { __e.message = (__e.message || 'TRACE|') + x + ';'; }\n"
    ends = ("__e.before = __e.message; throw __e;",
            "(function f() { try { __e.before = __e.message; throw __e; } finally { Promise.resolve().then(function () { __say('late'); }); } })();")
    return [head + body + "\n" + end + "\n" for body in THROWING for end in ends]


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
    ap.add_argument("--promises", type=int, default=300, help="how many programs of generated interleavings of jobs")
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
    for i, text in enumerate(fixed_programs(data, pruned, read_absent(args.root)) + legacy_programs(pruned) +
                             iterator_programs(pruned) + [pruned + PRELUDE + PROMISE_PRELUDE + body
                                                         for body in (FOR_AWAIT_NEXT_THROWS, FROM_ASYNC_STEP_FAILS)] +
                             [promise_program(random.Random("%d:promise:%d" % (args.seed, i)), pruned)
                              for i in range(args.promises)] + throwing_programs(pruned), args.count):
        with open(os.path.join(args.out, "%06d.js" % i), "w", encoding="utf-8") as handle:
            handle.write(text)


main()
