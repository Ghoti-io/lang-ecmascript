// flags: async
// The order promise jobs run in around await, async returns, async generators, for await and yield* (clauses 27.2,
// 27.6 and 27.7). The expected order is the one Node 24.21.0 (the pinned reference) gives for this script,
// including the async-from-sync iterator closing its source when a value of it rejects (clause 27.1.5.4).
var log = [];
function mark(s) { log.push(s); }
var p = Promise.resolve();
var chain = p.then(() => mark("t1")).then(() => mark("t2")).then(() => mark("t3")).then(() => mark("t4")).then(() => mark("t5")).then(() => mark("t6")).then(() => mark("t7")).then(() => mark("t8")).then(() => mark("t9")).then(() => mark("t10")).then(() => mark("t11")).then(() => mark("t12"));
async function a() { mark("a0"); await 1; mark("a1"); await Promise.resolve(2); mark("a2"); await { then(r) { mark("then"); r(); } }; mark("a3"); }
async function b() { return Promise.resolve(1); }
async function c() { return 1; }
a(); b().then(() => mark("b")); c().then(() => mark("c"));
async function* g() { try { yield 1; yield Promise.resolve(2); return Promise.resolve(3); } finally { mark("gfin"); } }
var it = g();
it.next().then((r) => mark("g" + r.value)); it.next().then((r) => mark("g" + r.value)); it.next().then((r) => mark("g" + r.value + r.done)); it.next().then((r) => mark("g" + r.value + r.done));
var h = g();
h.return(Promise.resolve(7)).then((r) => mark("h" + r.value + r.done));
var k = g(); k.next(); k.return(8).then((r) => mark("k" + r.value + r.done));
async function f() { for await (const v of [1, Promise.resolve(2)]) { mark("f" + v); } mark("fend"); }
f();
var sync = { [Symbol.iterator]() { return { i: 0, next() { return { value: Promise.reject(9), done: false }; }, return() { mark("closed"); return {}; } }; } };
async function fr() { try { for await (const v of sync) { mark("never"); } } catch (e) { mark("fr" + e); } }
fr();
async function* dg() { var r = yield* g(); return r; }
async function d() { var x = dg(); for (;;) { var r = await x.next(); mark("d" + r.value); if (r.done) break; } }
d();
async function fb() { var x; try { for await (x of [1]) { break; } } finally { mark("broke"); } }
fb();
chain.then(() => 0).then(() => 0).then(() => 0).then(() => 0).then(() => 0).then(() => 0).then(() => 0).then(() => { print(log.join() === "a0,t1,a1,c,closed,t2,a2,g1,h7true,gfin,f1,fr9,t3,then,b,g2,gfin,k8true,d1,broke,t4,a3,g3true,gundefinedtrue,f2,t5,t6,fend,d2,t7,gfin,t8,t9,t10,d3,t11,t12" ? "Test262:AsyncTestComplete" : "Test262:AsyncTestFailure:" + log.join()); });
