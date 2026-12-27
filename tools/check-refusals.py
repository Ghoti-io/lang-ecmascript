#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""The refused-memory gate (documentation/design.md, "What a refused step may have done").

A step that is refused memory runs again from its start, or ends the run. It may run again only when nothing it did
would be repeated or seen. Two things hold the rule here, beside the sweeps of tests/unit/test_refusals.cpp:

  * tools/refusal-verdicts.txt gives every kernel, instruction, internal operation and hook its verdict, by name. A
    name of src/interp/kernels.def, tools/opcodes.txt, src/interp/internal-ops.def or src/interp/hooks.def that the
    list lacks fails, and so does a row with no name behind it, a name twice, an unknown verdict or no reason. A
    kernel whose catalog row writes state may not be called pure.
  * a call that can be refused (its last parameter is a GLECMA_Failure) hands the refusal on. One whose result is only
    compared, `if (f(...) != GLECMA_OK)`, or thrown away, `(void)f(...)`, reads "no memory" as an answer. Each site
    that may do so is a row of tools/refusal-ignored.txt with its reason, and a row with no site fails.

Usage: check-refusals.py [--root DIR] [--sites] [--selftest]
"""
import argparse
import os
import re
import sys

VERDICTS = {"pure", "fresh", "last", "same", "resumes", "ends", "host", "see"}


class Failure(Exception):
    pass


def read(root, path):
    with open(os.path.join(root, path), encoding="utf-8") as f:
        return f.read()


def names(root):
    out = []
    for kind, path, pattern in (
            ("kernel", "src/interp/kernels.def", r"^GLECMA_KERNEL\((\w+),"),
            ("instruction", "tools/opcodes.txt", r"^\d+ (\w+)"),
            ("operation", "src/interp/internal-ops.def", r"^GLECMA_(?:IMETHOD|IORDINARY)\((\w+),"),
            ("hook", "src/interp/hooks.def", r"^GLECMA_HOOK\((\w+),")):
        found = re.findall(pattern, read(root, path), re.M)
        if kind == "instruction":
            # tools/opcodes.txt keeps the number of an instruction that was removed; the catalog no longer names it.
            catalog = read(root, "src/unit/catalog.def")
            found = [n for n in found if re.search(r"\b%s\b" % n, catalog)]
        if not found:
            raise Failure("%s names nothing: nothing was measured" % path)
        out += [(kind, n) for n in found]
    return out


def check_verdicts(expected, text, writers):
    problems, rows = [], {}
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("\t")
        head = parts[0].split()
        if len(parts) != 3 or len(head) != 2:
            problems.append("line %d is not `kind name<TAB>verdict<TAB>reason`" % number)
            continue
        key = tuple(head)
        if key in rows:
            problems.append("%s %s has two rows" % key)
        rows[key] = parts[1]
        if parts[1] not in VERDICTS:
            problems.append("%s %s: %s is no verdict" % (key + (parts[1],)))
        if not parts[2].strip():
            problems.append("%s %s gives no reason" % key)
    for key in expected:
        if key not in rows:
            problems.append("the %s %s has no verdict: say what it has done when it is refused memory" % key)
    for key in rows:
        if key not in set(expected):
            problems.append("%s %s is a row of nothing in the engine" % key)
    for name in writers:
        if rows.get(("kernel", name)) == "pure":
            problems.append("the kernel %s writes state, and its verdict says it does nothing" % name)
    return problems


def strip(text):
    """The text with comments and string contents blanked, every line kept."""
    def blank(m):
        return re.sub(r"[^\n]", " ", m.group(0))
    return re.sub(r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'", blank, text, flags=re.S)


def files(root):
    found = []
    for base, _, entries in os.walk(os.path.join(root, "src")):
        found += [os.path.join(base, n) for n in entries if n.endswith((".c", ".h", ".inc"))]
    return sorted(found)


def refusable(bodies):
    """The functions that take a GLECMA_Failure last and answer a GLECMA_Result: those of the engine, and by file the
    static ones, whose names other files use for other things."""
    shared, local = set(), {}
    for path, body in bodies.items():
        for m in re.finditer(r"\b(static\s+(?:inline\s+)?)?GLECMA_Result\s+(\w+)\s*\(([^;{}()]*)\)\s*[;{]", body):
            if re.search(r"GLECMA_Failure\s*\*\s*\w+\s*$", m.group(3)):
                (local.setdefault(path, set()) if m.group(1) and not path.endswith(".h") else shared).add(m.group(2))
    return shared, local


def closing(body, at):
    depth = 0
    for i in range(at, len(body)):
        depth += {"(": 1, ")": -1}.get(body[i], 0)
        if depth == 0:
            return i
    return len(body)


def function_at(starts, at):
    name = "?"
    for where, who in starts:
        if where > at:
            break
        name = who
    return name


def ignored(bodies):
    """(file, enclosing function, callee) for each refusable call whose result is only compared or thrown away."""
    shared, local = refusable(bodies)
    if not shared:
        raise Failure("no function that can be refused was found: nothing was measured")
    out = []
    for path, body in bodies.items():
        word = re.compile(r"\b(%s)\s*\(" % "|".join(sorted(shared | local.get(path, set()))))
        starts = [(m.start(), m.group(1)) for m in re.finditer(r"^[A-Za-z][^\n;=]*?\b(\w+)\([^;]*?\)\s*\{", body, re.M)]
        for m in word.finditer(body):
            before = body[:m.start()].rstrip()
            after = body[closing(body, m.end() - 1) + 1:].lstrip()
            if before.endswith("(void)") or re.match(r"[!=]=\s*GLECMA_OK", after) or (before.endswith((";", "{", "}")) and after.startswith(";")):
                out.append((path, function_at(starts, m.start()), m.group(1)))
    return out


def check_ignored(found, text):
    problems, rows = [], set()
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) != 2 or len(parts[0].split()) != 3 or not parts[1].strip():
            problems.append("line %d of the list is not `file function callee<TAB>reason`" % number)
            continue
        rows.add(tuple(parts[0].split()))
    for site in sorted(set(found) - rows):
        problems.append("%s: %s reads a refusal of %s as an answer" % site)
    for row in sorted(rows - set(found)):
        problems.append("the list has %s %s %s, which is no site" % row)
    return problems


def selftest():
    expected = [("kernel", "a"), ("hook", "B")]
    good = "kernel a\tpure\treads\nhook B\tlast\tthe call\n"
    assert not check_verdicts(expected, good, [])
    for bad, writers in (("kernel a\tpure\treads\n", []), (good + "kernel c\tpure\tx\n", []), (good + "hook B\tlast\tx\n", []),
                         (good.replace("last", "none"), []), (good.replace("reads", ""), []), (good, ["a"])):
        assert check_verdicts(expected, bad, writers), bad
    code = {"src/x.c": "GLECMA_Result f(int a, GLECMA_Failure * failure);\nGLECMA_Result g(int a);\n"
                       "static bool h(int a) {\n  if (f(k(a), NULL) != GLECMA_OK) { return false; }\n  (void)g(a);\n  return true;\n}\n"
                       "static void i(int a) {\n  (void)f(a, NULL);\n  GLECMA_Result r = f(a, NULL);\n  f(a, NULL);\n}\n"}
    sites = ignored(code)
    assert sites == [("src/x.c", "h", "f"), ("src/x.c", "i", "f"), ("src/x.c", "i", "f")], sites
    assert check_ignored(sites, "src/x.c h f\twhy\n")
    assert not check_ignored(sites, "src/x.c h f\twhy\nsrc/x.c i f\twhy\n")
    assert check_ignored(sites, "src/x.c h f\twhy\nsrc/x.c i f\twhy\nsrc/x.c j f\twhy\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    ap.add_argument("--sites", action="store_true", help="print every site and stop")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    selftest()
    if args.selftest:
        print("check-refusals: the self-test passed")
        return 0
    bodies = {os.path.relpath(p, args.root): strip(read(args.root, os.path.relpath(p, args.root))) for p in files(args.root)}
    found = ignored(bodies)
    if args.sites:
        for site in sorted(set(found)):
            print("%s %s %s" % site)
        return 0
    try:
        expected = names(args.root)
        kernels = re.findall(r"^GLECMA_KERNEL\(([^)]*)\)", read(args.root, "src/interp/kernels.def"), re.M)
        writers = [k.split(",")[0].strip() for k in kernels if k.split(",")[-1].strip() != "NONE"]
        problems = check_verdicts(expected, read(args.root, "tools/refusal-verdicts.txt"), writers)
        problems += check_ignored(found, read(args.root, "tools/refusal-ignored.txt"))
    except (Failure, OSError) as e:
        problems = [str(e)]
    if problems:
        print("check-refusals: failed:\n  " + "\n  ".join(problems), file=sys.stderr)
        return 1
    print("check-refusals: %d names with a verdict; %d sites where a refusal is an answer, each with its reason"
          % (len(expected), len(set(found))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
