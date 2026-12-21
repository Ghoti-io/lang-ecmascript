#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Writes the seed corpus of the call-sequence fuzzer (tests/fuzz/fuzz_callseq.c).

A file is one byte of settings and then five bytes a call: the function row (low, high), the receiver and the two
arguments, each an index into the slots of the pool. The harness takes each modulo what it has, so the seeds stay valid
as rows are added; together they call every row index below ROWS on several receivers.
"""
import os
import sys

ROWS = 256
PER_FILE = 8


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "corpus", "callseq")
    os.makedirs(out, exist_ok=True)
    for start in range(0, ROWS, PER_FILE):
        body = bytearray([(start // PER_FILE) % 4])
        for turn in range(3):
            for row in range(start, start + PER_FILE):
                body += bytes([row & 0xFF, row >> 8, (row * 7 + turn * 11) % 251, (row * 3 + turn) % 241,
                    (row + turn * 5) % 239])
        with open(os.path.join(out, "rows-%03d.bin" % start), "wb") as handle:
            handle.write(body)


if __name__ == "__main__":
    main()
