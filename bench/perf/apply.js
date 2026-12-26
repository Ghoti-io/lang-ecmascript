// n: 20000
// An argument passed to a built-in by apply, a hundred at a time.
var a = []; for (var k = 0; k < 100; k++) a[k] = 65;
function run(N) { var s = 0; for (var i = 0; i < N; i += 100) { s = s + String.fromCharCode.apply(null, a).length; } return s; }
print('' + run(N));
