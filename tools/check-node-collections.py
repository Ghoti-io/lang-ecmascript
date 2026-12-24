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
"""The collections differential: JSON, Map, Set, WeakMap and WeakSet over generated programs, against the pinned Node (tools/node-oracle/PIN).

A case is one expression whose value is a string of what was seen: the values, the order of keys, the calls of a reviver, a replacer, a
getter, toJSON or a method of a set-like object, and the name of an error. JSON texts are made from the grammar and then, for half of them,
damaged by a unit. Programs over a Map or a Set change the collection while iterators and forEach walk it.

Left out, because the pinned Node does not have them: getOrInsert and getOrInsertComputed. When a collection happens is not observable
here, so WeakRef and FinalizationRegistry are not compared (tests/unit/test_weak.cpp holds them).

Usage: check-node-collections.py --driver T262_EXEC [--engine podman|docker] [--count N] [--seed S] [--keep DIR]
       check-node-collections.py --selftest
"""
import argparse
import importlib.util
import os
import random
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("numbers_differential", os.path.join(HERE, "check-node-numbers.py"))
numbers = importlib.util.module_from_spec(spec)
spec.loader.exec_module(numbers)
nb = numbers.nb


def fail(message):
    print("check-node-collections: %s" % message, file=sys.stderr)
    raise SystemExit(1)


PROGRAM = r"""
function __s(v) {
  var out = '"';
  for (var i = 0; i < v.length; i++) {
    var u = v.charCodeAt(i);
    out += u >= 32 && u < 127 && u !== 92 ? v[i] : '\\' + u.toString(16) + ';';
  }
  return out + '"';
}
function __n(v) {
  if (typeof v === "string") return __s(v);
  if (typeof v === "number") return v === 0 && 1 / v < 0 ? "-0" : String(v);
  if (typeof v === "bigint") return v + "n";
  if (typeof v === "symbol") return String(v);
  if (typeof v !== "object" || v === null) return typeof v === "function" ? "function" : String(v);
  var named = __pool.indexOf(v);
  if (named >= 0) return "#" + named;
  var out = "", keys = Object.keys(v);
  for (var i = 0; i < keys.length; i++) out += (i ? "," : "") + __s(keys[i]) + ":" + __n(v[keys[i]]);
  return (Array.isArray(v) ? "[" + v.length + "|" : Object.getPrototypeOf(v) === Object.prototype ? "{" : "?{") + out + "}";
}
var __pool = [{}, {}, function () {}, [], Symbol("p"), Symbol("q")];
function __t(f) { try { return String(f()); } catch (e) { return "throws " + (e instanceof Error ? e.name : e); } }
// A reviver that logs its calls and answers by turns what `turn` says.
function __r(log, turn) {
  var n = 0;
  return function (k, v, c) {
    var t = turn[n++ % turn.length];
    log.push(__s(k) + (Array.isArray(this) ? "[" : "{") + __s("" + c.source) + Object.keys(c).length);
    if (t === 1) return undefined;
    if (t === 2) { for (var x in this) { if (x !== k) { this[x] = 1; break; } } }
    if (t === 3) return [v];
    if (t === 4) { this.zz = [1]; }
    if (t === 5) { for (var y in this) { if (y !== k) { delete this[y]; break; } } }
    return v;
  };
}
function __p(log, turn) {
  var n = 0;
  return function (k, v) {
    var t = turn[n++ % turn.length];
    log.push(__s(k) + (Array.isArray(this) ? "[" : "{") + typeof v);
    return t === 1 ? undefined : t === 2 ? "r" : t === 3 && n < 40 ? {k: v} : t === 4 ? Object(1.5) : v;
  };
}
function __j(log, v) { return {a: 1, toJSON: function (k) { log.push("toJSON" + __s(k)); return v; }}; }
function __getter(log, v) { return {get g() { log.push("get"); return v; }, h: 1}; }
// Runs a program over a collection: each step is a function of it and of the open iterators.
function __walk(c, steps) {
  var log = [], its = [];
  for (var i = 0; i < steps.length; i++) {
    log.push(__t(function () { return steps[i](c, its, log); }));
  }
  log.push(c.size, __n(Array.from(c)));
  return log.join(" ");
}
function __o(c) { return c instanceof Map || c instanceof Set ? c.constructor.name + c.size + __n(Array.from(c)) : c === undefined ? "undefined" : __n(c); }
function __e(it) { var r = it.next(); return r.done + __n(r.value); }
"""

