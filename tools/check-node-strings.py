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
"""The strings differential: the methods of String over a generated corpus, against the pinned Node (tools/node-oracle/PIN).

Node has full ICU and runs with LC_ALL=und, so localeCompare and the locale case methods answer for the root locale, as this
library's do. A case is one expression; its value is written with every code unit outside ASCII escaped, so an unpaired surrogate
is compared as itself. The strings come from pools that make matches, ties and overlaps likely (few letters), from the scripts
whose case, composition or collation has rules of its own, and from unpaired surrogates.

Left out: a regular expression, and a pattern that is a primitive with a method of the pattern's symbol on its prototype, where
the edition and V8 13.6 differ (the edition asks an object alone; tests/unit/test_stringbuiltins.cpp holds it).

Usage: check-node-strings.py --driver T262_EXEC [--engine podman|docker] [--count N] [--seed S] [--keep DIR]
       check-node-strings.py --selftest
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
    print("check-node-strings: %s" % message, file=sys.stderr)
    raise SystemExit(1)


PROGRAM = r"""
function __s(v) {
  var out = '"';
  for (var i = 0; i < v.length; i++) {
    var u = v.charCodeAt(i);
    out += u >= 32 && u < 127 ? v[i] : '\\' + u.toString(16) + ';';
  }
  return out + '"';
}
function __n(v) {
  if (typeof v === "string") return __s(v);
  if (typeof v === "number") return v === 0 && 1 / v < 0 ? "-0" : String(v);
  if (typeof v !== "object" || v === null) return String(v);
  var out = "";
  for (var i = 0; i < v.length; i++) out += (i ? "," : "") + __n(v[i]);
  return "[" + out + "]";
}
function __t(f) { try { return f(); } catch (e) { return "throws " + e.name; } }
function __m(m, i, s) { return "<" + m + i + s.length + "$&>"; }
"""

# Ranges of code points. The first few are a small alphabet, where searches find something.
SMALL = "ab"
POOLS = ((0x20, 0x7F), (0x41, 0x7B), (0xA0, 0x180), (0x180, 0x250), (0x300, 0x370), (0x370, 0x400), (0x400, 0x530), (0x530, 0x590), (0x590, 0x700),
         (0x900, 0xE00), (0xE00, 0xF00), (0xF00, 0xFFF), (0x10A0, 0x1200), (0x1E00, 0x2000), (0x2000, 0x2100), (0x2100, 0x2400), (0x2C00, 0x2E00),
         (0x3000, 0x3100), (0x4E00, 0x4F00), (0xA640, 0xA7FF), (0xAC00, 0xAD00), (0xD800, 0xE000), (0xF900, 0xFB50), (0xFB50, 0x10000),
         (0x10000, 0x10500), (0x16D40, 0x16D80), (0x17000, 0x17100), (0x1D400, 0x1D800), (0x1E900, 0x1E960), (0x1F300, 0x1F700), (0x20000, 0x20100),
         (0, 0x20), (0xE0000, 0xE0200))
SPACES = (9, 10, 11, 12, 13, 32, 0xA0, 0x1680, 0x180E, 0x2000, 0x200A, 0x200B, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000, 0xFEFF, 0x85, 0x41)
SIGMA = (0x3A3, 0x3A3, 0x391, 0x3B1, 0x301, 0x2E, 0x20, 0x345, 0xAD, 0x31, 0x1D7F6, 0x10400, 0xD801)


def literal(points):
    out = ""
    for p in points:
        if 32 <= p < 127 and chr(p) not in "'\\":
            out += chr(p)
        elif p < 0x10000:
            out += "\\u%04x" % p
        else:
            out += "\\u{%x}" % p
    return "'%s'" % out


def word(rng, most=5, pools=None):
    pools = pools or (rng.choice(POOLS), rng.choice(POOLS))
    return [rng.randrange(*pools[0 if rng.random() < 0.7 else 1]) for _ in range(rng.randrange(most))]


def small(rng, most):
    """Points of a small alphabet, in one byte or in two, at times periodic, so a search has near misses."""
    letters = [ord(c) for c in SMALL] + ([0x100] if rng.random() < 0.3 else [])
    some = [rng.choice(letters) for _ in range(rng.randrange(most))]
    if rng.random() < 0.3:
        period = some[:rng.randrange(1, 6)] or [97]
        some = (period * most)[:len(some)]
    return some


def position(rng):
    return rng.choice(("undefined", "0", "-0", "1", "2", "3", "7", "20", "-1", "-2", "-9", "0.9", "-0.9", "NaN", "Infinity", "-Infinity", "4294967296", "'2'", "null", "1e300"))


def cases(rng, rounds):
    """(kind, category, expression, None), the kind being the one check-node-numbers.py names "node"."""
    out = []

    def case(category, expression):
        out.append(("node", category, "__t(() => %s)" % expression, None))

    for _ in range(rounds):
        # Collation: two words with a common beginning, so that the later levels decide.
        pools = (rng.choice(POOLS), rng.choice(POOLS))
        start = word(rng, 4, pools)
        for _ in range(4):
            a, b = literal(start + word(rng, 4, pools)), literal(start + word(rng, 4, pools))
            case("localeCompare", "Math.sign(%s.localeCompare(%s))" % (a, b))
        s = literal(word(rng, 9))
        for form in ("NFC", "NFD", "NFKC", "NFKD"):
            case("normalize", "%s.normalize('%s')" % (s, form))
        s = literal([rng.choice(SIGMA) for _ in range(rng.randrange(8))] if rng.random() < 0.4 else word(rng, 9))
        case("case mapping", "[%s.toUpperCase(), %s.toLowerCase(), %s.toLocaleUpperCase(), %s.toLocaleLowerCase()]" % (s, s, s, s))
        s = literal([rng.choice(SPACES) for _ in range(rng.randrange(6))] + word(rng, 3) + [rng.choice(SPACES) for _ in range(rng.randrange(6))])
        case("trim", "[%s.trim(), %s.trimStart(), %s.trimEnd()]" % (s, s, s))
        s = literal(word(rng, 9))
        case("well-formedness", "[%s.isWellFormed(), %s.toWellFormed()]" % (s, s))
        s = literal(word(rng, 9))
        case("iteration", "[...%s]" % s)
        # Searching, over text long enough for each way the search has.
        text, needle = small(rng, rng.choice((6, 40, 300))), small(rng, rng.choice((3, 8, 70)))
        if text and rng.random() < 0.6:
            at = rng.randrange(len(text))
            needle = text[at:at + rng.randrange(1, 40)]
        t, n = literal(text), literal(needle)
        case("search", "[%s.indexOf(%s, %s), %s.lastIndexOf(%s, %s), %s.includes(%s, %s)]" % (t, n, position(rng), t, n, position(rng), t, n, position(rng)))
        case("search", "[%s.startsWith(%s, %s), %s.endsWith(%s, %s)]" % (t, n, position(rng), t, n, position(rng)))
        case("split", "%s.split(%s, %s)" % (t, n, position(rng)))
        pattern = literal([ord(c) for c in rng.choice(("$&", "[$`]", "$'", "$$", "$1", "$<a>", "$", "x", "$$&", "$`$'", "$0", ""))])
        case("replace", "[%s.replace(%s, %s), %s.replaceAll(%s, %s)]" % (t, n, pattern, t, n, pattern))
        case("replace", "[%s.replace(%s, __m), %s.replaceAll(%s, __m)]" % (t, n, t, n))
        # Parts and positions.
        s = literal(word(rng, 9))
        for name in ("slice", "substring", "substr"):
            case("parts", "%s.%s(%s, %s)" % (s, name, position(rng), position(rng)))
        at = position(rng)
        case("units", "[%s.at(%s), %s.charAt(%s), %s.charCodeAt(%s), %s.codePointAt(%s)]" % (s, at, s, at, s, at, s, at))
        count = rng.choice(("0", "1", "3", "2.9", "-0.9", "-1", "Infinity", "NaN", "'2'", "undefined"))
        case("building", "%s.repeat(%s)" % (s, count))
        fill = rng.choice(("undefined", literal(word(rng, 4)), "''", "1"))
        case("building", "[%s.padStart(%d, %s), %s.padEnd(%d, %s)]" % (s, rng.randrange(20), fill, s, rng.randrange(20), fill))
        case("building", "%s.concat(%s, %s)" % (s, literal(word(rng, 4)), position(rng)))
        case("building", "[String.fromCharCode(%s, %s), String.fromCodePoint(%d, %d)]" % (position(rng), rng.randrange(1 << 18), rng.randrange(0x110000), rng.randrange(0x110000)))
        case("building", "String.fromCodePoint(%s)" % position(rng))
        name = rng.choice(("anchor", "big", "blink", "bold", "fixed", "fontcolor", "fontsize", "italics", "link", "small", "strike", "sub", "sup"))
        case("HTML", "%s.%s(%s)" % (s, name, rng.choice(("'\"a\"\"'", "undefined", s))))
    return out


LEFT_OUT = {
    "String.prototype.match": "it makes a regular expression", "String.prototype.matchAll": "it makes a regular expression",
    "String.prototype.search": "it makes a regular expression", "String.raw": "check-node-builtins calls it",
    "String.prototype.toString": "check-node-builtins calls it", "String.prototype.valueOf": "check-node-builtins calls it",
    "String.prototype.trimLeft": "the same function as trimStart", "String.prototype.trimRight": "the same function as trimEnd",
    "%StringIteratorPrototype%.next": "a spread calls it",
}


def selftest():
    a, b = cases(random.Random(1), 4), cases(random.Random(1), 4)
    if a != b or len(a) < 80:
        fail("selftest: the same seed gave different cases, or too few (%d)" % len(a))
    many = cases(random.Random(2), 200)
    for wanted in ("'\\ud8", "\\u{", "\\u03a3", "Infinity"):
        if not any(wanted in c[2] for c in many):
            fail("selftest: no case has %s" % wanted)
    if literal([0x27, 0x5C, 0x61, 0xD800, 0x1F600]) != "'\\u0027\\u005ca\\ud800\\u{1f600}'":
        fail("selftest: a literal is written wrongly")
    numbers.check_coverage("check-node-strings", ("T",), [c[2] for c in many], LEFT_OUT)
    print("check-node-strings: selftest ok")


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
    scratch = args.keep or tempfile.mkdtemp(prefix="glecma-strings.")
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
        pairs.append(("strings:%d" % i, path))
    ours = nb.run_ours(args.driver, pairs)
    for (ident, _), chunk, theirs in zip(pairs, chunks, answers):
        verdict, detail = ours[ident]
        if verdict != "PASS":
            first = detail.split("#", 1)[1].split("=", 1)[0] if "#" in detail else ""
            more = "\n    first: %s\n    oracle: %s" % (chunk[int(first)][2][:400], theirs[int(first)][:200]) if first.isdigit() else ""
            problems.append("%s: %s %s%s" % (ident, verdict, detail[:300], more))
    print("check-node-strings: %s: %d cases" % (banner, len(everything)))
    for category in sorted(tally):
        print("check-node-strings:   %-18s %6d, %d different answers" % (category, tally[category][0], len(tally[category][1])))
    if problems:
        for p in problems[:20]:
            print("check-node-strings: " + p, file=sys.stderr)
        fail("%d problem(s)" % len(problems))
    print("check-node-strings: ok")


if __name__ == "__main__":
    main()
