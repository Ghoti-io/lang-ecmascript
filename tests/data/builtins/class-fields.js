// Class fields, private names and static blocks (clause 15.7.14): public and private fields and methods, accessors,
// static members, brand checks, and the order of every step.
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
function throws(E, f, m) { try { f(); } catch (e) { check(e instanceof E, m + ": the wrong error"); return; } check(false, m + ": no error"); }

// Public fields: defined in order on the instance, with this and an earlier field visible.
class P { a = 1; b = this.a + 1; ['c' + 'd'] = 3; 'e' = 4; 5 = 5; }
var p = new P();
check(p.a === 1 && p.b === 2 && p.cd === 3 && p.e === 4 && p[5] === 5, 'public fields');
check(Object.getOwnPropertyDescriptor(p, 'a').enumerable && Object.getOwnPropertyDescriptor(p, 'a').writable &&
      Object.getOwnPropertyDescriptor(p, 'a').configurable, 'a field is an ordinary data property');
class NoInit { x; } check('x' in new NoInit() && new NoInit().x === undefined, 'a field with no initializer');

// Functions take the field's name.
class Names { f = function () {}; g = () => 1; h = class {}; ['i' + 1] = function () {}; #j = function () {}; getJ() { return this.#j; } }
var n = new Names();
check(n.f.name === 'f' && n.g.name === 'g' && n.h.name === 'h' && n.i1.name === 'i1', 'anonymous function names');
check(n.getJ().name === '#j', 'a private field names its function');

// Each instance gets its own initializer evaluation.
var counter = 0; class Count { v = ++counter; } new Count(); check(new Count().v === 2, 'evaluated per instance');

// Derived: fields are added after super() returns, and this is not available before.
class Base { constructor() { this.log = ['base']; } }
class Der extends Base { f = this.log.push('field'); constructor() { super(); this.log.push('after'); } }
check(new Der().log.join() === 'base,field,after', 'fields follow super()');
class Der2 extends Base { f = 1; } check(new Der2().f === 1, 'default derived constructor adds fields');
class Der3 extends Base { constructor() { var s = () => super(); s(); this.log.push('x'); } f = 1; } check(new Der3().f === 1, 'an arrow calls super');

// Private fields: identity per class evaluation, brand check, wrong-class TypeError.
class Q { #x = 1; #y; static #s = 7; getX() { return this.#x; } setX(v) { this.#x = v; return this; } static has(o) { return #x in o; }
  static getS() { return Q.#s; } getY() { return this.#y; } inc() { return ++this.#x; } add() { this.#x += 5; return this.#x; } opt(o) { return o?.#x; } }
var q = new Q();
check(q.getX() === 1 && q.setX(4).getX() === 4 && q.getY() === undefined, 'private field get and set');
check(q.inc() === 5 && q.add() === 10, 'private update and compound assignment');
check(Q.has(q) && !Q.has({}) && Q.getS() === 7, 'brand check and static private field');
check(q.opt(null) === undefined && q.opt(q) === 10, 'optional private access');
throws(TypeError, function () { q.getX.call({}); }, 'wrong object');
throws(TypeError, function () { Q.has(1); }, 'brand check of a primitive');
function makeClass() { return class { #p = 1; static get(o) { return o.#p; } }; }
var C1 = makeClass(), C2 = makeClass();
check(C1.get(new C1()) === 1, 'same class'); throws(TypeError, function () { C1.get(new C2()); }, 'another evaluation of the same class');
check(Object.getOwnPropertyNames === undefined || Object.getOwnPropertyNames(q).length === 0, 'a private name is not a property');

// Private methods and accessors.
class M { #m() { return 'm' + this.v; } get #a() { return this.v * 2; } set #a(x) { this.v = x; } static #sm() { return 'sm'; } static get #sa() { return 's'; }
  v = 3; run() { this.#a = 5; return this.#m() + this.#a; } static srun() { return M.#sm() + M.#sa; } has() { return #m in this; } name() { return this.#m.name; } }
var m = new M();
check(m.run() === 'm510', 'private method and accessor'); check(M.srun() === 'sms', 'static private'); check(m.has() && m.name() === '#m', 'method name');
class Ro { #m() {} set() { this.#m = 1; } get #g() { return 1; } setg() { this.#g = 1; } set #s(v) {} getS() { return this.#s; } }
throws(TypeError, function () { new Ro().set(); }, 'assigning a private method');
throws(TypeError, function () { new Ro().setg(); }, 'a getter-only accessor');
throws(TypeError, function () { new Ro().getS(); }, 'a setter-only accessor');

// A private method is on the instance before any field initializer runs.
class Order { a = this.#m(); #m() { return 'ok'; } } check(new Order().a === 'ok', 'methods before fields');

// Static fields and blocks run in order, once, with this = the class.
var order = [];
class S { static a = (order.push('a'), 1); static { order.push('block'); this.b = this.a + 1; } static c = (order.push('c'), this.b + 1); }
check(order.join() === 'a,block,c' && S.a === 1 && S.b === 2 && S.c === 3, 'static order'); 
class SB { static x = 1; static { var local = 5; SB.y = local + SB.x; } } check(SB.y === 6, 'a static block has its own scope');
class Name { static n = Name.name; static m = () => Name; } check(Name.n === 'Name' && Name.m() === Name, 'the inner name is bound for static initializers');
throws(ReferenceError, function () { class T { static x = T2; } var T2; class T3 { static [T3] = 1; } }, 'the class is in its dead zone in a computed key');

// The initializer sees super and new.target as it should.
class SP { get w() { return 1; } } class SQ extends SP { f = super.w + 1; static g = super.constructor === Function.prototype.constructor; }
check(new SQ().f === 2, 'super in a field initializer');
class NT { f = new.target; } check(new NT().f === undefined, 'new.target is undefined in an initializer');

// Computed keys are evaluated once, in order, at class definition.
var ks = []; class K { [(ks.push(1), 'a')] = ks.push('init'); static [(ks.push(2), 'b')] = 0; [(ks.push(3), 'c')]() {} }
check(ks.join() === '1,2,3', 'keys at definition'); new K(); check(ks.join() === '1,2,3,init', 'initializers at construction');

// A field defined on an object that super() returned.
class Ret { constructor() { return {}; } } class RetD extends Ret { #p = 1; static has(o) { return #p in o; } }
check(RetD.has(new RetD()), 'a field on the object super returned');
class Twice { constructor(o) { return o; } } class TwiceD extends Twice { #p = 1; }
var shared = {}; new TwiceD(shared); throws(TypeError, function () { new TwiceD(shared); }, 'a private field added twice');

// An explicit base constructor sees its fields and private methods already added, before its parameter defaults run.
var seen = [];
class EB { f = 1; #m() { return 2; } constructor(a = (seen.push(this.f, this.#m()), 0)) { seen.push(a); } }
new EB(); check(seen.join() === '1,2,0', 'fields before the body and the defaults of an explicit base constructor');
