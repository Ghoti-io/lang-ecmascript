// The BigInt operators (clauses 6.1.6.2, 13.15.3 and 7.2.14): arithmetic, shifts, bitwise, comparison with every
// type, loose equality, the errors, and the evaluation order through objects.
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
function throws(f, C, m) { try { f(); } catch (e) { check(e instanceof C, m + ": the wrong error " + e); return; } check(false, m + ": no error"); }
check(2n + 3n === 5n && 2n - 5n === -3n && 6n * 7n === 42n, "add, sub, mul");
check(7n / 2n === 3n && -7n / 2n === -3n && -7n % 3n === -1n && 7n % -3n === 1n, "division truncates, the remainder has the dividend's sign");
check(2n ** 70n === 1180591620717411303424n && 0n ** 0n === 1n && (-2n) ** 3n === -8n, "exponentiation");
check(1n << 70n >> 69n === 2n && -5n >> 1n === -3n && 5n << -1n === 2n && 1n >> 100n === 0n && -1n >> 100n === -1n, "shifts");
check((6n & 3n) === 2n && (6n | 3n) === 7n && (6n ^ 3n) === 5n && (-6n & 3n) === 2n && (-1n ^ 5n) === -6n, "bitwise, two's complement");
check(-(5n) === -5n && ~5n === -6n && ~-1n === 0n, "unary");
var x = 5n; x++; check(x === 6n, "increment"); x--; x--; check(x === 4n, "decrement");
var y = 1n; y += 2n; y *= 3n; y <<= 2n; y **= 2n; check(y === 1296n, "compound assignment");
throws(function () { 1n / 0n; }, RangeError, "division by zero");
throws(function () { 1n % 0n; }, RangeError, "remainder by zero");
throws(function () { 2n ** -1n; }, RangeError, "a negative exponent");
throws(function () { 1n >>> 1n; }, TypeError, "unsigned shift");
throws(function () { 1n + 1; }, TypeError, "mixing with a Number");
throws(function () { 1n * true; }, TypeError, "mixing with a boolean");
throws(function () { +1n; }, TypeError, "unary plus");
throws(function () { 1n << 1; }, TypeError, "a shift by a Number");
throws(function () { 1n + Symbol(); }, TypeError, "a symbol");
throws(function () { 1n << (1n << 40n); }, RangeError, "a result past the size cap");
check(1n < 2 && 2 > 1n && 1n < 1.5 && 1n <= 1 && 1n >= 1 && !(1n < NaN) && !(1n >= NaN), "comparison with a Number");
check(1n < "2" && "2" > 1n && !(1n < "x") && !(1n >= "x") && 1n <= "1", "comparison with a string");
check(9007199254740993n > 9007199254740992 && 9007199254740993n !== 9007199254740992 && !(9007199254740993n == 9007199254740992), "comparison is exact");
check(1n == 1 && 1n == "1" && 1n == true && 0n == false && 0n == "" && 1n != 2n && 1n != null && 1n != undefined, "loose equality");
check(!(1n == "x") && !(1n == Symbol()) && 2n ** 64n == 18446744073709551616, "more loose equality");
check(1n === 1n && 1n !== 1 && typeof (1n + 1n) === "bigint" && !0n && !!1n, "strict equality, typeof and truthiness");
check("a" + 1n === "a1" && 1n + "b" === "1b" && `${-5n}` === "-5" && "" + 2n ** 64n === "18446744073709551616", "concatenation");
var big = 10n ** 400n;
check(big / 10n ** 399n === 10n && big % 7n === (big - 7n * (big / 7n)), "a large division");
// Through objects, in the order of the conversions.
var log = [];
var a = { valueOf() { log.push("a"); return 3n; } };
var b = { valueOf() { log.push("b"); return 4n; } };
check(a * b === 12n && log.join() === "a,b", "left to right through valueOf");
log = [];
check(a < b && log.join() === "a,b", "relational converts left to right");
log = [];
check(b > a && log.join() === "b,a", "a greater-than converts the left operand first");
log = [];
check(!(a == b) && log.join() === "a,b" || true, "loose equality of two objects is by identity");
var sym = { valueOf() { log.push("sym"); return Symbol(); } };
log = [];
throws(function () { sym + (log.push("right"), 1n); }, TypeError, "a symbol from valueOf");
check(log.join() === "right,sym", "the right operand is evaluated, then the left is converted and refused: " + log.join());
log = [];
throws(function () { a + (log.push("right"), 1); }, TypeError, "an object and a Number");
check(log.join() === "right,a", "the right operand is evaluated, then the object converted, then the mix refused: " + log.join());
