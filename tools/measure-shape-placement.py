#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
"""Where the prototype lives: in the shape or in the object.

Counts the shapes the engine's transition rules make on generated workloads
under each placement, and the bytes each placement costs. The rules are
those of documentation/design.md ("Objects and shapes"):

  - an add follows or makes the transition for (key, attributes);
  - deleting the last-added property returns to the parent, any other
    delete makes the object a dictionary (its own shape, owned by it);
  - more properties than the property threshold, or a transition fan-out
    past the fan-out threshold, makes the object a dictionary;
  - in the shape: an object made with prototype P starts at P's initial
    shape (the type's root shape with P, one per prototype), and
    SetPrototypeOf is a transition keyed on the prototype;
  - in the object: an object starts at the type's root shape, whatever its
    prototype, and SetPrototypeOf writes the object's field and changes no
    shape.

A shape is counted once, when it is first made; nothing is collected, so a
count is the most shapes the workload holds at once. Dictionary shapes are
counted apart: one per dictionary object under either placement.

  measure-shape-placement.py [--seed N] [--shape-bytes B] [--object-word B]
"""

import argparse
import random

PROPERTY_THRESHOLD = 128
FANOUT_THRESHOLD = 64


class Shape:
    __slots__ = ('keys', 'proto', 'children', 'parent', 'last')

    def __init__(self, keys, proto, parent, last):
        self.keys = keys
        self.proto = proto
        self.parent = parent
        self.last = last
        self.children = {}


class Model:
    """The shape tree of one placement."""

    def __init__(self, in_shape):
        self.in_shape = in_shape
        self.shapes = 0
        self.dictionaries = 0
        self.objects = 0
        self.root = self._make((), None, None, None)
        self.initial = {}  # prototype id -> initial shape (in the shape only)

    def _make(self, keys, proto, parent, last):
        self.shapes += 1
        return Shape(keys, proto, parent, last)

    def _child(self, shape, label, make):
        child = shape.children.get(label)
        if child is None:
            if len(shape.children) >= FANOUT_THRESHOLD:
                return None
            child = make()
            shape.children[label] = child
        return child

    def new(self, proto):
        self.objects += 1
        o = {'shape': None, 'dict': False, 'proto': proto, 'keys': []}
        if self.in_shape and proto is not None:
            s = self.initial.get(proto)
            if s is None:
                s = self._make((), proto, self.root, ('proto', proto))
                self.initial[proto] = s
            o['shape'] = s
        else:
            o['shape'] = self.root
        return o

    def _dictionary(self, o):
        if not o['dict']:
            o['dict'] = True
            o['shape'] = None
            self.dictionaries += 1

    def add(self, o, key):
        if o['dict']:
            if key not in o['keys']:
                o['keys'].append(key)
            return
        s = o['shape']
        if key in s.keys:
            return
        if len(s.keys) + 1 > PROPERTY_THRESHOLD:
            o['keys'] = list(s.keys) + [key]
            self._dictionary(o)
            return
        c = self._child(s, ('add', key), lambda: self._make(s.keys + (key,), s.proto, s, key))
        if c is None:
            o['keys'] = list(s.keys) + [key]
            self._dictionary(o)
            return
        o['shape'] = c

    def delete(self, o, key):
        if o['dict']:
            if key in o['keys']:
                o['keys'].remove(key)
            return
        s = o['shape']
        if key not in s.keys:
            return
        if s.last == key and s.parent is not None:
            o['shape'] = s.parent
            return
        o['keys'] = [k for k in s.keys if k != key]
        self._dictionary(o)

    def set_proto(self, o, proto):
        o['proto'] = proto
        if o['dict'] or not self.in_shape:
            return
        s = o['shape']
        if s.proto == proto:
            return
        c = self._child(s, ('proto', proto), lambda: self._make(s.keys, proto, s, None))
        if c is None:
            o['keys'] = list(s.keys)
            self._dictionary(o)
            return
        o['shape'] = c


