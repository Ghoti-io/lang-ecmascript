// Uint8Array in base64 and hexadecimal (clause 23.3) against FromBase64 and FromHex as the edition writes them, over texts made
// of every kind of character the algorithms tell apart, in every option and into targets of every small size; and the
// encoders against arithmetic. Texts longer than one step of the kernels are at the end.

var STANDARD = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// FromBase64 (clause 23.3.3.7): {read, bytes, bad}.
function fromBase64(s, alphabet, handling, max) {
  var read = 0, bytes = [], chunk = [], i = 0;
  function skip(at) { while (at < s.length && "\t\n\f\r ".indexOf(s[at]) >= 0) at++; return at; }
  function answer(r, bad) { return { read: r, bytes: bytes, bad: bad === true }; }
  // DecodeFinalBase64Chunk (clause 23.3.3.5). False for bits that are left over and not allowed.
  function last(strict) {
    var bits = chunk[0] * 4096 + chunk[1] * 64 + (chunk.length === 3 ? chunk[2] : 0);
    if (strict && (chunk.length === 2 ? bits >> 6 & 15 : bits & 3) !== 0) return false;
    bytes.push(bits >> 10);
    if (chunk.length === 3) bytes.push(bits >> 2 & 255);
    return true;
  }
  if (max === 0) return answer(0);
  for (;;) {
    i = skip(i);
    if (i === s.length) {
      if (chunk.length > 0) {
        if (handling === "stop-before-partial") return answer(read);
        if (handling === "strict" || chunk.length === 1) return answer(read, true);
        last(false);
      }
      return answer(s.length);
    }
    var c = s[i++];
    if (c === "=") {
      if (chunk.length < 2) return answer(read, true);
      i = skip(i);
      if (chunk.length === 2) {
        if (i === s.length) return answer(read, handling !== "stop-before-partial");
        if (s[i] === "=") i = skip(i + 1);
      }
      if (i < s.length || !last(handling === "strict")) return answer(read, true);
      return answer(s.length);
    }
    if (alphabet === "base64url") {
      if (c === "+" || c === "/") return answer(read, true);
      c = c === "-" ? "+" : c === "_" ? "/" : c;
    }
    var digit = STANDARD.indexOf(c);
    if (digit < 0) return answer(read, true);
    var remaining = max - bytes.length;
    if (remaining === 1 && chunk.length === 2 || remaining === 2 && chunk.length === 3) return answer(read);
    chunk.push(digit);
    if (chunk.length === 4) {
      var bits = chunk[0] * 262144 + chunk[1] * 4096 + chunk[2] * 64 + chunk[3];
      bytes.push(bits >> 16, bits >> 8 & 255, bits & 255);
      chunk = [];
      read = i;
      if (bytes.length === max) return answer(read);
    }
  }
}

// FromHex (clause 23.3.3.8).
function fromHex(s, max) {
  var read = 0, bytes = [];
  if (s.length % 2 !== 0) return { read: 0, bytes: bytes, bad: true };
  while (read < s.length && bytes.length < max) {
    var high = "0123456789abcdef".indexOf(s[read].toLowerCase()), low = "0123456789abcdef".indexOf(s[read + 1].toLowerCase());
    if (high < 0 || low < 0 || s.charCodeAt(read) > 127 || s.charCodeAt(read + 1) > 127) return { read: read, bytes: bytes, bad: true };
    read += 2;
    bytes.push(high * 16 + low);
  }
  return { read: read, bytes: bytes, bad: false };
}

