// n: 20000
// An element of an array read.
var a = []; for (var k = 0; k < 1024; k++) a[k] = k;
function run(N) { var s = 0; for (var i = 0; i < N; i++) { s = s + a[i & 1023]; } return s; }
print('' + run(N));
