// SPDX-License-Identifier: LGPL-3.0-only
//
// Copyright (C) 2026 Corey Pennycuff
//
// This file is part of Ghoti.io Lang-ecmascript.
//
// Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
// modify it under the terms of the GNU Lesser General Public License version 3
// as published by the Free Software Foundation.
//
// Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
// General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// The fundamental objects (clauses 20.1 to 20.4): Object, Function, Boolean and Symbol. Each program's answer is the
// one Node 22 gives (the reference of the differential), the programs written in the built-ins this library has.

#include "../script_machine.h"

#include <gtest/gtest.h>

using namespace glecma_test;

TEST(Object, AssignCopiesEnumerableOwnProperties) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var t = Object.assign({a: 1}, {b: 2}, null, undefined, {a: 3}); [t.a, t.b, Object.keys(t).join()].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "3,2,a,b");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var s = Symbol('s'); var src = {}; src[s] = 1; Object.defineProperty(src, 'h', {value: 2}); var t = Object.assign({}, src); [t[s], 'h' in t].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1,false");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"typeof Object.assign(1) + Object.assign('ab')[0];\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "objecta");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.assign(null);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var t = Object.defineProperty({}, 'a', {value: 1}); Object.assign(t, {a: 2});\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
}

TEST(Object, CreateAndDefineProperties) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = Object.create({x: 1}, {y: {value: 2, enumerable: true}}); [o.x, o.y, Object.keys(o).join()].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1,2,y");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.getPrototypeOf(Object.create(null)) === null;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.create(1);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = {}; try { Object.defineProperties(o, {a: {value: 1}, b: {get: 1}}); } catch (e) {} 'a' in o;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "false");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = Object.defineProperties({}, {a: {value: 1, writable: true}}); var d = Object.getOwnPropertyDescriptor(o, 'a'); [d.writable, d.enumerable, d.configurable].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,false,false");
}

TEST(Object, TheOwnKeyFunctions) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var s = Symbol('q'); var o = {b: 1, 2: 1, a: 1, 1: 1}; o[s] = 1; Object.getOwnPropertyNames(o).join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1,2,b,a");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var s = Symbol('q'); var o = {a: 1}; o[s] = 1; var r = Object.getOwnPropertySymbols(o); r.length + ' ' + (r[0] === s);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1 true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var d = Object.getOwnPropertyDescriptors({a: 1, get b() { return 2; }}); [Object.keys(d).join(), d.a.value, typeof d.b.get, d.b.set].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "a,b,1,function,");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"[Object.hasOwn({a: 1}, 'a'), Object.hasOwn({}, 'toString'), Object.hasOwn('ab', 1)].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,false,true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.hasOwn(null, 'a');\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
}

TEST(Object, KeysEntriesAndValues) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"function pairs(o) { var e = Object.entries(o), r = ''; for (var i = 0; i < e.length; i++) r += e[i][0] + '=' + e[i][1] + ';'; return r; } var o = {b: 2, 10: 'x', a: 1, 2: 'y'}; [Object.keys(o).join(), Object.values(o).join(), pairs(o)].join(';');\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "2,10,b,a;y,x,2,1;2=y;10=x;b=2;a=1;");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"function pairs(o) { var e = Object.entries(o), r = ''; for (var i = 0; i < e.length; i++) r += e[i][0] + '=' + e[i][1] + ';'; return r; } Object.keys('ab').join() + Object.values('ab').join() + pairs('xy');\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "0,1a,b0=x;1=y;");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.keys(1).length;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "0");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"function pairs(o) { var e = Object.entries(o), r = ''; for (var i = 0; i < e.length; i++) r += e[i][0] + '=' + e[i][1] + ';'; return r; } var o = {get a() { delete this.b; return 1; }, b: 2, c: 3}; pairs(o);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "a=1;c=3;");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = {a: 1, get b() { Object.defineProperty(this, 'c', {enumerable: false}); return 2; }, c: 3}; Object.values(o).join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1,2");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.keys(undefined);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
}

TEST(Object, FromEntriesAndGroupBy) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"function pairs(o) { var e = Object.entries(o), r = ''; for (var i = 0; i < e.length; i++) r += e[i][0] + '=' + e[i][1] + ';'; return r; } var o = Object.fromEntries([['a', 1], ['b', 2], ['a', 3]]); pairs(o);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "a=3;b=2;");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.fromEntries([1]);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.fromEntries(null);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var closed = 0; var it = {[Symbol.iterator]: function () { return {next: function () { return {done: false, value: null}; }, return: function () { closed++; return {}; }}; }}; try { Object.fromEntries(it); } catch (e) {} closed;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var g = Object.groupBy([1, 2, 3, 4, 5], function (x, i) { return x % 2 ? 'odd' : 'even'; }); [Object.keys(g).join(), g.odd.join(), g.even.join(), Object.getPrototypeOf(g) === null].join(';');\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "odd,even;1,3,5;2,4;true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var closed = 0; var it = {[Symbol.iterator]: function () { return {next: function () { return {done: false, value: 1}; }, return: function () { closed++; return {}; }}; }}; try { Object.groupBy(it, function () { throw 1; }); } catch (e) {} closed;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.groupBy([], 1);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
}

