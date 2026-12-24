#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Writes the seed corpus of the JSON fuzzer (tests/fuzz/fuzz_json.c): a byte of settings and then the text, in units of
eight bits or of sixteen."""
import os
import sys

TEXTS = {
    "values": ' [null, true, false, 0, -0, 1.5, -12e3, 1E+2, 0.1e-5, "", "a"]\n',
    "object": '{"a": 1, "b": {"c": [], "d": {}}, "10": 1, "2": 2, "a": 3, "__proto__": null, "": ""}',
    "escapes": '["\\"\\\\\\/\\b\\f\\n\\r\\t\\u0041\\u00e9\\uD83D\\uDE00\\udead", "\\u0061": 0]',
    "names": '{"\\u0061b": 1, "ab": 2, "\\u0031": 3, "1": 4, "' + "n" * 300 + '": 5}',
    "long": '["' + "x" * 600 + '", "' + "y" * 300 + '\\n", ' + "1" * 30 + "." + "7" * 900 + "e-9]",
    "deep": "[" * 9 + "]" * 9,
    "deeper": '{"a":[' * 300 + "1" + "]}" * 300,
    "cut": '[1, {"a": "b',
    "comma": "[1, ]",
    "zero": "[01]",
    "control": '["\x01"]',
    "plus": "+1",
    "sign": "[1e+]",
}
WIDE = {"wide": '{"\u0100\u2028": ["\ud800", "\U0001F600\\n", "' + "\u3042" * 280 + '"]}', "space": "\u00a01"}


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "corpus", "json")
    os.makedirs(out, exist_ok=True)
    for at, (name, text) in enumerate(list(TEXTS.items()) + list(WIDE.items())):
        for records in (0, 4):
            flags = (at * 5 % 32) << 3 | records | (2 if name in ("deep", "object") else 0)
            body = text.encode("utf-16-le", "surrogatepass") if name in WIDE else text.encode("latin-1")
            with open(os.path.join(out, "%s-%d.bin" % (name, records)), "wb") as handle:
                handle.write(bytes([flags | (name in WIDE)]) + body)


if __name__ == "__main__":
    main()
