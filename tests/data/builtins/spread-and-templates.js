// Spread and rest (clauses 13.2.4 and 13.3.8), templates and tagged templates (13.2.8), and the remaining operators'
// edge cases that need no built-in.
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
function sum() { var s = 0; for (var i = 0; i < arguments.length; i++) { s += arguments[i]; } return s; }
check(sum(...[1, 2, 3], 4, ...[5]) === 15, "spread in a call");
var o = { m(...a) { return this.k + a.length; }, k: 10 };
check(o.m(...[1, 2]) === 12, "spread keeps this");
function C(a, b) { this.s = a + b; }
check(new C(...[3, 4]).s === 7, "spread in new");
check([...[1, 2], ...[3, 4]].length === 4, "spread in an array literal");
check([...[1, , 3]].length === 3 && !(1 in [...[1, , 3]]) === false, "a hole is read as undefined by spread");
var log = [];
var it = {};
it[Symbol.iterator] = function () {
  var i = 0;
  return { next() { log.push("next"); i++; return { value: i, done: i > 2 }; }, return() { log.push("return"); return {}; } };
};
log = [];
var arr = [...it];
check(arr.length === 2 && log.join() === "next,next,next", "a spread drains the iterator and never closes it");
log = [];
sum(1, ...it, (log.push("after"), 2));
check(log.join() === "next,next,next,after", "arguments are evaluated left to right, a spread as it is reached");
try { sum(...undefined); check(false, "undefined is not iterable"); } catch (e) { check(e instanceof TypeError, "spreading undefined"); }
try { [...{}]; check(false, "an object is not iterable"); } catch (e) { check(e instanceof TypeError, "spreading an object"); }
var calls = 0;
function f() { calls++; return function () { return arguments.length; }; }
check(f()(...[1, 2, 3]) === 3 && calls === 1, "the callee is evaluated once, before the spread");

// Templates.
function tag(s) { return s; }
var t = tag`a${1}b${2}c`;
check(t.length === 3 && t[0] === "a" && t[2] === "c" && t.raw[1] === "b", "the strings and the raw strings");
function frozen(a) {
  var d = Object.getOwnPropertyDescriptor(a, 0);
  var l = Object.getOwnPropertyDescriptor(a, "length");
  return d.writable === false && d.configurable === false && l.writable === false;
}
check(frozen(t) && frozen(t.raw), "both arrays are frozen");
var rd = Object.getOwnPropertyDescriptor(t, "raw");
check(rd.writable === false && rd.enumerable === false && rd.configurable === false, "raw is not writable, enumerable or configurable");
function site() { return tag`x`; }
check(site() === site(), "one object per site");
check(tag`x` !== tag`x`, "two sites, two objects");
var bad = tag`\unicode and \u{55}`;
check(bad[0] === undefined && bad.raw[0] === "\\unicode and \\u{55}", "an invalid escape cooks to undefined");
var order = [];
function tagOrder(s, a, b) { order.push("call"); }
tagOrder`${order.push("a")}${order.push("b")}`;
check(order.join() === "a,b,call", "substitutions before the call");
check(`a${1 + 1}b` === "a2b" && `${"x"}${"y"}` === "xy", "an untagged template");
var tsOrder = [];
var v1 = { toString() { tsOrder.push("1"); return "p"; }, valueOf() { tsOrder.push("v"); return 1; } };
var v2 = { toString() { tsOrder.push("2"); return "q"; } };
check(`${v1}${v2}` === "pq" && tsOrder.join() === "1,2", "a template converts with ToString, left to right");
