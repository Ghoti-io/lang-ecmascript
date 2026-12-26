// n: 20000
// Two named properties written.
var o = {a: 1, b: 2};
function run(N) { var s = 0; for (var i = 0; i < N; i++) { o.a = i; o.b = i; } return o.b; }
print('' + run(N));
