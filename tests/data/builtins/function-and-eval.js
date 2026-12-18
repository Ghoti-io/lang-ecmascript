// The Function constructor and indirect eval (builtins.def).
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
var add = new Function("a", "b", "return a + b");
check(add(2, 3) === 5 && add.length === 2 && add.name === "anonymous", "a function from text");
check(add.toString() === "function anonymous(a,b\n) {\nreturn a + b\n}", "its source text");
check(Function("return this")() === this, "a function sees the global this");
check(Function("a, b", "c", "return a + b + c")(1, 2, 3) === 6, "parameters joined");
check(Function()() === undefined, "no arguments");
var threw = false;
try { Function("a b", ""); } catch (e) { threw = e instanceof SyntaxError; }
check(threw, "a bad parameter list is a SyntaxError");
threw = false;
try { Function("/*", "*/){"); } catch (e) { threw = e instanceof SyntaxError; }
check(threw, "pieces are read alone");
var indirect = eval;
check(indirect("1 + 2") === 3, "indirect eval completion value");
check(indirect(7) === 7, "a non-string is answered as it is");
indirect("var fromEval = 5;");
check(fromEval === 5 && delete this.fromEval, "an eval var is deletable");
indirect("function evalFn() { return 9; }");
check(evalFn() === 9, "an eval function declaration");
check(indirect("this") === this, "this in eval code");
threw = false;
try { indirect("var"); } catch (e) { threw = e instanceof SyntaxError; }
check(threw, "eval of bad text is a SyntaxError");
