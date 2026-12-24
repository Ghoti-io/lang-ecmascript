/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// The JSON object (clause 25.5) as a program sees it. The grammar has test_jsonreader.cpp.

#include "../script_machine.h"

#include "interp/interp.h"
#include "object/object.h"

#include <ghoti.io/lang-ecmascript/options.h>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

// t(f): the answer, or the error's name.
const char * const kPrelude =
    "var log = '';"
    " function t(f) { try { return String(f()); } catch (e) { return '!' + (e instanceof Error ? e.name : e); } } 0;";

template <size_t N>
void check(const Case (&cases)[N], const WorldConfig & config = WorldConfig()) {
  for (const bool general : {false, true}) {
    Machine m(config);
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, kPrelude);
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("log = ''; var __r = t(function () { ") + c.source + " }); log + __r;"), c.value)
          << c.source << (general ? " (general)" : "");
    }
  }
}

}  // namespace

TEST(Json, Parse) {
  const Case cases[] = {
      {"return JSON.parse('[1,2]').join() + JSON.parse('\"a\\\\u0041\"') + JSON.parse(' null ') + JSON.parse('true') + Object.is(JSON.parse('-0'), -0);", "1,2aAnulltruetrue"},
      {"return JSON.parse({toString: function () { log += 'string '; return '5'; }}) + 1;", "string 6"},
      {"return JSON.parse(null) + '' + JSON.parse(12);", "null12"},
      {"return JSON.parse();", "!SyntaxError"},
      {"return JSON.parse(Symbol());", "!TypeError"},
      {"return JSON.parse('{\"a\":1,}');", "!SyntaxError"},
      // A name given twice keeps its first place and its last value; an index goes to the front; __proto__ is a property as any other.
      {"return JSON.stringify(Object.entries(JSON.parse('{\"b\":1,\"a\":2,\"b\":3,\"7\":4,\"1\":5}')));", "[[\"1\",5],[\"7\",4],[\"b\",3],[\"a\",2]]"},
      {"var o = JSON.parse('{\"__proto__\":[1],\"__proto__\":[2]}'); return Object.getPrototypeOf(o) === Object.prototype && Object.keys(o).join() + o.__proto__;", "__proto__2"},
      // Nothing of a program runs while the objects are made.
      {"Object.defineProperty(Array.prototype, '0', {set: function () { throw 'set'; }, configurable: true}); Object.defineProperty(Object.prototype, 'q', {set: function () { throw 'q'; }, configurable: true});"
       " try { var r = JSON.parse('[1,{\"q\":2}]'); return r[0] + r[1].q; } finally { delete Array.prototype[0]; delete Object.prototype.q; }", "3"},
      {"var d = Object.getOwnPropertyDescriptor(JSON.parse('{\"a\":1}'), 'a'); return [d.value, d.writable, d.enumerable, d.configurable].join();", "1,true,true,true"},
      {"try { JSON.parse('[1, x]'); } catch (e) { return e.message; }", "the text is not JSON: 'x' at 4"},
      {"try { JSON.parse('[1, \\u20ac]'); } catch (e) { return e.message; }", "the text is not JSON: U+20AC at 4"},
      {"try { JSON.parse('[1, '); } catch (e) { return e.message; }", "the text is not JSON: it ends too soon"},
      {"return [JSON.parse.length, JSON.stringify.length, JSON.rawJSON.length, JSON.isRawJSON.length, JSON[Symbol.toStringTag], typeof JSON].join();", "2,3,1,1,JSON,object"},
  };
  check(cases);
}

