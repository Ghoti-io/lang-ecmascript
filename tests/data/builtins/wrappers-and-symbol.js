// Boolean, Number and Symbol, and property access on primitives (builtins.def).
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
check(Boolean(0) === false && Boolean("x") === true && Boolean() === false, "Boolean as a function");
var b = new Boolean(1);
check(typeof b === "object" && b.valueOf() === true && b.toString() === "true", "Boolean wrapper");
check(Object.getPrototypeOf(b) === Boolean.prototype, "Boolean prototype");
check(Number() === 0 && Number("12") === 12 && Number(undefined) !== Number(undefined), "Number as a function");
var n = new Number(7);
check(typeof n === "object" && n.valueOf() === 7 && n.toString() === "7", "Number wrapper");
// ToObject, which Object() reaches: each kind of primitive gets the wrapper of its own prototype.
[[true, Boolean], [5, Number], ["s", String], [Symbol.iterator, Symbol], [1n, BigInt]].forEach(function (pair) {
  var w = Object(pair[0]);
  check(typeof w === "object" && Object.getPrototypeOf(w) === pair[1].prototype && w.valueOf() === pair[0],
      "ToObject of a " + typeof pair[0]);
});
check((5).toString() === "5" && (5).valueOf() === 5, "a primitive Number's properties");
check(true.toString() === "true", "a primitive Boolean's properties");
check(typeof Symbol() === "symbol" && typeof Symbol("d") === "symbol", "Symbol()");
check(Symbol() !== Symbol(), "symbols are unique");
var threw = false;
try { new Symbol(); } catch (e) { threw = e instanceof TypeError; }
check(threw, "new Symbol throws a TypeError");
threw = false;
try { Boolean.prototype.valueOf.call({}); } catch (e) { threw = e instanceof TypeError; }
check(threw, "an incompatible receiver throws a TypeError");
check(typeof Symbol.iterator === "symbol" && Symbol.iterator === Symbol.iterator, "well-known symbols");
var d = Object.getOwnPropertyDescriptor(Symbol, "iterator");
check(!d.writable && !d.enumerable && !d.configurable, "well-known symbol attributes");
check(Object.prototype.toString.call(true) === "[object Boolean]", "Object.prototype.toString of a primitive");
