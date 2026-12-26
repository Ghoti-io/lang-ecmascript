// The differential of Date (tools/check-node-date.py): a program both engines run. It draws random fields, setter calls
// and strings from a seeded generator and writes one line of answers for each draw. Only what the two are expected to
// agree on is in a line; what they may not agree on is bounded here, each with its reason.
"use strict";
// `names` false: the zone has no present CLDR name, where this library writes the offset in force and the browsers keep
// an old name (documentation/design.md, "Date").
function dateLines(seed, count, names) {
  var state = seed >>> 0;
  function next() { // xorshift32
    state ^= state << 13; state >>>= 0;
    state ^= state >>> 17;
    state ^= state << 5; state >>>= 0;
    return state;
  }
  function in_(lo, hi) { return lo + next() % (hi - lo + 1); }
  var setters = ["setTime", "setMilliseconds", "setSeconds", "setMinutes", "setHours", "setDate", "setMonth",
    "setFullYear", "setUTCMilliseconds", "setUTCSeconds", "setUTCMinutes", "setUTCHours", "setUTCDate",
    "setUTCMonth", "setUTCFullYear", "setYear"];
  function arg(name, i) {
    if (next() % 40 === 0) return NaN;
    if (name === "setTime") return in_(-2000000, 2000000) * 1000003;
    if ((name === "setFullYear" || name === "setUTCFullYear" || name === "setYear") && i === 0) return in_(1950, 2090);
    return in_(-70, 130);
  }
  function two(n) { return n < 10 ? "0" + n : String(n); }
  function offsetOf(d) { var o = d.getTimezoneOffset(); return o < 0 ? Math.ceil(o) : Math.floor(o); } // V8 answers whole minutes
  function show(d) {
    var t = d.getTime();
    if (t !== t) return "NaN " + String(d);
    var year = d.getUTCFullYear();
    var out = [t, offsetOf(d), d.getFullYear(), d.getMonth(), d.getDate(), d.getDay(), d.getHours(), d.getMinutes(),
      d.getSeconds(), d.getMilliseconds(), d.toDateString(), d.toUTCString(), d.toISOString(), d.getUTCDay(),
      // With no locale chosen Node writes American English, which this library does too.
      d.toLocaleString(), d.toLocaleDateString(), d.toLocaleTimeString()];
    var text = d.toString();
    // The names differ between CLDR releases and in years of local mean time; they are compared for the years of one
    // release's data.
    out.push(names && year >= 1995 && year <= 2035 ? text : text.slice(0, text.indexOf(" (")));
    return out.join("|");
  }
  var lines = [];
  for (var i = 0; i < count; i++) {
    var wide = next() % 8 === 0;
    var y = wide ? in_(-9000, 20000) : in_(1900, 2090);
    var f = [y, in_(-3, 15), in_(-40, 70), in_(-30, 50), in_(-70, 130), in_(-70, 130), in_(-1500, 2500)];
    var n = in_(2, 7);
    var args = f.slice(0, n);
    var d = new Date(args[0], args[1], args[2] === undefined ? 1 : args[2], args[3] || 0, args[4] || 0, args[5] || 0, args[6] || 0);
    var line = "make " + args.join() + " " + show(d) + " utc " + Date.UTC(f[0], f[1], f[2], f[3], f[4], f[5], f[6]);
    var name = setters[next() % setters.length];
    var list = [], most = d[name].length;
    var m = in_(1, most);
    for (var k = 0; k < m; k++) list.push(arg(name, k));
    var r = d[name].apply(d, list);
    line += " " + name + " " + list.join() + " " + r + " " + show(d);
    var near = new Date(in_(-1000, 1800) * 1000000 + in_(0, 999999));
    if (near.getFullYear() >= 1950) {
      var iso = near.getFullYear() + "-" + two(near.getMonth() + 1) + "-" + two(near.getDate()) + "T" +
        two(near.getHours()) + ":" + two(near.getMinutes()) + ":" + two(near.getSeconds());
      line += " parse " + [Date.parse(iso), Date.parse(iso + "Z"), Date.parse(iso.slice(0, 10)), Date.parse(iso + "+05:45"),
        Date.parse(near.toString()), Date.parse(near.toUTCString()), Date.parse(near.toISOString())].join();
    }
    lines.push({line: "" + i + " " + line, value: near.getTime()});
  }
  return lines;
}
