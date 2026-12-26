// n: 20000
// A method called on a string.
var t = 'abcdefgh';
function run(N) { var s = 0; for (var i = 0; i < N; i++) { s = s + t.charCodeAt(i & 7); } return s; }
print('' + run(N));
