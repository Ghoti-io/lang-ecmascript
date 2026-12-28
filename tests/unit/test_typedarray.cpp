/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// The typed arrays in script (clause 23.2): the twelve constructors in each of their forms, `from` and `of`, the getters, what
// the rest of the language sees of an element, the conversion of elements from one type to another within one buffer against
// a model, and every refusal.

#include "../machine_copies.h"

#include "buffer/block.h"
#include "buffer/convert.h"
#include "interp/kernel.h"
#include "object/buffer_object.h"
#include "object/view_object.h"

#include <cstring>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

// all: the twelve. buf(n, max): a buffer. s(a): the constructor's name and the elements. v: a value whose conversion logs, and
// may do something. kill(b): detaches b. log: what was done, before the answer.
const char * const kPrelude =
    "var log = ''; var TA = Object.getPrototypeOf(Int8Array), TP = TA.prototype;"
    " var all = [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array, BigInt64Array, BigUint64Array, Float16Array, Float32Array, Float64Array];"
    " function buf(n, max) { return max === undefined ? new ArrayBuffer(n) : new ArrayBuffer(n, {maxByteLength: max}); }"
    " function s(a) { var r = []; for (var i = 0; i < a.length; i++) r.push(Object.is(a[i], -0) ? '-0' : String(a[i])); return a[Symbol.toStringTag] + '[' + r.join() + ']'; }"
    " function v(name, value, f) { return {valueOf: function () { log += name + ' '; if (f) f(); return value; }}; }"
    " function kill(b) { b.transfer(); }"
    " function like(f, n) { return new Proxy({length: n}, {get: function (t, k) { log += String(k) + ' '; return k in t ? t[k] : f(k); }, has: function (t, k) { log += 'has '; return true; }}); }"
    " function spy(C) { return new Proxy(C, {get: function (t, k) { log += String(k) + ' '; return t[k]; }}); } 0;";

template <size_t N>
void check(const Case (&cases)[N]) {
  for (bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, kPrelude);
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("log = ''; var __r; try { __r = String((") + c.source + ")); } catch (e) { __r = e.name || e; } log + __r;"), c.value)
          << c.source << (general ? " (general)" : "");
    }
  }
}

}  // namespace

TEST(TypedArray, TheObjects) {
  const Case cases[] = {
      {"all.map(function (C) { return C.name + C.length + C.BYTES_PER_ELEMENT + C.prototype.BYTES_PER_ELEMENT; }).join()",
          "Int8Array311,Uint8Array311,Uint8ClampedArray311,Int16Array322,Uint16Array322,Int32Array344,Uint32Array344,BigInt64Array388,BigUint64Array388,Float16Array322,Float32Array344,Float64Array388"},
      {"all.every(function (C) { return Object.getPrototypeOf(C) === TA && Object.getPrototypeOf(C.prototype) === TP && C.prototype.constructor === C && Reflect.ownKeys(C).join() === 'length,name,prototype,BYTES_PER_ELEMENT' + (C === Uint8Array ? ',fromBase64,fromHex' : '') && Reflect.ownKeys(C.prototype).join() === 'constructor,BYTES_PER_ELEMENT' + (C === Uint8Array ? ',toBase64,setFromBase64,toHex,setFromHex' : ''); })", "true"},
      {"TA.name + TA.length + (TP.constructor === TA) + (TA[Symbol.species] === TA) + (TP.toString === Array.prototype.toString) + (Object.getPrototypeOf(TA) === Function.prototype)", "TypedArray0truetruetruetrue"},
      {"new TA()", "TypeError"}, {"TA()", "TypeError"}, {"Reflect.construct(TA, [], Int8Array)", "TypeError"}, {"new (class extends TA {})", "TypeError"},
      {"all.map(function (C) { try { return C(1); } catch (e) { return e.name; } }).join('') === 'TypeError'.repeat(12)", "true"},
      {"all.map(function (C) { return new C(2)[Symbol.toStringTag]; }).join()", "Int8Array,Uint8Array,Uint8ClampedArray,Int16Array,Uint16Array,Int32Array,Uint32Array,BigInt64Array,BigUint64Array,Float16Array,Float32Array,Float64Array"},
      // The getters: any other receiver is refused, except by @@toStringTag.
      {"['buffer', 'byteLength', 'byteOffset', 'length', Symbol.toStringTag].map(function (k) { var g = Object.getOwnPropertyDescriptor(TP, k).get; return [TP, {}, 1, undefined, [], buf(1)].map(function (o) { try { return String(g.call(o)); } catch (e) { return e.name[0]; } }).join(''); }).join()",
          "TTTTTT,TTTTTT,TTTTTT,TTTTTT,undefinedundefinedundefinedundefinedundefinedundefined"},
      {"(function () { var b = buf(16), a = new Int16Array(b, 4, 3); return [a.buffer === b, a.byteLength, a.byteOffset, a.length].join(); })()", "true,6,4,3"},
      {"(function () { var b = buf(8, 16), a = new Int16Array(b, 2), f = new Int16Array(b, 2, 2), r = ''; [8, 5, 1, 16, 0].forEach(function (n) { b.resize(n); r += [a.byteLength, a.byteOffset, a.length, f.byteLength, f.byteOffset, f.length].join() + ' '; }); return r; })()",
          "6,2,3,4,2,2 2,2,1,0,0,0 0,0,0,0,0,0 14,2,7,4,2,2 0,0,0,0,0,0 "},
      {"(function () { var a = new Int8Array(4), b = a.buffer; kill(b); return [a.byteLength, a.byteOffset, a.length, a.buffer === b, a[0]].join(); })()", "0,0,0,true,"},
      {"Object.prototype.toString.call(new Float32Array(1)) + new Uint8Array([1, 2]).toString.name", "[object Float32Array]toString"},
      {"ArrayBuffer.isView(new Int8Array(1)) + '' + Array.isArray(new Int8Array(1))", "truefalse"},
  };
  check(cases);
}

TEST(TypedArray, FromALength) {
  const Case cases[] = {
      {"s(new Int8Array()) + s(new Int8Array(2)) + s(new Int8Array('2')) + s(new Int8Array(1.9)) + s(new Int8Array(-0.9)) + s(new Int8Array(NaN)) + s(new Int8Array(null)) + s(new Int8Array(true))", "Int8Array[]Int8Array[0,0]Int8Array[0,0]Int8Array[0]Int8Array[]Int8Array[]Int8Array[]Int8Array[0]"},
      {"s(new BigInt64Array(2)) + s(new Float64Array(1))", "BigInt64Array[0,0]Float64Array[0]"}, {"new Int8Array(-1)", "RangeError"}, {"new Int8Array(Symbol())", "TypeError"}, {"new Int8Array(1n)", "TypeError"},
      {"all.map(function (C) { try { new C(2 ** 53 - 1); } catch (e) { return e.name[0]; } }).join('')", "RRRRRRRRRRRR"}, {"new Int8Array(2 ** 53)", "RangeError"}, {"new Float64Array(2 ** 50)", "RangeError"},
      // The length first, then the prototype, then the bytes.
      {"Reflect.construct(Int8Array, [-1], spy(function () {}))", "RangeError"}, {"Reflect.construct(Int8Array, [2 ** 52], spy(function () {}))", "prototype RangeError"},
      {"Object.getPrototypeOf(Reflect.construct(Int8Array, [1], Object)) === Object.prototype", "true"}, {"s(new (class A extends Uint8Array { get two() { return 2; } })(3)) + new (class A extends Uint8Array { get two() { return this.length; } })(3).two", "Uint8Array[0,0,0]3"},
      {"(function () { function F() {} F.prototype = 1; return Object.getPrototypeOf(Reflect.construct(Int8Array, [1], F)) === Int8Array.prototype; })()", "true"},
  };
  check(cases);
}

