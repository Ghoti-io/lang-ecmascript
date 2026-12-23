// A species whose accessor is given another function is read again, after the engine has once found it as it was made. The
// accessor keeps its attributes, so only the function in it changes (clause 10.1.6.3).
function check(c, m) { if (!c) { throw new Error(m); } }
var reads = "";
class P extends Promise {}
class A extends Array {}
Promise.resolve(1).then();
[1, 2].slice(1);
Object.defineProperty(Promise, Symbol.species, { get: function () { reads += "p"; return P; } });
Object.defineProperty(Array, Symbol.species, { get: function () { reads += "a"; return A; } });
check(Promise.resolve(1).then() instanceof P && reads === "p", "Promise: " + reads);
check([1, 2].slice(1) instanceof A && reads === "pa", "Array: " + reads);
Object.defineProperty(Array, Symbol.species, { get: undefined });
check(!([1, 2].slice(1) instanceof A) && reads === "pa", "no getter: " + reads);
