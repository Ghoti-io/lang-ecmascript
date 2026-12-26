// n: 20000
// The length of an array read.
var a = [1, 2, 3];
function run(N) { var s = 0; for (var i = 0; i < N; i++) { s = s + a.length; } return s; }
print('' + run(N));
