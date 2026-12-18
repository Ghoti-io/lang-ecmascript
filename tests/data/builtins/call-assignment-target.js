// A call expression as the target of an assignment, an update or a for-in or for-of head (Annex B.3.6): in sloppy code
// the call runs and then the reference is a ReferenceError, before the right-hand side and before the value is read.
// Read through the Function constructor, whose code is sloppy, so that the script is as valid in strict code.
function check(c, m) { if (!c) { throw new Test262Error(m); } }
function Test262Error(m) { this.message = m; }
var log;
function f() { log.push("f"); return { valueOf() { log.push("valueOf"); return 1; } }; }
function g() { log.push("g"); return 1; }
function ref(body, m) {
  log = [];
  var run = new Function("f", "g", body);
  try { run(f, g); } catch (e) { check(e instanceof ReferenceError, m + ": the wrong error"); check(log.join() === "f", m + ": " + log.join()); return; }
  check(false, m + ": no error");
}
ref("f() = g();", "assignment");
ref("f() += g();", "compound assignment");
ref("f()++;", "postfix update");
ref("++f();", "prefix update");
ref("for (f() in [1]) { }", "for-in head");
ref("for (f() of [1]) { }", "for-of head");