TEST(Json, TheReviver) {
  const Case cases[] = {
      {"JSON.parse('{\"a\":[1,{\"b\":2}],\"c\":3}', function (k, v) { log += k + (Array.isArray(this) ? '[]' : '{}') + ' '; return v; }); return '';", "0[] b{} 1[] a{} c{} {} "},
      {"return JSON.stringify(JSON.parse('[1,2,3]', function (k, v) { return v === 2 ? undefined : v; })) + (1 in JSON.parse('[1,2]', function (k, v) { return v === 2 ? undefined : v; }));", "[1,null,3]false"},
      {"return JSON.stringify(JSON.parse('{\"a\":1,\"b\":2}', function (k, v) { return k === 'a' ? undefined : k === 'b' ? v + 1 : v; }));", "{\"b\":3}"},
      {"return JSON.parse('1', function (k, v) { return k === '' && this[''] === 1 && Object.keys(this).length + '' + arguments.length + (Object.getPrototypeOf(this) === Object.prototype); });", "13true"},
      {"return JSON.parse('5', {}) + JSON.parse('6', null);", "11"},
      // The context has the source of a primitive as the text has it, and of nothing else.
      {"JSON.parse('[ -0 ,1E3, \"a\\\\u0041\", null,true,{},[]]', function (k, v, c) { if (k !== '') log += Object.keys(c).join() + ':' + c.source + ' '; return v; }); return '';",
          "source:-0 source:1E3 source:\"a\\u0041\" source:null source:true :undefined :undefined "},
      {"var d; JSON.parse('1', function (k, v, c) { d = Object.getOwnPropertyDescriptor(c, 'source'); d.p = Object.getPrototypeOf(c) === Object.prototype; });"
       " return [d.value, d.writable, d.enumerable, d.configurable, d.p].join();", "1,true,true,true,true"},
      {"Object.defineProperty(Object.prototype, 'source', {set: function () { throw 'set'; }, configurable: true}); try { JSON.parse('[7]', function (k, v, c) { log += Object.keys(c).join() + c.source + ' '; }); }"
       " finally { delete Object.prototype.source; } return '';", "source7 undefined "},
      // The last of two equal names is the one whose source counts.
      {"JSON.parse('{\"a\":1.0,\"a\":1.00}', function (k, v, c) { log += c.source + ' '; }); return '';", "1.00 undefined "},
      // A sibling that was changed has no source any more, one that was given an equal value has.
      {"JSON.parse('[1,1.0,2.0]', function (k, v, c) { if (k === '0') { this[1] = 1; this[2] = 3; } log += v + '/' + c.source + ' '; return v; }); return '';", "1/1 1/1.0 3/undefined 1,1,3/undefined "},
      {"JSON.parse('[0,[1,2],{\"x\":1.0}]', function (k, v, c) { if (k === '0' && v === 0) { this[1] = [1, 2]; this[2] = {x: 1}; } log += k + '/' + c.source + ' '; return v; }); return '';",
          "0/0 0/undefined 1/undefined 1/undefined x/undefined 2/undefined /undefined "},
      // An array and an object that stay are walked as they are by then: one cut short, given more, or turned into the other.
      {"JSON.parse('{\"k\":0,\"a\":[1,2,3]}', function (k, v, c) { if (k === 'k') { this.a.length = 1; this.a.push('n', 'm', 'o'); } log += k + '/' + c.source + ' '; return v; }); return '';",
          "k/0 0/1 1/undefined 2/undefined 3/undefined a/undefined /undefined "},
      {"JSON.parse('{\"k\":0,\"a\":{\"x\":1,\"y\":2}}', function (k, v, c) { if (k === 'k') { delete this.a.x; this.a.z = 5; this.a.x = 1; } log += k + '/' + c.source + ' '; return v; }); return '';",
          "k/0 y/2 z/undefined x/1 a/undefined /undefined "},
      // The keys are listed before the first is walked; one that went is read as undefined.
      {"return JSON.stringify(JSON.parse('{\"a\":1,\"b\":2}', function (k, v) { if (k === 'a') delete this.b; if (k === 'b') log += typeof v + ' '; return k === 'b' ? 9 : v; }));", "undefined {\"a\":1,\"b\":9}"},
      // What cannot be deleted or defined is left as it is, without an error.
      {"return JSON.stringify(JSON.parse('[0,1,2]', function (k, v) { if (k === '0') { Object.defineProperty(this, 1, {configurable: false, writable: false}); Object.defineProperty(this, 2, {configurable: false}); }"
       " return k === '1' ? 7 : k === '2' ? undefined : v; }));", "[0,1,2]"},
      // A proxy put in is asked in the edition's order; a revoked one throws.
      {"JSON.parse('[0,1]', function (k, v) { if (k === '0' && v === 0) this[1] = new Proxy([5], {get: function (t, p) { log += 'get:' + String(p) + ' '; return t[p]; },"
       " deleteProperty: function (t, p) { log += 'delete:' + p + ' '; return false; }, defineProperty: function (t, p) { log += 'define:' + p + ' '; return false; }}); return v === 5 ? undefined : v; }); return '';",
          "get:length get:0 delete:0 "},
      {"return JSON.parse('[0,1]', function (k, v) { if (k === '0') { var p = Proxy.revocable([], {}); p.revoke(); this[1] = p.proxy; } return v; });", "!TypeError"},
      {"return JSON.parse('[0,1]', function (k, v) { throw 'reviver'; });", "!reviver"},
  };
  check(cases);
}

