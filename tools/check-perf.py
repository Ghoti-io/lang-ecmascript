#!/usr/bin/env python3
"""The speed gate: what each case of bench/perf/ costs one operation.

Every case is run at N and at 2N operations, N from its first line, and the difference is what N operations cost, with
the start-up gone. Two things are compared with bench/perf/budgets.tsv:

* the instructions callgrind counts, divided by N. More than 5% over the budget fails. More than 20% under fails too,
  asking for the budget to be lowered, so that a gain stays gained.
* the engine's own counters over the N operations (bytecodes, delegations to the built-in dialect, heap allocations and
  barrier stores). They are exact: any difference fails.

The figures belong to one compiler and processor, which the budget file names. Anywhere else, or without Valgrind, the
gate prints what it can and says it was skipped; it never says it passed.

  check-perf.py --runner PATH [--cases DIR] [--compiler TEXT] [--update] [--slow-paths] [--jobs N]

--update rewrites the budgets from this run. --slow-paths runs with the engine's fast paths off (for comparison, never
with --update).
"""

import argparse
import concurrent.futures
import os
import pathlib
import platform
import re
import shutil
import subprocess
import sys
import tempfile

COUNTERS = ("instructions", "delegates", "allocations", "stores")
OVER = 0.05
UNDER = 0.20


def fail(message):
    print("check-perf: " + message, file=sys.stderr)
    sys.exit(1)


def cases_of(directory):
    cases = []
    for path in sorted(directory.glob("*.js")):
        first = path.read_text().splitlines()[0]
        match = re.match(r"// n: (\d+)$", first)
        if not match:
            fail(f"{path} does not begin with '// n: <operations>'")
        cases.append((path.stem, path, int(match.group(1))))
    if not cases:
        fail(f"no case under {directory}, so this gate measures nothing")
    return cases


def run(runner, path, n, slow, callgrind):
    """One run: its counters, its output and, under callgrind, its instruction count."""
    command = [runner, "--n", str(n)] + (["--slow-paths"] if slow else []) + [str(path)]
    with tempfile.TemporaryDirectory() as scratch:
        out = os.path.join(scratch, "callgrind.out")
        if callgrind:
            command = ["valgrind", "--tool=callgrind", "--cache-sim=no", "--collect-atstart=no",
                       "--toggle-collect=glecma_agent_entry", f"--callgrind-out-file={out}"] + command
        done = subprocess.run(command, capture_output=True, text=True, timeout=1800)
        if done.returncode != 0:
            fail(f"{path.name} with N={n} ended {done.returncode}:\n{done.stderr[-2000:]}")
        lines = done.stdout.strip().splitlines()
        if len(lines) < 2 or not lines[-1].startswith("PERF "):
            fail(f"{path.name} with N={n} printed no checksum and PERF line:\n{done.stdout[-500:]}")
        counters = {k: int(v) for k, v in (w.split("=") for w in lines[-1].split()[1:])}
        if callgrind:
            match = re.search(r"Collected : (\d+)", done.stderr)
            if not match or int(match.group(1)) == 0:
                fail(f"{path.name}: callgrind collected nothing")
            counters["ir"] = int(match.group(1))
        return counters


def read_budgets(path):
    budgets, built = {}, None
    if not path.exists():
        return budgets, built
    for line in path.read_text().splitlines():
        if line.startswith("# built: "):
            built = line[len("# built: "):]
        elif line and not line.startswith("#"):
            name, *values = line.split("\t")
            budgets[name] = dict(zip(("ir",) + COUNTERS, (int(v) for v in values)))
    return budgets, built


def write_budgets(path, built, results):
    lines = ["# What each case of bench/perf/ costs over N operations (tools/check-perf.py; --update rewrites this).",
             "# ir is callgrind's instructions an operation; the other columns are exact counts over all N.",
             "# built: " + built, "# case\tir\t" + "\t".join(COUNTERS)]
    for name, r in results.items():
        lines.append("\t".join([name, str(r["ir"])] + [str(r[c]) for c in COUNTERS]))
    path.write_text("\n".join(lines) + "\n")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--runner", required=True)
    parser.add_argument("--cases", default="bench/perf", type=pathlib.Path)
    parser.add_argument("--compiler", default="unknown")
    parser.add_argument("--update", action="store_true")
    parser.add_argument("--slow-paths", action="store_true")
    parser.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1))
    args = parser.parse_args()
    if args.update and args.slow_paths:
        fail("--update takes no --slow-paths")

    built = f"{platform.system()} {platform.machine()}, {args.compiler}"
    budget_path = args.cases / "budgets.tsv"
    budgets, budget_built = read_budgets(budget_path)
    callgrind = shutil.which("valgrind") is not None
    cases = cases_of(args.cases)

    def measure(case):
        name, path, n = case
        one = run(args.runner, path, n, args.slow_paths, callgrind)
        two = run(args.runner, path, 2 * n, args.slow_paths, callgrind)
        result = {c: two[c] - one[c] for c in COUNTERS}
        result["ir"] = round((two["ir"] - one["ir"]) / n) if callgrind else None
        return name, result

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        results = dict(pool.map(measure, cases))

    print(f"check-perf: {built}")
    print(f"  {'case':18}{'ir/op':>9}{'budget':>9}  " + "".join(f"{c:>13}" for c in COUNTERS))
    for name, r in results.items():
        budget = budgets.get(name, {}).get("ir")
        print(f"  {name:18}{r['ir'] if r['ir'] is not None else '-':>9}{budget if budget is not None else '-':>9}  "
              + "".join(f"{r[c]:>13}" for c in COUNTERS))

    if args.update:
        if not callgrind:
            fail("--update needs valgrind")
        write_budgets(budget_path, built, results)
        print(f"check-perf: wrote {budget_path}")
        return
    if args.slow_paths:
        print("check-perf: skipped the comparison: the fast paths are off")
        return
    if budget_built is None:
        fail(f"{budget_path} is missing or names no compiler")
    if built != budget_built:
        print(f"check-perf: SKIPPED, not passed: the budgets are for {budget_built}")
        return

    problems = []
    for name in sorted(set(budgets) - set(results)):
        problems.append(f"{name}: a budget with no case")
    for name, r in results.items():
        budget = budgets.get(name)
        if budget is None:
            problems.append(f"{name}: a case with no budget")
            continue
        for counter in COUNTERS:
            if r[counter] != budget[counter]:
                problems.append(f"{name}: {counter} is {r[counter]}, the budget {budget[counter]}")
        if callgrind and r["ir"] > budget["ir"] * (1 + OVER):
            problems.append(f"{name}: {r['ir']} instructions an operation, over the budget of {budget['ir']} by "
                            f"{100 * (r['ir'] / budget['ir'] - 1):.1f}%")
        if callgrind and r["ir"] < budget["ir"] * (1 - UNDER):
            problems.append(f"{name}: {r['ir']} instructions an operation, {100 * (1 - r['ir'] / budget['ir']):.0f}% "
                            f"under the budget of {budget['ir']}: lower the budget (--update)")
    if problems:
        fail("\n  ".join(["the cost changed:"] + problems))
    if not callgrind:
        print("check-perf: SKIPPED the instruction counts, not passed: no valgrind; the counters match")
        return
    print(f"check-perf: {len(results)} cases are within their budgets")


if __name__ == "__main__":
    main()
