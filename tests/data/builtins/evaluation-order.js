// The order in which each family of operators evaluates its operands and converts them, seen through side-effecting
// getters, valueOf, toString and Symbol.toPrimitive. Each family is run on primitive operands (the C fast path of the
// conversions converts them at once) and on object operands (the fast path declines and the instruction delegates to
// the routine of the image, which runs the script's own methods), and both must give the same values; the order of
// the effects is the specification's: ToPrimitive, ToString, ToNumeric, ToPropertyKey and the object-reading half of
// ToPropertyDescriptor (clauses 7.1, 7.2, 13.5 to 13.15 and 6.2.6.5).
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
function throws(f, C, m) { try { f(); } catch (e) { check(e instanceof C, m + ": the wrong error " + e); return; } check(false, m + ": no error"); }
var log = [];
function note(n) { log.push(n); }
function took(expected, m) { var got = log.join(); log = []; check(got === expected, m + ": " + got + " (expected " + expected + ")"); }
// An operand that records its own conversion and answers `v`, through valueOf, through toString, or by Symbol.toPrimitive.
function viaValueOf(name, v) { return { valueOf() { note(name + ":valueOf"); return v; }, toString() { note(name + ":toString"); return "s"; } }; }
function viaToString(name, s) { return { valueOf() { note(name + ":valueOf"); return {}; }, toString() { note(name + ":toString"); return s; } }; }
function viaHint(name, v) { var o = {}; o[Symbol.toPrimitive] = function (hint) { note(name + ":" + hint); return v; }; return o; }
function at(name, v) { note(name); return v; }

// Arithmetic: both operands are evaluated first, then the left is converted, then the right (clause 13.15.4).
check(viaValueOf("a", 6) * viaValueOf("b", 7) === 42, "multiply");
took("a:valueOf,b:valueOf", "multiply converts left to right");
check(at("l", viaValueOf("a", 9)) - at("r", viaValueOf("b", 4)) === 5, "subtract");
took("l,r,a:valueOf,b:valueOf", "operands are evaluated before either is converted");
check(viaValueOf("a", 7) % viaValueOf("b", 4) === 3 && viaValueOf("a", 2) ** viaValueOf("b", 3) === 8, "remainder and exponent");
log = [];
check(viaHint("a", 3) / viaHint("b", 2) === 1.5, "divide through toPrimitive");
took("a:number,b:number", "a numeric operator asks for the number hint");
// Addition asks for the default hint, and a string on either side makes it concatenation.
check(viaHint("a", 1) + viaHint("b", 2) === 3, "add");
took("a:default,b:default", "addition asks for the default hint");
check(viaValueOf("a", "p") + viaValueOf("b", 1) === "p1", "a string operand concatenates");
took("a:valueOf,b:valueOf", "valueOf is asked before toString for the default hint");
check(2 * 3 === 6 && 1 + 2 === 3 && "a" + 1 === "a1" && 7 % 4 === 3 && 2 ** 3 === 8 && 1 - 2 === -1, "the primitive forms agree");
// A throwing conversion of the left operand means the right is never converted.
throws(function () { ({ valueOf() { note("a"); throw new RangeError("a"); } }) * viaValueOf("b", 1); }, RangeError, "the left throws");
took("a", "a throw of the left operand stops the right from being converted");
throws(function () { Symbol() * viaValueOf("b", 1); }, TypeError, "a symbol operand");
took("", "a symbol is refused as the left operand is converted: the right operand is never converted");

// Bitwise and shifts convert left to right too.
check((viaValueOf("a", 12) & viaValueOf("b", 10)) === 8 && (viaValueOf("a", 1) << viaValueOf("b", 3)) === 8, "bitwise and shift");
took("a:valueOf,b:valueOf,a:valueOf,b:valueOf", "bitwise operands, in order");
check((viaValueOf("a", -8) >>> viaValueOf("b", 1)) === 2147483644 && (viaValueOf("a", 5) | viaValueOf("b", 2)) === 7 && (viaValueOf("a", 5) ^ viaValueOf("b", 1)) === 4, "more bitwise");
log = [];

// Relational operators convert the left operand first, whatever the operator (clause 13.10.1); `a > b` is b < a
// computed with LeftFirst false, which still converts a first.
check(viaValueOf("a", 1) < viaValueOf("b", 2), "less than");
took("a:valueOf,b:valueOf", "a < b");
check(viaValueOf("a", 3) > viaValueOf("b", 2), "greater than");
took("a:valueOf,b:valueOf", "a > b converts a first");
check(viaValueOf("a", 2) <= viaValueOf("b", 2) && viaValueOf("a", 2) >= viaValueOf("b", 2), "less or equal, greater or equal");
took("a:valueOf,b:valueOf,a:valueOf,b:valueOf", "a <= b, a >= b");
check(viaToString("a", "b") < viaToString("c", "c"), "two strings compare as strings");
took("a:valueOf,a:toString,c:valueOf,c:toString", "an object whose valueOf answers an object falls to toString");
check(1 < 2 && "a" < "b" && !(2 < 1) && !("b" < "a") && 1 <= 1 && 2 >= 2 && !(NaN < 1) && !(1 <= NaN), "the primitive forms agree");

