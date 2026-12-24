#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
#
# Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License version 3
# as published by the Free Software Foundation.
#
# Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
# General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
"""The numbers differential: the text of Numbers and BigInts, the parsers, BigInt arithmetic and Math over a generated corpus.

A case is one expression whose value is written as text. Its expected answer is one of two:

  node  the pinned Node's (tools/node-oracle/PIN), for what V8 computes exactly: toFixed, toExponential, toPrecision (up to
        the 100 digits the edition allows, over subnormals and ties), toString in the radices that are powers of two and of
        integers in the others, parseFloat and Number of decimal text, and toLocaleString, which Node with full ICU answers
        for the root locale when it runs with LC_ALL=und.
  exact this program's own, computed with integers, fractions and decimal arithmetic of 80 digits or more, for what V8 may
        approximate or does not define: the elementary functions of Math, parseInt past 2^53, sums, BigInt arithmetic and text.
        This library must give the exact answer, which for a function of Math is the double nearest the value; Node's answers to
        the same cases are counted beside them, and one further than two units in the last place away is a failure too, since then the
        reference is in doubt.

A Number that is no integer, written in a radix that is not a power of two, has no expected text: V8 does not write the shortest digits
there. The case reads the text back with exact arithmetic instead, which must give the Number.

Usage: check-node-numbers.py --driver T262_EXEC [--engine podman|docker] [--count N] [--seed S] [--keep DIR]
       check-node-numbers.py --selftest
"""
import argparse
import importlib.util
import json
import math
import os
import random
import re
import struct
import subprocess
import sys
import tempfile
from decimal import Decimal, getcontext, localcontext
from fractions import Fraction

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("nb", os.path.join(HERE, "check-node-behavior.py"))
nb = importlib.util.module_from_spec(spec)
spec.loader.exec_module(nb)


def fail(message):
    print("check-node-numbers: %s" % message, file=sys.stderr)
    raise SystemExit(1)


# ---- Exact values ------------------------------------------------------------------------------------------------------

DIGITS = 80


def pi():
    def arctan_of_inverse(n):
        x = Decimal(1) / n
        total, term, k = x, x, 1
        while abs(term) > Decimal(10) ** -(getcontext().prec + 2):
            term = -term / (n * n)
            k += 2
            total += term / k
        return total
    return 4 * (4 * arctan_of_inverse(5) - arctan_of_inverse(239))


def small():
    return Decimal(10) ** -(getcontext().prec + 5)


def sine(x):
    x = x % (2 * pi())
    total, term, k = x, x, 1
    while abs(term) > small() * max(abs(total), Decimal(10) ** -30) and term != 0:
        term = -term * x * x / ((k + 1) * (k + 2))
        k += 2
        total += term
    return total


def cosine(x):
    x = x % (2 * pi())
    total, term, k = Decimal(1), Decimal(1), 0
    while abs(term) > small():
        term = -term * x * x / ((k + 1) * (k + 2))
        k += 2
        total += term
    return total


def arctangent(x):
    if abs(x) > 1:
        return (pi() / 2).copy_sign(x) - arctangent(1 / x)
    halvings = 0
    while abs(x) > Decimal("0.05"):
        x = x / (1 + (1 + x * x).sqrt())
        halvings += 1
    total, term, k = x, x, 1
    while term != 0 and abs(term) > small() * abs(total):
        term = -term * x * x
        k += 2
        total += term / k
    return total * 2 ** halvings


def odd_series(x, hyperbolic):
    """sinh, or with a small x what loses digits by subtraction otherwise."""
    total, term, k = x, x, 1
    while term != 0 and abs(term) > small() * abs(total):
        term = term * x * x / ((k + 1) * (k + 2))
        k += 2
        total += term
    return total


def expm1(x):
    if abs(x) > 1:
        return x.exp() - 1
    total, term, k = x, x, 1
    while term != 0 and abs(term) > small() * abs(total):
        k += 1
        term = term * x / k
        total += term
    return total


