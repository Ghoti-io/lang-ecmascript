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

// The layer-1 fast paths of the built-ins (the `fast` column of src/builtins/builtins.def) against the general path.
//
// A fast path completes the call or declines before anything observable has happened. The differential runs each
// program twice, once as the engine runs it and once with the agent forced to the general path (slow paths only), and
// the two must end in the same value or the same error. A program in the table is chosen so that the fast path takes
// some of its calls and declines others (a receiver it must refuse, a chain that changes the answer, an own property
// that is an accessor), because a differential over calls the fast path always takes, or always declines, cannot see a
// disagreement. The fast path's own counter proves each half took the path the half is for.

#include <algorithm>
#include <string>
#include <vector>

#include "../script_machine.h"

#include "builtins/builtins.h"
#include "object/array.h"

using namespace glecma_test;

namespace {

struct Program {
  const char * name;
  const char * source;
  bool expect_taken; // the engine's run takes the fast path at least once
};

// Each program ends in a string that summarizes everything it observed.
const Program programs[] = {
    // String.prototype: a position or a pattern that needs a conversion declines, as does a receiver that is no string.
    {"string-units",
        "var r = '', t = 'a\\ud83d\\ude00\\u0101', p = [0, 1, 2, 3, 4, -1, -0.5, 1.9, NaN, Infinity, -Infinity, undefined, '1', null, 4294967296];"
        " for (var i = 0; i < p.length; i++) r += [t.charCodeAt(p[i]), t.codePointAt(p[i]), escape(t.charAt(p[i]))] + ';'; r + t.charCodeAt() + t.charAt() + 'x'.charCodeAt.call(12, 1);",
        true},
    {"string-parts",
        "var r = '', t = 'abcdef', p = [0, 1, 3, 6, 7, -1, -3, -6, -9, -0.5, 1.9, NaN, Infinity, -Infinity, undefined, '2', null];"
        " for (var i = 0; i < p.length; i++) for (var j = 0; j < p.length; j++) r += t.slice(p[i], p[j]) + ',' + t.substring(p[i], p[j]) + ';';"
        " r + t.slice() + t.substring() + 'x'.repeat(300).slice(1).length + 'x'.repeat(300).slice(290, 299) + 'x'.slice.call(true, 1);",
        true},
    {"string-index-of",
        "var r = '', t = 'abcabc', p = [0, 1, 3, 6, 7, -1, 1.9, NaN, Infinity, -Infinity, undefined, '4', null], q = ['a', 'c', '', 'bc', 'abcabcd', 1, undefined];"
        " for (var i = 0; i < p.length; i++) for (var j = 0; j < q.length; j++) r += t.indexOf(q[j], p[i]) + ','; r + 'undefined'.indexOf() + ('x'.repeat(300) + 'y').indexOf('y');",
        true},
    // Array.prototype.pop: a hole, an accessor, a prototype's element, an array that refuses and one that is not a plain one
    // decline. The runs of elements that a method moves in one step are not taken on the general path.
    {"array-pop",
        "var r = '', a = [1, , 3], s = [1, 2]; s[4000000000] = 5; r += [a.pop(), a.length, a.pop(), a.length, a.pop(), a.pop(), a.length, s.pop(), s.length].join() + '/';"
        " s.length = 2; r += [s.pop(), s.length] + '/'; var g = [1, 2]; Object.defineProperty(g, 1, {get: function () { r += 'g'; return 9; }, configurable: true}); r += g.pop() + g.length + '/';"
        " [Object.freeze([1]), Object.seal([1]), Object.defineProperty([1], 'length', {writable: false}), Object.preventExtensions([1])].forEach(function (x) { try { r += x.pop() + x.length; } catch (e) { r += e.name + x.length; } });"
        " Array.prototype[1] = 'p'; r += '/' + [1, , ].pop() + [].pop(); delete Array.prototype[1]; class A extends Array {} r += '/' + A.of(4, 5).pop() + Array.prototype.pop.call({length: 1, 0: 'o'}); r;",
        true},
    {"array-runs",
        "var r = '', a = []; for (var i = 0; i < 60; i++) a.push(i); a.copyWithin(3, 0); r += a.join(); a.copyWithin(0, 3); r += '/' + a.join(); a.shift(); a.unshift('u', 'v'); a.splice(5, 3, 'w'); a.splice(9, 1, 1, 2, 3); r += '/' + a.join();"
        " a.fill('f', 20, 50); delete a[30]; r += '/' + a.slice(5).join() + '/' + a.concat(a).length; Array.prototype[30] = 'P'; r += '/' + a.slice(3).join(); a.shift(); r += '/' + a.join(); delete Array.prototype[30];"
        " var z = Object.freeze(a.slice()); try { z.fill(0); } catch (e) { r += '/' + e.name; } Object.defineProperty(a, 40, {writable: false, value: 'ro'}); try { a.fill(1); } catch (e) { r += '/' + e.name + a.join(); } r + a.pop();",
        true},
    {"array-element-stores",
        "var r = '', a = [1, 2, , 4]; for (var i = 0; i < 6; i++) { a[i] = i * 2; } r += a.join() + a.length; var o = Object.freeze([1, 2]); o[0] = 5; r += o[0]; Object.defineProperty(a, 1, {set: function (v) { r += 's' + v; }}); a[1] = 7;"
        " a.length = 3; a[3] = 'x'; r += a.length; var t = [1, 2]; Object.defineProperty(t, 'length', {writable: false}); t[1] = 9; t[2] = 9; r += t.join() + t.length; r + a.pop() + [3].pop();",
        true},
    // Object.prototype.hasOwnProperty
    {"has-own-string-key",
        "var o = {a: 1, b: undefined}; [o.hasOwnProperty('a'), o.hasOwnProperty('b'), o.hasOwnProperty('c'),"
        " o.hasOwnProperty('toString')].join();",
        true},
    {"has-own-symbol-key",
        "var s = Symbol('s'), t = Symbol('t'), o = {}; o[s] = 1; [o.hasOwnProperty(s), o.hasOwnProperty(t),"
        " o.hasOwnProperty(Symbol.iterator)].join();",
        true},
    {"has-own-index-and-length",
        "var a = [1, 2]; var r = [a.hasOwnProperty('0'), a.hasOwnProperty('2'), a.hasOwnProperty('length'),"
        " a.hasOwnProperty(0), a.hasOwnProperty(5)]; r.join();",
        true},
    {"has-own-accessor-property",
        "var n = 0; var o = {get g() { n++; return 1; }}; var r = o.hasOwnProperty('g'); r + ':' + n;", true},
    {"has-own-key-with-script-tostring",
        "var log = []; var k = {toString() { log.push('k'); return 'a'; }}; var o = {a: 1};"
        " var r = o.hasOwnProperty(k); r + ':' + log.join();",
        false},
    {"has-own-primitive-receiver",
        "var h = Object.prototype.hasOwnProperty; [h.call('abc', 'length'), h.call('abc', '1'), h.call(5, 'x'),"
        " h.call(true, 'x')].join();",
        false},
    {"has-own-bad-receiver",
        "var h = Object.prototype.hasOwnProperty, r = []; try { h.call(undefined, 'a'); } catch (e) { r.push(e instanceof TypeError); }"
        " try { h.call(null, 'a'); } catch (e) { r.push(e instanceof TypeError); } r.join();",
        false},
    {"has-own-key-conversion-before-receiver",
        "var log = []; var k = {toString() { log.push('key'); return 'a'; }}; var h = Object.prototype.hasOwnProperty;"
        " try { h.call(undefined, k); } catch (e) { log.push(e instanceof TypeError); } log.join();",
        false},
    {"has-own-after-delete-and-redefine",
        "var o = {a: 1}; var r = [o.hasOwnProperty('a')]; delete o.a; r.push(o.hasOwnProperty('a'));"
        " Object.defineProperty(o, 'a', {value: 1}); r.push(o.hasOwnProperty('a')); r.join();",
        true},
    {"has-own-on-prototype-chain",
        "function F() {} F.prototype.inherited = 1; var f = new F(); f.own = 1;"
        " [f.hasOwnProperty('own'), f.hasOwnProperty('inherited'), 'inherited' in f].join();",
        true},
    // Array.prototype.indexOf and includes: elements from storage, and every shape a read would do more for.
    {"array-search",
        "var r = [], a = [1, 2, 3, 2, 'x', NaN, -0, , undefined, null], q = [2, 'x', NaN, 0, undefined, null, 4, {}, '2', 1n];"
        " var from = [undefined, 0, 2, -1, -100, 100, 1.9, -1.9, NaN, Infinity, -Infinity];"
        " for (var i = 0; i < q.length; i++) for (var j = 0; j < from.length; j++) r.push(a.indexOf(q[i], from[j]), a.includes(q[i], from[j]));"
        " r.push(a.indexOf(), a.includes(), [].indexOf(1), [].includes(undefined), [2].indexOf(2, '0'));"
        " r.push(1 / [2].indexOf(2, -0), 1 / [2].indexOf(2, -0.5), 1 / [2].indexOf(2, -1), 1 / [2].indexOf(2, 0.9));"
        " var g = [0, 1]; Object.defineProperty(g, 0, {get() { g[1] = 'late'; return 0; }}); r.push(g.indexOf('late'), g.includes(1));"
        " Array.prototype[7] = 'p'; r.push(a.indexOf('p'), a.includes('p')); delete Array.prototype[7];"
        " r.push(Array.prototype.indexOf.call({0: 'o', length: 1}, 'o'), ['a'.repeat(400)].indexOf('a'.repeat(400))); r.join();",
        true},
    // Object.keys: the keys storage lists, in their order, and the objects whose keys are not their storage's.
    {"object-keys",
        "var s = Symbol('s'), o = {b: 1, 2: 'two', a: 2, 0: 'z', [s]: 3}; Object.defineProperty(o, 'hidden', {value: 4});"
        " var r = [Object.keys(o).join(' '), Object.keys([9, , 9]).join(' '), Object.keys({}).length, Object.keys('ab').join(' '),"
        " Object.keys(5).length, Object.keys(new Proxy({p: 1}, {})).join(' '), Object.keys({get a() { throw 1; }, b: 1}).join(' '),"
        " Object.keys(function f() {}).length, Object.keys(new Uint8Array(3)).join(' ')];"
        " var many = {}; for (var i = 0; i < 200; i++) many['k' + i] = i; many[5] = 1; r.push(Object.keys(many).join(' '));"
        " try { Object.keys(null); } catch (e) { r.push(e.name); } r.join();",
        true},
    // Array.prototype.push
    {"push-one-value",
        "var a = []; var r = [a.push(1), a.push('x'), a.push(undefined)]; r.join() + '/' + a.join();", true},
    {"push-several-values",
        "var a = [1]; var r = a.push(2, 3, 4); r + '/' + a.join();", false},
    {"push-no-value", "var a = [1, 2]; var r = a.push(); r + '/' + a.join();", false},
    {"push-onto-a-long-array",
        "var a = []; for (var i = 0; i < 40; i++) a.push(i); a.length + '/' + a[39];", true},
    // The interpreter answers `a.push(x)` itself, so the built-in's own fast path is reached only by another kind of call.
    {"push-called-through-reflect",
        "var a = []; var r; for (var i = 0; i < 8; i++) r = Reflect.apply(Array.prototype.push, a, [i]); r + '/' + a.join();", true},
    {"push-sees-an-indexed-setter-on-the-prototype",
        "var log = []; Object.defineProperty(Array.prototype, '1', {set(v) { log.push('set ' + v); }, configurable: true});"
        " var a = [0]; var r = a.push('x'); var out = r + '/' + a.length + '/' + log.join(); delete Array.prototype[1]; out;",
        false},
    {"push-sees-an-indexed-value-on-object-prototype",
        "Object.prototype[2] = 'inherited'; var a = [0, 1]; var r = a.push('own'); var s = r + '/' + a.join();"
        " delete Object.prototype[2]; s;",
        false},
    {"push-onto-an-array-whose-length-is-read-only",
        "var a = [1, 2]; Object.defineProperty(a, 'length', {writable: false}); var r;"
        " try { r = a.push(3); } catch (e) { r = e instanceof TypeError; } r + '/' + a.length + '/' + a.join();",
        false},
    {"push-onto-an-object",
        "var o = {length: 2}; var r = Array.prototype.push.call(o, 'x'); r + '/' + o.length + '/' + o[2];", false},
    {"push-onto-a-primitive",
        "var r = []; try { Array.prototype.push.call(undefined, 1); } catch (e) { r.push(e instanceof TypeError); }"
        " r.push(Array.prototype.push.call('ab', 1) === undefined); r.join();",
        false},
    {"push-onto-an-array-with-an-accessor-length-prototype",
        "function A() {} A.prototype = []; var a = new A(); var r = a.push(1); r + '/' + a.length + '/' + a[0];", false},
    // The functions of numbers
    {"math-one-number",
        "var v = [0, -0, 0.5, -0.5, 1, -1, 1.5, 2.5, -2.5, 0.1, 5e-324, 1e-310, 65519.99, 65520, 1e300, -1e300, 4294967296.5, NaN,"
        " Infinity, -Infinity], names = ['abs', 'acos', 'acosh', 'asin', 'asinh', 'atan', 'atanh', 'cbrt', 'ceil', 'cos', 'cosh', 'exp', 'expm1', 'floor', 'fround', 'f16round', 'log', 'log1p', 'log10', 'log2', 'round', 'sign', 'sin', 'sinh', 'sqrt', 'tan', 'tanh', 'trunc'], out = '';"
        " for (var i = 0; i < names.length; i++) for (var j = 0; j < v.length; j++) { var r = Math[names[i]](v[j]);"
        " out += (Object.is(r, -0) ? '-0' : r) + ' '; } out;",
        true},
    {"math-two-numbers",
        "var v = [0, -0, 1, -1, 0.5, 3, -2, 1e200, NaN, Infinity, -Infinity], names = ['atan2', 'hypot', 'max', 'min', 'pow'], out = '';"
        " for (var k = 0; k < names.length; k++) for (var i = 0; i < v.length; i++) for (var j = 0; j < v.length; j++) {"
        " var r = Math[names[k]](v[i], v[j]); out += (Object.is(r, -0) ? '-0' : r) + ' '; } out;",
        true},
    {"math-other-counts-of-arguments",
        "[Math.max(), Math.min(), Math.hypot(), Math.max(3), Math.min(3), Math.hypot(-3), Math.max(1, 2, 3), Math.min(3, 2, 1),"
        " Math.hypot(1, 2, 2), Math.pow(2), Math.atan2(1), Math.sqrt(), Math.sqrt(4, 5), Math.pow(2, 3, 4)].join();",
        false},
    {"math-arguments-converted-in-order",
        "var log = []; function o(n) { return {valueOf() { log.push(n); return n; }}; }"
        " var r = [Math.pow(o(2), o(3)), Math.max(o(1), o(5)), Math.sqrt(o(9)), Math.atan2('0', 1), Math.abs('-4'), Math.floor(true),"
        " Math.ceil(null)]; r.join() + '/' + log.join();",
        false},
    {"math-refuses-a-bigint",
        "var r = []; var f = [() => Math.sqrt(4n), () => Math.max(1, 2n), () => Math.pow(2n, 2), () => isNaN(1n), () => isFinite(1n)];"
        " for (var i = 0; i < f.length; i++) { try { f[i](); r.push('none'); } catch (e) { r.push(e instanceof TypeError); } } r.join();",
        false},
    {"number-to-string",
        "var v = [0, -0, 1.5, 1e21, 1e-7, 123456789012345680000, 5e-324, NaN, Infinity, -Infinity], r = [];"
        " for (var i = 0; i < v.length; i++) { r.push(v[i].toString(), v[i].toString(undefined), v[i].toString(10), v[i].toString(16)); }"
        " r.push(new Number(7).toString()); r.join();",
        true},
    {"number-to-string-refusals",
        "var r = [], a = [1, 37, NaN, Infinity, 10.5, '10', null]; for (var i = 0; i < a.length; i++) {"
        " try { r.push((255).toString(a[i])); } catch (e) { r.push(e instanceof RangeError); } }"
        " try { Number.prototype.toString.call('1'); } catch (e) { r.push(e instanceof TypeError); } r.join();",
        false},
    {"number-to-fixed",
        "var v = [0, -0, 1.005, 2.5, -2.5, 1e20, 1e21, 5e-324, NaN, -Infinity], r = []; for (var i = 0; i < v.length; i++) {"
        " r.push(v[i].toFixed(), v[i].toFixed(undefined), v[i].toFixed(2), v[i].toFixed(100)); } r.push(new Number(7).toFixed(1)); r.join();",
        true},
    {"number-to-fixed-refusals",
        "var r = [], a = [-1, 101, Infinity, NaN, -0.5, 2.9, '1']; for (var i = 0; i < a.length; i++) {"
        " try { r.push((1.25).toFixed(a[i])); } catch (e) { r.push(e instanceof RangeError); } }"
        " try { Number.prototype.toFixed.call('1'); } catch (e) { r.push(e instanceof TypeError); } r.join();",
        false},
    {"global-number-functions",
        "var t = ['', ' 12px', '0x1F', '-0', '1e3', '.5', 'Infinityx', 'abc', '9007199254740993', '\\u00a07', '11'], r = [];"
        " for (var i = 0; i < t.length; i++) { var f = parseFloat(t[i]), n = parseInt(t[i]); r.push(Object.is(f, -0) ? '-0' : f,"
        " Object.is(n, -0) ? '-0' : n, parseInt(t[i], 2), parseInt(t[i], 16), parseInt(t[i], 36), parseInt(t[i], 1)); }"
        " r.push(isNaN(NaN), isNaN(1), isFinite(Infinity), isFinite(1)); r.join();",
        true},
    {"global-number-functions-that-convert",
        "[isNaN('x'), isNaN(undefined), isNaN(), isFinite('1'), isFinite(null), parseInt(15.9), parseInt('11', '2'), parseInt('11', 4294967298),"
        " parseInt('11', 2.9), parseInt('11', -1), parseFloat(1.50), parseFloat(), parseInt(null, 36)].join();",
        false},
    // RegExp.prototype.exec and test: every flag that moves lastIndex or shapes the result, every lastIndex the short cut takes and
    // some it does not, and objects that have been touched. A match longer than one step of the search declines.
    {"regexp-exec-test",
        R"JS(var out = [], p = ['a', '(?<x>a)(b)?', 'b*', '$', 'z'], f = ['', 'g', 'y', 'd', 'gy', 'iu'], at = [0, 1, 2, 3, 9, -1, -0, 1.5, '1'];
        var show = function (m) { return m === null ? 'null' : [m.index, m.input, m.length, m.join('-'), m.groups && m.groups.x,
            m.indices && m.indices.join(';')].join(); };
        for (var i = 0; i < p.length; i++) for (var j = 0; j < f.length; j++) for (var k = 0; k < at.length; k++) {
          var r = new RegExp(p[i], f[j]); r.lastIndex = at[k]; out.push(show(r.exec('abAab')), r.lastIndex);
          r.lastIndex = at[k]; out.push(r.test('abAab'), r.lastIndex, RegExp.lastMatch, RegExp.$1, RegExp.leftContext);
        }
        var long = 'a'.repeat(20000) + 'b', q = /a*b/g; out.push(q.exec(long)[0].length, q.lastIndex, /a*c/.test(long));
        out.join('|');)JS",
        true},
    // @@match and @@replace with g, and @@split: every flag, patterns that match empty, captures that take no part, limits that
    // fall inside the captures, pairs under u and not, a subject and a list longer than one step of the search.
    {"regexp-all",
        R"JS(var out = [], p = ['a', 'a*', '', '(a)(b)?', '(?<x>\\d+)', '$', '^', '\\b', '(?=a)', '(?<=a)', 'z', '\ud83d', '(\\d)|(,)'],
          f = ['', 'g', 'y', 'gy', 'u', 'gu', 'gd', 'm'], t = ['', 'a', 'aab,a1b22 ab', 'a\ud83d\ude00b\ude00', 'x\na'],
          l = [undefined, 0, 1, 2, 3, 4294967297, -1];
        var say = function (v) { return v === null ? 'null' : typeof v === 'string' ? v : v.length + ':' + v.join('^'); };
        var st = function () { return [RegExp.lastMatch, RegExp.$1, RegExp.$2, RegExp.leftContext, RegExp.rightContext].join(); };
        var from = typeof FROM === 'number' ? FROM : 0, to = typeof TO === 'number' ? TO : p.length;
        for (var i = from; i < to; i++) for (var j = 0; j < f.length; j++) for (var k = 0; k < t.length; k++) {
          var r = new RegExp(p[i], f[j]); r.lastIndex = 2;
          out.push(say(t[k].match(r)), r.lastIndex, st()); r.lastIndex = 1;
          out.push(t[k].replace(r, '[$&$1$2$<x>]'), r.lastIndex, st());
          out.push(t[k].replace(r, function () { return arguments.length + '/' + arguments[0]; }), st());
          for (var n = 0; n < l.length; n++) { /a/.test('a'); out.push(say(t[k].split(r, l[n])), st()); }
        }
        if (to === p.length) {
          var long = 'ab'.repeat(3000); out.push(long.match(/b/g).length, long.replace(/a/g, '').length, long.split(/b/).length,
            long.split(/(a)/, 77).length, ('a'.repeat(9000) + 'b').split(/b/).join('+').length);
        }
        out.join('|');)JS",
        true},
    {"regexp-all-touched",
        R"JS(var out = [], say = function (g) { try { out.push(String(g())); } catch (e) { out.push(e.name); } };
        var a = /a/g; Object.freeze(a); say(function () { return 'a'.match(a); }); say(function () { return 'a'.replace(a, 'b'); });
        say(function () { return 'bab'.split(a); });
        var b = /a/g; b.exec = function () { return null; }; say(function () { return 'a'.match(b); });
        var c = /a/g; Object.defineProperty(c, 'flags', {value: ''}); say(function () { return 'aa'.match(c).index; });
        var d = /a/; d.constructor = {[Symbol.species]: function (p, f) { out.push('species ' + f); return new RegExp('b', f); }};
        say(function () { return 'abc'.split(d); });
        var e = /a/g; say(function () { return 'aaa'.replace(e, function () { e.compile('b'); return 'x'; }); });
        say(function () { return 'abab'.split(/b/, {valueOf: function () { return 1; }}); });
        say(function () { return 'abab'.split(/b/, '1'); });
        var real = RegExp.prototype.exec; RegExp.prototype.exec = function (s) { out.push('mine'); return real.call(this, s); };
        say(function () { return 'aa'.match(/a/g); }); RegExp.prototype.exec = real;
        say(function () { class R extends RegExp {} return ['aa'.match(new R('a', 'g')), 'aba'.split(new R('b'))]; });
        out.join('|');)JS",
        true},
    {"regexp-touched",
        R"JS(var out = [], say = function (g) { try { out.push(g()); } catch (e) { out.push(e.name); } };
        var a = /a/g; Object.freeze(a); say(function () { return a.test('a'); }); say(function () { return a.exec('b'); });
        var b = /a/; Object.freeze(b); say(function () { return b.test('a') + b.exec('xa').index; });
        var c = /a/; c.exec = function () { return null; }; say(function () { return c.test('a'); });
        var d = /a/; d.extra = 1; say(function () { return d.test('a'); });
        class R extends RegExp {} var e = new R('a', 'g'); say(function () { return [e.test('aa'), e.exec('aa').index, e.lastIndex]; });
        var real = RegExp.prototype.exec; RegExp.prototype.exec = function (s) { out.push('mine ' + s); return real.call(this, s); };
        say(function () { return /a/.test('a'); }); RegExp.prototype.exec = real; say(function () { return /a/.test('a'); });
        say(function () { return /a/.test(); }); say(function () { return /undefined/.test(); }); say(function () { return /1/.test(1); });
        say(function () { return RegExp.prototype.test.call({exec: function () { return {}; }}, 'a'); });
        say(function () { return RegExp.prototype.exec.call({}, 'a'); }); out.join('|');)JS",
        true},
};