TEST(TypedArray, FromATypedArray) {
  const Case cases[] = {
      {"(function () { var a = new Float64Array([1.5, -1, 300, NaN, -0, 2 ** 31, 1 / 0]); return [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array, Float32Array, Float64Array].map(function (C) { return s(new C(a)); }).join(); })()",
          "Int8Array[1,-1,44,0,0,0,0],Uint8Array[1,255,44,0,0,0,0],Uint8ClampedArray[2,0,255,0,0,255,255],Int16Array[1,-1,300,0,0,0,0],Uint16Array[1,65535,300,0,0,0,0],Int32Array[1,-1,300,0,0,-2147483648,0],"
          "Uint32Array[1,4294967295,300,0,0,2147483648,0],Float32Array[1.5,-1,300,NaN,-0,2147483648,Infinity],Float64Array[1.5,-1,300,NaN,-0,2147483648,Infinity]"},
      {"s(new BigUint64Array(new BigInt64Array([-1n, 5n]))) + s(new BigInt64Array(new BigUint64Array([2n ** 64n - 1n])))", "BigUint64Array[18446744073709551615,5]BigInt64Array[-1]"},
      {"new BigInt64Array(new Int8Array(1))", "TypeError"}, {"new Int8Array(new BigInt64Array(1))", "TypeError"}, {"new BigInt64Array(new Int8Array(0))", "TypeError"},
      {"(function () { var a = new Int16Array(buf(8, 16), 2); a[2] = 7; var c = new Int16Array(a); return s(c) + c.byteOffset + c.buffer.resizable + (c.buffer !== a.buffer); })()", "Int16Array[0,0,7]0falsetrue"},
      {"(function () { var a = new Int8Array(3); kill(a.buffer); new Int8Array(a); })()", "TypeError"}, {"(function () { var b = buf(8, 8), a = new Int8Array(b, 4); b.resize(3); new Int8Array(a); })()", "TypeError"},
      // Neither the source's prototype, nor its species, nor its iterator is asked for anything; the new object's prototype is.
      {"(function () { var a = new Int8Array([1, 2]); Object.setPrototypeOf(a, null); var c = new Int8Array(a); return c.length + '' + c[1]; })()", "22"},
      {"(function () { var a = new Int8Array([1, 2]); a[Symbol.iterator] = a.constructor = 5; return s(new Int8Array(a)); })()", "Int8Array[1,2]"},
      {"Reflect.construct(Int8Array, [new Int8Array(2)], spy(function () {})).length", "prototype undefined"},
      {"(function () { var a = new Int8Array(2); Reflect.construct(Int8Array, [a], new Proxy(function () {}, {get: function () { kill(a.buffer); }})); })()", "TypeError"},
  };
  check(cases);
}

TEST(TypedArray, FromABuffer) {
  const Case cases[] = {
      {"(function () { var b = buf(8); return [new Int8Array(b), new Int16Array(b, 2), new Int16Array(b, 2, 1), new Int16Array(b, 8), new Float64Array(b, 0), new Int32Array(b, 4, 0), new Int16Array(b, undefined, undefined), new Int16Array(b, null, null)].map(function (a) { return a.byteOffset + '+' + a.length; }).join(); })()",
          "0+8,2+3,2+1,8+0,0+1,4+0,0+4,0+0"},
      {"new Int16Array(buf(8), 1)", "RangeError"}, {"new Int16Array(buf(7))", "RangeError"}, {"new Int16Array(buf(7), 0, 3).length", "3"}, {"new Int16Array(buf(7), 6)", "RangeError"}, {"new Int16Array(buf(8), 10)", "RangeError"}, {"new Int16Array(buf(8), 2, 4)", "RangeError"},
      {"new Int16Array(buf(8), -2)", "RangeError"}, {"new Int16Array(buf(8), 0, -1)", "RangeError"}, {"new Float64Array(buf(8), 8, 2 ** 53 - 1)", "RangeError"}, {"new Float64Array(buf(8), 2 ** 53 - 8)", "RangeError"},
      // Of a buffer that can be resized: without a length the view follows it, and a last element in part is no error.
      {"(function () { var b = buf(7, 16), a = new Int16Array(b), f = new Int16Array(b, 0, 2), r = [a.length, f.length]; b.resize(16); return r.concat(a.length, f.length).join(); })()", "3,2,8,2"},
      {"new Int16Array(buf(8, 16), 8).length + '' + new Int16Array(buf(7, 16), 6).length", "00"}, {"new Int16Array(buf(8, 16), 10)", "RangeError"}, {"new Int16Array(buf(8, 16), 2, 4)", "RangeError"},
      // The prototype, the offset, the length, the buffer's state.
      {"Reflect.construct(Int16Array, [buf(8), v('offset', 1), v('length', 1)], spy(function () {}))", "prototype offset RangeError"}, {"Reflect.construct(Int16Array, [buf(8), v('offset', 2), v('length', 9)], spy(function () {}))", "prototype offset length RangeError"},
      {"(function () { var b = buf(8); new Int16Array(b, v('offset', 2, function () { kill(b); }), v('length', 1)); })()", "offset length TypeError"}, {"(function () { var b = buf(8); kill(b); new Int16Array(b, v('offset', 1)); })()", "offset RangeError"},
      {"(function () { var b = buf(8); kill(b); new Int16Array(b, v('offset', 100), v('length', -1)); })()", "offset length RangeError"}, {"(function () { var b = buf(8); kill(b); new Int16Array(b); })()", "TypeError"},
      {"(function () { var b = buf(8, 16); return new Int16Array(b, 2, v('length', 6, function () { b.resize(16); })).length; })()", "length 6"}, {"(function () { var b = buf(8, 16); new Int16Array(b, v('offset', 6, function () { b.resize(4); })); })()", "offset RangeError"},
      {"(function () { var b = buf(4), a = new Uint8Array(b), w = new Uint32Array(b); w[0] = 0x01020304; return a[0] + a[3]; })()", "5"},
  };
  check(cases);
}

TEST(TypedArray, FromAnyOtherObject) {
  const Case cases[] = {
      {"s(new Uint8Array([1, '2', true, null, undefined, 3.7, -1, 256, {valueOf: function () { return 9; }}]))", "Uint8Array[1,2,1,0,0,3,255,0,9]"}, {"s(new Uint8Array([1, , 3])) + s(new Float32Array([1, , 3]))", "Uint8Array[1,0,3]Float32Array[1,NaN,3]"},
      {"s(new BigInt64Array([1n, true, '7'])) + s(new BigUint64Array([-1n]))", "BigInt64Array[1,1,7]BigUint64Array[18446744073709551615]"}, {"new BigInt64Array([1])", "TypeError"}, {"new Int8Array([1n])", "TypeError"}, {"new Int8Array([Symbol()])", "TypeError"}, {"new BigInt64Array(['x'])", "SyntaxError"},
      {"s(new Int8Array({length: 2, 0: 5, 1: 6, 2: 7})) + s(new Int8Array({})) + s(new Int8Array({length: -5})) + s(new Int8Array(function (a, b) {}))", "Int8Array[5,6]Int8Array[]Int8Array[]Int8Array[0,0]"}, {"new Int8Array({length: 2 ** 53})", "RangeError"}, {"new Int8Array({length: 1 / 0})", "RangeError"},
      {"s(new Int8Array([4, 5, 4].values())) + s(new Int8Array((function* () { yield 1; yield 2; })())) + s(new Int8Array(Object('12')))", "Int8Array[4,5,4]Int8Array[1,2]Int8Array[1,2]"},
      // An iterable is read to its end first; an array-like element by element, each converted before the next is read.
      {"(function () { var a = [v('a', 1), v('b', 2)]; a[Symbol.iterator] = function* () { log += 'start '; yield a[0]; log += 'mid '; yield a[1]; log += 'end '; }; return s(new Int8Array(a)); })()", "start mid end a b Int8Array[1,2]"},
      {"s(new Int8Array(like(function (k) { return typeof k === 'symbol' ? undefined : v('v' + k, 3); }, 2)))", "Symbol(Symbol.iterator) length 0 v0 1 v1 Int8Array[3,3]"},
      {"new Int8Array({[Symbol.iterator]: 1})", "TypeError"}, {"s(new Int8Array({[Symbol.iterator]: null, length: 1, 0: 8}))", "Int8Array[8]"}, {"new Int8Array({[Symbol.iterator]: function () { return 1; }})", "TypeError"},
      {"new Int8Array({[Symbol.iterator]: function () { return {next: function () { return 1; }}; }})", "TypeError"}, {"new Int8Array({[Symbol.iterator]: function () { return {next: function () { throw 'thrown'; }, return: function () { log += 'closed '; }}; }})", "thrown"},
      {"new Int8Array({[Symbol.iterator]: function () { return {next: function () { return {value: Symbol(), done: this.n++ > 1}; }, n: 0, return: function () { log += 'closed '; }}; }})", "TypeError"},
      {"(function () { var next = Object.getPrototypeOf([][Symbol.iterator]()).next, p = Object.getPrototypeOf([][Symbol.iterator]()), n = 0; p.next = function () { n++; return next.call(this); }; try { new Int8Array([1, 2]); } finally { p.next = next; } return n; })()", "3"},
      {"Reflect.construct(Int8Array, [like(function () {}, -1)], spy(function () {})) instanceof Int8Array", "prototype Symbol(Symbol.iterator) length false"},
  };
  check(cases);
}