def log1p(x):
    if abs(x) > Decimal("0.1"):
        return (1 + x).ln()
    # 2 atanh(x / (2 + x))
    y = x / (2 + x)
    return 2 * atanh_small(y)


def atanh_small(y):
    total, term, k = y, y, 1
    while term != 0 and abs(term) > small() * abs(total):
        term = term * y * y
        k += 2
        total += term / k
    return total


def asinh(x):
    a = abs(x)
    r = log1p(a + a * a / (1 + (1 + a * a).sqrt()))
    return r.copy_sign(x)


UNARY = {
    "sin": (sine, "any"), "cos": (cosine, "any"), "tan": (lambda x: sine(x) / cosine(x), "any"),
    "exp": (lambda x: x.exp(), "exp"), "expm1": (expm1, "exp"), "sinh": (lambda x: odd_series(x, True) if abs(x) < 1 else (x.exp() - (-x).exp()) / 2, "exp"),
    "cosh": (lambda x: (x.exp() + (-x).exp()) / 2, "exp"), "tanh": (lambda x: expm1(2 * x) / (expm1(2 * x) + 2), "tanh"),
    "log": (lambda x: x.ln(), "positive"), "log2": (lambda x: x.ln() / Decimal(2).ln(), "positive"), "log10": (lambda x: x.log10(), "positive"),
    "log1p": (log1p, "above-1"), "asin": (lambda x: arctangent(x / ((1 - x) * (1 + x)).sqrt()), "unit"),
    "acos": (lambda x: pi() / 2 - arctangent(x / ((1 - x) * (1 + x)).sqrt()), "unit"), "atan": (arctangent, "any"),
    "asinh": (asinh, "any"), "acosh": (lambda x: (x + ((x - 1) * (x + 1)).sqrt()).ln(), "from-1"),
    "atanh": (lambda x: atanh_small(x) if abs(x) < Decimal("0.1") else ((1 + x) / (1 - x)).ln() / 2, "unit"),
    "cbrt": (lambda x: ((abs(x).ln() / 3).exp()).copy_sign(x), "any"), "sqrt": (lambda x: x.sqrt(), "positive"),
}


def nearest(value):
    """The double nearest a Decimal, as text; a value past the largest is an infinity."""
    return number_text(float(value))


def number_text(d):
    """Number::toString of a double, with the sign of a zero."""
    if d != d:
        return "NaN"
    if d in (math.inf, -math.inf):
        return "Infinity" if d > 0 else "-Infinity"
    if d == 0:
        return "-0" if math.copysign(1, d) < 0 else "0"
    sign, digits, exponent = Decimal(repr(d)).as_tuple()
    digits = "".join(map(str, digits)).rstrip("0")
    e = Decimal(repr(d)).adjusted()
    k = len(digits)
    if 0 <= e < 21:
        text = digits + "0" * (e + 1 - k) if k <= e + 1 else digits[:e + 1] + "." + digits[e + 1:]
    elif -7 < e < 0:
        text = "0." + "0" * (-e - 1) + digits
    else:
        text = digits[0] + ("." + digits[1:] if k > 1 else "") + "e" + ("+" if e > 0 else "-") + str(abs(e))
    return "-" * sign + text


def ulps_apart(a, b):
    """How many doubles lie between two texts of Numbers."""
    def order(text):
        n = struct.unpack("<q", struct.pack("<d", float(text.replace("Infinity", "inf"))))[0]
        return n if n >= 0 else -(n & 0x7FFFFFFFFFFFFFFF)
    if a == b:
        return 0
    if "NaN" in (a, b):
        return 1 << 62
    return abs(order(a) - order(b))


def digits_in(n, radix):
    alphabet = "0123456789abcdefghijklmnopqrstuvwxyz"
    if n == 0:
        return "0"
    out, m = [], abs(n)
    while m:
        m, d = divmod(m, radix)
        out.append(alphabet[d])
    return ("-" if n < 0 else "") + "".join(reversed(out))


