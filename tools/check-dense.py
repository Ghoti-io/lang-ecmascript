#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Fail a dense run of a sweeping suite that took fewer places than there are.

The suite prints "adversarial-places: SWEEP RAN of COUNT" for each sweep of
each program block. Given the directory of a run's arm logs and the suite's
name, every such line must have RAN equal to COUNT, and every sweep must have
reported places. A dense run that samples (the variable that asks for it not
passed on, or not read) passes every test, and this is what fails it.

With --parts N the run was split into N processes, one log each. Every log must
then have completed, and each process names the units it took as
"adversarial-unit: SWEEP ID of COUNT": every ID below a sweep's COUNT must have
been taken exactly once.
"""

import glob
import os
import re
import sys

SWEEPS = ("operands", "effect-free", "refused-steps", "failed-allocations", "tampered", "deleted", "replaced")
LINE = re.compile(r"^adversarial-places: (\S+) (\d+) of (\d+)$")
UNIT = re.compile(r"^adversarial-unit: (\S+) (\d+) of (\d+)$")


def units(paths, parts):
    """What is wrong with the units of a run split into this many parts."""
    bad = []
    if len(paths) != parts:
        bad.append("%d logs for %d parts" % (len(paths), parts))
    taken = {s: {} for s in SWEEPS}
    totals = {s: set() for s in SWEEPS}
    for path in paths:
        completed = False
        with open(path, encoding="utf-8", errors="replace") as log:
            for line in log:
                completed = completed or line.startswith("run-gtest-full: completed ")
                found = UNIT.match(line.rstrip("\n"))
                if not found or found.group(1) not in taken:
                    continue
                sweep, unit = found.group(1), int(found.group(2))
                taken[sweep][unit] = taken[sweep].get(unit, 0) + 1
                totals[sweep].add(int(found.group(3)))
        if not completed:
            bad.append("%s: the part did not complete" % path)
    for sweep in SWEEPS:
        if len(totals[sweep]) != 1:
            bad.append("%s: the parts name %d counts of units" % (sweep, len(totals[sweep])))
            continue
        count = totals[sweep].pop()
        missing = [u for u in range(count) if u not in taken[sweep]]
        twice = [u for u, n in taken[sweep].items() if n > 1 or u >= count]
        if missing:
            bad.append("%s: %d of %d units never taken, the first %d" % (sweep, len(missing), count, missing[0]))
        if twice:
            bad.append("%s: %d units taken twice or past the count, the first %d" % (sweep, len(twice), min(twice)))
    return bad


def main(directory, suite, parts=0):
    ran = dict.fromkeys(SWEEPS, 0)
    count = dict.fromkeys(SWEEPS, 0)
    bad = []
    paths = sorted(glob.glob(os.path.join(directory, "*-%s-*.log" % suite)))
    if parts:
        bad += units(paths, parts)
    for path in paths:
        with open(path, encoding="utf-8", errors="replace") as log:
            for line in log:
                found = LINE.match(line.rstrip("\n"))
                if not found:
                    continue
                sweep, took, of = found.group(1), int(found.group(2)), int(found.group(3))
                if sweep not in ran:
                    bad.append("%s: a sweep this check does not know: %s" % (path, sweep))
                    continue
                ran[sweep] += took
                count[sweep] += of
                if took != of:
                    bad.append("%s: %s took %d places of %d" % (path, sweep, took, of))
    bad += ["no places reported by the sweep %s" % s for s in SWEEPS if count[s] == 0]
    for message in bad[:20]:
        print("check-dense: " + message, file=sys.stderr)
    if bad:
        print("check-dense: %d failures: the dense run did not take every place" % len(bad), file=sys.stderr)
        return 1
    print("check-dense: every place taken: " + ", ".join("%s %d" % (s, ran[s]) for s in SWEEPS))
    return 0


if __name__ == "__main__":
    args = sys.argv[1:]
    parts = 0
    if len(args) == 4 and args[0] == "--parts" and args[1].isdigit() and int(args[1]) > 0:
        parts, args = int(args[1]), args[2:]
    if len(args) != 2:
        sys.exit("usage: check-dense.py [--parts N] ARM-DIRECTORY SUITE")
    sys.exit(main(args[0], args[1], parts))