# Keys that are equal in some way or nearly: SameValueZero, not ==.
KEYS = ("0", "-0", "NaN", "0 / 0", "1", "1.5", "'1'", "'a'", "'a' + ''", "'\\u0100'", "''", "null", "undefined", "true", "1n", "BigInt(1)", "2n ** 70n", "4 ** 35",
        "__pool[0]", "__pool[1]", "__pool[2]", "__pool[3]", "__pool[4]", "__pool[5]", "Symbol.iterator", "1e21", "4294967296", "2", "3", "4", "5", "6", "7")
WEAK = ("__pool[0]", "__pool[1]", "__pool[2]", "__pool[3]", "__pool[4]", "__pool[5]", "Symbol.iterator", "Symbol.for('r')", "1", "'a'", "null", "undefined")


def quote(units):
    """A literal of the program for a text of code units."""
    return "'%s'" % "".join(chr(u) if 32 <= u < 127 and u not in (0x27, 0x5C) else "\\u%04x" % u for u in units)


def json_string(rng):
    out = [0x22]
    for _ in range(rng.choice((0, 1, 1, 2, 5, 12, 40, 300))):
        kind = rng.random()
        if kind < 0.6:
            out.append(rng.choice((0x61, 0x62, 0x30, 0x31, 0x20, 0x7F, 0x5F)))
        elif kind < 0.7:
            out.append(rng.choice((0xE9, 0x100, 0x2028, 0xD800, 0xDC00, 0xFFFF)))
        elif kind < 0.85:
            out += [0x5C, ord(rng.choice('"\\/bfnrt'))]
        else:
            out += [ord(c) for c in "\\u" + rng.choice(("0000", "0061", "00e9", "00E9", "2029", "d800", "DFFF", "0022", "005c"))]
    return out + [0x22]


def json_number(rng):
    text = rng.choice(("", "-")) + rng.choice(("0", "1", "7", "12", "9007199254740993", str(rng.randrange(10 ** 25)), "1" + "0" * 30))
    if rng.random() < 0.4:
        text += "." + rng.choice(("0", "5", "25", "000001", str(rng.randrange(10 ** 20)), "9" * 40))
    if rng.random() < 0.3:
        text += rng.choice("eE") + rng.choice(("", "+", "-")) + rng.choice(("0", "1", "05", "20", "308", "324", "400"))
    return [ord(c) for c in text]


def json_text(rng, depth):
    """The units of a random JSON text."""
    space = [ord(rng.choice(" \t\n\r")) for _ in range(rng.choice((0, 0, 0, 1, 2)))]
    kind = rng.randrange(9 if depth else 5)
    if kind == 0:
        body = [ord(c) for c in rng.choice(("null", "true", "false"))]
    elif kind < 3:
        body = json_number(rng)
    elif kind < 5:
        body = json_string(rng)
    else:
        object_ = kind > 6
        body, names = [], []
        for i in range(rng.randrange(5)):
            if i:
                body.append(0x2C)
            if object_:
                names.append(rng.choice(names) if names and rng.random() < 0.3 else
                             [ord(c) for c in '"%s"' % rng.choice(("a", "b", "1", "0", "01", "__proto__", "", "length", "\\u0061", "4294967295", "toJSON"))] if rng.random() < 0.8 else
                             json_string(rng))
                body += names[-1] + [0x3A]
            body += json_text(rng, depth - 1)
        body = [0x7B] + body + [0x7D] if object_ else [0x5B] + body + [0x5D]
    return space + body + space


