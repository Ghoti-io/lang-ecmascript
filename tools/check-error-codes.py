#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""Fails when an error the engine raises has no row in the table of stable
error codes (src/object/error-codes.def), or when the table is not what a
host can rely on:

  - every id and every number appears once, a kind is one of the error kinds
    (or ANY, which only HOST_RAISED has), a message holds at most one %s;
  - tests/data-error-codes.tsv records each row's id and number: a row may be
    added (and is then listed), but never removed, renumbered or renamed;
  - every name unit/errors.def lists, which an instruction raises by name,
    has a row of its own id;
  - no source under src/ raises an error with a message and no row: the
    message-taking throw functions (glecma_throw_error, glecma_throw_type_error)
    and glecma_error_new are for the host's natives and for the object
    layer's own construction only, and appear in no other file;
  - the built-ins' dialect source makes no error of its own: a routine raises
    by name (%Throw, an intrinsic that raises), so that the error has a code;
  - every row is raised somewhere: named by a throw site, or one of the two
    families raised through a base (the compiler caps) or an index (the names
    of unit/errors.def).

Usage: check-error-codes.py [root]
"""
import glob
import os
import re
import sys

KINDS = {"PLAIN", "EVAL", "RANGE", "REFERENCE", "SYNTAX", "TYPE", "URI", "ANY"}
# The files that may name the message-taking functions: their definitions and the host-facing declarations.
ALLOWED = {"src/object/methods.c", "src/object/methods.h", "src/object/function.c", "src/object/function.h"}
RAW = re.compile(r"\b(glecma_throw_error|glecma_throw_type_error|glecma_error_new)\s*\(")


def fail(message):
    print("check-error-codes: %s" % message, file=sys.stderr)
    sys.exit(1)


def read(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError as error:
        fail("cannot read %s: %s" % (path, error))


root = sys.argv[1] if len(sys.argv) > 1 else "."
rows = []
for m in re.finditer(r'^GLECMA_ECODE\((\w+), (0x[0-9A-Fa-f]+), (\w+), "((?:[^"\\]|\\.)*)"\)', read(root + "/src/object/error-codes.def"), re.M):
    rows.append((m.group(1), int(m.group(2), 16), m.group(3), m.group(4)))
if not rows:
    fail("src/object/error-codes.def has no rows")
ids, numbers = set(), set()
for ident, number, kind, message in rows:
    if ident in ids:
        fail("code id %s appears twice" % ident)
    if number in numbers or number == 0:
        fail("code number 0x%X (%s) is zero or appears twice" % (number, ident))
    ids.add(ident)
    numbers.add(number)
    if kind not in KINDS or (kind == "ANY") != (ident == "HOST_RAISED"):
        fail("code %s: kind %s (ANY belongs to HOST_RAISED alone)" % (ident, kind))
    if message.count("%s") > 1 or re.search(r"%[^s%]", message):
        fail("code %s: a message holds at most one %%s and no other conversion" % ident)

lock = {}
for line in read(root + "/tests/data-error-codes.tsv").splitlines():
    if line and not line.startswith("#"):
        ident, number = line.split("\t")
        lock[ident] = int(number, 16)
current = {r[0]: r[1] for r in rows}
for ident, number in lock.items():
    if ident not in current:
        fail("code %s (0x%X) was removed: a code is never reused or dropped" % (ident, number))
    if current[ident] != number:
        fail("code %s was renumbered from 0x%X to 0x%X" % (ident, number, current[ident]))
for ident in current:
    if ident not in lock:
        fail("code %s is new: list it in tests/data-error-codes.tsv (%s\\t0x%X)" % (ident, ident, current[ident]))
for number in set(lock.values()):
    if list(lock.values()).count(number) > 1:
        fail("tests/data-error-codes.tsv lists 0x%X twice" % number)

named = re.findall(r'^GLECMA_ERROR\((\w+),', read(root + "/src/unit/errors.def"), re.M)
for ident in named:
    if ident not in ids:
        fail("unit/errors.def names %s, which has no row in error-codes.def" % ident)

sources = [p for p in glob.glob(root + "/src/**/*", recursive=True)
           if p.endswith((".c", ".inc", ".h")) and os.path.isfile(p)]
text = {os.path.relpath(p, root): read(p) for p in sources}
for path, body in text.items():
    if path in ALLOWED:
        continue
    for number, line in enumerate(body.splitlines(), 1):
        if RAW.search(line):
            fail("%s:%d: an error raised with a message and no code row (%s); name a row of error-codes.def "
                 "through glecma_throw_code" % (path, number, RAW.search(line).group(1)))

# A routine of the dialect raises by name. A constructor of an error there would make one with no code.
DIALECT = "src/builtins/routines.js"
MADE = re.compile(r"\bnew\s+%?[\w.]*Error\b|\bthrow\s+%?\w*Error\s*\(|\bthrow\s+[\"'`0-9]")
for number, line in enumerate(read(root + "/" + DIALECT).splitlines(), 1):
    if not line.lstrip().startswith(("//", "/*", "*")) and MADE.search(line):
        fail("%s:%d: a routine makes its own error, which has no code; raise it by name with %%Throw" % (DIALECT, number))

indirect = {"HOST_RAISED"} | {r[0] for r in rows if r[0].startswith("CAP_")} | set(named)
used = set()
for path, body in text.items():
    if path in ("src/object/function.h", "src/object/error-codes.def"):
        continue
    used.update(re.findall(r"GLECMA_ERROR_CODE_(\w+)", body))
for ident in sorted(ids - used - indirect):
    fail("code %s is raised nowhere in src/: a row with no site is dead (remove it from the host's view by "
         "raising it, or keep it unused only in the lock file)" % ident)
print("check-error-codes: %d codes, every name of unit/errors.def has one, no throw site without a row" % len(rows))