TEST(Object, IntegrityLevels) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = {a: 1}; Object.freeze(o); [Object.isFrozen(o), Object.isSealed(o), Object.isExtensible(o)].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,true,false");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = {a: 1}; Object.seal(o); [Object.isFrozen(o), Object.isSealed(o), Object.isExtensible(o)].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "false,true,false");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = {a: 1}; Object.preventExtensions(o); [Object.isFrozen(o), Object.isSealed(o), Object.isExtensible(o)].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "false,false,false");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"[Object.isFrozen(1), Object.isSealed('a'), Object.isExtensible(1), Object.freeze(2), Object.seal(3), Object.preventExtensions(4)].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,true,false,2,3,4");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var a = [1, 2]; Object.freeze(a); [Object.isFrozen(a), Object.getOwnPropertyDescriptor(a, 'length').writable].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,false");
}

TEST(Object, PrototypeFunctions) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var p = {}; var o = Object.create(p); [Object.setPrototypeOf(o, null) === o, Object.getPrototypeOf(o)].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.setPrototypeOf(1, {});\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.setPrototypeOf({}, 1);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = Object.preventExtensions({}); Object.setPrototypeOf(o, {});\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var p = {}; var o = Object.create(Object.create(p)); [p.isPrototypeOf(o), o.isPrototypeOf(p), p.isPrototypeOf(1)].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,false,false");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = Object.defineProperty({a: 1}, 'b', {value: 2}); [o.propertyIsEnumerable('a'), o.propertyIsEnumerable('b'), o.propertyIsEnumerable('c')].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,false,false");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"({toString: function () { return 'mine'; }}).toLocaleString();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "mine");
}

TEST(Object, TheProtoAccessorAndDefineGetterFamily) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = {}; [o.__proto__ === Object.prototype, (1).__proto__ === Number.prototype].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var p = {z: 1}; var o = {}; o.__proto__ = p; [o.z, Object.getPrototypeOf(o) === p].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "1,true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = {}; o.__proto__ = 5; Object.getPrototypeOf(o) === Object.prototype;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = {}; o.__defineGetter__('a', function () { return 7; }); var d = Object.getOwnPropertyDescriptor(o, 'a'); [o.a, d.enumerable, d.configurable].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "7,true,true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var o = {}; var x; o.__defineSetter__('a', function (v) { x = v; }); o.a = 3; [x, o.a].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "3,");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"({}).__defineGetter__('a', 1);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var g = function () {}; var o = Object.create({__proto__: null, get a() { return 1; }}); [typeof o.__lookupGetter__('a'), o.__lookupSetter__('a'), o.__lookupGetter__('b')].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var d = Object.getOwnPropertyDescriptor(Object.prototype, '__proto__'); [d.get.name, d.set.name, d.enumerable, d.configurable].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "get __proto__,set __proto__,false,true");
}

TEST(Fundamental, TheBooleanPrototypeMethods) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"[true.toString(), false.valueOf(), new Boolean(1).toString(), Boolean.prototype.valueOf()].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,false,true,false");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Boolean.prototype.valueOf.call(1);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Boolean.prototype.toString.call({});\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"[Boolean.prototype.toString.name, Boolean.prototype.toString.length, typeof Boolean.prototype.toString].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "toString,0,function");
}

TEST(Fundamental, TheSymbolPrototypeMethodsAndDescription) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var s = Symbol('d'); [s.toString(), s.description, String(Symbol().toString()), Symbol().description, Symbol('').description].join('|');\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "Symbol(d)|d|Symbol()||");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var s = Symbol('v'); var o = Object(s); [o.valueOf() === s, s.valueOf() === s, o[Symbol.toPrimitive]('default') === s, o.description].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,true,true,v");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Symbol.prototype.toString.call('s');\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Symbol.prototype.valueOf.call(1);\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Symbol.prototype[Symbol.toStringTag] + Object.prototype.toString.call(Symbol());\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "Symbol[object Symbol]");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var d = Object.getOwnPropertyDescriptor(Symbol.prototype, 'description'); [d.get.name, d.set, d.enumerable, d.configurable].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "get description,,false,true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var d = Object.getOwnPropertyDescriptor(Symbol.prototype, Symbol.toPrimitive); [d.value.name, d.value.length, d.writable, d.enumerable, d.configurable].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "[Symbol.toPrimitive],1,false,false,true");
}

