// n: 20000
// A call of a built-in with a fast path.
function run(N) { var s = 0; for (var i = 0; i < N; i++) { s = s + Math.abs(-i); } return s; }
print('' + run(N));
