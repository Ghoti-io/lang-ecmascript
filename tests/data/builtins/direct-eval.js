// flags: noStrict
// Direct eval (clauses 13.3.6.1, 19.2.1.1 and 19.2.1.3): the code of a string in the environment, `this` and
// function of the call, and the declarations it makes there.
function check(a, b, what) {
  if (a !== b) throw new Error(what + ": " + String(a) + " is not " + String(b));
}
function throws(f, ctor, what) {
  try { f(); } catch (e) {
    if (e instanceof ctor) return;
    throw new Error(what + ": threw " + e);
  }
  throw new Error(what + ": did not throw");
}

// The value, the caller's locals, and what is not a String.
var g = 1;
(function () {
  var l = 2;
  check(eval("g + l"), 3, "reads");
  eval("l = 5");
  check(l, 5, "writes");
  check(eval(7), 7, "a number");
  var o = {};
  check(eval(o), o, "an object");
  check(eval(), undefined, "no argument");
  check(eval("8", "9"), 8, "the first argument");
  var side = 0;
  check(eval("1", side = 1), 1, "arguments are evaluated");
  check(side, 1, "arguments are evaluated");
  check(eval(...["l"]), 5, "a spread");
  check(eval(...[]), undefined, "an empty spread");
  check(eval(...["2 + 2", "x"]), 4, "a spread's first");
})();

// A var of sloppy eval code is the caller's, deletable; its lexical declarations are its own.
(function () {
  check(typeof v, "undefined", "before");
  eval("var v = 1; function h() { return v; } let lex = 2; const k = 3; class C {}");
  check(v, 1, "var");
  check(h(), 1, "function");
  check(typeof lex, "undefined", "let stays");
  check(typeof k, "undefined", "const stays");
  check(typeof C, "undefined", "class stays");
  check(delete v, true, "deletable");
  check(typeof v, "undefined", "deleted");
})();
eval("var gv = 4; function gf() { return 5; }");
check(gv, 4, "global var");
check(gf(), 5, "global function");
check(Object.getOwnPropertyDescriptor(this, "gv").configurable, true, "global var configurable");
check(delete gv, true, "global var deleted");
check("gv" in this, false, "global var gone");

// What the eval adds shadows names of the code around.
var shadowed = "global";
(function () {
  function read() { return shadowed; }
  var reads = [read()];
  eval("var shadowed = 'local'");
  reads.push(shadowed, read(), (() => shadowed)());
  check(reads.join(), "global,local,local,local", "shadowing");
  delete shadowed;
  check(shadowed, "global", "unshadowed");
})();
check(shadowed, "global", "the global is untouched");
(function () {
  var outer = "o";
  (function () {
    { eval("var outer = 'i'"); }
    check(outer, "i", "through a block");
  })();
  check(outer, "o", "the function around is untouched");
})();

// A closure eval code makes sees the eval's lexicals and the caller's bindings.
(function () {
  var base = 10;
  var f = eval("let add = 1; (function () { return base + add++; })");
  base = 20;
  check(f(), 21, "closure");
  check(f(), 22, "closure again");
  var a = eval("(x) => x + base");
  check(a(1), 21, "arrow");
})();

// Conflicts with lexical declarations between the eval and the variable environment.
(function () {
  let x = 1;
  throws(() => eval("var x"), SyntaxError, "arrow sees the function's let");
});
throws(function () { let x; eval("var x"); }, SyntaxError, "let in the function");
throws(function () { { let x; { eval("var x"); } } }, SyntaxError, "let in a block");
throws(function () { { let x; eval("function x() {}"); } }, SyntaxError, "function over a let");
(function () { { let x; } eval("var x = 1"); check(x, 1, "a sibling block's let is no conflict"); })();
(function () {
  try { throw 1; } catch (err) { eval("var err = 2"); check(err, 2, "catch parameter assigned"); }
  check(err, undefined, "the var is the function's");
})();
throws(function () { eval("let y; var y"); }, SyntaxError, "early error");
let gl = 1;
throws(function () { (0, eval)("var gl"); }, SyntaxError, "indirect over a global let");
(function () { eval("var gl = 2"); check(gl, 2, "a function's own var over a global let"); })();
check(gl, 1, "the global let");

