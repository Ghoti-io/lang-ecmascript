#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""The report of a torture gate: the GC points acted on, by kind.

Every test world appends, when it is destroyed, the page granule it ran under,
whether the heap it loaded relocates, and per kind of GC point how many the
heap saw and how many a torture mode acted on (tests/agent_fixture.h). This
sums them, prints the table, and fails when:

- no world reported (the gate ran nothing);
- a world ran under another granule than the arm asked for;
- the torture arm's heap does not relocate;
- a kind that exists (tests/data-gc-point-kinds.tsv) was not acted on;
- a kind that is not listed was seen (it must be listed where it is declared);
- the arm's own instrument did nothing (no collection under torture; no
  marking step or finished cycle under the interleaved mark).

Usage: check-gc-points.py --mode torture|mark --granule N --report FILE --kinds TSV
"""

import argparse
import sys

KINDS = ["allocation", "poll", "engine_poll", "call_out", "frame_push", "nested_activation"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mode", choices=["torture", "mark"], required=True)
    ap.add_argument("--granule", type=int, required=True)
    ap.add_argument("--report", required=True)
    ap.add_argument("--kinds", required=True)
    a = ap.parse_args()

    listed = []
    with open(a.kinds, encoding="utf-8") as f:
        for line in f:
            if line.startswith("#") or not line.strip():
                continue
            name = line.split("\t")[0].strip()
            if name not in KINDS:
                print(f"check-gc-points: {a.kinds} lists '{name}', which is no kind", file=sys.stderr)
                return 1
            listed.append(name)
    if not listed:
        print(f"check-gc-points: {a.kinds} lists no kind, so this gate checks nothing", file=sys.stderr)
        return 1

    seen = [0] * len(KINDS)
    acted = [0] * len(KINDS)
    worlds = 0
    granules = set()
    relocating = set()
    collections = steps = cycles = violations = 0
    try:
        report = open(a.report, encoding="utf-8")
    except OSError:
        print(f"check-gc-points: no report at {a.report}: no test world ran", file=sys.stderr)
        return 1
    with report:
        for line in report:
            f = line.split()
            if not f:
                continue
            if f[0] == "granule":
                granules.add(int(f[1]))
                worlds += 1
            elif f[0] == "relocation":
                relocating.add(int(f[1]))
            elif f[0] == "stats":
                collections += int(f[1])
                steps += int(f[2])
                cycles += int(f[3])
                violations += int(f[4])
            else:
                k = int(f[0])
                seen[k] += int(f[1])
                acted[k] += int(f[2])

    print(f"check-gc-points: {a.mode} arm, granule {a.granule}: {worlds} test worlds")
    print(f"  {'kind':<20} {'seen':>14} {'acted on':>14}")
    for i, name in enumerate(KINDS):
        mark = "" if name in listed else "   (not a kind the engine has yet)"
        print(f"  {name:<20} {seen[i]:>14} {acted[i]:>14}{mark}")
    print(f"  collections {collections}, marking steps {steps}, mark cycles {cycles}, verify violations {violations}")

    bad = []
    if worlds == 0:
        bad.append("no test world reported")
    if granules and granules != {a.granule}:
        bad.append(f"worlds ran under granules {sorted(granules)}, not {a.granule}")
    if a.mode == "torture" and relocating != {1}:
        bad.append("the heap loaded does not relocate (RELOCATE_PREFIX must name a runtime-heap built with RELOCATE=yes)")
    for i, name in enumerate(KINDS):
        if name in listed and acted[i] == 0:
            bad.append(f"the kind '{name}' exists and no point of it was acted on")
        if name not in listed and seen[i] != 0:
            bad.append(f"the kind '{name}' was seen {seen[i]} times and is not listed in {a.kinds}")
    if a.mode == "torture" and collections == 0:
        bad.append("torture ran no collection")
    if a.mode == "mark" and (steps == 0 or cycles == 0):
        bad.append("the interleaved mark took no step or finished no cycle")
    if violations != 0:
        bad.append(f"{violations} barrier-verify violations")
    for b in bad:
        print(f"check-gc-points: {b}", file=sys.stderr)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
