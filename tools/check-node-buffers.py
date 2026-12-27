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
"""The buffers differential: programs over several views of one resizable ArrayBuffer, against the pinned Node (tools/node-oracle/PIN).

A case is a program of a few steps: views of every element type are made over a buffer at random offsets, some of a fixed length and
some that follow the buffer, and each step calls a method of a view, of DataView or of the buffer, reads or writes an element, or
resizes or detaches the buffer; also from inside a conversion, a callback, a comparator or a species constructor. In some the buffer is
a SharedArrayBuffer, which grows and is never detached. The operations of Atomics are among the steps, with one agent: a wait has a
time that is over at once, since nobody would wake it. A case answers what
each step gave or threw, what each conversion saw in what order, the extent of every view, and the bytes at the end.

What the pinned V8 does otherwise than the edition is the table KNOWN: each row's program is run in both, and must be answered as the
row says by each, so a row that a newer pin settles fails. The generator makes none of those.

Not compared: the base64 and hexadecimal methods, which the pinned Node lacks (tests/data/builtins has a model
of each); the payload of a NaN, which the edition leaves to the engine, so no case can make bytes that are one.

Usage: check-node-buffers.py --driver T262_EXEC [--engine podman|docker] [--count N] [--seed S] [--keep DIR]
       check-node-buffers.py --selftest
"""
import argparse
import importlib.util
import os
import random
import re
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("numbers_differential", os.path.join(HERE, "check-node-numbers.py"))
numbers = importlib.util.module_from_spec(spec)
spec.loader.exec_module(numbers)
nb = numbers.nb


def fail(message):
    print("check-node-buffers: %s" % message, file=sys.stderr)
    raise SystemExit(1)


PROGRAM = r"""
var __log, __b, __views;
function __n(v) { return v; }
function __text(v, depth) {
  if (typeof v === "string") return "'" + v + "'";
  if (typeof v === "number") return v === 0 && 1 / v < 0 ? "-0" : String(v);
  if (typeof v === "bigint") return v + "n";
  if (typeof v !== "object" || v === null) return typeof v === "function" ? "function" : String(v);
  if (depth > 2) return "...";
  if (v instanceof ArrayBuffer || v instanceof SharedArrayBuffer) return v === __b ? "the buffer" : "buffer " + v.byteLength + "/" + v.maxByteLength + (v.detached ? " detached" : "") + (v.detached ? "" : " " + __bytes(v));
  if (v instanceof DataView) return "view";
  if (ArrayBuffer.isView(v)) {
    var at = __views.indexOf(v), own = at >= 0 ? "view " + at : v[Symbol.toStringTag] + (v.buffer === __b ? "@" + v.byteOffset : "");
    var out = [];
    for (var i = 0; i < v.length; i++) out.push(__text(v[i], 3));
    return own + "[" + out.join() + "]";
  }
  if (Array.isArray(v)) return "[" + v.map(function (x) { return __text(x, depth + 1); }).join() + "]";
  return "object";
}
function __bytes(b) { var u = new Uint8Array(b), out = ""; for (var i = 0; i < u.length; i++) out += (u[i] < 16 ? "0" : "") + u[i].toString(16); return out; }
function __p(length, max, make, steps, shared) {
  __log = "";
  var Buffer = shared ? SharedArrayBuffer : ArrayBuffer;
  __b = max === undefined ? new Buffer(length) : new Buffer(length, {maxByteLength: max});
  __views = [];
  var u = new Uint8Array(__b);
  for (var i = 0; i < u.length; i++) u[i] = i * 37 % 89;
  __views = make(__b);
  var out = "";
  steps.forEach(function (step) {
    var r;
    try { r = __text(step.apply(null, __views), 0); } catch (e) { r = "throws " + e.name; }
    out += r + "; ";
  });
  __views.forEach(function (x) { out += x.length + "@" + x.byteOffset + "+" + x.byteLength + " "; });
  return out + "| " + (__b.detached ? "detached" : __bytes(__b)) + " | " + __log;
}
function __size(n) { try { __b.grow ? __b.grow(n) : __b.resize(n); } catch (e) { __log += "resize " + e.name + ";"; } }
function __gone() { __b.grow || __b.detached || __b.transfer(); }
function __waited(r) { return [r.async, typeof r.value, String(r.value)]; }
function __h(name, v, act) { return {valueOf: function () { __log += name + ";"; if (act) act(); return v; }, toString: function () { __log += name + " text;"; if (act) act(); return String(v); }}; }
function __saw(v, k) { __log += "saw " + __text(v, 3) + " " + k + ";"; }
function __plain(x) { delete x.constructor; return x; }
function __species(x, make) { x.constructor = {}; x.constructor[Symbol.species] = make; return x; }
function __num(x, y) { return x < y ? -1 : x > y ? 1 : 0; }
"""

