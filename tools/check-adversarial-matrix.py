#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript. It is licensed under the GNU
# Lesser General Public License, version 3; see COPYING.LESSER.
"""The adversarial matrix: every attack class against every built-in group has a verdict.

documentation/adversarial-matrix.tsv has, for each class of attack, rows of `class, groups, verdict, evidence`.
The groups are the ids of documentation/builtins-catalog.tsv; `ALL` is all of them.  The gate fails when a pair of a
class and a group has no verdict or two, when a group is not in the catalog, when a `tested` row names no test, or
names a test or a test262 file that is not there, and when an `n/a` row gives no reason.

    check-adversarial-matrix.py TREE TEST262_DIR
    check-adversarial-matrix.py --selftest
"""

import os
import re
import sys

MATRIX = "documentation/adversarial-matrix.tsv"
CATALOG = "documentation/builtins-catalog.tsv"


def read_rows(path):
    with open(path, encoding="utf-8") as handle:
        return [line.rstrip("\n").split("\t") for line in handle if line.strip() and not line.startswith("#")]


def check(rows, groups, has_test, has_262, has_other=lambda item: False):
    errors = []
    seen = {}
    for row in rows:
        if len(row) != 4:
            errors.append("a row without four fields: %r" % (row,))
            continue
        name, listed, verdict, evidence = row
        members = [g for entry in listed.split(",") for g in (groups if entry == "ALL" else [entry])]
        for group in members:
            if group not in groups:
                errors.append("%s: %s is no group of the catalog" % (name, group))
            elif (name, group) in seen:
                errors.append("%s: two verdicts for %s" % (name, group))
            seen[(name, group)] = verdict
        if verdict == "n/a":
            if not evidence.strip():
                errors.append("%s %s: n/a with no reason" % (name, listed))
        elif verdict == "tested":
            named = 0
            for item in re.sub(r"\([^)]*\)", "", evidence).split(","):
                item = item.strip()
                if item.startswith("tests/") and "::" in item:
                    path, test = item.split("::", 1)
                    named += 1
                    if not has_test(path, test):
                        errors.append("%s %s: no test %s in %s" % (name, listed, test, path))
                elif item.startswith("test262:"):
                    path = item[len("test262:"):].strip()
                    named += 1
                    if not has_262(path):
                        errors.append("%s %s: no test262 file %s" % (name, listed, path))
                elif item.startswith(("Makefile::", "tools/")):
                    named += 1
                    if not has_other(item):
                        errors.append("%s %s: nothing is at %r" % (name, listed, item))
                elif item:
                    errors.append("%s %s: %r is neither a test nor a test262 file" % (name, listed, item))
            if not named:
                errors.append("%s %s: tested, and no test named" % (name, listed))
        else:
            errors.append("%s %s: the verdict is %r, neither tested nor n/a" % (name, listed, verdict))
    for name in sorted({row[0] for row in rows}):
        missing = [group for group in groups if (name, group) not in seen]
        if missing:
            errors.append("%s: no verdict for %s" % (name, ",".join(missing)))
    return errors, len(seen)


def selftest():
    groups = ["A", "B"]
    good = [["c", "A", "tested", "tests/unit/t.cpp::S.T (note, with a comma)"], ["c", "B", "n/a", "why"]]
    yes, no = (lambda *a: True), (lambda *a: False)
    cases = [
        (good, yes, yes, 0),
        (good[:1], yes, yes, 1),
        (good + good[1:], yes, yes, 1),
        (good, no, yes, 1),
        ([["c", "ALL", "tested", "test262:x.js"]], yes, no, 1),
        ([["c", "ALL", "n/a", " "]], yes, yes, 1),
        ([["c", "ALL", "gap", "later"]], yes, yes, 1),
        ([["c", "ALL", "tested", ""]], yes, yes, 1),
        ([["c", "ALL,Z", "n/a", "why"]], yes, yes, 1),
    ]
    for number, (rows, test, file262, expected) in enumerate(cases):
        errors, _ = check(rows, groups, test, file262)
        if len(errors) != expected:
            print("check-adversarial-matrix: selftest case %d: %r" % (number, errors))
            return 1
    print("check-adversarial-matrix: selftest ok")
    return 0


def main(argv):
    if argv[1:] == ["--selftest"]:
        return selftest()
    if len(argv) != 3:
        print(__doc__)
        return 2
    tree, test262 = argv[1], argv[2]
    if not os.path.isdir(os.path.join(test262, "test")):
        print("check-adversarial-matrix: no test262 at %s (make fetch-test262)" % test262)
        return 1
    groups = [row[0] for row in read_rows(os.path.join(tree, CATALOG)) if row[0] != "id"]
    sources = {}

    def has_test(path, test):
        if path not in sources:
            full = os.path.join(tree, path)
            sources[path] = open(full, encoding="utf-8").read() if os.path.isfile(full) else ""
        parts = test.split("/")
        if len(parts) > 1 and "." not in parts[0]:  # Prefix/Suite.Test of a parameterized test
            parts = parts[1:]
        suite, _, name = parts[0].partition(".")
        name = r"\w+" if name == "*" else re.escape(name)
        return re.search(r"\bTEST(_F|_P)?\(\s*%s\s*,\s*%s\s*\)" % (re.escape(suite), name),
                         sources[path]) is not None

    def has_262(path):
        if path.startswith("built-ins/TypedArray "):
            path = "built-ins/TypedArray"
        return os.path.exists(os.path.join(test262, "test", path.strip()))

    def has_other(item):
        text = open(os.path.join(tree, "Makefile"), encoding="utf-8").read()
        if item.startswith("Makefile::"):
            target = item[len("Makefile::"):].split()[0]
            return re.search(r"^%s\s*:" % re.escape(target), text, re.M) is not None
        words = item.split()
        if words[0] == "tools/planted/registry.txt":
            with open(os.path.join(tree, words[0]), encoding="utf-8") as handle:
                return any(line.split("|")[0] == words[1] for line in handle)
        return os.path.isfile(os.path.join(tree, words[0]))

    rows = read_rows(os.path.join(tree, MATRIX))
    errors, pairs = check(rows, groups, has_test, has_262, has_other)
    for error in errors:
        print("check-adversarial-matrix: %s" % error)
    if errors:
        return 1
    print("check-adversarial-matrix: %d classes, %d groups, %d pairs" % (len({r[0] for r in rows}), len(groups), pairs))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
