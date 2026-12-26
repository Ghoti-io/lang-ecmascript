#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Writes the seed corpus of the RegExp fuzzer (tests/fuzz/fuzz_regexp.c).

A file is a byte of flags (a bit for each of "dgimsyuv", low first), a byte for lastIndex, the split limit and the budget, a
byte with the length of the pattern, the pattern and then the subject, each byte a code unit below 128.
"""
import os
import sys

SEEDS = (("g", "a+", "xaabaaa"), ("gu", "(?<a>.)(b)?", "abcb"), ("v", "[[a-z]--[aeiou]]+", "hello world"), ("y", "(a)|(b)", "bab"),
         ("gm", "^a$", "a\nb\na"), ("i", "(\\w)\\1", "xXyy"), ("s", ".(?=c)", "ab\nc"), ("dg", "(?<=a)b*", "abbbab"),
         ("u", "\\p{L}{2,}", "one two"), ("", "(a*)*b", "aaaaaaaaaaaaaaaa"), ("g", "(?:)", "abc"), ("g", "[", "x"))


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "corpus", "regexp")
    os.makedirs(out, exist_ok=True)
    for i, (flags, pattern, subject) in enumerate(SEEDS):
        bits = sum(1 << "dgimsyuv".index(f) for f in flags)
        with open(os.path.join(out, "seed-%02d.bin" % i), "wb") as handle:
            handle.write(bytes((bits, i * 17 % 256, len(pattern))) + pattern.encode("ascii") + subject.encode("ascii"))


if __name__ == "__main__":
    main()