def damaged(rng, units):
    units = list(units)
    for _ in range(rng.choice((1, 1, 1, 2))):
        at = rng.randrange(len(units) + 1)
        unit = ord(rng.choice('{}[],:"\\/-+.eE0195 utrnfalsbx\'\n\t\x00\x1f\xa0\u2028\ufeff'))
        kind = rng.random()
        if kind < 0.35:
            units[at:at + 1] = []
        elif kind < 0.7:
            units[at:at + 1] = [unit]
        elif kind < 0.9:
            units[at:at] = [unit]
        else:
            units[at:] = []
    return units


def value(rng, depth):
    """A value of a program for JSON.stringify, with the parts of it that call it."""
    kind = rng.randrange(17 if depth else 11)
    if kind < 5:
        return rng.choice(("0", "-0", "1.5", "NaN", "Infinity", "1e21", "1e-7", "-12", "true", "false", "null", "undefined", "Symbol()", "function () {}", "123456789012345680000"))
    if kind < 9:
        return quote([rng.choice((0x61, 0x22, 0x5C, 0x2F, 8, 9, 10, 11, 12, 13, 0, 0x1F, 0x7F, 0xE9, 0x100, 0x2028, 0xD800, 0xDBFF, 0xDC00, 0xDFFF, 0xD83D, 0xDE00)) for _ in range(rng.randrange(8))])
    if kind == 9:
        return rng.choice(("Object(1)", "Object('s')", "Object(false)", "Object(Symbol())", "new Map([[1, 2]])", "Object(-0)", "Object.create({p: 1})", "new Uint8Array(2)",
                           "JSON.rawJSON('1e1000')", "JSON.rawJSON('\"\\\\u0061\"')", "JSON.rawJSON(null)", "Object.assign(Object(2), {valueOf: () => 7})", "Object.assign(Object('s'), {toString: () => 't'})"))
    if kind == 10:
        return "1n" if rng.random() < 0.2 else "[]"
    if kind < 13:
        return "[%s]" % ", ".join("" if rng.random() < 0.05 else value(rng, depth - 1) for _ in range(rng.randrange(1, 5)))
    if kind == 13:
        return "__j(log, %s)" % value(rng, depth - 1)
    if kind == 14:
        return "__getter(log, %s)" % value(rng, depth - 1)
    return "{%s}" % ", ".join("%s: %s" % (rng.choice(("a", "b", "1", "0", "'x y'", "'\\ud800'", "['__proto__']", "[Symbol()]", "toJSON", "'\"'")), value(rng, depth - 1)) for _ in range(rng.randrange(5)))


def step(rng, is_map, key):
    """One step of a program over a Map or a Set `c`, with iterators `i`."""
    k, v = key(), key()
    choices = ["c.%s === c" % ("set(%s, %s)" % (k, v) if is_map else "add(%s)" % k)] * 5
    choices += ["c.delete(%s)" % k] * 4 + ["c.has(%s)" % k, "c.clear()"]
    choices += ["i.push(c%s())" % rng.choice((".keys", ".values", ".entries", "[Symbol.iterator]"))] * 2 + ["i.length ? __e(i[%d %% i.length]) : ''" % rng.randrange(4)] * 6
    if is_map:
        choices += ["__n(c.get(%s))" % k] * 2
    act = rng.choice(("c.delete(k)", "c.delete(%s)" % k, "(c.delete(k), n < 9 && %s)" % ("c.set(k, n)" if is_map else "c.add(k)"), "n < 9 && %s" % ("c.set(n, n)" if is_map else "c.add(n)"),
                      "n === 2 && c.clear()", "0"))
    choices.append("(() => { var n = 0, s = ''; c.forEach(function (v, k, o) { n++; s += __n(k) + __n(v) + (o === c); %s; }); return s; })()" % act)
    return "(c, i, l) => " + rng.choice(choices)


