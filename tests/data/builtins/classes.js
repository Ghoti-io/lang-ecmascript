function check(c, m) { if (!c) { throw new Error(m); } }
class A { m() { return 1; } get g() { return 2; } set g(v) { this.v = v; } static s() { return 3; } ['c' + 'k']() { return 4; } }
var a = new A();
check(a.m() === 1 && a.g === 2 && A.s() === 3 && a.ck() === 4, 'members');
check(A.name === 'A' && typeof A === 'function' && A.length === 0, 'meta');
a.g = 9; check(a.v === 9, 'setter');
var e = 0; try { A(); } catch (x) { e = x instanceof TypeError; } check(e, 'call without new');
class B { constructor(x) { this.x = x; } }
check(new B(5).x === 5, 'ctor');
var C = class { }; var D = class Named { static n() { return Named; } };
check(C.name === 'C' && D.name === 'Named' && D.n() === D, 'names');
check(A.prototype.constructor === A, 'constructor');
// The inner name is in its dead zone while the class is made, and cannot be assigned.
var tdz = 0; try { class T { [T]() {} } } catch (x) { tdz = x instanceof ReferenceError; } check(tdz, 'inner name in its dead zone');
var asg = 0; class U { static f() { try { U = 1; } catch (x) { return x instanceof TypeError; } } } check(U.f(), 'inner name is immutable');
// A static member called `name` keeps its own value; a symbol key names the method.
class N { static name() { return 'own'; } } check(N.name() === 'own', 'static name member');
var sym = Symbol('s'); class S { [sym]() { return 7; } } check(new S()[sym]() === 7, 'symbol key');
// Members are not enumerable; the prototype is not writable.
var keys = ''; for (var k in new A()) { keys += k; } check(keys === '', 'methods are not enumerable');
var pd = Object.getOwnPropertyDescriptor(A, 'prototype'); check(!pd.writable && !pd.enumerable && !pd.configurable, 'prototype descriptor');
// A class in a block is block scoped; a constructor that returns an object gives that object; a primitive gives this.
{ class L { } } check(typeof L === 'undefined', 'block scope');
class R1 { constructor() { return { r: 1 }; } } class R2 { constructor() { this.t = 2; return 5; } }
check(new R1().r === 1 && new R2().t === 2, 'constructor results');
// Getters and setters of one name are one property.
class GS { get p() { return this._p + 1; } set p(v) { this._p = v; } } var gs = new GS(); gs.p = 4; check(gs.p === 5, 'accessor pair');
// The default constructor makes an object of the new target's prototype.
class E0 { } check(Object.getPrototypeOf(new E0()) === E0.prototype, 'default constructor');
// A class extending a built-in constructor (clause 13.3.7.1): super() constructs the built-in with the class as the
// new target, so the object is of the built-in's kind and inherits from the class's prototype.
class SubObject extends Object { m() { return 1; } } var so = new SubObject();
check(so.m() === 1 && Object.getPrototypeOf(so) === SubObject.prototype, 'extends Object');
class SubError extends Error {} var se = new SubError('boom');
check(se instanceof SubError && se instanceof Error && se.message === 'boom', 'extends Error');
class SubRange extends RangeError {} check(new SubRange('r') instanceof RangeError && new SubRange() instanceof SubRange, 'extends RangeError');
class SubArray extends Array {} var sa = new SubArray(1, 2);
check(sa instanceof SubArray && Array.isArray(sa) && sa.length === 2 && sa[1] === 2, 'extends Array');
class SubString extends String {} var ss = new SubString('ab'); check(ss instanceof SubString && ss.length === 2 && ss[0] === 'a', 'extends String');
class SubNumber extends Number {} check(new SubNumber(3) instanceof SubNumber && new SubNumber(3).valueOf() === 3, 'extends Number');
class SubBoolean extends Boolean {} check(new SubBoolean(true) instanceof SubBoolean && new SubBoolean(true).valueOf() === true, 'extends Boolean');
class SubFunction extends Function {} var sf = new SubFunction('return 7');
check(sf instanceof SubFunction && sf() === 7, 'extends Function');
class SubSymbol extends Symbol {} var st = 0; try { new SubSymbol(); } catch (x) { st = x instanceof TypeError; } check(st, 'extends Symbol cannot construct');
class SubPromise extends Promise {} var sp = new SubPromise(function (res) { res(1); });
check(sp instanceof SubPromise && sp instanceof Promise, 'extends Promise');
