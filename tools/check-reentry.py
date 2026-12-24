#!/usr/bin/env python3
"""The re-entry gate: a symbol-reference gate over src/.

The interpreter's dispatch loop is reached from three places only: the two run and resume entries, which core calls
(`glecma_agent_entry` for a script or a call, `glecma_agent_pump` for the jobs of an agent that waits), and the nested-activation entry (`glecma_interp_reenter`, which an opaque native that must call
back into script calls). Engine C never runs script any other way, so no other function may name the loop's
functions, and the entries themselves may be named only where the interpreter's own interface declares them.

  * `run_frames` is called only by those three entries;
  * `run_frames_inner` only by `run_frames`, `exec_frame` and `exec_frame_instrumented` (the dispatch with a
    tool's actions armed) only by `run_frames_inner`, `step_frame` only by those two;
  * no other file of src/ names any of them;
  * `glecma_interp_reenter` is called by no function of src/ (a native of the host calls it, never the engine's C)
    outside the interpreter's own definition and declaration.

Usage: check-reentry.py [--root DIR] [--selftest]
"""
import argparse
import os
import re
import sys

LOOP = {
    "run_frames": {"glecma_agent_entry", "glecma_agent_pump", "glecma_interp_reenter"},
    "run_frames_inner": {"run_frames"},
    "exec_frame": {"run_frames_inner"},
    "exec_frame_instrumented": {"run_frames_inner"},
    "step_frame": {"exec_frame", "exec_frame_instrumented"},
}
ENTRIES = ("glecma_agent_entry", "glecma_interp_reenter")


class Failure(Exception):
    pass


FUNCTION = re.compile(r"^[A-Za-z_][\w \t\*]*?\b(\w+)\s*\([^;{]*\)\s*\{\s*$", re.M)


def functions(text):
    """(name, start, end) of each function defined at the top level of a C file."""
    found = []
    for m in FUNCTION.finditer(text):
        start = m.start()
        end = text.find("\n}\n", m.end())
        if end < 0:
            end = len(text)
        found.append((m.group(1), start, end))
    return found


def strip(text):
    text = re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def enclosing(funcs, position):
    for name, start, end in funcs:
        if start <= position <= end:
            return name
    return None


def check(sources):
    """sources: {path: text}. Returns the problems."""
    problems = []
    for path, raw in sources.items():
        text = strip(raw)
        funcs = functions(text)
        for symbol, allowed in LOOP.items():
            for m in re.finditer(r"\b%s\b" % symbol, text):
                where = enclosing(funcs, m.start())
                line = text.count("\n", 0, m.start()) + 1
                is_definition = where == symbol
                is_declaration = re.match(r"\s*\(", text[m.end():]) and re.search(r"static\s+Flow\s*$", text[max(0, m.start() - 24):m.start()])
                if is_definition or is_declaration:
                    continue
                if not path.endswith("src/interp/interp.c"):
                    problems.append("%s:%d names %s, which only the interpreter's own file may" % (path, line, symbol))
                elif where not in allowed:
                    problems.append("%s:%d: %s calls %s; only %s may" % (path, line, where, symbol,
                                                                         ", ".join(sorted(allowed))))
        if not path.endswith(("src/interp/interp.c", "src/interp/interp.h")):
            for m in re.finditer(r"\bglecma_interp_reenter\b", text):
                problems.append("%s:%d: the engine's C calls glecma_interp_reenter" % (path, text.count("\n", 0, m.start()) + 1))
    return problems


def selftest():
    good = {"src/interp/interp.c": """
static Flow step_frame(Run * r);
static Flow exec_frame(Run * r) {
  return step_frame(r);
}
static Flow run_frames_inner(Run * r) {
  return exec_frame(r);
}
static Flow run_frames(Run * r) {
  return run_frames_inner(r);
}
GRCORE_Step glecma_agent_entry(void) {
  return run_frames(0);
}
"""}
    bad_cases = {
        "a helper runs the loop": {"src/interp/interp.c": good["src/interp/interp.c"] + """
static Flow helper(Run * r) {
  return run_frames(r);
}
"""},
        "a helper runs the instrumented loop": {"src/interp/interp.c": good["src/interp/interp.c"] + """
static Flow exec_frame_instrumented(Run * r) {
  return step_frame(r);
}
static Flow helper(Run * r) {
  return exec_frame_instrumented(r);
}
"""},
        "another file names the loop": dict(good, **{"src/object/x.c": "void f(void) { run_frames(0); }\n"}),
        "the engine calls the nested entry": dict(good, **{"src/object/y.c": "void f(void) { glecma_interp_reenter(0); }\n"}),
    }
    if check(good):
        raise Failure("the selftest's good source fails: %s" % check(good))
    for label, source in bad_cases.items():
        if not check(source):
            raise Failure("the selftest's defect `%s` was not seen" % label)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    try:
        selftest()
        if args.selftest:
            print("check-reentry: selftest ok")
            return 0
        sources = {}
        for base, _, files in os.walk(os.path.join(args.root, "src")):
            for name in files:
                if name.endswith((".c", ".h", ".inc")):
                    path = os.path.join(base, name)
                    sources[os.path.relpath(path, args.root)] = open(path, errors="replace").read()
        found = [s for s in ("src/interp/interp.c",) if s in sources]
        if not found:
            raise Failure("src/interp/interp.c was not found: nothing was measured")
        # The .inc files are part of interp.c's translation unit.
        merged = dict(sources)
        merged["src/interp/interp.c"] = "\n".join(
            [sources["src/interp/interp.c"]] + [t for p, t in sources.items() if p.endswith(".inc")])
        for p in [p for p in merged if p.endswith(".inc")]:
            del merged[p]
        problems = check(merged)
        if problems:
            raise Failure("\n  ".join(["the dispatch loop is reached from outside its entries:"] + problems))
    except Failure as e:
        print("check-reentry: %s" % e, file=sys.stderr)
        return 1
    print("check-reentry: the dispatch loop is reached only from the run entries and the nested-activation entry")
    return 0


if __name__ == "__main__":
    sys.exit(main())