// A direct eval is the callee being %eval%, whatever the name is bound to.
(function () {
  var l = "local";
  var real = eval;
  (function (eval) { check(eval("l"), "local", "a parameter holding %eval%"); })(real);
  (function (eval) { check(eval("l"), "not eval: l", "another function named eval"); })((s) => "not eval: " + s);
  check((eval)("l"), "local", "parenthesized");
  throws(function () { var only = 1; (0, eval)("only"); }, ReferenceError, "indirect does not see locals");
  throws(function () { var only = 1; eval?.("only"); }, ReferenceError, "an optional call is indirect");
  with ({ eval: function (s) { return this.tag + s; }, tag: "with: " }) { check(eval("z"), "with: z", "this of a with"); }
})();

// this, new.target, super and strictness come from the caller.
var sloppyThis = (function () { return eval("this"); })();
check(sloppyThis, this, "sloppy this");
check((function () { "use strict"; return eval("this"); })(), undefined, "strict this");
var obj = { v: 1, m: function () { return eval("this.v + eval('this.v')"); } };
check(obj.m(), 2, "method this");
function NT() { this.nt = eval("new.target"); }
check(new NT().nt, NT, "new.target");
check((function () { return eval("new.target"); })(), undefined, "new.target of a call");
throws(function () { (0, eval)("new.target"); }, SyntaxError, "indirect has no new.target");
var base = { who: function () { return "base"; } };
var derived = { __proto__: base, who() { return eval("super.who() + (() => eval('super.who()'))()"); } };
check(derived.who(), "basebase", "super property");
throws(function () { eval("super.x"); }, SyntaxError, "super outside a method");
throws(function () { eval("'use strict'; var strictVar = 1;"); strictVar; }, ReferenceError, "strict eval keeps its vars");
(function () {
  eval("'use strict'; var sv = 1; function sf() {}");
  check(typeof sv, "undefined", "a strict eval's var");
  check(typeof sf, "undefined", "a strict eval's function");
})();
(function () {
  "use strict";
  var a = 1;
  eval("a = 2");
  check(a, 2, "strict writes the caller's");
  check(eval("(function () { return this; })()"), undefined, "strictness is inherited");
  throws(function () { eval("with ({}) {}"); }, SyntaxError, "no with in strict eval");
})();

// The function's own `arguments`, its name, and its parameters.
(function () { check(eval("arguments.length"), 2, "arguments"); })(1, 2);
(function (p) { eval("arguments[0] = 9"); check(p, 9, "mapped"); })(1);
(function () { eval("var arguments = 3"); check(arguments, 3, "var arguments"); })(1);
(() => { check(eval("typeof arguments"), "undefined", "an arrow has none"); })();
var named = function self() { eval("var self = 1"); return self; };
check(named(), 1, "a var over the function's own name");
var named2 = function self2() { eval(""); return self2; };
check(named2(), named2, "the function's own name");
var named3 = function self3() { self3 = 1; eval(""); return typeof self3; };
check(named3(), "function", "the name is immutable");
var named4 = function self4() { return eval("self4 = 1; typeof self4"); };
check(named4(), "function", "the name is immutable from eval");

// A parameter list with expressions: an eval in it declares outside the parameters; the body's are its own.
var px = "outer";
(function (p = eval("var px = 'inner'"), q = () => px) { check(q(), "inner", "param eval var"); })();
check(px, "outer", "param eval did not reach the global");
(function (p = 1, q = () => p) {
  eval("var p = 2");
  check(p, 2, "body var over a parameter");
  check(q(), 1, "the closure of the list sees the parameter");
})();
throws(function () { (function (a = eval("var a")) {})(); }, SyntaxError, "var of a parameter's name in the list");
throws(function () { (function (a, b = eval("var a")) {})(1); }, SyntaxError, "var of an earlier parameter");
(function (a = 1) { eval("var z = a + 1"); check(z, 2, "body eval"); })();
check(((p = eval("var zz = 'z'")) => zz)(), "z", "arrow param eval");
check(((p = 1) => [eval("var p = 2"), p][1])(), 2, "concise body eval over a parameter");
check((([a]) => (eval("var a"), a))([7]), 7, "a pattern without expressions shares the environment");
var outerName = "o";
(function (p = 0) { eval("var outerName = 'i'"); check(outerName, "i", "shadow with expressions"); })();
check(outerName, "o", "not the global");

