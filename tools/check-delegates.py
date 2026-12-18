#!/usr/bin/env python3
"""The delegate gate (src/object/delegates.def, src/builtins/routines.js).

A delegate is the remainder of an operation that a C routine cannot finish without running script: it returns a
routine id and arguments, and the interpreter runs the routine, which is a function of the built-in image. A
routine id with no routine would end a run with the internal unsupported reason, so it fails here, before the
build is trusted:

  * a row of delegates.def has no function `_routine_<name>` in the dialect;
  * a dialect function named `_routine_<something>` is no row;
  * a row names a producer that is no function the source defines (`interp:<Instruction>` names an instruction
    of the catalog) or the id appears in no source file outside the list at all;
  * a source file uses GLECMA_ROUTINE_<ID> for an id that is no row.

Usage: check-delegates.py [--root DIR] [--dialect FILE] [--selftest]
"""
import argparse
import os
import re
import sys


class Failure(Exception):
    pass


ROW = re.compile(r'GLECMA_DELEGATE\(\s*(\w+)\s*,\s*"(\w+)"\s*,\s*(\d+)\s*,\s*((?:"[^"]*"\s*)+)\)')


def rows(root):
    text = open(os.path.join(root, "src/object/delegates.def")).read()
    out = []
    for m in ROW.finditer(text):
        producers = "".join(re.findall(r'"([^"]*)"', m.group(4))).split()
        out.append((m.group(1), m.group(2), int(m.group(3)), producers))
    if not out:
        raise Failure("src/object/delegates.def holds no row: nothing was measured")
    return out


def sources(root):
    found = []
    for base, _, files in os.walk(os.path.join(root, "src")):
        for name in files:
            if name.endswith((".c", ".h", ".inc")):
                found.append(os.path.join(base, name))
    return sorted(found)


def check(root, dialect):
    table = rows(root)
    names = [n for _, n, _, _ in table]
    ids = [i for i, _, _, _ in table]
    if len(set(names)) != len(names) or len(set(ids)) != len(ids):
        raise Failure("delegates.def names an id or a name twice")
    text = open(dialect).read()
    dialect_text = text
    functions = set(re.findall(r'^function\s+(\w+)\s*\(', text, re.M))
    problems = []
    for _, name, _, _ in table:
        if "_routine_" + name not in functions:
            problems.append("the delegate %s has no routine _routine_%s in the image" % (name, name))
    for fn in sorted(functions):
        if fn.startswith("_routine_") and fn[len("_routine_"):] not in names:
            problems.append("the image function %s is the routine of no delegate" % fn)
    catalog = open(os.path.join(root, "src/unit/catalog.def")).read()
    contents = {p: open(p, errors="replace").read() for p in sources(root)}
    everything = "\n".join(contents.values())
    for id_, name, _, producers in table:
        if not producers:
            problems.append("the delegate %s names no producer" % name)
        for producer in producers:
            if producer.startswith("image:"):
                # Reached only from a routine of the image (%Routine): the producer is that routine's name.
                if "function " + producer[len("image:"):] + "(" not in dialect_text:
                    problems.append("%s: %s is no function of the image" % (name, producer))
                continue
            if producer.startswith("array:"):
                # The Array exotic object's method: a C function of object/array.c that names the routine.
                fn = producer[len("array:"):]
                if not any(fn in c and "GLECMA_ROUTINE_" + id_ in c for pth, c in contents.items()
                           if not pth.endswith(("delegates.def", "methods.h"))):
                    problems.append("%s: %s is not a function that returns it" % (name, producer))
                continue
            if producer.startswith("later:"):
                continue  # a producer a later story builds (the Proxy exotic object): the routine is a stub until then
            if producer.startswith("interp:"):
                op = producer[len("interp:"):]
                # An instruction is a row, or one of the rows a family macro makes (GLECMA_BINARY, GLECMA_COMPARE, ...).
                if not re.search(r"GLECMA_(?:OP|BINARY|BINARY_IMM|COMPARE|UNARY|CONVERT)\(%s," % re.escape(op), catalog):
                    problems.append("%s: %s is no instruction" % (name, producer))
            elif not re.search(r'\b%s\b' % re.escape(producer), everything):
                problems.append("%s: the producer %s is no name in the source" % (name, producer))
        outside = [p for p, t in contents.items()
                   if re.search(r'GLECMA_ROUTINE_%s\b' % id_, t) and not p.endswith(("delegates.def", "methods.h"))]
        if not outside and not all(p.startswith(("later:", "image:", "array:")) for p in producers):
            problems.append("the delegate %s is returned by no source file" % name)
    for path, body in contents.items():
        if path.endswith(("methods.h", "delegates.def")):
            continue
        for used in set(re.findall(r'GLECMA_ROUTINE_([A-Z_]+)\b', body)):
            if used not in ids and used not in ("NONE", "COUNT"):
                problems.append("%s uses GLECMA_ROUTINE_%s, which is no row" % (os.path.relpath(path, root), used))
    if problems:
        raise Failure("\n  ".join(["the delegate gate failed:"] + problems))
    return len(table), len(functions)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    ap.add_argument("--dialect")
    args = ap.parse_args()
    dialect = args.dialect or os.path.join(args.root, "src/builtins/routines.js")
    try:
        n, f = check(args.root, dialect)
    except Failure as e:
        print("check-delegates: %s" % e, file=sys.stderr)
        return 1
    print("check-delegates: %d delegates, each with its routine among the image's %d functions" % (n, f))
    return 0


if __name__ == "__main__":
    sys.exit(main())