INTEGERS = ("Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array")
FLOATS = ("Float16Array", "Float32Array", "Float64Array")
BIGS = ("BigInt64Array", "BigUint64Array")
WIDTH = {"Int8Array": 1, "Uint8Array": 1, "Uint8ClampedArray": 1, "Int16Array": 2, "Uint16Array": 2, "Int32Array": 4, "Uint32Array": 4,
         "Float16Array": 2, "Float32Array": 4, "Float64Array": 8, "BigInt64Array": 8, "BigUint64Array": 8}

# Values for programs with a floating-point view leave no byte that could be the top of a NaN but the canonical one's.
PLAIN = ("0", "1", "2", "3", "7", "64", "65", "1.5", "0.25", "80", "1000", "'9'", "true", "null")
WILD = PLAIN + ("-1", "255", "256", "-129", "65535", "4294967296", "1e21", "2.5", "0.5", "254.5", "-0", "NaN", "undefined", "Infinity", "-Infinity", "'x'")
BIG = ("0n", "1n", "-1n", "7n", "255n", "18446744073709551615n", "9223372036854775808n", "'12'", "true")
POSITIONS = ("undefined", "0", "-0", "1", "2", "3", "5", "9", "-1", "-2", "-9", "0.9", "-0.9", "NaN", "Infinity", "-Infinity", "'2'", "null")

# Programs that every run has, beside the made ones: the places where engines have differed.
ALWAYS = (
    # fill takes the length again after the value is converted, and keeps the least of the two (clause 23.2.3.9).
    "__p(4, 8, function (b) { return [new Uint8Array(b)]; }, [function (a) { a.fill(__h('value', 7, function () { __size(8); })); return 0; }])",
    # includes from an index past the length it took looks at nothing (clause 23.2.3.16).
    "__p(4, 8, function (b) { return [new Uint8Array(b)]; }, [function (a) { return a.includes(undefined, __h('from', 9, function () { __size(2); })); }])",
    # with converts its index first (clause 23.2.3.36).
    "__p(2, undefined, function (b) { return [new Uint8Array(b)]; }, [function (a) { return a.with(__h('index', 0), __h('value', 1)); }])",
    # wait and waitAsync convert the index, the value and the time in that order, then compare (clause 25.4.3.15), and grow does not move them.
    "__p(8, 16, function (b) { return [new Int32Array(b)]; }, [function (a) { a[1] = 5; return Atomics.wait(a, __h('index', 1), __h('value', 5, function () { __size(16); }), __h('time', 0)); },"
    " function (a) { return Atomics.wait(a, 1, 6, 0); }, function (a) { return __waited(Atomics.waitAsync(a, __h('index', 1), __h('value', 5), __h('time', 0))); }, function (a) { return __waited(Atomics.waitAsync(a, 1, 6)); }], true)",
    "__p(16, undefined, function (b) { return [new BigInt64Array(b)]; }, [function (a) { a[1] = 5n; return Atomics.wait(a, 1, 5n, 0); }, function (a) { return Atomics.wait(a, 1, 6n); },"
    " function (a) { return __waited(Atomics.waitAsync(a, 1, 5n, 0)); }, function (a) { return Atomics.wait(a, 1, 5, 0); }], true)",
)


