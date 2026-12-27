#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript. It is licensed under the GNU
# Lesser General Public License, version 3; see COPYING.LESSER.
"""The structural gates stay in `make test`.

A gate that holds the shape of the engine is worth nothing once it has fallen out of the Makefile's TEST_GATES: nothing
else notices.  This reads the list and fails when one of them is not in it.

    check-test-gates.py [MAKEFILE]
"""

import re
import sys

STRUCTURAL = (
    "check-selfhost check-reentry check-kernels check-builtins check-brands check-elements check-buffers check-libm "
    "check-result-mixing check-data-versions check-edges check-stubs check-builtin-fast check-builtin-pause "
    "check-clause-inventory check-implementation-defined check-adversarial-matrix"
).split()


def main(argv):
    with open(argv[1] if len(argv) > 1 else "Makefile", encoding="utf-8") as handle:
        found = re.search(r"^TEST_GATES \?=(.*)$", handle.read(), re.M)
    listed = found.group(1).split() if found else []
    missing = [gate for gate in STRUCTURAL if gate not in listed]
    if missing:
        print("check-test-gates: not in TEST_GATES: %s" % " ".join(missing))
        return 1
    print("check-test-gates: %d structural gates are in TEST_GATES" % len(STRUCTURAL))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