struct Result {
  std::string text;
  uint64_t taken = 0;
};

Result run(const Program & p, bool general_only) {
  Machine m;
  glecma_agent_set_slow_paths_only(m.w.agent, general_only);
  Ran r = m.Run(p.source);
  Result out;
  out.text = r.result == GRCORE_OK ? "value " + r.text : "threw " + m.ThrownText(r.thrown);
  out.taken = glecma_builtins_fast_taken(m.w.agent);
  return out;
}

// The programs of RegExp run a great many matches each, so they are tests of their own, which the arms can share between
// shards; the others are one.
bool of_regexp(const Program & p) {
  return std::string(p.name).rfind("regexp-", 0) == 0;
}

uint64_t both_paths(const Program & p) {
  Result fast = run(p, false), general = run(p, true);
  EXPECT_EQ(fast.text, general.text) << p.name;
  EXPECT_EQ(general.taken, 0u) << p.name << ": a fast path ran with the agent set to the general path only";
  if (p.expect_taken) {
    EXPECT_GT(fast.taken, 0u) << p.name << ": the fast path took no call, so the differential saw nothing";
  }
  return fast.taken;
}

// A test of TEST_P: a program, or the part of regexp-all that runs some of its patterns (the program reads FROM and TO).
struct Part {
  std::string name, source;
  bool expect_taken;
};

