// An assignment to a read-only property fails silently in sloppy code and throws a TypeError in strict code.
function foo() {}
Object.defineProperty(foo.prototype, "bar", {value: "unwritable"});
var o = new foo();
var threw = false;
try { o.bar = "overridden"; } catch (e) { threw = e instanceof TypeError; }
var strictMode = (function () { return this === undefined; })();
if (threw !== strictMode) { throw new Error("assignment to a read-only property: threw " + threw + " in " + (strictMode ? "strict" : "sloppy") + " code"); }
if (o.bar !== "unwritable") { throw new Error("the property changed"); }
var big = {"6": "six", 7: "seven"};
if (big[6] !== "six" || big["7"] !== "seven" || Object.getOwnPropertyDescriptor(big, 6).value !== "six") { throw new Error("a quoted index key is an index key"); }
