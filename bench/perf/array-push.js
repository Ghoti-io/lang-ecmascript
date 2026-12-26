// n: 20000
// An element appended by push.
function run(N) { var s = 0; for (var i = 0; i < N; i += 1000) { var a = []; for (var k = 0; k < 1000; k++) a.push(k); s = s + a.length; } return s; }
print('' + run(N));
