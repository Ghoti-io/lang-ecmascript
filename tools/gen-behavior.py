#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""Generated programs for the behavior differential (tools/check-node-behavior.py).

A deterministic generator: the same seed and count give the same programs on every machine, so a classification of
a disagreement can name a program by its index. Each program is a few blocks, each block built from a template of the
language this milestone runs (arithmetic and the operators, loops and labels, closures, functions, classes with
private names, generators, try/catch/finally, switch, object literals and destructuring, for-in, optional chaining) with
random operands. A block is run in its own function inside try/catch and logs what it computed through `__log`, which
the prelude (tools/node-oracle/behavior.mjs and the checker write the same text) appends to one string. A program
uses no built-in the milestone does not have: no arrays, no Math, no String, no JSON, no console.

A block of proper tail calls is marked `/*tail*/`: the pinned edition has them and V8 does not, so Node answers it
with a RangeError and the checker classifies that by rule, not row by row.

Usage: gen-behavior.py --out DIR [--count N] [--seed S]
       writes DIR/NNNNNN.js and prints the number written.
"""
import argparse
import os
import random

PRELUDE = 'var __t = ""; function __log(v) { __t = __t + typeof v + ":" + v + "|"; }\n'

BIN = ["+", "-", "*", "/", "%", "**", "&", "|", "^", "<<", ">>", ">>>", "<", ">", "<=", ">=", "==", "!=", "===", "!==",
       "&&", "||", "??"]
UN = ["-", "+", "!", "~", "typeof ", "void "]
WORDS = ["a", "bc", "xyz", "q", "hello", ""]


def num(r):
    return r.choice(["0", "1", "2", "3", "7", "10", "255", "0.5", "1.5", "(-3)", "100", "2147483647", "4294967296", "NaN",
                     "Infinity", "(-0)", "0x10", "1e3", "5n" if False else "9"])


def atom(r):
    k = r.random()
    if k < 0.6:
        return num(r)
    if k < 0.8:
        return '"%s"' % r.choice(WORDS)
    return r.choice(["true", "false", "null", "undefined"])


def expr(r, depth):
    if depth == 0 or r.random() < 0.25:
        return atom(r)
    k = r.random()
    if k < 0.7:
        return "(%s %s %s)" % (expr(r, depth - 1), r.choice(BIN), expr(r, depth - 1))
    if k < 0.85:
        return "(%s(%s))" % (r.choice(UN), expr(r, depth - 1))
    return "(%s ? %s : %s)" % (expr(r, depth - 1), expr(r, depth - 1), expr(r, depth - 1))


def b_arith(r, n):
    lines = []
    for _ in range(r.randint(3, 8)):
        lines.append("__log(%s);" % expr(r, 3))
    return "\n".join(lines)


def b_loops(r, n):
    a, b = r.randint(2, 9), r.randint(2, 6)
    kind = r.choice(["for", "while", "do", "forin", "label"])
    if kind == "for":
        return "var s = 0; for (var i = 0; i < %d; i++) { if (i %% %d == 0) continue; if (i > %d) break; s += i * %d; } __log(s); __log(i);" % (a * 2, b, a + 3, r.randint(1, 5))
    if kind == "while":
        return "var n = %d, s = 1; while (n > 0) { s = s * 2 + n; n -= %d; if (s > 100000) break; } __log(s); __log(n);" % (a * 3, r.randint(1, 3))
    if kind == "do":
        return "var k = 0; do { k += %d; __log(k); } while (k < %d);" % (b, a * 3)
    if kind == "forin":
        return ("function P() {} P.prototype.z = 9; P.prototype.a = 8; var o = new P(); o.b = 1; o.a = 2; o[10] = 3; o[2] = 4; o.c = 5; "
                "var t = \"\"; for (var k in o) { t = t + k + \",\"; } __log(t);")
    return ("var c = 0; outer: for (var i = 0; i < %d; i++) { for (var j = 0; j < %d; j++) { if (j == %d) continue outer; "
            "if (i == %d) break outer; c += i * j + 1; } } __log(c);") % (a, a, b % a + 1, b)


def b_closures(r, n):
    a = r.randint(2, 6)
    return ("function mk(s) { var c = s; return { inc: function () { c++; return c; }, dec: () => --c }; } "
            "var x = mk(%d), y = mk(%d); x.inc(); x.inc(); y.dec(); __log(x.inc()); __log(y.inc()); __log(x.dec()); "
            "var fs = {}; for (let i = 0; i < %d; i++) { fs[i] = function () { return i * %d; }; } "
            "var u = \"\"; for (var k in fs) u = u + fs[k]() + \";\"; __log(u);") % (a, a + 3, a, r.randint(2, 5))


def b_functions(r, n):
    a = r.randint(5, 12)
    return ("function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); } __log(fib(%d)); "
            "function dflt(a, b = a + 1, c = b * 2) { return a + \"/\" + b + \"/\" + c; } __log(dflt(%d)); __log(dflt(1, 5)); "
            "function ar() { return arguments.length + \":\" + arguments[0]; } __log(ar(%d, 2, 3)); "
            "function thisof() { return typeof this; } __log(thisof()); "
            "var obj = { v: %d, get: function () { return this.v; }, arrow: () => typeof this }; __log(obj.get()); __log(obj.arrow()); "
            "function F(x) { this.x = x; } F.prototype.dbl = function () { return this.x * 2; }; __log(new F(%d).dbl()); "
            "function nt() { return new.target === undefined; } __log(nt()); __log(typeof new nt());") % (a, a, a, a, a)


def b_classes(r, n):
    a = r.randint(1, 9)
    return ("class A { #p = %d; static s = 10; constructor(x) { this.x = x; } get p() { return this.#p; } set p(v) { this.#p = v; } "
            "#m() { return this.#p * 2; } m() { return this.#m(); } static sm() { return A.s + 1; } "
            "static has(o) { return #p in o; } } "
            "class B extends A { constructor() { super(%d); this.y = 5; } m() { return super.m() + this.y; } get [\"c\" + 1]() { return 7; } } "
            "var a = new A(3), b = new B(); a.p = a.p + 1; __log(a.p); __log(a.m()); __log(b.m()); __log(b.c1); __log(A.sm()); "
            "__log(A.has(b)); __log(A.has({})); __log(b instanceof A); __log(typeof A); "
            "try { A(); } catch (e) { __log(e.name); }") % (a, a + 1)


def b_generators(r, n):
    a = r.randint(2, 6)
    return ("function* g(n) { var i = 0; while (i < n) { var got = yield i * %d; if (got) i += got; i++; } return \"done\"; } "
            "var t = \"\"; for (var v of g(%d)) t = t + v + \",\"; __log(t); "
            "var it = g(5); __log(it.next().value); __log(it.next(2).value); var last = it.return(9); __log(last.value); __log(last.done); "
            "function* d() { yield* g(2); try { yield 1; } finally { __log(\"cleanup\"); } } "
            "for (var w of d()) { if (w === 1) break; } "
            "var o = { *gen() { yield this.k; }, k: %d }; for (var z of o.gen()) __log(z);") % (a, a + 2, a)


def b_exceptions(r, n):
    a = r.randint(1, 5)
    return ("function f1() { try { return \"try\"; } finally { __log(\"fin\"); } } __log(f1()); "
            "function f2() { try { throw %d; } catch (e) { return e + 1; } finally { __log(\"f2\"); } } __log(f2()); "
            "function f3() { for (var i = 0; i < 3; i++) { try { if (i == 1) continue; if (i == 2) break; } finally { __log(\"f\" + i); } } return i; } __log(f3()); "
            "function f4() { try { try { throw \"in\"; } finally { __log(\"mid\"); } } catch (e) { return e; } } __log(f4()); "
            "function f5() { try { return 1; } finally { return 2; } } __log(f5()); "
            "try { null.x; } catch (e) { __log(e.name); } try { undefinedVar; } catch (e) { __log(e.name); } "
            "try { (void 0)(); } catch (e) { __log(e.name); } "
            "try { throw {a: %d}; } catch ({a}) { __log(a); }") % (a, a)


def b_switch(r, n):
    a = r.randint(0, 4)
    return ("function sw(x) { var s = \"\"; switch (x) { case 0: s += \"z\"; case 1: s += \"o\"; break; case 2: s += \"t\"; default: s += \"d\"; case 3: s += \"h\"; } return s; } "
            "for (var i = 0; i < 6; i++) __log(sw(i)); __log(sw(%d)); "
            "var o = {a: {b: null}, c: 0}; __log(o?.a?.b?.x); __log(o.c ?? \"dflt\"); __log(o.d ?? \"dflt\"); __log(o.a.b?.[\"k\"]); "
            "var n = 5; n ||= 7; n &&= 8; var m = null; m ??= 3; __log(n); __log(m); __log(typeof typeof 1); __log((1, 2, 3)); "
            "var q = {x: 1}; __log(delete q.x); __log(\"x\" in q); __log(delete q.zz); __log(void 0);") % a


def b_objects(r, n):
    a = r.randint(1, 9)
    return ("var k = \"dyn\"; var o = { a: %d, [k + 1]: 2, get g() { return this.a + 1; }, set s(v) { this.a = v; }, m() { return this.a; }, __proto__: { inh: 7 } }; "
            "o.s = 40; __log(o.g); __log(o.dyn1); __log(o.inh); __log(o.m()); "
            "var { a, dyn1: d1, zz = 9, ...rest } = o; __log(a); __log(d1); __log(zz); var cp = { ...o, extra: 1 }; __log(cp.extra); __log(cp.a); "
            "var x = 1, y = 2; ({ x, y } = { x: y, y: x }); __log(x); __log(y); "
            "var s = `t${a}-${x + y}`; __log(s); function tag(st, v) { return st.raw[0] + v; } __log(tag`a\\\\n${3}`);") % a


def b_tail(r, n):
    a = r.choice([50000, 120000, 300000])
    return ("/*tail*/ (function () { \"use strict\"; function loop(n, acc) { return n === 0 ? acc : loop(n - 1, acc + 1); } "
            "try { __log(loop(%d, 0)); } catch (e) { __log(e.name); } "
            "function even(n) { return n === 0 ? true : odd(n - 1); } function odd(n) { return n === 0 ? false : even(n - 1); } "
            "try { __log(even(%d)); } catch (e) { __log(e.name); } })();") % (a, a + 1)


BLOCKS = [(b_arith, 4), (b_loops, 3), (b_closures, 2), (b_functions, 2), (b_classes, 2), (b_generators, 2),
          (b_exceptions, 2), (b_switch, 2), (b_objects, 2), (b_tail, 1)]


def program(index, seed):
    r = random.Random(seed * 1000003 + index)
    choices = [b for b, w in BLOCKS for _ in range(w)]
    out = []
    for i in range(r.randint(2, 5)):
        body = r.choice(choices)(r, i)
        if body.startswith("/*tail*/"):
            out.append(body)
        else:
            out.append("(function () { try { %s } catch (e) { __log(\"caught:\" + (typeof e === \"object\" && e !== null ? e.name : e)); } })();" % body)
    return "\n".join(out) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--out", required=True)
    parser.add_argument("--count", type=int, default=400)
    parser.add_argument("--seed", type=int, default=262)
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)
    for i in range(args.count):
        with open(os.path.join(args.out, "%06d.js" % i), "w", encoding="utf-8") as handle:
            handle.write(program(i, args.seed))
    print(args.count)


if __name__ == "__main__":
    main()