// Equality: an object is converted when the other operand is a primitive, and only then.
check(viaValueOf("a", 5) == 5 && 5 == viaValueOf("b", 5), "loose equality with a primitive");
took("a:valueOf,b:valueOf", "an object is converted against a primitive");
var same = viaValueOf("a", 1);
check(same == same && !(viaValueOf("a", 1) == viaValueOf("b", 1)) && viaValueOf("a", 1) != viaValueOf("b", 1), "two objects are compared by identity");
took("", "no conversion for two objects");
check(null == undefined && !(null == 0) && "1" == 1 && 1 == "1" && true == 1 && !(NaN == NaN) && !(undefined == 0), "the primitive forms agree");

// Unary operators.
check(-viaValueOf("a", 3) === -3 && +viaValueOf("a", "4") === 4 && ~viaValueOf("a", 5) === -6 && !viaValueOf("a", 0) === false, "unary");
took("a:valueOf,a:valueOf,a:valueOf", "unary minus, plus and complement convert; logical not does not");
check(typeof viaValueOf("a", 1) === "object" && typeof 1 === "number", "typeof converts nothing");
took("", "typeof");
var inc = viaValueOf("a", 5);
var res = inc++;
check(res === 5 && inc === 6, "postfix on an object answers the converted old value");
took("a:valueOf", "postfix converts once");
var inc2 = viaValueOf("a", 5);
check(++inc2 === 6, "prefix");
took("a:valueOf", "prefix converts once");

// Template literals convert each substitution to a string, in order, with ToString (the string hint).
check(`${viaToString("a", "x")}-${viaToString("b", "y")}` === "x-y", "template");
took("a:toString,b:toString", "a template asks for the string hint: toString first");
check(`${viaHint("a", "p")}${viaHint("b", "q")}` === "pq", "template through toPrimitive");
took("a:string,b:string", "the string hint");
throws(function () { `${Symbol()}`; }, TypeError, "a symbol in a template");
check(`${1}${"s"}${null}${undefined}${true}` === "1snullundefinedtrue", "the primitive forms agree");
check("a" + `${at("1", 1)}${at("2", 2)}` === "a12", "templates evaluate and convert in turn");
took("1,2", "the substitutions are evaluated in order");
// A substitution is converted as soon as it is evaluated, before the next is.
log = [];
`${at("e1", viaToString("a", "x"))}${at("e2", viaToString("b", "y"))}`;
took("e1,a:toString,e2,b:toString", "a template converts each substitution before the next is evaluated");

// Property keys: a computed key is converted with ToPropertyKey, the string hint, once, in the order of the literal.
var obj = { [viaToString("k1", "p")]: at("v1", 1), [viaToString("k2", "q")]: at("v2", 2) };
check(obj.p === 1 && obj.q === 2, "computed keys");
took("k1:toString,v1,k2:toString,v2", "a computed key is converted before its value is evaluated");
var target = { get p() { note("get p"); return 1; }, set p(v) { note("set p " + v); } };
target[viaToString("k", "p")] = at("rhs", 5);
took("rhs,k:toString,set p 5", "the right side is evaluated, then the key is converted (the clause evaluates the key's expression first and converts when the reference is used)");
target[viaToString("k", "p")] += at("rhs", 1);
took("k:toString,get p,rhs,set p 2", "a compound assignment converts the key once, then reads, evaluates the right and writes");
log = [];
check(target[viaToString("k", "p")] === 1, "a keyed read");
took("k:toString,get p", "a read converts the key then reads");
check(("p" in target) && (viaToString("k", "p") in target), "in converts the left operand with ToPropertyKey");
took("k:toString", "in");
throws(function () { "p" in 5; }, TypeError, "in with a primitive right operand");
throws(function () { viaToString("k", "p") in 5; }, TypeError, "in with a primitive right operand and a converted left");
took("", "the right operand is checked before the left is converted");
check(delete target[viaToString("k", "zz")], "delete converts its key");
took("k:toString", "delete");
// The order of the keys of a nested destructuring through objects.
var tgt2 = {};
({ [viaToString("k", "a")]: tgt2[viaToString("t", "b")] = at("d", 1) } = {});
check(tgt2.b === 1, "destructuring into a computed target");
took("k:toString,d,t:toString", "the source key, then the default, and the target's key is converted when the value is put (clause 13.3.3: a[b] = c converts after c)");