function toBase64(bytes, url, omit) {
  var out = "";
  for (var i = 0; i < bytes.length; i += 3) {
    var n = bytes.length - i, bits = bytes[i] * 65536 + (n > 1 ? bytes[i + 1] * 256 : 0) + (n > 2 ? bytes[i + 2] : 0);
    out += STANDARD[bits >> 18] + STANDARD[bits >> 12 & 63] + (n > 1 ? STANDARD[bits >> 6 & 63] : omit ? "" : "=") + (n > 2 ? STANDARD[bits & 63] : omit ? "" : "=");
  }
  return url ? out.split("+").join("-").split("/").join("_") : out;
}
function toHex(bytes) {
  var out = "";
  for (var i = 0; i < bytes.length; i++) out += (bytes[i] < 16 ? "0" : "") + bytes[i].toString(16);
  return out;
}

var wrong = [], cases = 0;
function same(what, got, want) {
  cases++;
  if (got !== want && wrong.length < 10) wrong.push(what + "\n  got  " + String(got).slice(0, 200) + "\n  want " + String(want).slice(0, 200));
}
function list(a) { var r = []; for (var i = 0; i < a.length; i++) r.push(a[i]); return r.join(); }
function attempt(f) { try { return f(); } catch (e) { return e.name; } }

// A decode by `read(text)` and into targets of 0 to `sizes` bytes by `write(target, text)`, against `model(max)`. The two bytes
// after the target's end, and those of the target that are not written, keep the 7 they have.
function decodes(what, text, sizes, read, write, model) {
  var whole = model(Infinity);
  same(what + " new", attempt(function () { return list(read(text)); }), whole.bad ? "SyntaxError" : whole.bytes.join());
  for (var n = 0; n <= sizes; n++) {
    var bytes = new Uint8Array(n + 3).fill(7), want = model(n), kept = [7].concat(want.bytes);
    while (kept.length < n + 3) kept.push(7);
    same(what + " into " + n, attempt(function () { var r = write(bytes.subarray(1, n + 1), text); return Object.keys(r).join() + " " + r.read + " " + r.written; }) + " " + list(bytes),
        (want.bad ? "SyntaxError" : "read,written " + want.read + " " + want.bytes.length) + " " + kept.join());
  }
}
function base64(text, sizes) {
  ["base64", "base64url"].forEach(function (alphabet) {
    ["loose", "strict", "stop-before-partial"].forEach(function (handling) {
      var options = { alphabet: alphabet, lastChunkHandling: handling };
      decodes("base64 " + JSON_text(text) + " " + alphabet + " " + handling, text, sizes, function (s) { return Uint8Array.fromBase64(s, options); },
          function (t, s) { return t.setFromBase64(s, options); }, function (max) { return fromBase64(text, alphabet, handling, max); });
    });
  });
}
function hex(text, sizes) {
  decodes("hex " + JSON_text(text), text, sizes, function (s) { return Uint8Array.fromHex(s); }, function (t, s) { return t.setFromHex(s); }, function (max) { return fromHex(text, max); });
}
function JSON_text(s) { return "'" + encodeURI(s.length > 60 ? s.slice(0, 60) + "..." : s) + "'"; }

// Every text of up to four characters over one of each kind, then random ones to nine.
var kinds = ["A", "/", "_", "=", " ", "!"];
(function every(prefix, left) {
  base64(prefix, 1);
  if (left > 0) kinds.forEach(function (c) { every(prefix + c, left - 1); });
})("", 3);
var seed = 20;
function random(n) { seed = seed * 48271 % 2147483647; return seed % n; }
var pool = "AZaz09+/-_BCDwxyQ=== \t\n\f\r\v\u00a0\u0100\u0141\0";
for (var round = 0; round < 150; round++) {
  var text = "", length = 2 + random(9), reach = round % 3 === 0 ? pool.length : round % 3 === 1 ? 17 : 24;
  for (var i = 0; i < length; i++) text += pool[random(i < length - 3 ? Math.min(reach, 17) : reach)];
  base64(text, 7);
}
var digits = "0123456789abcdefABCDEF";
["", "0", "00", "0g", "g0", "ff0", "00ff10AaBbCcDdEeFf", "\u013000", "0\u0130", "00 ", " 00", "\uff10\uff10", "0x00"].forEach(function (s) { hex(s, 4); });
for (round = 0; round < 60; round++) {
  text = "";
  for (i = 2 * random(6); i > 0; i--) text += random(20) === 0 ? "g" : digits[random(22)];
  hex(text, 6);
}