# (program, the edition's answer, V8's, why).
KNOWN = (
    ("__p(4, 8, function (b) { return [new Uint8Array(b)]; }, [function (a) { return a.with(-1, __h('value', 1, function () { __size(8); })); }])",
     "Uint8Array[0,37,74,1]; 8@0+8 | 00254a1600000000 | value;", "Uint8Array[0,37,74,22]; 8@0+8 | 00254a1600000000 | value;",
     "with counts a negative index from the length it took first (clause 23.2.3.36, step 6), and V8 from the length after the conversions"),
    ("__p(8, 8, function (b) { return [new Uint8Array(b, 4)]; }, [function (a) { return __species(a, function (n) { __size(2); return a; }).subarray(); }])",
     "throws TypeError; 0@0+0 | 0025 | ", "view 0[]; 0@0+0 | 0025 | ",
     "subarray validates what the species made (clause 23.2.4.2, step 2), and V8 takes one that is out of bounds"),
    ("__p(2, 2, function (b) { return [new Uint8Array(b)]; }, [function (a) { return __species(a, function (n) { return a; }).map(function () { __size(0); return 5; }); }])",
     "view 0[]; 0@0+0 |  | ", "throws TypeError; 0@0+0 |  | ",
     "map stores by [[Set]], which passes over an element that is not there (clause 10.4.5.5), and V8 throws once its target is out of bounds"),
    ("__p(8, 8, function (b) { return [new Int32Array(b)]; }, [function (a) { return Atomics.load(a, __h('index', 1, function () { __size(6); })); }])",
     "throws RangeError; 1@0+4 | 00254a163b07 | index;", "throws TypeError; 1@0+4 | 00254a163b07 | index;",
     "an atomic access that the buffer no longer holds is a RangeError (clause 25.4.3.4), as SpiderMonkey 158 has it; V8"
     " and JavaScriptCore 2.54 throw a TypeError"),
    ("__p(8, undefined, function (b) { return [new Int32Array(b)]; }, [function (a) { return Atomics.notify(a, __h('index', 0, __gone)); }])",
     "0; 0@0+0 | detached | index;", "throws RangeError; 0@0+0 | detached | index;",
     "notify compares the index with the length it took first and answers 0 for a buffer that is not shared, whatever became of it"
     " (clauses 25.4.3.2 and 25.4.15), as SpiderMonkey 158 and JavaScriptCore 2.54 do; V8 takes the length after the conversion"),
    ("__p(8, 16, function (b) { return [new Int32Array(b)]; }, [function (a) { return Atomics.notify(a, __h('index', 2, function () { __size(16); })); }], true)",
     "throws RangeError; 4@0+16 | 00254a163b072c510000000000000000 | index;", "0; 4@0+16 | 00254a163b072c510000000000000000 | index;",
     "the same length of notify, for an index the conversion makes room for (SpiderMonkey 158 and JavaScriptCore 2.54 throw)"),
    ("__p(8, 16, function (b) { return [new Int32Array(b)]; }, [function (a) { return __waited(Atomics.waitAsync(a, __h('index', 2, function () { __size(16); }), 9, 0)); }], true)",
     "throws RangeError; 4@0+16 | 00254a163b072c510000000000000000 | index;", "[false,'string','not-equal']; 4@0+16 | 00254a163b072c510000000000000000 | index;",
     "waitAsync, as wait, compares the index with the length it took first (clause 25.4.3.2), as SpiderMonkey 158 and"
     " JavaScriptCore 2.54 do; V8 takes the length after the conversion"),
    ("__p(12, 20, function (b) { return [new Int16Array(b, 4), new Int16Array(b, 2, 2)]; }, [function (a, c) { a.set(c); return a; }], true)",
     "view 0[5706,1851,16925,13070]; 4@4+8 2@2+4 | 00254a164a163b071d420e33 | ", "view 0[5706,5706,16925,13070]; 4@4+8 2@2+4 | 00254a164a164a161d420e33 | ",
     "set copies the source first when both are over one shared block (clause 23.2.3.26.1), as SpiderMonkey 158 and"
     " JavaScriptCore 2.54 do; V8 13.6 copies a growable shared buffer's overlap in place"),
)