// The test's name is what GoogleTest prints of a part; the bytes of the struct, its padding among them, are not.
void PrintTo(const Part & part, std::ostream * os) {
  *os << part.name;
}

// regexp-all collects some thousands of times more often than the rest when every allocation collects, so each of its first
// patterns is a test of its own, and the last test takes whatever patterns remain.
constexpr int kRegExpAllAlone = 12;

std::vector<Part> regexp_parts() {
  std::vector<Part> out;
  for (const Program & p : programs) {
    if (!of_regexp(p)) {
      continue;
    }
    std::string name = p.name;
    std::replace(name.begin(), name.end(), '-', '_');
    if (std::string(p.name) != "regexp-all") {
      out.push_back({name, p.source, p.expect_taken});
      continue;
    }
    for (int i = 0; i < kRegExpAllAlone; i++) {
      const std::string from = std::to_string(i);
      out.push_back({name + "_" + from, "var FROM = " + from + ", TO = FROM + 1;\n" + p.source, p.expect_taken});
    }
    out.push_back({name + "_rest", "var FROM = " + std::to_string(kRegExpAllAlone) + ";\n" + p.source, p.expect_taken});
  }
  return out;
}

class BuiltinFastRegExp : public testing::TestWithParam<Part> {};

}  // namespace

TEST(BuiltinFast, EveryProgramEndsTheSameOnBothPaths) {
  uint64_t engaged = 0;
  for (const Program & p : programs) {
    if (!of_regexp(p)) {
      engaged += both_paths(p);
    }
  }
  EXPECT_GT(engaged, 50u);
}