TEST(TypedArray, FromAndOf) {
  const Case cases[] = {
      {"s(Int8Array.of(1, 2, 300)) + s(Int8Array.of()) + s(BigInt64Array.of(1n)) + s(Float16Array.of(1.1))", "Int8Array[1,2,44]Int8Array[]BigInt64Array[1]Float16Array[1.099609375]"}, {"s(Int8Array.from([1, 2])) + s(Int8Array.from({length: 2, 1: 4})) + s(Int8Array.from('123')) + s(Int8Array.from(5))", "Int8Array[1,2]Int8Array[0,4]Int8Array[1,2,3]Int8Array[]"},
      {"s(Int8Array.from([1, 2, 3], function (x, i) { return x * 10 + i + this.k; }, {k: 5}))", "Int8Array[15,26,37]"}, {"Int8Array.from([1], function () { 'use strict'; log += this; return arguments.length; })[0]", "undefined2"},
      {"TA.from([])", "TypeError"}, {"TA.of(1)", "TypeError"}, {"TA.from.call({}, [])", "TypeError"}, {"TA.of.call(function () {}.bind.prototype, 1)", "TypeError"}, {"Int8Array.from([1], 5)", "TypeError"}, {"Int8Array.from([1], null)", "TypeError"}, {"Int8Array.from(null)", "TypeError"}, {"Int8Array.from()", "TypeError"},
      {"TA.of.call(Array, 1)", "TypeError"}, {"TA.from.call(Array, [])", "TypeError"}, {"TA.from.call(ArrayBuffer, [])", "TypeError"}, {"TA.of.call(function () { return new Int8Array(1); }, 1, 2)", "TypeError"}, {"s(TA.of.call(function (n) { log += arguments.length + ':' + n + ' '; return new Int8Array(3); }, 1, 2))", "1:2 Int8Array[1,2,0]"},
      {"TA.of.call(function () { var a = new Int8Array(2); kill(a.buffer); return a; })", "TypeError"}, {"s(TA.of.call(BigInt64Array, 5n))", "BigInt64Array[5]"}, {"BigInt64Array.of(5)", "TypeError"},
      // An iterable is read to its end, then the constructor runs, then each is mapped and stored; an array-like is read as it goes.
      {"s(TA.from.call(function (n) { log += 'new' + n + ' '; return new Int8Array(n); }, (function* () { log += 'a '; yield 1; log += 'b '; yield 2; log += 'c '; })(), function (x) { log += 'map' + x + ' '; return v('set' + x, x); }))", "a b c new2 map1 set1 map2 set2 Int8Array[1,2]"},
      {"s(TA.from.call(function (n) { log += 'new' + n + ' '; return new Int8Array(n); }, like(function (k) { return typeof k === 'symbol' ? undefined : +k + 1; }, 2), function (x) { log += 'map' + x + ' '; return x; }))", "Symbol(Symbol.iterator) length new2 0 map1 1 map2 Int8Array[1,2]"},
      {"(function () { var a = {length: 3, 0: 1, 1: 2, 2: 3}; return s(Int8Array.from(a, function (x, i) { a[i + 1] = 9; return x; })); })()", "Int8Array[1,9,9]"}, {"(function () { var a = [1, 2, 3]; return s(Int8Array.from(a, function (x, i) { a[i + 1] = 9; return x; })); })()", "Int8Array[1,2,3]"},
      // A target that shrinks or goes away on the way: what does not fit is passed over.
      {"(function () { var b = buf(4, 8), t = new Int8Array(b); return s(TA.from.call(function () { return t; }, [1, 2, 3, 4], function (x) { if (x === 2) b.resize(1); if (x === 4) b.resize(6); return x; })); })()", "Int8Array[1,0,0,4,0,0]"},
      {"(function () { var t = new Int8Array(3); return s(TA.from.call(function () { return t; }, [1, 2, 3], function (x) { if (x === 2) kill(t.buffer); return x; })); })()", "Int8Array[]"},
      {"(function () { class A extends Int8Array {} return (A.of(1) instanceof A) + '' + (A.from([1]) instanceof A); })()", "truetrue"},
  };
  check(cases);
}