# ---- The corpus --------------------------------------------------------------------------------------------------------

def any_double(rng):
    while True:
        d = struct.unpack("<d", struct.pack("<Q", rng.getrandbits(64)))[0]
        if d == d and abs(d) != math.inf:
            return d


def double(rng):
    kind = rng.randrange(10)
    if kind == 0:
        return any_double(rng)
    if kind == 1:  # a subnormal
        return math.copysign(struct.unpack("<d", struct.pack("<Q", rng.getrandbits(rng.randrange(1, 53)) or 1))[0], rng.random() - 0.5)
    if kind == 2:  # a tie of a short decimal: an odd multiple of a power of two
        return (2 * rng.randrange(1 << rng.randrange(1, 20)) + 1) / 2.0 ** rng.randrange(1, 12)
    if kind == 3:  # beside a power of ten
        d = float("1e%d" % rng.randrange(-30, 40))
        return rng.choice((d, math.nextafter(d, math.inf), math.nextafter(d, 0)))
    if kind == 4:
        return float(rng.randrange(-(1 << 53), 1 << 53))
    if kind == 5:  # a short decimal
        return round(rng.uniform(-1000, 1000), rng.randrange(0, 8))
    if kind == 6:
        return rng.choice((0.0, -0.0, 5e-324, 2.2250738585072014e-308, 2.225073858507201e-308, 1.7976931348623157e308, 1e21, 999999999999999868928.0, 0.000001, 1e-7, 0.5, 2.5))
    return rng.uniform(-1, 1) * 10.0 ** rng.randrange(-12, 25)


def source(d):
    return "(%s)" % ("-0" if d == 0 and math.copysign(1, d) < 0 else repr(d))


def argument(rng, domain):
    if domain == "unit":
        return rng.choice((rng.uniform(-1, 1), rng.uniform(-1, 1) * 2.0 ** -rng.randrange(1, 60), 1 - rng.random() * 2.0 ** -rng.randrange(1, 50)))
    if domain == "exp":
        return rng.choice((rng.uniform(-700, 700), rng.uniform(-2, 2), rng.uniform(-1, 1) * 2.0 ** -rng.randrange(1, 50), rng.uniform(-745, -700)))
    if domain == "tanh":
        return rng.uniform(-20, 20) * 2.0 ** -rng.randrange(0, 40)
    if domain == "above-1":
        return rng.choice((rng.uniform(-0.999, 5), rng.uniform(-1, 1) * 2.0 ** -rng.randrange(1, 60), 10.0 ** rng.randrange(1, 300)))
    if domain == "from-1":
        return rng.choice((1 + rng.random() * 2.0 ** -rng.randrange(0, 40), 1 + rng.uniform(0, 1e6)))
    d = rng.choice((rng.uniform(-10, 10), rng.uniform(-1, 1) * 2.0 ** -rng.randrange(1, 60), rng.uniform(-1, 1) * 10.0 ** rng.randrange(1, 40), any_double(rng) if rng.random() < 0.2 else rng.uniform(-3, 3)))
    return abs(d) if domain == "positive" else d


def with_digits(x, compute):
    """compute() with room for the digits a large argument loses to the period of a function, or a small one to a sum with 1."""
    with localcontext() as context:
        context.prec = DIGITS + 2 * abs(Decimal(x).adjusted() if x else 0)
        context.Emax, context.Emin = 999999, -999999
        return nearest(compute())


def power(x, y):
    if x == 0 or not float(y).is_integer() and x < 0:
        return None
    if float(y).is_integer() and abs(y) <= 40 and 1e-6 < abs(x) < 1e6:
        try:
            return number_text(float(Fraction(x) ** int(y)))
        except OverflowError:
            return number_text(math.copysign(math.inf, x if int(y) % 2 else 1))
    sign = -1 if x < 0 and float(y) % 2 else 1
    if abs(x) == 1:
        return number_text(float(sign))
    return with_digits(1.0, lambda: sign * (Decimal(y) * Decimal(abs(x)).ln()).exp())


