#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""The type gate: every heap type of src/ has a snapshot hook, a restore hook
and a torture test, and none is listed as waiting.

  - the types: every GRHEAP_TYPE_INIT_CODEC and GRHEAP_TYPE_INIT_ALL in src/ (and the environment
    macro's rows and the host instances' macro) names a type;
  - each type has a snapshot and a restore argument that is not NULL;
  - tests/data-heap-types.tsv has one row per type, naming a TEST that exists
    in tests/unit/;
  - src/agent/image.c lists every one of them (the list the image's resolver
    reads), and no more.

Usage: check-heap-types.py [root]
"""
import glob
import re
import sys


def c_sources(root):
    """The library's translation units and the .inc files they include."""
    return [p for pat in ("*.c", "*.inc") for p in glob.glob(root + "/src/**/" + pat, recursive=True)]


def fail(message):
    print("check-heap-types: %s" % message, file=sys.stderr)
    sys.exit(1)


def read(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError as e:
        fail("cannot read %s: %s" % (path, e))


def split_args(text):
    """The top-level comma-separated arguments of a call whose '(' has been consumed."""
    args, depth, cur, i, in_str = [], 0, "", 0, False
    while i < len(text):
        c = text[i]
        if in_str:
            cur += c
            if c == "\\":
                cur += text[i + 1]
                i += 1
            elif c == '"':
                in_str = False
        elif c == '"':
            in_str = True
            cur += c
        elif c in "([{":
            depth += 1
            cur += c
        elif c in ")]}":
            if depth == 0:
                args.append(cur.strip())
                return args
            depth -= 1
            cur += c
        elif c == "," and depth == 0:
            args.append(cur.strip())
            cur = ""
        else:
            cur += c
        i += 1
    fail("an unterminated call in src/")


root = sys.argv[1] if len(sys.argv) > 1 else "."
types = {}  # name -> (path, snapshot, restore)
for path in sorted(c_sources(root)):
    text = read(path)
    for m in re.finditer(r"GRHEAP_TYPE_INIT_(CODEC|ALL)\(", text):
        # The two initialisers share their first eight arguments.
        args = split_args(text[m.end():])
        wanted = 8 if m.group(1) == "CODEC" else 11
        if len(args) != wanted:
            fail("%s: a GRHEAP_TYPE_INIT_%s with %d arguments" % (path, m.group(1), len(args)))
        name = args[0]
        if name == "name":
            continue  # the macro's own body: its rows are the macro's uses
        if not (name.startswith('"') and name.endswith('"')):
            fail("%s: a heap type whose name is not a string literal: %s" % (path, name))
        types[name.strip('"')] = (path, args[5], args[6])
    # A macro that makes types from rows: ENV_TYPE(var, "name") shares one body.
    body = re.search(r"#define ENV_TYPE\(var, name\)(.*?)\n\n", text, flags=re.S)
    if body:
        inner = re.search(r"GRHEAP_TYPE_INIT_CODEC\(name,(.*)\)", body.group(1), flags=re.S)
        if not inner:
            fail("%s: ENV_TYPE's body has no GRHEAP_TYPE_INIT_CODEC" % path)
        args = split_args("name," + inner.group(1) + ")")
        for m in re.finditer(r"^ENV_TYPE\(\w+,\s*\"([^\"]+)\"\)", text, flags=re.M):
            types[m.group(1)] = (path, args[5], args[6])
    for m in re.finditer(r"GRHEAP_HOST_INSTANCE_TYPE\(\s*\"([^\"]+)\"", text):
        # runtime-heap's macro: its hooks are the heap's own host-instance hooks.
        types[m.group(1)] = (path, "heap host-instance snapshot", "heap host-instance restore")
if len(types) < 10:
    fail("found only %d heap types in src/; the pattern has rotted" % len(types))

for name, (path, snap, restore) in sorted(types.items()):
    for what, arg in (("snapshot", snap), ("restore", restore)):
        if arg in ("NULL", "0", ""):
            fail("the heap type '%s' (%s) has no %s hook" % (name, path, what))

# The list the image's resolver reads.
image = read(root + "/src/agent/image.c")
m = re.search(r"static const TypeFn type_fns\[\] = \{(.*?)\};", image, flags=re.S)
if not m:
    fail("type_fns was not found in src/agent/image.c")
listed = [x.strip() for x in m.group(1).split(",") if x.strip()]
if len(listed) != len(set(listed)):
    fail("a row of type_fns is repeated")
if len(listed) != len(types):
    fail("src/ defines %d heap types and src/agent/image.c lists %d (every type is in the list the image resolves by name)"
         % (len(types), len(listed)))

# The torture test of each.
tests = {}
for path in glob.glob(root + "/tests/unit/test_*.cpp"):
    for m in re.finditer(r"^TEST(?:_[FP])?\(\s*(\w+)\s*,\s*(\w+)\s*\)", read(path), flags=re.M):
        tests[m.group(1) + "." + m.group(2)] = path
rows = {}
for line in read(root + "/tests/data-heap-types.tsv").splitlines():
    if not line.strip() or line.startswith("#"):
        continue
    parts = line.split("\t")
    if len(parts) != 2:
        fail("malformed row in tests/data-heap-types.tsv: %r" % line)
    if parts[0] in rows:
        fail("the heap type '%s' has two rows" % parts[0])
    rows[parts[0]] = parts[1]
for name in sorted(set(types) - set(rows)):
    fail("the heap type '%s' has no torture test in tests/data-heap-types.tsv" % name)
for name in sorted(set(rows) - set(types)):
    fail("tests/data-heap-types.tsv has a row for '%s', a type no source defines" % name)
for name, test in sorted(rows.items()):
    if re.search(r"wait|todo|pending|later|tbd", test, flags=re.I):
        fail("the heap type '%s' is listed as waiting: %s" % (name, test))
    if test not in tests:
        fail("the heap type '%s' names the test %s, which does not exist in tests/unit/" % (name, test))
print("check-heap-types: %d heap types, each with snapshot and restore hooks and a torture test" % len(types))
