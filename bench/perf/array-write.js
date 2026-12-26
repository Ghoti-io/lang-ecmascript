// n: 20000
// An element of an array written.
var a = []; for (var k = 0; k < 1024; k++) a[k] = k;
function run(N) {  for (var i = 0; i < N; i++) { a[i & 1023] = i; } return a[5]; }
print('' + run(N));
