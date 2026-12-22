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
"""normalize, toUpperCase and toLowerCase against the Unicode Character Database's own files.

Every row of NormalizationTest.txt is asked in the four forms for each of its five columns, as the file's header says, and every
code point the file's Part 1 does not list must be itself in all four. The case mappings expected are UnicodeData.txt's
simple ones, replaced by SpecialCasing.txt's rows that have no condition; every other code point maps to itself. The rows with a
condition are of a language, which the methods do not take, except Final_Sigma, which tests/unit/test_stringbuiltins.cpp has.

The files are fetched by tools/ucd/fetch.sh; a file that is absent or not the pinned one fails.

Usage: check-ucd-strings.py --driver T262_EXEC [--keep DIR]
"""
import argparse
import hashlib
import importlib.util
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
spec = importlib.util.spec_from_file_location("nb", os.path.join(HERE, "check-node-behavior.py"))
nb = importlib.util.module_from_spec(spec)
spec.loader.exec_module(nb)

ROWS = 1000  # rows of a table in one program


def fail(message):
    print("check-ucd-strings: %s" % message, file=sys.stderr)
    raise SystemExit(1)


def read(name):
    """The pinned file's rows: the fields before the comment."""
    with open(os.path.join(HERE, "ucd", "SHA256SUMS"), encoding="ascii") as handle:
        pinned = [line.split() for line in handle if line.split()]
    for digest, path in pinned:
        if path.endswith("/" + name):
            full = os.path.join(ROOT, "third_party", "ucd", path)
            try:
                with open(full, "rb") as handle:
                    data = handle.read()
            except OSError:
                fail("%s is not here; tools/ucd/fetch.sh fetches it" % path)
            if hashlib.sha256(data).hexdigest() != digest:
                fail("%s is not the pinned file; tools/ucd/fetch.sh fetches it" % path)
            return [line.split("#")[0].strip() for line in data.decode("utf-8").splitlines()]
    return fail("%s is not pinned" % name)


def literal(field):
    """A field of code points in hexadecimal as a string literal."""
    return "'%s'" % "".join("\\u{%s}" % c for c in field.split())


# What every program begins with. A case that fails is counted, and the first few are named.
PRELUDE = """
var __bad = 0, __first = '';
function __is(got, want, what) { if (got !== want) { __bad++; if (__first.length < 200) __first += ' ' + what; } }
"""
CLOSING = "\nif (__bad) throw new TypeError('TRACE|' + __bad + __first);\n"


# Every code point of a block with a line feed after it, which takes no part in a composition, an order of marks or the context
# of a sigma: one call then answers for the block. The map says what differs from the code point itself.
BLOCKS = """
function __blocks(map, what, call) {
  (function () {
    var seen = 0;
    for (var from = 0; from < 0x110000; from += 4096) {
      var source = '', want = '';
      for (var c = from; c < from + 4096; c += 16) {
        source += String.fromCodePoint(c, 10, c + 1, 10, c + 2, 10, c + 3, 10, c + 4, 10, c + 5, 10, c + 6, 10, c + 7, 10,
            c + 8, 10, c + 9, 10, c + 10, 10, c + 11, 10, c + 12, 10, c + 13, 10, c + 14, 10, c + 15, 10);
      }
      if (!map['b' + from]) want = source;
      else for (var i = 0; i < source.length;) {
        var p = source.codePointAt(i), own = String.fromCodePoint(p), m = map[p];
        want += (m === undefined ? own : m) + '\\n';
        i += own.length + 1;
      }
      var got = call(source);
      if (got !== want) {
        var g = got.split('\\n'), w = want.split('\\n'), k = 0;
        while (g[k] === w[k]) k++;
        __is(0, 1, what + ' block ' + from + ' item ' + k);
      }
      seen += source.length;
    }
    __is(seen, 2 * 0x110000 + 0x100000, 'the number of code points');
  })();
}
"""