TEST_P(BuiltinFastRegExp, EndsTheSameOnBothPaths) {
  const Part & part = GetParam();
  both_paths({part.name.c_str(), part.source.c_str(), part.expect_taken});
}

INSTANTIATE_TEST_SUITE_P(Programs, BuiltinFastRegExp, testing::ValuesIn(regexp_parts()),
    [](const testing::TestParamInfo<Part> & info) { return info.param.name; });

// The programs fix the answers too: a table that only compared two runs of one wrong answer would pass.
TEST(BuiltinFast, TheAnswersAreTheSpecificationsOwn) {
  struct Case {
    const char * name;
    const char * answer;
  };
  const Case cases[] = {
      {"has-own-string-key", "value true,true,false,false"},
      {"has-own-symbol-key", "value true,false,false"},
      {"has-own-index-and-length", "value true,false,true,true,false"},
      {"has-own-accessor-property", "value true:0"},
      {"has-own-key-with-script-tostring", "value true:k"},
      {"has-own-primitive-receiver", "value true,true,false,false"},
      {"has-own-bad-receiver", "value true,true"},
      {"has-own-key-conversion-before-receiver", "value key,true"},
      {"push-one-value", "value 1,2,3/1,x,"},
      {"push-several-values", "value 4/1,2,3,4"},
      {"push-no-value", "value 2/1,2"},
      {"push-onto-a-long-array", "value 40/39"},
      {"push-called-through-reflect", "value 8/0,1,2,3,4,5,6,7"},
      {"push-sees-an-indexed-setter-on-the-prototype", "value 2/2/set x"},
      {"push-sees-an-indexed-value-on-object-prototype", "value 3/0,1,own"},
      {"push-onto-an-array-whose-length-is-read-only", "value true/2/1,2"},
      {"push-onto-an-object", "value 3/3/x"},
      {"math-other-counts-of-arguments", "value -Infinity,Infinity,0,3,3,3,3,1,3,NaN,NaN,NaN,2,8"},
      {"math-arguments-converted-in-order", "value 8,5,3,0,4,1,0/2,3,1,5,9"},
      {"math-refuses-a-bigint", "value true,true,true,true,true"},
      {"number-to-string-refusals", "value true,true,true,true,255,255,true,true"},
      {"number-to-fixed-refusals", "value true,true,true,1,1,1.25,1.3,true"},
      {"global-number-functions-that-convert", "value true,true,true,true,true,15,3,3,3,NaN,1.5,NaN,1112745"},
  };
  for (const Case & c : cases) {
    const Program * found = nullptr;
    for (const Program & p : programs) {
      if (std::string(p.name) == c.name) {
        found = &p;
      }
    }
    ASSERT_NE(found, nullptr) << c.name;
    EXPECT_EQ(run(*found, false).text, c.answer) << c.name;
  }
}