def action(rng, length, most):
    """Something a conversion or a callback does to the buffer; often nothing."""
    r = rng.random()
    if r < 0.55 or most is None:
        return "" if r < 0.9 else "__gone()"
    return "__size(%d)" % rng.randrange(most + 1) if r < 0.95 else "__gone()"


def program(rng):
    """(category of its first method, the program)"""
    family = rng.random()
    if family < 0.55:
        kinds, values = INTEGERS, WILD
    elif family < 0.8:
        kinds, values = INTEGERS[1:4] + FLOATS, PLAIN
    else:
        kinds, values = BIGS + ("BigInt64Array",), BIG
    big = kinds[0] in BIGS
    length = rng.choice((8, 12, 16, 24, 31)) if not big else rng.choice((16, 24, 40))
    most = rng.choice((None, length, length + 8, length * 2))
    shared = rng.random() < 0.3
    fixed = most is None

    def view():
        kind = rng.choice(kinds)
        width = WIDTH[kind]
        offset = width * rng.choice((0, 0, 0, 1, 2)) if length >= 2 * width else 0
        room = (length - offset) // width
        if fixed or rng.random() < 0.45:
            if (length - offset) % width or rng.random() < 0.5:
                return "new %s(b, %d, %d)" % (kind, offset, rng.randrange(room + 1))
            return "new %s(b, %d)" % (kind, offset)
        return "new %s(b, %d)" % (kind, offset)
    count = rng.randrange(1, 4)
    views = [view() for _ in range(count)]
    names = ["a", "c", "e"][:count]
    log = []

    def hook(name, v):
        act = action(rng, length, most)
        return "__h('%s', %s, function () { %s; })" % (name, v, act) if act or rng.random() < 0.2 else v

    def value():
        v = rng.choice(values)
        if rng.random() < 0.03:
            v = "1" if big else "1n"
        return hook("value", v)

    def position(name="position"):
        return hook(name, rng.choice(POSITIONS))

    def source():
        r = rng.random()
        if r < 0.5:
            return rng.choice(names)
        items = ", ".join(value() for _ in range(rng.randrange(5)))
        if r < 0.8:
            return "[%s]" % items
        if r < 0.9:
            return "{length: %d, 0: %s, 1: %s}" % (rng.randrange(4), rng.choice(values), rng.choice(values))
        return "new %s([%s])" % (rng.choice(kinds), ", ".join(rng.choice(BIG if big else ("1", "2", "3", "77")) for _ in range(rng.randrange(6))))

    def callback(answer, args="v, k, x"):
        act = action(rng, length, most)
        return "function (%s) { __saw(v, k); %sreturn %s; }" % (args, "if (k === %d) %s; " % (rng.randrange(3), act) if act else "", answer)

    def step():
        o = rng.choice(names)
        one = "1n" if big else "1"
        name = rng.choice(METHODS)
        p = position
        if name == "resize" or shared and name == "transfer":
            return "grow" if shared else name, "b_.%s(%s)" % ("grow" if shared else "resize", hook("size", str(rng.randrange((most or length) + 2))))
        if name == "transfer":
            return name, "b_.%s(%s)" % (rng.choice(("transfer", "transferToFixedLength")), rng.choice(("", str(rng.randrange(length + 9)))))
        if name == "buffer slice":
            return name, "b_.slice(%s)" % ", ".join([p("start"), p("end")][:rng.randrange(3)])
        if name in ("get", "set element"):
            key = rng.choice(("0", "1", "2", "7", "'-0'", "'1.0'", "1.5", "-1", "'1e3'", "'NaN'", "40"))
            if name == "get":
                return name, rng.choice(("%s[%s]", "%s[%s]", "Reflect.has(%s, %s)", "Reflect.deleteProperty(%s, %s)")) % (o, key)
            return name, rng.choice(("%s[%s] = %s, 0", "Reflect.set(%s, %s, %s)", "Reflect.defineProperty(%s, %s, {value: %s})")) % (o, key, value())
        if name == "keys":
            return name, rng.choice(("Reflect.ownKeys(%s)", "Object.entries(%s)", "(function () { var r = []; for (var k in %s) r.push(k); return r; })()")) % o
        if name in ("DataView get", "DataView set"):
            view_ = "new DataView(b_%s)" % rng.choice(("", ", 1", ", 0, 8", ", 3, 5"))
            kind = rng.choice([k[:-5] for k in kinds if k != "Uint8ClampedArray"])
            order = rng.choice(("", ", true", ", false", ", 1"))
            if name == "DataView get":
                # A number's bytes in the wrong order could be a NaN of any payload; it is only read.
                return name, "%s.get%s(%s%s)" % (view_, kind, p("index"), order)
            return name, "%s.set%s(%s, %s%s)" % (view_, kind, p("index"), value(), order if not kind.startswith("Float") else ", " + HOST)
        if name == "Atomics":
            op = rng.choice(ATOMICS)
            if op == "isLockFree":
                return "Atomics." + op, "Atomics.isLockFree(%s)" % hook("size", rng.choice(("0", "1", "2", "3", "4", "8", "16", "'4'", "undefined")))
            rest = [p("index")]
            if op == "notify":
                rest += [hook("count", rng.choice(POSITIONS))][:rng.randrange(2)]
            elif op != "load":
                rest += [value() for _ in range(2 if op == "compareExchange" else 1)]
            if op in ("wait", "waitAsync"):
                rest.append(hook("time", rng.choice(("0", "-0", "-1", "'0'", "null", "-Infinity", "false"))))
            if not shared:  # a buffer that shrinks under the access is in KNOWN; one that grows is not
                rest = [re.sub(r"__size\(\d+\)", "__size(%s)" % most, x) for x in rest]
            if op in ("notify", "wait", "waitAsync"):  # V8 takes the length after this conversion (KNOWN)
                rest[0] = re.sub(r"__size\(\d+\)|__gone\(\)", "", rest[0])
            called = "Atomics.%s(%s)" % (op, ", ".join([o] + rest))
            return "Atomics." + op, "__waited(%s)" % called if op == "waitAsync" else called
        if name == "constructor":
            kind = rng.choice(kinds)
            return name, rng.choice(("new %s(%s)" % (kind, source()), "new %s(b_%s)" % (kind, rng.choice(("", ", 0", ", 8", ", 1", ", 8, 1", ", 0, 9"))),
                                     "%s.from(%s, %s)" % (kind, source(), callback("v", "v, k")), "%s.of(%s)" % (kind, ", ".join(value() for _ in range(3)))))
        if name in ("at", "keys of", "toReversed", "reverse", "toSorted", "sort"):
            if name == "keys of":
                return name, "[...%s.%s()]" % (o, rng.choice(("keys", "values", "entries")))
            if name in ("sort", "toSorted") and rng.random() < 0.5:
                act = action(rng, length, most)
                return name, "(function () { var n = 0; return %s.%s(function (x, y) { if (n++ === 1) { %s; } return __num(x, y); }); })()" % (o, name, act)
            return name, "%s.%s(%s)" % (o, name, p() if name == "at" else "")
        if name == "fill":
            return name, "%s.fill(%s)" % (o, ", ".join([value(), p("start"), p("end")][:rng.randrange(1, 4)]))
        if name == "copyWithin":
            return name, "%s.copyWithin(%s)" % (o, ", ".join([p("target"), p("start"), p("end")][:rng.randrange(1, 4)]))
        if name in ("includes", "indexOf", "lastIndexOf"):
            v = rng.choice(values)
            return name, "%s.%s(%s)" % (o, name, ", ".join([v, p("from")][:rng.randrange(1, 3)]))
        if name == "join":
            return name, "%s.%s(%s)" % (o, *rng.choice((("join", ""), ("join", hook("separator", "'-'")), ("toString", ""), ("toLocaleString", ""))))
        if name in ("slice", "subarray"):
            made = o if name == "slice" else "__plain(%s)" % o  # without the species of a step before (KNOWN)
            if rng.random() < 0.3:
                kind = rng.choice(kinds)
                act = action(rng, length, most)
                inner = rng.choice(("return new %s(n);" % kind, "return %s;" % rng.choice(names), "return new %s(9);" % kind)) if name == "slice" else \
                    "return {0}.length > 0 ? {0} : new {1}(b_);".format(rng.choice(names), kind)  # none is out of bounds (KNOWN)
                made = "__species(%s, function (n) { %s; %s })" % (o, act, inner)
            return name, "%s.%s(%s)" % (made, name, ", ".join([p("start"), p("end")][:rng.randrange(3)]))
        if name == "with":
            at, v = p("index"), value() if rng.random() < 0.9 else rng.choice(("1", "1n"))
            if "__size" in at + v and "-" in at:
                at = rng.choice(("0", "2", "9", "undefined"))  # not a negative one with a length that changes (KNOWN)
            return name, "%s.with(%s, %s)" % (o, at, v)
        if name == "set":
            args = [source(), p("offset")][:rng.randrange(1, 3)]
            if shared and not fixed and args[0] in names:
                args[0] = "Array.from(%s)" % args[0]  # V8 copies an overlap of a growable shared buffer in place (KNOWN)
            return name, "%s.set(%s)" % (o, ", ".join(args))
        if name in ("reduce", "reduceRight"):
            return name, "%s.%s(%s%s)" % (o, name, callback("v", "m, v, k, x"), rng.choice(("", ", 0")))
        answer = {"map": "v", "filter": "k % 2", "every": "k < 2", "some": "k > 2", "forEach": "1"}.get(name, "k > 1")
        if name == "map" and rng.random() < 0.5:
            answer = value()
        called = callback(answer)
        if name == "map" and ("__size" in called or "__gone" in called):
            o = "__plain(%s)" % o  # its target is a new one (KNOWN)
        return name, "%s.%s(%s)" % (o, name, called)

    steps, first = [], None
    for _ in range(rng.randrange(1, 5)):
        name, text = step()
        first = first or name
        log.append(text)
        steps.append("function (%s) { var b_ = __b; return %s; }" % (", ".join(names), text))
    return first, "__p(%d, %s, function (b) { return [%s]; }, [%s)" % (length, "undefined" if fixed else most, ", ".join(views), ", ".join(steps) + ("]" if not shared else "], true"))


