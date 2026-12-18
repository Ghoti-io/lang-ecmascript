// BigInt (builtins.def).
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
check(typeof BigInt(5) === "bigint" && BigInt(5).toString() === "5" && BigInt(-0) .toString() === "0", "BigInt of a Number");
check(BigInt("0x1F").toString() === "31" && BigInt(" 12 ").toString() === "12" && BigInt("").toString() === "0", "BigInt of a string");
check(BigInt("-9007199254740993").toString() === "-9007199254740993", "a large decimal string");
check(BigInt(2 ** 70).toString() === "1180591620717411303424", "a large Number");
check(BigInt(true).toString() === "1" && BigInt(false).toString() === "0", "BigInt of a Boolean");
check(BigInt(10n) === 10n, "BigInt of a BigInt");
check((255n).toString(16) === "ff" && BigInt(-255).toString(2) === "-11111111" && (255n).toString() === "255", "toString radix");
var threw = false;
try { BigInt(1.5); } catch (e) { threw = e instanceof RangeError; }
check(threw, "a fraction is a RangeError");
threw = false;
try { BigInt("1.5"); } catch (e) { threw = e instanceof SyntaxError; }
check(threw, "a bad string is a SyntaxError");
threw = false;
try { BigInt(undefined); } catch (e) { threw = e instanceof TypeError; }
check(threw, "undefined is a TypeError");
threw = false;
try { new BigInt(1); } catch (e) { threw = e instanceof TypeError; }
check(threw, "new BigInt is a TypeError");
threw = false;
try { (1n).toString(1); } catch (e) { threw = e instanceof RangeError; }
check(threw, "a radix of 1 is a RangeError");
var w = Object(1n);
check(typeof w === "object" && w.valueOf() === 1n && Object.getPrototypeOf(w) === BigInt.prototype, "a BigInt wrapper");
check(`${12n}` === "12" && String(12n) === "12", "ToString of a BigInt");
check(Object.prototype.toString.call(1n) === "[object BigInt]", "BigInt tag");
