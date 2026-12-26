// n: 20000
// A key listed by Object.keys of an object with a hundred.
var o = {}; for (var k = 0; k < 100; k++) o['k' + k] = k;
function run(N) { var s = 0; for (var i = 0; i < N; i += 100) s = s + Object.keys(o).length; return s; }
print('' + run(N));
