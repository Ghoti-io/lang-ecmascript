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
"""The kernel gate (the static half; `make check-kernels` also runs the runtime rows of testKernels).

Fails when

  * a kernel polls under no entry: a call of a poll function (glecma_kernel_work, glecma_charge_and_poll, or a
    string operation handed a poll) sits in a function that is not an entry named in src/interp/kernels.def, or in
    one of the few infrastructure functions that define the poll;
  * an entry has no row: a function in src/interp/kernel*.c that answers a GLECMA_KernelStatus and is not named in
    kernels.def;
  * a row has no entry, or its entry is not defined;
  * a row has no gate row in tests/data-kernels.tsv, or a gate row names no kernel;
  * a POLLED or INCREMENTAL entry never reports work (it names none of the poll functions), or a BOUNDED entry does;
  * the figures in src/interp/kernel.h (the poll interval and the work units per fuel) differ from the ones
    documentation/design.md fixes in its "The poll interval and the fuel per work unit" section.

Usage: check-kernels.py [--root DIR]
"""
import argparse
import os
import re
import sys

POLLS = ('glecma_kernel_work(', 'glecma_charge_and_poll(', '_polled(')
# The functions that are the poll itself, not kernels.
INFRA = {'glecma_kernel_work', 'glecma_charge_and_poll', 'charge_and_poll', 'string_work',
         # The unpolled wrappers of the polled operations pass no poll.
         'glecma_string_concat', 'glecma_string_equal', 'glecma_string_compare', 'glecma_string_equal_polled',
         'glecma_string_substring', 'glecma_object_own_keys', 'glecma_indexed_own_property_keys'}
# Bodies several entries share, by file: each polls, and only the entries of that file call it. An entry that calls one
# reports its work through it.
SHARED = {'kernel_array.c': {'array_work', 'seek', 'run_of', 'put'},
          'str.c': {'copy_polled', 'concat_shared'}, 'table.c': {'settle', 'glecma_map_table_find'}, 'kernel_global.c': {'transform', 'transform_work'}, 'kernel_bigint.c': {'incremental'},
          'kernel_object.c': {'element_work'}, 'kernel_buffer.c': {'buffer_work', 'copy_bytes', 'conversion_run'}, 'kernel_typedarray.c': {'sort_put_back', 'sort_bytes', 'sort_passes'}, 'kernel_number.c': {'report_units'}, 'kernel_unicode.c': {'incremental'}, 'kernel_codec.c': {'incremental'}, 'kernel_atomics.c': {'incremental'},
          'kernel_collection.c': {'collection_work', 'keyed', 'weak_keyed', 'iterator_next'}, 'kernel_weak.c': {'weak_work', 'on_registry'},
          'kernel_json.c': {'json_work', 'incremental'}, 'reader.c': {'key_step', 'one_step', 'glecma_json_read'},
          'kernel_regexp.c': {'compile_poll', 'compile_program', 'escape_source', 'incremental', 'substring_work', 'match_increment', 'escape_string',
                             'result_group', 'search_step', 'match_all_increment', 'list_put_part', 'all_take', 'all_end'},
          'kernel_string.c': {'string_work', 'put', 'put_repeated', 'find_lone', 'search_work', 'search_next', 'split_append'}}
UNITS = {'ELEMENTS', 'STRING_CODE_UNITS', 'BYTES', 'BITS', 'SOURCE_CODE_UNITS', 'NONE'}
CLASSES = {'BOUNDED', 'POLLED', 'INCREMENTAL'}


def fail(msg):
    sys.stderr.write('check-kernels: %s\n' % msg)
    sys.exit(1)


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def functions(text):
    """(name, body) of every top-level function: a line starting at column 0 that ends in `{` (the signature may
    run over lines), up to the `}` at column 0."""
    out = []
    lines = text.split('\n')
    i = 0
    while i < len(lines):
        line = lines[i]
        if line and not line[0].isspace() and line[0] not in '#}/*' and '(' in line and not line.rstrip().endswith(';'):
            j = i
            while j < len(lines) and not lines[j].rstrip().endswith('{') and not lines[j].rstrip().endswith(';'):
                j += 1
            if j < len(lines) and lines[j].rstrip().endswith('{'):
                sig = ' '.join(lines[i:j + 1])
                m = re.search(r'(\w+)\s*\(', sig)
                k = j + 1
                while k < len(lines) and lines[k] != '}':
                    k += 1
                if m:
                    out.append((m.group(1), '\n'.join(lines[i:k + 1]), sig))
                i = k
        i += 1
    return out


def read_rows(root):
    text = open(os.path.join(root, 'src/interp/kernels.def')).read()
    text = strip_comments(text)
    rows = []
    for m in re.finditer(r'GLECMA_KERNEL\(([^;]*?)\)\s*(?=\n|$)', text):
        f = [x.strip() for x in m.group(1).split(',')]
        # The effects column holds `A | B`, so split on the first seven commas only.
        if len(f) < 8:
            fail('a row of kernels.def has %d columns, not 8: %s' % (len(f), m.group(0)))
        rows.append({'id': f[0], 'entry': f[1], 'class': f[2], 'unit': f[3], 'arity': f[4]})
        if f[2] not in CLASSES:
            fail('kernel %s has the class %s, not one of %s' % (f[0], f[2], sorted(CLASSES)))
        if f[3] not in UNITS:
            fail('kernel %s has the work unit %s, not one of %s' % (f[0], f[3], sorted(UNITS)))
    if not rows:
        fail('src/interp/kernels.def has no rows; a gate that reads nothing proves nothing')
    ids = [r['id'] for r in rows]
    if len(set(ids)) != len(ids):
        fail('a kernel id is repeated in kernels.def')
    return rows


