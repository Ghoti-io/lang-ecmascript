// n: 20000
// Int32 and double arithmetic and the unary operators on locals.
function run(N) { var s = 0; for (var i = 0; i < N; i++) { var k = i; k++; k--; s = s + -k + ~k + +k; s = s * 0.5; } return s < 1; }
print('' + run(N));
