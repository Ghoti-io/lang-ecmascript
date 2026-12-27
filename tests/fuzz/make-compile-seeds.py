#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""Writes the seed corpus of the compiler's fuzzer (tests/fuzz/fuzz_compile.c).

A seed is the option byte the harness reads first and then the source. The script seeds are the parser's committed seeds
compiled lazily and eagerly; the dialect seeds are a spread of the image's routines (src/builtins/routines.js), each a
script of one function.
"""
import os
import re
import sys

LAZY, EAGER, DIALECT = 0x00, 0x10, 0x08
EVERY = 12  # one routine in this many, so that the committed corpus stays small; a campaign slices the rest


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.dirname(os.path.dirname(here))
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "corpus", "compile")
    os.makedirs(out, exist_ok=True)

    def write(name, option, body):
        with open(os.path.join(out, name), "wb") as handle:
            handle.write(bytes([option]) + body)

    with open(os.path.join(root, "src", "builtins", "routines.js"), "rb") as handle:
        routines = re.findall(rb"^function (\w+)\(.*?^}\n", handle.read(), re.M | re.S)
    with open(os.path.join(root, "src", "builtins", "routines.js"), "rb") as handle:
        bodies = [m.group(0) for m in re.finditer(rb"^function (\w+)\(.*?^}\n", handle.read(), re.M | re.S)]
    assert routines and len(routines) == len(bodies)
    for index in range(0, len(bodies), EVERY):
        write("dialect-%s" % routines[index].decode(), DIALECT | EAGER, b'"use strict";\n' + bodies[index])
    scripts = {
        "functions": "function f(a, b = 2, ...c) { return () => a + b + c.length; } f(1);",
        "classes": "class A { #p = 1; static s = 2; get p() { return this.#p; } static { A.s++; } } class B extends A {}",
        "control": "a: for (const x of [1, 2]) { switch (x) { case 1: continue a; default: break a; } }"
                   " try { throw 1; } catch { } finally { }",
        "patterns": "let [a, , b = 3, ...c] = [1]; const {d, e: f = 4, ...g} = {}; ({a, x: b[0]} = {});",
        "generators": "async function* g() { for await (const x of y) yield* x; await 1; } function* h() { yield; }",
        "scopes": "var x; { let y; () => y; } with (x) { y = 1; } eval('1'); (function () { return arguments[0]; })",
        "literals": "`a${1}b` ; String.raw`\\x`; /a(?<n>b)/dgimsuy; [1, , ...x]; ({__proto__: 1, [k]: 2, m() {}});",
    }
    for name, text in sorted(scripts.items()):
        write("lazy-" + name, LAZY, text.encode("utf-8"))
        write("eager-" + name, EAGER, text.encode("utf-8"))


if __name__ == "__main__":
    main()