// The encoders, over every remainder and every byte.
for (var n = 0; n < 12; n++) {
  var bytes = new Uint8Array(n + 2);
  for (i = 0; i < bytes.length; i++) bytes[i] = random(256);
  var view = bytes.subarray(1, n + 1);
  same("toHex " + n, view.toHex(), toHex(view));
  [false, true].forEach(function (url) { [false, true].forEach(function (omit) {
    same("toBase64 " + n + url + omit, view.toBase64({ alphabet: url ? "base64url" : "base64", omitPadding: omit }), toBase64(view, url, omit));
  }); });
}

// Longer than a step of the kernels, which is 4096 characters or 4098 bytes: lengths about each multiple, text held in eight and in
// sixteen bits a unit, an error and the end of a target in a later step.
var many = new Uint8Array(9000);
for (i = 0; i < many.length; i++) many[i] = random(256);
[4094, 4095, 4096, 4097, 4098, 4099, 8190, 8191, 8196, 8197, 9000].forEach(function (n) {
  var part = many.subarray(0, n), text = part.toBase64(), digits = part.toHex(), end;
  same("long toBase64 " + n, text, toBase64(part, false, false));
  same("long toHex " + n, digits, toHex(part));
  same("long fromHex " + n, list(Uint8Array.fromHex(digits)), list(part));
  same("long fromBase64 " + n, list(Uint8Array.fromBase64(text)), list(part));
  var spaced = "";
  for (var i = 0; i < text.length; i += 76) spaced += text.slice(i, i + 76) + "\r\n      ";
  same("long fromBase64, spaced " + n, list(Uint8Array.fromBase64(spaced)), list(part));
  [n - 1, n - 2, n - 3, 4096, 3072, 3073].forEach(function (room) {
    if (room > n) return;
    var target = new Uint8Array(room), want = fromBase64(spaced, "base64", "loose", room), r = target.setFromBase64(spaced);
    same("long setFromBase64 " + n + " into " + room, r.read + " " + r.written + " " + list(target.subarray(0, r.written)), want.read + " " + want.bytes.length + " " + want.bytes.join());
    r = target.setFromHex(digits);
    same("long setFromHex " + n + " into " + room, r.read + " " + r.written + " " + list(target), 2 * room + " " + room + " " + list(many.subarray(0, room)));
  });
  [["\u0141", true], ["!", true], ["=", true], ["  ", false]].forEach(function (c) {
    var bad = text.slice(0, 8400) + c[0] + text.slice(8400), into = new Uint8Array(9000), model = fromBase64(bad, "base64", "loose", 9000);
    same("long error " + n + c[0], attempt(function () { return into.setFromBase64(bad).written; }) + list(into.subarray(0, model.bytes.length)) + into[model.bytes.length],
        (model.bad ? "SyntaxError" : model.bytes.length) + model.bytes.join() + (model.bytes.length < 9000 ? 0 : undefined));
    same("long error to new " + n + c[0], attempt(function () { return Uint8Array.fromBase64(bad).length; }), model.bad ? "SyntaxError" : model.bytes.length);
  });
  same("long hex error " + n, attempt(function () { return Uint8Array.fromHex(digits.slice(0, 8000) + "\u0141\u0141" + digits.slice(8000)).length; }), "SyntaxError");
});
var spaces = "Q" + " ".repeat(20000) + "Q";
same("mostly space", list(Uint8Array.fromBase64(spaces)), "65");
same("mostly space, buffer", Uint8Array.fromBase64(spaces).buffer.byteLength, 1);

if (wrong.length) throw new Error("cases " + cases + " wrong:\n" + wrong.join("\n"));
if (cases < 9000) throw new Error("only " + cases + " cases");