def table(rows):
    """The map a program reads: what a code point becomes, and the blocks that hold such a one."""
    blocks = sorted({int(c, 16) // 4096 * 4096 for c in rows})
    return "{%s}" % ",\n".join(["b%d: 1" % b for b in blocks] + ["0x%s: %s" % (c, literal(to)) for c, to in sorted(rows.items())])


def normalization():
    rows, part, listed = [], "", []
    for line in read("NormalizationTest.txt"):
        if line.startswith("@"):
            part = line
        elif line:
            rows.append(line.split(";")[:5])
            if part.startswith("@Part1"):
                listed.append(rows[-1])
    if len(rows) < 19000 or len(listed) < 16000:
        fail("NormalizationTest.txt gave %d rows, %d of them in Part 1" % (len(rows), len(listed)))
    programs = []
    for i in range(0, len(rows), ROWS):
        body = PRELUDE + """
function __row(n, a, b, c, d, e) {
  __is(a.normalize(), b, n + 'C1'); __is(b.normalize('NFC'), b, n + 'C2'); __is(c.normalize('NFC'), b, n + 'C3'); __is(d.normalize('NFC'), d, n + 'C4'); __is(e.normalize('NFC'), d, n + 'C5');
  __is(a.normalize('NFD'), c, n + 'D1'); __is(b.normalize('NFD'), c, n + 'D2'); __is(c.normalize('NFD'), c, n + 'D3'); __is(d.normalize('NFD'), e, n + 'D4'); __is(e.normalize('NFD'), e, n + 'D5');
  __is(a.normalize('NFKC'), d, n + 'KC1'); __is(b.normalize('NFKC'), d, n + 'KC2'); __is(c.normalize('NFKC'), d, n + 'KC3'); __is(d.normalize('NFKC'), d, n + 'KC4'); __is(e.normalize('NFKC'), d, n + 'KC5');
  __is(a.normalize('NFKD'), e, n + 'KD1'); __is(b.normalize('NFKD'), e, n + 'KD2'); __is(c.normalize('NFKD'), e, n + 'KD3'); __is(d.normalize('NFKD'), e, n + 'KD4'); __is(e.normalize('NFKD'), e, n + 'KD5');
}
"""
        body += "".join("__row(%d, %s);\n" % (i + k, ", ".join(map(literal, row))) for k, row in enumerate(rows[i:i + ROWS]))
        programs.append(("rows %d on" % i, body + CLOSING))
    # The code points Part 1 leaves out are themselves in every form; the ones it lists become its columns.
    for form, column in (("NFC", 1), ("NFD", 2), ("NFKC", 3), ("NFKD", 4)):
        changed = {row[0]: row[column] for row in listed}
        programs.append(("every code point in " + form, PRELUDE + BLOCKS + "__blocks(%s, '%s', function (s) { return s.normalize('%s'); });" % (table(changed), form, form) + CLOSING))
    return programs, len(rows)


def case_mapping():
    upper, lower = {}, {}
    for line in read("UnicodeData.txt"):
        fields = line.split(";")
        if len(fields) > 13:
            if fields[12]:
                upper[fields[0]] = fields[12]
            if fields[13]:
                lower[fields[0]] = fields[13]
    special = 0
    for line in read("SpecialCasing.txt"):
        fields = [f.strip() for f in line.split(";")]
        if len(fields) >= 4 and not (len(fields) > 4 and fields[4]):
            special += 1
            lower[fields[0]], upper[fields[0]] = fields[1], fields[3]
    if len(upper) < 1400 or len(lower) < 1400 or special < 100:
        fail("the case files gave %d and %d mappings, %d of them special" % (len(upper), len(lower), special))
    programs = []
    for method, mapped in (("toUpperCase", upper), ("toLowerCase", lower), ("toLocaleUpperCase", upper), ("toLocaleLowerCase", lower)):
        programs.append((method, PRELUDE + BLOCKS + "__blocks(%s, '%s', function (s) { return s.%s(); });" % (table(mapped), method, method) + CLOSING))
    return programs, len(upper) + len(lower)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--driver", required=True)
    parser.add_argument("--keep")
    args = parser.parse_args()
    normal, rows = normalization()
    cased, mappings = case_mapping()
    with tempfile.TemporaryDirectory(prefix="glecma-ucd.") as made:
        scratch = args.keep or made
        os.makedirs(scratch, exist_ok=True)
        pairs = []
        for i, (name, body) in enumerate(normal + cased):
            path = "%s/ucd%d.js" % (scratch, i)
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(body)
            pairs.append((name, path))
        answers = nb.run_ours(args.driver, pairs)
    problems = ["%s: %s %s" % (name, answers[name][0], (answers[name][1] or "")[:300]) for name, _ in pairs if answers[name][0] != "PASS"]
    for p in problems:
        print("check-ucd-strings: " + p, file=sys.stderr)
    if problems:
        fail("%d of %d programs failed" % (len(problems), len(pairs)))
    print("check-ucd-strings: ok (%d normalization rows and every code point in each form, %d case mappings and every code point without one)" % (rows, mappings))


main()
