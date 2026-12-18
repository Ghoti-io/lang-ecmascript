// flags: async
// Promise and the job queue (builtins.def): the script ends, and then the queue drains in order. The verdict is what the
// last job prints, as test262's doneprintHandle does.
function $DONE(e) { print(e ? "Test262:AsyncTestFailure:" + e : "Test262:AsyncTestComplete"); }
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
var log = [];
var p = new Promise(function (resolve, reject) { resolve(1); });
check(p instanceof Promise && Object.getPrototypeOf(p) === Promise.prototype, "a promise object");
p.then(function (v) { log.push("a" + v); return v + 1; }).then(function (v) { log.push("b" + v); });
Promise.resolve(10).then(function (v) { log.push("c" + v); });
Promise.reject(7).then(undefined, function (e) { log.push("d" + e); });
Promise.reject(8).catch(function (e) { log.push("e" + e); });
new Promise(function () { throw 5; }).catch(function (e) { log.push("f" + e); });
var thenable = { then: function (res) { log.push("t"); res(3); } };
Promise.resolve(thenable).then(function (v) { log.push("g" + v); });
check(log.length === 0, "no reaction runs before the script ends");
var threw = false;
try { Promise(function () {}); } catch (e) { threw = e instanceof TypeError; }
check(threw, "Promise without new");
threw = false;
try { new Promise(1); } catch (e) { threw = e instanceof TypeError; }
check(threw, "a non-callable executor");
var same = Promise.resolve(p);
check(same === p, "Promise.resolve of a promise");
var self;
self = new Promise(function (res) { setTimeoutLike = res; });
var setTimeoutLike;
setTimeoutLike(self);
self.then(undefined, function (e) { log.push("self" + (e instanceof TypeError)); });
var rejectLater, fulfillLater;
var pending = new Promise(function (res, rej) { fulfillLater = res; rejectLater = rej; });
pending.then(function (v) { log.push('pf' + v); }, function (e) { log.push('pr' + e); });
pending.catch(function (e) { log.push('pc' + e); });
rejectLater(9);
fulfillLater(10); // the first settlement wins
// What the drain did is read by a job queued last.
Promise.resolve().then(function () {}).then(function () {}).then(function () {}).then(function () {
  var want = "a1,c10,d7,e8,f5,t,selftrue,pr9,pc9,b2,g3";
  check(log.join() === want, "order of jobs: " + log.join());
}).then($DONE, $DONE);
