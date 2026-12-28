#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""Fails when the list of object brands (src/object/brands.def) and the
sources disagree.

A brand the sources define is an object heap type that
glecma_heap_type_is_object (src/object/object.c) accepts, or the foreign
reference, whose type a host makes with GLECMA_FOREIGN_REF_TYPE
(src/object/host.h). Each must have a row, and each row must name one of them,
under the heap type's own name. A row's story is a number.

A brand carried by an internal slot is a GLECMA_SLOT_BRAND row. It must name a
slot of src/object/islots.def, no two rows may name one brand (the slot and,
for a suspended frame, the coroutine brand), and every coroutine brand the
dialect asks the kernel coroutine_state for must have a row.

Usage: check-brands.py [root]
"""
import re
import sys


def c_sources(root):
    """The library's translation units and the .inc files they include."""
    return [p for pat in ("*.c", "*.inc") for p in glob.glob(root + "/src/**/" + pat, recursive=True)]


def fail(message):
    print("check-brands: %s" % message, file=sys.stderr)
    sys.exit(1)


def read(path):
    try:
        with open(path, encoding="utf-8") as f:
            return f.read()
    except OSError as e:
        fail("cannot read %s: %s" % (path, e))


root = sys.argv[1] if len(sys.argv) > 1 else "."
FOREIGN = "(named by the host: GLECMA_FOREIGN_REF_TYPE)"

# The rows.
rows = []
defs = read(root + "/src/object/brands.def")
defs = re.sub(r"/\*.*?\*/", "", defs, flags=re.S)
for m in re.finditer(r"GLECMA_BRAND\(\s*([A-Z0-9_]+)\s*,\s*\"([^\"]*)\"\s*,\s*([^)]*?)\s*\)", defs):
    if not m.group(3).isdigit():
        fail("row %s: the story %r is not a number" % (m.group(1), m.group(3)))
    rows.append((m.group(1), m.group(2), int(m.group(3))))
if not rows:
    fail("the list holds no rows, so this gate checks nothing")
if len(set(r[0] for r in rows)) != len(rows) or len(set(r[1] for r in rows)) != len(rows):
    fail("a brand or a heap type appears in two rows")
if defs.count("GLECMA_BRAND(") != len(rows):
    fail("a row is malformed: GLECMA_BRAND( appears %d times and %d rows parse" % (defs.count("GLECMA_BRAND("), len(rows)))

# Every named heap type of src/: static const GRHEAP_Type <var> = GRHEAP_TYPE_INIT...("name"
import glob
named = {}   # variable -> name
for path in c_sources(root):
    text = read(path)
    for m in re.finditer(r"GRHEAP_Type\s+(\w+)\s*=\s*GRHEAP_TYPE_INIT\w*\(\s*\"([^\"]+)\"", text):
        named[(path, m.group(1))] = m.group(2)
if not named:
    fail("found no heap types in src/; the pattern has rotted")

# The accessor functions: `const GRHEAP_Type * glecma_X_heap_type(void) { return &var; }`
accessors = {}
for path in c_sources(root):
    text = read(path)
    for m in re.finditer(r"const GRHEAP_Type \*\s*(glecma_\w+)\(void\)\s*\{\s*return\s*&(\w+);", text):
        accessors[m.group(1)] = (path, m.group(2))

# The brands the sources define: the disjuncts of glecma_heap_type_is_object.
obj = read(root + "/src/object/object.c")
m = re.search(r"bool glecma_heap_type_is_object\(const GRHEAP_Type \* type\)\s*\{(.*?)\n\}", obj, flags=re.S)
if not m:
    fail("glecma_heap_type_is_object was not found in src/object/object.c")
body = m.group(1)
defined = set()
disjuncts = re.findall(r"type\s*==\s*([^|;\s]+(?:\(\))?)", body)
if not disjuncts:
    fail("glecma_heap_type_is_object has no comparison the gate can read")
for d in disjuncts:
    if d.startswith("&"):
        var = d[1:]
        hits = [n for (p, v), n in named.items() if v == var and p.endswith("src/object/object.c")]
    else:
        fn = d.rstrip("()")
        if fn not in accessors:
            fail("glecma_heap_type_is_object compares with %s, which the gate cannot resolve to a heap type" % d)
        path, var = accessors[fn]
        hits = [n for (p, v), n in named.items() if v == var and p == path]
    if len(hits) != 1:
        fail("cannot find the heap type %s names" % d)
    defined.add(hits[0])
# The foreign reference.
if "GLECMA_FOREIGN_REF_TYPE" in read(root + "/src/object/host.h"):
    defined.add(FOREIGN)

# The brands an internal slot carries.
slot_rows = re.findall(r"GLECMA_SLOT_BRAND\(\s*([A-Z0-9_]+)\s*,\s*\"[^\"]+\"\s*,\s*([A-Z0-9_]+)\s*,\s*(\d+)\s*,\s*\d+\s*\)", defs)
if not slot_rows or len(re.findall(r"^GLECMA_SLOT_BRAND\(", defs, flags=re.M)) != len(slot_rows):
    fail("a slot row is malformed or the list holds none")
slots = set(re.findall(r"^GLECMA_ISLOT\((\w+),", read(root + "/src/object/islots.def"), flags=re.M))
for name, slot, coroutine in slot_rows:
    if slot not in slots:
        fail("row %s names the slot %s, which src/object/islots.def lacks" % (name, slot))
    if (slot == "COROUTINE") != (coroutine != "0"):
        fail("row %s: a coroutine brand goes with the slot COROUTINE and with no other" % name)
if len(set(r[0] for r in slot_rows) | set(r[0] for r in rows)) != len(slot_rows) + len(rows):
    fail("a brand appears in two rows")
if len(set((r[1], r[2]) for r in slot_rows)) != len(slot_rows):
    fail("two rows name one slot and coroutine brand")
asked = set(re.findall(r"%coroutine_state\(\w+, (\d+)\)", read(root + "/src/builtins/routines.js")))
if not asked:
    fail("the dialect asks for no coroutine brand; the pattern has rotted")
for n in sorted(asked - set(r[2] for r in slot_rows)):
    fail("the dialect tests the coroutine brand %s and src/object/brands.def has no row for it" % n)

# The brands an object type carries: the identity is one the sources register.
identities = set()
for path in c_sources(root):
    identities |= set(re.findall(r"GLECMA_ObjectTypeIdentity\s+\w+\s*=\s*\{0, 0, \"([^\"]+)\"", read(path)))
type_rows = re.findall(r"^GLECMA_TYPE_BRAND\((\w+), \"[^\"]+\", \"([^\"]+)\", \d+\)", defs, flags=re.M)
if len(re.findall(r"^GLECMA_TYPE_BRAND\(", defs, flags=re.M)) != len(type_rows):
    fail("a type row is malformed")
for name, identity in type_rows:
    if identity not in identities:
        fail("row %s names the object type '%s', which no source registers" % (name, identity))
    if name in set(r[0] for r in rows) | set(r[0] for r in slot_rows):
        fail("a brand appears in two rows")

listed = set(r[1] for r in rows)
for name in sorted(defined - listed):
    fail("the sources define the brand of heap type '%s' and src/object/brands.def has no row for it" % name)
for name in sorted(listed - defined):
    fail("src/object/brands.def has a row for '%s' and no source defines it" % name)
print("check-brands: %d brands of a heap type and %d of an internal slot and %d of an object type, each listed and each defined" % (len(rows), len(slot_rows), len(type_rows)))