def read_gate_rows(root):
    ids = []
    for line in open(os.path.join(root, 'tests/data-kernels.tsv')):
        line = line.rstrip('\n')
        if not line or line.startswith('#') or line.startswith('id\t'):
            continue
        ids.append(line.split('\t')[0])
    return ids


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
    root = ap.parse_args().root
    rows = read_rows(root)
    entries = {r['entry']: r for r in rows}

    # The gate rows.
    gate = read_gate_rows(root)
    for r in rows:
        if r['id'] not in gate:
            fail('kernel %s has no row in tests/data-kernels.tsv' % r['id'])
    for g in gate:
        if g not in [r['id'] for r in rows]:
            fail('tests/data-kernels.tsv has a row for %s, which is no kernel' % g)

    # The entries, in the kernel files.
    kdir = os.path.join(root, 'src/interp')
    defined = {}
    for name in sorted(os.listdir(kdir)):
        if name.startswith('kernel') and name.endswith('.c'):
            text = strip_comments(open(os.path.join(kdir, name)).read())
            for fn, body, sig in functions(text):
                defined[fn] = (name, body, sig)
    for r in rows:
        if r['entry'] not in defined:
            fail('kernel %s names the entry %s, which no src/interp/kernel*.c defines' % (r['id'], r['entry']))
    for fn, (name, body, sig) in defined.items():
        if 'GLECMA_KernelStatus' in sig.split(fn)[0] and not sig.startswith('static') and fn not in entries:
            fail('%s in %s answers a kernel status and has no row in kernels.def' % (fn, name))

    # Every call of a poll sits under an entry.
    count = 0
    for dirpath, _, files in os.walk(os.path.join(root, 'src')):
        for name in sorted(files):
            if not name.endswith('.c'):
                continue
            path = os.path.join(dirpath, name)
            text = strip_comments(open(path).read())
            for fn, body, sig in functions(text):
                for poll in POLLS:
                    calls = body.count(poll)
                    if poll == '_polled(':
                        calls = len(re.findall(r'glecma_\w+_polled\(', body))
                        if fn.endswith('_polled'):
                            continue  # a polled operation passing its own poll along
                    if calls == 0 or fn in INFRA or fn in SHARED.get(name, ()):
                        continue
                    if fn == 'glecma_kernel_work' or name == 'interp.c' and poll == 'glecma_charge_and_poll(':
                        continue  # the poll and the interpreter's own wrapper of it
                    count += 1
                    if fn not in entries:
                        fail('%s in %s polls (%s) and is no entry named in kernels.def: a kernel polls under an entry only'
                             % (fn, os.path.relpath(path, root), poll.rstrip('(')))
    if count == 0:
        fail('no poll call was found under any entry; the scan saw nothing')

    # What an entry says it is.
    for r in rows:
        body = defined[r['entry']][1]
        reports = any(p in body for p in ('glecma_kernel_work(', 'glecma_charge_and_poll(')) or \
            re.search(r'glecma_\w+_polled\(', body) is not None or \
            any(re.search(r'\b%s\b' % f, body) for f in SHARED.get(defined[r['entry']][0], ()))
        if r['class'] in ('POLLED', 'INCREMENTAL') and not reports:
            fail('kernel %s is %s and its entry %s never reports work to the poll' % (r['id'], r['class'], r['entry']))
        # The body that makes one bounded increment and reports it is what makes a kernel incremental.
        if (r['class'] == 'INCREMENTAL') != (re.search(r'\breturn incremental\(call,', body) is not None):
            fail('kernel %s is %s and its entry %s %s the incremental body'
                 % (r['id'], r['class'], r['entry'], 'does not return' if r['class'] == 'INCREMENTAL' else 'returns'))
        if r['class'] == 'BOUNDED' and reports:
            fail('kernel %s is BOUNDED and its entry %s polls' % (r['id'], r['entry']))

    # The figures.
    header = open(os.path.join(root, 'src/interp/kernel.h')).read()
    interval = int(re.search(r'#define GLECMA_KERNEL_POLL_INTERVAL (\d+)u', header).group(1))
    per_fuel = int(re.search(r'#define GLECMA_KERNEL_UNITS_PER_FUEL (\d+)u', header).group(1))
    design = open(os.path.join(root, 'documentation/design.md')).read()
    m = re.search(r'poll interval of (\d+) work units and (\d+) work units per fuel', design)
    if not m:
        fail('documentation/design.md does not state "poll interval of N work units and M work units per fuel"')
    if (int(m.group(1)), int(m.group(2))) != (interval, per_fuel):
        fail('kernel.h has %d work units per poll and %d per fuel; design.md fixes %s and %s'
             % (interval, per_fuel, m.group(1), m.group(2)))
    bound = int(re.search(r'#define GLECMA_KERNEL_INCREMENT_BOUND (\d+)u', header).group(1))
    m = re.search(r'at most (\d+) bits a call', design)
    if not m or int(m.group(1)) != bound:
        fail('kernel.h bounds an increment at %d bits, and documentation/design.md does not say "at most %d bits a call"'
             % (bound, bound))
    asked, bound = (int(re.search(r'#define %s (\d+)u' % name, header).group(1))
                    for name in ('GLECMA_KERNEL_INCREMENT_UNITS', 'GLECMA_KERNEL_INCREMENT_UNITS_BOUND'))
    m = re.search(r'One call asks\s+for (\d+) code units and does at most (\d+) code units a call', design)
    if not m or (int(m.group(1)), int(m.group(2))) != (asked, bound):
        fail('kernel.h asks for %d code units and bounds an increment at %d, and documentation/design.md does not say so' % (asked, bound))
    sys.stdout.write('check-kernels: %d kernels, %d poll sites under entries, interval %d, %d work units per fuel\n'
                     % (len(rows), count, interval, per_fuel))


main()
