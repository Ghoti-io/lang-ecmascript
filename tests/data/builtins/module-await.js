// flags: module async
// Top-level await in a module that asks for no other (clause 16.2.1.6.1): the body suspends and goes on through the
// job queue, with its bindings and its functions.
function check(a, b, what) {
  if (a !== b) throw new Error(what + ": " + String(a) + " is not " + String(b));
}
const order = [];
let n = 1;
Promise.resolve().then(() => order.push("job"));
order.push("before");
n += await 2;
order.push("after");
check(n, 3, "the value");
check(order.join(), "before,job,after", "order");
const read = () => n;
for await (const x of [1, 2]) n += x;
check(read(), 6, "for await");
class C { [await "key"]() { return 1; } }
check(new C().key(), 1, "an awaited computed key");
try { await Promise.reject(new TypeError("no")); n = 0; } catch (e) { check(e.name, "TypeError", "a rejection"); }
check(n, 6, "after the catch");
export default await 5;
print("Test262:AsyncTestComplete");
