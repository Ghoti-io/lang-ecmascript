// String, its wrapper and the iterator prototypes (builtins.def).
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
check(String() === "" && String(12) === "12" && String(undefined) === "undefined", "String as a function");
check(String(Symbol("d")) === "Symbol(d)" && String(Symbol()) === "Symbol()", "String of a symbol");
var s = new String("abc");
check(typeof s === "object" && s.length === 3 && s[0] === "a" && s[2] === "c" && s[3] === undefined, "String wrapper indices");
check(s.valueOf() === "abc" && s.toString() === "abc" && "xyz".valueOf() === "xyz", "valueOf and toString");
check(Object.getPrototypeOf(s) === String.prototype && String.prototype.length === 0, "String prototype");
var d = Object.getOwnPropertyDescriptor(s, "1");
check(d.value === "b" && !d.writable && d.enumerable && !d.configurable, "an index is read-only and enumerable");
d = Object.getOwnPropertyDescriptor(s, "length");
check(d.value === 3 && !d.writable && !d.enumerable && !d.configurable, "length");
check(Object.defineProperty(s, "0", { value: "a" }) === s, "a compatible redefinition is accepted");
var threw = false;
try { Object.defineProperty(s, "0", { value: "z" }); } catch (e) { threw = e instanceof TypeError; }
check(threw, "an incompatible redefinition throws a TypeError");
s.x = 1;
check(s.hasOwnProperty("x") && s.hasOwnProperty(0) && !s.hasOwnProperty(3), "own properties");
threw = false;
try { String.prototype.valueOf.call({}); } catch (e) { threw = e instanceof TypeError; }
check(threw, "an incompatible receiver throws a TypeError");
check("abc".length === 3 && (new String("ab")).length === 2, "length of a primitive and a wrapper");
var it = "a😀b"[Symbol.iterator]();
var r = it.next();
check(r.value === "a" && r.done === false, "string iterator first");
r = it.next();
check(r.value === "😀" && r.done === false, "string iterator pair");
r = it.next();
check(r.value === "b" && !r.done, "string iterator last");
r = it.next();
check(r.done === true && r.value === undefined && it.next().done, "string iterator done");
check(Object.prototype.toString.call(it) === "[object String Iterator]", "string iterator tag");
var ai = [7, 8][Symbol.iterator]();
check(ai.next().value === 7 && ai.next().value === 8 && ai.next().done, "array iterator");
check(Object.prototype.toString.call(ai) === "[object Array Iterator]", "array iterator tag");
check(ai[Symbol.iterator]() === ai, "%IteratorPrototype%[@@iterator]");
check(Array.prototype[Symbol.iterator].name === "values", "the name of Array.prototype[@@iterator]");
threw = false;
try { ai.next.call(it); } catch (e) { threw = e instanceof TypeError; }
check(threw, "an array iterator's next refuses a string iterator");