HOST = "new Uint8Array(new Uint16Array([1]).buffer)[0] === 1"
ATOMICS = ("add", "and", "compareExchange", "exchange", "isLockFree", "load", "notify", "or", "store", "sub", "wait", "waitAsync", "xor")
METHODS = ("Atomics",) * 6 + ("at", "copyWithin", "every", "fill", "filter", "find", "findIndex", "findLast", "findLastIndex", "forEach", "includes", "indexOf", "join", "keys of",
           "lastIndexOf", "map", "reduce", "reduceRight", "reverse", "set", "slice", "some", "sort", "subarray", "toReversed", "toSorted", "with",
           "resize", "transfer", "buffer slice", "get", "set element", "keys", "DataView get", "DataView set", "constructor", "constructor", "set", "slice")


def cases(rng, rounds):
    """(kind, category, expression, None), the kind being the one check-node-numbers.py names "node"."""
    out = []
    for _ in range(rounds):
        category, text = program(rng)
        out.append(("node", category, text, None))
    return out


LACKED = "the pinned Node lacks it"
LEFT_OUT = dict.fromkeys((
    "Uint8Array.fromBase64", "Uint8Array.fromHex", "Uint8Array.prototype.setFromBase64", "Uint8Array.prototype.setFromHex",
    "Uint8Array.prototype.toBase64", "Uint8Array.prototype.toHex"), LACKED)