def cases(rng, rounds):
    """(kind, category, expression, None), the kind being the one check-node-numbers.py names "node"."""
    out = []

    def case(category, expression):
        out.append(("node", category, "__t(() => %s)" % expression, None))

    def turns(most):
        return "[%s]" % ", ".join(str(rng.choice((0, 0, 0, rng.randrange(most)))) for _ in range(rng.randrange(1, 8)))

    def key():
        return rng.choice(KEYS)

    def listed(most, pool=KEYS):
        return "[%s]" % ", ".join(rng.choice(pool) for _ in range(rng.randrange(most)))

    for _ in range(rounds):
        text = json_text(rng, 3)
        case("parse", "__n(JSON.parse(%s))" % quote(text))
        case("parse, damaged", "__n(JSON.parse(%s))" % quote(damaged(rng, text)))
        case("parse, damaged", "__n(JSON.parse(%s))" % quote(damaged(rng, json_text(rng, 1))))
        case("reviver", "(() => { var log = [], r; r = __t(() => __n(JSON.parse(%s, __r(log, %s)))); return r + log.join(); })()" % (quote(text), turns(6)))
        raw = quote(json_text(rng, 0) if rng.random() < 0.6 else damaged(rng, json_text(rng, 0)))
        case("rawJSON", "(r => JSON.stringify([r, JSON.isRawJSON(r), JSON.isRawJSON({rawJSON: '1'})]))(JSON.rawJSON(%s))" % raw)
        replacer = rng.choice(("undefined", "null", "['a', 1, 'b', Object('0'), 'a']", "[]", "__p(log, %s)" % turns(5), "__p(log, %s)" % turns(5)))
        space = rng.choice(("undefined", "''", "1", "'\\t'", "11", "2.9", "'abcdefghijkl'", "Object(3)", "Object('-')", "true", "-1", "NaN"))
        case("stringify", "(() => { var log = [], r; r = __t(() => __n(JSON.stringify(%s, %s, %s))); return r + log.join(); })()" % (value(rng, 3), replacer, space))
        for is_map in (True, False):
            start = "new Map([%s])" % ", ".join("[%s, %s]" % (key(), key()) for _ in range(rng.randrange(6))) if is_map else "new Set(%s)" % listed(8)
            if rng.random() < 0.05:
                start = "new %s(Array.from({length: %d}, (_, i) => %s))" % (("Map", rng.randrange(300), "[i, i]") if is_map else ("Set", rng.randrange(300), "i"))
            case("Map" if is_map else "Set", "__walk(%s, [%s])" % (start, ", ".join(step(rng, is_map, key) for _ in range(rng.randrange(3, 14)))))
        name = rng.choice(("union", "intersection", "difference", "symmetricDifference", "isSubsetOf", "isSupersetOf", "isDisjointFrom"))
        other = "new Set(%s)" % listed(9)
        if rng.random() < 0.5:
            other = ("{get size() { l.push('size'); return %s; }, has(k) { l.push('has' + __n(k)); %s; return s.has(k); }, keys() { l.push('keys'); return s.values(); }}"
                     % (rng.choice(("s.size", "s.size", "0", "99", "NaN", "'3'", "-1", "Infinity")), rng.choice(("0", "a.delete(k)", "a.clear()"))))
            case("set methods", "(() => { var l = [], s = new Set(%s), a = new Set(%s); return __t(() => __o(a.%s(%s))) + __o(a) + l.join(); })()" % (listed(9), listed(9), name, other))
        else:
            case("set methods", "__o(new Set(%s).%s(%s))" % (listed(9), name, other))
        case("groupBy", "__o(Map.groupBy(%s, (k, i) => %s))" % (listed(9), rng.choice(("k", "typeof k", "i % 2", "-0", "i ? NaN : 0 / 0"))))
        weak = rng.choice(("WeakMap", "WeakSet"))
        parts = []
        for _ in range(rng.randrange(2, 9)):
            k = rng.choice(WEAK[:7] if rng.random() < 0.8 else WEAK)
            parts.append(rng.choice(("w.%s === w" % ("set(%s, %d)" % (k, rng.randrange(9)) if weak == "WeakMap" else "add(%s)" % k), "w.has(%s)" % k, "w.delete(%s)" % k)
                                    + (("w.get(%s)" % k,) if weak == "WeakMap" else ())))
        case(weak, "(() => { var w = new %s(), l = []; %s return l.join(); })()" % (weak, " ".join("l.push(__t(() => %s));" % p for p in parts)))
    return out


