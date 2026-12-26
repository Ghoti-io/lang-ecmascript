// n: 20000
// A var at the top level, read.
var g = 3;
function run(N) { var s = 0; for (var i = 0; i < N; i++) { s = s + g; } return s; }
print('' + run(N));
