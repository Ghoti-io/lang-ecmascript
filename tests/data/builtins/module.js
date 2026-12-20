// flags: module
// A Module that asks for no other (clause 16.2): strict, `this` undefined, its bindings in an environment of its own,
// its functions made before anything runs, and `export default` of each form.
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
check(this, undefined, "this");
check((() => this)(), undefined, "this in an arrow");
check(typeof early, "function", "functions are instantiated first");
check(hoisted(), 1, "exported functions too");
check(later, undefined, "var");
throws(() => lexical, ReferenceError, "let dead zone");
throws(() => Exported, ReferenceError, "class dead zone");
var later = 1;
let lexical = 2;
function early() {}
export function hoisted() { return 1; }
export class Exported {}
export const k = 3, [a, { b: [c] = [4] }, ...rest] = [5, {}, 6, 7];
export var v = 8;
export { lexical as renamed, early as "a string name" };
check(k + a + c + rest.length + v, 22, "exported bindings");
throws(() => { k = 0; }, TypeError, "const");
check(globalThis.later, undefined, "a module var is no global property");
check("early" in globalThis, false, "nor a function");
check((function () { return this; })(), undefined, "strict");
check(eval("this"), undefined, "eval sees the module's this");
check(eval("later + lexical"), 3, "eval sees the module's bindings");
eval("var mine = 1");
check(typeof mine, "undefined", "a module's eval is strict");
check((0, eval)("typeof later"), "undefined", "indirect eval is the global's");
check(Function("return typeof lexical")(), "undefined", "a dynamic function too");
export default class {}
