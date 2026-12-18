// Derived classes (clause 15.7.14, 10.2.2): extends, super(), the binding of `this` in a derived constructor, and the
// result of a derived constructor.
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
function throws(E, f, m) { try { f(); } catch (e) { check(e instanceof E, m + ": the wrong error"); return; } check(false, m + ": no error"); }

class A { constructor(x) { this.x = x; } who() { return 'A'; } static sa() { return 'sa'; } }
class B extends A { constructor(x, y) { super(x); this.y = y; } who() { return 'B'; } }
var b = new B(1, 2);
check(b.x === 1 && b.y === 2 && b instanceof A && b instanceof B, 'super call binds this');
check(Object.getPrototypeOf(B) === A && Object.getPrototypeOf(B.prototype) === A.prototype, 'the parents');
check(B.sa() === 'sa', 'static inheritance');

// The default derived constructor passes every argument on.
class C extends A { } var c = new C(7, 8); check(c.x === 7 && c instanceof C, 'default derived constructor');

// This before super() is a ReferenceError; a second super() is one too, after its arguments are evaluated.
class D extends A { constructor() { this.z = 1; super(); } }
throws(ReferenceError, function () { new D(); }, 'this before super');
var evaluated = 0;
class E extends A { constructor() { super(1); super(evaluated = 1); } }
throws(ReferenceError, function () { new E(); }, 'second super'); check(evaluated === 1, 'the second super evaluates its arguments');
class E2 extends A { constructor() { } }
throws(ReferenceError, function () { new E2(); }, 'no super at all');

// An arrow function inside a derived constructor sees the binding, before and after.
class F extends A { constructor() { var get = () => this; var call = () => super(5); var before; try { get(); } catch (e) { before = e; } call(); super_ok = get() === this && this.x === 5 && before instanceof ReferenceError; } }
var super_ok; new F(); check(super_ok, 'arrows share the binding');

// The result: an object replaces this, undefined is this, anything else is a TypeError.
class G extends A { constructor() { super(); return { o: 1 }; } } check(new G().o === 1, 'object result');
class H extends A { constructor() { super(); return 1; } } throws(TypeError, function () { new H(); }, 'primitive result');
class I extends A { constructor() { super(); return undefined; } } check(new I() instanceof I, 'undefined result');

// The heritage: null, a non-constructor, and a prototype that is neither object nor null.
class N extends null { } check(Object.getPrototypeOf(N.prototype) === null && Object.getPrototypeOf(N) === Function.prototype, 'extends null');
throws(TypeError, function () { new N(); }, 'null parent has no constructor to call');
throws(TypeError, function () { class X extends 5 { } }, 'a number');
throws(TypeError, function () { class X extends (() => 1) { } }, 'an arrow');
function Bad() { } Bad.prototype = 3; throws(TypeError, function () { class X extends Bad { } }, 'a bad prototype');
function G2() { } G2.prototype = null; class Y extends G2 { } check(Object.getPrototypeOf(Y.prototype) === null, 'a null prototype is a null parent');
throws(ReferenceError, function () { class Z extends Z { } }, 'the inner name is in its dead zone in the heritage');

// A function as a parent, with new.target the derived class.
function P() { this.nt = new.target; } class Q extends P { } check(new Q().nt === Q, 'new.target is the derived class');

// super.x and super[x] (clause 13.3.7.1): looked up on the prototype of the home object, with this as the receiver.
class S1 { m() { return 'S1.m ' + this.tag; } get g() { return 'g' + this.tag; } set s(v) { this.stored = v; } static sm() { return 'sm'; } }
class S2 extends S1 {
  constructor() { super(); this.tag = 't'; }
  m() { return 'S2>' + super.m(); }
  k() { return super['m'](); }
  get g() { return 'S2' + super.g; }
  put() { super.s = 5; return this.stored; }
  arrow() { return (() => super.m())(); }
  static sm() { return 'S2>' + super.sm(); }
}
var s2 = new S2();
check(s2.m() === 'S2>S1.m t', 'super.m()'); check(s2.k() === 'S1.m t', 'super[key]()');
check(s2.g === 'S2gt', 'a super getter sees this'); check(s2.put() === 5, 'a super setter sees this');
check(s2.arrow() === 'S1.m t', 'super in an arrow'); check(S2.sm() === 'S2>sm', 'super in a static method');
class S3 extends S1 { constructor() { super(); this.tag = 'x'; super.plain = 3; } }
var s3 = new S3(); check(s3.plain === 3 && Object.getPrototypeOf(S3.prototype) === S1.prototype, 'super.x = v defines on this');
S1.prototype.n = 10;
class S4 extends S1 { constructor() { super(); super.n += 1; this.m = super.n++; } } var s4 = new S4(); check(s4.n === 11 && s4.m === 10 && S1.prototype.n === 10, 'compound super assignment reads the parent and writes this');
class S5 extends S1 { constructor() { super.x; super(); } } throws(ReferenceError, function () { new S5(); }, 'super.x before super()');
var base = { hi() { return 'base ' + this.v; } }; var derived = { __proto__: base, v: 1, hi() { return 'derived>' + super.hi(); } };
check(derived.hi() === 'derived>base 1', 'object literal methods have a home object');

// The errors of a derived constructor's result belong to the construct, after the body: no handler of the body sees them.
class R1 extends A { constructor() { super(); try { return 0; } catch (e) { return; } } }
throws(TypeError, function () { new R1(); }, 'a primitive result is not catchable by the body');
class R2 extends A { constructor() { try { return; } catch (e) { super(); } } }
throws(ReferenceError, function () { new R2(); }, 'an unbound this at the end is not catchable by the body');
class R3 extends A { constructor() { try { throw 1; } catch (e) { super(); } } } check(new R3() instanceof R3, 'super() in a catch clause');
// A super property write converts its key after the right-hand side is evaluated.
var order = ''; var key = { toString: function () { order += 'k'; return 'q'; } };
class W extends A { m() { super[key] = (order += 'v'); } } new W().m(); check(order === 'vk', 'ToPropertyKey of super[key] follows the right-hand side');

// `delete super.x` is a ReferenceError after `this` is read (clause 13.5.1.2); before super() the dead zone's is first.
var evalCount = 0;
class DS extends A { del() { delete super.x; } delc() { delete super[evalCount++]; } constructor() { try { delete super.x; } catch (e) { evalCount += e instanceof ReferenceError ? 10 : 100; } super(); } }
var ds = new DS(); check(evalCount === 10, 'delete super before super()');
throws(ReferenceError, function () { ds.del(); }, 'delete super.x');
throws(ReferenceError, function () { ds.delc(); }, 'delete super[k]'); check(evalCount === 11, 'the key of delete super[k] is evaluated');