def cases(rng, count):
    """[(kind, category, expression, expected or None)]; the answer of an expression is written by the program's __n."""
    out = []

    def node(category, expression):
        out.append(("node", category, expression, None))

    def exact(category, expression, answer):
        if answer is not None:
            out.append(("exact", category, expression, answer))

    for _ in range(count):
        d = double(rng)
        x = source(d)
        node("toFixed", "%s.toFixed(%d)" % (x, rng.choice((0, 1, 2, 3, rng.randrange(101), 100))))
        node("toExponential", "%s.toExponential(%s)" % (x, rng.choice(("", 0, 1, 15, 16, rng.randrange(101), 100))))
        node("toPrecision", "%s.toPrecision(%d)" % (x, rng.choice((1, 2, 3, 16, 17, 21, 22, rng.randrange(1, 101), 100))))
        node("toString", "%s.toString()" % x)
        node("toLocaleString", "%s.toLocaleString()" % x)
        node("toString radix", "%s.toString(%d)" % (x, rng.choice((2, 4, 8, 16, 32))))
        n = rng.randrange(-(1 << 53), 1 << 53) >> rng.randrange(0, 53)
        radix = rng.randrange(2, 37)
        exact("toString radix of an integer", "(%d).toString(%d)" % (n, radix), digits_in(n, radix))
        other = rng.choice([r for r in range(3, 37) if r not in (4, 8, 10, 16, 32)])
        if abs(d) < 1e60 and abs(d) > 1e-60 or d == 0:
            exact("toString radix read back", "__back(%s, %d)" % (x, other), "same")
        digits = "".join(rng.choice("0123456789") for _ in range(rng.choice((1, 5, 17, 20, 30, 60, 200))))
        cut = rng.randrange(len(digits) + 1)
        text = rng.choice(("", "-", "+")) + digits[:cut] + rng.choice((".", "")) + digits[cut:] + rng.choice(("", "e%d" % rng.randrange(-330, 320)))
        node("parseFloat", "parseFloat('%s%s')" % (rng.choice(("", " ", "\\n")), text + rng.choice(("", "x", " 1", "..", "e"))))
        node("Number", "Number('%s')" % text)
        if d:
            # Halfway between two doubles, and one digit either side of it.
            half = (Fraction(abs(d)) + Fraction(math.nextafter(abs(d), math.inf) if abs(d) < 1.7e308 else abs(d))) / 2
            if half.denominator.bit_length() < 200 and half.numerator.bit_length() < 200:
                scale = 0
                while half.denominator != 1:
                    half, scale = half * 10, scale + 1
                halfway = "%de-%d" % (half.numerator * 10 + rng.choice((-1, 0, 1)), scale + 1)
                node("halfway", "parseFloat('%s')" % halfway)
        n = rng.getrandbits(rng.randrange(1, 400))
        radix = rng.randrange(2, 37)
        body = digits_in(n, radix)
        exact("parseInt", "parseInt('%s%s', %d)" % (rng.choice(("", " ")), rng.choice((body, body.upper())), radix), number_text(float(n)))
        name = rng.choice(sorted(UNARY))
        function, domain = UNARY[name]
        a = argument(rng, domain)
        if a and abs(a) < 1e40 and not (name == "acosh" and a < 1) and not (domain == "unit" and abs(a) >= 1):
            exact("Math." + name, "Math.%s(%s)" % (name, source(a)), with_digits(a, lambda: function(Decimal(a))))
        a, b = rng.choice(((abs(rng.uniform(0, 50)), rng.uniform(-60, 60)), (rng.uniform(-100, 100), float(rng.randrange(-20, 60))), (abs(double(rng)) or 1.0, rng.uniform(-2, 2))))
        exact("Math.pow", "Math.pow(%s, %s)" % (source(a), source(b)), power(a, b))
        a, b = rng.uniform(-10, 10), rng.uniform(0.001, 10) * 2.0 ** rng.randrange(-20, 20)
        exact("Math.atan2", "Math.atan2(%s, %s)" % (source(a), source(b)), with_digits(a, lambda: arctangent(Decimal(a) / Decimal(b))))
        values = [rng.uniform(-1, 1) * 10.0 ** rng.randrange(-20, 20) for _ in range(rng.choice((2, 3, 7)))]
        exact("Math.hypot", "Math.hypot(%s)" % ", ".join(map(repr, values)), with_digits(1e60, lambda: sum(Decimal(v) * Decimal(v) for v in values).sqrt()))
        exact("Math.sumPrecise", "Math.sumPrecise([%s])" % ", ".join(map(repr, values)), number_text(float(sum(map(Fraction, values)))))
        node("Math exact", "Math.%s(%s)" % (rng.choice(("abs", "ceil", "floor", "round", "trunc", "sign", "fround", "clz32")), x))
        half = struct.unpack("<e", struct.pack("<H", rng.randrange(0x7BFF)))[0]
        above = struct.unpack("<e", struct.pack("<H", struct.unpack("<H", struct.pack("<e", half))[0] + 1))[0]
        tie = (half + above) / 2
        wanted = rng.choice((tie, math.nextafter(tie, 0), math.nextafter(tie, 9)))
        exact("Math.f16round", "Math.f16round(%r)" % wanted, number_text(struct.unpack("<e", struct.pack("<e", wanted))[0]))
        # BigInt: operands of up to some thousand bits, and what overflows a limb's boundary.
        a = rng.choice((-1, 1)) * rng.choice((rng.getrandbits(rng.randrange(1, 3000)), (1 << 32 * rng.randrange(1, 9)) - rng.randrange(0, 2)))
        b = rng.choice((-1, 1)) * (rng.getrandbits(rng.randrange(1, 1500)) or 1)
        quotient = abs(a) // abs(b) * (1 if (a < 0) == (b < 0) else -1)
        few, bits = rng.randrange(0, 200), rng.randrange(0, 200)
        low = a & ((1 << bits) - 1)
        for operation, answer in (("%dn * (%dn)", a * b), ("%dn / (%dn)", quotient), ("%dn %% (%dn)", a - quotient * b), ("%dn + (%dn)", a + b), ("%dn - (%dn)", a - b),
                                  ("%dn & (%dn)", a & b), ("%dn | (%dn)", a | b), ("%dn ^ (%dn)", a ^ b)):
            if rng.random() < 0.4:
                exact("BigInt operators", "String(%s)" % (operation % (a, b)), str(answer))
        exact("BigInt shifts", "String(%dn %s %dn)" % ((a,) + ((">>", few) if few & 1 else ("<<", few))), str(a >> few if few & 1 else a << few))
        exact("BigInt truncation", "String(BigInt.asIntN(%d, %dn))" % (bits, a), str(low - (1 << bits) if bits and low >> (bits - 1) else low))
        exact("BigInt truncation", "String(BigInt.asUintN(%d, %dn))" % (bits, a), str(low))
        exact("BigInt text", "(%dn).toString(%d)" % (a, radix), digits_in(a, radix))
        exact("BigInt text", "String(BigInt('%d'))" % a, str(a))
        try:
            exact("BigInt to Number", "Number(%dn)" % a, number_text(float(a)))
        except OverflowError:
            exact("BigInt to Number", "Number(%dn)" % a, "-Infinity" if a < 0 else "Infinity")
        node("BigInt toLocaleString", "(%dn).toLocaleString()" % a)
    return out


