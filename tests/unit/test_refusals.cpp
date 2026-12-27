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

// A refusal of memory is never seen but as a pause or as the end of the run (documentation/design.md, "What a refused step
// may have done").
//
// Whole programs, each run again and again on a machine as it was, with one refusal a run: the nth handle or scope, or the
// nth allocation, refused by the budget or by the allocator. A budget's refusal pauses the run, the budget is raised, and
// the step runs again: the run then gives the answer it gives with nothing refused, and everything the host saw, it saw as
// often. An allocator's ends the run, with the reason that is memory's and no other, leaves no effect a full run does not
// have, and leaves the objects the script could reach as the edition allows them to be. The sweep goes on until the
// refusal falls past the run's last allocation: it ends where the fault no longer fires, not where the answers look right.
//
// The other half is ordinary budgets, with nothing armed: a program whose one operand is large runs with every amount of
// room, and no refusal of the budget is ever an exception the script could catch.

#include "../script_machine.h"

#include "../machine_copies.h"
#include "../object_helpers.h"

#include "interp/jobs.h"
#include "object/error_stack.h"
#include "object/host.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace glecma_test;

namespace {

// What the host saw. A reading method of a host object may be asked again and is not counted (object/host.h).
enum Effect { REQUESTED, CALLED, HOST_CALL, HOST_CONSTRUCT, SET, DEFINE, DELETE, SET_PROTO, PREVENT, WATCHED, CALLBACK_MADE,
  CALLBACK_ENTERED, CALLBACK_LEFT, REJECTION, EFFECTS };
std::array<uint32_t, EFFECTS> g_seen;

std::string seen_text() {
  std::string s;
  for (uint32_t n : g_seen) {
    s += (s.empty() ? " host " : ",") + std::to_string(n);
  }
  return s;
}

// A resumable host function: it counts, and asks for a call of its first argument, whose answer is its own.
GLECMA_Result requests(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle arguments, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Value f = GLECMA_UNDEFINED;
  GLECMA_Handle callee = GLECMA_NO_HANDLE, args = GLECMA_NO_HANDLE, saved = GLECMA_NO_HANDLE;
  (void)glecma_slots_get(agent, arguments, 0, &f);
  if (!glecma_is_callable(agent, f)) {
    return glecma_done_value(agent, out, glecma_number(1), failure);
  }
  GLECMA_Result s = glecma_handle_new(agent, f, &callee, failure);
  if (s == GLECMA_OK) {
    s = glecma_slots_new(agent, 0, &args, failure);
  }
  if (s == GLECMA_OK) {
    s = glecma_slots_new(agent, 0, &saved, failure);
  }
  if (s == GLECMA_OK) {
    s = glecma_interp_request_call(agent, callee, args, 77, 0, saved, out, failure);
  }
  g_seen[REQUESTED] += s == GLECMA_OK ? 1u : 0u;
  return s;
}

GLECMA_Result continuation(GLECMA_Agent * agent, const GLECMA_Resume * resume, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return glecma_done_value(agent, out, get(agent, resume->delivered), failure);
}

GLECMA_Result counts(GLECMA_Agent * agent, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  g_seen[CALLED]++;
  return glecma_done_value(agent, out, glecma_number(1), failure);
}

// The methods of the host object H: the Ordinary ones, counted when they have done something.
GLECMA_Result counted(Effect e, GLECMA_Result r, const GLECMA_Outcome * out) {
  g_seen[e] += r == GLECMA_OK && out->completion == GLECMA_DONE && out->boolean ? 1u : 0u;
  return r;
}
GLECMA_Result host_set(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle v, GLECMA_Handle rec,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  return counted(SET, glecma_ordinary_set(a, o, k, v, rec, out, f), out);
}
GLECMA_Result host_define(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, const GLECMA_PropertyDescriptor * d,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  return counted(DEFINE, glecma_ordinary_define_own_property(a, o, k, d, out, f), out);
}
GLECMA_Result host_delete(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Outcome * out, GLECMA_Failure * f) {
  return counted(DELETE, glecma_ordinary_delete_property(a, o, k, out, f), out);
}
GLECMA_Result host_set_proto(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle p, GLECMA_Outcome * out, GLECMA_Failure * f) {
  return counted(SET_PROTO, glecma_ordinary_set_prototype_of(a, o, p, out, f), out);
}
GLECMA_Result host_prevent(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Outcome * out, GLECMA_Failure * f) {
  return counted(PREVENT, glecma_ordinary_prevent_extensions(a, o, out, f), out);
}
GLECMA_Result host_call(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out, GLECMA_Failure * f) {
  g_seen[HOST_CALL]++;
  return glecma_done_value(a, out, glecma_number(10), f);
}
// A constructor that has its effect and then allocates what it answers.
GLECMA_Result host_construct(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  g_seen[HOST_CONSTRUCT]++;
  GLECMA_Handle made = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE, one = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_object_new(a, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &made, f);
  if (r == GLECMA_OK) {
    r = glecma_key_from_latin1(a, reinterpret_cast<const uint8_t *>("made"), 4, &key, f);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(a, glecma_number(100), &one, f);
  }
  GLECMA_PropertyDescriptor d{};
  d.fields = GLECMA_DESC_VALUE;
  d.value = one;
  bool ok = false;
  if (r == GLECMA_OK) {
    r = glecma_object_define_own_property(a, made, key, &d, &ok, f);
  }
  return r == GLECMA_OK ? glecma_done_value(a, out, get(a, made), f) : r;
}

GLECMA_HostType host_type(const char * name, bool callable) {
  GLECMA_HostType t{};
  t.header = GRCORE_HostType GRCORE_HOST_TYPE_INIT(name, 1);
  t.table.table_size = sizeof(GLECMA_HostTable);
  t.table.methods.size = sizeof(GLECMA_ObjectMethods);
  t.table.methods.set = host_set;
  t.table.methods.define_own_property = host_define;
  t.table.methods.delete_property = host_delete;
  t.table.methods.set_prototype_of = host_set_proto;
  t.table.methods.prevent_extensions = host_prevent;
  t.table.methods.call = callable ? host_call : nullptr;
  t.table.methods.construct = callable ? host_construct : nullptr;
  return t;
}

void watch_hook(void *, GLECMA_Agent *, const GLECMA_WatchAccess *) { g_seen[WATCHED]++; }
GLECMA_Value callback_hook(void *, GLECMA_Agent *, GLECMA_Value) {
  g_seen[CALLBACK_MADE]++;
  return glecma_number(3);
}
void enter_hook(void *, GLECMA_Agent *, GLECMA_Value) { g_seen[CALLBACK_ENTERED]++; }
void leave_hook(void *, GLECMA_Agent *, GLECMA_Value) { g_seen[CALLBACK_LEFT]++; }
void rejection_hook(void *, GLECMA_Agent *, GLECMA_Value, bool, GLECMA_Value) { g_seen[REJECTION]++; }

struct Program {
  const char * source;
  const char * query = ""; // read after the run; "" for the completion value
  bool native = false;     // a built-in whose C code the call runs directly: a refusal in it ends the run
  bool slow = false;       // minutes a run with a collection at every allocation, and nothing a shorter program lacks
};

const Program programs[] = {
    // Declarations.
    {"let a = 1; let b = 2; a + b;"},
    {"const a = 1, b = 2; class C {} a + b;"},
    {"var x = 1; function f() { return 2; } let y = 3; class Z {} x + f() + y;"},
    {"var v1, v2, v3 = 3; function g1() { return 1; } function g2() { return 2; } g1() + g2() + v3;"},
    {"let a = 1, b = 2; var c = 3; a + b + c;"},
    {"let a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8, i = 9, j = 10; a + j;"},
    {"function f() { eval('var x'); return typeof x + x; } f();"},
    {"function f() { eval('var x = 5; function g() { return 7; }'); return x + g(); } f();"},
    {"function f() { eval('var x = 1'); var r = delete x; return r + typeof x; } f();"},
    {"function f() { eval('var x = 1, y = 2'); x = 4; return x + y; } f();"},
    {"eval('var q = 3; let z = 1; var q2 = q + z;'); q + q2;"},
    {"(0, eval)('var q = 3; function h() { return 4; }'); q + h() + '' + delete q + typeof q;"},
    {"undeclared = 1; undeclared += 1; undeclared + '' + delete undeclared + typeof undeclared;"},
    // Jobs.
    {"var out = ''; Promise.resolve().then(() => { out += 'a'; }).then(() => { out += 'b'; });", "out;"},
    {"var out = ''; Promise.resolve({then(f) { out += 't'; f(1); }}).then((v) => { out += v; });", "out;"},
    {"var out = ''; new Promise((a, b) => { out += 'x'; b(1); }).catch((e) => { out += e; }).finally(() => { out += 'f'; });", "out;"},
    {"var out = ''; Promise.all([1, 2]).then((v) => { out += v.join(); }); Promise.race([3, 4]).then((v) => { out += v; });", "out;"},
    {"var out = ''; async function f() { out += 1; await 0; out += 2; try { await Promise.reject(3); } catch (e) { out += e; } return 4; } f().then((v) => { out += v; });", "out;"},
    {"var out = ''; async function* g() { out += 'a'; yield 1; out += 'b'; yield 2; } (async () => { for await (var v of g()) { out += v; } })();", "out;"},
    // Generators.
    {"var out = ''; function* g() { try { out += 'a'; var x = yield 1; out += x; yield 2; } finally { out += 'f'; } } var i = g(); i.next(); i.next('q'); out += i.return(5).value; out += i.next().done; out;"},
    {"function* g() { yield* [1, 2]; yield* (function* () { yield 3; })(); } [...g()].join();"},
    {"function* g() { yield 1; } var i = g(); i.return(4).value + '' + i.next().done;"},
    // Private elements.
    {"class A { #x = 1; #y = 2; #z = 3; #m() { return 4; } get #g() { return 5; } set #g(v) { this.#x = v; } s() { this.#g = 10; return this.#x + this.#y + this.#z + this.#m() + this.#g; } } new A().s();"},
    {"class A { static #n = 0; static inc() { return ++A.#n; } static has(o) { return #n in o; } } A.inc(); A.inc() + '' + A.has(A) + A.has({});"},
    {"class B { constructor() { this.b = 1; } } class D extends B { #p = 7; f = 8; constructor() { super(); this.c = this.#p; } get() { return super.toString === Object.prototype.toString; } } var d = new D(); d.b + d.c + d.f + '' + d.get();"},
    // Numbers.
    {"Math.sumPrecise([1, 2, 3, 4]) + Math.hypot(1, 2, 3, 4);"},
    {"[3n ** 700n % 1000007n, (7n ** 900n / 7n ** 899n), (5n ** 500n).toString().length, BigInt('123456789'.repeat(40)) % 97n].join();"},
    {"BigInt(' '.repeat(3000) + '12') + 1n + '';"},
    {"var r; try { r = '' + BigInt(' '.repeat(894) + '-'); } catch (e) { r = e.name; } r;"},
    {"var r; try { r = '' + BigInt(' '.repeat(3000) + '0x'); } catch (e) { r = e.name; } r;"},
    {"var r = 0, n = 0; for (var i = 800; i < 1000; i++) { try { BigInt(' '.repeat(i) + '-'); r++; } catch (e) { n++; } } r + ',' + n;", "", false, true},
    {"BigInt.asIntN(8, 255n) + '' + BigInt.asUintN(8, -1n) + (255).toString(16) + (1.5).toFixed(3) + (12345.678).toExponential(2);"},
    {"(123456789012345678901234567890n).toLocaleString() + (1234.5).toLocaleString();"},
    // Strings.
    {"[...'a\\u{1F600}b'].length + '' + Array.from('xyz').join('-');"},
    {"var i = 'abc'[Symbol.iterator](); i.next().value + i.next().value + i.next().value + i.next().done;"},
    {"var s = 'e\\u0301'.repeat(3000); s.normalize('NFC').length + ',' + s.toUpperCase().length + ',' + s.localeCompare(s + 'a');"},
    {"'a,b,c'.split(',').join('|') + 'abcabc'.replaceAll('b', '[$&]') + ' x '.trim() + 'ab'.padStart(6, 'xy') + 'q'.repeat(5);"},
    {"var p = {toString() { n++; return 'b'; }}, n = 0; 'abc'.replace(p, () => { n++; return 'z'; }) + n;"},
    // Proxies and Reflect.
    {"var r = Proxy.revocable({a: 1}, {}); var v = r.proxy.a; r.revoke(); r.revoke(); try { r.proxy.a; } catch (e) { v += e.name; } v;"},
    {"var log = ''; var p = new Proxy({a: 1}, {get(t, k, q) { log += 'g'; return Reflect.get(t, k, q); }, set(t, k, v, q) { log += 's'; return Reflect.set(t, k, v, q); }, has(t, k) { log += 'h'; return k in t; }, deleteProperty(t, k) { log += 'd'; return delete t[k]; }, defineProperty(t, k, d) { log += 'D'; return Reflect.defineProperty(t, k, d); }, ownKeys(t) { log += 'o'; return Reflect.ownKeys(t); }}); p.b = p.a; 'b' in p; delete p.a; Object.keys(p); log;"},
    {"var o = {a: 1, b: 2}; [Reflect.deleteProperty(o, 'a'), Reflect.deleteProperty(o, 'a'), Reflect.defineProperty(o, 'c', {value: 1}), Reflect.defineProperty(o, 'c', {value: 2}), Reflect.set(o, 'b', 3), Reflect.setPrototypeOf(o, null), Reflect.preventExtensions(o), Reflect.defineProperty(o, 'z', {value: 1}), Object.isExtensible(o), Reflect.ownKeys(o).join('')].join();"},
    {"var a = [1, 2, 3, 4, 5]; Object.defineProperty(a, 1, {configurable: false}); [Reflect.defineProperty(a, 'length', {value: 0, writable: false}), a.length, Reflect.defineProperty(a, 'length', {value: 0}), Reflect.set(a, 9, 1), a.join('')].join();"},
    {"var a = []; a[5] = 1; Object.defineProperty(a, 7, {value: 2, writable: false, configurable: false}); a.length + Object.freeze(a).length;"},
    {"var n = 0, o = {set x(v) { n++; }, get x() { n += 10; return 1; }}; o.x = 1; o.x; o.x += 1; o['x'] = 2; n;"},
    // Arrays.
    {"var a = []; a.push(1); a.push(2, 3); a.unshift(0); a.pop(); a.shift(); a.push(9); a.join() + a.length;"},
    {"var a = [5, 3, 1, 4]; a.sort((x, y) => x - y); a.reverse(); a.splice(1, 2, 'p', 'q', 'r'); a.join() + a.concat([1, [2]]).length + a.copyWithin(0, 2).join('') + [1, 2, 3].fill(0, 1).join('') + [1, [2, [3]]].flat(9).join('');"},
    {"var n = 0; var b = [1, 2, 3].map((x) => { n++; return x * 2; }).filter((x) => { n++; return x > 2; }); b.reduce((s, x) => { n++; return s + x; }) + ',' + n;"},
    {"var a = []; for (var i = 0; i < 600; i++) a[i] = i; a.splice(100, 5); a.splice(50, 0, 1, 2, 3); a.unshift(7, 8); var s = a.slice(1, 599), t = a.concat(s); a.length = 40; [t.length, t.reduce((x, y) => x + y), a.length, a.at(-1), s.indexOf(450), t.toSorted((x, y) => y - x)[0]].join();", "", false, true},
    {"[1, , 3, ...[4, 5]].length + [, ,].length + Array.of(1, 2).length + [3, 4].entries().next().value.join('');"},
    {"function f(a, b) { arguments[0] = 9; var d = delete arguments[0]; arguments[1] = 8; return a + b + d + arguments.length + arguments[0]; } f(1, 2, 3);"},
    {"function f(a, b, c) { return a + b + c + arguments.length; } class C { constructor(...z) { this.n = z.length; } } var a = [1, 2]; f(...a, 3) + f(0, ...a) + new C(...a, ...a).n + Math.max(...a, 7);"},
    // Syntax with an environment.
    {"var o = {x: 1}; with (o) { x = 2; var y = x; } o.x + y;"},
    {"let x = 1; try { { let x = 2; throw 3; } } catch (e) { x + e; }"},
    {"var fs = []; for (let i = 0; i < 3; i++) { fs.push(() => i++); } fs[0](); fs[0]() + fs[1]() * 10 + fs[2]() * 100;"},
    {"function t(s) { return s; } function k() { return t`a${1}b`; } (k() === k()) + k().raw.join();"},
    {"var {a, ...r} = {a: 1, b: 2, c: 3}; var [p, , q = 5, ...z] = [1, 2, undefined, 7, 8]; a + r.b + r.c + p + q + z.length;"},
    {"var n = 0; var o = {[(n++, 'k')]: 1, get g() { return 2; }, m() { return super.toString; }, __proto__: {z: 3}, ...{s: 4}}; o.k + o.g + o.s + o.z + n;"},
    {"class C {} function F() {} new F(); var r; try { r = C(); } catch (e) { r = e.name; } r;"},
    {"new Function('a', 'return a * 2')(4) + eval('1 + 1') + (0, eval)('3');"},
    {"Symbol.for('q') === Symbol.for('q') && Symbol('d').description + Symbol.keyFor(Symbol.for('q'));"},
    {"var e = new Error('m', {cause: 1}); e.message + e.cause + typeof e.stack + Object.keys(e).length;"},
    // Map and Set: each insertion, removal and step of an iterator is made once.
    {"var m = new Map(), out = ''; for (var i = 0; i < 12; i++) { var o = {}; m.set('k' + i, i).set(o, 0).set(o, i); } for (i = 0; i < 9; i++) { out += m.delete('k' + i); } m.size + out + [...m.values()].join();"},
    {"var s = new Set([1, 'a', 2n ** 70n, 1.5]), i = s.entries(), r = i.next().value.join(); s.delete('a'); s.add('b'); r + i.next().value[0] + i.next().value + i.next().value + i.next().done;"},
    {"var m = new Map([[1, 2], [3, 4]]), c = new Map(m), g = Map.groupBy([1, 2, 3], (x) => x % 2); m.clear(); m.size + '' + c.size + c.getOrInsert(5, 6) + c.getOrInsertComputed(7, (k) => k + 1) + c.size + g.get(1).join();"},
    {"var a = new Set([1, 2, 3]), b = new Set([2, 3, 4]), r = []; for (var k of ['union', 'intersection', 'difference', 'symmetricDifference']) { r.push([...a[k](b)].join('')); } r.join() + a.isSubsetOf(b) + a.isDisjointFrom(b);"},
    {"var m = new Map(); m.set(1, 2); m.delete(1) + '' + m.getOrInsert(6, 7) + m.size;"},
    {"var n = 0, s = new Set(); s.add(1); s.forEach((v) => { n++; if (v < 4) { s.delete(v); s.add(v + 1); } }); n + '' + [...s];"},
    // WeakMap and WeakSet, whose keys are alive all the while.
    {"var m = new WeakMap(), k = [], out = ''; for (var i = 0; i < 12; i++) { k.push(i % 3 ? {} : Symbol()); m.set(k[i], i).set(k[i], i + 1); } for (i = 0; i < 9; i++) { out += m.delete(k[i]) + '' + m.has(k[i]); } out + m.get(k[11]) + m.getOrInsert(k[0], 'n') + m.getOrInsertComputed(k[1], () => 'c') + m.get(k[1]);"},
    {"var a = {}, y = Symbol(), r = new WeakRef(a), q = new WeakRef(y); (r.deref() === a) + '' + (q.deref() === y) + (r.deref() === a);"},
    {"var out = '', t = {}, k = [], r = new FinalizationRegistry(function () {}); for (var i = 0; i < 9; i++) { k.push({}); r.register(k[i], i, i % 2 ? t : k[i]); } for (i = 0; i < 9; i++) { out += r.unregister(k[i]); } out + r.unregister(t) + r.unregister(t);"},
    {"var a = {}, b = {}, s = new WeakSet([a]), m = new WeakMap([[a, 1], [b, 2]]); s.add(b); s.delete(a) + '' + s.delete(a) + s.has(b) + m.get(a) + m.get(b);"},
    // JSON: a text read in parts and what it means made once, and a text written.
    {"JSON.stringify(JSON.parse('{\"a\":[1,2.5,\"x\\\\u0100y\",null],\"b\":{\"2\":[],\"1\":{}},\"a\":[true]}')) + JSON.parse('\"' + 'q'.repeat(300) + '\\\\n\"').length;"},
    {"var n = 0, r = JSON.parse('[1,{\"a\":2,\"b\":[3]}]', function (k, v, c) { n++; return k === 'a' ? undefined : typeof v === 'number' ? v + c.source : v; }); n + JSON.stringify(r);"},
    {"var n = 0; JSON.stringify({a: [1, {toJSON() { return ++n; }}], b: 'x\\n\\ud800', c: new Date(0), d: JSON.rawJSON('1.0')}, function (k, v) { n++; return v; }, 1) + n;"},
    {"var a = {x: 1, y: [2], z: 3}, r = JSON.stringify(a, ['y', 'x', 0, 'y'], '--'); a.y.push(a); try { JSON.stringify(a); } catch (e) { r += e.name; } r;"},
    {"var n = 0; class K { static [(n++, 's')] = n++; static { n++; } [(n++, 'i')] = n; } K.s + '' + n + new K().i;"},
    // The environment a handler runs in.
    {"function g() { let x = 1; var h = () => x; try { let x = 2; let f = () => x; throw 3; } catch (e) { return x + e; } } g();"},
    // Built-in constructors reached by [[Construct]].
    {"var m = new Array(3), d = new Boolean(false), n = new Number(4), s = new String('ab'); m.length + n + s.length + typeof d;"},
    // What a host sees: a native's C code, a host object's writing methods, a watched property and the job hooks.
    {"host(function () { return 5; });"},
    {"host(function f() { let x = 1; return [x].map((y) => y + (() => x)())[0]; }) + host(host);"},
    {"plain() + plain();"},
    {"H.a = 1; H.a = 2; H['b'] = 3; H.a + H.b;"},
    {"'use strict'; H.a = 1; var r = delete H.a; r += Reflect.deleteProperty(H, 'zz'); r;"},
    {"[Reflect.set(H, 'a', 1), Reflect.defineProperty(H, 'b', {value: 2}), Object.defineProperty(H, 'c', {get() { return 3; }}) === H, Reflect.setPrototypeOf(H, null), Reflect.preventExtensions(H)].join();"},
    {"var o = {__proto__: H}; o.x = 1; o.x + Object.keys(o).length;"},
    {"with (H) { a = 1; var b = 2; } H.a;"},
    {"C(1, 2) + new C(3).made + Reflect.construct(C, [4], Object).made;"},
    {"class D extends C { x = 1; } new D().x;"},
    {"W.p = 1; W.p = 2; W['p'] = 3; Object.defineProperty(W, 'p', {value: 4}); Reflect.set(W, 'p', 5); Reflect.defineProperty(W, 'p', {value: 6}); delete W.p;"},
    {"L.length = 5; L[7] = 1; L.push(2); L.pop(); Reflect.defineProperty(L, 20, {value: 1}); L.length = 0; L.length;"},
    {"var out = ''; var p = new Promise((a) => { p1 = a; }), p1; p.then((v) => { out += v; }).finally(() => { out += 'f'; }); p1(1); Promise.reject(2); Promise.reject(3).catch((e) => { out += e; });", "out;"},
    {"var out = ''; async function f() { for await (var x of [Promise.resolve(1), 2]) out += x; throw 5; } f(); (async () => { await null; out += 'z'; })();", "out;"},
    // The value-level paths' allocating steps: a property added, an element pushed, a frame pushed from the slots, a
    // spread's copy, a search, a key list and a dense apply.
    {"var o = {}; var a = []; for (var i = 0; i < 40; i++) { o['k' + i] = i; a[i] = i; a.push(i); } Object.keys(o).length + '/' + a.length + a[79];"},
    {"var n = 0; function f(a, b) { var c = a + b; return n++ < 20 ? f(c, b) : c; } f(1, 2) + '/' + n;"},
    {"var a = [1, 2, 3]; var b = [...a, ...a, 0, ...[1, , 3]]; for (var i = 0; i < 4; i++) b = [...b, ...b]; b.length + '/' + b.indexOf(3) + b.includes(0);"},
    {"var a = []; for (var i = 0; i < 50; i++) a[i] = 65; String.fromCharCode.apply(null, a) + Math.max.apply(null, a);"},
    // An iterator's helpers and consumers, a DataView over a buffer that resizes, and dates made and formatted.
    {"var r = [1, 2, 3, 4].values().map((x) => x * 2).filter((x) => x > 2).flatMap((x) => [x, x]).drop(1).take(4).toArray(); Iterator.from({next() { return {done: true}; }}).toArray().length + '/' + r;"},
    // (A refused block of a buffer is a RangeError the program may go on from, not the end of the run: try it again.)
    {"function again(f) { try { return f(); } catch (e) { if (e.name !== 'RangeError') throw e; return f(); } } var b = again(() => new ArrayBuffer(16, {maxByteLength: 32})); var d = new DataView(b); d.setBigUint64(0, 2n ** 64n - 1n); d.setFloat32(8, 1.5); again(() => b.resize(24)); [d.getBigUint64(0), d.getFloat32(8), d.byteLength].join();"},
    {"var d = new Date(Date.UTC(2000, 0, 1)); d.setUTCFullYear(102000); d.toISOString() + [new Date(0).getTime(), Date.parse('1970-01-01T00:00:00.004Z')].join();"},
};

// The machine of every program: the host's functions and objects, a watched property and a watched `length`.
struct Rig {
  Machine m;
  explicit Rig(const WorldConfig & config) : m(config) {
    static const GLECMA_Native asks = {sizeof(GLECMA_Native), 1, "host", requests};
    static const GLECMA_Native simple = {sizeof(GLECMA_Native), 0, "plain", counts};
    static GLECMA_HostType object_type = host_type("refusals_object", false), callable_type = host_type("refusals_callable", true);
    GLECMA_Agent * a = m.w.agent;
    EXPECT_EQ(glecma_interp_register_continuation(a, 77, continuation, nullptr), GLECMA_OK);
    GLECMA_Handle h = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_native_function_new(a, &asks, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_OK);
    Global("host", h);
    EXPECT_EQ(glecma_native_function_new(a, &simple, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_OK);
    Global("plain", h);
    uint32_t type = 0;
    EXPECT_EQ(glecma_realm_intrinsic(a, m.realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &proto, nullptr, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_host_type_register(a, &object_type.header, &type, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_host_object_new(a, type, proto, &h, nullptr), GLECMA_OK);
    Global("H", h);
    EXPECT_EQ(glecma_host_type_register(a, &callable_type.header, &type, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_host_object_new(a, type, proto, &h, nullptr), GLECMA_OK);
    Global("C", h);
    // The built-in image is read here: its reading is swept by the realm's own tests.
    EXPECT_EQ(m.Run("var W = {p: 0}, L = [1]; [1].map((x) => x); undefined;").result, GRCORE_OK);
    Watch("W", "p");
    Watch("L", "length");
    GLECMA_InternalHooks hooks{};
    hooks.size = sizeof(hooks);
    hooks.watch = watch_hook;
    hooks.make_job_callback = callback_hook;
    hooks.job_callback_enter = enter_hook;
    hooks.job_callback_leave = leave_hook;
    hooks.promise_rejection = rejection_hook;
    EXPECT_EQ(glecma_agent_set_internal_hooks(a, &hooks), GLECMA_OK);
    m.keep_pending = true;
    g_seen.fill(0);
  }
  void Global(const char * name, GLECMA_Handle value) {
    GLECMA_Handle global = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
    ASSERT_TRUE(define(m.w.agent, global, name_key(m.w.agent, name), data_desc(value)));
  }
  void Watch(const char * object, const char * key) {
    const Ran r = m.Run(std::string(object) + ";");
    bool found = false;
    ASSERT_EQ(glecma_watch_set(m.w.agent, hold(m.w.agent, r.value), name_key(m.w.agent, key), GLECMA_WATCH_WRITE, &found, nullptr),
        GLECMA_OK);
    ASSERT_TRUE(found);
  }
};

bool set_in(const char * name) {
  const char * v = std::getenv(name);
  return v != nullptr && v[0] != '\0' && std::strcmp(v, "0") != 0;
}
bool dense() { return set_in("GLECMA_TEST_DENSE"); }

Copies<Rig> rigs() {
  WorldConfig config;
  config.reserve = 0;
  // Where a step is a machine of its own (no fork), every step must still draw the same Math.random numbers.
  config.master_seeded = true;
  config.master_seed = 1;
  return Copies<Rig>([config] { return std::make_unique<Rig>(config); });
}

enum End { FINISHED, ENDED };
struct Answer {
  std::string text;
  End end = FINISHED;
  bool fired = false;
  uint64_t pauses = 0;
};

// What must hold of the objects a script reaches wherever a run ended: no element is past an array's `length`.
constexpr char kSound[] =
    "(() => { var bad = '', names = Object.getOwnPropertyNames(globalThis); for (var i = 0; i < names.length; i++) {"
    " var d = Object.getOwnPropertyDescriptor(globalThis, names[i]), a = d.value; if (!Array.isArray(a)) continue;"
    " var keys = Object.getOwnPropertyNames(a); for (var j = 0; j < keys.length; j++)"
    " if (String(keys[j] >>> 0) === keys[j] && !((keys[j] >>> 0) < a.length)) bad += names[i] + '[' + keys[j] + ']'; } return bad; })();";

Answer run(Copies<Rig> & machines, const Program & program, bool handles, GLECMA_FaultKind kind, uint64_t nth) {
  const StepResult out = machines.step([&](Rig & rig, StepResult & result) {
    Machine & m = rig.m;
    m.fault_handles = handles;
    const Ran r = m.Run(program.source, false, kind, nth);
    m.fault_handles = false;
    result.n[0] = m.pauses;
    result.n[1] = m.fault_left == 0;
    const std::string host = seen_text();
    if (r.result == GRCORE_ERR_GUEST) {
      result.text = "threw " + m.ThrownText(r.thrown);
    } else if (r.result == GRCORE_OK) {
      result.text = program.query[0] == '\0' ? r.text : m.Run(program.query).text;
    } else {
      result.n[2] = 1;
      // Memory's end, and never an internal error or work not built, which is what a refusal taken for an answer makes.
      EXPECT_EQ(grcore_context_unwind_reason(m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << "result " << r.result;
      EXPECT_EQ(r.reason, GLECMA_REASON_NONE);
      EXPECT_TRUE(glecma_value_is_undefined(r.thrown));
      EXPECT_EQ(grcore_stack_frame_count(grcore_context_stack(m.w.ctx)), 0u);
      if (!tortured()) { // it walks every global, and what a collection could spoil is not what it looks for
        EXPECT_EQ(m.Run(kSound).text, "") << "an element past `length`";
      }
    }
    result.text += host;
  });
  return {out.text, out.n[2] != 0 ? ENDED : FINISHED, out.n[1] != 0, out.n[0]};
}

// No effect of a run that ended is one the whole run does not have.
bool within(const std::string & part, const std::string & whole) {
  const size_t a = part.rfind(" host "), b = whole.rfind(" host ");
  if (a == std::string::npos || b == std::string::npos) {
    return false;
  }
  const char *p = part.c_str() + a + 6, *w = whole.c_str() + b + 6;
  for (int i = 0; i < EFFECTS; i++) {
    char *pe = nullptr, *we = nullptr;
    if (std::strtoul(p, &pe, 10) > std::strtoul(w, &we, 10)) {
      return false;
    }
    p = pe + 1;
    w = we + 1;
  }
  return true;
}

class EveryRefusal : public ::testing::TestWithParam<std::tuple<size_t, bool, GLECMA_FaultKind>> {};

}  // namespace

TEST_P(EveryRefusal, IsAPauseOrTheEndOfTheRun) {
  const Program & program = programs[std::get<0>(GetParam())];
  if (program.slow && tortured()) {
    GTEST_SKIP() << "too slow under a collector torture: " << program.source;
  }
  const bool handles = std::get<1>(GetParam());
  const GLECMA_FaultKind kind = std::get<2>(GetParam());
  Copies<Rig> machines = rigs();
  const Answer clean = run(machines, program, false, GLECMA_FAULT_NONE, 0);
  ASSERT_EQ(clean.end, FINISHED) << program.source;
  // Most programs make fewer than 1200 handles, and a step that is wrong to run again is often wrong at one of them only,
  // so a sweep of pauses takes each. A loop repeats itself: past those the steps are longer. The end of a run is the same
  // code wherever it comes, so it is asked about less often. The dense gate takes each of nearly every program.
  const uint64_t every = tortured() ? 4 : dense() ? 10000 : kind == GLECMA_FAULT_BUDGET ? 1200 : 200;
  const uint64_t rate = dense() ? 60 : 25;
  uint64_t paused = 0, ended = 0;
  for (uint64_t nth = 1, step = 1;; nth += step) {
    const Answer a = run(machines, program, handles, kind, nth);
    SCOPED_TRACE(std::string(handles ? "handle " : "allocation ") + std::to_string(nth) + ": " + program.source);
    if (::testing::Test::HasFailure()) {
      return;
    }
    if (!a.fired) {
      EXPECT_EQ(a.text, clean.text);
      break; // the run has fewer than that
    }
    if (a.end == ENDED) {
      EXPECT_TRUE(within(a.text, clean.text)) << a.text << " of" << clean.text;
      ended++;
    } else {
      EXPECT_EQ(a.text, clean.text) << a.pauses << " pauses";
      paused += a.pauses != 0;
    }
    if (::testing::Test::HasFailure()) {
      return;
    }
    step = nth < every ? 1 : tortured() ? 3 * nth : 1 + nth / rate;
  }
  if (kind == GLECMA_FAULT_BUDGET) {
    EXPECT_GT(paused, 0u) << "no step was refused and run again: " << program.source;
  } else {
    EXPECT_GT(ended, 0u) << program.source;
    EXPECT_EQ(paused, 0u) << program.source;
  }
  RecordProperty("paused", static_cast<int>(paused));
  RecordProperty("ended", static_cast<int>(ended));
}

INSTANTIATE_TEST_SUITE_P(Programs, EveryRefusal,
    ::testing::Combine(::testing::Range(size_t{0}, sizeof(programs) / sizeof(programs[0])), ::testing::Bool(),
        ::testing::Values(GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM)),
    [](const ::testing::TestParamInfo<EveryRefusal::ParamType> & info) {
      return "P" + std::to_string(std::get<0>(info.param)) + (std::get<1>(info.param) ? "Handle" : "Allocation") +
             (std::get<2>(info.param) == GLECMA_FAULT_BUDGET ? "Budget" : "Allocator");
    });

namespace {

// One operand of each is large.
const Program large[] = {
    {"'a'.repeat(1 << 20).length;"},
    {"'ab'.padStart(1 << 20, 'xyz').length;"},
    {"var s = 'a'; for (var i = 0; i < 20; i++) s += s; s.charCodeAt(5) + s.length;"},
    {"var s = 'a'; for (var i = 0; i < 20; i++) s += s; (s < s + 'b') + s.length;"},
    {"(7n ** 60000n).toString().length;", "", false, true},
    {"(7n ** 300000n) % 1000n + '';", "", false, true},
    {"(1n << 4000000n) > 1n;"},
    {"BigInt('0x' + 'f'.repeat(400000)) > 1n;"},
    {"encodeURIComponent('\\u00e9'.repeat(100000)).length;"},
    {"escape('\\u00e9'.repeat(100000)).length;"},
    {"decodeURIComponent('%41'.repeat(100000)).length;"},
    {"(10n ** 60000n).toLocaleString().length;"},
    {"'\\u00e9'.repeat(200000).toUpperCase().length;"},
    {"'e\\u0301'.repeat(100000).normalize('NFC').length;"},
    {"'ab'.repeat(200000).replaceAll('b', 'cde').length;"},
    {"'a,b'.repeat(50000).split(',').join(';').length;", "", false, true},
    {"String.fromCharCode.apply(null, Array(60000).fill(233)).length;", "", true},
    {"'x' + '<'.repeat(300000).anchor('n').length;"},
    {"var s = new Set(); for (var i = 0; i < 20000; i++) s.add(i); s.size + '/' + new Set(s).size;", "", false, true},
};

class LargeOperand : public ::testing::TestWithParam<size_t> {};

}  // namespace

// Nothing is armed: the budget itself refuses, with `room` bytes left, and is raised at the pause. A kernel that reads any
// limit as a cap of its own throws a RangeError instead, which a script could catch.
TEST_P(LargeOperand, MeetsTheBudgetAsAPauseAndNeverAsACap) {
  const Program & program = large[GetParam()];
  if (program.slow && tortured()) {
    GTEST_SKIP() << "too slow under a collector torture: " << program.source;
  }
  Copies<Rig> machines = rigs();
  const std::string expected =
      machines.step([&](Rig & rig, StepResult & out) { out.text = rig.m.Run(program.source).text; }).text;
  ASSERT_NE(expected, "") << program.source;
  uint64_t paused = 0;
  for (uint64_t room = 4096; room < (uint64_t{8} << 20) && !HasFailure(); room += tortured() ? 15 * room : room / (dense() ? 12 : 5)) {
    const StepResult out = machines.step([&](Rig & rig, StepResult & result) {
      rig.m.room = room;
      const Ran r = rig.m.Run(program.source);
      result.n[0] = rig.m.pauses;
      if (program.native && r.result != GRCORE_OK && r.result != GRCORE_ERR_GUEST) {
        EXPECT_EQ(grcore_context_unwind_reason(rig.m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY);
        EXPECT_EQ(r.reason, GLECMA_REASON_NONE);
        result.n[0] = 1;
        result.text = expected;
        return;
      }
      EXPECT_EQ(r.result, GRCORE_OK) << (r.result == GRCORE_ERR_GUEST ? rig.m.ThrownText(r.thrown) : "ended");
      result.text = r.text;
    });
    EXPECT_EQ(out.text, expected) << "room " << room << ": " << program.source;
    paused += out.n[0] != 0;
  }
  EXPECT_GT(paused, 0u) << program.source;
}

INSTANTIATE_TEST_SUITE_P(Programs, LargeOperand, ::testing::Range(size_t{0}, sizeof(large) / sizeof(large[0])));

// Not a refusal of memory: what a construct refused by the stack caps leaves in the run for the next call of a class.
TEST(Refusals, AConstructThatPushedNoFrameLeavesNoTarget) {
  Machine m;
  if (tortured()) {
    m.w.agent->options[GLECMA_OPTION_CALL_DEPTH] = 100;
  }
  EXPECT_EQ(m.Run("class C { constructor() { this.ran = 1; } }"
                  "class K { constructor() { K.deep = K.deep + 1; new K(); } } K.deep = 0;"
                  "var r = 'none'; try { new K(); } catch (e) { try { C(); r = 'ran'; } catch (f) { r = f.name; } } r;").text,
      "TypeError");
}

// An error whose message has the greatest length a string may have: the header and the frames do not fit after it, and
// that is not a refusal of anything the program asked for.
TEST(Refusals, AnErrorsStackLeavesOutWhatDoesNotFitAfterItsMessage) {
  Machine m;
  EXPECT_EQ(m.Run("function f(n) { return new Error('a'.repeat(n)); } f(1).message;").text, "a");
  m.w.agent->options[GLECMA_OPTION_STRING_UNITS] = 2000;
  for (const char * n : {"2000", "1999", "1990", "1980", "100"}) {
    const Ran r = m.Run(std::string("var e = f(") + n + "); e.message.length + ',' + (e.stack.length > 0 && e.stack.length <= 2000);");
    EXPECT_EQ(r.result, GRCORE_OK) << n << " reason " << static_cast<int>(r.reason);
    EXPECT_EQ(r.text, std::string(n) + ",true");
  }
}

// A call of Math.random that was refused draws nothing: the next call gives the number it would have given.
TEST(Refusals, ARefusedDrawLeavesTheSequenceAsItWas) {
  Copies<Rig> machines = rigs();
  const char source[] = "Math.random();";
  const std::string expected = machines.step([&](Rig & rig, StepResult & out) { out.text = rig.m.Run(source).text; }).text;
  uint64_t ended = 0;
  bool past = false;
  for (uint64_t nth = 1; !past && !HasFailure(); nth++) {
    ASSERT_LT(nth, 5000u);
    const StepResult out = machines.step([&](Rig & rig, StepResult & result) {
      rig.m.fault_handles = true;
      const Ran r = rig.m.Run(source, false, GLECMA_FAULT_OOM, nth);
      rig.m.fault_handles = false;
      result.n[0] = rig.m.fault_left != 0;
      result.n[1] = r.result != GRCORE_OK;
      result.text = r.result == GRCORE_OK ? r.text : rig.m.Run(source).text;
    });
    past = out.n[0] != 0;
    ended += out.n[1];
    EXPECT_EQ(out.text, expected) << "handle " << nth;
  }
  EXPECT_GT(ended, 0u);
}

// A job refused before it has begun is not lost: the run ends, and the agent's next run starts it.
TEST(Refusals, AJobThatCouldNotBeginIsRunByTheNextRun) {
  Copies<Rig> machines = rigs();
  uint64_t ended = 0;
  std::string first;
  bool past = false;
  for (uint64_t nth = 1; !past && !HasFailure(); nth++) {
    ASSERT_LT(nth, 5000u);
    const StepResult out = machines.step([&](Rig & rig, StepResult & result) {
      const Ran r = rig.m.Run("var out = '', go; new Promise((a) => { go = a; }).then(() => { out += 'j'; }); var ran = 1; go(); ran = 2;", false,
          GLECMA_FAULT_OOM, nth);
      result.n[0] = rig.m.fault_left != 0;
      if (r.result != GRCORE_OK && rig.m.Run("typeof ran === 'number' ? ran : 0;").text == "2") {
        result.n[1] = 1; // the script had finished, so what was refused was the job
        result.text = rig.m.Run("out;").text;
      }
    });
    past = out.n[0] != 0;
    if (out.n[1] != 0) {
      ended++;
      first = ended == 1 ? out.text : first;
    }
  }
  EXPECT_GT(ended, 1u);
  EXPECT_EQ(first, "j") << "the first refusal after the script is of the call that starts the job; the later ones are the job's own";
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