TEST(Json, RawText) {
  const Case cases[] = {
      {"var r = JSON.rawJSON('1e1000'); return [JSON.isRawJSON(r), JSON.isRawJSON({rawJSON: '1'}), JSON.isRawJSON(), JSON.isRawJSON('1'), JSON.isRawJSON(Object.create(r))].join();", "true,false,false,false,false"},
      {"var r = JSON.rawJSON(' 1'.trim()), d = Object.getOwnPropertyDescriptor(r, 'rawJSON'); return [Object.getPrototypeOf(r), Object.isFrozen(r), Reflect.ownKeys(r).join(), d.value, d.writable, d.enumerable, d.configurable].join();",
          ",true,rawJSON,1,false,true,false"},
      {"return JSON.stringify([JSON.rawJSON('123456789012345678901234567890'), {a: JSON.rawJSON('\"\\\\u0061\"')}, JSON.rawJSON(true), JSON.rawJSON(null)]);", "[123456789012345678901234567890,{\"a\":\"\\u0061\"},true,null]"},
      {"return ['', ' 1', '1 ', '\\n1', '1\\t', '[]', '{}', '[1', '1]', 'x', '1x', '-', '\"', 'nul', '1,2', '+1', 'NaN'].map(function (s) { return t(function () { return JSON.rawJSON(s); }); }).join('') === '!SyntaxError'.repeat(17);", "true"},
      {"return t(function () { return JSON.rawJSON(Symbol()); }) + t(function () { return JSON.rawJSON(); }) + JSON.rawJSON({toString: function () { return '-5'; }}).rawJSON;", "!TypeError!SyntaxError-5"},
      // It is raw text before it is anything else, and only after toJSON, which its prototype cannot have, and the replacer.
      {"return JSON.stringify({a: 1}, function (k, v) { return k === 'a' ? JSON.rawJSON('\"raw\"') : v; });", "{\"a\":\"raw\"}"},
  };
  check(cases);
}

