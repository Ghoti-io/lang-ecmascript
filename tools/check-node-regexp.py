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
r"""The RegExp differential: random patterns, valid and not, over every flag, against the pinned Node (tools/node-oracle/PIN),
which interprets every pattern.

A case makes a pattern and asks for what `exec` (with its indices and groups, at `lastIndex` 0 and elsewhere), `test`,
`replace`, `split`, `match`, `matchAll` and `search` answer for a short subject of the pattern's alphabet. A quantifier is
never put on a group that holds one, so that no case walks without end.

Where the edition and that engine differ, the case is not generated and a fixed case asserts both answers: a `lastIndex`
or `\\B` between the halves of a pair, a group name inside a group of the same name, an `i` modifier before a negated class under `v`,
and what matches \p{ASCII} under `i` and `v`.

Usage: check-node-regexp.py --driver T262_EXEC [--engine podman|docker] [--count N] [--seed S] [--keep DIR]
       check-node-regexp.py --selftest
"""
import argparse
import importlib.util
import json
import os
import random
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("numbers_differential", os.path.join(HERE, "check-node-numbers.py"))
numbers = importlib.util.module_from_spec(spec)
spec.loader.exec_module(numbers)
nb = numbers.nb


def fail(message):
    print("check-node-regexp: %s" % message, file=sys.stderr)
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
  if (typeof v !== "object" || v === null) return String(v);
  if (!Array.isArray(v)) return "{" + Object.keys(v).map(function (k) { return __s(k) + ":" + __n(v[k]); }).join(",") + "}";
  var out = "";
  for (var i = 0; i < v.length; i++) out += (i ? "," : "") + __n(v[i]);
  return "[" + out + "]";
}
function __t(f) { try { return f(); } catch (e) { return "throws " + e.name; } }
function __x(m) { return m === null ? null : [m.index, Array.from(m), m.groups, m.indices && Array.from(m.indices), m.indices && m.indices.groups]; }
function __c(p, f, s, at, t, lim) {
  return __t(function () {
    var r = new RegExp(p, f), out = [r.source, r.flags];
    out.push(__x(r.exec(s)), r.lastIndex);
    r.lastIndex = at;
    out.push(__x(r.exec(s)), r.lastIndex);
    r.lastIndex = at;
    out.push(r.test(s), r.lastIndex);
    r.lastIndex = 0;
    out.push(s.replace(r, t), s.split(r, lim), s.match(r), s.search(r), r.lastIndex);
    r.lastIndex = 0;
    out.push(Array.from(s.matchAll(new RegExp(p, f.indexOf("g") < 0 ? f + "g" : f)), __x));
    out.push(s.replace(r, function () { return "<" + Array.prototype.slice.call(arguments, 0, -1).map(String).join() + ">"; }));
    return out;
  });
}
"""

# The alphabet of subjects and literals: few letters, so that patterns find them, both cases, a digit, a space, a line
# break, a letter outside ASCII, the two that fold to ASCII letters, a pair and each half alone.
LETTERS = ("a", "a", "a", "b", "b", "c", "A", "B", "1", " ", "\n", "é", "ſ", "K", "\U0001F600", "\ud83d", "\ude00")


def quoted(text):
    out = ""
    for ch in text:
        p = ord(ch)
        if 32 <= p < 127 and ch not in "'\\":
            out += ch
        elif p < 0x10000:
            out += "\\u%04x" % p
        else:
            out += "\\u{%x}" % p
    return "'%s'" % out


class Pattern:
    """A random pattern from the grammar of clause 22.2.1; `u` says whether it is for a Unicode mode. Each part answers its
    text, whether it holds a quantifier (None for an assertion) and whether it can match without taking a character."""

    def __init__(self, rng, mode):
        self.rng, self.mode, self.u, self.groups, self.names = rng, mode, bool(mode), 0, []

    def atom(self, depth):
        rng = self.rng
        k = rng.randrange(20 if depth < 3 else 12)
        if k < 4:
            return rng.choice(("a", "b", "c", "A", "1", " ", "é", "s", "k", "\U0001F600")), False, False
        if k == 4:
            return ".", False, False
        if k == 5:
            body = "".join(rng.choice(("a", "b", "c", "a-c", "A-Z", "\\d", "\\w", "\\s", "é", "\\n", "\U0001F600", "k")) for _ in range(rng.randrange(4)))
            return "[%s%s]" % (rng.choice(("", "^")), body), False, False
        if k == 6:
            return rng.choice(("\\d", "\\D", "\\w", "\\W", "\\s", "\\S", "\\n", "\\t", "\\x61", "\\u0062", "\\0", "\\cJ", "\\/", "\\.")), False, False
        if k == 7:
            return rng.choice(("\\b", "\\b" if self.u else "\\B", "^", "$")), None, True
        if k == 8 and self.groups:
            return "\\%d" % rng.randrange(1, self.groups + 1), False, True
        if k == 9 and self.names:
            return "\\k<%s>" % rng.choice(self.names), False, True
        if k in (10, 11):
            if self.u:
                return rng.choice(("\\p{L}", "\\P{L}", "\\p{Script=Greek}", "\\p{Emoji_Presentation}", "\\u{1F600}", "\\ud83d\\ude00")), False, False
            return rng.choice(("\\ud83d", "\\ude00", "\\ud83d\\ude00", "{", "}", "]", "\\q")), False, False
        if k in (12, 13):
            self.groups += 1
            body, q, empty = self.alternatives(depth + 1)
            return "(%s)" % body, q, empty
        if k == 14:
            self.groups += 1
            name = "n%d" % len(self.names)
            self.names.append(name)
            body, q, empty = self.alternatives(depth + 1)
            return "(?<%s>%s)" % (name, body), q, empty
        if k == 15:
            body, q, empty = self.alternatives(depth + 1)
            return "(?:%s)" % body, q, empty
        if k == 16:
            body, q, _ = self.alternatives(depth + 1)
            return "(?%s%s)" % (rng.choice(("=", "!", "<=", "<!")), body), True, True
        if k == 17:
            body, q, empty = self.alternatives(depth + 1)
            # Under `v` the engine carries an added `i` past its group into a later negated class.
            return "(?%s:%s)" % (rng.choice(("m", "s", "-i", "m-s") if self.mode == "v" else ("i", "m", "s", "-i", "ims", "i-s")), body), q, empty
        return rng.choice(("a", "b")), False, False

    def term(self, depth):
        text, quantified, empty = self.atom(depth)
        # None: an assertion, which takes no quantifier. True: already holds one.
        if quantified is False and self.rng.random() < 0.35:
            q = self.rng.choice(("*", "+", "?", "{2}", "{1,}", "{0,2}", "{3,5}"))
            return text + q + self.rng.choice(("", "", "?")), True, empty or q in ("*", "?", "{0,2}")
        return text, bool(quantified), empty

    def alternatives(self, depth):
        out, quantified, empty = [], False, False
        for _ in range(1 if self.rng.random() < 0.8 else self.rng.randrange(2, 4)):
            terms = [self.term(depth) for _ in range(self.rng.randrange(4 if depth else 6))]
            out.append("".join(t for t, _, _ in terms))
            quantified = quantified or any(q for _, q, _ in terms)
            empty = empty or all(e for _, _, e in terms)
        return "|".join(out), quantified, empty


def case(rng):
    flags = "".join(f for f in "dgimsy" if rng.random() < 0.2)
    mode = rng.choice(("", "", "", "u", "v"))
    flags += mode
    pattern, _, empty = Pattern(rng, mode).alternatives(0)
    if rng.random() < 0.08:
        at = rng.randrange(len(pattern) + 1)
        pattern = pattern[:at] + rng.choice(("(", ")", "[", "]", "{", "}", "*", "+", "\\", "(?<n0>", "\\k<x>", "[b-a]", "(?i", "{2,1}")) + pattern[at:]
    if rng.random() < 0.02:
        flags += rng.choice(("g", "x", "uv"))
    # In a Unicode mode a pattern that can match nothing meets no pair: the engine tries the place between its halves.
    letters = [c for c in LETTERS if not (mode and empty and (ord(c) > 0xFFFF or 0xD800 <= ord(c) < 0xE000))]
    subject = "".join(rng.choice(letters) for _ in range(rng.randrange(12)))
    units = subject.encode("utf-16-le", "surrogatepass")
    units = [int.from_bytes(units[i:i + 2], "little") for i in range(0, len(units), 2)]
    places = [i for i in range(len(units) + 2)
              if not mode or not (0 < i < len(units) and 0xD800 <= units[i - 1] < 0xDC00 <= units[i] < 0xE000)]
    template = "".join(rng.choice(("x", "$&", "$1", "$2", "$$", "$`", "$'", "$<n0>", "$0", "$10", "$", "-")) for _ in range(rng.randrange(4)))
    return "__c(%s, %s, %s, %d, %s, %s)" % (quoted(pattern), quoted(flags), quoted(subject), rng.choice(places), quoted(template),
                                            rng.choice(("undefined", "undefined", "0", "1", "2", "5")))


def cases(rng, count):
    return [("node", "pattern", case(rng), None) for _ in range(count)]


# Expressions on which the edition and the engine differ, with the answer of each.
KNOWN = (
    ("__t(function () { var r = /./gu; r.lastIndex = 1; var m = r.exec('\\u{1F600}x'); return [m.index, m[0]]; })",
     '[0,"\\d83d;\\de00;"]', '[1,"\\de00;"]'),
    ("__t(function () { return new RegExp('(?<a>(?<a>x)|y)').source.length; })", "15", '"throws SyntaxError"'),
    ("'\\u{1F600}c\\u{1F600} \\u00e9B\\u017f'.split(/(?:)\\B/v).length", "4", "3"),
    # A defect of the regular-expression library: this is a SyntaxError. The row fails when it is mended, and goes.
    ("String(/(?i:a|b)[^a-c]/v.exec('aA'))", '"null"', '"aA"'),
    ("/\\p{ASCII}/iv.test('\\u212a')", "false", "true"),
)


def run_node(engine, pin, chunks, scratch):
    for i, chunk in enumerate(chunks):
        with open("%s/node%d.js" % (scratch, i), "w", encoding="utf-8") as handle:
            handle.write(PROGRAM + "\nJSON.stringify(" + numbers.expressions(chunk) + ".map(function (f) { try { return f(); } catch (e) { return null; } }))\n")
    script = ("const fs = require('fs'), vm = require('vm'); console.error(process.version + ' ' + process.versions.v8);"
              "for (let i = 0; i < %d; i++) console.log(vm.runInNewContext(fs.readFileSync('/cases/node' + i + '.js', 'utf8')));" % len(chunks))
    done = subprocess.run([engine, "run", "--rm", "-e", "LC_ALL=und", "-v", "%s:/cases:ro,z" % scratch, pin["image"], "timeout",
                           str(numbers.NODE_SECONDS), "node", "--max-old-space-size=%d" % numbers.NODE_MEGABYTES] + pin["flags"].split() + ["-e", script],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    if done.returncode != 0:
        fail("the oracle exited %d: %s\n(the image is fetched by `make fetch-node-oracle`)" % (done.returncode, done.stderr.decode("utf-8", "replace")[:600]))
    said = done.stderr.decode("utf-8", "replace").split()
    if said[:2] != [pin["node"], pin["v8"]]:
        fail("the oracle says %r, and node %s, V8 %s was asked for" % (said, pin["node"], pin["v8"]))
    return [json.loads(line) for line in done.stdout.decode("utf-8").splitlines()], " ".join(said)


def selftest():
    a, b = cases(random.Random(1), 200), cases(random.Random(1), 200)
    if a != b:
        fail("selftest: the same seed gave different cases")
    many = " ".join(c[2] for c in cases(random.Random(2), 3000))
    for wanted in ("(?<n0>", "\\u005ck<", "(?<=", "\\u005cp{", "'v'", "\\ud83d", "\\u005c1", "{3,5}?"):
        if wanted not in many:
            fail("selftest: no case has %s" % wanted)
    if quoted("a'\\\n\U0001F600\ud800") != "'a\\u0027\\u005c\\u000a\\u{1f600}\\ud800'":
        fail("selftest: a literal is written wrongly")
    print("check-node-regexp: selftest ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--driver")
    parser.add_argument("--engine", default="podman")
    parser.add_argument("--count", type=int, default=20000)
    parser.add_argument("--seed", type=int, default=262)
    parser.add_argument("--keep")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    if not args.driver:
        fail("--driver is required")
    scratch = args.keep or tempfile.mkdtemp(prefix="glecma-regexp.")
    os.makedirs(scratch, exist_ok=True)
    os.chmod(scratch, 0o755)
    everything = cases(random.Random(args.seed), args.count)
    everything += [("node", "known", k[0], None) for k in KNOWN]
    chunks = [everything[i:i + 500] for i in range(0, len(everything), 500)]
    answers, banner = run_node(args.engine, nb.read_pin(), chunks, scratch)
    flat = [a for chunk in answers for a in chunk]
    if len(flat) != len(everything):
        fail("the oracle answered %d of the %d cases" % (len(flat), len(everything)))
    for k, theirs in zip(KNOWN, flat[-len(KNOWN):]):
        if theirs != k[1]:
            fail("the oracle no longer answers %s for %s: it answers %s" % (k[1], k[0], theirs))
    flat[-len(KNOWN):] = [k[2] for k in KNOWN]
    pairs, at = [], 0
    for i, chunk in enumerate(chunks):
        path = "%s/ours%d.js" % (scratch, i)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(numbers.ours_program(chunk, flat[at:at + len(chunk)], PROGRAM))
        at += len(chunk)
        pairs.append(("regexp:%d" % i, path))
    ours = nb.run_ours(args.driver, pairs)
    problems = []
    for i, ((ident, _), chunk) in enumerate(zip(pairs, chunks)):
        verdict, detail = ours[ident]
        if verdict != "PASS":
            first = detail.split("#", 1)[1].split("=", 1)[0] if "#" in detail else ""
            more = "\n    first: %s\n    oracle: %s" % (chunk[int(first)][2][:400], str(flat[500 * i + int(first)])[:400]) if first.isdigit() else ""
            problems.append("%s: %s %s%s" % (ident, verdict, detail[:600], more))
    thrown = sum(1 for a in flat if a and a.startswith('"throws '))
    print("check-node-regexp: %s: %d cases, %d of them refused" % (banner, len(everything), thrown))
    if problems:
        for p in problems[:20]:
            print("check-node-regexp: " + p, file=sys.stderr)
        fail("%d problem(s)" % len(problems))
    print("check-node-regexp: ok")


if __name__ == "__main__":
    main()
