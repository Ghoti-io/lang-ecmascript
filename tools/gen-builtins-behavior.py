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
    # Strict, so that neither engine gives the function own caller and arguments properties.
    '(function f(a, b) { "use strict"; __log("fn " + arguments.length); return a; })',
    '(function () { "use strict"; __log("this " + typeof this); return this; })',
    '({[Symbol.toPrimitive]: function (hint) { __log("hint " + hint); return 3; }})',
)

# How a result is written into the trace. It uses only what the tables hold.
def prune(root, built):
    """The program's first lines: in an engine that has Reflect (Node; this library does not build it yet) delete every
    configurable own property of the objects the programs touch that the tables do not hold, so that both engines offer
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
function __fmt(v, depth) {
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
        if kind < 0.6:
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
    return (pruned + PRELUDE + "var __jobs = Promise.resolve();\n" + "\n".join(lines) +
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


def fixed_programs(data, pruned, absent):
    holders = {}
    for holder, prop in data:
        holders.setdefault(holder, []).append(prop)
    bodies = []
    for holder in sorted(holders):
        wanted = "[%s]" % ", ".join(p for p in holders[holder] if p.startswith('"')) if holder == "globalThis" else "null"
        skip = ", ".join(absent.get(holder, []))
        bodies.append("var __o = %s, __wanted = %s, __skip = [%s];\n%s" % (holder, wanted, skip, OWN_KEYS))
    bodies += ["var __o = %s;\n%s" % (source, LIST) for source in ORDERED]
    return [pruned + PRELUDE + body + "\nPromise.resolve().then(function () { return __t; });\n" for body in bodies]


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
    for i, text in enumerate(fixed_programs(data, pruned, read_absent(args.root)), args.count):
        with open(os.path.join(args.out, "%06d.js" % i), "w", encoding="utf-8") as handle:
            handle.write(text)


main()
