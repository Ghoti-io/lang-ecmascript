// n: 20000
// Two named properties read.
var o = {a: 1, b: 2, c: 3, d: 4};
function run(N) { var s = 0; for (var i = 0; i < N; i++) { s = s + o.a + o.d; } return s; }
print('' + run(N));