TEST(Json, Stringify) {
  const Case cases[] = {
      {"return JSON.stringify({a: [1, 'x', null, true, false, -0, 1.5e300, NaN, Infinity], b: {}, c: []});", "{\"a\":[1,\"x\",null,true,false,0,1.5e+300,null,null],\"b\":{},\"c\":[]}"},
      {"return [JSON.stringify(), JSON.stringify(function () {}), JSON.stringify(Symbol()), JSON.stringify(null), JSON.stringify('a')].join();", ",,,null,\"a\""},
      {"return JSON.stringify([undefined, function () {}, Symbol()]) + JSON.stringify({a: undefined, b: function () {}, c: Symbol(), [Symbol()]: 1});", "[null,null,null]{}"},
      {"return JSON.stringify([new Number(3), new String('s'), new Boolean(false), Object(Symbol())]);", "[3,\"s\",false,{}]"},
      {"return JSON.stringify([, 1, ,]);", "[null,1,null]"},
      {"return JSON.stringify({b: 1, 2: 0, a: 1, 1: 0});", "{\"1\":0,\"2\":0,\"b\":1,\"a\":1}"},
      {"return JSON.stringify(Object.create({p: 1}, {q: {value: 1, enumerable: false}, r: {get: function () { return 5; }, enumerable: true}}));", "{\"r\":5}"},
      {"return t(function () { return JSON.stringify(1n); }) + t(function () { return JSON.stringify([Object(1n)]); });", "!TypeError!TypeError"},
      {"BigInt.prototype.toJSON = function () { 'use strict'; return typeof this + this; }; try { return JSON.stringify([5n, Object(6n)]); } finally { delete BigInt.prototype.toJSON; }", "[\"bigint5\",\"object6\"]"},
      // The text of a string.
      {"return JSON.stringify('\\u0000\\b\\t\\n\\v\\f\\r\\u001f \"\\\\/\\u007f\\u2028\\u00e9') === '\"\\\\u0000\\\\b\\\\t\\\\n\\\\u000b\\\\f\\\\r\\\\u001f \\\\\"\\\\\\\\/\\u007f\\u2028\\u00e9\"';", "true"},
      {"return JSON.stringify('\\ud800') + JSON.stringify('\\udc00\\ud800') + JSON.stringify('\\ud83d\\ud83d\\ude00\\ude00').replace('\\ud83d\\ude00', 'pair') + JSON.stringify({'\\udfff': 1});",
          "\"\\ud800\"\"\\udc00\\ud800\"\"\\ud83dpair\\ude00\"{\"\\udfff\":1}"},
      // toJSON: the key it is given, its receiver, and what is no function.
      {"var o = {toJSON: function (k) { log += typeof k + k + ' '; return this === o ? 'me' : 'other'; }}; return JSON.stringify([o, {x: o}]) + JSON.stringify(o);", "string0 stringx string [\"me\",{\"x\":\"me\"}]\"me\""},
      {"return JSON.stringify({toJSON: 5}) + JSON.stringify({a: {toJSON: function () {}}}) + JSON.stringify({toJSON: function () { return {toJSON: function () { return 1; }}; }});", "{\"toJSON\":5}{}{}"},
      {"function f() {} f.toJSON = function () { return 'f'; }; return JSON.stringify([f]);", "[\"f\"]"},
      // A replacer function: its receiver is the holder, and it comes after toJSON and before a wrapper is opened.
      {"return JSON.stringify({a: [1, new Number(2)], b: 3}, function (k, v) { log += k + '/' + (this[k] === v) + '/' + typeof v + ' '; return k === 'b' ? undefined : v; });",
          "/true/object a/true/object 0/true/number 1/true/object b/true/number {\"a\":[1,2]}"},
      // A replacer array: strings, numbers and their objects, each once and in its order; and it says nothing of arrays.
      {"return JSON.stringify({1: 1, a: 2, b: 3, c: [{a: 1, d: 2}]}, ['c', 'a', 1, new String('a'), new Number(1), {}, null, true, 'a']);", "{\"c\":[{\"a\":1}],\"a\":2,\"1\":1}"},
      {"return JSON.stringify({a: 1, b: 2}, []) + JSON.stringify([1, 2], []) + JSON.stringify({a: 1}, {0: 'b', length: 1}) + JSON.stringify({a: 1, '-0': 2, 0: 3}, [-0]);", "{}[1,2]{\"a\":1}{\"0\":3}"},
      {"var r = new Proxy(['a'], {get: function (o, k) { log += String(k) + ' '; return o[k]; }}); return JSON.stringify({a: 1, b: 2}, r);", "length 0 {\"a\":1}"},
      // The names are the program's own even when it set traps on the prototype of arrays.
      {"Object.defineProperty(Array.prototype, '0', {set: function () { throw 'set'; }, configurable: true}); try { return JSON.stringify({a: 1}, ['a']) + JSON.stringify({b: 1}); } finally { delete Array.prototype[0]; }", "{\"a\":1}{\"b\":1}"},
      // The gap.
      {"return JSON.stringify({a: [1, {b: 2}], c: [], d: {}}, null, 2);", "{\n  \"a\": [\n    1,\n    {\n      \"b\": 2\n    }\n  ],\n  \"c\": [],\n  \"d\": {}\n}"},
      {"return [0, 0.9, -5, NaN, 1.9, 10, 11, Infinity, '', '\\t', '12345678901', new Number(2), new String('--'), {}, true, null].map(function (s) { return JSON.stringify([0], null, s).length - 3; }).join();",
          "0,0,0,0,3,12,12,12,0,3,12,4,4,0,0,0"},
      {"var s = {toString: function () { log += 'no'; }}; Object.setPrototypeOf(s, Number.prototype); return JSON.stringify([0], null, s);", "[0]"},
      {"var n = new Number(3); n.valueOf = function () { log += 'space '; return 1; }; var r = ['a', new String('b')]; r[1].toString = function () { log += 'item '; return 'b'; };"
       " return JSON.stringify({b: 1}, r, n);", "item space {\n \"b\": 1\n}"},
      // What a value of an object does to those behind it.
      {"var o = {get a() { delete this.b; this.c = 1; this.d = 5; return 0; }, b: 1, c: 2}; return JSON.stringify(o);", "{\"a\":0,\"c\":1}"},
      {"var a = [{toJSON: function () { a.length = 1; a.push(8); return 1; }}, 2, 3]; return JSON.stringify(a);", "[1,8,null]"},
      // A structure that is inside itself, though through toJSON, a replacer or a proxy; and one that is only there twice.
      {"var a = []; a[0] = a; var o = {}; o.x = [{y: o}]; return t(function () { return JSON.stringify(a); }) + t(function () { return JSON.stringify(o); });", "!TypeError!TypeError"},
      {"var o = {}; o.x = {toJSON: function () { return o; }}; return t(function () { return JSON.stringify(o); }) + t(function () { return JSON.stringify(1, function (k, v) { return o; }); });", "!TypeError!TypeError"},
      {"var p = new Proxy({}, {ownKeys: function () { return ['x']; }, getOwnPropertyDescriptor: function () { return {value: 1, enumerable: true, configurable: true}; }, get: function (o, k) { return k === 'x' ? p : undefined; }});"
       " return JSON.stringify(p);", "!TypeError"},
      {"var o = {a: 1}; return JSON.stringify([o, o, {o: o}]);", "[{\"a\":1},{\"a\":1},{\"o\":{\"a\":1}}]"},
      // A proxy of an array is an array; a revoked one throws.
      {"return JSON.stringify(new Proxy([1, 2], {})) + JSON.stringify(new Proxy({a: 1}, {})) + t(function () { var p = Proxy.revocable([], {}); p.revoke(); return JSON.stringify(p.proxy); });", "[1,2]{\"a\":1}!TypeError"},
      {"return JSON.stringify(new Uint8Array([1, 2])) + JSON.stringify(new String('ab')) + JSON.stringify((function () { return arguments; })(3, 4)) + JSON.stringify(new Map([[1, 2]]));",
          "{\"0\":1,\"1\":2}\"ab\"{\"0\":3,\"1\":4}{}"},
  };
  check(cases);
}

