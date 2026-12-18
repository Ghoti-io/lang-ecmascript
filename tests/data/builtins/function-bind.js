// Function.prototype.bind and toString (builtins.def).
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
function add(a, b, c) { return this.k + a + b + c; }
var FP = Object.getPrototypeOf(function () {});
var g = add.bind({k: 100}, 1, 2);
check(g(3) === 106, "bound this and arguments");
check(g.length === 1 && g.name === "bound add", "length and name");
check(typeof g === "function" && !g.hasOwnProperty("prototype"), "a bound function has no prototype");
var h = g.bind({k: 5}, 10);
check(h() === 113 && h.name === "bound bound add" && h.length === 0, "bind of a bound function keeps the first this");
check(Object.getPrototypeOf(g) === FP, "prototype of a bound function");
var threw = false;
try { FP.bind.call({}); } catch (e) { threw = e instanceof TypeError; }
check(threw, "bind of a non-function");
function foo(a, b) { return a; }
check(foo.toString() === "function foo(a, b) { return a; }", "source text");
check(Object.prototype.toString.call(function () {}) === "[object Function]", "tag");
check(g.toString() === "function bound add() { [native code] }", "native form of a bound function");
check(FP.toString.call(Object.prototype.hasOwnProperty) === "function hasOwnProperty() { [native code] }", "native form of a built-in");
threw = false;
try { FP.toString.call({}); } catch (e) { threw = e instanceof TypeError; }
check(threw, "toString of a non-function");
