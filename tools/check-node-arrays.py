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
"""The arrays differential: the methods of Array over generated receivers, against the pinned Node (tools/node-oracle/PIN).

A case is one call of a method of Array.prototype, of Array.from or of Array.of. The receiver is an array with or without
holes, one with an accessor among its elements, one whose holes a prototype fills, an array-like object, one whose length is
near 2^53, or a proxy that records each internal method the call asks of it. The callback may change the receiver while it is
walked, and the species may be missing, wrong, or an object with ideas of its own. A case answers the completion, what the
receiver is afterwards, and what was recorded, in order.

Left out, because the edition leaves it to the engine: the order of a sort whose comparator is inconsistent, and which pairs a
comparator is called with or converts to a string again. Left out, because V8 differs: the arguments toLocaleString hands each
element, and when a join under way is looked for (V8 does after it read the length and the separator, which only a receiver that
records shows).

Usage: check-node-arrays.py --driver T262_EXEC [--engine podman|docker] [--count N] [--seed S] [--keep DIR]
       check-node-arrays.py --selftest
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
    print("check-node-arrays: %s" % message, file=sys.stderr)
    raise SystemExit(1)


PROGRAM = r"""
var __log;
function __n(v) { return v; }
function __v(v, depth) {
  if (typeof v === "string") return "'" + v + "'";
  if (typeof v === "number") return v === 0 && 1 / v < 0 ? "-0" : String(v);
  if (typeof v === "function") return "function";
  if (typeof v === "symbol") return "symbol";
  if (typeof v !== "object" || v === null) return String(v);
  if (depth > 2) return "...";
  var out = Array.isArray(v) ? "A" : "O", keys = Reflect.ownKeys(v);
  for (var i = 0; i < keys.length; i++) {
    if (typeof keys[i] === "symbol") continue;
    var d = Reflect.getOwnPropertyDescriptor(v, keys[i]);
    out += (i ? "," : "{") + keys[i] + ":" + ("value" in d ? __v(d.value, depth + 1) : "accessor");
    if (keys[i] !== "length" && !(d.enumerable && d.configurable && (d.writable || !("value" in d)))) out += "!";
  }
  return out + "}";
}
function __t(make, call) {
  __log = "";
  var o = make(), r;
  try { r = call(o); r = r === o ? "itself" : __v(r, 0); } catch (e) { r = "throws " + e.name; }
  return r + " | " + __v(o.__target || o, 0) + " | " + __log;
}
function __brief(v) { return typeof v === "object" && v !== null ? "object" : typeof v === "function" ? "function" : typeof v === "symbol" ? "symbol" : __v(v, 0); }
function __spy(target) {
  var h = {};
  ["getPrototypeOf", "setPrototypeOf", "isExtensible", "preventExtensions", "getOwnPropertyDescriptor", "defineProperty", "has",
    "get", "set", "deleteProperty", "ownKeys"].forEach(function (name) {
    h[name] = function (t, k, v) {
      if (name === "get" && k === "__target") return t;
      __log += name + " " + __brief(k) + (name === "set" ? " " + __brief(v) : "") + ";";
      return Reflect[name].apply(null, arguments);
    };
  });
  return new Proxy(target, h);
}
function __get(a, i, v) { Object.defineProperty(a, i, {get: function () { __log += "get " + i + ";"; return v; }, enumerable: true, configurable: true}); return a; }
function __below(a, proto) { Object.setPrototypeOf(proto, Object.getPrototypeOf(a)); return Object.setPrototypeOf(a, proto); }
function __species(a, C) { a.constructor = {}; a.constructor[Symbol.species] = C; return a; }
function __ctor(a, C) { a.constructor = C; return a; }
function __saw(v, k) { __log += "saw " + __brief(v) + " " + __brief(k) + ";"; }
function __Odd(n) { __log += "new " + __brief(n) + ";"; this.length = 7; this[1] = "old"; }
function __Closed(n) { __log += "new " + __brief(n) + ";"; return Object.freeze([]); }
function __Fixed() { return Object.defineProperty({}, "0", {value: 1}); }
class __Sub extends Array {}
function __obj(name) { return {toString: function () { __log += "text " + name + ";"; return name; }, valueOf: function () { __log += "number " + name + ";"; return 1; }}; }
function __plain(name) { return {toString: function () { return name; }}; }
function __num(x, y) { return x < y ? -1 : x > y ? 1 : 0; }
function __by(x, y) { return x.k - y.k; }
"""

VALUES = ("0", "-0", "1", "2", "3", "10", "9", "-1", "1.5", "1e21", "NaN", "undefined", "null", "'a'", "'b'", "''", "'10'", "'\\u00e9'",
          "'\\uffff'", "'\\u{10000}'", "true", "Infinity")
POSITIONS = ("undefined", "0", "-0", "1", "2", "3", "5", "-1", "-2", "-9", "0.9", "-0.9", "NaN", "Infinity", "-Infinity", "4294967296",
             "'2'", "null", "1e300", "__obj('n')")


def elements(rng, most, holes):
    out = []
    for _ in range(rng.randrange(most)):
        r = rng.random()
        out.append("" if r < holes else "[%s]" % rng.choice(VALUES) if r > 0.95 else "__obj('e%d')" % len(out) if r > 0.92 else rng.choice(VALUES))
    return out


def receiver(rng, most=9):
    """An expression that makes a receiver."""
    items = elements(rng, rng.choice((most, most, 40)), rng.choice((0, 0, 0.3, 0.8)))
    text = "[%s]" % "".join(i + "," for i in items)
    r = rng.random()
    if r < 0.15 and items:
        text = "__get(%s, %d, %s)" % (text, rng.randrange(len(items)), rng.choice(VALUES))
    elif r < 0.27:
        text = "__below(%s, {%d: 'p', %d: 'q'})" % (text, rng.randrange(9), rng.randrange(40))
    elif r < 0.42:
        pairs = "".join("%d: %s, " % (i, v) for i, v in enumerate(items) if v)
        text = "({%slength: %s})" % (pairs, rng.choice((str(len(items)), "'%d'" % len(items), "%d.7" % len(items), "-3", "undefined", "3")))
    elif r < 0.47:
        text = "Object.assign(%s, {length: %d})" % (text, rng.choice((100, 1500, 70000)))
    elif r < 0.50:
        text = "Object.%s(%s)" % (rng.choice(("freeze", "seal", "preventExtensions")), text)
    elif r < 0.53:
        text = "Object.defineProperty(%s, 'length', {writable: false})" % text
    if rng.random() < 0.25 and "70000" not in text:
        text = "__spy(%s)" % text
    return text


def finds_one(make):
    """Whether an array-like of near_the_end has an element 1 below its length, where a walk back from the end stops."""
    length = int(re.search(r"length: (\d+)", make).group(1))
    return any(int(at) < length for at in re.findall(r"(\d+): 1,", make))


def near_the_end(rng):
    """An array-like of nearly 2^53 elements, and a call whose work is near its end."""
    last = 9007199254740991
    length = last - rng.randrange(4)
    pairs = "".join("%d: %s, " % (last - 1 - i, rng.choice(VALUES)) for i in range(6) if rng.random() < 0.6)
    make = "({%slength: %d})" % (pairs, length)
    call = rng.choice(("pop.call(o)", "push.call(o, 1)", "push.call(o, 1, 2, 3)", "indexOf.call(o, 1, -5)", "lastIndexOf.call(o, 1, -1) >= 0", "includes.call(o, undefined, -5)",
                       "slice.call(o, -4)", "at.call(o, -2)", "copyWithin.call(o, -5, -3)", "fill.call(o, 7, -3)", "splice.call(o, -3, 1)",
                       "splice.call(o, -2, 0, 8, 9)", "splice.call(o, -2, 0, 5)", "unshift.call(o, 1, 2, 3, 4)", "toSpliced.call(o, 0, 0, 1, 2, 3, 4)", "with.call(o, 0, 1)",
                       "toReversed.call(o)", "concat.call([1], Object.assign(o, {[Symbol.isConcatSpreadable]: true}))"))
    if "lastIndexOf" in call and not finds_one(make):
        call = "at.call(o, -1)"  # V8 goes through every index below, 2^53 of them, and never ends
    if call.startswith("concat"):
        call = "push.call(o, 1, 2, 3, 4)"
    return "%s" % make, "Array.prototype.%s" % call


def callback(rng, answer):
    """A callback that notes what it is given, may change the receiver, and answers `answer` of v and k."""
    change = ""
    if rng.random() < 0.35:
        at = rng.randrange(6)
        change = "if (k === %d) %s; " % (at, rng.choice((
            "a.length = %d" % rng.randrange(8), "delete a[%d]" % rng.randrange(9), "a[%d] = 'new'" % rng.randrange(12),
            "Array.prototype.push.call(a, 'more')", "a.length = 0", "__get(a, %d, 'g')" % rng.randrange(9), "throw new RangeError('x')")))
    return "function (v, k, a) { 'use strict'; __saw(v, k); if (this !== undefined) __log += 'this ' + __brief(this) + ';'; %sreturn %s; }" % (change, answer)


COPYING = ("concat", "filter", "flat", "flatMap", "map", "slice", "splice")


def cases(rng, rounds):
    """(kind, category, expression, None), the kind being the one check-node-numbers.py names "node"."""
    out = []

    def case(category, make, call):
        out.append(("node", category, "__t(function () { return %s; }, function (o) { return %s; })" % (make, call), None))

    def method(name, make, args):
        case(name, make, "Array.prototype.%s.call(%s)" % (name, ", ".join(["o"] + args)))

    def with_species(name, make):
        if name in COPYING and rng.random() < 0.35 and "freeze" not in make and "seal" not in make and "prevent" not in make:
            inner = make[6:-1] if make.startswith("__spy(") else make
            wrapped = rng.choice(("__species(%s, __Odd)", "__species(%s, __Closed)", "__species(%s, __Fixed)", "__species(%s, null)", "__species(%s, undefined)",
                                  "__species(%s, 1)", "__species(%s, Math.max)", "__ctor(%s, undefined)", "__ctor(%s, null)", "__ctor(%s, 1)",
                                  "__ctor(%s, __Sub)", "__ctor(%s, Object)")) % inner
            return "__spy(%s)" % wrapped if make.startswith("__spy(") else wrapped
        return make

    p = lambda: rng.choice(POSITIONS)
    v = lambda: rng.choice(VALUES)
    some = lambda most: [v() for _ in range(rng.randrange(most))]
    for _ in range(rounds):
        for name in ("at", "keys", "values", "entries", "pop", "shift", "reverse", "toReversed"):
            args = [p()] if name == "at" else []
            make = receiver(rng)
            if name in ("keys", "values", "entries"):
                if "70000" not in make:
                    case(name, make, "Array.from(Array.prototype.%s.call(o))" % name)
            else:
                method(name, make, args)
        method("push", receiver(rng), some(4))
        method("unshift", receiver(rng), some(4))
        method("concat", with_species("concat", receiver(rng)),
               rng.choice((some(4), [receiver(rng, 5)], [receiver(rng, 5), v()], ["{length: 3, 1: 'x', [Symbol.isConcatSpreadable]: true}"], ["Object.assign([1, 2], {[Symbol.isConcatSpreadable]: false})"])))
        method("copyWithin", receiver(rng), [p(), p(), p()][:rng.randrange(1, 4)])
        method("fill", receiver(rng), [v(), p(), p()][:rng.randrange(1, 4)])
        method("slice", with_species("slice", receiver(rng)), [p(), p()][:rng.randrange(3)])
        method("splice", with_species("splice", receiver(rng)), ([p(), p()] + some(5))[:rng.randrange(8)])
        method("toSpliced", receiver(rng), ([p(), p()] + some(5))[:rng.randrange(8)])
        method("with", receiver(rng), [p(), v()])
        for name in ("includes", "indexOf", "lastIndexOf"):
            method(name, receiver(rng), [v(), p()][:rng.randrange(1, 3)])
        method("join", receiver(rng), rng.choice(([], ["undefined"], ["''"], ["'-'"], ["null"], ["__obj('sep')"], ["'\\u0100'"])))
        case("toString", receiver(rng), "Array.prototype.toString.call(o)")
        inner = "[%s]" % ", ".join(rng.choice(("o", "[o]", "b", "[[b], 1]", "''", "2")) for _ in range(rng.randrange(1, 5)))
        case("join inside a join", "[1, 2, 3]", "(function () { var b = [7]; o[%d] = %s; b.push(o); return o.%s + '|' + b.%s; })()" % (
            rng.randrange(4), inner, rng.choice(("join()", "join('-')", "toString()", "toLocaleString()")), rng.choice(("join('+')", "toString()"))))
        case("toString", "({join: %s})" % rng.choice(("1", "undefined", "function () { return 'j'; }")), "Array.prototype.toString.call(o)")
        for name, answer in (("every", "k < 4"), ("some", "k > 4"), ("find", "k > 4"), ("findIndex", "k > 4"), ("findLast", "k < 2"), ("findLastIndex", "k < 2"),
                             ("forEach", "1"), ("filter", "k % 2"), ("map", "k + 1"), ("flatMap", "[v, [k]]")):
            make = with_species(name, receiver(rng))
            if "70000" in make and name.startswith("find"):
                make = "[1, 2, , 4]"
            bad = rng.random() < 0.05
            method(name, make, [rng.choice(("undefined", "{}", "1")) if bad else callback(rng, answer)] + ([rng.choice(("1", "null", "{}"))] if rng.random() < 0.3 else []))
        for name in ("reduce", "reduceRight"):
            fn = "function (m, v, k, a) { __log += __brief(m) + ':'; __saw(v, k); %sreturn k; }" % rng.choice(("", "", "if (k === 2) a.length = 1; ", "if (k === 2) a[9] = 9; "))
            method(name, receiver(rng), [fn] + ([v()] if rng.random() < 0.5 else []))
        depth = rng.choice(([], ["0"], ["1"], ["2"], ["Infinity"], ["-1"], ["'2'"], ["undefined"], ["NaN"]))
        method("flat", with_species("flat", rng.choice((receiver(rng), "[1, [2, , [3, [4, [5]]]], , [[], [[]]]]", "[[1], %s]" % receiver(rng, 5)))), depth)
        # Sorting: the default order over anything, and a consistent comparator over what it orders.
        name = rng.choice(("sort", "toSorted"))
        case(name, receiver(rng).replace("__obj(", "__plain("), "Array.prototype.%s.call(%s)" % (name, rng.choice(("o", "o, undefined", "o, null"))))
        size = rng.choice((5, 17, 33, 70, 300))
        numbers_ = ", ".join("" if rng.random() < 0.05 else rng.choice(("undefined",)) if rng.random() < 0.05 else str(rng.randrange(-size, size)) for _ in range(size))
        method(rng.choice(("sort", "toSorted")), "[%s]" % numbers_, rng.choice(([], ["__num"], ["function (x, y) { return y - x; }"], ["function (x, y) { return {valueOf: function () { return x - y; }}; }"])))
        keyed = ", ".join("{k: %d, i: %d}" % (rng.randrange(1 + size // 4), i) for i in range(size))
        case("stable sort", "[%s]" % keyed, "Array.prototype.%s.call(o, __by).map(function (x) { return x.k + '/' + x.i; }).join()" % rng.choice(("sort", "toSorted")))
        case("sort that throws", "[%s]" % numbers_, "o.sort(function (x, y) { throw new RangeError('x'); })")
        make, call = near_the_end(rng)
        case("near 2^53", make, call)
        source = receiver(rng)
        if "70000" not in source:
            mapper = rng.choice(([], [], ["undefined"], [callback(rng, "[v, k]").replace("a.", "o.").replace("(a,", "(o,").replace("a[", "o[")], ["1"]))
            this = rng.choice(("Array", "Array", "undefined", "__Odd", "__Closed", "__Sub", "Object", "Math.max"))
            case("from", source, "Array.from.call(%s)" % ", ".join([this, "o"] + mapper))
            case("from", source, "Array.from.call(%s, {[Symbol.iterator]: function () { var i = 0; return {next: function () { __log += 'next;'; return {done: !(i < o.length), value: o[i++]}; },"
                 " return: function () { __log += 'return;'; return {}; }}; }}%s)" % (this, "".join(", " + m for m in mapper)))
            case("of", "[]", "Array.of.call(%s)" % ", ".join([this] + some(5)))
        case("constructor", "[]", "%sArray(%s)" % (rng.choice(("", "new ")), ", ".join(rng.choice((["3"], ["-1"], ["1.5"], ["'3'"], ["4294967295"], ["4294967296"], some(4))))))
    return out


def selftest():
    a, b = cases(random.Random(1), 4), cases(random.Random(1), 4)
    if a != b or len(a) < 150:
        fail("selftest: the same seed gave different cases, or too few (%d)" % len(a))
    many = cases(random.Random(2), 200)
    for wanted in ("__spy(", "__below(", "__get([", "__species(", "a.length = ", "90071992547409", "length: 70000", "__Closed", "Infinity"):
        if not any(wanted in c[2] for c in many):
            fail("selftest: no case has %s" % wanted)
    if finds_one("({9007199254740990: 1, 9007199254740986: 2, length: 9007199254740989})") or not finds_one("({9007199254740985: 1, length: 9007199254740989})"):
        fail("selftest: an element at or past the length stops no walk")
    for seed in range(1, 40):
        rng = random.Random(seed)
        for _ in range(200):
            made, call = near_the_end(rng)
            if "lastIndexOf" in call and not finds_one(made):
                fail("selftest: a walk back over 2^53 indices that finds nothing: %s" % made)
    called = {c[1] for c in many}
    with open(os.path.join(os.path.dirname(HERE), "tests", "data-edition-properties.tsv"), encoding="utf-8") as handle:
        rows = [line.rstrip("\n").split("\t") for line in handle]
    for row in rows:
        if row[1] == "Array.prototype" and row[5] != "-" and not row[2].startswith("@@") and row[2] not in called | {"toLocaleString", "sort", "toSorted"}:
            fail("selftest: no case calls Array.prototype.%s" % row[2])
    print("check-node-arrays: selftest ok")

def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--driver")
    parser.add_argument("--engine", default="podman")
    parser.add_argument("--count", type=int, default=60)
    parser.add_argument("--seed", type=int, default=262)
    parser.add_argument("--keep")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    if not args.driver:
        fail("--driver is required")
    scratch = args.keep or tempfile.mkdtemp(prefix="glecma-arrays.")
    os.makedirs(scratch, exist_ok=True)
    os.chmod(scratch, 0o755)
    everything = cases(random.Random(args.seed), args.count)
    chunks = [everything[i:i + 200] for i in range(0, len(everything), 200)]
    answers, banner = numbers.run_node(args.engine, nb.read_pin(), chunks, scratch, PROGRAM)
    tally, problems, pairs = {}, [], []
    for i, (chunk, theirs) in enumerate(zip(chunks, answers)):
        if len(theirs) != len(chunk):
            fail("the oracle answered %d of the %d cases of program %d" % (len(theirs), len(chunk), i))
        if None in theirs:
            fail("the oracle could not run %s" % chunk[theirs.index(None)][2][:400])
        for (_, category, _, _), answer in zip(chunk, theirs):
            row = tally.setdefault(category, [0, set()])
            row[0] += 1
            row[1].add(answer)
        path = "%s/ours%d.js" % (scratch, i)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(numbers.ours_program(chunk, theirs, PROGRAM))
        pairs.append(("arrays:%d" % i, path))
    ours = nb.run_ours(args.driver, pairs)
    for (ident, _), chunk, theirs in zip(pairs, chunks, answers):
        verdict, detail = ours[ident]
        if verdict != "PASS":
            first = detail.split("#", 1)[1].split("=", 1)[0] if "#" in detail else ""
            more = "\n    first: %s\n    oracle: %s" % (chunk[int(first)][2][:400], theirs[int(first)][:200]) if first.isdigit() else ""
            problems.append("%s: %s %s%s" % (ident, verdict, detail[:300], more))
    print("check-node-arrays: %s: %d cases" % (banner, len(everything)))
    for category in sorted(tally):
        print("check-node-arrays:   %-18s %6d, %d different answers" % (category, tally[category][0], len(tally[category][1])))
    if problems:
        for p in problems[:20]:
            print("check-node-arrays: " + p, file=sys.stderr)
        fail("%d problem(s)" % len(problems))
    print("check-node-arrays: ok")


if __name__ == "__main__":
    main()