// Eval inside eval.
(function () {
  var n = 0;
  eval("var m = 1; eval('var mm = 2; n = m + mm')");
  check(n, 3, "nested");
  check(mm, 2, "nested var is the function's");
  throws(function () { eval("let w; eval('var w')"); }, SyntaxError, "nested over an eval's let");
})();

// Loops and generators around.
(function () {
  var fs = [];
  for (let i = 0; i < 3; i++) { fs.push(eval("() => i")); }
  check("" + fs[0]() + fs[1]() + fs[2](), "012", "per iteration");
})();
(function () {
  function* gen() { var a = 1; const b = yield eval("a + 1"); yield eval("b + a"); }
  var it = gen();
  check(it.next().value, 2, "generator");
  check(it.next(10).value, 11, "generator after a resume");
})();

// Private names.
class Priv {
  #x = 4;
  static #s = 5;
  read() { return eval("this.#x + Priv.#s"); }
  write(v) { eval("this.#x = v"); return this.#x; }
  has() { return eval("#x in this"); }
  later() { return eval("() => this.#x")(); }
  nested() { return eval("eval('this.#x')"); }
  inner() { return (() => eval("(function (o) { return o.#x; })"))()(this); }
}
check(new Priv().read(), 9, "private read");
check(new Priv().write(8), 8, "private write");
check(new Priv().has(), true, "private in");
check(new Priv().later(), 4, "private in an arrow of the eval");
check(new Priv().nested(), 4, "private nested");
check(new Priv().inner(), 4, "private in a function of the eval");
throws(function () { new (class { m() { eval("this.#nope"); } })().m(); }, SyntaxError, "an unknown private name");

// super() and field initializers.
class Base { constructor(v) { this.v = v; } who() { return "B"; } }
class D1 extends Base { field = this.v + 1; constructor() { eval("super(1)"); check(eval("this.v"), 1, "this after"); } }
check(new D1().field, 2, "super() in eval runs the fields");
class D2 extends Base { constructor() { var f = () => eval("super(2); this"); var t = f(); check(t, this, "arrow eval"); } }
check(new D2().v, 2, "super() in an arrow's eval");
class D3 extends Base { constructor() { eval("(() => super(3))()"); this.w = eval("super.who()"); } }
check(new D3().w, "B", "super() in an arrow of the eval");
throws(function () { new (class extends Base { constructor() { eval("this"); super(0); } })(); }, ReferenceError, "this before super");
throws(function () { new (class extends Base { constructor() { eval("super(1)"); eval("super(2)"); } })(); }, ReferenceError, "super twice");
throws(function () { new (class extends Base { constructor() { eval(""); } })(); }, ReferenceError, "no super");
class F1 { a = eval("new.target"); b = eval("this"); c = eval("typeof super.toString"); }
var f1 = new F1();
check(f1.a, undefined, "new.target in a field");
check(f1.b, f1, "this in a field");
check(f1.c, "function", "super in a field");
throws(function () { new (class { a = eval("arguments"); })(); }, SyntaxError, "arguments in a field");
throws(function () { new (class { a = (() => eval("arguments"))(); })(); }, SyntaxError, "arguments in a field's arrow");
throws(function () { new (class { a = eval("super()"); })(); }, SyntaxError, "super() in a field");
var fromStatic;
(function () { class S { static { fromStatic = (() => eval("this"))(); check(fromStatic, S, "static block this"); } } })();

// Template objects: each eval call is its own evaluation.
(function () {
  function tag(s) { return s; }
  var a = eval("tag`x`"), b = eval("tag`x`");
  check(a === b, false, "a template object per evaluation");
})();

// with around and in eval.
(function () {
  var o = { p: 1 };
  with (o) { eval("p = 2; var q = p"); }
  check(o.p, 2, "eval in with");
  check(q, 2, "var from eval in with");
  eval("with (o) { var r = p }");
  check(r, 2, "with in eval");
})();

// Annex B: a block function of eval code is copied to the variable environment when its block runs (B.3.3.3).
(function () {
  var seen = [];
  eval("seen.push(typeof bf); { function bf() {} } seen.push(typeof bf);");
  check(seen.join(), "undefined,function", "annex B in a function");
  check(typeof bf, "function", "and stays");
  check(delete bf, true, "deletable");
})();
(function () {
  let cb = 1;
  eval("{ function cb() {} }");
  check(cb, 1, "no copy over a lexical");
})();
(function () {
  eval("{ let lb = 1; { function lb() {} } } var probe = typeof lb;");
  check(probe, "undefined", "no copy past the eval's let");
})();
(function () {
  try { throw null; } catch (cc) { eval("{ function cc() {} }"); check(cc, null, "catch keeps its own"); }
  check(typeof cc, "function", "the copy passes a catch parameter");
})();
eval("{ function gbf() { return 1; } }");
check(gbf(), 1, "global annex B");
check(Object.getOwnPropertyDescriptor(this, "gbf").configurable, true, "global annex B configurable");
(0, eval)("{ function ibf() {} }");
check(typeof ibf, "function", "indirect annex B");

// Indirect eval has the same declarations, in the global environment.
(0, eval)("let il = 1; var iv = 2; (function () { if (il + iv !== 3) throw new Error('indirect lexical'); })();");
check(typeof il, "undefined", "indirect let stays");
check(iv, 2, "indirect var");
(0, eval)("'use strict'; var isv = 1");
check(typeof isv, "undefined", "strict indirect var stays");

// The global object refuses a declaration.
Object.defineProperty(this, "frozenName", { value: 1, configurable: false, writable: false });
throws(function () { (0, eval)("function frozenName() {}"); }, TypeError, "cannot declare a global function");

// Compound assignment and increments through eval's vars; delete of a caller's var is refused.
(function () {
  var kept = 1;
  check(eval("delete kept"), false, "a declared var");
  eval("var cv = 1; cv += 2; cv++");
  check(cv, 4, "compound");
})();

// A tail call: a call of %eval% is none, another callee named eval is.
(function () {
  "use strict";
  function viaEval(n) { return eval("n + 1"); }
  check(viaEval(1), 2, "return eval");
})();
(function () {
  var eval = function (n) { "use strict"; return n === 0 ? "done" : eval(n - 1); };
  check(eval(2000), "done", "a tail call of a callee named eval");
})();

// The completion value through try (clause 14.15.3): a catch starts afresh, and a finalizer left by a jump gives its own.
check(eval("99; do { -99; try { 39 } catch (e) { -1 } finally { 42; break; -2 }; } while (false);"), 42, "finally value");
check(eval("99; do { -99; try { 39 } catch (e) { -1 } finally { break; -2 }; } while (false);"), undefined, "finally break");
check(eval("99; do { -99; try { 39; throw 1 } catch (e) { break } } while (false);"), undefined, "catch break");
check(eval("99; try { 39; throw 1 } catch (e) { }"), undefined, "empty catch");

// Lexical declarations of eval code are in their dead zone until evaluated (clause 19.2.1.3).
throws(function () { eval("typeof x; let x;"); }, ReferenceError, "let dead zone");
throws(function () { eval("x; const x = 1;"); }, ReferenceError, "const dead zone");
throws(function () { eval("x; class x {}"); }, ReferenceError, "class dead zone");
throws(function () { eval("x = 1; let x;"); }, ReferenceError, "assignment in the dead zone");
throws(function () { (0, eval)("typeof x; let x;"); }, ReferenceError, "indirect dead zone");