// What the rest of the language does with an element.
TEST(TypedArray, WhereAnElementIsReached) {
  const Case cases[] = {
      // As a prototype: a valid index is found on it and an index that is not valid ends the search.
      {"(function () { var a = new Int8Array([5, 6]), o = Object.create(a); return [o[0], o[2], 1 in o, 2 in o, '-0' in o, o.hasOwnProperty(0)].join(); })()", "5,,true,false,false,false"},
      {"(function () { var a = new Int8Array([5, 6]), o = Object.create(a); o[0] = 9; o[7] = 9; return [a[0], o.hasOwnProperty(0), o.hasOwnProperty(7)].join(); })()", "5,true,false"},
      {"(function () { 'use strict'; var o = Object.create(new Int8Array(1)); o[7] = 1; return Reflect.ownKeys(o).length; })()", "0"},
      {"(function () { var h = [1, , 3]; Object.setPrototypeOf(h, new Int8Array([7, 8])); return h[1] + ',' + h[5]; })()", "8,undefined"},
      {"(function () { var p = new Proxy(new Int8Array([4, 5]), {}); p[0] = 300; return [p[0], p[5], '1.5' in p, Reflect.ownKeys(p).join('')].join(); })()", "44,,false,01"},
      // Reflect.set with another receiver.
      {"(function () { var a = new Int8Array(2), o = {}; return [Reflect.set(a, 0, 1, o), o[0], a[0], Reflect.set(a, 5, 1, o), o[5], Reflect.set({}, 0, 7, a), a[0], Reflect.set({}, 5, 7, a), Reflect.set(a, 5, 1, a)].join(); })()", "true,1,0,true,,true,7,false,true"},
      {"(function () { var k = '', a = new Int8Array(2); a.x = 1; for (var i in a) k += i + ' '; return k; })()", "0 1 x "},
      {"Object.keys(new Int8Array(3)).join() + Object.values(new Int8Array([4, 5])).join() + Object.entries(new BigInt64Array(1)).join()", "0,1,24,50,0"}, {"Object.assign([], new Int8Array([4, 5])).join()", "4,5"},
      {"Object.freeze(new Int8Array(1))", "TypeError"}, {"Object.isFrozen(Object.freeze(new Int8Array(0))) + '' + Object.isSealed(Object.preventExtensions(new Int8Array(1)))", "truefalse"}, {"Object.seal(new Int8Array(1))", "TypeError"},
      // Array.prototype's methods, which are generic.
      {"Array.prototype.join.call(new Int8Array([1, 2]), '-') + Array.prototype.map.call(new Int8Array([1, 2]), function (x) { return x * 200; }).join() + Array.prototype.indexOf.call(new Int8Array([1, 2]), 2)", "1-2200,4001"},
      {"s(Array.prototype.fill.call(new Uint8Array(3), 300, 1)) + s(Array.prototype.reverse.call(new Uint8Array([1, 2, 3]))) + s(Array.prototype.sort.call(new Uint8Array([10, 9, 1]))) + s(Array.prototype.copyWithin.call(new Uint8Array([1, 2, 3]), 1, 0))", "Uint8Array[0,44,44]Uint8Array[3,2,1]Uint8Array[1,10,9]Uint8Array[1,1,2]"},
      {"Array.prototype.push.call(new Uint8Array(1), 1)", "TypeError"}, {"[].concat(new Int8Array([1, 2])).length + '' + [].concat(Object.assign(new Int8Array([1, 2]), {[Symbol.isConcatSpreadable]: true})).join()", "11,2"},
      {"Array.from({length: 1, 0: new Int8Array([7])[0]}).join() + Math.max.apply(null, new Int8Array([3, 9, 4])) + String.fromCharCode.apply(null, new Uint16Array([97, 98]))", "79ab"},
      {"(function () { var a = new Int8Array(2); [a[0], a[1], a[2]] = [1, 2, 3]; a[0]++; a[1] **= 3; a['1'] += 1; return s(a) + a[2]; })()", "Int8Array[2,9]undefined"}, {"(function () { var a = new BigInt64Array(1); a[0]--; a[0] *= 3n; return s(a); })()", "BigInt64Array[-3]"},
      {"(function () { var a = new Int8Array(1); a['-0'] = a['1.0'] = a['4294967295'] = a['1e21'] = a['1e+21'] = a['Infinity'] = a['NaN'] = 5; return Reflect.ownKeys(a).join(); })()", "0,1e21,1.0"},
      {"(function () { with (new Int8Array([3])) { return length + byteLength; } })()", "2"}, {"(function () { var a = new Uint8Array(3), n = 0; for (var i = -2; i < 6; i++) { a[i] = i + 1; n += a[i] === undefined; } return s(a) + n; })()", "Uint8Array[1,2,3]5"},
  };
  check(cases);
}

// SpeciesConstructor's answer known without a read, and each thing that makes it one that has to be read for.
TEST(TypedArray, TheSpeciesOfASliceIsReadWhenItMayHaveChanged) {
  const struct {
    const char * change;
    const char * value;
  } cases[] = {
      {"0", "true"},
      {"b.constructor = {[Symbol.species]: S}", "S"},
      {"Object.setPrototypeOf(b, {constructor: {[Symbol.species]: S}, slice: b.slice})", "S"},
      {"Object.setPrototypeOf(b, S.prototype)", "S"},
      {"ArrayBuffer.prototype.constructor = {[Symbol.species]: S}", "S"},
      {"Object.defineProperty(ArrayBuffer, Symbol.species, {value: S})", "S"},
      {"Object.defineProperty(ArrayBuffer, Symbol.species, {get: function () { return S; }})", "S"},
      {"delete ArrayBuffer[Symbol.species]", "true"},
  };
  for (const auto & c : cases) {
    Machine m;
    EXPECT_EQ(Eval(m, std::string("var log = ''; class S extends ArrayBuffer { constructor(n) { super(n); log += 'S'; } } var b = new ArrayBuffer(4); ") + c.change +
                       "; var r = ArrayBuffer.prototype.slice.call(b, 1); log || String(Object.getPrototypeOf(r) === ArrayBuffer.prototype && r.byteLength === 3);"),
        c.value)
        << c.change;
  }
}

// The `length` of a typed array known without its getter, and each thing that makes it one that has to be looked up. The
// reads after a change are of an array whose length was read before it, by the same instruction.
TEST(TypedArray, ALengthIsReadAsItsGetterWould) {
  const struct {
    const char * change;
    const char * value;
  } cases[] = {
      {"0", "4,4"},
      {"b.resize(2)", "4,2"}, // `a` tracks its buffer
      {"b.resize(8)", "4,8"},
      {"a = new Int8Array(b, 2, 2); b.resize(3)", "4,0"}, // out of bounds
      {"b.transfer()", "4,0"},
      {"a = new Float64Array(3)", "4,3"},
      {"a.x = 1", "4,4"},
      {"Object.defineProperty(a, 'length', {value: 'own'})", "4,own"},
      {"Object.defineProperty(P, 'length', {value: 'shared'})", "4,shared"},
      {"Object.defineProperty(P, 'length', {get: function () { return this === a; }})", "4,true"},
      {"delete P.length", "4,undefined"},
      {"Object.defineProperty(Int8Array.prototype, 'length', {value: 'nearer'})", "4,nearer"},
      {"Object.setPrototypeOf(Int8Array.prototype, {length: 'other'})", "4,other"},
      {"Object.setPrototypeOf(a, {length: 'other'})", "4,other"},
      {"Object.setPrototypeOf(a, null)", "4,undefined"},
      {"Object.setPrototypeOf(a, Uint8Array.prototype)", "4,4"},
      {"a = Object.create(a)", "TypeError"}, // the getter's own error: the receiver is not a typed array
      {"a = Int8Array.prototype", "TypeError"},
      {"a = new Proxy(a, {})", "TypeError"},
      {"a = new Proxy(a, {get: function (t, k) { return k; }})", "4,length"},
      {"a = new (class extends Int8Array { get length() { return 'sub'; } })(4)", "4,sub"},
  };
  for (const auto & c : cases) {
    for (bool general : {false, true}) {
      Machine m;
      glecma_agent_set_slow_paths_only(m.w.agent, general);
      EXPECT_EQ(Eval(m, std::string("var P = Object.getPrototypeOf(Int8Array.prototype), b = new ArrayBuffer(4, {maxByteLength: 16}), a = new Int8Array(b), log = []; "
                                    "try { for (var i = 0; i < 2; i++) { log.push(String(a.length)); if (i === 0) { ") + c.change + "; } } log.join(); } catch (e) { e.name; }"),
          c.value)
          << c.change << (general ? ", by the general path" : "");
    }
  }
}