// Object.preventExtensions is not built yet, so the differential has no non-extensible array to push onto; the condition
// is tested on the model's own predicate until it is (it moves into the differential with that built-in).
TEST(BuiltinFast, ANonExtensibleReceiverIsDeclined) {
  Machine m;
  GLECMA_Agent * a = m.w.agent;
  GLECMA_Handle array = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_intrinsic(a, m.realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &proto, nullptr, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_array_create(a, 0, proto, &array, nullptr), GLECMA_OK);
  EXPECT_TRUE(glecma_object_fast_append_ok(a, get(a, array)));
  ASSERT_EQ(glecma_object_prevent_extensions(a, array, nullptr), GLECMA_OK);
  EXPECT_FALSE(glecma_object_fast_append_ok(a, get(a, array)));
  glecma_agent_set_slow_paths_only(a, true);
  GLECMA_Handle other = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_array_create(a, 0, proto, &other, nullptr), GLECMA_OK);
  EXPECT_FALSE(glecma_object_fast_append_ok(a, get(a, other))) << "slow paths only declines everything";
}

// Fills the stack below its caller with one handle. What it leaves is what a local of the next call that is not initialized
// holds.
[[gnu::noinline]] void paint(GLECMA_Handle handle) {
  volatile GLECMA_Handle below[8192];
  for (volatile GLECMA_Handle & b : below) {
    b = handle;
  }
}

