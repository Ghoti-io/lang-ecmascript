// n: 20000
// A var at the top level, written.
var g = 0;
function run(N) { var s = 0; for (var i = 0; i < N; i++) { g = i; } return g; }
print('' + run(N));
