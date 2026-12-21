#!/usr/bin/env python3
"""Reads the property tables of src/builtins/builtins.def.

The one parser of that file: `check-builtins.py` and `check-test262.py` both
import it, so what the tables say is read the same way everywhere.

    rows = parse(path)      # a list of Row, in file order
"""
import os
import re
from collections import namedtuple

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
DEF = os.path.join(ROOT, 'src', 'builtins', 'builtins.def')

# kind is 'OBJECT', 'FUNCTION' or 'VALUE'; `f` holds the macro's arguments by name.
Row = namedtuple('Row', 'kind f line')

ARGS = {
    'OBJECT': ['group', 'id', 'made', 'proto'],
    'FUNCTION': ['row', 'group', 'role', 'fkind', 'owner', 'key', 'name', 'length', 'attrs', 'routine', 'slot', 'data',
                 'fast', 'effect_free', 'build_option', 'feature'],
    'VALUE': ['group', 'owner', 'key', 'attrs', 'value', 'build_option', 'feature'],
}


def strip_comments(text):
    out = []
    i = 0
    n = len(text)
    while i < n:
        if text.startswith('/*', i):
            j = text.index('*/', i + 2)
            out.append(re.sub(r'[^\n]', ' ', text[i:j + 2]))
            i = j + 2
        elif text[i] == '"':
            j = i + 1
            while text[j] != '"':
                j += 2 if text[j] == '\\' else 1
            out.append(text[i:j + 1])
            i = j + 1
        else:
            out.append(text[i])
            i += 1
    return ''.join(out)


def split_args(body):
    args, depth, cur, quoted = [], 0, '', False
    i = 0
    while i < len(body):
        ch = body[i]
        if quoted:
            cur += ch
            if ch == '\\':
                i += 1
                cur += body[i]
            elif ch == '"':
                quoted = False
        elif ch == '"':
            quoted = True
            cur += ch
        elif ch == '(':
            depth += 1
            cur += ch
        elif ch == ')':
            depth -= 1
            cur += ch
        elif ch == ',' and depth == 0:
            args.append(cur.strip())
            cur = ''
        else:
            cur += ch
        i += 1
    args.append(cur.strip())
    return args


def parse(path=DEF):
    text = strip_comments(open(path, encoding='utf-8').read())
    rows = []
    for m in re.finditer(r'GLECMA_(OBJECT|FUNCTION|VALUE)\(', text):
        kind = m.group(1)
        i = m.end()
        depth, quoted = 1, False
        j = i
        while depth:
            ch = text[j]
            if quoted:
                if ch == '\\':
                    j += 1
                elif ch == '"':
                    quoted = False
            elif ch == '"':
                quoted = True
            elif ch == '(':
                depth += 1
            elif ch == ')':
                depth -= 1
            j += 1
        args = split_args(text[i:j - 1])
        names = ARGS[kind]
        if len(args) != len(names):
            raise ValueError('%s:%d: %s row has %d fields, expected %d' %
                             (path, text.count('\n', 0, m.start()) + 1, kind, len(args), len(names)))
        rows.append(Row(kind, dict(zip(names, args)), text.count('\n', 0, m.start()) + 1))
    return rows


def unquote(s):
    return s[1:-1] if len(s) >= 2 and s[0] == '"' and s[-1] == '"' else s


def table_members(rows):
    """{owner intrinsic: [key, ...]} in creation order, accessors once; GLOBAL for the global object."""
    out = {}
    for r in rows:
        if r.kind == 'OBJECT':
            out.setdefault(r.f['id'], [])
    for r in rows:
        if r.kind == 'OBJECT':
            continue
        owner = r.f['owner']
        key = unquote(r.f['key'])
        if r.kind == 'VALUE' and r.f['value'].startswith('CREATION_NUMBER'):
            continue
        lst = out.setdefault(owner, [])
        if r.kind == 'FUNCTION' and r.f['role'] == 'SETTER' and lst and lst[-1] == key:
            continue
        lst.append(key)
    return out


if __name__ == '__main__':
    import sys
    for r in parse(sys.argv[1] if len(sys.argv) > 1 else DEF):
        print(r.kind, r.f)
