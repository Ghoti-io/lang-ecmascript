// flags: async
// Await, async functions, async generators, for await and the queue's order (clauses 27.6 and 27.7).
// check-builtin-scripts runs it paused at every poll as well.
var log = [];
function fail(m) { log.push("FAIL " + m); }
async function a(x) { log.push("a-start"); var v = await x; log.push("a-got " + v); return v + 1; }
var p = a(1);
log.push("after");
Promise.resolve().then(() => log.push("t1")).then(() => log.push("t2")).then(() => log.push("t3"));
async function b() { try { await Promise.reject(new Error("no")); } catch (e) { return "caught " + e.message; } finally { log.push("b-fin"); } }
async function c() { throw new Error("c"); }
async function d(y = missing) { }
const e = async (x) => x * 2;
const f = async x => { await null; return await e(x); };
async function h() { return Promise.resolve(8); }
var thenable = { then(r) { log.push("thenable"); r(5); } };
async function i() { return (await thenable) + 1; }
class K { constructor() { this.k = 3; } async m() { await 0; return this.k; } static async s() { return super.toString !== undefined; } }
var AF = Object.getPrototypeOf(a);
if (AF[Symbol.toStringTag] !== "AsyncFunction" || a.prototype !== undefined) { fail("proto"); }
try { new a(); fail("new"); } catch (z) { if (!(z instanceof TypeError)) fail("new type"); }
async function* g() { log.push("g-start"); var r = yield 1; log.push("g-got " + r); yield Promise.resolve(2); try { yield* [3, Promise.resolve(4)]; } finally { log.push("g-fin"); } return 5; }
var it = g();
var results = [];
it.next("x").then(r => results.push(r.value + ":" + r.done));
it.next("R").then(r => results.push(r.value + ":" + r.done));
it.next().then(r => results.push(r.value + ":" + r.done));
it.next().then(r => results.push(r.value + ":" + r.done));
it.next().then(r => results.push(r.value + ":" + r.done));
it.next().then(r => results.push(r.value + ":" + r.done));
async function loop() { var s = []; for await (var v of [1, Promise.resolve(2), 3]) { s.push(v); } for await (var w of g()) { s.push(w); if (w === 3) break; } return s.join(); }
async function* dg() { var r = yield* g(); return r; }
async function deleg() { var s = []; var x = dg(); for (;;) { var r = await x.next("n"); s.push(r.value); if (r.done) break; } return s.join(); }
async function ret() { var x = g(); await x.next(); var r = await x.return(Promise.resolve(77)); var r2 = await x.next(); var y = g(); var r3 = await y.return(6); var z = g(); try { await z.throw(new Error("zz")); } catch (er) { var m = er.message; } var w = dg(); await w.next(); var r4 = await w.return(12); return [r.value, r.done, r2.done, r3.value, r3.done, m, r4.value, r4.done].join(); }
var out = {};
async function main() {
  out.a = await p;
  out.b = await b();
  try { await c(); } catch (z) { out.c = z.message; }
  try { await d(); } catch (z) { out.d = z.constructor.name; }
  out.f = await f(21);
  out.h = await h();
  out.i = await i();
  out.m = await new K().m();
  out.s = await K.s();
  out.loop = await loop();
  out.deleg = await deleg();
  out.ret = await ret();
}
main().then(() => {
  var want = { a: 2, b: "caught no", c: "c", d: "ReferenceError", f: 42, h: 8, i: 6, m: 3, s: true, loop: "1,2,3,1,2,3", deleg: "1,2,3,4,5", ret: "77,true,true,6,true,zz,12,true" };
  for (var k in want) { if (out[k] !== want[k]) fail(k + " = " + String(out[k])); }
  if (results.join() !== "1:false,2:false,3:false,4:false,5:true,undefined:true") fail("results " + results.join());
  var bad = []; for (var q of log) { if (q[0] === "F" && q[1] === "A") bad.push(q); }
  if (bad.length) { throw new Error(bad[0] + " " + bad.length); }
}).then(() => { print("Test262:AsyncTestComplete"); }, (z) => { print("Test262:AsyncTestFailure:" + z.message); });