// A local descriptor that starts with leftover bytes of the stack can hold the handle of a live value, and preparing it
// clears that value: the array pushed onto was lost so, where the bytes happened to be its handle. Here they always are.
TEST(BuiltinFast, LeftoverBytesOfTheStackAreNotHandles) {
  Machine m;
  GLECMA_Agent * a = m.w.agent;
  GLECMA_Handle array = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE, value = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_intrinsic(a, m.realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &proto, nullptr, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_array_create(a, 0, proto, &array, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_handle_new(a, glecma_number(7), &value, nullptr), GLECMA_OK);
  for (GLECMA_Handle live : {array, value}) {
    uint32_t before = 0, after = 0;
    ASSERT_EQ(glecma_array_length(a, array, &before, nullptr), GLECMA_OK);
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    ASSERT_EQ(glecma_outcome_prepare(a, &out, nullptr), GLECMA_OK);
    bool taken = false;
    paint(live);
    EXPECT_EQ(glecma_array_fast_push(a, array, value, &taken, &out, nullptr), GLECMA_OK);
    EXPECT_TRUE(taken);
    EXPECT_TRUE(glecma_value_is_array(a, get(a, array))) << "the receiver's handle was cleared";
    EXPECT_TRUE(glecma_value_is_number(get(a, value))) << "the value's handle was cleared";
    paint(live);
    ASSERT_EQ(glecma_array_length(a, array, &after, nullptr), GLECMA_OK);
    EXPECT_EQ(after, before + 1);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