// What may not be written at once, since a step of it runs a program or finds what is not in the value's own storage; with the answers of the edition.
TEST(Json, WhatIsNotPlain) {
  const Case cases[] = {
      // A toJSON anywhere on a chain: of every object, of every array, of a class, one that a getter gives, one that is no function.
      {"Object.prototype.toJSON = function (k) { log += k + ';'; return 'J'; }; try { return JSON.stringify([{a: 1}]) + JSON.stringify({b: {}}); } finally { delete Object.prototype.toJSON; }", ";;\"J\"\"J\""},
      {"Array.prototype.toJSON = function (k) { return k + this.length; }; try { return JSON.stringify({a: [1, 2], b: 1}); } finally { delete Array.prototype.toJSON; }", "{\"a\":\"a2\",\"b\":1}"},
      {"class A { toJSON() { return 'A'; } } class B extends A {} return JSON.stringify([[new B]]);", "[[\"A\"]]"},
      {"Object.defineProperty(Object.prototype, 'toJSON', {get: function () { log += 'get '; }, configurable: true}); try { return JSON.stringify({a: []}); } finally { delete Object.prototype.toJSON; }", "get get {\"a\":[]}"},
      {"return JSON.stringify({a: {toJSON: 1}});", "{\"a\":{\"toJSON\":1}}"},
      {"return JSON.stringify([Object.create({}, {toJSON: {value: function () { return 2; }}})]);", "[2]"},
      {"var o = {}; for (var i = 0; i < 9; i++) o = Object.create(o); Object.prototype.toJSON = function () { return 3; }; try { return JSON.stringify([o]); } finally { delete Object.prototype.toJSON; }", "3"},
      // A hole has what the chain has at its index.
      {"Array.prototype[1] = 'P'; try { return JSON.stringify([0, , 2]) + JSON.stringify({a: [0, ,]}); } finally { delete Array.prototype[1]; }", "[0,\"P\",2]{\"a\":[0,\"P\"]}"},
      {"Object.defineProperty(Object.prototype, 1, {get: function () { log += 'get '; return this.length; }, configurable: true}); try { return JSON.stringify([0, , 2]); } finally { delete Object.prototype[1]; }", "get [0,3,2]"},
      {"var a = [1]; a.length = 3; return JSON.stringify(a);", "[1,null,null]"},
      // An accessor of the value's own, of an element too.
      {"return JSON.stringify([{get a() { log += 'get '; return 1; }}]);", "get [{\"a\":1}]"},
      {"var a = [1, 2]; Object.defineProperty(a, 1, {get: function () { log += 'get '; return 5; }}); return JSON.stringify({a: a});", "get {\"a\":[1,5]}"},
      {"var o = {0: 1}; Object.defineProperty(o, 1, {get: function () { log += 'get '; return 5; }, enumerable: true}); return JSON.stringify(o);", "get {\"0\":1,\"1\":5}"},
      // Objects that are no ordinary ones, or have a slot.
      {"return JSON.stringify([new Number(1), new String('s'), new Boolean(true), JSON.rawJSON('1.0'), new Proxy([7], {}), new Uint8Array(1), new Map]);", "[1,\"s\",true,1.0,[7],{\"0\":0},{}]"},
      {"return JSON.stringify({a: new Number(1)}) + JSON.stringify({a: JSON.rawJSON('1.0')}) + JSON.stringify({a: new Proxy({b: 1}, {})}) + JSON.stringify({a: new Uint8Array(1)}) + JSON.stringify({a: new String('ab')});",
          "{\"a\":1}{\"a\":1.0}{\"a\":{\"b\":1}}{\"a\":{\"0\":0}}{\"a\":\"ab\"}"},
      {"return JSON.stringify({a: (function () { return arguments; })(1)}) + JSON.stringify({a: function () {}}) + JSON.stringify([function () {}]);", "{\"a\":{\"0\":1}}{}[null]"},
      {"class C { #x = 1; y = 2; } return JSON.stringify([new C]);", "[{\"y\":2}]"},
      {"return t(function () { return JSON.stringify({a: [1n]}); });", "!TypeError"},
      {"var o = {a: {}}; o.a.b = [o.a]; return t(function () { return JSON.stringify(o); });", "!TypeError"},
  };
  check(cases);
}

