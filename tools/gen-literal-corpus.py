#!/usr/bin/env python3
"""Writes tests/data-literals.tsv: numeric and BigInt literals with the value the
pinned Node (tools/node-oracle/PIN) gives each, one row

    kind<TAB>literal<TAB>value

kind is `n` (a Number literal; the value is its 16 hexadecimal digits of IEEE 754 bits)
or `b` (a BigInt literal; the value is its hexadecimal digits, `-` free: a literal has
no sign). The literals are generated from a fixed seed: halfway cases between adjacent
doubles, the subnormal range, the overflow boundary, integers of every radix, legacy
octal and non-octal decimal forms, separators, and BigInts of up to 2,000 digits in
every radix a literal has. The file is data: the engine's test reads it and never runs Node.

Usage: gen-literal-corpus.py [--engine podman|docker] > tests/data-literals.tsv
"""
import random, struct, subprocess, sys, decimal, fractions

PIN = {}
for line in open("tools/node-oracle/PIN"):
    if "=" in line and not line.startswith("#"):
        k, v = line.strip().split("=", 1)
        PIN[k] = v

def bits(d):
    return "%016x" % struct.unpack("<Q", struct.pack("<d", d))[0]

def exact_decimal(fr, digits=None):
    # An exact decimal expansion of a rational with a power-of-two denominator.
    n, d = fr.numerator, fr.denominator
    k = d.bit_length() - 1
    assert d == 1 << k
    scaled = n * 5 ** k
    s = str(scaled).rjust(k + 1, "0")
    return s[:-k] + "." + s[-k:] if k else s

rng = random.Random(20261217)
lits = []

def add_n(s):
    lits.append(("n", s))

def add_b(s):
    lits.append(("b", s))

# Halfway cases: the exact midpoint of two adjacent doubles, and a digit either side of it.
def mid(d):
    nxt = struct.unpack("<d", struct.pack("<Q", struct.unpack("<Q", struct.pack("<d", d))[0] + 1))[0]
    return (fractions.Fraction(d) + fractions.Fraction(nxt)) / 2

for _ in range(300):
    e = rng.randint(-1074, 1022)
    d = rng.choice([1.0, 1.5, rng.random() + 0.5]) * 2.0 ** (e if e > -1022 else -1022)
    if d == 0 or d == float("inf"):
        continue
    m = mid(d)
    s = exact_decimal(m) if m.denominator < 1 << 1200 else None
    if s is None:
        continue
    s = s.lstrip("0") or "0"
    if s.startswith("."):
        s = "0" + s
    add_n(s)
    add_n(s + "0001" if "." in s else s + ".0001")
    # one unit below the last digit written
    if "." in s and s[-1] != "0":
        add_n(s[:-1] + str(int(s[-1]) - 1))
# The subnormal range and its edges.
for k in [1074, 1073, 1070, 1030, 1023, 1022]:
    add_n(exact_decimal(fractions.Fraction(1, 1 << k)).lstrip("0").replace(".", "0.", 1) if False else repr(2.0 ** -k))
add_n("5e-324"); add_n("4.9406564584124654e-324"); add_n("2.4703282292062327e-324"); add_n("2.4703282292062328e-324")
add_n("2.2250738585072014e-308"); add_n("2.2250738585072009e-308"); add_n("1e-400"); add_n("0.0e999")
# The overflow boundary: max double, the tie above it, and beyond.
add_n("1.7976931348623157e308"); add_n("1.7976931348623158e308"); add_n("1.7976931348623159e308")
add_n("179769313486231580793728971405303415079934132710037826936173778980444968292764750946649017977587207096330286416692887910946555547851940402630657488671505820681908902000708383676273854845817711531764475730270069855571366959622842914819860834936475292719074168444365510704342711559699508093042880177904174497791.9999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999999")
add_n("1e309"); add_n("1e100000000000"); add_n("1e-100000000000")
# Random decimals.
for _ in range(1500):
    nd = rng.randint(1, 40)
    digs = "".join(rng.choice("0123456789") for _ in range(nd))
    pt = rng.randint(0, nd)
    ex = rng.choice(["", "e%d" % rng.randint(-340, 320), "E+%d" % rng.randint(0, 330)])
    s = digs[:pt] + "." + digs[pt:] if rng.random() < 0.6 else digs
    if s.startswith("."):
        pass
    if len(s) > 1 and s[0] == "0" and not s.startswith("0."):
        s = "1" + s[1:]
    if s.endswith(".") and rng.random() < 0.5:
        s += "0"
    add_n(s + ex)
