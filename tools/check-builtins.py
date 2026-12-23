#!/usr/bin/env python3
"""The property-table gate: the static half of `make check-builtins`.

The tables are src/builtins/builtins.def, one per intrinsic object, one row per
property. This script fails when

  * a function row states nothing of its effects (`effect_free` is neither YES
    nor NO), or a row carries a condition (`build_option` or `feature`): no row
    of this build has one, and the conditions are tested on a table of the
    tests' own;
  * a row repeats an id, a key in its table, or names an intrinsic, a group, a
    unit or a C routine that does not exist; or an accessor's halves are not a
    getter followed by a setter of the same key, named "get x" and "set x";
  * a populated intrinsic (src/realm/intrinsics.def, filled by realm creation)
    has no table, or a table is for an intrinsic the list does not populate;
  * documentation/builtins-catalog.tsv and the tables disagree: a group marked
    `started` or `done` has no table row, a table row names a group that is neither,
    a `pending` group has one, or the directly bound kernels of a group are
    not the DIRECT rows of its tables;
  * with GLECMA_CATALOG_SPEC set to a catalog of built-in groups (a markdown
    table), the groups' ids, clauses and test262 directories there are not
    this copy's.

The other half is testBuiltins, which compares the tables with a fresh realm.

Usage: check-builtins.py [--root DIR]
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import builtins_tables as bt  # noqa: E402

problems = []


def bad(msg):
    problems.append(msg)


def read_catalog(root):
    rows = []
    with open(os.path.join(root, 'documentation', 'builtins-catalog.tsv'), encoding='utf-8') as f:
        header = f.readline().rstrip('\n').split('\t')
        for line in f:
            if line.strip():
                rows.append(dict(zip(header, line.rstrip('\n').split('\t'))))
    return rows


def read_intrinsics(root):
    populated, names = set(), set()
    for m in re.finditer(r'GLECMA_INTRINSIC\((\w+), "([^"]*)", (NULL|"[^"]*"), (NULL|"[^"]*")\)',
                         open(os.path.join(root, 'src', 'realm', 'intrinsics.def'), encoding='utf-8').read()):
        names.add(m.group(1))
        if m.group(3) == 'NULL' and m.group(4) == 'NULL':
            populated.add(m.group(1))
    return populated, names


def check_spec_catalog(path, catalog):
    spec = {}
    inside = False
    for line in open(path, encoding='utf-8'):
        if line.startswith('## In the edition'):
            inside = True
            continue
        if inside and line.startswith('## '):
            break
        if inside and line.startswith('| ') and not line.startswith('| Id') and not line.startswith('| ---'):
            c = [x.strip() for x in line.strip().strip('|').split(' | ')]
            spec[c[0]] = (c[2].replace('`', ''), c[4].replace('`', ''), c[5].replace('`', ''))
    mine = {r['id']: (r['clause'], r['test262'], r['story']) for r in catalog}
    for gid in sorted(set(spec) | set(mine)):
        if gid not in spec:
            bad('catalog group %s is not in %s' % (gid, path))
        elif gid not in mine:
            bad('%s has group %s, which documentation/builtins-catalog.tsv lacks' % (path, gid))
        elif spec[gid] != mine[gid]:
            bad('group %s: clause, test262 directories or story differ from %s: %r against %r' % (gid, path, mine[gid], spec[gid]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=bt.ROOT)
    args = ap.parse_args()
    root = args.root
    rows = bt.parse(os.path.join(root, 'src', 'builtins', 'builtins.def'))
    catalog = read_catalog(root)
    groups = {r['id']: r for r in catalog}
    populated, intrinsic_names = read_intrinsics(root)
    routines = set(re.findall(r'^function (\w+)\(', open(os.path.join(root, 'src/builtins/routines.js'),
                                                        encoding='utf-8').read(), re.M))
    c_source = open(os.path.join(root, 'src/builtins/builtins.c'), encoding='utf-8').read()

    objects = [r for r in rows if r.kind == 'OBJECT']
    tables = {r.f['id'] for r in objects}
    if len(tables) != len(objects):
        bad('an intrinsic has two tables')
    for r in objects:
        if r.f['id'] != 'GLOBAL' and r.f['id'] not in intrinsic_names:
            bad('line %d: table of %s, which is not an intrinsic of src/realm/intrinsics.def' % (r.line, r.f['id']))
        if r.f['made'] not in ('REALM', 'ORDINARY', 'ARRAY', 'STRING', 'FUNCTION'):
            bad('line %d: made by %s' % (r.line, r.f['made']))
        if r.f['proto'] != 'NONE' and r.f['proto'] not in intrinsic_names:
            bad('line %d: prototype %s is not an intrinsic' % (r.line, r.f['proto']))
    for gid in populated:
        if gid not in tables:
            bad('%s is populated by realm creation and has no table' % gid)
    for t in tables - {'GLOBAL'}:
        if t in intrinsic_names and t not in populated:
            bad('%s has a table and the intrinsics list does not populate it' % t)

    seen_rows, seen_keys, kernels = set(), {}, {}
    previous = None
    for r in rows:
        if r.kind == 'OBJECT':
            continue
        f = r.f
        if f['group'] not in groups:
            bad('line %d: group %s is not in documentation/builtins-catalog.tsv' % (r.line, f['group']))
        elif groups[f['group']]['status'] not in ('started', 'done'):
            bad('line %d: group %s has a row and the catalog marks it %s' % (r.line, f['group'], groups[f['group']]['status']))
        owner = f['owner']
        if owner not in tables and owner not in ('HIDDEN',):
            bad('line %d: owner %s has no table' % (r.line, owner))
        if f['build_option'] != 'NULL' or f['feature'] != 'NULL':
            bad('line %d: a condition (build_option %s, feature %s) on a row of this build' % (r.line, f['build_option'], f['feature']))
        key = bt.unquote(f['key'])
        if r.kind == 'FUNCTION':
            if f['row'] in seen_rows:
                bad('line %d: row id %s repeated' % (r.line, f['row']))
            seen_rows.add(f['row'])
            if f['effect_free'] not in ('YES', 'NO'):
                bad('line %d: function row %s states no effect_free (YES or NO)' % (r.line, f['row']))
            if f['fkind'] not in ('UNIT', 'CTOR', 'DIRECT', 'NATIVE', 'KCTOR'):
                bad('line %d: kind %s' % (r.line, f['fkind']))
            if f['role'] not in ('DATA', 'GETTER', 'SETTER'):
                bad('line %d: role %s' % (r.line, f['role']))
            if f['fkind'] in ('UNIT', 'CTOR') and f['routine'] not in routines:
                bad('line %d: unit %s is no function of src/builtins/routines.js' % (r.line, f['routine']))
            defined = re.search(r'GLECMA_Result %s\(' % re.escape(f['routine']), c_source) or re.search(
                r'^DIRECT_BUILTIN\(%s,' % re.escape(re.sub(r'^builtin_kernel_', '', f['routine'])), c_source, re.M)
            if f['fkind'] in ('NATIVE', 'DIRECT', 'KCTOR') and not defined:
                bad('line %d: C routine %s is not defined in src/builtins/builtins.c' % (r.line, f['routine']))
            if f['fkind'] in ('DIRECT', 'KCTOR'):
                kernels.setdefault(f['group'], set()).add(re.sub(r'^builtin_kernel_', '', f['routine']))
                if not f['routine'].startswith('builtin_kernel_'):
                    bad('line %d: DIRECT routine %s is not named builtin_kernel_<id>' % (r.line, f['routine']))
            if f['fast'] != 'NONE':
                if not f['fast'].startswith('fast_') or not (
                        re.search(r'static GLECMA_Result %s\(' % re.escape(f['fast']), c_source) or
                        re.search(r'^  X\(%s, \d\)' % re.escape(f['fast'][len('fast_'):]), c_source, re.M) or
                        # DataView's, two for each X(kind) of a list.
                        (re.match(r'fast_data_view_[gs]et_', f['fast']) and
                         re.search(r'^  X\(%s\)' % re.escape(f['fast'][len('fast_data_view_get_'):]), c_source, re.M))):
                    bad('line %d: fast path %s is not defined in src/builtins/builtins.c' % (r.line, f['fast']))
                if f['fkind'] not in ('UNIT',):
                    bad('line %d: a fast path on a row that is not a UNIT' % r.line)
            if f['role'] != 'DATA':
                # SetFunctionName (clause 10.2.9) gives a symbol's description in brackets.
                named = re.sub(r'^@@(\w+)$', r'[Symbol.\1]', key)
                want = ('get ' if f['role'] == 'GETTER' else 'set ') + named
                if bt.unquote(f['name']) != want:
                    bad('line %d: accessor half %s is named %r, not %r' % (r.line, f['row'], bt.unquote(f['name']), want))
                if f['role'] == 'SETTER' and not (previous and previous.kind == 'FUNCTION' and previous.f['role'] == 'GETTER' and
                                                  previous.f['owner'] == owner and bt.unquote(previous.f['key']) == key):
                    bad('line %d: setter %s does not follow its getter' % (r.line, f['row']))
        elif f['value'].startswith('INTRINSIC('):
            if f['value'][10:-1] not in intrinsic_names:
                bad('line %d: value intrinsic %s' % (r.line, f['value']))
        if owner != 'HIDDEN':
            slot = (owner, key, r.kind == 'FUNCTION' and f['role'] == 'SETTER')
            half_free = (owner, key, False)
            if slot in seen_keys or (slot[2] is False and half_free in seen_keys):
                bad('line %d: %s repeats key %s' % (r.line, owner, key))
            seen_keys[slot] = r.line
        previous = r
    for gid, row in groups.items():
        listed = {r.f['group'] for r in rows if r.kind != 'OBJECT'} | {r.f['group'] for r in objects}
        # A group that is an object type and no property (its test262 column says it has none of its own) has no row.
        if row['status'] in ('started', 'done') and gid not in listed and not row['test262'].startswith('none'):
            bad('group %s is marked started and has no table row' % gid)
        want = set(filter(None, row['kernels'].split(',')))
        if want != kernels.get(gid, set()):
            bad('group %s: directly bound kernels %s in the catalog, %s in the tables' % (gid, sorted(want), sorted(kernels.get(gid, set()))))
        if row['status'] not in ('started', 'done', 'pending'):
            bad('group %s has status %s' % (gid, row['status']))
    spec = os.environ.get('GLECMA_CATALOG_SPEC')
    if spec:
        check_spec_catalog(spec, catalog)
    if problems:
        for p in problems:
            sys.stderr.write('check-builtins: %s\n' % p)
        return 1
    print('check-builtins: ok (%d tables, %d function rows, %d groups started)' %
          (len(objects), len(seen_rows), sum(1 for g in catalog if g['status'] != 'pending')))
    return 0


if __name__ == '__main__':
    sys.exit(main())
