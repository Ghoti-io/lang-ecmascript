#!/usr/bin/env python3
"""The intrinsics gate.

Fails when

  * the checked-in src/realm/intrinsics.def (the enum of the intrinsics table)
    is not what tools/ecma262/intrinsics.tsv produces;
  * the list's `table` rows are not exactly the rows of the 17th edition's
    tables of well-known intrinsic objects (clause 6.1.7.4 and the additional
    table of B.2.1), or a `named` row's %name% does not occur in the 17th
    edition's text;
  * a row is malformed: a repeated name or identifier, a source outside the
    three, a feature that is not a lowercase word, a row conditioned on a
    feature the build defines that is not a `test` row (a `test` row's feature
    must be one no build defines), a filled_by that is neither M2, M3 nor a
    story of milestone 4;
  * the pending ledger (rows not filled by M2 or M3) is not the count in
    tools/ecma262/intrinsics-pending.txt: the ledger only shrinks, and the
    count is lowered with the row.

Usage: check-intrinsics.py [--root DIR]
"""
import argparse
import glob
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FILLED = {'M2', 'M3'}
M4_STORIES = {'M4 s1', 'M4 s1b'} | {'M4 s%d' % i for i in range(2, 15)}
# A slot a story of milestone 4 has filled says so, and realm creation then populates it.
FILLED |= {'%s done' % story for story in M4_STORIES}
# A slot that stays empty by design: no program can reach the object, so nothing waits for a story.
NEVER = {'never'}


def fail(msg):
    sys.stderr.write('check-intrinsics: %s\n' % msg)
    sys.exit(1)


def spec_names(root):
    edition = None
    for line in open(os.path.join(root, 'tools/ecma262/EDITIONS')):
        f = line.split()
        if len(f) >= 2 and f[1] == '17th':
            edition = f[0]
    if edition is None:
        fail('tools/ecma262/EDITIONS has no 17th edition')
    spec = glob.glob(os.path.join(root, 'third_party/ecma262', edition, 'spec.html'))
    if not spec:
        fail('the 17th edition source is not fetched (make fetch-ecma262); a gate that cannot read what it holds the list against fails')
    s = open(spec[0], encoding='utf-8').read()
    names = []
    for tid in ('table-well-known-intrinsic-objects', 'table-additional-well-known-intrinsic-objects'):
        i = s.find('id="%s"' % tid)
        if i < 0:
            fail('the 17th edition has no table %s' % tid)
        j = s.find('</emu-table>', i)
        for r in re.findall(r'<tr>(.*?)</tr>', s[i:j], re.S):
            tds = re.findall(r'<td>(.*?)</td>', r, re.S)
            if tds:
                names.append(re.sub(r'\s+', ' ', re.sub(r'<[^>]+>', '', tds[0])).strip())
    return names, s


def defined_features(root):
    names = set()
    for line in open(os.path.join(root, 'src/core/features.def')):
        m = re.match(r'\s*GLECMA_FEATURE\(\s*\w+\s*,\s*"([^"]+)"', line)
        if m:
            names.add(m.group(1))
    return names


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=os.path.join(HERE, '..'))
    a = ap.parse_args()
    root = a.root
    r = subprocess.run([sys.executable, os.path.join(root, 'tools/gen-intrinsics.py'), '--root', root, '--check'],
                       capture_output=True, text=True)
    if r.returncode != 0:
        fail((r.stderr or r.stdout).strip())
    rows = []
    for line in open(os.path.join(root, 'tools/ecma262/intrinsics.tsv')):
        line = line.rstrip('\n')
        if line and not line.startswith('#'):
            rows.append(line.split('\t'))
    if not rows:
        fail('the list holds no row, so this gate checks nothing')
    names, s = spec_names(root)
    table = [r[0] for r in rows if r[2] == 'table']
    if sorted(table) != sorted(names):
        missing = sorted(set(names) - set(table))
        extra = sorted(set(table) - set(names))
        fail('the list\'s table rows are not the specification\'s: missing %s, not in the specification %s' % (missing, extra))
    seen_n, seen_i = set(), set()
    features = defined_features(root)
    for name, ident, source, feature, filled in rows:
        if name in seen_n or ident in seen_i:
            fail('%s repeated' % (name if name in seen_n else ident))
        seen_n.add(name)
        seen_i.add(ident)
        if source not in ('table', 'named', 'family', 'test'):
            fail('%s: source %r is not table, named, family or test' % (name, source))
        if not re.fullmatch(r'[A-Z][A-Z0-9_]*', ident):
            fail('%s: identifier %r' % (name, ident))
        if source == 'family' and not (re.fullmatch(r'%\w+Array\.prototype%', name) and name.replace('.prototype', '') in names):
            fail('%s is the prototype of no typed array of the table' % name)
        if source == 'named' and name not in s:
            fail('%s is named by no text of the 17th edition' % name)
        if feature != '-':
            if not re.fullmatch(r'[a-z][a-z0-9-]*', feature):
                fail('%s: feature %r is not a lowercase word' % (name, feature))
            if source == 'test' and feature in features:
                fail('%s: the test row\'s feature %r is defined by the build; no feature may take a test row\'s name' % (name, feature))
            if source != 'test' and feature not in features:
                fail('%s: conditioned on %r, which features.def does not define' % (name, feature))
        elif source == 'test':
            fail('%s: a test row names its feature' % name)
        if filled not in FILLED | NEVER and filled not in M4_STORIES:
            fail('%s: filled_by %r is neither M2, M3, never nor a story of milestone 4' % (name, filled))
    pending = sum(1 for r in rows if r[4] not in FILLED | NEVER)
    want = None
    for line in open(os.path.join(root, 'tools/ecma262/intrinsics-pending.txt')):
        line = line.strip()
        if line and not line.startswith('#'):
            want = int(line)
    if want is None:
        fail('tools/ecma262/intrinsics-pending.txt holds no count')
    if pending != want:
        fail('the pending ledger holds %d rows and tools/ecma262/intrinsics-pending.txt says %d; the ledger only '
             'shrinks, so a row filled lowers both' % (pending, want))
    print('check-intrinsics: %d rows, %d pending, list and enum agree, table rows are the specification\'s' % (len(rows), pending))


if __name__ == '__main__':
    main()
