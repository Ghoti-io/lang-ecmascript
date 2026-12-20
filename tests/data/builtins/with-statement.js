// flags: noStrict
// `with` (clause 14.11): names looked up at run time, the object first.
var o = { a: 1, b: 2 };
var a = 10, c = 30;
with (o) {
  a = a + b;
  c += 1;
}
if (o.a !== 3 || a !== 10 || c !== 31) throw new Error("with: assignment " + o.a + " " + a + " " + c);
with (o) { var d = 5; var b = 6; }
if (d !== 5 || o.b !== 6 || o.d !== undefined || b !== undefined) throw new Error("with: var");
var m = { v: 7, get: function () { return this.v; } };
with (m) { if (get() !== 7) throw new Error("with: this of a call"); if (typeof nothing !== "undefined") throw new Error("typeof"); }
var u = { x: 1 };
u[Symbol.unscopables] = { x: true };
var x = "outer";
with (u) { if (x !== "outer") throw new Error("with: unscopables"); }
var p = { q: 1 };
with (p) { if (delete q !== true) throw new Error("with: delete"); }
if ("q" in p) throw new Error("with: deleted");
var fns;
(function () { var y = 1; var w = { y: 2 }; with (w) { let z = 3; fns = function () { return [y, z, o.a, a]; }; } w.y = 4; })();
var got = fns();
if (got[0] !== 4 || got[1] !== 3 || got[2] !== 3 || got[3] !== 10) throw new Error("with: closure " + got[0] + got[1] + got[2] + got[3]);
var r = (function () { var k = "k"; with ({ k: "obj" }) { return k; } })();
if (r !== "obj") throw new Error("with: return");
for (var i = 0; i < 3; i++) { with ({ i2: i }) { if (i2 === 1) continue; if (i2 === 2) break; } }
if (i !== 2) throw new Error("with: break");
var t = { e: 1 };
try { with (t) { throw e + 1; } } catch (err) { if (err !== 2 || typeof e !== "undefined") throw new Error("with: throw"); }
with (t) { undeclaredInWith = 9; e++; e ||= 100; }
if (undeclaredInWith !== 9 || t.e !== 2) throw new Error("with: update");
var { length: len } = "ab";
with ("abc") { if (length !== 3 || len !== 2) throw new Error("with: ToObject"); }
var threw = false;
try { with (null) {} } catch (err) { threw = err instanceof TypeError; }
if (!threw) throw new Error("with: null");