// Object operands of instanceof and in: the right operand's Symbol.hasInstance, then its prototype property.
function Ctor() {}
var withInstance = { [Symbol.hasInstance](v) { note("hasInstance"); return v === 1; } };
check((1 instanceof withInstance) === true && !(2 instanceof withInstance), "Symbol.hasInstance");
took("hasInstance,hasInstance", "instanceof asks the right operand's @@hasInstance");
check(new Ctor() instanceof Ctor && !({} instanceof Ctor) && !(1 instanceof Ctor), "ordinary instanceof");
throws(function () { ({}) instanceof 1; }, TypeError, "a primitive right operand");
throws(function () { ({}) instanceof {}; }, TypeError, "a right operand that is not callable");

// Calls: the callee's reference (its object, then its member), the arguments left to right, then the call; a spread
// drains its iterator as it is reached.
var callee = { get m() { note("get m"); return function () { note("call"); return arguments.length; }; } };
check(at("obj", callee).m(at("a", 1), at("b", 2)) === 2, "call");
took("obj,get m,a,b,call", "callee, arguments, call");
function Make(x, y) { note("construct"); this.s = x + y; }
check(new (at("ctor", Make))(at("x", 1), at("y", 2)).s === 3, "new");
took("ctor,x,y,construct", "new evaluates the constructor and the arguments, then constructs");
throws(function () { at("callee", undefined)(at("arg", 1)); }, TypeError, "calling undefined");
took("callee,arg", "the arguments are evaluated before the callee is found not callable");
throws(function () { at("callee", 1).x(at("arg", 1)); }, TypeError, "calling a missing member");
took("callee,arg", "the same for a member");
throws(function () { (void 0)[at("key", "k")] = at("rhs", 1); }, TypeError, "assignment to a member of undefined");
took("key,rhs", "the key and the right side are evaluated before the base is refused (clause 13.15.2)");

// Logical operators and the conditional do not evaluate what they skip; `??` tests nullishness only.
check((at("l", 0) && at("r", 1)) === 0 && (at("l", 1) || at("r", 2)) === 1 && (at("l", 0) ?? at("r", 3)) === 0, "short circuit");
took("l,l,l", "the right operand of &&, || and ?? is skipped");
check((at("l", null) ?? at("r", 3)) === 3 && (at("c", true) ? at("t", 1) : at("f", 2)) === 1, "the other arms");
took("l,r,c,t", "the arm taken is the only one evaluated");
var logical = { get p() { note("get"); return 1; }, set p(v) { note("set " + v); } };
logical.p ||= at("rhs", 9);
took("get", "||= with a truthy value neither evaluates the right side nor writes");
logical.p &&= at("rhs", 9);
took("get,rhs,set 9", "&&= with a truthy value evaluates the right side and writes");

// Optional chains: the base once, the rest skipped when it is nullish.
var chain = { get a() { note("get a"); return null; } };
check(chain.a?.[at("key", "k")].b === undefined, "an optional chain");
took("get a", "a nullish base skips the key and the rest of the chain");
check(at("o", undefined)?.[at("key", 1)] === undefined, "the base is nullish");
took("o", "nothing after a nullish base is evaluated");

// The object-reading half of ToPropertyDescriptor: the fields are read in a fixed order, each with [[Get]] and
// [[HasProperty]], and a field is read only if it is present.
var plain = {};
log = [];
var desc = {
  get enumerable() { note("enumerable"); return true; },
  get configurable() { note("configurable"); return true; },
  get value() { note("value"); return 7; },
  get writable() { note("writable"); return true; }
};
Object.defineProperty(plain, "y", desc);
took("enumerable,configurable,value,writable", "the descriptor's fields are read in the order of clause 6.2.6.5");
check(plain.y === 7, "the descriptor took effect");
var accessor = {
  get set() { note("set"); return function (v) { note("setter " + v); }; },
  get get() { note("get"); return function () { return 3; }; },
  get configurable() { note("configurable"); return true; },
  get enumerable() { note("enumerable"); return true; }
};
Object.defineProperty(plain, "z", accessor);
took("enumerable,configurable,get,set", "an accessor descriptor reads get before set");
plain.z = 1;
took("setter 1", "the setter is the one read");
throws(function () { Object.defineProperty(plain, "w", { get() {}, value: 1 }); }, TypeError, "both an accessor and a value");

// Spread and the order of iterator steps against the elements that follow.
log = [];
var steps = { [Symbol.iterator]() { var i = 0; return { next() { note("next " + i); i++; return { value: i, done: i > 2 }; } }; } };
var arr = [at("first", 0), ...steps, at("last", 3)];
took("first,next 0,next 1,next 2,last", "an array literal's spread drains the iterator where it stands");
check(arr.join() === "0,1,2,3", "the array");