for s in ["0", "0.0", ".5", "5.", "0.1", "0.3", "1e21", "1e-7", "123456789012345678901234567890", "9007199254740993", "9007199254740992.5",
          "1_000", "1_0.5_5e1_0", "0.000_001", "0e0", "0.", ".0", "00", "09", "08.5", "089", "0.5e-0_1"]:
    add_n(s)
# Integers in radix 2, 8, 16 (prefix and not), ties included.
for pre, radix, alpha in [("0x", 16, "0123456789abcdefABCDEF"), ("0X", 16, "0123456789abcdefABCDEF"), ("0o", 8, "01234567"),
                          ("0O", 8, "01234567"), ("0b", 2, "01"), ("0B", 2, "01")]:
    for _ in range(120):
        n = rng.choice([1, 2, 5, 13, 14, 15, 16, 17, 20, 32, 64, 100, 260, 300])
        digs = "".join(rng.choice(alpha) for _ in range(n))
        add_n(pre + digs)
        if n > 3:
            add_n(pre + digs[:2] + "_" + digs[2:])
# A tie between two doubles: 2^53 + 1 in every radix.
add_n("0x20000000000001"); add_n("0x20000000000003"); add_n("0b100000000000000000000000000000000000000000000000000001")
add_n("0o400000000000000001"); add_n("0x1fffffffffffff80000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000")
add_n("0xFFFFFFFFFFFFF800000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000")
# Legacy octal and non-octal decimal.
for _ in range(60):
    n = rng.randint(1, 30)
    add_n("0" + "".join(rng.choice("01234567") for _ in range(n)))
for _ in range(60):
    n = rng.randint(1, 30)
    s = "".join(rng.choice("0123456789") for _ in range(n))
    add_n("0" + rng.choice("89") + s + rng.choice(["", ".5", "e3", ".25e-2"]))
# BigInts.
for pre, alpha in [("", "0123456789"), ("0x", "0123456789abcdefABCDEF"), ("0o", "01234567"), ("0b", "01")]:
    for n in [1, 2, 3, 8, 9, 10, 19, 20, 31, 32, 33, 64, 100, 257, 1000, 2000]:
        for _ in range(4):
            digs = "".join(rng.choice(alpha) for _ in range(n))
            if not pre and len(digs) > 1:
                digs = rng.choice("123456789") + digs[1:]
            add_b(pre + digs + "n")
            if n > 4:
                add_b(pre + digs[:3] + "_" + digs[3:] + "n")
add_b("0n"); add_b("0x0n"); add_b("0b0n"); add_b("1n"); add_b("4294967295n"); add_b("4294967296n"); add_b("0xFFFFFFFFFFFFFFFFn")
add_b("18446744073709551616n")

js = r'''
const lines = require("fs").readFileSync(0, "utf8").split("\n").filter(Boolean);
const f = new Float64Array(1), u = new BigUint64Array(f.buffer);
const out = [];
for (const line of lines) {
  const [kind, text] = line.split("\t");
  let v;
  if (kind === "n") { f[0] = (0, eval)(text); v = u[0].toString(16).padStart(16, "0"); }
  else { v = (0, eval)(text).toString(16); }
  out.push(kind + "\t" + text + "\t" + v);
}
process.stdout.write(out.join("\n") + "\n");
'''
engine = "podman"
if "--engine" in sys.argv:
    engine = sys.argv[sys.argv.index("--engine") + 1]
seen = set()
rows = []
for k, s in lits:
    if (k, s) not in seen:
        seen.add((k, s))
        rows.append("%s\t%s" % (k, s))
p = subprocess.run([engine, "run", "--rm", "-i", PIN["image"], "node"] + PIN["flags"].split() + ["-e", js],
                   input="\n".join(rows) + "\n", capture_output=True, text=True)
if p.returncode != 0:
    sys.exit(p.stderr)
sys.stdout.write(p.stdout)