# ---- The programs ------------------------------------------------------------------------------------------------------

# How a case's value is written, and the text of a Number in a radix read back: the text's value, an exact fraction, must be
# nearer the Number than to either neighbor, which half the distance to the neighbor decides.
PROGRAM = r"""
function __n(v) { return typeof v === "number" ? (v === 0 && 1 / v < 0 ? "-0" : String(v)) : v; }
function __back(x, r) {
  var s = x.toString(r), n = 0n, scale = 1n, point = false, R = BigInt(r), i = 0, neg = false;
  if (s[0] === "-") { neg = true; i = 1; }
  for (; i < s.length; i++) {
    if (s[i] === ".") { point = true; continue; }
    n = n * R + BigInt(parseInt(s[i], r));
    if (point) scale = scale * R;
  }
  var a = x < 0 ? -x : x;
  if (a === 0) return n === 0n && !neg ? "same" : "no zero";
  var e = 0, m = a;
  while (m >= 9007199254740992) { m = m / 2; e++; }
  while (m < 4503599627370496) { m = m * 2; e--; }
  // a = m * 2^e, m an integer of 53 bits; the text is n / scale. In units of 2^(e - 1) / scale:
  var M = BigInt(m), left = e > 0 ? (M << BigInt(e)) * scale : M * scale, right = e > 0 ? n : n << BigInt(-e), unit = e > 0 ? scale << BigInt(e) : scale;
  var apart = left > right ? left - right : right - left;
  return neg === (x < 0) && 2n * apart <= unit ? "same" : s;
}
"""


