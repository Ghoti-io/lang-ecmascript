// Generator objects and their frames (clause 27.5): the protocol, return and throw through finally, yield* and what
// encloses a yield. check-builtin-scripts runs it paused at every poll as well.
function assert(c, m) { if (!c) { throw new Error(m); } }
var log = [];
function show(r) { log.push(String(r.value) + ":" + r.done); }
function* g(a) { var x = yield a; log.push("got " + x); try { yield 2; } finally { log.push("fin"); } return 3; }
var it = g(1);
assert(Object.getPrototypeOf(it) === g.prototype, "proto");
assert(it[Symbol.iterator]() === it, "self");
assert(String(it) === "[object Generator]", String(it));
show(it.next("ignored")); show(it.next("A")); show(it.next()); show(it.next());
assert(log.join() === "1:false,got A,2:false,fin,3:true,undefined:true", log.join());
log = [];
it = g(5); it.next(); it.next("B"); show(it.return(9)); show(it.next());
assert(log.join() === "got B,fin,9:true,undefined:true", log.join());
log = [];
it = g(5); it.next(); it.next("C");
try { it.throw(new Error("boom")); } catch (e) { log.push(e.message); }
show(it.next());
assert(log.join() === "got C,fin,boom,undefined:true", log.join());
it = g(1); assert(it.return(4).value === 4 && it.next().done, "return before start");
it = g(1); try { it.throw(7); assert(false, "no"); } catch (e) { assert(e === 7, "thrown"); } assert(it.next().done, "done");
var s = 0; function* r(n) { for (var i = 0; i < n; i++) yield i; } for (var v of r(100)) s += v; assert(s === 4950, "sum " + s);
assert([...r(4)].join() === "0,1,2,3", "spread");
function* d() { var v = yield* r(2); yield* [7, 8]; return v; }
assert([...d()].join() === "0,1,7,8", [...d()].join());
function* inner() { try { var a = yield 1; yield a; } finally { log.push("inner-fin"); } return "r"; }
function* outer() { var v = yield* inner(); yield v; }
log = []; it = outer(); assert(it.next().value === 1); assert(it.next("Z").value === "Z"); assert(it.next().value === "r"); assert(it.next().done);
log = []; it = outer(); it.next(); var rr = it.return(11); assert(rr.value === 11 && rr.done, "deleg return " + rr.value);
assert(log.join() === "inner-fin", "the delegate's return is called " + log.join());
// The delegate's return answers what the delegating return gives, and a throw it has no method for closes it.
var calls = [];
var plain = {[Symbol.iterator]() { return {next() { return {value: 1, done: false}; }, return(v) { calls.push("return " + v + " " + arguments.length); return {value: "from-return", done: true}; }}; }};
function* over() { yield* plain; }
it = over(); it.next(); rr = it.return(5); assert(rr.value === "from-return" && rr.done, "return value " + rr.value);
it = over(); it.next(); try { it.throw(1); assert(false, "no throw method"); } catch (e) { assert(e instanceof TypeError, String(e)); }
assert(calls.join() === "return 5 1,return undefined 0", calls.join());
var reentrant; function* re() { reentrant.next(); } reentrant = re();
try { reentrant.next(); assert(false); } catch (e) { assert(e instanceof TypeError, "running " + e); }
assert(reentrant.next().done, "after throw");
var o = { *m(x) { yield this.k + x; }, k: 1 };
assert(o.m(2).next().value === 3, "method");
try { new o.m(); assert(false, "new"); } catch (e) { assert(e instanceof TypeError, String(e)); }
assert(Object.getPrototypeOf(o.m.prototype) === Object.getPrototypeOf(g.prototype), "method proto");
try { new g(); assert(false, "new g"); } catch (e) { assert(e instanceof TypeError, String(e)); }
var GFP = Object.getPrototypeOf(g);
assert(GFP !== Function.prototype && Object.getPrototypeOf(GFP) === Function.prototype, "gfp");
assert(GFP[Symbol.toStringTag] === "GeneratorFunction" && GFP.prototype === Object.getPrototypeOf(g.prototype), "tags");
function* thisg() { "use strict"; yield this; }
assert(thisg.call(5).next().value === 5, "this");
class C { *g() { yield* super.toString === undefined ? [] : [1]; } static *[Symbol.iterator]() { yield "s"; } }
assert([...C].join() === "s", "static gen");
function* clo() { let a = 0; const f = () => a; while (a < 3) { a++; yield f; } }
var fs = [...clo()]; assert(fs[0]() === 3, "closure");
function* pat() { var [a, b = yield 1] = [2]; return a + b; }
it = pat(); assert(it.next().value === 1); assert(it.next(3).value === 5, "pattern");
function* args() { yield arguments.length; }
assert(args(1,2,3).next().value === 3, "arguments");

// Every enclosing construct a resumption's return or throw leaves through.
log = [];
var closed = 0;
var source = {[Symbol.iterator]() { return {n: 0, next() { return {value: ++this.n, done: false}; }, return() { closed++; return {}; }}; }};
function* each() { for (var v of source) { try { yield v; } finally { log.push("f" + v); } } }
it = each(); it.next(); it.next(); it.return(0);
assert(log.join() === "f1,f2" && closed === 1, "for-of closed by return " + log.join() + closed);
var holes = {[Symbol.iterator]() { return {next() { return {value: undefined, done: false}; }, return() { closed++; return {}; }}; }};
function* destructure() { var x; [x = yield 1] = holes; return x; }
it = destructure(); it.next(); closed = 0; assert(it.return(5).value === 5 && closed === 1, "pattern closed by return " + closed);
function* sw(k) { switch (k) { case 1: { let a = yield "one"; return a; } default: with_label: for (;;) { yield "d"; break with_label; } } return "end"; }
it = sw(1); it.next(); assert(it.next("A").value === "A", "switch");
it = sw(2); assert(it.next().value === "d" && it.next().value === "end", "label");
function* finallyYields() { try { return 1; } finally { yield 2; } }
it = finallyYields(); assert(it.next().value === 2); var last = it.next(); assert(last.value === 1 && last.done, "yield in finally");
function* overrides() { try { yield 1; } finally { return 9; } }
it = overrides(); it.next(); last = it.throw(new Error("x")); assert(last.value === 9 && last.done, "finally overrides throw");
function* paramThrows(a = missing) { }
try { paramThrows(); assert(false, "params"); } catch (e) { assert(e instanceof ReferenceError, "parameter errors are the call's"); }
var protoGone = function* () { }; protoGone.prototype = 1;
assert(Object.getPrototypeOf(protoGone()) === Object.getPrototypeOf(g.prototype), "a prototype that is no object");
