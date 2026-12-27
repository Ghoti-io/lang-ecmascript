#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""Every choice the edition leaves to the implementation is written down.

The pinned text of the 17th edition is read, and every clause whose own text (not its subclauses') says
"implementation-defined", "implementation-approximated" or "host-defined" must have a line in
documentation/implementation-defined.tsv: `row: <start of an Item>`, naming a row of the table "Implementation-defined
behavior" of documentation/design.md, or `none: <why>`. Fails on a clause with no line, a line for a clause that says
none of them, a line naming an Item the table lacks, a `none` with no reason, and an empty population.

Usage: check-implementation-defined.py [--root DIR] [--selftest]
"""
import argparse
import html
import os
import re
import sys

PHRASE = re.compile(r"implementation[- ](?:defined|approximated)|host[- ]defined", re.I)
TAG = re.compile(r"<(/?)(emu-clause|emu-annex|emu-intro)\b([^>]*)>")


def clauses_saying(text):
    """The ids of the clauses whose own text says one of the phrases."""
    text = re.sub(r"<!--.*?-->", "", text, flags=re.S)
    stack, own, at = [], {}, 0
    for m in TAG.finditer(text):
        if stack:
            own.setdefault(stack[-1], []).append(text[at:m.start()])
        at = m.end()
        if m.group(1):
            stack.pop()
        else:
            found = re.search(r'\bid="([^"]+)"', m.group(3))
            stack.append(found.group(1) if found else "?")
    said = set()
    for clause, parts in own.items():
        plain = re.sub(r"\s+", " ", html.unescape(re.sub(r"<[^>]+>", " ", " ".join(parts))))
        if PHRASE.search(plain):
            said.add(clause)
    return said


def table_items(design):
    at = design.index("## Implementation-defined behavior")
    end = design.index("\n## ", at + 3)
    return [line.split("|")[1].strip() for line in design[at:end].splitlines()
            if line.startswith("|") and not line.startswith("| ---") and not line.startswith("| Item ")]


def check(said, lines, items):
    problems = []
    if not said:
        problems.append("no clause of the text says any of the phrases: the gate is measuring nothing")
    seen = {}
    for number, line in enumerate(lines, 1):
        if not line or line.startswith("#"):
            continue
        cells = line.split("\t")
        if len(cells) != 2:
            problems.append("line %d has %d columns, not 2" % (number, len(cells)))
            continue
        clause, answer = cells
        if clause in seen:
            problems.append("line %d: %s has two lines" % (number, clause))
        seen[clause] = True
        if clause not in said:
            problems.append("line %d: %s says none of the phrases" % (number, clause))
        if answer.startswith("row: "):
            if not any(item.startswith(answer[5:]) for item in items):
                problems.append("line %d: %s names no Item of the table: %r" % (number, clause, answer[5:]))
        elif not (answer.startswith("none: ") and answer[6:].strip()):
            problems.append("line %d: %s is answered by neither a row nor a reason" % (number, clause))
    for clause in sorted(said - set(seen)):
        problems.append("%s leaves a choice and has no line" % clause)
    return problems


def selftest():
    text = ('<emu-clause id="a"><p>This is <em>implementation-defined</em>.</p><emu-clause id="b"><p>No.</p></emu-clause>'
            '</emu-clause><emu-annex id="c"><p>a host-defined field</p></emu-annex><!-- implementation-defined -->')
    said = clauses_saying(text)
    assert said == {"a", "c"}, said
    items = ["The first thing", "Another"]
    good = ["a\trow: The first", "c\tnone: stated elsewhere"]
    assert check(said, good, items) == []
    assert any("no line" in p for p in check(said, good[:1], items))
    assert any("no Item" in p for p in check(said, ["a\trow: Missing", good[1]], items))
    assert any("neither" in p for p in check(said, ["a\tlater", good[1]], items))
    assert any("says none" in p for p in check(said, good + ["b\tnone: x"], items))
    assert any("two lines" in p for p in check(said, good + good[:1], items))
    assert check(set(), [], items)
    design = "## Implementation-defined behavior\n| Item | Clause |\n| --- | --- |\n| One | 1 |\n\n## Next\n"
    assert table_items(design) == ["One"]
    print("check-implementation-defined: selftest ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return

    def read(*parts):
        with open(os.path.join(args.root, *parts), encoding="utf-8") as handle:
            return handle.read()

    commits = [l.split()[0] for l in read("tools", "ecma262", "EDITIONS").splitlines()
               if l.strip().endswith("17th") and not l.startswith("#")]
    if len(commits) != 1:
        print("check-implementation-defined: tools/ecma262/EDITIONS names %d commits of the 17th edition" % len(commits),
              file=sys.stderr)
        raise SystemExit(1)
    path = ("third_party", "ecma262", commits[0], "spec.html")
    if not os.path.isfile(os.path.join(args.root, *path)):
        print("check-implementation-defined: the edition's text is not there; run tools/ecma262/fetch.sh", file=sys.stderr)
        raise SystemExit(1)
    said = clauses_saying(read(*path))
    items = table_items(read("documentation", "design.md"))
    problems = check(said, read("documentation", "implementation-defined.tsv").splitlines(), items)
    if problems:
        for p in problems[:40]:
            print("check-implementation-defined: " + p, file=sys.stderr)
        raise SystemExit(1)
    print("check-implementation-defined: %d clauses leave a choice or name the host, each answered; %d rows in the table"
          % (len(said), len(items)))


if __name__ == "__main__":
    main()
