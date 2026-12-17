#!/usr/bin/env python3
"""The instruction catalog's gate (src/unit/catalog.def).

Fails when

  * a row leaves a column empty;
  * a row's (number, name) is not in the registry of opcode numbers
    (tools/opcodes.txt), or the registry gives one number or one name twice,
    or a registry line committed earlier was changed or removed: a number is
    never reused or renumbered;
  * a row's columns contradict each other: an instruction that can run script
    states no dispatch step or one with steps cannot run script; one with a
    feedback operand is no site or a site has none; only a polling jump and
    the entry are polls.

The rows are read through the C preprocessor, so a row a macro writes is read
like any other.

Usage: check-catalog.py [--root DIR] [--selftest]
"""
import argparse
import os
import subprocess
import sys
import tempfile

COLUMNS = ("name", "number", "set", "operands", "cost", "steps", "effects", "reads", "writes", "breakable",
           "site", "poll", "flow")
PROBE = ("#define GLECMA_OP(name, number, set, operands, cost, steps, effects, reads, writes, breakable, site, "
         "poll, flow) @ROW@ name @| number @| set @| operands @| cost @| steps @| effects @| reads @| writes @| "
         "breakable @| site @| poll @| flow @END@\n#include \"%s\"\n")


class Failure(Exception):
    pass


def rows_of(catalog):
    with tempfile.TemporaryDirectory() as scratch:
        probe = os.path.join(scratch, "probe.c")
        with open(probe, "w", encoding="utf-8") as handle:
            handle.write(PROBE % os.path.abspath(catalog))
        out = subprocess.run([os.environ.get("CC", "cc"), "-E", "-P", probe], capture_output=True, text=True)
        if out.returncode != 0:
            raise Failure("the catalog does not preprocess:\n%s" % out.stderr)
    rows = []
    for piece in " ".join(out.stdout.split()).split("@ROW@")[1:]:
        cells = [c.strip() for c in piece.split("@END@")[0].split("@|")]
        rows.append(cells)
    return rows


def registry_of(text):
    lines = [line.split() for line in text.splitlines() if line.strip() and not line.startswith("#")]
    return [tuple(line) for line in lines]


def check(catalog, registry_text, committed_text):
    rows = rows_of(catalog)
    if not rows:
        raise Failure("no row in the catalog; this gate is measuring nothing")
    registry = registry_of(registry_text)
    numbers, names = {}, {}
    for entry in registry:
        if len(entry) != 2:
            raise Failure("a registry line is `number name`: %s" % " ".join(entry))
        number, name = entry
        if number in numbers or name in names:
            raise Failure("the registry gives %s %s twice" % (number, name))
        numbers[number], names[name] = name, number
    if committed_text is not None:
        old = registry_of(committed_text)
        if registry[:len(old)] != old:
            raise Failure("tools/opcodes.txt is append-only, and a committed line was changed or removed")
    seen = set()
    for cells in rows:
        if len(cells) != len(COLUMNS):
            raise Failure("a row has %d columns, not %d: %s" % (len(cells), len(COLUMNS), cells[:2]))
        row = dict(zip(COLUMNS, cells))
        for column in COLUMNS:
            if not row[column]:
                raise Failure("%s leaves its %s column empty" % (row["name"] or "a row", column))
        if numbers.get(row["number"]) != row["name"]:
            raise Failure("opcode %s %s is not in tools/opcodes.txt as such (the number is %s)" %
                          (row["number"], row["name"], numbers.get(row["number"], "free")))
        if row["number"] in seen:
            raise Failure("opcode %s has two rows" % row["number"])
        seen.add(row["number"])
        runs = "RUN" in row["effects"].split()
        if runs != row["steps"].startswith("STEPS1"):
            raise Failure("%s: an instruction runs script exactly when it states dispatch steps" % row["name"])
        fb = "FB" in row["operands"].replace("(", ",").replace(")", ",").replace(" ", "").split(",")
        if fb != (row["site"] != "NONE"):
            raise Failure("%s: a site has a feedback slot operand, and only a site" % row["name"])
        if (row["poll"] == "ENTRY") != (row["name"] == "Entry") or \
                (row["poll"] == "BACKEDGE") != (row["name"] == "JumpLoop"):
            raise Failure("%s: the entry and the polling jump are the table polls, and nothing else" % row["name"])
    return len(rows), len(registry)


def read(path):
    with open(path, encoding="utf-8") as handle:
        return handle.read()


def committed(root):
    out = subprocess.run(["git", "-C", root, "show", "HEAD:tools/opcodes.txt"], capture_output=True, text=True)
    return out.stdout if out.returncode == 0 else None


def selftest():
    good = 'GLECMA_OP(Entry, 2, CORE, OPS0(), 1, STEPS0(), NONE, NONE, NONE, NONE, NONE, ENTRY, NEXT)\n'
    cases = [
        ("the control", good, "2 Entry\n", None, None),
        ("an empty column", good.replace(", 1, STEPS0()", ", , STEPS0()"), "2 Entry\n", None, "column empty"),
        ("a number of another name", good, "2 Mov\n", None, "not in tools/opcodes.txt"),
        ("a number twice", good, "2 Entry\n2 Mov\n", None, "twice"),
        ("a committed line changed", good, "2 Entry\n", "3 Entry\n", "append-only"),
        ("script and no step", good.replace("STEPS0(), NONE", "STEPS0(), RUN"), "2 Entry\n", None, "dispatch steps"),
        ("a site without a slot", good.replace("NONE, ENTRY", "CALL, ENTRY"), "2 Entry\n", None, "feedback slot"),
        ("a poll elsewhere", good.replace("ENTRY", "BACKEDGE"), "2 Entry\n", None, "table polls"),
    ]
    with tempfile.TemporaryDirectory() as scratch:
        path = os.path.join(scratch, "catalog.def")
        for label, catalog, registry, old, wanted in cases:
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(catalog)
            try:
                check(path, registry, old)
                got = None
            except Failure as failure:
                got = str(failure)
            if (wanted is None) != (got is None) or (wanted is not None and wanted not in got):
                raise Failure("selftest: %s gave %r" % (label, got))
    print("check-catalog: selftest ok (%d cases)" % len(cases))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    try:
        if args.selftest:
            selftest()
            return 0
        rows, registered = check(os.path.join(args.root, "src/unit/catalog.def"),
                                 read(os.path.join(args.root, "tools/opcodes.txt")), committed(args.root))
    except (Failure, OSError) as failure:
        print("check-catalog: %s" % failure, file=sys.stderr)
        return 1
    print("check-catalog: %d rows, every column filled, %d opcode numbers registered" % (rows, registered))
    return 0


if __name__ == "__main__":
    sys.exit(main())
