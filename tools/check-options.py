#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""Fails when an engine option (src/agent/options.def) is not carried through:
each option must have

  - a row in the registry of limit names (tools/engine-limit-names.txt);
  - a row in the options table of documentation/design.md whose default and
    largest values are the ones options.def holds;
  - a test in tests/unit/ that names the option and expects its limit name.

Usage: check-options.py [root]
"""
import glob
import re
import sys


def fail(message):
    print("check-options: %s" % message, file=sys.stderr)
    sys.exit(1)


def read(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError as e:
        fail("cannot read %s: %s" % (path, e))


def number(text):
    """A table cell's value: '4,096', '2^24', '2^30 - 1', '65,535 (a note)'."""
    t = re.sub(r"\(.*?\)", "", text).split(";")[0].strip().replace(",", "")
    t = t.replace("^", "**")
    if not re.fullmatch(r"[0-9*\s+\-]+", t):
        fail("cannot read %r as a number" % text)
    return eval(t)  # digits, **, + and - only, by the check above


def c_number(text):
    m = re.fullmatch(r"UINT64_C\((0x[0-9A-Fa-f]+|[0-9]+)\)", text.strip())
    if not m:
        fail("cannot read %r as an option value" % text)
    return int(m.group(1), 0)


root = sys.argv[1] if len(sys.argv) > 1 else "."
defs = re.sub(r"/\*.*?\*/", "", read(root + "/src/agent/options.def"), flags=re.S)
options = []
for m in re.finditer(r"GLECMA_OPTION\(\s*([A-Z_]+)\s*,\s*\"(\w+)\"\s*,\s*([^,]+),\s*([^)]+\))\s*\)", defs):
    options.append((m.group(1), m.group(2), c_number(m.group(3)), c_number(m.group(4))))
if not options:
    fail("options.def holds no rows, so this gate checks nothing")
if defs.count("GLECMA_OPTION(") != len(options):
    fail("a row of options.def is malformed")

registry = set()
for line in read(root + "/tools/engine-limit-names.txt").splitlines():
    parts = line.split("\t")
    if len(parts) == 2 and parts[0] == "option":
        registry.add(parts[1])

design = read(root + "/documentation/design.md")
section = design[design.index("## The engine options"):]
section = section[:section.index("\n## ", 5)]
table = {}
for line in section.splitlines():
    cells = [c.strip() for c in line.strip().strip("|").split("|")]
    if len(cells) == 4 and cells[0].startswith("`"):
        table[cells[0].strip("`")] = cells

tests = {p: read(p) for p in glob.glob(root + "/tests/unit/test_*.cpp")}

for ident, name, default, largest in options:
    if name not in registry:
        fail("option '%s' has no 'option' row in tools/engine-limit-names.txt" % name)
    if name not in table:
        fail("option '%s' has no row in the options table of documentation/design.md" % name)
    if number(table[name][2]) != default:
        fail("option '%s': the design table says a default of %s and options.def %d" % (name, table[name][2], default))
    if number(table[name][3]) != largest:
        fail("option '%s': the design table says a largest of %s and options.def %d" % (name, table[name][3], largest))
    named = [p for p, t in tests.items()
             if "GLECMA_OPTION_" + ident in t and re.search(r'"%s"' % re.escape(name), t)]
    if not named:
        fail("option '%s' has no test that sets it and expects its limit name" % name)
for name in sorted(set(table) - set(o[1] for o in options)):
    fail("the design table has a row for '%s', which options.def lacks" % name)
print("check-options: %d options, each registered, documented to its values and tested" % len(options))