def expressions(chunk):
    return "[%s]" % ",\n".join("function () { return __n(%s); }" % c[2] for c in chunk)


# What a run of the oracle may take: a generated case that walks 2^53 elements ends here and not when the machine does.
NODE_SECONDS, NODE_MEGABYTES = 900, 2048


def run_node(engine, pin, chunks, scratch, prelude=PROGRAM):
    """The answers of the pinned Node, in the root locale; null for an expression that throws (a function it lacks)."""
    for i, chunk in enumerate(chunks):
        with open("%s/node%d.js" % (scratch, i), "w", encoding="utf-8") as handle:
            handle.write(prelude + "\nJSON.stringify(" + expressions(chunk) + ".map(function (f) { try { return f(); } catch (e) { return null; } }))\n")
    script = ("const fs = require('fs'), vm = require('vm'); console.error(Intl.NumberFormat().resolvedOptions().locale + ' ' + process.version + ' ' + process.versions.v8);"
              "for (let i = 0; i < %d; i++) console.log(vm.runInNewContext(fs.readFileSync('/cases/node' + i + '.js', 'utf8')));" % len(chunks))
    done = subprocess.run([engine, "run", "--rm", "-e", "LC_ALL=und", "-v", "%s:/cases:ro,z" % scratch, pin["image"], "timeout", str(NODE_SECONDS), "node", "--max-old-space-size=%d" % NODE_MEGABYTES, "-e", script],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    if done.returncode == 124:
        fail("the oracle was still going after %d s: a case that walks without end is the generator's defect" % NODE_SECONDS)
    if done.returncode != 0:
        fail("the oracle exited %d: %s\n(the image is fetched by `make fetch-node-oracle`)" % (done.returncode, done.stderr.decode("utf-8", "replace")[:600]))
    said = done.stderr.decode("utf-8", "replace").split()
    if said[1:3] != [pin["node"], pin["v8"]] or not said[0].startswith("und"):
        fail("the oracle says %r, and the root locale of node %s, V8 %s was asked for" % (said, pin["node"], pin["v8"]))
    return [json.loads(line) for line in done.stdout.decode("utf-8").splitlines()], " ".join(said)


def ours_program(chunk, expected, prelude=PROGRAM):
    return (prelude + "var __f = " + expressions(chunk) + ",\n__w = " + json.dumps(expected) + ", __bad = '', __k = 0;\n"
            "for (var __i = 0; __i < __f.length; __i++) { var __g; try { __g = __f[__i](); } catch (e) { __g = 'threw ' + e.name; }\n"
            "  if (__g !== __w[__i]) { __k++; if (__bad.length < 60) __bad += ' #' + __i + '=' + __g; } }\n"
            "if (__k) throw new TypeError('TRACE|' + __k + __bad);\n")


def may_differ(category, theirs, answer):
    """Whether the oracle may give another answer than the exact one: where the edition lets it approximate, and there by at most
    two units in the last place for a function of Math."""
    if category.startswith("Math."):
        return ulps_apart(theirs, answer) <= 2
    return category.startswith(("parseInt", "toString radix read back"))


def check_coverage(tool, groups, expressions, left_out):
    """Fail unless the cases call every function that is built of the catalog's groups, apart from the ones `left_out` names, each
    with its reason; one that is named there and called after all fails too. So a function built later is a failure here until it
    has cases or a reason. A getter and a method of a well-known symbol have no call to look for: check-node-builtins has both."""
    text = "\n".join(expressions)
    with open(os.path.join(os.path.dirname(HERE), "tests", "data-edition-properties.tsv"), encoding="utf-8") as handle:
        rows = [line.rstrip("\n").split("\t") for line in handle][1:]
    missing, seen = set(), 0

    def refuse(message):
        print("%s: selftest: %s" % (tool, message), file=sys.stderr)
        raise SystemExit(1)
    for _clause, owner, key, role, _attrs, length, group, status in rows:
        if group in groups and status == "built" and role == "DATA" and length != "-" and not key.startswith("@@") and key != "constructor":
            seen += 1
            before = r"\b" if owner == "Global" else r"\."
            if not re.search(before + re.escape(key) + r"(\.call)?\(", text):
                missing.add("%s.%s" % (owner, key))
    if seen < 5:
        refuse("the inventory has %d functions of %s" % (seen, " ".join(groups)))
    if missing != set(left_out):
        refuse("built, and neither called by a case nor left out with a reason: %s; left out, and called or not built: %s"
               % (", ".join(sorted(missing - set(left_out))) or "none", ", ".join(sorted(set(left_out) - missing)) or "none"))


# check-node-builtins calls these with its operands; there is no computed value here to compare.
SIMPLE = "a test or a choice among its operands, which check-node-builtins calls"
LEFT_OUT = {
    "Number.isFinite": SIMPLE, "Number.isInteger": SIMPLE, "Number.isNaN": SIMPLE, "Number.isSafeInteger": SIMPLE,
    "Number.prototype.valueOf": SIMPLE, "BigInt.prototype.valueOf": SIMPLE, "Math.max": SIMPLE, "Math.min": SIMPLE, "Math.imul": SIMPLE,
    "Number.parseFloat": "the global function itself", "Number.parseInt": "the global function itself", "Math.random": "it has no expected value",
}


def selftest():
    one_up, three_up = "1.0000000000000002", "1.0000000000000007"
    if not may_differ("Math.sin", one_up, "1") or may_differ("Math.sin", three_up, "1") or may_differ("BigInt text", "11", "10") \
            or may_differ("toFixed", "1.01", "1.00") or not may_differ("parseInt radix 7", "9007199254740994", "9007199254740992"):
        fail("selftest: a difference from the oracle is judged wrongly")
    for value, text in ((0.1, "0.1"), (1e21, "1e+21"), (123456789012345680000.0, "123456789012345680000"), (1e-7, "1e-7"), (0.000001, "0.000001"), (-1.5e300, "-1.5e+300"),
                        (5e-324, "5e-324"), (-0.0, "-0"), (100.0, "100"), (1.25, "1.25")):
        if number_text(value) != text:
            fail("selftest: %r is written %s, not %s" % (value, number_text(value), text))
    # The exact functions against the C library's, which is within a unit in the last place or so.
    rng = random.Random(5)
    for name, (function, domain) in sorted(UNARY.items()):
        for _ in range(8):
            x = argument(rng, domain)
            if not x or abs(x) >= 1e40 or domain == "unit" and abs(x) >= 1:
                continue
            try:
                want = getattr(math, name, lambda v: math.copysign(abs(v) ** (1 / 3), v))(x)
            except OverflowError:
                want = math.copysign(math.inf, x if name == "sinh" else 1)
            got = with_digits(x, lambda: function(Decimal(x)))
            if ulps_apart(got, number_text(want)) > (4 if hasattr(math, name) else 256):
                fail("selftest: %s(%r) is %s here and %r in the C library" % (name, x, got, want))
    a, b = cases(random.Random(1), 4), cases(random.Random(1), 4)
    if a != b or len(a) < 60:
        fail("selftest: the same seed gave different cases, or too few (%d)" % len(a))
    if ulps_apart("1", number_text(math.nextafter(1.0, 2))) != 1 or ulps_apart("-5e-324", "5e-324") != 2:
        fail("selftest: the distance of two doubles is counted wrongly")
    check_coverage("check-node-numbers", ("N", "I", "M"), [c[2] for c in cases(random.Random(2), 200)], LEFT_OUT)
    print("check-node-numbers: selftest ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--driver")
    parser.add_argument("--engine", default="podman")
    parser.add_argument("--count", type=int, default=2000)
    parser.add_argument("--seed", type=int, default=262)
    parser.add_argument("--keep")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    if not args.driver:
        fail("--driver is required")
    pin = nb.read_pin()
    scratch = args.keep or tempfile.mkdtemp(prefix="glecma-numbers.")
    os.makedirs(scratch, exist_ok=True)
    os.chmod(scratch, 0o755)
    everything = cases(random.Random(args.seed), args.count)
    chunks = [everything[i:i + 1000] for i in range(0, len(everything), 1000)]
    answers, banner = run_node(args.engine, pin, chunks, scratch)
    tally, problems, pairs = {}, [], []
    for i, (chunk, node) in enumerate(zip(chunks, answers)):
        if len(node) != len(chunk):
            fail("the oracle answered %d of the %d cases of program %d" % (len(node), len(chunk), i))
        expected = []
        for (kind, category, expression, answer), theirs in zip(chunk, node):
            row = tally.setdefault(category, [kind, 0, 0, 0])
            row[1] += 1
            if kind == "node":
                if theirs is None:
                    problems.append("the oracle throws for %s" % expression)
                expected.append(theirs)
                continue
            expected.append(answer)
            if theirs is None:
                row[3] += 1
            elif theirs != answer:
                row[2] += 1
                if not may_differ(category, theirs, answer):
                    problems.append("the exact answer to %s is %s here and %s in the oracle" % (expression[:200], answer[:100], theirs[:100]))
        path = "%s/ours%d.js" % (scratch, i)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(ours_program(chunk, expected))
        pairs.append(("numbers:%d" % i, path))
    ours = nb.run_ours(args.driver, pairs)
    for (ident, _), chunk in zip(pairs, chunks):
        verdict, detail = ours[ident]
        if verdict != "PASS":
            first = detail.split("#", 1)[1].split("=", 1)[0] if "#" in detail else ""
            problems.append("%s: %s %s%s" % (ident, verdict, detail[:300], "\n    first: " + chunk[int(first)][2][:300] if first.isdigit() else ""))
    print("check-node-numbers: %s: %d cases" % (banner, len(everything)))
    for category in sorted(tally):
        kind, total, differ, lacking = tally[category]
        note = "" if kind == "node" else ", the oracle gives another in %d%s" % (differ, " and lacks the function" if lacking == total else "")
        print("check-node-numbers:   %-30s %6d %s%s" % (category, total, "as the oracle" if kind == "node" else "exact", note))
    if problems:
        for p in problems[:20]:
            print("check-node-numbers: " + p, file=sys.stderr)
        fail("%d problem(s)" % len(problems))
    print("check-node-numbers: ok")


if __name__ == "__main__":
    main()
