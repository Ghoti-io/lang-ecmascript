#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""The Node differential of the object model.

tests/unit/test_nodeobjects.cpp generates programs (a pool of objects and a
sequence of defineProperty, set, get, delete, setPrototypeOf, freeze and key
listing calls on them, written as Reflect and Object calls) together with the
trace the reference model, the one the engine's objects are held to, says each
prints. The pinned Node (tools/node-oracle/PIN) runs the programs, and the two
traces are compared line by line. A line that differs is a point where V8 and
the model disagree; each is classified in tests/data-node-object-differences.tsv
as one of

  edition    the specification pinned for this library (the edition) and the
             V8 that is pinned decide the clause differently, the row citing
             the clause;
  v8-defect  V8 contradicts the clause the row cites.

A disagreement the table does not classify fails the gate, and so does a row
that classifies none. A defect of the model or the engine is never a row: it
is fixed, with a test.

Usage: check-node-objects.py --generator BINARY [--engine podman|docker]
                             [--count N] [--table FILE]
       check-node-objects.py --selftest
"""
import argparse
import contextlib
import io
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
LIB = os.path.dirname(HERE)
CLASSES = ("edition", "v8-defect")


def fail(message):
    print("check-node-objects: %s" % message, file=sys.stderr)
    raise SystemExit(1)


def read_pin():
    spec = importlib.util.spec_from_file_location("nd", os.path.join(HERE, "check-node-differential.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.read_pin()


class Row:
    def __init__(self, op, expected, node, cls, reason, number):
        self.op = re.compile(op)
        self.text = op
        self.expected, self.node, self.cls, self.reason, self.number = expected, node, cls, reason, number
        self.used = 0

    def matches(self, op, expected, node):
        return self.op.fullmatch(op) is not None and self.expected == expected and self.node == node


def load_table(path):
    rows = []
    with open(path, encoding="utf-8") as handle:
        for number, line in enumerate(handle, 1):
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            fields = line.split("\t")
            if len(fields) != 5:
                fail("%s line %d has %d fields, not 5" % (path, number, len(fields)))
            op, expected, node, cls, reason = fields
            if cls not in CLASSES:
                fail("%s line %d: the class %r is not one of %s (a defect of ours is fixed, never a row)"
                     % (path, number, cls, ", ".join(CLASSES)))
            if not reason.strip():
                fail("%s line %d: a row without a reason (the clause or the V8 behavior)" % (path, number))
            try:
                rows.append(Row(op, expected, node, cls, reason, number))
            except re.error as error:
                fail("%s line %d: the operation pattern is not a regular expression: %s" % (path, number, error))
    return rows


def compare(programs, rows):
    """programs: list of (name, ops, expected, node answer). Returns (agreed, classified, problems)."""
    agreed = classified = 0
    problems = []
    unclassified = 0
    for name, ops, expected, node in programs:
        if isinstance(node, dict):
            problems.append("%s: the program threw in Node: %s" % (name, node.get("error", "?")))
            continue
        if len(node) != len(expected) or len(ops) != len(expected):
            problems.append("%s: the model expects %d lines and %d operations, Node printed %d"
                            % (name, len(expected), len(ops), len(node)))
            continue
        for index, (op, want, got) in enumerate(zip(ops, expected, node)):
            if want == got:
                agreed += 1
                continue
            row = next((r for r in rows if r.matches(op, want, got)), None)
            if row is None:
                unclassified += 1
                if unclassified <= 12:
                    problems.append("unclassified: %s line %d (%s): the model says %r, Node %r"
                                    % (name, index + 1, op, want, got))
                continue
            row.used += 1
            classified += 1
    if unclassified > 12:
        problems.append("... and %d more unclassified" % (unclassified - 12))
    for row in rows:
        if row.used == 0:
            problems.append("tests/data-node-object-differences.tsv line %d (%s) classifies no disagreement"
                            % (row.number, row.text))
    return agreed, classified, problems


def read_programs(directory):
    programs = {}
    for name in sorted(os.listdir(directory)):
        if name.endswith(".expected"):
            base = name[:-len(".expected")]
            with open(os.path.join(directory, name), encoding="utf-8") as handle:
                expected = handle.read().split("\n")[:-1]
            with open(os.path.join(directory, base + ".ops"), encoding="utf-8") as handle:
                ops = handle.read().split("\n")[:-1]
            programs[base] = (ops, expected)
    return programs


def run_node(engine, pin, directory):
    command = [engine, "run", "--rm", "-v", "%s:/oracle:ro,z" % os.path.join(HERE, "node-oracle"),
               "-v", "%s:/programs:ro,z" % directory, pin["image"], "node"] + pin["flags"].split() + \
              ["/oracle/objects.mjs", "/programs"]
    done = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    if done.returncode != 0:
        fail("the oracle exited %d: %s\n(the image is fetched by `make fetch-node-oracle`)"
             % (done.returncode, done.stderr.decode("utf-8", "replace")[:600]))
    banner = done.stderr.decode("utf-8", "replace").splitlines()[0] if done.stderr else ""
    expected = "node %s, V8 %s, Unicode %s, flags %s" % (
        pin["node"], pin["v8"], pin["unicode"], '[' + ",".join('"%s"' % f for f in pin["flags"].split()) + ']')
    if banner != expected:
        fail("the oracle says %r, and tools/node-oracle/PIN pins %r" % (banner, expected))
    answers = {}
    for line in done.stdout.decode("utf-8").splitlines():
        name, _, text = line.partition("\t")
        answers[name] = json.loads(text)
    return banner, answers


def selftest():
    rows = [Row(r"get o1 k\d+", "u", "n1", "v8-defect", "clause 1", 1)]
    ok = [("a", ["get o1 k3", "has o1 k3"], ["u", "t"], ["n1", "t"])]
    agreed, classified, problems = compare(ok, rows)
    assert (agreed, classified, problems) == (1, 1, []), (agreed, classified, problems)
    # an unclassified disagreement fails
    bad = [("a", ["get o2 k3"], ["u"], ["n1"])]
    assert compare(bad, rows)[2], "an unclassified disagreement must fail"
    # a row that classifies none fails
    assert any("classifies no disagreement" in p for p in compare([("a", ["x"], ["t"], ["t"])],
                                                                         [Row("x", "u", "n1", "v8-defect", "r", 1)])[2])
    # a program that threw, and a trace of the wrong length, fail
    assert compare([("a", ["x"], ["t"], {"error": "boom"})], [])[2]
    assert compare([("a", ["x", "y"], ["t", "t"], ["t"])], [])[2]
    # a row that names a class that is not one fails to load
    with tempfile.NamedTemporaryFile("w", suffix=".tsv", delete=False) as handle:
        handle.write("x\tt\tf\tour-defect\treason\n")
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            load_table(handle.name)
    except SystemExit:
        pass
    else:
        raise AssertionError("a defect of ours must not load as a row")
    finally:
        os.unlink(handle.name)
    table = load_table(os.path.join(LIB, "tests", "data-node-object-differences.tsv"))
    pin = read_pin()
    assert "@sha256:" in pin["image"], pin
    print("check-node-objects: selftest passed (%d classification rows)" % len(table))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--generator")
    parser.add_argument("--engine")
    parser.add_argument("--count", default="300")
    parser.add_argument("--table", default=os.path.join(LIB, "tests", "data-node-object-differences.tsv"))
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    if not args.generator or not args.engine:
        fail("--generator and --engine are required (or --selftest)")
    pin = read_pin()
    rows = load_table(args.table)
    with tempfile.TemporaryDirectory() as scratch:
        env = dict(os.environ, GLECMA_NODE_OBJECT_DIR=scratch, GLECMA_NODE_OBJECT_COUNT=args.count)
        done = subprocess.run([args.generator, "--gtest_filter=NodeObjectPrograms.*"], env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False)
        if done.returncode != 0:
            fail("the generator failed:\n" + done.stdout.decode("utf-8", "replace")[-1500:])
        programs = read_programs(scratch)
        if len(programs) != int(args.count):
            fail("the generator made %d programs, not %s" % (len(programs), args.count))
        banner, answers = run_node(args.engine, pin, scratch)
    if set(answers) != set(programs):
        fail("the oracle answered %d programs, for %d" % (len(answers), len(programs)))
    joined = [(name, ops, expected, answers[name]) for name, (ops, expected) in sorted(programs.items())]
    agreed, classified, problems = compare(joined, rows)
    print("check-node-objects: %s" % banner)
    print("  %d programs, %d lines agree, %d classified" % (len(programs), agreed, classified))
    if problems:
        for problem in problems:
            print("check-node-objects: " + problem, file=sys.stderr)
        raise SystemExit(1)


if __name__ == "__main__":
    main()
