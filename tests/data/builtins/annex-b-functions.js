// flags: noStrict
// Annex B function semantics (clauses B.3.1 to B.3.5) in scripts and functions; eval code is its own case.
function check(c, m) { if (!c) { throw new Error(m); } }
// B.3.2: a block function also binds a var of the enclosing function, assigned when its declaration is evaluated.
(function () {
  check(f === undefined, "B.3.2: the var is there, unassigned, before the block");
  { check(typeof f === "function", "B.3.2: the block binding is hoisted in the block"); function f() { return 1; } }
  check(f() === 1, "B.3.2: the var after the block");
}());
(function () {
  { function g() { return 1; } g = 2; }
  check(typeof g === "function" && g() === 1, "B.3.2: assigned at the declaration, not at the block's end");
}());
// Where a let of the same name would make the var an early error, there is no var.
(function () {
  let h = "let";
  { function h() {} }
  check(h === "let", "B.3.2: a lexical of the function keeps the name");
}());
(function () {
  { let i = 1; { function i() {} } }
  check(typeof i === "undefined", "B.3.2: a lexical between the block and the function");
}());
(function (p) {
  { function p() { return 3; } }
  check(p === 4, "B.3.2: a parameter keeps its value");
}(4));
// B.3.3: a labelled function declaration.
(function () { a: function j() { return 1; } check(j() === 1, "B.3.3: labelled"); }());
// B.3.4: a function declaration as a clause of if.
(function () {
  check(k === undefined && l === undefined, "B.3.4: before");
  if (true) function k() { return 1; } else function l() { return 2; }
  check(k() === 1 && l === undefined, "B.3.4: only the clause evaluated assigns");
  if (false) ; else function m() { return 3; }
  check(m() === 3, "B.3.4: the else clause");
}());
// B.3.4: a var or a function may repeat a simple catch parameter's name.
(function () {
  try { throw 1; } catch (e) { var e = 2; check(e === 2, "B.3.4: var assigns the parameter"); }
  check(e === undefined, "B.3.4: the function's var is not assigned");
  var r = [];
  try { throw 1; } catch (n) { for (var n of [5]) { r.push(n); } }
  check(r[0] === 5 && n === undefined, "B.3.4: for-of over the parameter's name");
}());
// Duplicate function declarations in one sloppy block: the last wins.
(function () { { function q() { return 1; } function q() { return 2; } } check(q() === 2, "B.3.2: duplicates"); }());
// The global forms.
check(s === undefined, "global: the var is declared first");
{ function s() { return 7; } }
check(s() === 7, "global: assigned");
if (true) function t() { return 8; }
check(t() === 8, "global if clause");
switch (1) { case 1: function u() { return 9; } }
check(u() === 9, "switch case");
var o = { v: 0 };
with (o) { function w() { return 10; } }
check(w() === 10 && o.w === undefined, "block function inside with");
// B.3.5: a for-in head's var may have an initializer, evaluated once before the object.
var order = "";
for (var z = (order += "z", 1) in (order += "o", {})) {}
check(z === 1 && order === "zo", "B.3.5: for-in initializer");
