// n: 20000
// A let at the top level, read.
let g = 3;
function run(N) { var s = 0; for (var i = 0; i < N; i++) { s = s + g; } return s; }
print('' + run(N));
