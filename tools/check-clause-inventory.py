#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""The clause inventory gate.

documentation/clause-inventory.tsv maps every clause of the 17th edition at depth two or less in clauses 6 to 17 and in
the annexes (A to F) to the story that builds it and the test that holds it, and names what rests on test262 alone.
Fails when

  * a clause of that set (read from documentation/clause-concordance.tsv, the 17th column) has no row, or has two;
  * a row names a clause the concordance lacks in the 17th edition;
  * a row's story is not `M<n> s<k>` with n in 1..17, or its basis is not `unit` or `test262-only`;
  * a `unit` row names no test file, or one that does not exist (tests/unit/test_*.cpp);
  * a `test262-only` row names a test file (it would then not rest on test262 alone) or has no note;
  * a clause built by a milestone that is closed (M1 to M4) rests on test262 alone.

Usage: check-clause-inventory.py [--root DIR] [--selftest]
"""
import argparse
import os
import re
import sys

SET = re.compile(r"^(?:6|7|8|9|1[0-7]|[A-F])(?:\.\d+)?$")
CLOSED = 4  # the last milestone whose clauses must each be held by a test of ours
STORY = re.compile(r"^M(\d{1,2}) s(\d{1,2})$")


def fail(message):
    print("check-clause-inventory: %s" % message, file=sys.stderr)
    raise SystemExit(1)


def concordance_ids(path):
    ids = set()
    with open(path, encoding="utf-8") as handle:
        for line in handle:
            if not line.strip() or line.startswith("#"):
                continue
            cells = line.rstrip("\n").split("\t")
            if len(cells) == 5 and cells[2]:
                ids.add(cells[2])
    return ids


def read_rows(path):
    rows = []
    with open(path, encoding="utf-8") as handle:
        for number, line in enumerate(handle, 1):
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            cells = line.split("\t")
            if len(cells) != 5:
                fail("%s:%d has %d columns, not 5" % (path, number, len(cells)))
            rows.append((number,) + tuple(cells))
    return rows


def check(ids, rows, exists):
    problems = []
    required = {i for i in ids if SET.match(i)}
    seen = {}
    for number, clause, story, test, basis, note in rows:
        if clause not in ids:
            problems.append("line %d: %s is not a clause of the 17th edition" % (number, clause))
        if clause in seen:
            problems.append("line %d: %s has two rows (the other is line %d)" % (number, clause, seen[clause]))
        seen[clause] = number
        m = STORY.match(story)
        if not m or not 1 <= int(m.group(1)) <= 17 or int(m.group(2)) < 1:
            problems.append("line %d: %s: the story %r is not M<n> s<k>" % (number, clause, story))
        if basis not in ("unit", "test262-only"):
            problems.append("line %d: %s: the basis %r is neither unit nor test262-only" % (number, clause, basis))
        if not note.strip():
            problems.append("line %d: %s has no note" % (number, clause))
        if basis == "unit":
            if test == "-" or not re.match(r"^tests/unit/test_[a-z0-9_]+\.cpp$", test) or not exists(test):
                problems.append("line %d: %s: a unit row names a test file of the tree (%r)" % (number, clause, test))
        elif basis == "test262-only" and m and int(m.group(1)) <= CLOSED:
            problems.append("line %d: %s: built by %s, and held by no test of ours" % (number, clause, story))
        elif basis == "test262-only" and test != "-":
            problems.append("line %d: %s: a test262-only row names a test file (%s)" % (number, clause, test))
    for clause in sorted(required - set(seen), key=lambda c: [int(x) if x.isdigit() else x for x in re.split(r"\.", c)]):
        problems.append("%s has no row" % clause)
    return problems


def selftest():
    ids = {"6", "6.1", "6.1.1", "A", "9.8"}
    good = [(1, "6", "M2 s2", "tests/unit/test_a.cpp", "unit", "n"), (2, "6.1", "M5 s4", "-", "test262-only", "n"),
            (3, "A", "M1 s6", "tests/unit/test_a.cpp", "unit", "n"), (4, "9.8", "M5 s7", "-", "test262-only", "n"),
            (5, "6.1.1", "M5 s4", "-", "test262-only", "deeper rows are allowed")]
    ex = lambda p: p == "tests/unit/test_a.cpp"
    assert check(ids, good, ex) == [], check(ids, good, ex)
    assert any("held by no test" in p for p in check(ids, good[:1] + [(2, "6.1", "M4 s3", "-", "test262-only", "n")] + good[2:], ex))
    assert any("9.8 has no row" in p for p in check(ids, good[:3], ex))
    assert any("two rows" in p for p in check(ids, good + [(6, "6", "M2 s2", "-", "test262-only", "n")], ex))
    assert any("not a clause" in p for p in check(ids, good + [(6, "99.9", "M2 s2", "-", "test262-only", "n")], ex))
    assert any("story" in p for p in check(ids, [(1, "6", "later", "-", "test262-only", "n")] + good[1:], ex))
    assert any("unit row" in p for p in check(ids, [(1, "6", "M2 s2", "tests/unit/test_none.cpp", "unit", "n")] + good[1:], ex))
    assert any("unit row" in p for p in check(ids, [(1, "6", "M2 s2", "-", "unit", "n")] + good[1:], ex))
    assert any("names a test file" in p for p in check(ids, [(1, "6", "M5 s2", "tests/unit/test_a.cpp", "test262-only", "n")] + good[1:], ex))
    assert any("no note" in p for p in check(ids, [(1, "6", "M2 s2", "tests/unit/test_a.cpp", "unit", " ")] + good[1:], ex))
    print("check-clause-inventory: selftest ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    ids = concordance_ids(os.path.join(args.root, "documentation", "clause-concordance.tsv"))
    rows = read_rows(os.path.join(args.root, "documentation", "clause-inventory.tsv"))
    problems = check(ids, rows, lambda p: os.path.isfile(os.path.join(args.root, p)))
    if problems:
        for p in problems[:40]:
            print("check-clause-inventory: " + p, file=sys.stderr)
        if len(problems) > 40:
            print("check-clause-inventory: ... and %d more" % (len(problems) - 40), file=sys.stderr)
        raise SystemExit(1)
    only = sum(1 for r in rows if r[4] == "test262-only")
    print("check-clause-inventory: %d rows, %d held by a test of ours, %d resting on test262 or a later story" % (len(rows), len(rows) - only, only))


if __name__ == "__main__":
    main()