// The kernel itself: elements of every pair of types that hold the same kind of value, from any place to any place of one
// buffer, against a model that reads all of the source first (MOVE) or an element at a time (FORWARD).
TEST(TypedArray, AConversionWithinOneBufferIsAsThroughACopy) {
  // An element of `width` bytes as the value of its bits, and back, in the host's byte order.
  const auto load = [](const uint8_t * p, size_t width) -> uint64_t {
    uint16_t two;
    uint32_t four;
    uint64_t eight;
    switch (width) {
      case 1: return *p;
      case 2: std::memcpy(&two, p, 2); return two;
      case 4: std::memcpy(&four, p, 4); return four;
      default: std::memcpy(&eight, p, 8); return eight;
    }
  };
  const auto store = [](uint8_t * p, size_t width, uint64_t bits) {
    const uint16_t two = static_cast<uint16_t>(bits);
    const uint32_t four = static_cast<uint32_t>(bits);
    switch (width) {
      case 1: *p = static_cast<uint8_t>(bits); break;
      case 2: std::memcpy(p, &two, 2); break;
      case 4: std::memcpy(p, &four, 4); break;
      default: std::memcpy(p, &bits, 8); break;
    }
  };
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  constexpr size_t kBytes = 48;
  const uint32_t number = glecma_kernel_find("typedarray_convert");
  ASSERT_NE(number, UINT32_MAX);
  GLECMA_Handle object = GLECMA_NO_HANDLE;
  GLECMA_BlockAnswer answer = GLECMA_BLOCK_REFUSED;
  ASSERT_EQ(glecma_array_buffer_create(a, GLECMA_NO_HANDLE, kBytes, GLECMA_BLOCK_FIXED, &object, &answer, nullptr), GLECMA_OK);
  ASSERT_EQ(answer, GLECMA_BLOCK_DONE);
  uint8_t * bytes = glecma_buffer_block(a, get(a, object))->base;
  size_t ran = 0, held = 0;
  for (int to = 0; to < GLECMA_KIND_COUNT; to++) {
    for (int from = 0; from < GLECMA_KIND_COUNT; from++) {
      const auto tk = static_cast<GLECMA_ElementKind>(to), fk = static_cast<GLECMA_ElementKind>(from);
      if (glecma_kind_is_big(tk) != glecma_kind_is_big(fk)) {
        continue;
      }
      const size_t tw = glecma_kind_width(tk), fw = glecma_kind_width(fk);
      Scope pair(a);
      GLECMA_Handle target = GLECMA_NO_HANDLE, source = GLECMA_NO_HANDLE;
      ASSERT_EQ(glecma_typed_array_create(a, GLECMA_NO_HANDLE, tk, object, 0, kBytes / tw, &target, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_typed_array_create(a, GLECMA_NO_HANDLE, fk, object, 0, kBytes / fw, &source, nullptr), GLECMA_OK);
      for (size_t d = 0; d <= kBytes / tw; d++) {
        for (size_t s = 0; s <= kBytes / fw; s++) {
          const size_t most = std::min(kBytes / tw - d, kBytes / fw - s);
          for (size_t count : {most, most / 2, most > 0 ? most - 1 : 0}) {
            for (uint64_t mode : {uint64_t{GLECMA_COPY_MOVE}, uint64_t{GLECMA_COPY_FORWARD}}) {
              uint8_t start[kBytes], want[kBytes], copy[kBytes];
              for (size_t i = 0; i < kBytes; i++) {
                start[i] = static_cast<uint8_t>(i * 37 + 11); // no exponent of it is that of a NaN in any place that matters
              }
              std::memcpy(want, start, kBytes);
              std::memcpy(copy, start, kBytes);
              for (size_t i = 0; i < count; i++) {
                uint64_t bits = load((mode == GLECMA_COPY_MOVE ? copy : want) + (s + i) * fw, fw);
                if (tk != fk && !glecma_kind_is_big(tk)) {
                  bits = glecma_value_to_raw(tk, glecma_raw_to_number(fk, bits));
                }
                store(want + (d + i) * tw, tw, bits);
              }
              std::memcpy(bytes, start, kBytes);
              Scope one(a);
              GLECMA_Handle args[] = {target, num(a, static_cast<double>(d)), source, num(a, static_cast<double>(s)), num(a, static_cast<double>(count)), num(a, static_cast<double>(mode))};
              GLECMA_KernelCall call = {a, args, 6, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
              ASSERT_EQ(glecma_kernel_info(number)->fn(&call), GLECMA_KSTATUS_DONE);
              // A forward copy of one type goes by bytes, as clause 23.2.3.27 has it, and by elements when the types differ.
              if (mode == GLECMA_COPY_FORWARD && tk == fk) {
                std::memcpy(want, start, kBytes);
                for (size_t i = 0; i < count * tw; i++) {
                  want[d * tw + i] = want[s * fw + i];
                }
              }
              ASSERT_EQ(std::memcmp(bytes, want, kBytes), 0) << "to " << to << " from " << from << " at " << d << " " << s << " count " << count << " mode " << mode;
              ran++;
              held += tw > fw && d * tw < s * fw && (d + count) * tw > (s + count) * fw;
            }
          }
        }
      }
    }
  }
  EXPECT_GE(ran, 100000u);
  EXPECT_GE(held, 1000u); // a wider target that starts before the source and ends after it
}

// Many elements, over many polls, of one type and of two; over two when every point collects.
TEST(TypedArray, ALongConversionIsWhole) {
  Machine m;
  Eval(m, kPrelude);
  EXPECT_EQ(Eval(m, std::string("var a = new Uint16Array(") + (tortured() ? "5000" : "50000") + "); for (var i = 0; i < a.length; i++) a[i] = i; var b = new Float64Array(a), c = new Uint16Array(b), n = 0;"
                    " for (i = 0; i < a.length; i++) n += b[i] !== i || c[i] !== i; n;"),
      "0");
}

namespace {

const char * const kOperations[] = {"new Int8Array(5000)", "new Int16Array(src)", "new Uint8Array(src)", "new Int8Array(src.buffer, 8)", "new Int8Array([1, 2, 3])", "Int8Array.of(1, 2)", "Int8Array.from({length: 3, 0: 1, 2: 5}, function (x) { return x; })",
    // Those that change the array they are given: an effect done twice would show.
    "new Int16Array([1, 2, 3]).reverse()", "new Int16Array([1, 2, 3]).fill(4, 1)", "new Int16Array([1, 2, 3]).copyWithin(1, 0)", "new Int16Array(src).sort()", "new Int8Array([3, 1, 2]).sort()",
    "new Int8Array([3, 1, 2]).sort(function (x, y) { return x - y; })", "src.slice(5, 9)", "src.subarray(5, 9)", "new Int8Array([1, 2]).with(0, 5)", "new Int8Array([1, 2]).toReversed()",
    "new Int16Array(src).toSorted()", "(function () { var t = new Int8Array(4); t.set([1, {valueOf: function () { return 2; }}], 1); return t; })()", "[new Int8Array([1, 2, 3]).join('ab')]",
    "new Int8Array([1, 2]).map(function (x) { return x + 1; })", "new Int8Array([1, 2]).filter(function (x) { return x > 1; })", "[...new Int8Array([1, 2]).entries()].flat()", "[new Int8Array([1, 2]).toLocaleString()]",
    // The texts, longer than a step of their kernels.
    "Uint8Array.fromBase64(text)", "Uint8Array.fromHex(text)", "src.toHex()", "big.toBase64()", "(function () { var t = new Uint8Array(4000); t.setFromBase64(text); return t; })()",
    "(function () { var t = new Uint8Array(4000); t.setFromHex(text); return t; })()", "(function () { var t = new Uint8Array(3); try { t.setFromHex('01!!'); } catch (e) { if (e.name !== 'SyntaxError') throw e; } return t; })()"};

std::string operation(const char * call) {
  return std::string("var r, tries = 0; function f() { var a = ") + call +
      "; return a.length + ' ' + a[0] + ' ' + a[a.length - 1]; } for (;;) { try { r = f(); break; } catch (e) { if (e.name !== 'RangeError') throw e; if (++tries > 3) { r = 'refused'; break; } } } r;";
}

Copies<Machine> operation_machines() {
  WorldConfig config;
  config.reserve = 0;
  return Copies<Machine>([config] {
    auto m = std::make_unique<Machine>(config);
    Eval(*m, std::string(kPrelude) + "var src = new Uint8Array(3000); src[7] = 9; var big = new Uint8Array(5000), text = 'abcd'.repeat(1300); 0;");
    return m;
  });
}

}  // namespace

// Every allocation of every form refused in turn, and every handle: refused bytes are a RangeError, after which the same
// program answers as it does with nothing refused; any other refusal of the budget pauses the run, which goes on to the same
// answer, and any other of the allocator ends it. No script sees either. In parts, each every seventh form, so that the
// torture arms can share them out; those refuse allocations only, since a handle is refused the same way in each.
class TypedArrayRefusals : public ::testing::TestWithParam<size_t> {};

INSTANTIATE_TEST_SUITE_P(Parts, TypedArrayRefusals, ::testing::Range(size_t{0}, size_t{7}));

static void refuse_each(const char * call, GLECMA_FaultKind kind, bool handles) {
  SCOPED_TRACE(std::string(call) + (kind == GLECMA_FAULT_BUDGET ? ", the budget" : ", the allocator") + (handles ? ", handles" : ""));
  const std::string source = operation(call);
  Copies<Machine> machines = operation_machines();
  const std::string expected = machines.step([&](Machine & m, StepResult & out) { out.text = m.Run(source).text; }).text;
  size_t unwound = 0, paused = 0;
  for (uint64_t n = 1; !::testing::Test::HasFailure(); n++) {
    ASSERT_LT(n, 50000u);
    const StepResult out = machines.step([&](Machine & m, StepResult & result) {
      m.fault_handles = handles;
      const Ran ran = m.Run(source, false, kind, n);
      result.n[0] = m.pauses;
      result.n[1] = ran.result != GRCORE_OK;
      result.n[2] = m.fault_left != 0;
      if (ran.result == GRCORE_OK) {
        EXPECT_EQ(ran.text, expected) << n;
      } else {
        EXPECT_EQ(grcore_context_unwind_reason(m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << n;
      }
    });
    paused += out.n[0] != 0;
    unwound += out.n[1] != 0;
    if (out.n[2] != 0) {
      break; // the run has fewer than that
    }
  }
  if (kind == GLECMA_FAULT_BUDGET) {
    // What an instruction makes in its finish ends the run whichever refused it.
    EXPECT_GT(paused, 10 * unwound);
  } else {
    EXPECT_GE(unwound, 1u);
    EXPECT_EQ(paused, 0u);
  }
}

TEST_P(TypedArrayRefusals, EveryAllocationRefusedInTurnLeavesTheAnswer) {
  static_assert(std::size(kOperations) >= 7);
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
    for (size_t form = GetParam(); form < std::size(kOperations) && !HasFailure(); form += 7) {
      refuse_each(kOperations[form], kind, false);
      if (!tortured()) {
        refuse_each(kOperations[form], kind, true);
      }
    }
  }
}

/* ---- The methods that call nothing back -------------------------------------------------------------------------------- */

// What the matrix (tests/data/builtins/typed-array-matrix.js) does not ask: receivers, defaults, limits, errors.
TEST(TypedArray, TheMethodsThatCallNothingBack) {
  const Case cases[] = {
      {"['at', 'copyWithin', 'fill', 'includes', 'indexOf', 'join', 'lastIndexOf', 'reverse', 'set', 'slice', 'sort', 'subarray', 'toReversed', 'toSorted', 'with'].filter(function (k) {"
       " return [TP, {}, [], undefined, 1, buf(8)].some(function (x) { try { TP[k].call(x); return true; } catch (e) { return !(e instanceof TypeError); } }); }).join()", ""},
      {"(function () { var a = new Int8Array(2); kill(a.buffer); return ['at', 'copyWithin', 'fill', 'includes', 'indexOf', 'join', 'lastIndexOf', 'reverse', 'set', 'slice', 'sort', 'subarray', 'toReversed', 'toSorted', 'with']"
       ".filter(function (k) { try { TP[k].call(a, undefined); return true; } catch (e) { return !(e instanceof TypeError); } }).join(); })()", ""},
      // The receiver is looked at before an argument.
      {"new Int8Array(1).fill.call({}, v('x', 1))", "TypeError"}, {"new Int8Array(1).set.call({}, 1, v('x', 1))", "TypeError"}, {"new Int8Array(1).sort.call({}, 1)", "TypeError"},
      {"(function () { var a = new Int8Array([1, 2, 3]); return [a.at(), a.at(-1), a.at(-4), a.at(3), a.at(Infinity), a.at(-Infinity), a.at('1')].join(); })()", "1,3,,,,,2"},
      {"s(new Int8Array([1, 2, 3, 4, 5]).copyWithin(1, 3)) + s(new Int8Array([1, 2, 3, 4, 5]).copyWithin(1)) + s(new Int8Array([1, 2, 3, 4, 5]).copyWithin(-2, -4, -3))", "Int8Array[1,4,5,4,5]Int8Array[1,1,2,3,4]Int8Array[1,2,3,2,5]"},
      {"s(new Uint8Array(3).fill(257, -2)) + s(new Uint8ClampedArray(2).fill(1.5)) + s(new Float32Array(2).fill()) + s(new BigUint64Array(2).fill(-1n, 1))", "Uint8Array[0,1,1]Uint8ClampedArray[2,2]Float32Array[NaN,NaN]BigUint64Array[0,18446744073709551615]"},
      {"new BigInt64Array(1).fill(1)", "TypeError"}, {"new Int8Array(1).fill(1n)", "TypeError"}, {"new BigInt64Array(0).fill(1)", "TypeError"},
      {"new Int8Array(0).includes(1, v('from', 0)) + '' + new Int8Array(0).indexOf(1, v('from', 0)) + new Int8Array(0).lastIndexOf(1, v('from', 0))", "false-1-1"},
      {"(function () { var a = new Int8Array([1, 2, 1]); return [a.lastIndexOf(1), a.lastIndexOf(1, undefined), a.lastIndexOf(1, -2), a.lastIndexOf(1, -4), a.lastIndexOf(1, NaN), a.indexOf(1, -1), a.indexOf(1, 3)].join(); })()", "2,0,0,-1,0,2,-1"},
      {"new Int8Array([1, 2]).join() + new Int8Array(3).join('') + new Int8Array(0).join('x') + new Int8Array([7]).join('x') + new Float64Array([NaN, -0, 1e21]).join('/') + (new BigInt64Array([-1n, 2n]).join('\\u0100') === '-1\\u01002')", "1,20007NaN/0/1e+21true"},
      {"new Int8Array(3).join('x'.repeat(536870911))", "RangeError"}, {"new Int8Array(1).join(Symbol())", "TypeError"},
      {"(function () { var a = new Int16Array(4); a.set([1, 2]); a.set('34', 2); a.set(5); a.set({length: 1, 0: '7'}, 1); return s(a); })()", "Int16Array[1,7,3,4]"},
      {"new Int8Array(2).set([1], -1)", "RangeError"}, {"new Int8Array(2).set([1], Infinity)", "RangeError"}, {"new Int8Array(2).set([1, 2, 3])", "RangeError"}, {"new Int8Array(2).set([], 3)", "RangeError"}, {"new Int8Array(2).set([], 2)", "undefined"},
      {"new Int8Array(2).set([], -0.5)", "undefined"}, {"new Int8Array(2).set(null)", "TypeError"}, {"new Int8Array(2).set(new BigInt64Array(1))", "TypeError"}, {"new BigInt64Array(2).set(new Int8Array(0))", "TypeError"}, {"new Int8Array(1).set(new BigInt64Array(2))", "RangeError"},
      {"new BigInt64Array(2).set([1])", "TypeError"}, {"new Int8Array(2).set({length: 9007199254740991})", "RangeError"},
      {"(function () { var a = new Int8Array([1, 2, 3, 4]), b = a.slice(1, 3), c = a.subarray(1, 3); a[1] = 9; return s(b) + s(c) + (c.buffer === a.buffer) + c.byteOffset + s(a.slice()) + s(a.slice(3, 1)) + s(a.subarray(-1)); })()",
          "Int8Array[2,3]Int8Array[9,3]true1Int8Array[1,9,3,4]Int8Array[]Int8Array[4]"},
      {"(function () { class A extends Int8Array {} var a = new A([1, 2]); return [a.slice(), a.subarray(), a.toReversed(), a.toSorted(), a.with(0, 1)].map(function (x) { return x instanceof A; }).join(); })()", "true,true,false,false,false"},
      {"(function () { var a = new Int8Array(2); a.constructor = {[Symbol.species]: Array}; return a.slice(); })()", "TypeError"},
      {"(function () { var a = new Int8Array(2); a.constructor = {[Symbol.species]: BigInt64Array}; return a.slice(); })()", "TypeError"},
      {"(function () { var a = new Int8Array(8); a.constructor = {[Symbol.species]: BigInt64Array}; return a.subarray(0, 1); })()", "TypeError"},
      {"(function () { var a = new Int8Array(2); a.constructor = {[Symbol.species]: function () { return new Int8Array(1); }}; return a.slice(); })()", "TypeError"},
      {"(function () { var a = new Int8Array([1, 2]); a.constructor = {[Symbol.species]: function (n) { return new Float64Array(n + 1); }}; return s(a.slice()); })()", "Float64Array[1,2,0]"},
      {"(function () { var a = new Int8Array(2); a.constructor = 1; return a.slice(); })()", "TypeError"},
      {"(function () { var a = new Int8Array(2); a.constructor = undefined; return s(a.slice()); })()", "Int8Array[0,0]"},
      // The number of arguments subarray gives a species.
      {"[buf(8), buf(8, 8)].map(function (b) { var a = new Int8Array(b), r = []; a.constructor = {[Symbol.species]: function () { r.push(arguments.length); return new Int8Array(1); }}; a.subarray(1); a.subarray(1, 2); return r.join(); }).join('/')", "3,3/2,3"},
      {"new Int8Array(2).sort(null)", "TypeError"}, {"new Int8Array(2).toSorted({})", "TypeError"},
      {"(function () { var a = new Float64Array([3, NaN, -0, 0, -Infinity, 1, -1]), b = a.toSorted(); return (a.sort() === a) + s(a) + s(b); })()", "trueFloat64Array[-Infinity,-1,-0,0,1,3,NaN]Float64Array[-Infinity,-1,-0,0,1,3,NaN]"},
      {"s(new Int8Array([3, 1, 2]).sort(function (x, y) { return y - x; })) + s(new BigInt64Array([3n, -1n, 2n]).sort(function (x, y) { return x < y ? -1 : 1; })) + s(new Int8Array([3, 1, 2]).sort(function () { return NaN; }))", "Int8Array[3,2,1]BigInt64Array[-1,2,3]Int8Array[3,1,2]"},
      {"(function () { var a = new Int8Array([2, 1]); try { a.sort(function () { throw 'x'; }); } catch (e) { return e + s(a); } })()", "xInt8Array[2,1]"},
      {"(function () { var a = new Int8Array([1, 2]), b = a.with(-1, '5'); return s(a) + s(b); })()", "Int8Array[1,2]Int8Array[1,5]"}, {"new Int8Array(2).with(2, 0)", "RangeError"}, {"new Int8Array(2).with(-3, 0)", "RangeError"},
      {"new Int8Array(2).with(9, v('value', 1))", "value RangeError"}, {"new BigInt64Array(2).with(0, 1)", "TypeError"},
  };
  check(cases);
}

// The sort with no comparator against the sort with one that says the same order, over every type and lengths on both sides of
// each of its ways, with the values a type's order turns on. With a collection at every point, one length on each side and the
// last kind of values only.
TEST(TypedArray, TheSortIsTheOrderOfTheEdition) {
  Machine m;
  Eval(m, kPrelude);
  EXPECT_EQ(Eval(m,
                "function order(x, y) { if (x !== x) return y !== y ? 0 : 1; if (y !== y || x < y) return -1; if (x > y) return 1; return x === 0 && y === 0 && typeof x === 'number' ? 1 / x < 1 / y ? -1 : 1 / x > 1 / y ? 1 : 0 : 0; }"
                " var seed = 1; function random() { seed = seed * 48271 % 2147483647; return seed; }"
                " var edges = [0, -0, 1, -1, NaN, Infinity, -Infinity, 127, 128, -128, 255, 32767, 32768, -32768, 65535, 2147483647, 2147483648, -2147483648, 4294967295, 5e-324, -5e-324, 1.7976931348623157e308, 65504, 6e-8, 1e-45];"
                + std::string(tortured() ? " var lengths = [3, 65], fills = [2];" : " var lengths = [0, 1, 2, 3, 24, 63, 64, 65, 66, 300], fills = [0, 1, 2];") +
                " var wrong = '', ran = 0; all.forEach(function (C) { var big = C.name.indexOf('Big') === 0; lengths.forEach(function (n) { fills.forEach(function (few) {"
                "  var a = new C(n), bytes = new Uint8Array(a.buffer);"
                "  for (var i = 0; i < bytes.length; i++) bytes[i] = few === 1 && i % C.BYTES_PER_ELEMENT !== 0 ? 0 : random() >> 8;"
                "  if (few === 2 && !big) for (i = 0; i < n; i++) a[i] = edges[random() % edges.length];"
                "  if (few === 2 && big) for (i = 0; i < n; i++) a[i] = BigInt(random() % 5 - 2) << BigInt(random() % 64);"
                "  var want = s(a.toSorted(order)), copy = s(a.toSorted()), old = s(a); if (copy !== want || s(a.sort()) !== want || n > 24 && old === want && few === 0) wrong += C.name + n + ' '; ran++; }); }); }); wrong + ran;"),
      tortured() ? "24" : "360");
}

// Every search against the loop that defines it, for values an element can be and for values none is. With a collection at every
// point, a type of each kind (integer, float, BigInt) from one place.
TEST(TypedArray, ASearchIsTheLoopThatDefinesIt) {
  Machine m;
  Eval(m, kPrelude);
  EXPECT_EQ(Eval(m,
                "var values = [0, -0, 1, -1, 1.5, 0.1, NaN, Infinity, -Infinity, 127, 128, 255, 256, -128, -129, 65535, 65536, 4294967295, 4294967296, 2147483648, 9007199254740993, 5e-324, 1e39, 65504, 65520,"
                "  0n, 1n, -1n, 9223372036854775807n, 9223372036854775808n, -9223372036854775808n, 18446744073709551615n, 18446744073709551616n, '1', null, undefined, true, {}];"
                + std::string(tortured() ? " var types = [Int8Array, Float64Array, BigInt64Array], places = [3], least = [200, 30];" : " var types = all, places = [0, 3, -2], least = [2000, 500];") +
                " var wrong = '', ran = 0, found = 0; types.forEach(function (C) { var big = C.name.indexOf('Big') === 0; var a = new C(values.filter(function (x) { return typeof x === (big ? 'bigint' : 'number'); }).reduce(function (r, x) { r.push(x); r.unshift(x); return r; }, []));"
                "  values.concat(Array.prototype.slice.call(a)).forEach(function (x) { places.forEach(function (from) {"
                "   var first = -1, last = -1, has = false, start = from < 0 ? a.length + from : from; for (var i = start; i < a.length; i++) { if (a[i] === x && first < 0) first = i; if (a[i] === x || a[i] !== a[i] && x !== x) has = true; }"
                "   for (i = start; i >= 0; i--) if (a[i] === x && last < 0) last = i;"
                "   if (a.indexOf(x, from) !== first || a.lastIndexOf(x, from) !== last || a.includes(x, from) !== has) wrong += C.name + String(x) + '/' + from + ' '; ran++; found += has; }); }); });"
                " wrong + (ran > least[0]) + (found > least[1]);"),
      "truetrue");
}

// Over many polls, and past the first of them.
TEST(TypedArray, ALongMethodIsWhole) {
  Machine m;
  Eval(m, kPrelude);
  EXPECT_EQ(Eval(m, "var n = 10001, a = new Uint32Array(n), i, bad = 0; for (i = 0; i < n; i++) a[i] = i * 7919 % n;"
                    " var up = a.toSorted(); for (i = 0; i < n; i++) bad += up[i] !== i; var down = up.toReversed(); for (i = 0; i < n; i++) bad += down[i] !== n - 1 - i;"
                    " bad += up.indexOf(9000) !== 9000; bad += up.lastIndexOf(20) !== 20; bad += !up.includes(10000); up.copyWithin(1, 0); for (i = 1; i < n; i++) bad += up[i] !== i - 1;"
                    " up.fill(5, 1, 10000); for (i = 1; i < 10000; i++) bad += up[i] !== 5; bad += up[0] !== 0 || up[10000] !== 9999;"
                    " var b = new Uint8Array(a); b.sort(); for (i = 1; i < n; i++) bad += b[i] < b[i - 1]; var c = new Int8Array(a); c.sort(); for (i = 1; i < n; i++) bad += c[i] < c[i - 1]; bad;"),
      "0");
}

/* ---- The methods with a callback, and the iterators -------------------------------------------------------------------- */

TEST(TypedArray, TheMethodsWithACallback) {
  const Case cases[] = {
      // The array is looked at first, then the callback, then anything else.
      {"['every', 'some', 'forEach', 'find', 'findIndex', 'findLast', 'findLastIndex', 'map', 'filter', 'reduce', 'reduceRight', 'keys', 'values', 'entries', 'toLocaleString', Symbol.iterator].filter(function (k) {"
       " var gone = new Int8Array(1); kill(gone.buffer); return [TP, {}, [], undefined, buf(8), gone].some(function (x) { try { TP[k].call(x, function () { log += 'called'; }); return true; } catch (e) { return !(e instanceof TypeError); } }); }).join()", ""},
      {"['every', 'some', 'forEach', 'find', 'findIndex', 'findLast', 'findLastIndex', 'map', 'filter', 'reduce', 'reduceRight'].filter(function (k) {"
       " return [undefined, null, 1, {}].some(function (f) { try { new Int8Array(0)[k](f, 1); return true; } catch (e) { return !(e instanceof TypeError); } }); }).join()", ""},
      {"(function () { var a = new Int8Array([5]), t = {}, r = []; ['every', 'some', 'forEach', 'find', 'findIndex', 'findLast', 'findLastIndex', 'map', 'filter'].forEach(function (k) {"
       " a[k](function (x, i, o) { r.push(this === t && x === 5 && i === 0 && o === a && arguments.length === 3); }, t); }); return r.join(); })()", "true,true,true,true,true,true,true,true,true"},
      {"(function () { 'use strict'; var r; new Int8Array(1).forEach(function () { r = this; }); new Int8Array(2).reduce(function () { r = [r, this]; }); return r.length + String(r[1]); })()", "2undefined"},
      {"[new Int8Array(0).every(Object), new Int8Array(0).some(Object), new Int8Array(0).find(Object), new Int8Array(0).findLastIndex(Object), s(new Int8Array(0).map(Object)), s(new Int8Array(0).filter(Object)), new Int8Array(0).reduce(Object, 7)].join()", "true,false,,-1,Int8Array[],Int8Array[],7"},
      {"new Int8Array(0).reduce(Object)", "TypeError"}, {"new Int8Array(0).reduceRight(Object)", "TypeError"}, {"new Int8Array(0).reduce(Object, undefined)", "undefined"},
      {"new Int8Array([1, 2, 3]).reduce(function (r, x) { return r + '' + x; }) + new Int8Array([1, 2, 3]).reduceRight(function (r, x) { return r + '' + x; })", "123321"},
      {"new Int8Array([1]).reduce(function () { throw 1; })", "1"},
      {"s(new Int8Array([1, 2, 3]).map(function (x) { return x * 100; })) + s(new BigInt64Array([1n]).map(function (x) { return x << 70n; }))", "Int8Array[100,-56,44]BigInt64Array[0]"},
      {"new Int8Array(1).map(function () { return 1n; })", "TypeError"}, {"new BigInt64Array(1).map(function () { return 1; })", "TypeError"},
      {"(function () { class A extends Int8Array {} var a = new A([1, 2]); return [a.map(Number), a.filter(Number)].map(function (x) { return x instanceof A; }).join(); })()", "true,true"},
      {"(function () { var a = new Int8Array([1, 2]); a.constructor = {[Symbol.species]: function (n) { log += 'made' + n + ' '; return new Int8Array(n); }}; a.map(function () { log += 'call '; }); a.filter(function () { log += 'call '; return true; }); return ''; })()",
          "made2 call call call call made2 "},
      {"(function () { var a = new Int8Array([1, 2]), r = a.find(function (x, i) { a[1] = 9; return i === 1; }); return r; })()", "9"},
      // toLocaleString asks each element, with no argument, and no element of another kind of array.
      {"(function () { var old = Number.prototype.toLocaleString, r; Number.prototype.toLocaleString = function () { return '<' + this + arguments.length + '>'; }; try { r = new Float32Array([1.5, NaN]).toLocaleString('de', {}); } finally { Number.prototype.toLocaleString = old; } return r; })()", "<1.50>,<NaN0>"},
      {"(function () { var old = Number.prototype.toLocaleString; Number.prototype.toLocaleString = 1; try { return new Int8Array(1).toLocaleString(); } finally { Number.prototype.toLocaleString = old; } })()", "TypeError"},
      {"new Int8Array(0).toLocaleString() + new Int8Array(1).toLocaleString() + new BigInt64Array([1n, 2n]).toLocaleString()", "01,2"},
  };
  check(cases);
}

TEST(TypedArray, TheIterators) {
  const Case cases[] = {
      {"(TP[Symbol.iterator] === TP.values) + TP.values.name + (TP.values !== Array.prototype.values) + (Object.getPrototypeOf(new Int8Array(1).keys()) === Object.getPrototypeOf([].keys()))", "truevaluestruetrue"},
      {"(function () { var a = new Int8Array([5, 6]); return [...a] + '|' + [...a.keys()] + '|' + [...a.entries()] + '|' + [...a.values()]; })()", "5,6|0,1|0,5,1,6|5,6"},
      {"(function () { var [x, , y = 3, ...z] = new Int8Array([1, 2]); return [x, y, z.length].join() + Math.max(...new Int8Array([4, 9, 2])); })()", "1,3,09"},
      {"(function () { var r = ''; for (var x of new BigInt64Array([1n, 2n])) r += typeof x + x; return r; })()", "bigint1bigint2"},
      // Array.prototype's methods over a typed array take its length from the array, not from the property, and look only when they step.
      {"(function () { var a = new Int8Array([1, 2]); Object.defineProperty(a, 'length', {value: 0}); return [...Array.prototype.values.call(a)].join() + [...a].join(); })()", "1,21,2"},
      {"(function () { var a = new Int8Array(1); kill(a.buffer); var it = Array.prototype.keys.call(a); try { it.next(); } catch (e) { return e.name; } })()", "TypeError"},
      {"(function () { var a = {length: 2, 0: 'x'}; return [...Array.prototype.values.call(a)].length; })()", "2"},
      // A growth is seen until the end is, and never after it.
      {"(function () { var b = buf(1, 4), a = new Int8Array(b), it = a.keys(), r = [it.next().value]; b.resize(2); r.push(it.next().value, it.next().done); b.resize(4); r.push(it.next().done); return r.join(); })()", "0,1,true,true"},
      // One that is out of bounds is an error, and goes on when it is back.
      {"(function () { var b = buf(4, 4), a = new Int8Array(b, 2, 2), it = a.keys(), r = [it.next().value]; b.resize(3); try { it.next(); } catch (e) { r.push(e.name); } b.resize(4); r.push(it.next().value); return r.join(); })()", "0,TypeError,1"},
      {"(function () { var a = new Int8Array(1), it = a.keys(); it.next(); it.next(); kill(a.buffer); return it.next().done; })()", "true"},
      {"new Int8Array(1).keys().next.call({})", "TypeError"},
  };
  check(cases);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
