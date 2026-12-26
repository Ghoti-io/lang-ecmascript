// n: 20000
// An element taken by for-of from an array of a thousand.
var a = []; for (var k = 0; k < 1000; k++) a[k] = k;
function run(N) { var s = 0; for (var i = 0; i < N; i += 1000) { for (var v of a) { s = s + v; } } return s; }
print('' + run(N));
