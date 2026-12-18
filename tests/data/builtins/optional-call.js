// A parenthesized optional chain that ends in a member keeps its object as `this`; a short circuit leaves nothing to call.
const a = { b() { return this._b; }, _b: { c: 42 } };
if ((a?.b)().c !== 42 || (a?.b)?.().c !== 42 || a?.b().c !== 42 || a.b?.().c !== 42) { throw new Error("this through a chain"); }
var n = null, threw = false;
try { (n?.b)(); } catch (e) { threw = e instanceof TypeError; }
if (!threw) { throw new Error("(null?.b)() calls undefined"); }
if ((n?.b)?.() !== undefined) { throw new Error("(null?.b)?.() is undefined"); }
