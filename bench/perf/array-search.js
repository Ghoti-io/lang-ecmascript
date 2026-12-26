// n: 20000
// indexOf over an array of a hundred, an operation being one element compared.
var a = []; for (var k = 0; k < 100; k++) a[k] = k;
function run(N) { var s = 0; for (var i = 0; i < N; i += 100) { s = s + a.indexOf(99); } return s; }
print('' + run(N));
