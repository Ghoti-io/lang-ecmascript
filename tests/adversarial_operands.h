/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 *
 * Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License version 3
 * as published by the Free Software Foundation.
 *
 * Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
 * General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The hostile operands of the adversarial harness and of the call-sequence fuzzer, one source expression each, grouped by
// the class of attack they carry out. A story that brings a new class of value (a detached buffer, a revoked proxy)
// adds it here and every built-in is driven with it.

#ifndef GHOTI_IO_GLECMA_TESTS_ADVERSARIAL_OPERANDS_H
#define GHOTI_IO_GLECMA_TESTS_ADVERSARIAL_OPERANDS_H

// Plain C, so that the fuzz harness (tests/fuzz/fuzz_callseq.c) reads the same list.

static const char * const glecma_adversarial_operands[] = {
  // primitives and their edges
  "undefined", "null", "true", "-0", "NaN", "1.5", "-1", "''", "'abc'", "10n",
  // huge lengths: array-likes whose claimed length is far past what exists
  "4294967295", "({length: 4294967295})", "({length: 9007199254740991, 0: 'a'})", "({length: -1})",
  "({length: NaN})",
  // ordinary and exotic objects
  "({})", "[1, 2, 3]", "[, 2]", "new Error('m')", "new Number(5)", "new String('ab')", "Symbol.iterator",
  // getter and conversion re-entrancy: a conversion that changes the object it is asked about
  "(function () { var a = [1, 2, 3]; a.valueOf = function () { a.push(4); return 1; }; return a; })()",
  "(function () { var o = {length: 2, get 0() { o.length = 0; return 'a'; }, 1: 'b'}; return o; })()",
  "({toString: function () { return {}; }, valueOf: function () { return {}; }})",
  // an array with a hole that its prototype fills by a getter that shortens it, and a species that refuses every element; and
  // a callback, or a comparator, that empties the object it is called for
  "(function () { var a = [3, , 1]; Object.setPrototypeOf(a, {__proto__: Array.prototype, get 1() { a.length = 1; return 2; }});"
  " a.constructor = {[Symbol.species]: function () { return Object.freeze({}); }}; return a; })()",
  "(function (x, i, o) { if (o) { o.length = 0; } return -1; })",
  // a buffer, one that is detached, and one whose conversion takes its bytes away
  "new ArrayBuffer(8)", "(function () { var b = new ArrayBuffer(8, {maxByteLength: 16}); b.transfer(); return b; })()",
  "(function () { var b = new ArrayBuffer(8, {maxByteLength: 16}); b.valueOf = function () { b.resize(0); return 1; }; return b; })()",
  // a shared buffer whose conversion makes it longer
  "(function () { var b = new SharedArrayBuffer(8, {maxByteLength: 16}); b.valueOf = function () { b.grow(16); return 1; }; return b; })()",
  // a typed array, one whose buffer is gone, and one that follows its buffer and is shortened by its own conversion
  "new Float64Array([1, NaN, -0])", "(function () { var a = new Uint8Array([3, 1, 2]); a.buffer.transfer(); return a; })()",
  "(function () { var a = new BigInt64Array(new ArrayBuffer(16, {maxByteLength: 16}));"
  " a.valueOf = function () { a.buffer.resize(8); return 1; }; return a; })()",
  "new DataView(new ArrayBuffer(8), 1)",
  // a Map and a Set, one that a conversion of its own empties, and an iterator past which its Set was emptied
  "new Map([[1, 2], ['a', NaN]])", "(function () { var s = new Set([1, 2, 3]); s.valueOf = function () { s.clear(); return 1; }; return s; })()",
  "(function () { var s = new Set([1, 2]), i = s.values(); i.next(); s.clear(); s.add(3); return i; })()",
  // callback exits: conversions and callbacks that throw
  "({valueOf: function () { throw new Error('v'); }, toString: function () { throw new Error('s'); }})",
  "({get length() { throw new Error('l'); }})",
  "({get then() { throw new Error('t'); }})",
  // recursion: a cycle
  "(function () { var c = [1]; c.push(c); return c; })()",
  // functions, the receiver-sensitive kind
  "(function f(a, b) { return a; })", "(function () { return this; })",
  "(function () { throw new Error('call'); })",
};

#define GLECMA_ADVERSARIAL_OPERANDS (sizeof glecma_adversarial_operands / sizeof glecma_adversarial_operands[0])

#endif  // GHOTI_IO_GLECMA_TESTS_ADVERSARIAL_OPERANDS_H
