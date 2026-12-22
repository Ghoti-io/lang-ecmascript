#!/usr/bin/env python3
"""The self-hosting gate: the internal dialect is reached from one place.

  * The tokenizer's internal entry (the built-in mode, where `%Name` is one token) and the compiler's built-in
    entry have one caller outside the parser and the compiler: tools/mkimage.c. The parser and tokenizer files that
    define them, the compiler file that defines the other, and the tests are the only others; a source file of the
    engine that names either is a way for a source that is not the image's to reach the dialect.
  * The dialect source holds only what the dialect has: every `%Name(` it writes is an instruction of the privileged
    set or a kernel of src/interp/kernels.def; it has no eval, no Function constructor, no import, no with, no
    class and no closure (the compiler refuses them as well; this says it before a build).
  * A generator of the dialect answers an iterator helper (interp/coroutine.h), so only the routines
    `_routine_iterator_helper_<name>` are generators, and `yield` appears in no other function.
  * Every instruction of the privileged set that the dialect can spell (a form in the compiler's table) is the
    catalog's, and every privileged instruction has a form or is listed as one the dialect does not spell.

Usage: check-selfhost.py [--root DIR] [--dialect FILE]
"""
import argparse
import os
import re
import sys

# The parser and the tokenizer define the mode and the compiler defines the compiler's entry: nothing else in src/.
ALLOWED_ENTRY_PREFIXES = ("src/parse/", "src/lex/", "src/compile/compile.c", "src/compile/compile.h")
ENTRY = re.compile(r'\b(glecma_parse_internal|glecma_parse_function_internal|glecma_compile_builtin|'
                   r'GLECMA_PARSE_INTERNAL_BUILTIN|PF_BUILTIN)\b')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    ap.add_argument("--dialect")
    args = ap.parse_args()
    root = args.root
    dialect = args.dialect or os.path.join(root, "src/builtins/routines.js")
    problems = []
    seen = 0
    for base, _, files in os.walk(os.path.join(root, "src")):
        for name in sorted(files):
            if not name.endswith((".c", ".h", ".inc")):
                continue
            path = os.path.join(base, name)
            rel = os.path.relpath(path, root)
            seen += 1
            if rel.startswith(ALLOWED_ENTRY_PREFIXES):
                continue
            for n, line in enumerate(open(path, errors="replace"), 1):
                if ENTRY.search(line):
                    problems.append("%s:%d reaches the dialect's entry: %s" % (rel, n, line.strip()))
    for path in sorted(os.listdir(os.path.join(root, "tools"))):
        if path.endswith((".c", ".sh", ".py")) and path != "mkimage.c" and not path.startswith("check-selfhost"):
            for n, line in enumerate(open(os.path.join(root, "tools", path), errors="replace"), 1):
                if ENTRY.search(line):
                    problems.append("tools/%s:%d reaches the dialect's entry: %s" % (path, n, line.strip()))
    if seen == 0:
        problems.append("no source was read: nothing was measured")
    text = open(dialect).read()
    code = re.sub(r'//[^\n]*', '', text)
    code = re.sub(r'"(?:[^"\\\n]|\\.)*"', '""', code)
    forms = set(re.findall(r'\{"(\w+)", GLECMA_OP_\w+, "', open(os.path.join(root, "src/compile/compile.c")).read()))
    kernels = set(re.findall(r'^GLECMA_KERNEL\((\w+),', open(os.path.join(root, "src/interp/kernels.def")).read(), re.M))
    used = set(re.findall(r'%(\w+)\s*\(', code))
    for name in sorted(used):
        if name not in forms and name not in kernels:
            problems.append("the dialect spells %%%s, which is no instruction form and no kernel" % name)
    code = re.sub(r'^function\* _routine_iterator_helper_\w+\(.*?^}\n', '', code, flags=re.M | re.S)
    for word in ("eval", "Function", "import", "with", "class", "yield", "async", "await", "function*", "=>"):
        if re.search(r'(?<![\w$])%s(?![\w$])' % re.escape(word), code) and word not in ("=>",):
            problems.append("the dialect uses `%s`" % word)
    if "=>" in code:
        problems.append("the dialect has an arrow function")
    # Every form in the compiler's table is a privileged instruction of the catalog.
    catalog = open(os.path.join(root, "src/unit/catalog.def")).read()
    privileged = set(re.findall(r'GLECMA_OP\((\w+), \d+, PRIVILEGED', catalog))
    table = re.findall(r'\{"(\w+)", GLECMA_OP_(\w+), "', open(os.path.join(root, "src/compile/compile.c")).read())
    # %CallList is the program's own spread call, an instruction that is not privileged because scripts have it too.
    shared = {"CallSpread"}
    for name, op in table:
        if op not in privileged and op not in shared:
            problems.append("the form %%%s lowers to %s, which is not in the privileged set" % (name, op))
    lowered = {op for _, op in table} | {"KernelCall"}
    for op in sorted(privileged - lowered):
        problems.append("the privileged instruction %s has no form: the dialect cannot spell it" % op)
    if problems:
        print("check-selfhost: failed:\n  " + "\n  ".join(problems), file=sys.stderr)
        return 1
    print("check-selfhost: the dialect is reached from tools/mkimage.c alone; %d forms, %d kernels, every "
          "privileged instruction has a form" % (len(table), len(kernels)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