// What is written at once: names in their order, what is left out, the gap, and texts about as long as a part may be.
TEST(Json, WhatIsPlain) {
  const Case cases[] = {
      {"var s = Symbol(); return JSON.stringify({b: 1, [s]: 2, a: s, 1: 'x', 0: undefined, 4294967295: 3, 4294967294: 4});", "{\"1\":\"x\",\"4294967294\":4,\"b\":1,\"4294967295\":3}"},
      {"var o = {a: 1, b: 2, c: 3}; delete o.a; o.a = 4; delete o.b; Object.defineProperty(o, 'c', {enumerable: false}); return JSON.stringify([o]);", "[{\"a\":4}]"},
      {"var o = {}; for (var i = 0; i < 300; i++) o['k' + i] = i; for (i = 0; i < 297; i++) delete o['k' + i]; return JSON.stringify(o);", "{\"k297\":297,\"k298\":298,\"k299\":299}"},
      {"var o = Object.create(null); o.a = [undefined, Symbol(), null]; return JSON.stringify(o) + JSON.stringify(Object.create({p: 1}));", "{\"a\":[null,null,null]}{}"},
      {"var o = {0: 'a', 1: undefined, 2: 'c'}; return JSON.stringify(o) + JSON.stringify(Object.freeze([1, Object.freeze({a: 2})]));", "{\"0\":\"a\",\"2\":\"c\"}[1,{\"a\":2}]"},
      {"return JSON.stringify({a: [], b: {}, c: [{d: 1}, [2]], e: {f: undefined}}, null, '\\u20ac') === '{\\n\\u20ac\"a\": [],\\n\\u20ac\"b\": {},\\n\\u20ac\"c\": [\\n\\u20ac\\u20ac{\\n\\u20ac\\u20ac\\u20ac\"d\": 1\\n\\u20ac\\u20ac},\\n\\u20ac\\u20ac[\\n\\u20ac\\u20ac\\u20ac2\\n\\u20ac\\u20ac]\\n\\u20ac],\\n\\u20ac\"e\": {}\\n}';", "true"},
      // The value is on a line of its own by the time it is asked for.
      {"var o = {get g() { return 0; }, h: {i: [1]}}; o.j = o.h; return JSON.stringify(o, null, 1);", "{\n \"g\": 0,\n \"h\": {\n  \"i\": [\n   1\n  ]\n },\n \"j\": {\n  \"i\": [\n   1\n  ]\n }\n}"},
  };
  check(cases);
}

