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
"""The built-ins behavior differential.

Programs of tools/gen-builtins-behavior.py (calls of built functions over operands that log what is asked of them,
property descriptors, enumerable keys, job order) are run by the pinned Node (tools/node-oracle/PIN) and by this
library's test host, and the traces are compared: the completion or the constructor of the error, the order of
enumeration, the descriptor attributes, and the order of getter calls and jobs. Node is a second opinion, not the
specification; a disagreement is one of the two classes of the behavior differential (tools/check-node-behavior.py:
`edition`, `v8-defect`), listed in tests/data-node-builtins-differences.tsv with its reason, or it fails, and so does a
row that classifies nothing. A defect of this library is never a row: it is fixed, with a test.

The oracle's Node, V8, ICU, CLDR, Unicode and zone-database versions are those of the suite's full-ICU pin
(tools/node-oracle/PIN states them); of what these programs call, English and the root locale answer alike.

Usage: check-node-builtins.py --driver T262_EXEC --root T262_ROOT [--engine podman|docker] [--count N] [--seed S]
       check-node-builtins.py --selftest
"""
import argparse
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
LIB = os.path.dirname(HERE)


def load(name):
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), os.path.join(HERE, name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


nb = load("check-node-behavior")
PRELUDE = nb.PRELUDE


def fail(message):
    print("check-node-builtins: %s" % message, file=sys.stderr)
    raise SystemExit(1)


# How the generator's PRUNED_END begins: what stands before it lists every property built, and changes with each.
PRUNED_END = "// The end of the pruning"


def program_id(text, seen):
    """The id a row of the table names a program by: a digest of its text after the pruning, so that a program added before it, which moves
    its place among the generated files, does not leave the row to another one. A repeated program gets a suffix."""
    ident = "builtins:" + hashlib.sha256(text.split(PRUNED_END, 1)[-1].encode("utf-8")).hexdigest()[:16]
    seen[ident] = seen.get(ident, 0) + 1
    return ident if seen[ident] == 1 else "%s-%d" % (ident, seen[ident])


def ends_by_throwing(text):
    """Whether the program ends with an uncaught exception, whose message carries its trace."""
    return "/*__throws*/" in text


# `Date()` as a function, `new Date()` and `Date.now()` read the clock, and the two engines run at different moments: a
# time within an hour of this library's own clock, as a number or in the form of toString, is written as <now> in both
# traces before they are compared. The comparison is made inside the run, where the trace's code units are still whole.
MASK = r'''
function __mask(trace) {
  return trace.replace(/(^|[^0-9.])([0-9]{13})(?![0-9])/g, function (all, before, digits) {
    return Math.abs(Number(digits) - Date.now()) < 3600000 ? before + "<now>" : all;
  }).replace(/(?:Sun|Mon|Tue|Wed|Thu|Fri|Sat) [A-Z][a-z]{2} [0-9]{2} [0-9]{4} [0-9]{2}:[0-9]{2}:[0-9]{2}/g, function (all) {
    return Math.abs(Date.parse(all + " GMT") - Date.now()) < 86400000 ? "<now>" : all;
  });
}
'''


def ours_script(text, expected):
    """The program, then a check on the promise it ends with: the host's async test protocol carries the trace out."""
    body = text.rstrip("\n")
    last = body.rindex("\n")
    return (PRELUDE + MASK + body[:last] + "\nvar __end = " + body[last + 1:].rstrip(";") + ";\n"
            "__end.then(function (t) { if (__mask(t) !== __mask(%s)) $DONE(\"TRACE|\" + t); else $DONE(); }, $DONE);\n" % json.dumps(expected))


def run_throwing(driver, pairs, node):
    """The same for the programs that throw: the driver prints the message as it is when the run has ended."""
    out = nb.run_ours(driver, pairs)
    for ident, (kind, detail) in out.items():
        if kind == "TRACE" and "TRACE|" + detail == node[ident]:
            out[ident] = ("PASS", None)
        elif kind == "PASS":
            out[ident] = ("OTHER", "no exception")
    return out


def run_ours(driver, root, pairs):
    harness = ",".join(os.path.join(root, "harness", f) for f in ("assert.js", "sta.js", "doneprintHandle.js"))
    request = "".join("sloppy\t%s\t%s\tasync\tnone\n" % (path, harness) for _, path in pairs)
    # With the extensions on: the other engine has them (a `stack` on every error).
    done = subprocess.run([driver, "--extensions", "on"], input=request.encode("utf-8"), stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, check=False)
    lines = done.stdout.decode("utf-8", "replace").splitlines()
    out = {}
    for (ident, _), line in zip(pairs, lines):
        if line == "PASS":
            out[ident] = ("PASS", None)
        elif line.startswith("FAIL") and "TRACE|" in line:
            out[ident] = ("TRACE", line.split("TRACE|", 1)[1].rstrip(" '\""))
        else:
            out[ident] = ("OTHER", line)
    for ident, _ in pairs[len(lines):]:
        out[ident] = ("OTHER", "no answer (the driver ended)")
    return out


def selftest():
    script = ours_script("var x = 1;\nx.then(a);\n", "tr")
    if "var __end = x.then(a)" not in script or '"tr"' not in script or "$DONE" not in script:
        fail("selftest: the wrapped program is %r" % script)
    alone, after = {}, {}
    program_id("var y;\n", after)
    if program_id("var x;\n", alone) != program_id("var x;\n", after):
        fail("selftest: a program's id depends on the programs before it")
    if program_id("one" + PRUNED_END + "x", {}) != program_id("two" + PRUNED_END + "x", {}):
        fail("selftest: a program's id depends on the properties that are pruned")
    if program_id("var x;\n", alone) == program_id("var x;\n", {}):
        fail("selftest: a repeated program shares its id")
    with tempfile.TemporaryDirectory() as d:
        subprocess.run([sys.executable, os.path.join(HERE, "gen-builtins-behavior.py"), "--out", d, "--count", "5"],
                       check=True)
        names = sorted(os.listdir(d))
        # The five the count asks for, then the fixed ones.
        if len(names) <= 5 or names[0] != "000000.js":
            fail("selftest: the generator wrote %d programs" % len(names))
        first = open(os.path.join(d, names[0]), encoding="utf-8").read()
        if PRUNED_END not in first:
            fail("selftest: the generator does not mark the end of the pruning")
        subprocess.run([sys.executable, os.path.join(HERE, "gen-builtins-behavior.py"), "--out", d, "--count", "5"],
                       check=True)
        if open(os.path.join(d, names[0]), encoding="utf-8").read() != first:
            fail("selftest: the same seed gave different programs")
        # A row of the table names a program that every inventory gives: this one's, and one with half of the functions. So a row
        # does not name a program made by chance from the functions there are, which the next one built would change.
        half = os.path.join(d, "half")
        for part in ("tests", "documentation"):
            os.makedirs(os.path.join(half, part))
        for part in ("tests/data-edition-properties.tsv", "documentation/builtins-catalog.tsv"):
            with open(os.path.join(LIB, part), encoding="utf-8") as handle:
                lines = handle.readlines()
            kept = [line for i, line in enumerate(lines) if "\tPR\t" in line or i % 2 == 0 or "Global\t" in line] if "properties" in part else lines
            with open(os.path.join(half, part), "w", encoding="utf-8") as handle:
                handle.writelines(kept)
        for root in (LIB, half):
            out = os.path.join(d, "all")
            shutil.rmtree(out, ignore_errors=True)
            subprocess.run([sys.executable, os.path.join(HERE, "gen-builtins-behavior.py"), "--out", out, "--root", root], check=True)
            seen = {}
            ids = {program_id(open(os.path.join(out, name), encoding="utf-8").read(), seen) for name in sorted(os.listdir(out))}
            for row in nb.load_table(os.path.join(LIB, "tests", "data-node-builtins-differences.tsv")):
                if row["ident"] not in ids:
                    fail("selftest: line %d of the table (%s) names no program%s"
                         % (row["line"], row["ident"], "" if root == LIB else " once other functions are built"))
    print("check-node-builtins: selftest ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--driver")
    parser.add_argument("--root")
    parser.add_argument("--engine", default="podman")
    parser.add_argument("--count", type=int, default=600)
    parser.add_argument("--seed", type=int, default=262)
    parser.add_argument("--table", default=os.path.join(LIB, "tests", "data-node-builtins-differences.tsv"))
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--keep")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    if not args.driver or not args.root:
        fail("--driver and --root are required")
    pin = nb.read_pin()
    scratch = args.keep or tempfile.mkdtemp(prefix="glecma-builtins.")
    subprocess.run([sys.executable, os.path.join(HERE, "gen-builtins-behavior.py"), "--out", scratch + "/p", "--count",
                    str(args.count), "--seed", str(args.seed)], check=True, stdout=subprocess.DEVNULL)
    names = sorted(name[:-3] for name in os.listdir(scratch + "/p") if name.endswith(".js"))
    paths = {n: "%s/p/%s.js" % (scratch, n) for n in names}
    banner, node = nb.run_node(args.engine, pin, [paths[n] for n in names])
    programs, pairs, throwing, node_by_ident, seen = [], [], [], {}, {}
    os.makedirs(scratch + "/o", exist_ok=True)
    for n in names:
        text = open(paths[n], encoding="utf-8").read()
        ident = program_id(text, seen)
        expected = node.get(paths[n])
        programs.append((ident, text))
        if expected is None or expected.startswith("UNCAUGHT"):
            fail("the generator wrote a program the oracle cannot run (%s: %s)" % (n, expected))
        node_by_ident[ident] = expected
        ours_path = "%s/o/%s.js" % (scratch, n)
        with open(ours_path, "w", encoding="utf-8") as handle:
            handle.write(PRELUDE + text if ends_by_throwing(text) else ours_script(text, expected))
        (throwing if ends_by_throwing(text) else pairs).append((ident, ours_path))
    ours = run_ours(args.driver, args.root, pairs)
    ours.update(run_throwing(args.driver, throwing, node_by_ident))
    # A call that reaches a part of a built-in this library has not built ends the run with the unsupported reason: it is
    # counted and reported apart, never as agreement.
    unbuilt = [ident for ident, _ in programs
               if ours.get(ident, ("", ""))[0] == "OTHER" and str(ours[ident][1]).startswith("PENDING not built:")]
    programs = [(i, t) for i, t in programs if i not in set(unbuilt)]
    if unbuilt:
        print("check-node-builtins: %d program(s) reach unbuilt work and are not compared (%s, ...)"
              % (len(unbuilt), ", ".join(unbuilt[:5])))
    rows = nb.load_table(args.table)
    report, problems = nb.compare(programs, node_by_ident, ours, rows)
    print("check-node-builtins: %s" % banner)
    for line in report:
        print("check-node-builtins: " + line)
    if problems:
        for p in problems[:30]:
            print("check-node-builtins: " + p[:2000], file=sys.stderr)
        if len(problems) > 30:
            print("check-node-builtins: ... and %d more" % (len(problems) - 30), file=sys.stderr)
        raise SystemExit(1)
    print("check-node-builtins: ok")


main()
