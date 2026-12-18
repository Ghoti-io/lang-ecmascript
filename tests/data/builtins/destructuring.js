// Destructuring (clauses 8.6.2, 13.15.5 and 14.3.3): declarations, assignment, parameters and catch parameters, the
// order of reads and conversions, defaults, rest, and the closing of an iterator on abrupt completion.
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
function throwsType(f, m) { try { f(); } catch (e) { check(e instanceof TypeError, m + ": the wrong error"); return; } check(false, m + ": no error"); }

var [a, b = 5, ...c] = [1, undefined, 3, 4];
check(a === 1 && b === 5 && c.length === 2 && c[1] === 4, "array declaration with a default and a rest");
var { x, y: { z } = { z: 9 }, ...rest } = { x: 1, q: 2, w: 3 };
check(x === 1 && z === 9 && rest.q === 2 && rest.w === 3 && rest.x === undefined, "object declaration");
let l, m;
[l, m] = [7, 8];
check(l === 7 && m === 8, "array assignment");
var o = {};
({ k: o.p, ...o.r } = { k: 3, u: 4 });
check(o.p === 3 && o.r.u === 4, "assignment to members and a rest");
try { throw [1, 2]; } catch ([e1, e2]) { check(e1 === 1 && e2 === 2, "a catch pattern"); }
var [, , third] = [1, 2, 3];
check(third === 3, "holes");
var r1 = ([a, b] = [b, a]);
check(Array.isArray(r1) && a === 5 && b === 1, "a swap, and the value of an assignment is its right side");

// The order: the key is converted, then the value read, then the default evaluated, then the target written.
var log = [];
var src = { get p() { log.push("get p"); return undefined; } };
var key = { toString() { log.push("key"); return "p"; } };
var tgt = { set t(v) { log.push("set " + v); } };
({ [key]: tgt.t = (log.push("default"), 7) } = src);
check(log.join() === "key,get p,default,set 7", "order of a computed key, a read, a default and a write: " + log.join());

// A null or undefined source is a TypeError, before anything is read.
throwsType(function () { var { q } = null; }, "null object source");
throwsType(function () { var [q] = undefined; }, "undefined array source");
throwsType(function () { ({} = null); }, "an empty pattern still checks");
var calls = 0;
var {} = { get x() { calls++; } };
check(calls === 0, "an empty pattern reads nothing");

// A rest element excludes the keys named, converted once.
var ex = { get a() { log.push("a"); return 1; }, b: 2, c: 3 };
log = [];
var { a: ra, ...others } = ex;
check(log.join() === "a" && others.b === 2 && others.c === 3 && !("a" in others), "the rest excludes what was named");

// Iterator closing.
function iterable(log, count) {
  var i = 0;
  var it = {
    next() { log.push("next"); return { value: i++, done: i > count }; },
    return() { log.push("return"); return {}; }
  };
  var obj = {};
  obj[Symbol.iterator] = function () { return it; };
  return obj;
}
log = [];
var [i1] = iterable(log, 5);
check(log.join() === "next,return", "an unexhausted iterator is closed: " + log.join());
log = [];
var [j1, j2, j3] = iterable(log, 2);
check(log.join() === "next,next,next" && j3 === undefined, "an exhausted iterator is not closed: " + log.join());
log = [];
var [...all] = iterable(log, 2);
check(log.join() === "next,next,next" && all.length === 2, "a rest drains the iterator and does not close it");
log = [];
try { [tgt.q = (function () { throw new Test262Error("boom"); })()] = iterable(log, 5); } catch (e) { check(e instanceof Test262Error, "the error is the default's"); }
check(log.join() === "next,return", "an abrupt default closes the iterator: " + log.join());
var closing = { [Symbol.iterator]() { return { next() { return { value: 1, done: false }; }, return() { throw new RangeError("close"); } }; } };
try { var [z1] = closing; check(false, "the error of return() is lost"); } catch (e) { check(e instanceof RangeError, "a normal completion lets return()'s error through"); }
var failing = { [Symbol.iterator]() { return { next() { return { value: 1, done: false }; }, return() { throw new RangeError("close"); } }; } };
var thrower = { set u(v) { throw new Test262Error("first"); } };
try { [thrower.u] = failing; } catch (e) { check(e instanceof Test262Error, "a throw completion is not replaced by return()'s error"); }
var nextThrows = { [Symbol.iterator]() { return { next() { throw new Test262Error("n"); }, return() { log.push("return!"); return {}; } }; } };
log = [];
try { var [n1] = nextThrows; } catch (e) { check(e instanceof Test262Error, "next's error"); }
check(log.join() === "", "an error from next() does not close the iterator");

// Parameters: the same patterns, evaluated in order, in a temporal dead zone of their own.
function p1({ a, b } = { a: 1, b: 2 }, [c, d] = [3, 4], ...[e, f]) { return a + b + c + d + e + f; }
check(p1(undefined, undefined, 5, 6) === 21, "pattern parameters with defaults and a rest pattern");
check(p1.length === 0, "the length stops at the first default");
try { (function (a = b, b) {})(); check(false, "a later parameter is dead"); } catch (e) { check(e instanceof ReferenceError, "a later parameter is in its dead zone"); }
function p2(a, b = a + 1, c = b + 1) { return [a, b, c].join(); }
check(p2(1) === "1,2,3" && p2(1, 5) === "1,5,6", "an earlier parameter is visible to a default");
function p3(a = 1) { return arguments.length; }
check(p3() === 0 && p3(undefined) === 1, "arguments counts the arguments passed, not the parameters");
function p4(a, ...r) { return r.length; }
check(p4() === 0 && p4(1) === 0 && p4(1, 2, 3) === 2 && p4.length === 1, "a rest parameter");
var p5 = (...r) => r.length;
check(p5(1, 2, 3) === 3, "a rest parameter of an arrow function");
