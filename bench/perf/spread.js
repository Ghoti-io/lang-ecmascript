// n: 20000
// An element copied by spreading an array of a thousand.
var a = []; for (var k = 0; k < 1000; k++) a[k] = k;
function run(N) { var s = 0; for (var i = 0; i < N; i += 1000) { var b = [...a]; s = s + b.length; } return s; }
print('' + run(N));
