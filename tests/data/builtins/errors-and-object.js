// The Error family, Object and the global values, as the minimal intrinsics define them (builtins.def).
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
var e = new TypeError("boom");
check(e instanceof TypeError, "instanceof TypeError");
check(e instanceof Error, "instanceof Error");
check(e.message === "boom", "message");
check(Object.getPrototypeOf(e) === TypeError.prototype, "proto");
check(TypeError.prototype.name === "TypeError", "name");
check(Error("x").message === "x", "call form");
check(e.toString() === "TypeError: boom", "toString " + e.toString());
check(NaN !== NaN && Infinity > 1e308, "globals");
var o = {};
Object.defineProperty(o, "a", {value: 1, enumerable: false});
var d = Object.getOwnPropertyDescriptor(o, "a");
check(d.value === 1 && d.writable === false && d.enumerable === false && d.configurable === false, "desc");
check(o.hasOwnProperty("a"), "has");
check(Object.is(NaN, NaN) && !Object.is(0, -0), "is");
check(Object.prototype.toString.call(e) === "[object Error]", "tag");
check(Object.getOwnPropertyDescriptor(Error.prototype, "message").value === "", "Error.prototype.message");
check(Error.prototype.constructor === Error && Object.getPrototypeOf(TypeError) === Error, "constructor chain");
var withCause = new Error("m", { cause: 7 });
check(withCause.cause === 7 && !Object.getOwnPropertyDescriptor(withCause, "cause").enumerable, "cause");
check(!("cause" in new Error("m", {})), "no cause without the option");
var FP = Object.getPrototypeOf(function () {});
var threw = false;
try { Object.defineProperty(1, "a", {}); } catch (x) { threw = x instanceof TypeError; }
check(threw, "defineProperty of a primitive throws a TypeError");
threw = false;
try { Object.defineProperty({}, "a", { get: 1 }); } catch (x) { threw = x instanceof TypeError; }
check(threw, "a getter that is no function throws a TypeError");
check(Object.prototype.toString.call(null) === "[object Null]", "toString of null");
check(FP.call.call(function () { return this.v; }, { v: 5 }) === 5, "call");
check(FP.apply.call(function (a, b) { return a + b; }, null, { length: 2, 0: 1, 1: 2 }) === 3, "apply");