// Long texts, deep values and a recursion without end: too much to collect at every step of.
TEST(Json, WhatIsLargeOrDeep) {
  const Case cases[] = {
      {"var a = JSON.parse('['.repeat(5000) + ']'.repeat(5000)), n = 0; while (a.length) { a = a[0]; n++; } return n;", "4999"},
      {"return JSON.stringify(1, function (k, v) { return [k, this[''], Object.keys(this).length, Object.getPrototypeOf(this) === Object.prototype]; }).length > 5000 ? 1 : 2;", "!RangeError"},
      {"var r = ''; for (var n = 4080; n < 4100; n++) { var x = 'x'.repeat(n); r += JSON.stringify([x]) === '[\"' + x + '\"]' && JSON.stringify({a: x.slice(9) + '\\n'}) === '{\"a\":\"' + x.slice(9) + '\\\\n\"}' ? '' : n + ' '; } return r;", ""},
      {"var a = 0, n; for (n = 0; n < 70; n++) { a = [a]; if (JSON.stringify(a) !== '['.repeat(n + 1) + '0' + ']'.repeat(n + 1)) return n; } return 'all';", "all"},
      {"var a = []; for (var i = 0; i < 3000; i++) a.push({i: i, s: 'v' + i}); var s = JSON.stringify(a); return s === '[' + a.map(function (o) { return '{\"i\":' + o.i + ',\"s\":\"v' + o.i + '\"}'; }).join() + ']';", "true"},
  };
  check(cases, steady());
}

