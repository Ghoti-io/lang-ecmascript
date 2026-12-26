// n: 20000
// A let at the top level, written.
let g = 0;
function run(N) { var s = 0; for (var i = 0; i < N; i++) { g = i; } return g; }
print('' + run(N));