LEFT_OUT["ArrayBuffer.isView"] = "check-node-builtins calls it"


def selftest():
    if cases(random.Random(1), 50) != cases(random.Random(1), 50):
        fail("selftest: the same seed gave different cases")
    many = cases(random.Random(2), 4000)
    for wanted in ("__size(", "__gone()", "__species(", "new DataView(", "undefined, function (b)", "BigUint64Array", "Float64Array", "{length: ", "], true)", "b_.grow("):
        if not any(wanted in c[2] for c in many):
            fail("selftest: no case has %s" % wanted)
    numbers.check_coverage("check-node-buffers", ("TA", "AB", "DV", "SB", "AT"), [c[2] for c in many], LEFT_OUT)
    print("check-node-buffers: selftest ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--driver")
    parser.add_argument("--engine", default="podman")
    parser.add_argument("--count", type=int, default=6000)
    parser.add_argument("--seed", type=int, default=262)
    parser.add_argument("--keep")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    if not args.driver:
        fail("--driver is required")
    scratch = args.keep or tempfile.mkdtemp(prefix="glecma-buffers.")
    os.makedirs(scratch, exist_ok=True)
    os.chmod(scratch, 0o755)
    everything = cases(random.Random(args.seed), args.count)
    chunks = [everything[i:i + 200] for i in range(0, len(everything), 200)]
    chunks.append([("node", "always", text, None) for text in ALWAYS])
    known = [("node", "known", row[0], None) for row in KNOWN]
    answers, banner = numbers.run_node(args.engine, nb.read_pin(), chunks + [known], scratch, PROGRAM)
    tally, problems, pairs = {}, [], []
    for row, said in zip(KNOWN, answers[-1]):
        if said != row[2]:
            fail("the oracle no longer differs as KNOWN says (%s): %s" % (row[3], said))
    answers[-1] = [row[1] for row in KNOWN]
    chunks.append(known)
    for i, (chunk, theirs) in enumerate(zip(chunks, answers)):
        if len(theirs) != len(chunk):
            fail("the oracle answered %d of the %d cases of program %d" % (len(theirs), len(chunk), i))
        if None in theirs:
            fail("the oracle could not run %s" % chunk[theirs.index(None)][2][:600])
        for (_, category, _, _), answer in zip(chunk, theirs):
            row = tally.setdefault(category, [0, set()])
            row[0] += 1
            row[1].add(answer)
        path = "%s/ours%d.js" % (scratch, i)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(numbers.ours_program(chunk, theirs, PROGRAM))
        pairs.append(("buffers:%d" % i, path))
    ours = nb.run_ours(args.driver, pairs)
    for (ident, _), chunk, theirs in zip(pairs, chunks, answers):
        verdict, detail = ours[ident]
        if verdict != "PASS":
            first = detail.split("#", 1)[1].split("=", 1)[0] if "#" in detail else ""
            more = "\n    first: %s\n    wanted: %s" % (chunk[int(first)][2][:1500], theirs[int(first)][:400]) if first.isdigit() else ""
            problems.append("%s: %s %s%s" % (ident, verdict, detail[:500], more))
    print("check-node-buffers: %s: %d programs, and %d the oracle answers otherwise than the edition" % (banner, len(everything) + len(ALWAYS), len(KNOWN)))
    for category in sorted(tally):
        print("check-node-buffers:   %-18s %6d, %d different answers" % (category, tally[category][0], len(tally[category][1])))
    print("check-node-buffers: not compared: base64 and hexadecimal")
    if problems:
        for p in problems[:20]:
            print("check-node-buffers: " + p, file=sys.stderr)
        fail("%d problem(s)" % len(problems))
    print("check-node-buffers: ok")


if __name__ == "__main__":
    main()