TEST(Fundamental, TheRegistryAndTheWellKnownSymbols) {
  // Node also has Symbol.dispose and Symbol.asyncDispose, which the 17th edition does not.
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var a = Symbol.for('x'), b = Symbol.for('x'); [a === b, a === Symbol('x'), Symbol.keyFor(a), Symbol.keyFor(Symbol('x')), Symbol.keyFor(Symbol.iterator), a.description].join('|');\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true|false|x|||x");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Symbol.for().description;\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "undefined");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Symbol.keyFor('x');\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"[String(Symbol.match), String(Symbol.matchAll), String(Symbol.replace), String(Symbol.search), String(Symbol.split), String(Symbol.isConcatSpreadable), String(Symbol.species)].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "Symbol(Symbol.match),Symbol(Symbol.matchAll),Symbol(Symbol.replace),Symbol(Symbol.search),Symbol(Symbol.split),Symbol(Symbol.isConcatSpreadable),Symbol(Symbol.species)");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.getOwnPropertyNames(Symbol).join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "length,name,prototype,for,keyFor,asyncIterator,hasInstance,isConcatSpreadable,iterator,match,matchAll,replace,search,species,split,toPrimitive,toStringTag,unscopables");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.getOwnPropertyNames(Symbol.prototype).join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "constructor,toString,valueOf,description");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.getOwnPropertyNames(Object).join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "length,name,prototype,assign,getOwnPropertyDescriptor,getOwnPropertyDescriptors,getOwnPropertyNames,getOwnPropertySymbols,hasOwn,is,preventExtensions,seal,create,defineProperties,defineProperty,freeze,getPrototypeOf,setPrototypeOf,isExtensible,isFrozen,isSealed,keys,entries,fromEntries,values,groupBy");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.getOwnPropertyNames(Object.prototype).join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "constructor,__defineGetter__,__defineSetter__,hasOwnProperty,__lookupGetter__,__lookupSetter__,isPrototypeOf,propertyIsEnumerable,toString,valueOf,__proto__,toLocaleString");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.getOwnPropertyNames(Boolean.prototype).join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "constructor,toString,valueOf");
}

TEST(Object, ALengthOfMinusZeroIsZero) {
  Machine m;
  EXPECT_EQ(Eval(m, "var a = [0, 1]; Object.defineProperties(a, {length: {value: -0}}); var b = []; Object.defineProperty(b, 'length', {value: -0}); [1 / a.length, 1 / b.length].join();"),
      "Infinity,Infinity");
}

TEST(Object, ALiteralKeyPastTheArrayIndicesIsTheSameKey) {
  Machine m;
  EXPECT_EQ(Eval(m, "var p = {'4294967295': 1, '9007199254740991': 2, '9007199254740992': 3}; [p['4294967295'], p[4294967295], '4294967295' in p, p[9007199254740991], p['9007199254740992']].join();"),
      "1,1,true,2,3");
  EXPECT_EQ(Eval(m, "var c = []; Object.defineProperties(c, {'4294967295': {value: 100}}); [c.hasOwnProperty('4294967295'), c.length, c[4294967295]].join();"),
      "true,0,100");
}

TEST(Object, AWriteThroughAPrimitiveSetsOnItsWrapperWithThePrimitiveAsReceiver) {
  Machine m;
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var s = 'ab'; s.a = 1; s['b'] = 2; var k = {toString: function () { return 'c'; }}; s[k] = 3; [typeof s.a, s.b, s.c].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "undefined,,");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var n = []; Object.defineProperty(Boolean.prototype, 'x', {set: function (v) { 'use strict'; n.push(typeof this, v); }, configurable: true}); true.x = 5; true['x'] = 6; var k = {toString: function () { return 'x'; }}; true[k] = 7; delete Boolean.prototype.x; n.join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "boolean,5,boolean,6,boolean,7");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"(function () { 'use strict'; true.y = 1; })();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"(function () { 'use strict'; true['y'] = 1; })();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"(function () { 'use strict'; var k = {toString: function () { return 'y'; }}; true[k] = 1; })();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"var k = {toString: function () { return 'zz'; }}; [delete 'ab'.zz, delete 'ab'['zz'], delete 'ab'[k]].join();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "true,true,true");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"(function () { 'use strict'; delete 'ab'.length; })();\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "THREW TypeError");
  EXPECT_EQ(Eval(m, "var r; try { r = String((0, eval)(\"Object.prototype.toString.call((function () { 'use strict'; return arguments; })());\")); } catch (e) { r = 'THREW ' + e.name; } r;"),
      "[object Arguments]");
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