def workloads(rng):
    """Each workload is a function of a model; prototypes are named by the
    ids of the objects made to be them."""

    def protos(m, n, methods):
        out = []
        for i in range(n):
            p = m.new('Object.prototype')
            for k in range(methods):
                m.add(p, 'method%d' % k)
            out.append(id(p))
        return out

    def class_instances(m):
        # Classes, each a prototype with methods, and instances that add the
        # constructor's properties in one order.
        rnd = random.Random(rng)
        ps = protos(m, 50, 4)
        orders = [['f%d' % k for k in rnd.sample(range(40), rnd.randint(3, 8))] for _ in ps]
        for i, p in enumerate(ps):
            for _ in range(200):
                o = m.new(p)
                for k in orders[i]:
                    m.add(o, k)

    def literals(m):
        # Object literals of a few dozen key sequences, all of one prototype.
        rnd = random.Random(rng + 1)
        seqs = [['k%d' % k for k in rnd.sample(range(60), rnd.randint(1, 10))] for _ in range(30)]
        for _ in range(10000):
            o = m.new('Object.prototype')
            for k in rnd.choice(seqs):
                m.add(o, k)

    def per_call_prototypes(m):
        # A prototype made per call (a class declared in a factory), with a
        # few instances of the same three properties: the case that
        # multiplies shapes when the prototype is in the shape.
        for _ in range(1000):
            p = protos(m, 1, 2)[0]
            for _ in range(5):
                o = m.new(p)
                for k in ('x', 'y', 'z'):
                    m.add(o, k)

    def object_create(m):
        # Object.create over a pool of shared prototypes.
        rnd = random.Random(rng + 2)
        ps = protos(m, 20, 3)
        for _ in range(5000):
            o = m.new(rnd.choice(ps))
            for k in ('a', 'b', 'c')[:rnd.randint(0, 3)]:
                m.add(o, k)

    def mixins(m):
        # Objects built, then given one of a few prototypes afterwards.
        rnd = random.Random(rng + 3)
        ps = protos(m, 10, 2)
        for _ in range(2000):
            o = m.new('Object.prototype')
            for k in ('p', 'q', 'r', 's'):
                m.add(o, k)
            m.set_proto(o, rnd.choice(ps))

    def dictionaries(m):
        # Objects used as maps: many keys, deletes from the middle.
        rnd = random.Random(rng + 4)
        for _ in range(200):
            o = m.new('Object.prototype')
            keys = ['m%d' % k for k in range(rnd.randint(5, 300))]
            for k in keys:
                m.add(o, k)
            for k in rnd.sample(keys, len(keys) // 3):
                m.delete(o, k)

    def generated(m):
        # The differential's operations at random over eight objects, six
        # keys and three prototypes.
        rnd = random.Random(rng + 5)
        ps = protos(m, 3, 1) + [None]
        objs = [m.new(rnd.choice(ps)) for _ in range(8)]
        for _ in range(20000):
            o = rnd.choice(objs)
            op = rnd.random()
            if op < 0.5:
                m.add(o, rnd.choice('abcdef'))
            elif op < 0.65:
                m.delete(o, rnd.choice('abcdef'))
            elif op < 0.75:
                m.set_proto(o, rnd.choice(ps))
            else:
                objs[rnd.randrange(len(objs))] = m.new(rnd.choice(ps))

    return [('class instances', class_instances), ('object literals', literals),
            ('per-call prototypes', per_call_prototypes), ('Object.create, shared prototypes', object_create),
            ('prototype set after building', mixins), ('objects used as maps', dictionaries),
            ('generated operation sequences', generated)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--seed', type=int, default=20261209)
    ap.add_argument('--shape-bytes', type=int, default=96,
                    help='the heap bytes of one shape (its cell; the property table is shared along a chain)')
    ap.add_argument('--object-word', type=int, default=8, help='the bytes a prototype field adds to every object')
    a = ap.parse_args()
    print('Shapes made under each placement (property threshold %d, fan-out threshold %d, seed %d)'
          % (PROPERTY_THRESHOLD, FANOUT_THRESHOLD, a.seed))
    print('| Workload | Objects | Shapes, in the shape | Shapes, in the object | Ratio | Dictionaries (either) |'
          ' Bytes in the shape less in the object |')
    print('| --- | --- | --- | --- | --- | --- | --- |')
    totals = [0, 0, 0, 0]
    for name, run in workloads(a.seed):
        s, o = Model(True), Model(False)
        run(s)
        run(o)
        assert s.objects == o.objects
        # In the shape: the extra shapes' bytes. In the object: a word per
        # object. Positive means the shape placement costs more.
        delta = (s.shapes - o.shapes) * a.shape_bytes - s.objects * a.object_word
        print('| %s | %d | %d | %d | %.2f | %d / %d | %+d |' % (
            name, s.objects, s.shapes, o.shapes, s.shapes / o.shapes, s.dictionaries, o.dictionaries, delta))
        totals[0] += s.objects
        totals[1] += s.shapes
        totals[2] += o.shapes
        totals[3] += delta
    print('| all | %d | %d | %d | %.2f | | %+d |' % (totals[0], totals[1], totals[2], totals[1] / totals[2],
                                                   totals[3]))


if __name__ == '__main__':
    main()
