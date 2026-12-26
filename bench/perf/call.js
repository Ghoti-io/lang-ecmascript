// n: 20000
// A call of a script function with two arguments.
function f(x, y) { return x + y; }
function run(N) { var s = 0; for (var i = 0; i < N; i++) { s = f(s, 1); } return s; }
print('' + run(N));
