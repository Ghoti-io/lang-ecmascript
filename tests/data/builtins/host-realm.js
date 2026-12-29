// The host's $262.evalScript and $262.createRealm.
function check(c, m) { if (!c) { throw new Error(m); } }
check($262.evalScript("var viaScript = 40 + 2; viaScript") === 42, "evalScript's completion value");
check(viaScript === 42, "evalScript declares a global var");
$262.evalScript("let lexical = 7;");
check(lexical === 7, "evalScript declares a global let");
var threw = false;
try { $262.evalScript("let lexical = 8;"); } catch (e) { threw = e instanceof SyntaxError; }
check(threw, "a redeclared lexical binding is a SyntaxError");
threw = false;
try { $262.evalScript("var ;"); } catch (e) { threw = e instanceof SyntaxError; }
check(threw, "a script that does not parse is a SyntaxError");
var other = $262.createRealm();
check(other !== $262 && other.global !== this, "a new realm has its own global");
other.evalScript("var inOther = 1;");
check(other.global.inOther === 1 && typeof inOther === "undefined", "evalScript runs in its realm");
check(other.global.Object !== Object, "a new realm has its own intrinsics");
check(other.evalScript("Object.getPrototypeOf([])") === other.global.Array.prototype, "what evalScript makes is of its realm");