LEFT_OUT = dict.fromkeys(("Map.prototype.getOrInsert", "Map.prototype.getOrInsertComputed", "WeakMap.prototype.getOrInsert",
                          "WeakMap.prototype.getOrInsertComputed"), "the pinned Node lacks it")
LEFT_OUT.update(dict.fromkeys(("%MapIteratorPrototype%.next", "%SetIteratorPrototype%.next"), "the walks call it, in the prelude"))


def selftest():
    a, b = cases(random.Random(1), 4), cases(random.Random(1), 4)
    if a != b or len(a) < 40:
        fail("selftest: the same seed gave different cases, or too few (%d)" % len(a))
    many = cases(random.Random(2), 200)
    for wanted in ("__proto__", "\\ud800", "toJSON", "forEach", "symmetricDifference", "rawJSON", "WeakSet", "JSON.parse('')"):
        if not any(wanted in c[2] for c in many):
            fail("selftest: no case has %s" % wanted)
    if quote([0x27, 0x5C, 0x61, 0xD800]) != "'\\u0027\\u005ca\\ud800'":
        fail("selftest: a literal is written wrongly")
    for name in ("__f", "__w", "__bad", "__k", "__i", "__g"):  # the variables of the program that check-node-numbers.py writes around the cases
        if "function %s(" % name in PROGRAM or "var %s " % name in PROGRAM:
            fail("selftest: the prelude and the program around the cases both declare %s" % name)
    numbers.check_coverage("check-node-collections", ("J", "MP", "ST", "WM"), [c[2] for c in many], LEFT_OUT)
    print("check-node-collections: selftest ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--driver")
    parser.add_argument("--engine", default="podman")
    parser.add_argument("--count", type=int, default=2000)
    parser.add_argument("--seed", type=int, default=262)
    parser.add_argument("--keep")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    if not args.driver:
        fail("--driver is required")
    scratch = args.keep or tempfile.mkdtemp(prefix="glecma-collections.")
    os.makedirs(scratch, exist_ok=True)
    os.chmod(scratch, 0o755)
    everything = cases(random.Random(args.seed), args.count)
    chunks = [everything[i:i + 1000] for i in range(0, len(everything), 1000)]
    answers, banner = numbers.run_node(args.engine, nb.read_pin(), chunks, scratch, PROGRAM)
    tally, problems, pairs = {}, [], []
    for i, (chunk, theirs) in enumerate(zip(chunks, answers)):
        if len(theirs) != len(chunk):
            fail("the oracle answered %d of the %d cases of program %d" % (len(theirs), len(chunk), i))
        for (_, category, _, _), answer in zip(chunk, theirs):
            row = tally.setdefault(category, [0, set()])
            row[0] += 1
            row[1].add(answer)
        path = "%s/ours%d.js" % (scratch, i)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(numbers.ours_program(chunk, theirs, PROGRAM))
        pairs.append(("collections:%d" % i, path))
    ours = nb.run_ours(args.driver, pairs)
    for (ident, _), chunk, theirs in zip(pairs, chunks, answers):
        verdict, detail = ours[ident]
        if verdict != "PASS":
            first = detail.split("#", 1)[1].split("=", 1)[0] if "#" in detail else ""
            more = "\n    first: %s\n    oracle: %s" % (chunk[int(first)][2][:400], theirs[int(first)][:200]) if first.isdigit() else ""
            problems.append("%s: %s %s%s" % (ident, verdict, detail[:300], more))
    print("check-node-collections: %s: %d cases" % (banner, len(everything)))
    for category in sorted(tally):
        print("check-node-collections:   %-18s %6d, %d different answers" % (category, tally[category][0], len(tally[category][1])))
    if problems:
        for p in problems[:20]:
            print("check-node-collections: " + p, file=sys.stderr)
        fail("%d problem(s)" % len(problems))
    print("check-node-collections: ok")


if __name__ == "__main__":
    main()
