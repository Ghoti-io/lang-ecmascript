// Array exotic objects, the Array constructor, isArray, push and join (builtins.def).
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
var a = [1, 2, 3];
check(a.length === 3 && a[0] === 1 && a[2] === 3, "a literal");
check(Array.isArray(a) && !Array.isArray({}) && !Array.isArray(1), "isArray");
check(Object.getPrototypeOf(a) === Array.prototype, "the prototype");
a[5] = 9;
check(a.length === 6, "an index past the end grows the length");
a.length = 2;
check(a.length === 2 && a[2] === undefined && !(5 in a), "a shorter length deletes the elements");
check(a.push(7, 8) === 4 && a[3] === 8 && a.length === 4, "push");
check([1, , 3].join("-") === "1--3" && [].join() === "", "join and holes");
check(new Array(3).length === 3 && Array(1, 2).length === 2 && Array("x")[0] === "x", "the constructor");
var threw = false;
try { new Array(-1); } catch (e) { threw = e instanceof RangeError; }
check(threw, "an invalid length is a RangeError");
threw = false;
try { a.length = 1.5; } catch (e) { threw = e instanceof RangeError; }
check(threw, "a fractional length is a RangeError");
var calls = 0;
a.length = { valueOf: function () { calls++; return 1; } };
check(a.length === 1 && calls === 2, "an object length is converted twice (ToUint32 and ToNumber)");
var frozen = Object.defineProperty([1, 2, 3], "length", { writable: false });
threw = false;
try { "use strict"; frozen.push(4); } catch (e) { threw = e instanceof TypeError; }
check(threw, "push on a non-writable length throws a TypeError");
var d = Object.getOwnPropertyDescriptor([], "length");
check(d.value === 0 && d.writable && !d.enumerable && !d.configurable, "the length property");
