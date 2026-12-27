#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Fail a dense run of a sweeping suite that took fewer places than there are.

The suite prints "adversarial-places: SWEEP RAN of COUNT" for each sweep of
each program block. Given the directory of a run's arm logs and the suite's
name, every such line must have RAN equal to COUNT, and every sweep must have
reported places. A dense run that samples (the variable that asks for it not
passed on, or not read) passes every test, and this is what fails it.
"""

import glob
import os
import re
import sys

SWEEPS = ("operands", "effect-free", "refused-steps", "failed-allocations", "tampered")
LINE = re.compile(r"^adversarial-places: (\S+) (\d+) of (\d+)$")


def main(directory, suite):
    ran = dict.fromkeys(SWEEPS, 0)
    count = dict.fromkeys(SWEEPS, 0)
    bad = []
    for path in sorted(glob.glob(os.path.join(directory, "unit-%s-*.log" % suite))):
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
    if len(sys.argv) != 3:
        sys.exit("usage: check-dense.py ARM-DIRECTORY SUITE")
    sys.exit(main(sys.argv[1], sys.argv[2]))
