// The parameter scope (clause 10.2.11 FunctionDeclarationInstantiation): a parameter list that holds an expression
// leaves the body's vars, functions and lexical declarations in an environment of their own, made after the parameters
// are initialized; and the arguments object is made, or not, by the rules of steps 15 to 22. Sloppy-only forms are
// read through the Function constructor, so that the script is as valid in strict code.
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
function throwsRef(f, m) { try { f(); } catch (e) { check(e instanceof ReferenceError, m + ": the wrong error"); return; } check(false, m + ": no error"); }

// A closure made in the list sees the code around the function, not a var of the body of the same name.
var x = "outside";
var probeParams, probeBody;
(function (_ = probeParams = function () { return x; }) {
  var x = "inside";
  probeBody = function () { return x; };
}());
check(probeParams() === "outside", "a closure in the list reads the outer name");
check(probeBody() === "inside", "a closure in the body reads the body's var");

// An arrow's list and body are separated in the same way.
var probeA, probeB;
((_ = probeA = () => x) => { var x = "arrow inside"; probeB = () => x; })();
check(probeA() === "outside" && probeB() === "arrow inside", "an arrow with a default");

// A var of a parameter's name starts from the parameter's value, and then has a life of its own.
function startsFromParameter(a = 1, b = () => a) {
  var a;
  check(a === 1, "a var named like a parameter starts with its value");
  a = 2;
  return [a, b()];
}
var pair = startsFromParameter();
check(pair[0] === 2 && pair[1] === 1, "an assignment in the body does not reach the parameter: " + pair);
function noInitial(a = 3) { var a; var b; return [a, b]; }
check(noInitial()[0] === 3 && noInitial()[1] === undefined, "an ordinary var starts undefined");

// A function declaration of a parameter's name replaces the value in the body's environment only.
function overridden(a = 1, g = () => a) { function a() {} return [typeof a, g()]; }
var o = overridden();
check(o[0] === "function" && o[1] === 1, "a function declaration shadows the parameter in the body: " + o);

// A let in the body is in the body's environment, and a closure in the list does not see it.
var seen;
(function (f = () => typeof y) { let y = 1; seen = f(); })();
check(seen === "undefined", "a let of the body is not visible from the list");

// The order: parameters in turn, then the body's environment, then the body's functions.
var log = [];
function order(a = log.push("a"), b = (log.push("b"), a)) { log.push("body"); var c = log.push("c"); }
order();
check(log.join() === "a,b,body,c", "order of defaults and body: " + log.join());

// A parameter in its temporal dead zone is a ReferenceError, and a default is evaluated in the parameter scope.
throwsRef(function () { (function (a = b, b) {})(); }, "a default reads a later parameter");
check((function (a, b = a + 1) { var a = 10; return b; })(1) === 2, "a default reads the parameter, not the body's var");
check((function (a, b = () => a) { var a = 10; return b(); })(1) === 1, "a closure in the list reads the parameter");

// A body's block function is hoisted into the body's environment (Annex B.3.2.1), unless a parameter has the name.
var viaBlock = new Function("a = 1", "{ function g() { return 1; } } return typeof g;");
check(viaBlock() === "function", "a block function reaches the body's var");
var blockOverParam = new Function("g = 5, f = () => g", "{ function g() {} } return [g, f()];");
var bp = blockOverParam();
check(bp[0] === 5 && bp[1] === 5, "a block function does not replace a parameter's value");

// The arguments object: a default reads it, and the body's `var arguments`, `function arguments` or `let arguments`
// do not stop it being made when the list holds an expression (steps 15 to 22).
var args;
var f1 = new Function("x = args = arguments", "function arguments() {}");
f1.call(undefined);
check(typeof args === "object" && args.length === 0, "arguments is made though the body declares a function of the name");
var args2;
new Function("x = args2 = arguments", "let arguments;")();
check(typeof args2 === "object" && args2.length === 0, "arguments is made though the body has a let of the name");
var args3 = new Function("x = 1", "var arguments; return arguments;")(7, 8);
check(typeof args3 === "object" && args3.length === 2 && args3[0] === 7, "a var arguments of the body starts from the object");
var f4 = new Function("x = 1", "var arguments = 5; return arguments;");
check(f4() === 5, "an initialized var arguments takes its value");
// Without an expression a var arguments does not stop it either, a function or a lexical declaration does.
check(new Function("return typeof arguments; var arguments = 1;")(1, 2, 3) === "object", "a plain var arguments keeps the object");
check(new Function("var arguments; return arguments.length;")(1, 2, 3) === 3, "a var arguments without a value is the object");
check(new Function("function arguments() {} return typeof arguments;")() === "function", "a function declaration named arguments");
check(new Function("var arguments = 4; return arguments;")() === 4, "a var arguments with a value");
check(new Function("arguments", "return arguments;")(9) === 9, "a parameter named arguments");
check(new Function("{ a }", "return typeof arguments;")({ a: 1 }) === "object", "a pattern list without an expression");
check(new Function("{ a }", "var arguments; return arguments.length;")({ a: 1 }, 2) === 2, "a pattern list with a var arguments");
// The arguments object is unmapped when the list is not simple, and the parameter and the body's var are separate.
check((function (a = 0) { arguments[0] = 9; return a; })(1) === 1, "an unmapped arguments object");

// A for statement's closures: one made in the head sees the head's own binding, not the per-iteration copy.
var probeBefore, probeTest, probeIncr, probeBody2;
var run = true;
for (let lx = "outside", _ = probeBefore = function () { return lx; };
    run && (lx = "inside", probeTest = function () { return lx; });
    probeIncr = function () { return lx; })
  probeBody2 = function () { return lx; }, run = false;
check(probeBefore() === "outside", "from the initialization");
check(probeTest() === "inside", "from the test");
check(probeBody2() === "inside", "from the body");
check(probeIncr() === "inside", "from the increment");
