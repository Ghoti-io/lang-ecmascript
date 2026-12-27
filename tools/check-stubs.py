#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""No stub stands in for unbuilt work.

A stub ends a run with the core's limit result and the engine reason `unsupported`, which no handler catches and no test
counts as a pass. Two constructs are not built, `import()` and `import.meta`, and they arrive with module loading. So the
reason may be reached from the compiler's refusal of those two and from the places that pass that refusal on, and from
nothing else. Fails when

  * a built-in's source (src/builtins/) or the instruction catalog names a stub instruction;
  * the compiler's `unbuilt()` is called for another construct, or for one of the two no longer;
  * a source file names the reason `unsupported` or GLECMA_REASON_UNSUPPORTED a number of times other than the list
    here says, so a new way to it is looked at and written down;
  * a test262 ledger row has a cause `not built: ...`: a pair that ran into unbuilt work.

The population is the source tree and the ledgers; an empty one fails.

Usage: check-stubs.py [--root DIR] [--selftest]
"""
import argparse
import os
import re
import sys

CONSTRUCTS = ["import()", "import.meta"]

# file: (times it names the reason, why)
REASON = {
    "src/compile/compile.c": (1, "unbuilt() sets it, for the two constructs"),
    "src/interp/interp.h": (1, "the enumerator"),
    "src/interp/interp.c": (4, "a function compiled on its first call, and the three places a step's GLECMA_ERR_UNSUPPORTED ends a run, pass it on"),
    "src/interp/kernel_function.c": (1, "eval and Function compile text that holds one of the two"),
}
NAMES = re.compile(r'"unsupported"|GLECMA_REASON_UNSUPPORTED')
STUB = re.compile(r"%Unsupported\b|\bIntrinsicUnsupported\b")
UNBUILT = re.compile(r'\bunbuilt\(\s*[^,()]+,\s*"([^"]*)"\s*\)')
UNBUILT_ANY = re.compile(r"\bunbuilt\(")
LEDGERS = ["tests/data-test262-pending.tsv", "tests/data-test262-exec-pending.tsv", "tests/data-test262-builtins-pending.tsv"]


def strip_comments(text):
    return re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.S)


def check(sources, ledgers):
    """sources: {path: text} of src/; ledgers: {path: text}."""
    problems = []
    if not sources:
        return ["there is no source to read; this gate is measuring nothing"]
    constructs = []
    for path, text in sorted(sources.items()):
        code = strip_comments(text)
        if (path.startswith("src/builtins/") or path.endswith("catalog.def")) and STUB.search(code):
            problems.append("%s names a stub instruction" % path)
        calls = UNBUILT.findall(code)
        # The one other mention is the definition.
        definitions = len(re.findall(r"static void unbuilt\(", code))
        if len(UNBUILT_ANY.findall(code)) != len(calls) + definitions:
            problems.append("%s calls unbuilt() with no literal construct" % path)
        constructs += [(path, c) for c in calls]
        count = len(NAMES.findall(code))
        expected = REASON.get(path, (0, ""))[0]
        if count != expected:
            problems.append("%s names the reason unsupported %d times; the list here says %d" % (path, count, expected))
    for path, construct in constructs:
        if construct not in CONSTRUCTS:
            problems.append("%s: unbuilt() is called for %r, which is not one of %s" % (path, construct, ", ".join(CONSTRUCTS)))
    for construct in CONSTRUCTS:
        if construct not in [c for _, c in constructs]:
            problems.append("no unbuilt() call for %r: it is built, so take it off the list here" % construct)
    for path in sorted(REASON):
        if path not in sources:
            problems.append("%s is on the list here and is not there" % path)
    for path, text in sorted(ledgers.items()):
        for number, line in enumerate(text.splitlines(), 1):
            cells = line.split("\t")
            if not line.startswith("#") and len(cells) > 2 and cells[2].startswith("not built"):
                problems.append("%s:%d: a pair ran into unbuilt work (%s)" % (path, number, cells[2]))
    return problems


def selftest():
    good = {
        "src/compile/compile.c": 'static void unbuilt(C * c, const char * w) { c->reason = "unsupported"; }\n'
                                 'x(); unbuilt(c, "import()"); unbuilt(f->c, "import.meta"); /* unbuilt(c, "a comment") */\n',
        "src/interp/interp.h": "GLECMA_REASON_UNSUPPORTED,\n",
        "src/interp/interp.c": '"unsupported" GLECMA_REASON_UNSUPPORTED GLECMA_REASON_UNSUPPORTED GLECMA_REASON_UNSUPPORTED\n',
        "src/interp/kernel_function.c": '"unsupported"\n',
        "src/builtins/routines.js": "// %Unsupported() in a comment\n",
    }
    ledgers = {"l": "# not built: x\nsel\t*\tmodule resolution (M5)\tM5\n"}
    assert check(good, ledgers) == [], check(good, ledgers)

    def changed(path, more):
        s = dict(good)
        s[path] = s.get(path, "") + more
        return check(s, ledgers)

    assert any("stub instruction" in p for p in changed("src/builtins/routines.js", "%Unsupported();\n"))
    assert any("stub instruction" in p for p in changed("src/unit/catalog.def", "GLECMA_OP(IntrinsicUnsupported, 1)\n"))
    assert any("not one of" in p for p in changed("src/compile/compile.c", 'unbuilt(c, "a class");\n'))
    assert any("no literal construct" in p for p in changed("src/compile/compile.c", "unbuilt(c, what);\n"))
    assert any("times" in p for p in changed("src/interp/interp.c", "GLECMA_REASON_UNSUPPORTED\n"))
    assert any("times" in p for p in changed("src/object/new.c", "GLECMA_REASON_UNSUPPORTED\n"))
    assert any("take it off" in p for p in check(dict(good, **{"src/compile/compile.c": '"unsupported" unbuilt(c, "import()");'}), ledgers))
    assert any("unbuilt work" in p for p in check(good, {"l": "sel\t*\tnot built: a class\tM4\n"}))
    assert check({}, ledgers)
    print("check-stubs: selftest ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    sources = {}
    for directory, _, files in os.walk(os.path.join(args.root, "src")):
        for name in files:
            if name.endswith((".c", ".h", ".inc", ".def", ".js")):
                path = os.path.join(directory, name)
                with open(path, encoding="utf-8", errors="replace") as handle:
                    sources[os.path.relpath(path, args.root).replace(os.sep, "/")] = handle.read()
    ledgers = {}
    for path in LEDGERS:
        with open(os.path.join(args.root, path), encoding="utf-8") as handle:
            ledgers[path] = handle.read()
    problems = check(sources, ledgers)
    if problems:
        for p in problems:
            print("check-stubs: " + p, file=sys.stderr)
        raise SystemExit(1)
    print("check-stubs: %d source files; the reason unsupported is reached from %s and from nothing else; %d ledgers hold no pair that ran into it"
          % (len(sources), " and ".join(CONSTRUCTS), len(ledgers)))


if __name__ == "__main__":
    main()
