// for-in and for-of (clauses 14.7.5): the head forms, the per-iteration binding, break, continue and return closing
// the iterator, and the order of the keys.
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
var s = "";
for (var k in { a: 1, b: 2 }) { s += k; }
check(s === "ab", "for-in");
function P() { this.b = 2; }
P.prototype.a = 1;
s = "";
for (var k2 in new P()) { s += k2; }
check(s === "ba", "own keys first, then the prototype's");
var shadow = new P();
Object.defineProperty(shadow, "a", { value: 0, enumerable: false });
s = "";
for (var k3 in shadow) { s += k3; }
check(s === "b", "a non-enumerable own property hides the prototype's");
var del = { a: 1, b: 2, c: 3 };
s = "";
for (var k4 in del) { s += k4; delete del.b; }
check(s === "ac", "a key deleted before its turn is skipped");
var n = 0;
for (var k5 in null) { n++; }
for (var k6 in undefined) { n++; }
check(n === 0, "for-in over null or undefined runs no iteration");
s = "";
for (let [p, q] of [[1, 2], [3, 4]]) { s += p + q; }
check(s === "37", "for-of with a pattern");
var fs = [];
for (let x of [1, 2, 3]) { fs.push(function () { return x; }); }
check(fs[0]() + fs[2]() === 4, "a closure keeps its iteration's binding");
fs = [];
for (let k7 in { a: 1, b: 2 }) { fs.push(function () { return k7; }); }
check(fs[0]() + fs[1]() === "ab", "for-in per-iteration binding");
var o = { p: 0 };
for (o.p of [5, 6]) { }
check(o.p === 6, "a member as the head");
var z;
for ([z] of [[8]]) { }
check(z === 8, "a pattern as the head");
var tdz = false;
try { for (let w of [w]) { } } catch (e) { tdz = e instanceof ReferenceError; }
check(tdz, "the head's binding is dead while the right side runs");

var log = [];
function iterable(count) {
  var i = 0;
  var obj = {};
  obj[Symbol.iterator] = function () {
    return {
      next() { log.push("next"); i++; return { value: i, done: i > count }; },
      return() { log.push("return"); return {}; }
    };
  };
  return obj;
}
for (var v of iterable(3)) { }
check(log.join() === "next,next,next,next", "a finished loop does not close: " + log.join());
log = [];
for (var v2 of iterable(3)) { break; }
check(log.join() === "next,return", "break closes");
log = [];
for (var v3 of iterable(3)) { continue; }
check(log.join() === "next,next,next,next", "continue does not close");
log = [];
(function () { for (var v4 of iterable(3)) { return 1; } })();
check(log.join() === "next,return", "return closes");
log = [];
try { for (var v5 of iterable(3)) { throw new Test262Error("x"); } } catch (e) { }
check(log.join() === "next,return", "a throw closes");
log = [];
outer: for (var a of [1, 2]) { for (var v6 of iterable(3)) { continue outer; } }
check(log.join() === "next,return,next,return", "a continue to an outer loop closes the inner one: " + log.join());
log = [];
outer2: for (var a2 of iterable(3)) { for (var v7 of iterable(3)) { break outer2; } }
check(log.join() === "next,next,return,return", "a break to an outer loop closes both: " + log.join());
var returnThrows = {};
returnThrows[Symbol.iterator] = function () { return { next() { return { value: 1, done: false }; }, return() { throw new RangeError("r"); } }; };
try { for (var v8 of returnThrows) { break; } check(false, "break lets return()'s error through"); } catch (e) { check(e instanceof RangeError, "break: return()'s error"); }
try { for (var v9 of returnThrows) { throw new Test262Error("body"); } } catch (e) { check(e instanceof Test262Error, "a throw is not replaced by return()'s error"); }
var nonObject = {};
nonObject[Symbol.iterator] = function () { return { next() { return { value: 1, done: false }; }, return() { return 1; } }; };
try { for (var v10 of nonObject) { break; } check(false, "return() must give an object"); } catch (e) { check(e instanceof TypeError, "a non-object result of return() is a TypeError"); }
var nextThrows = {};
nextThrows[Symbol.iterator] = function () { return { next() { throw new Test262Error("n"); }, return() { log.push("return!"); return {}; } }; };
log = [];
try { for (var v11 of nextThrows) { } } catch (e) { check(e instanceof Test262Error, "next's error"); }
check(log.join() === "", "an error from next() does not close");
var count = 0;
a: b: for (var v12 of [1, 2]) { count++; continue a; }
check(count === 2, "two labels on one loop");
// A generator function's prototype object (clauses 15.5.4, 15.6.4, 27.5.1 and 27.6.1): made with the function,
// inheriting from the generator prototype of its kind, with no constructor of its own.
function* gen1() {}
function* gen2() {}
async function* agen() {}
var proto1 = Object.getPrototypeOf(gen1.prototype);
if (typeof gen1.prototype !== "object" || gen1.prototype === gen2.prototype) { throw new Error("a prototype each"); }
if (Object.getPrototypeOf(gen2.prototype) !== proto1 || proto1 === Object.prototype) { throw new Error("generator prototype"); }
if (Object.getPrototypeOf(agen.prototype) === proto1) { throw new Error("async generator prototype"); }
if (Object.getOwnPropertyDescriptor(gen1, "prototype").enumerable) { throw new Error("not enumerable"); }
if (Object.getOwnPropertyDescriptor(gen1, "prototype").configurable) { throw new Error("not configurable"); }
if (!Object.getOwnPropertyDescriptor(gen1, "prototype").writable) { throw new Error("writable"); }
if (Object.getOwnPropertyDescriptor(gen1.prototype, "constructor") !== undefined) { throw new Error("no constructor"); }
if (typeof gen1 !== "function") { throw new Error("a function"); }
