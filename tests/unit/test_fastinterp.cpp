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

// The fast paths of the instructions (src/interp/fastops.inc) against the general path.
//
// Each program runs twice, once as the engine runs it and once with the agent set to take the slow paths only, and the
// two must end in the same value or the same error. Each program is written so that an instruction's fast path takes
// some executions and declines others, with one line for each condition that declines: a differential over executions
// that all go one way cannot see a disagreement. The programs end in a string of everything they observed, and their
// answers are pinned by a second test, so that two runs of one wrong answer do not pass.

#include <string>

#include "../script_machine.h"

using namespace glecma_test;

namespace {

struct Program {
  const char * name;
  const char * source;
  const char * answer; // what both runs end in, without the "value " in front
  const char * before = nullptr; // a script run first, whose bindings this one only finds at run time
};

const Program programs[] = {
    {"named-reads",
        R"JS(var r = [], o = {a: 1, b: undefined}; var c = Object.create(o); var g = 0;
        Object.defineProperty(o, 'g', {get() { g++; return this === c ? 'child' : 'self'; }});
        var p = new Proxy({x: 5}, {get(t, k) { r.push('trap ' + String(k)); return t[k]; }});
        var f = Object.freeze({z: 3});
        for (var i = 0; i < 3; i++) r.push(o.a, o.b, o.missing, c.a, c.g, o.g, p.x, f.z);
        var u; try { u.a; } catch (e) { r.push(e.name); } try { null.a; } catch (e) { r.push(e.name); }
        r.push(g, [1, 2].length, 'abc'.length, new Int8Array(4).length, ({length: 9}).length);
        r.join())JS",
        "trap x,1,,,1,child,self,5,3,trap x,1,,,1,child,self,5,3,trap x,1,,,1,child,self,5,3,TypeError,TypeError,6,2,3,4,9"},
    {"reads-of-primitives",
        R"JS(var r = [], names = [String, Number, Boolean, Symbol, BigInt];
        for (var i = 0; i < names.length; i++) {
          Object.defineProperty(names[i].prototype, 'sloppy', {configurable: true, get: function () { return typeof this; }});
          Object.defineProperty(names[i].prototype, 'strict', {configurable: true, get: function () { 'use strict'; return typeof this; }});
          names[i].prototype.data = 'd' + i;
        }
        var v = ['s', 1, true, Symbol('y'), 2n];
        for (var k = 0; k < 2; k++) for (var j = 0; j < v.length; j++) r.push(v[j].sloppy, v[j].strict, v[j].data, v[j]['data'], v[j].nothing);
        r.push('abc'[1], 'abc'[3], 'abc'['length'], 'abc'['charAt'].name, 'abc'.constructor === String, (1).toFixed.name);
        String.prototype[5] = 'five'; r.push('ab'[5], 'abcdefg'[5]); r.join())JS",
        "object,string,d0,d0,,object,number,d1,d1,,object,boolean,d2,d2,,object,symbol,d3,d3,,object,bigint,d4,d4,,"
        "object,string,d0,d0,,object,number,d1,d1,,object,boolean,d2,d2,,object,symbol,d3,d3,,object,bigint,d4,d4,,"
        "b,,3,charAt,true,toFixed,five,f"},
    {"named-stores",
        R"JS(var r = [], o = {a: 1}; o.a = 2; o.b = 3; r.push(o.a, o.b, Object.keys(o).join(' '));
        var log = []; var proto = {set s(v) { log.push('set ' + v); }}; Object.defineProperty(proto, 'ro', {value: 7});
        var c = Object.create(proto); c.s = 1; c.ro = 2; c.own = 4; r.push(c.ro, c.own, Object.keys(c).join(' '));
        (function () { 'use strict'; try { c.ro = 3; } catch (e) { r.push(e.name); } })();
        var f = Object.freeze({z: 1}); f.z = 2; f.y = 2; r.push(f.z, f.y);
        var n = Object.preventExtensions({q: 1}); n.q = 5; n.w = 1; r.push(n.q, n.w);
        var p = new Proxy({}, {set(t, k, v) { log.push('trap ' + k); t[k] = v; return true; }}); p.m = 1; r.push(p.m);
        var a = [1]; a.tag = 't'; a.length = 0; r.push(a.length, a.tag);
        var child = Object.create(p); child.n = 8; r.push(child.n);
        var u; try { u.a = 1; } catch (e) { r.push(e.name); }
        var t = 'str'; t.x = 1; r.push(t.x); (function () { 'use strict'; try { t.x = 1; } catch (e) { r.push(e.name); } })();
        r.concat(log).join())JS",
        "2,3,a b,7,4,own,TypeError,1,,5,,1,0,t,8,TypeError,,TypeError,set 1,trap m,trap n"},
    {"global-bindings",
        R"JS(var r = []; var v = 1; let l = 2; const c = 3; globalThis.plain = 4;
        Object.defineProperty(globalThis, 'acc', {configurable: true, get() { return 'got'; }, set(x) { r.push('set ' + x); }});
        Object.defineProperty(globalThis, 'ro', {configurable: true, value: 'ro', writable: false});
        for (var i = 0; i < 2; i++) { r.push(v, l, c, plain, acc, ro, typeof nothing, typeof l); v = v + 1; l = l + 1; plain = plain + 1; acc = i; }
        ro = 'x'; r.push(ro); (function () { 'use strict'; try { ro = 'y'; } catch (e) { r.push(e.name); } })();
        try { c = 9; } catch (e) { r.push(e.name); }
        try { nothing; } catch (e) { r.push(e.name); }
        (function () { 'use strict'; try { nowhere = 1; } catch (e) { r.push(e.name); } })();
        Object.prototype.inherited = 'i'; r.push(inherited); inherited = 'own'; r.push(inherited, Object.prototype.inherited);
        delete Object.prototype.inherited;
        function early() { return late; } try { early(); r.push('none'); } catch (e) { r.push(e.name); } let late = 'L';
        r.push(early());
        implicit = 5; r.push(implicit, delete globalThis.implicit, typeof implicit);
        r.join())JS",
        "1,2,3,4,got,ro,undefined,number,set 0,2,3,3,5,got,ro,undefined,number,set 1,ro,TypeError,TypeError,"
        "ReferenceError,ReferenceError,i,own,i,ReferenceError,L,5,true,undefined"},
    // Bindings another script declared, which this one's code only finds when it runs.
    {"another-scripts-bindings",
        R"JS(var r = [];
        for (var i = 0; i < 2; i++) { try { sealed = 9; } catch (e) { r.push(e.name); } open_ = open_ + 1; r.push(sealed, open_, shared); shared = shared + 1; }
        try { r.push(early); } catch (e) { r.push(e.name); } try { early = 1; } catch (e) { r.push(e.name); }
        r.join())JS",
        "TypeError,3,2,5,TypeError,3,3,6,ReferenceError,ReferenceError",
        "const sealed = 3; let open_ = 1; var shared = 5; this.done = 1; (function () { throw 0; })(); let early = 0;"},
    {"keyed",
        R"JS(var r = [], a = [1, , 3], s = Symbol('k'), o = {x: 1}; o[s] = 2;
        Array.prototype[1] = 'proto';
        for (var i = 0; i < 4; i++) r.push(a[i]);
        delete Array.prototype[1];
        r.push(a[1], a[-1], a[1.5], a['1'], a['0'], a['length'], a[-0], a[4294967295], o['x'], o[s], o[0], o['']);
        a[1] = 2; a[3] = 4; a[5] = 6; r.push(a.length, a.join(' '));
        a[-1] = 'm'; a[1.5] = 'h'; a['2'] = 'two'; r.push(a.length, a[2], a[-1], a[1.5], Object.keys(a).join(' '));
        var log = []; Object.defineProperty(Array.prototype, '6', {set(v) { log.push('set ' + v); }, configurable: true});
        a[6] = 'z'; r.push(a.length, a[6]); delete Array.prototype[6];
        var w = [1]; Object.defineProperty(w, 'length', {writable: false}); w[1] = 2; r.push(w.length, w[1]);
        (function () { 'use strict'; try { w[1] = 2; } catch (e) { r.push(e.name); } })();
        var so = new String('xy'); r.push(so[1], so[2], so.length, so['1']); var um = {}; um['1'] = 'one'; r.push(um[1], um['1']);
        var f = Object.freeze([1]); f[0] = 9; f[1] = 9; r.push(f.join(), f.length);
        var h = []; Object.preventExtensions(h); h[0] = 1; r.push(h.length);
        o[0] = 'zero'; o[s] = 3; o['y'] = 4; r.push(o[0], o[s], o.y);
        var t = new Uint8Array(2); t[0] = 257; t[2] = 1; r.push(t[0], t[2], t['length']);
        var k = 'ab'; r.push(k[0], k[s]); k[0] = 'q'; r.push(k);
        r.concat(log).join())JS",
        "1,proto,3,,,,,,1,3,1,,1,2,,,6,1 2 3 4  6,6,two,m,h,0 1 2 3 5 -1 1.5,6,,1,,TypeError,y,,2,y,one,one,1,1,0,zero,3,4,1,,2,a,,ab,set z"},
    {"calls",
        R"JS(var r = [];
        function add(a, b) { return a + b; }
        var arrow = (x) => this === globalThis ? x : 'not global';
        var o = {m(a) { return this === o && a; }, get g() { return 'g'; }};
        function sloppy() { return this === globalThis; }
        function strict() { 'use strict'; return this; }
        function uses() { return this; }
        function keeps(a) { return keeps.arguments.length + ':' + a; }
        function args() { return arguments.length; }
        function rest(a, ...b) { return a + '|' + b.join(' '); }
        function named(a, b) { return arguments.length + '' + arguments[0]; }
        function* gen() { yield 1; }
        async function later() { return 1; }
        class C { constructor() {} static s(x) { return x; } }
        var bound = add.bind(null, 10);
        for (var i = 0; i < 3; i++) {
          r.push(add(i, 1), add(i), add(i, 1, 2), arrow(i), o.m(i), sloppy(), strict(), strict.call(5), typeof uses.call(5),
              typeof uses(), keeps(1), keeps(1, 2), keeps(), args(1, 2), rest(1, 2, 3), gen().next().value,
              typeof later().then, C.s(i), bound(i), Math.max(i, 1), 'abc'.charCodeAt(i), 'abc'.codePointAt(i + 2), named(i));
        }
        try { C(); } catch (e) { r.push(e.name); }
        try { var n = 1; n(); } catch (e) { r.push(e.name); }
        try { o.nothing(); } catch (e) { r.push(e.name); }
        function down() { return down(); } try { down(); } catch (e) { r.push(e.name); }
        function outer() { var seen = 1; function inner(d) { return d ? inner(d - 1) + seen : 0; } return inner(5); }
        r.push(outer(), outer());
        r.join())JS",
        "1,NaN,1,not global,0,true,,5,object,object,1:1,2:1,0:undefined,2,1|2 3,1,function,0,10,1,97,99,10,"
        "2,NaN,2,not global,1,true,,5,object,object,1:1,2:1,0:undefined,2,1|2 3,1,function,1,11,1,98,,11,"
        "3,NaN,3,not global,2,true,,5,object,object,1:1,2:1,0:undefined,2,1|2 3,1,function,2,12,2,99,,12,"
        "TypeError,TypeError,TypeError,RangeError,5,5"},
    {"built-in-calls",
        R"JS(var r = [], p = [0, 1, 2, -1, -0.5, 1.9, NaN, Infinity, undefined, '1', null], t = 'a\ud83d\ude00z';
        var at = t.charCodeAt, cp = t.codePointAt;
        for (var i = 0; i < p.length; i++) r.push(t.charCodeAt(p[i]), t.codePointAt(p[i]));
        r.push(t.charCodeAt(), t.codePointAt(), t.charCodeAt(1, 2));
        try { at(0); } catch (e) { r.push(e.name); } r.push(cp.call(123, 1));
        r.push(Math.max(1, 2, 3), Math.abs(-1), Math.abs('-2'), Math.abs(), Math.abs(-1, 2), Math.sqrt(16), Math.pow(2, 10), Math.pow(2),
            Math.max(1, 2), Math.max(), Math.floor(-1.5), Object.is(Math.round(-0.4), -0), Math.sign(-3), isNaN(1),
            isNaN('x'), Number.isInteger(1.5), Number.isFinite(1));
        var real = Math.abs; Math.abs = function () { return 'mine'; }; r.push(Math.abs(-1)); Math.abs = real;
        r.push(Math.abs(-1)); r.join())JS",
        "97,97,55357,128512,56832,56832,NaN,,97,97,55357,128512,97,97,NaN,,97,97,55357,128512,97,97,97,97,55357,TypeError,50,"
        "3,1,2,NaN,1,4,1024,NaN,2,-Infinity,-2,true,-1,false,true,false,true,mine,1"},
    {"for-of",
        R"JS(var r = [], a = [1, , 3];
        Array.prototype[1] = 'proto'; for (var x of a) r.push(x); delete Array.prototype[1];
        for (x of a) r.push(x);
        var g = [1, 2, 3]; for (x of g) { r.push(x); if (g.length < 6) g.push(x + 10); }
        var s = [1, 2, 3, 4]; for (x of s) { r.push(x); s.length = 2; }
        var h = [1, 2]; Object.defineProperty(h, 1, {get() { return 'got'; }}); for (x of h) r.push(x);
        var it = [1, 2].values(); for (x of it) r.push(x); r.push(it.next().done); for (x of it) r.push('again');
        var keys = [5, 6].keys(); for (x of keys) r.push(x);
        var pairs = [7].entries(); for (x of pairs) r.push(x.join(':'));
        var t = new Uint8Array([8, 9]); for (x of t) r.push(x);
        var proto = Object.getPrototypeOf([].values()), real = proto.next, n = 0;
        proto.next = function () { n++; return real.call(this); }; for (x of [1, 2]) r.push(x); proto.next = real; r.push(n);
        var ks = []; for (x of ['p', 'q'].keys()) ks.push(x); r.push(ks.join(''));
        var own = [1, 2].values(); own.next = function () { return {done: true}; }; for (x of own) r.push('never');
        var object = {0: 'a', length: 1}; object[Symbol.iterator] = Array.prototype.values; for (x of object) r.push(x);
        for (x of 'ab') r.push(x); for (x of new Set([1])) r.push(x);
        var first; [first] = [4, 5]; r.push(first, [...[1, , 2]].join(' '));
        r.join())JS",
        "1,proto,3,1,,3,1,2,3,11,12,13,1,2,1,got,1,2,true,0,1,0:7,8,9,1,2,3,01,a,a,b,1,4,1  2"},
    {"spread",
        R"JS(var r = [], a = [1, 2, 3], h = [1, , 3];
        r.push([...a].join(), [0, ...a, 4].join(), [...[]].length, [...a, ...h, ...a].join());
        var c = [...h]; r.push(1 in c, c.length, typeof c[1]); r.push([...[, 'x', ,]].length);
        var big = []; for (var i = 0; i < 300; i++) big[i] = i; var b = [...big, ...big]; r.push(b.length, b[299], b[300], b[599]);
        var g = [1]; Object.defineProperty(g, 0, {get() { return 'got'; }, configurable: true}); r.push([...g].join());
        Array.prototype[1] = 'proto'; r.push([...h].join()); delete Array.prototype[1];
        var own = [1, 2]; own[Symbol.iterator] = function () { return ['mine'].values(); }; r.push([...own].join());
        var values = Array.prototype[Symbol.iterator];
        Array.prototype[Symbol.iterator] = function () { return values.call(['other']); }; r.push([...a].join());
        Array.prototype[Symbol.iterator] = values;
        var proto = Object.getPrototypeOf([].values()), real = proto.next, n = 0;
        proto.next = function () { n++; return real.call(this); }; r.push([...[5, 6]].join(), n); proto.next = real;
        r.push([...'ab'].join(), [...new Set([1, 1, 2])].join(), [...[7, 8].keys()].join());
        r.join(';'))JS",
        "1,2,3;0,1,2,3,4;0;1,2,3,1,,3,1,2,3;true;3;undefined;3;600;299;0;299;got;1,proto,3;mine;other;5,6;3;a,b;1,2;0,1"},
    {"searches",
        R"JS(var r = [], a = [1, 2, 3, 2, 'x', NaN, 0, , undefined, null];
        var needles = [2, 'x', NaN, -0, undefined, null, 4, {}, '2'];
        for (var n of needles) r.push(a.indexOf(n), a.includes(n));
        for (var f of [0, 2, -1, -100, 100, 1.9, -1.9, NaN, Infinity, -Infinity, undefined]) r.push(a.indexOf(2, f), a.includes(2, f));
        r.push(a.indexOf(2, '2'), a.indexOf(2, {valueOf() { return 2; }}), a.indexOf(), a.includes());
        var g = [0, 1]; Object.defineProperty(g, 0, {get() { g[1] = 'late'; return 0; }}); r.push(g.indexOf('late'), g.includes(1));
        Array.prototype[7] = 'proto'; r.push(a.indexOf('proto'), a.includes('proto')); delete Array.prototype[7];
        r.push([].indexOf(1), [].includes(undefined), Array.prototype.indexOf.call({0: 'o', length: 1}, 'o'));
        var w = 'a'.repeat(400); r.push(['b', w].indexOf('a'.repeat(400)), [1n, 2n].includes(2n), ['ab'].indexOf('a' + 'b'));
        r.join())JS",
        nullptr},
    {"keys",
        R"JS(var r = [], s = Symbol('s');
        var o = {b: 1, 2: 'two', a: 2, 0: 'z', [s]: 3}; Object.defineProperty(o, 'hidden', {value: 4});
        r.push(Object.keys(o).join(' '), Object.keys(o).length, Object.keys([9, , 9]).join(' '), Object.keys({}).length);
        var k = Object.keys(o); r.push(Array.isArray(k), Object.getPrototypeOf(k) === Array.prototype, o.b = 5, k.push('n'));
        r.push(Object.keys('ab').join(' '), Object.keys(5).length, Object.keys(new Proxy({p: 1}, {})).join(' '));
        var g = {get a() { throw new Error('read'); }, b: 1}; r.push(Object.keys(g).join(' '));
        var many = {}; for (var i = 0; i < 200; i++) many['k' + i] = i; many[5] = 1; var mk = Object.keys(many);
        r.push(mk.length, mk[0], mk[1], mk[200]);
        try { Object.keys(null); } catch (e) { r.push(e.constructor.name); }
        r.join())JS",
        "0 2 b a,4,0 2,0,true,true,5,5,0 1,0,p,a b,201,5,k0,k199,TypeError"},
    {"apply",
        R"JS(var r = [];
        function all() { var o = []; for (var i = 0; i < arguments.length; i++) o.push(arguments[i] === undefined ? 'u' : arguments[i]); return this.t + ':' + o.join(); }
        var me = {t: 'me'};
        r.push(all.apply(me, [1, 2, 3]), all.apply(me, [1, , 3]), all.apply(me, []), all.apply(me), all.apply(me, null));
        var g = [1, 2]; Object.defineProperty(g, 0, {get() { g[1] = 'late'; return 'got'; }}); r.push(all.apply(me, g));
        Array.prototype[0] = 'proto'; r.push(all.apply(me, [, 2])); delete Array.prototype[0];
        r.push(all.apply(me, {0: 'o', length: 1}), Math.max.apply(null, [4, 9, 2]), String.fromCodePoint.apply(null, [65, 66]));
        var big = []; for (var i = 0; i < 2000; i++) big[i] = 65; r.push(String.fromCharCode.apply(null, big).length);
        var real = big.length = 100000; try { all.apply(me, big); } catch (e) { r.push(e.constructor.name); }
        r.join(';'))JS",
        "me:1,2,3;me:1,u,3;me:;me:;me:;me:got,late;me:proto,2;me:o;9;AB;2000;RangeError"},
    {"pushes",
        R"JS(var r = [], a = [];
        for (var i = 0; i < 40; i++) a.push(i); r.push(a.length, a[39], a.push('x'), a.push(1, 2), a.push(), a.length);
        var h = [1]; h.length = 3; r.push(h.push(4), h.join(), 1 in h);
        var f = Object.freeze([1]); try { f.push(2); } catch (e) { r.push(e.constructor.name, f.length); }
        var n = Object.preventExtensions([1]); try { n.push(2); } catch (e) { r.push(e.constructor.name, n.length); }
        var w = [1]; Object.defineProperty(w, 'length', {writable: false}); try { w.push(2); } catch (e) { r.push(e.constructor.name, w.length); }
        var got = []; Object.defineProperty(Array.prototype, 2, {set(v) { got.push(v); }, configurable: true});
        var s = [0, 1]; r.push(s.push('through'), got.join(), 2 in s); delete Array.prototype[2];
        var o = {length: 1, push: Array.prototype.push}; r.push(o.push('o'), o[1], o.length);
        var p = new Proxy([], {}); r.push(p.push(9), p[0]);
        r.join())JS",
        "40,39,41,43,43,43,4,1,,,4,false,TypeError,1,TypeError,1,TypeError,1,3,through,true,2,o,2,1,9"},
    {"stack-traces",
        R"JS(function inner() { return new Error('x').stack; }
        function outer() { return inner(); }
        var o = {m() { return outer(); }};
        var lines = o.m().split('\n'); for (var i = 0; i < 2; i++) lines = o.m().split('\n');
        lines.map(function (l) { return l.replace(/:\d+:\d+\)?$/, ''); }).join(';'))JS",
        nullptr},
};

std::string run(const Program & p, bool general_only) {
  Machine m;
  glecma_agent_set_slow_paths_only(m.w.agent, general_only);
  if (p.before != nullptr) {
    Ran first = m.Run(p.before);
    EXPECT_NE(first.result, GRCORE_ERR_LIMIT) << p.name; // it may end by throwing, which leaves a binding uninitialized
  }
  Ran r = m.Run(p.source);
  return r.result == GRCORE_OK ? "value " + r.text : "threw " + m.ThrownText(r.thrown);
}

}  // namespace

TEST(FastInterp, EveryProgramEndsTheSameOnBothPaths) {
  for (const Program & p : programs) {
    EXPECT_EQ(run(p, false), run(p, true)) << p.name;
  }
}

TEST(FastInterp, TheAnswersAreTheSpecificationsOwn) {
  for (const Program & p : programs) {
    if (p.answer != nullptr) {
      EXPECT_EQ(run(p, false), std::string("value ") + p.answer) << p.name;
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
