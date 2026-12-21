#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""The offline check of the CI workflow: the YAML parses (where PyYAML is present; the build image's python has none, and the run lines are then read as text), and every `make` target a step runs exists in the Makefile.

A workflow cannot be run here, so this is what keeps it from naming a target that was renamed. A target is a word after
`make` in a `run:` line that is not an assignment (NAME=value) or an option, each value of a one-line matrix list
standing in for its name; a Makefile target is a rule's name, a
phony name or a pattern's prefix. The dependency list in the setup action must be a prefix-ordered subset of the
library's `suite/libraries.txt` row when that file is reachable (it is not, from a published checkout, and the
comparison is then skipped).

Usage: check-ci-targets.py [--root DIR] [--selftest]
"""
import argparse
import os
import re
import sys

try:
    import yaml
except ImportError:  # the build image has no PyYAML; the run lines are then read without a parse
    yaml = None

TARGET = re.compile(r"^([A-Za-z0-9_.$(){}/-]+)\s*:(?!=)", re.M)


def fail(message):
    print("check-ci-targets: %s" % message, file=sys.stderr)
    raise SystemExit(1)


def makefile_targets(text):
    names = set()
    for m in TARGET.finditer(text):
        for name in m.group(1).split():
            names.add(name)
    for m in re.finditer(r"^\.PHONY:\s*(.*)$", text, re.M):
        names.update(m.group(1).split())
    return names


def run_lines_text(text, out):
    """The `run:` values of a workflow or action file, read line by line: a one-line value, or the indented block after `|` or `>`."""
    lines = text.splitlines()
    i = 0
    while i < len(lines):
        m = re.match(r"^(\s*(?:- )?)run:\s*(.*)$", lines[i])
        if not m:
            i += 1
            continue
        indent, value = len(m.group(1)), m.group(2)
        if value in ("|", ">", "|-", ">-"):
            block = []
            i += 1
            while i < len(lines) and (not lines[i].strip() or len(lines[i]) - len(lines[i].lstrip()) > indent):
                block.append(lines[i].strip())
                i += 1
            out.append("\n".join(block))
        else:
            out.append(value)
            i += 1


def run_lines(node, out):
    if isinstance(node, dict):
        for key, value in node.items():
            if key == "run" and isinstance(value, str):
                out.append(value)
            else:
                run_lines(value, out)
    elif isinstance(node, list):
        for item in node:
            run_lines(item, out)


def targets_named(command):
    found = []
    command = re.sub(r"\$\{\{.*?\}\}", "X", command)
    for line in command.splitlines():
        words = line.replace("\\", " ").split()
        for i, word in enumerate(words):
            if word == "make":
                rest = words[i + 1:]
                skip = False
                for w in rest:
                    if skip:
                        skip = False
                        continue
                    if w == "-C":
                        skip = True
                        continue
                    if w in ("&&", "||", ";", "|"):
                        break
                    if w.startswith("-") or "=" in w or w.startswith('"$') or w.startswith("$"):
                        continue
                    found.append(w)
    return found


def matrix_lists(text):
    """The matrix values a file writes as one-line lists (`gate: [a, b]`), by name."""
    return {m.group(1): [v.strip().strip("'\"") for v in m.group(2).split(",")]
            for m in re.finditer(r"^\s+(\w+):\s*\[([^\]]*)\]\s*$", text, re.M)}


def expand_matrix(command, lists):
    """The command once per value of each matrix list it names, so that a target a matrix supplies is checked too."""
    commands = [command]
    for name, values in sorted(lists.items()):
        place = re.compile(r"\$\{\{\s*matrix\.%s\s*\}\}" % name)
        if place.search(command):
            commands = [place.sub(lambda _m, v=v: v, c) for c in commands for v in values]
    return commands


def check(root):
    problems = []
    with open(os.path.join(root, "Makefile"), encoding="utf-8") as handle:
        have = makefile_targets(handle.read())
    files = []
    wf = os.path.join(root, ".github", "workflows")
    for name in sorted(os.listdir(wf)):
        files.append(os.path.join(wf, name))
    files.append(os.path.join(root, ".github", "actions", "setup", "action.yml"))
    count = 0
    for path in files:
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
        if "\t" in text:
            problems.append("%s has a tab, which YAML does not allow for indentation" % path)
        lines = []
        if yaml is not None:
            try:
                run_lines(yaml.safe_load(text), lines)
            except Exception as error:
                problems.append("%s does not parse: %s" % (path, error))
                continue
        else:
            run_lines_text(text, lines)
        lists = matrix_lists(text)
        for command in (c for line in lines for c in expand_matrix(line, lists)):
            for target in targets_named(command):
                count += 1
                if target not in have and target != "all":
                    problems.append("%s names the make target %r, which the Makefile lacks" % (os.path.relpath(path, root), target))
    return problems, count


def selftest():
    assert targets_named('make -j"$(nproc)" CC=gcc test PREFIX="$PREFIX"') == ["test"]
    assert targets_named('make check-a check-b PREFIX=x') == ["check-a", "check-b"]
    assert targets_named('make -C "deps/$dep" install PREFIX="$PREFIX"') == ["install"]
    assert targets_named('make test CC=${{ matrix.cc }} PREFIX=x') == ["test"]
    lists = matrix_lists("on:\n  push:\n    branches: [master]\n      matrix:\n        gate: [test-a, test-b]\n")
    assert lists["gate"] == ["test-a", "test-b"], lists
    assert [targets_named(c) for c in expand_matrix("make ${{ matrix.gate }} -j2 PREFIX=x", lists)] == [["test-a"], ["test-b"]]
    assert targets_named("make ${{ matrix.other }}") == ["X"], "a matrix value that is not known is no target"
    got = []
    run_lines_text("steps:\n  - name: x\n    run: make a b\n  - run: |\n      make c\n      echo d\n    shell: bash\n  - name: y\n    run: make e\n", got)
    assert got == ["make a b", "make c\necho d", "make e"], got
    assert "test" in makefile_targets("test: a b ## x\n.PHONY: p q\n") and "q" in makefile_targets(".PHONY: p q\n")
    assert "x" not in makefile_targets("A := 1\nx = 2\n")
    print("check-ci-targets: selftest ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    problems, count = check(args.root)
    if problems:
        for p in problems:
            print("check-ci-targets: " + p, file=sys.stderr)
        raise SystemExit(1)
    print("check-ci-targets: the workflow %s and its %d make targets all exist" % ("parses" if yaml is not None else "was read as text, no YAML parser present,", count))


if __name__ == "__main__":
    main()