// A plain value is written without a step of the interpreter for each of its parts, and one whose property is watched is not: the reads are reported.
TEST(Json, AWatchedValueIsReadStepByStep) {
  Machine m;
  Eval(m, "var o = {p: {a: 1, b: [1, 2, 3], c: 'x'}, q: 2}; JSON.stringify(o); 0;");
  const auto steps = [&m]() -> uint64_t {
    const uint64_t before = glecma_interp_stats(m.w.agent).instructions;
    EXPECT_EQ(Eval(m, "JSON.stringify(o);"), "{\"p\":{\"a\":1,\"b\":[1,2,3],\"c\":\"x\"},\"q\":2}");
    return glecma_interp_stats(m.w.agent).instructions - before;
  };
  const uint64_t plain = steps();
  EXPECT_LT(plain, 200u);
  Scope scope(m.w.agent);
  const GLECMA_Handle p = hold(m.w.agent, m.Run("o.p;").value);
  static int reads;
  reads = 0;
  GLECMA_InternalHooks hooks{};
  hooks.size = sizeof(hooks);
  hooks.watch = [](void *, GLECMA_Agent *, const GLECMA_WatchAccess *) { reads++; };
  ASSERT_EQ(glecma_agent_set_internal_hooks(m.w.agent, &hooks), GLECMA_OK);
  bool found = false;
  ASSERT_EQ(glecma_watch_set(m.w.agent, p, name_key(m.w.agent, "c"), GLECMA_WATCH_READ, &found, nullptr), GLECMA_OK);
  ASSERT_TRUE(found);
  EXPECT_GT(steps(), plain * 2);
  const int taken = reads;
  EXPECT_GT(taken, 0);
  glecma_agent_set_slow_paths_only(m.w.agent, true);
  steps();
  EXPECT_EQ(reads, 2 * taken);
}

// The cap on nesting is a RangeError a script catches, by default at 2^20 and where the host sets it; so is a value larger than a String can be.
TEST(Json, TheCaps) {
  Machine d(steady());
  EXPECT_EQ(Eval(d, "function deep(n) { try { return typeof JSON.parse('['.repeat(n) + ']'.repeat(n)); } catch (e) { return e.name + ': ' + e.message; } } deep(1048576);"), "object");
  EXPECT_EQ(Eval(d, "deep(1048577);"), "RangeError: the JSON text nests deeper than this engine is set to allow");
  WorldConfig config;
  config.engine_options = [](GRCORE_Options * o) {
    GLECMA_Limits limits = GLECMA_LIMITS_INIT;
    EXPECT_EQ(limits.json_nesting, uint64_t{1} << 20);
    limits.json_nesting = 3;
    ASSERT_EQ(glecma_engine_set_run_time_limits(o, &limits), GLECMA_OK);
  };
  Machine m(config);
  EXPECT_EQ(Eval(m, "function t(s) { try { return JSON.stringify(JSON.parse(s)); } catch (e) { return e.name; } } t('[[{}],[[]]]') + t('[[{\"a\":[]}]]') + t('[[[[x') + JSON.rawJSON('1').rawJSON;"),
      "[[{}],[[]]]RangeErrorRangeError1");
  // The walk of the reviver and that of stringify are calls, and end as calls do.
  EXPECT_EQ(Eval(d, "var a = []; for (var i = 0; i < 100000; i++) a = [a]; var r = ''; try { JSON.stringify(a); } catch (e) { r += e.name; }"
                    " try { JSON.parse('['.repeat(100000) + ']'.repeat(100000), function (k, v) { return v; }); } catch (e) { r += e.name; } r;"),
      "RangeErrorRangeError");
}

// Function.prototype.caller of what a built-in of JSON calls is that built-in's caller, whose name is not shown.
TEST(Json, TheCallerOfACallback) {
  const Case cases[] = {
      {"function r(k, v) { log += r.caller === outer; return v; } function outer() { JSON.parse('1', r); } outer(); return '';", "true"},
      {"function r(k, v) { log += r.caller === outer; return v; } function outer() { JSON.stringify(1, r); } outer(); return '';", "true"},
      {"function j() { log += j.caller === outer; return 1; } function outer() { JSON.stringify({toJSON: j}); JSON.stringify([[{toJSON: j}]]); } outer(); return '';", "truetrue"},
      {"function s() { log += s.caller === outer; return '1'; } function outer() { JSON.rawJSON({toString: s}); JSON.parse({toString: s}); } outer(); return '';", "truetrue"},
      {"function e() { log += e.caller; } function outer() { new Map([[1, 1]]).forEach(e); new Set([1]).forEach(e); } outer(); return '';", "nullnull"}, // not JSON's, and not shown
  };
  check(cases);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
