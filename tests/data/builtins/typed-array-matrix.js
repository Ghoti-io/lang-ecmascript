// Every method, constructor and static function of the typed arrays that can run a program's code on the way, with each place
// where it can as a hook that changes the buffer once: detaches it, shrinks it to nothing, to inside the range and to a part
// of an element, shrinks it and lets it grow back, grows it. What is expected is computed by a model: the steps of the clause
// (23.2.2 to 23.2.5) over a plain array of bytes, with no typed array in it.
var W = [1, 1, 4, 2, 8, 8];
var C = [Uint8Array, Uint8ClampedArray, Int32Array, Float16Array, Float64Array, BigInt64Array];
var LITTLE = new Uint8Array(new Uint16Array([1]).buffer)[0] === 1;
var TA = Object.getPrototypeOf(Int8Array);
var log = "", armed = null, act = null;

/* ---- Hooks: a value whose conversion is written down, and does the action when it is the one that is armed. ---- */

function hit(name) {
  log += name + " ";
  if (name === armed) {
    armed = null;
    act();
  }
}
function h(name, value) {
  return { valueOf: function () { hit(name); return value; }, toString: function () { hit(name); return String(value); } };
}

/* ---- The model ---- */

function ModelError(name) { this.name = name; }
function fail(name) { throw new ModelError(name); }

function floatBits(x, exponent, mantissa) { // the bits of a Number in a binary format, as a BigInt; ties go to even
  var bias = Math.pow(2, exponent - 1) - 1, all = (1n << BigInt(exponent)) - 1n, m = BigInt(mantissa);
  if (x !== x) return all << m | 1n << m - 1n;
  var sign = (x < 0 || Object.is(x, -0) ? 1n : 0n) << m + BigInt(exponent);
  x = Math.abs(x);
  if (x === 0) return sign;
  if (x === Infinity) return sign | all << m;
  var e = 0;
  while (x >= 2) { x /= 2; e++; }
  while (x < 1 && e > 1 - bias) { x *= 2; e--; }
  var scaled = x * Math.pow(2, mantissa), low = Math.floor(scaled), rest = scaled - low;
  if (rest > 0.5 || rest === 0.5 && low % 2 === 1) low++;
  var bits = BigInt(low) + (x < 1 ? 0n : BigInt(e + bias - 1) << m); // a carry goes into the exponent, as it should
  return bits >= all << m ? sign | all << m : sign | bits;
}
function floatValue(bits, exponent, mantissa) {
  var bias = Math.pow(2, exponent - 1) - 1, m = BigInt(mantissa);
  var e = Number(bits >> m & (1n << BigInt(exponent)) - 1n), f = Number(bits & (1n << m) - 1n), sign = bits >> m + BigInt(exponent) ? -1 : 1;
  if (e === bias * 2 + 1) return f ? NaN : sign * Infinity;
  return sign * (e ? 1 + f / Math.pow(2, mantissa) : 2 * f / Math.pow(2, mantissa)) * Math.pow(2, e - bias);
}
function encode(k, x) { // the bytes of an element, of a converted value
  var bits;
  if (k === 1) {
    x = x > 0 ? Math.min(x, 255) : 0;
    var low = Math.floor(x);
    bits = BigInt(x - low > 0.5 || x - low === 0.5 && low % 2 === 1 ? low + 1 : low);
  } else {
    bits = k === 3 ? floatBits(x, 5, 10) : k === 4 ? floatBits(x, 11, 52) : k === 5 ? x : isFinite(x) ? BigInt(Math.trunc(x)) : 0n;
  }
  bits = BigInt.asUintN(W[k] * 8, bits);
  var bytes = [];
  for (var i = 0; i < W[k]; i++) { bytes.push(Number(bits & 255n)); bits >>= 8n; }
  return LITTLE ? bytes : bytes.reverse();
}
function decode(k, bytes) {
  var bits = 0n;
  bytes = LITTLE ? bytes.slice().reverse() : bytes;
  for (var i = 0; i < bytes.length; i++) bits = bits << 8n | BigInt(bytes[i]);
  return k < 2 ? Number(bits) : k === 2 ? Number(BigInt.asIntN(32, bits)) : k === 3 ? floatValue(bits, 5, 10) : k === 4 ? floatValue(bits, 11, 52) : BigInt.asIntN(64, bits);
}

// A buffer is {b: bytes, max}, detached with b null; a view is {k, m: buffer, o: byte offset, n: length or null (it follows)}.
function resize(m, n) { while (m.b.length > n) m.b.pop(); while (m.b.length < n) m.b.push(0); }
function make(k, n) { var m = { b: [], max: null }; resize(m, n * W[k]); return { k: k, m: m, o: 0, n: n }; }
function length(v) { // -1 out of bounds
  if (v.m.b === null || v.o > v.m.b.length) return -1;
  if (v.n === null) return Math.floor((v.m.b.length - v.o) / W[v.k]);
  return v.o + v.n * W[v.k] > v.m.b.length ? -1 : v.n;
}
function valid(v) { var n = length(v); if (n < 0) fail("TypeError"); return n; }
function get(v, i) { return i >= 0 && i < length(v) ? decode(v.k, v.m.b.slice(v.o + i * W[v.k], v.o + (i + 1) * W[v.k])) : undefined; }
function convert(k, x) { return k === 5 ? BigInt.asIntN(64, x) : +x; }
function put(v, i, x) { // TypedArraySetElement
  x = convert(v.k, x);
  if (i >= 0 && i < length(v)) { var e = encode(v.k, x); for (var j = 0; j < e.length; j++) v.m.b[v.o + i * W[v.k] + j] = e[j]; }
}
function integer(x) { x = Math.trunc(+x); return x === x ? x + 0 : 0; }
function index(x) { x = integer(x); if (x < 0 || x > 9007199254740991) fail("RangeError"); return x; }
function relative(x, len) { x = integer(x); return x < 0 ? Math.max(len + x, 0) : Math.min(x, len); }
function create(v, n) { // TypedArraySpeciesCreate with a length
  var a = v.species ? v.species(n) : make(v.k, n);
  if (valid(a) < n) fail("TypeError");
  if (a.k === 5 !== (v.k === 5)) fail("TypeError");
  return a;
}
function viewOf(k, m, offset, len) { // InitializeTypedArrayFromArrayBuffer
  offset = index(offset);
  if (offset % W[k]) fail("RangeError");
  if (len !== undefined) len = index(len);
  if (m.b === null) fail("TypeError");
  if (len === undefined && m.max !== null) { if (offset > m.b.length) fail("RangeError"); return { k: k, m: m, o: offset, n: null }; }
  if (len === undefined) { if (m.b.length % W[k] || offset > m.b.length) fail("RangeError"); len = (m.b.length - offset) / W[k]; }
  else if (offset + len * W[k] > m.b.length) fail("RangeError");
  return { k: k, m: m, o: offset, n: len };
}
function sorted(list, compare) { // by insertion, which any order of comparisons agrees with
  var r = [];
  for (var i = 0; i < list.length; i++) { var j = r.length; while (j > 0 && compare(list[i], r[j - 1]) < 0) j--; r.splice(j, 0, list[i]); }
  return r;
}
function all(v, n) { var r = []; for (var i = 0; i < n; i++) r.push(get(v, i)); return r; }

var M = {
  at: function (v, i) { var len = valid(v), n = integer(i); return get(v, n >= 0 ? n : len + n < 0 ? -1 : len + n); },
  copyWithin: function (v, target, start, end) {
    var len = valid(v), to = relative(target, len), from = relative(start, len), final = end === undefined ? len : relative(end, len);
    var count = Math.min(final - from, len - to);
    if (count > 0) {
      len = valid(v);
      var w = W[v.k], limit = len * w + v.o, t = to * w + v.o, f = from * w + v.o, bytes = count * w, d = 1;
      if (f < t && t < f + bytes) { d = -1; f += bytes - 1; t += bytes - 1; }
      for (; bytes > 0; bytes--, f += d, t += d) if (f < limit && t < limit) v.m.b[t] = v.m.b[f];
    }
    return v;
  },
  fill: function (v, value, start, end) {
    var len = valid(v);
    value = convert(v.k, value);
    var k = relative(start, len), final = end === undefined ? len : relative(end, len);
    final = Math.min(final, valid(v));
    for (; k < final; k++) put(v, k, value);
    return v;
  },
  includes: function (v, x, from) {
    var len = valid(v);
    if (len === 0) return false;
    for (var k = relative(from, len); k < len; k++) { var e = get(v, k); if (e === x || e !== e && x !== x) return true; }
    return false;
  },
  indexOf: function (v, x, from) {
    var len = valid(v);
    if (len === 0) return -1;
    for (var k = relative(from, len); k < len; k++) if (k < length(v) && get(v, k) === x) return k;
    return -1;
  },
  lastIndexOf: function (v, x, from) {
    var len = valid(v);
    if (len === 0) return -1;
    var n = arguments.length > 2 ? integer(from) : len - 1;
    for (var k = n >= 0 ? Math.min(n, len - 1) : len + n; k >= 0; k--) if (k < length(v) && get(v, k) === x) return k;
    return -1;
  },
  join: function (v, separator) {
    var len = valid(v), r = "";
    separator = separator === undefined ? "," : String(separator);
    for (var k = 0; k < len; k++) { var e = get(v, k); r += (k ? separator : "") + (e === undefined ? "" : String(e)); }
    return r;
  },
  reverse: function (v) { var len = valid(v), r = all(v, len).reverse(); for (var k = 0; k < len; k++) put(v, k, r[k]); return v; },
  set: function (v, source, offset) {
    var at = integer(offset), k;
    if (at < 0) fail("RangeError");
    var len = valid(v);
    if (source.m) {
      var n = valid(source);
      if (n + at > len) fail("RangeError");
      if (source.k === 5 !== (v.k === 5)) fail("TypeError");
      var clone = all(source, n);
      for (k = 0; k < n; k++) put(v, at + k, clone[k]);
      return undefined;
    }
    var count = Math.max(integer(source.length), 0);
    if (count + at > len) fail("RangeError");
    for (k = 0; k < count; k++) put(v, at + k, source[k]);
  },
  slice: function (v, start, end) {
    var len = valid(v), k = relative(start, len), final = end === undefined ? len : relative(end, len), count = Math.max(final - k, 0);
    var a = create(v, count);
    if (count > 0) {
      final = Math.min(final, valid(v));
      count = Math.max(final - k, 0);
      if (a.k === v.k) {
        for (var i = 0; i < count * W[v.k]; i++) a.m.b[a.o + i] = v.m.b[v.o + k * W[v.k] + i];
      } else {
        for (var n = 0; k < final; k++, n++) put(a, n, get(v, k));
      }
    }
    return a;
  },
  subarray: function (v, start, end) {
    var len = Math.max(length(v), 0), k = relative(start, len), count;
    if (v.n !== null || end !== undefined) count = Math.max((end === undefined ? len : relative(end, len)) - k, 0);
    var offset = v.o + k * W[v.k];
    var a = v.species ? v.species(v.m, offset, count) : viewOf(v.k, v.m, offset, count);
    valid(a);
    return a;
  },
  sort: function (v, compare) { var len = valid(v), r = sorted(all(v, len), compare); for (var k = 0; k < len; k++) put(v, k, r[k]); return v; },
  toReversed: function (v) { var len = valid(v), r = all(v, len), a = make(v.k, len); for (var k = 0; k < len; k++) put(a, k, r[len - 1 - k]); return a; },
  toSorted: function (v, compare) { var len = valid(v), a = make(v.k, len), r = sorted(all(v, len), compare); for (var k = 0; k < len; k++) put(a, k, r[k]); return a; },
  with: function (v, i, value) {
    var len = valid(v), n = integer(i);
    n = n >= 0 ? n : len + n;
    value = convert(v.k, value);
    if (n < 0 || n >= length(v)) fail("RangeError");
    var a = make(v.k, len);
    for (var k = 0; k < len; k++) put(a, k, k === n ? value : get(v, k));
    return a;
  },
  every: function (v, f) { var len = valid(v); for (var k = 0; k < len; k++) if (!f(get(v, k), k, v)) return false; return true; },
  some: function (v, f) { var len = valid(v); for (var k = 0; k < len; k++) if (f(get(v, k), k, v)) return true; return false; },
  forEach: function (v, f) { var len = valid(v); for (var k = 0; k < len; k++) f(get(v, k), k, v); },
  find: function (v, f) { var len = valid(v); for (var k = 0; k < len; k++) { var e = get(v, k); if (f(e, k, v)) return e; } },
  findIndex: function (v, f) { var len = valid(v); for (var k = 0; k < len; k++) if (f(get(v, k), k, v)) return k; return -1; },
  findLast: function (v, f) { for (var k = valid(v) - 1; k >= 0; k--) { var e = get(v, k); if (f(e, k, v)) return e; } },
  findLastIndex: function (v, f) { for (var k = valid(v) - 1; k >= 0; k--) if (f(get(v, k), k, v)) return k; return -1; },
  map: function (v, f) { var len = valid(v), a = create(v, len); for (var k = 0; k < len; k++) put(a, k, f(get(v, k), k, v)); return a; },
  filter: function (v, f) {
    var len = valid(v), kept = [], k;
    for (k = 0; k < len; k++) { var e = get(v, k); if (f(e, k, v)) kept.push(e); }
    var a = create(v, kept.length);
    for (k = 0; k < kept.length; k++) put(a, k, kept[k]);
    return a;
  },
  reduce: function (v, f, start) {
    var len = valid(v), k = 0;
    if (arguments.length < 3) { if (len === 0) fail("TypeError"); start = get(v, k++); }
    for (; k < len; k++) start = f(start, get(v, k), k, v);
    return start;
  },
  reduceRight: function (v, f, start) {
    var k = valid(v) - 1;
    if (arguments.length < 3) { if (k < 0) fail("TypeError"); start = get(v, k--); }
    for (; k >= 0; k--) start = f(start, get(v, k), k, v);
    return start;
  },
  toLocaleString: function (v) {
    var len = valid(v), r = "";
    for (var k = 0; k < len; k++) { var e = get(v, k); r += (k ? "," : "") + (e === undefined ? "" : e.toLocaleString()); }
    return r;
  }
};
["keys", "values", "entries"].forEach(function (kind) { // clause 23.1.5.2.1, over a view
  M[kind] = function (v) {
    var at = 0;
    valid(v);
    return { next: function () {
      if (at < 0) return { value: undefined, done: true };
      if (at >= valid(v)) { at = -1; return { value: undefined, done: true }; }
      var k = at++;
      return { value: kind === "keys" ? k : kind === "values" ? get(v, k) : [k, get(v, k)], done: false };
    } };
  };
});
// A DataView is {k, m, o, bytes}, bytes null for one that follows its buffer. `get` and `set` in the order asked.
function dataView(m, offset, bytes) {
  offset = index(offset);
  if (m.b === null) fail("TypeError");
  if (offset > m.b.length) fail("RangeError");
  var before = m.b.length;
  if (bytes !== undefined) { bytes = index(bytes); if (offset + bytes > before) fail("RangeError"); }
  hit("prototype");
  if (m.b === null) fail("TypeError");
  if (offset > m.b.length || bytes !== undefined && offset + bytes > m.b.length) fail("RangeError");
  return { m: m, o: offset, bytes: bytes === undefined ? null : bytes };
}
function room(d) {
  if (d.m.b === null || d.o > d.m.b.length || d.bytes !== null && d.o + d.bytes > d.m.b.length) fail("TypeError");
  return d.bytes === null ? d.m.b.length - d.o : d.bytes;
}
function access(d, k, at, little, value) {
  at = index(at);
  if (arguments.length > 4) value = convert(k, value);
  if (at + W[k] > room(d)) fail("RangeError");
  var from = d.o + at, part;
  if (arguments.length > 4) {
    part = encode(k, value);
    if (little !== LITTLE) part.reverse();
    for (var i = 0; i < W[k]; i++) d.m.b[from + i] = part[i];
    return undefined;
  }
  part = d.m.b.slice(from, from + W[k]);
  return decode(k, little === LITTLE ? part : part.reverse());
}
// %TypedArray%.from and .of with a constructor that answers the view; `list` whether the source has an iterator.
function modelFrom(v, source, list, map) {
  var count, k;
  if (list) { var read = []; for (k = 0; k < source.length; k++) { hit("next" + k); read.push(source[k]); } source = read; }
  count = Math.max(integer(source.length), 0);
  hit("construct");
  if (valid(v) < count) fail("TypeError");
  for (k = 0; k < count; k++) { var x = source[k]; put(v, k, map ? map(x, k) : x); }
  return v;
}

/* ---- The rows: the hooks' names, what the engine does, what the model does. ---- */

function call(name) { // a method with arguments that are the same for both
  var args = Array.prototype.slice.call(arguments, 1);
  return [function (a) { return a[name].apply(a, args.map(fresh)); }, function (v) { return M[name].apply(null, [v].concat(args.map(fresh))); }];
}
var big = false;
function fresh(a) { return typeof a === "function" ? a() : a; }
function n(value) { return function () { return big ? BigInt(value) : value; }; } // a value of the elements' type
function e(name, value) { return function () { return h(name, big ? BigInt(value) : value); }; }
function c(x, y) { return Number(x) - Number(y); }
function comparing(x, y) { if (log.indexOf("compare") < 0) hit("compare"); return c(x, y); } // how many calls is the engine's own
function species(answer, model) { // what a species answers, for each
  return [function (a) { a.constructor = {}; a.constructor[Symbol.species] = answer(a); }, function (v) { v.species = model(v); }];
}
var plain = species(function (a) { var D = Object.getPrototypeOf(a).constructor; return function (x, y, z) { hit("species"); return z === undefined ? y === undefined ? new D(x) : new D(x, y) : new D(x, y, z); }; },
  function (v) { return function (x, y, z) { hit("species"); return x.b === undefined ? make(v.k, x) : viewOf(v.k, x, y, z); }; });
var onto = species(function (a) { var b = a.buffer, D = Object.getPrototypeOf(a).constructor; return function () { hit("species"); return new D(b, D.BYTES_PER_ELEMENT); }; },
  function (v) { return function () { hit("species"); return viewOf(v.k, v.m, W[v.k]); }; });
var across = species(function (a) { var b = a.buffer; return function () { hit("species"); return big ? new BigInt64Array(b, 8) : new Uint8Array(b, 3); }; },
  function (v) { return function () { hit("species"); return big ? viewOf(5, v.m, 8) : viewOf(0, v.m, 3); }; });
function visit(answer) { // a callback that says what it is given, and answers by the element
  return function (x, k, o) { hit("call" + k); log += shown(x) + (typeof o === "object" && arguments.length === 3 ? " " : " arguments "); return answer(x, k); };
}
function folding(r, x, k, o) { hit("call" + k); log += shown(x) + (typeof o === "object" && arguments.length === 4 ? " " : " arguments "); return r + "/" + String(x); }
function big1(x) { return x !== undefined && Number(x) === 1; }
function not1(x) { return !big1(x); }
function never() { return false; }
function plus(x, k) { return x === undefined ? n(k)() : typeof x === "bigint" ? x + 1n : x + 1; }
function convertible(x, k) { return h("result" + k, n(k)()); }
function calling(name, f, start) {
  return [function (a) { return start === undefined ? a[name](f) : a[name](f, start); }, function (v) { return start === undefined ? M[name](v, f) : M[name](v, f, start); }];
}
var locales = 0;
Number.prototype.toLocaleString = BigInt.prototype.toLocaleString = function () { hit("locale" + locales++); return arguments.length + "<" + String(this) + ">"; };
function local(both) { return both.map(function (f) { return function (x) { locales = 0; return f(x); }; }); }
function stepping(name) { // six steps, each after its hook; an error does not end them
  return [function (a) { return a[name](); }, M[name]].map(function (f) {
    return function (x) {
      var it = f(x), r = "";
      for (var i = 0; i < 6; i++) {
        hit("step" + i);
        try { var s = it.next(); r += s.done + ":" + String(s.value) + " "; } catch (e) { r += e.name + " "; }
      }
      return r;
    };
  });
}
function row(hooks, both, before) { return { hooks: hooks, real: both[0], model: both[1], before: before }; }
function like(object) { // an array-like whose reads are written down
  var r = {};
  Object.keys(object).forEach(function (k) { Object.defineProperty(r, k, { get: function () { hit("get" + k); return object[k]; }, set: function (x) { object[k] = x; }, enumerable: true }); });
  return r;
}
function iterable(source) { var r = {}; r[Symbol.iterator] = function* () { for (var k = 0; k < source.length; k++) { hit("next" + k); yield source[k]; } }; return r; }
function four() { return { length: 4, 0: n(4)(), 1: h("v1", n(3)()), 2: h("v2", n(2)()), 3: n(1)() }; }
function mapper(x, k) { hit("map" + k); return x; }
function ahead(source) { return function (x, k) { hit("map" + k); source[k + 1] = n(9)(); return x; }; } // changes what is read next
function from(map, list) {
  return [function (a) { var s = four(); return TA.from.call(function () { hit("construct"); return a; }, list ? iterable(s) : like(s), map === ahead ? ahead(s) : map); },
    function (v) { var s = four(); return modelFrom(v, list ? s : like(s), list, map === ahead ? ahead(s) : map); }];
}

var ROWS = {
  "at": row(["i"], call("at", e2("i", -1))),
  "at, inside": row(["i"], call("at", e2("i", 1))),
  "copyWithin": row(["to", "from", "end"], call("copyWithin", e2("to", 1), e2("from", 0), e2("end", 3))),
  "copyWithin, down": row(["to", "from"], call("copyWithin", e2("to", 0), e2("from", 1))),
  "copyWithin, to the end": row(["to", "from", "end"], call("copyWithin", e2("to", -1), e2("from", 0), e2("end", 9))),
  "fill": row(["value", "start", "end"], call("fill", e("value", 7), e2("start", 1), e2("end", 3))),
  "fill, all": row(["value"], call("fill", e("value", 7))),
  "includes": row(["from"], call("includes", n(3), e2("from", 1))),
  "includes undefined": row(["from"], call("includes", undefined, e2("from", 1))),
  "includes undefined, the last": row(["from"], call("includes", undefined, e2("from", -1))),
  "includes undefined, past": row(["from"], call("includes", undefined, e2("from", 9))),
  "indexOf": row(["from"], call("indexOf", n(3), e2("from", 0))),
  "indexOf undefined": row(["from"], call("indexOf", undefined, e2("from", 0))),
  "lastIndexOf": row(["from"], call("lastIndexOf", n(3), e2("from", -1))),
  "lastIndexOf, of the first": row(["from"], call("lastIndexOf", n(1), e2("from", 9))),
  "join": row(["separator"], call("join", e2("separator", "-"))),
  "reverse": row([""], call("reverse")),
  "set of an array-like": row(["offset", "getlength", "get0", "v1", "v2"], [function (a) { a.set(like({ length: 3, 0: n(8)(), 1: h("v1", n(9)()), 2: h("v2", n(5)()) }), h("offset", 1)); }, function (v) { M.set(v, like({ length: 3, 0: n(8)(), 1: h("v1", n(9)()), 2: h("v2", n(5)()) }), h("offset", 1)); }]),
  "set of an array-like, from 0": row(["offset", "v1"], [function (a) { a.set(like({ length: 2, 0: n(8)(), 1: h("v1", n(9)()) }), h("offset", 0)); }, function (v) { M.set(v, like({ length: 2, 0: n(8)(), 1: h("v1", n(9)()) }), h("offset", 0)); }]),
  "set of a view of the buffer": row(["offset"], [function (a) { a.set(a.subarray(0, 2), h("offset", 1)); }, function (v) { M.set(v, M.subarray({ k: v.k, m: v.m, o: v.o, n: v.n }, 0, 2), h("offset", 1)); }]),
  "set of bytes of the buffer": row(["offset"], [function (a) { a.set(big ? new BigInt64Array(a.buffer, 0, 2) : new Uint8Array(a.buffer, 1, 2), h("offset", 0)); }, function (v) { M.set(v, big ? viewOf(5, v.m, 0, 2) : viewOf(0, v.m, 1, 2), h("offset", 0)); }]),
  "set of itself, too long": row(["offset"], [function (a) { a.set(a, h("offset", 1)); }, function (v) { M.set(v, v, h("offset", 1)); }]),
  "slice": row(["start", "end"], call("slice", e2("start", 1), e2("end", 3))),
  "slice, a species": row(["start", "end", "species"], call("slice", e2("start", 1), e2("end", 9)), plain),
  "slice, nothing": row(["start", "end", "species"], call("slice", e2("start", 2), e2("end", 2)), plain),
  "slice, onto itself": row(["start", "species"], call("slice", e2("start", 0), 2), onto),
  "slice, onto itself in another type": row(["start", "species"], call("slice", e2("start", 0), 2), across),
  "subarray": row(["start", "end"], call("subarray", e2("start", 1), e2("end", 3))),
  "subarray, to the end": row(["start"], call("subarray", e2("start", 1))),
  "subarray, a species": row(["start", "end", "species"], call("subarray", e2("start", 1), e2("end", 3)), plain),
  "subarray, a species, to the end": row(["start", "species"], call("subarray", e2("start", 1)), plain),
  "sort": row(["compare"], [function (a) { return a.sort(comparing); }, function (v) { return M.sort(v, comparing); }]),
  "toReversed": row([""], call("toReversed")),
  "toSorted": row(["compare"], [function (a) { return a.toSorted(comparing); }, function (v) { return M.toSorted(v, comparing); }]),
  "with": row(["index", "value"], call("with", e2("index", 0), e("value", 7))),
  "with, the last": row(["index", "value"], call("with", e2("index", -1), e("value", 7))),
  "with, past the end": row(["index", "value"], call("with", e2("index", 9), e("value", 7))),
  "every": row(["call0", "call1", "call2"], calling("every", visit(function (x) { return true; }))),
  "every, one fails": row(["call0"], calling("every", visit(not1))),
  "some": row(["call0", "call1", "call2"], calling("some", visit(never))),
  "some, one passes": row(["call0"], calling("some", visit(big1))),
  "forEach": row(["call0", "call2"], calling("forEach", visit(never))),
  "find": row(["call0", "call1"], calling("find", visit(function (x, k) { return k === 1; }))),
  "find, none": row(["call0", "call2"], calling("find", visit(never))),
  "findIndex": row(["call0"], calling("findIndex", visit(function (x, k) { return x === undefined || k === 2; }))),
  "findLast": row(["call2", "call1"], calling("findLast", visit(function (x, k) { return k === 0; }))),
  "findLastIndex": row(["call2", "call1"], calling("findLastIndex", visit(function (x, k) { return x === undefined || k === 0; }))),
  "findLastIndex, none": row(["call2"], calling("findLastIndex", visit(never))),
  "map": row(["call0", "call1", "call2"], calling("map", visit(plus))),
  "map, a species": row(["species", "call0", "result1"], calling("map", visit(convertible)), plain),
  "map, onto itself": row(["species", "call0", "result0", "result1"], calling("map", visit(function (x, k) { return k < 2 ? convertible(x, k) : n(k)(); })), across),
  "filter": row(["call0", "call1", "call2"], calling("filter", visit(not1))),
  "filter, a species": row(["call0", "species"], calling("filter", visit(not1)), plain),
  "reduce": row(["call1", "call2"], calling("reduce", folding)),
  "reduce, from a value": row(["call0", "call2"], calling("reduce", folding, "s")),
  "reduceRight": row(["call1", "call0"], calling("reduceRight", folding)),
  "reduceRight, from a value": row(["call2", "call1"], calling("reduceRight", folding, "s")),
  "toLocaleString": row(["locale0", "locale1"], local(calling("toLocaleString"))),
  "keys": row(["step0", "step1", "step3", "step5"], stepping("keys")),
  "values": row(["step0", "step1", "step3", "step5"], stepping("values")),
  "entries": row(["step0", "step2", "step4"], stepping("entries")),
  "a DataView's get": row(["index"], viewing(function (d, name, at, w) { return d["get" + name](h("index", w), true); }, function (d, k, at, w) { return access(d, k, h("index", w), true); })),
  "a DataView's get, at its end": row(["index"], viewing(function (d, name, at, w) { return d["get" + name](h("index", at)); }, function (d, k, at) { return access(d, k, h("index", at), false); })),
  "a DataView's set": row(["index", "value"], viewing(function (d, name, at, w) { return d["set" + name](h("index", w), e("value", 7)(), true); }, function (d, k, at, w) { return access(d, k, h("index", w), true, e("value", 7)()); })),
  "a DataView's set, at its end": row(["index", "value"], viewing(function (d, name, at, w) { return d["set" + name](h("index", at), e("value", 7)()); }, function (d, k, at) { return access(d, k, h("index", at), false, e("value", 7)()); })),
  "new DataView": row(["offset", "length", "prototype"], [function (a) { return extent(Reflect.construct(DataView, [a.buffer, h("offset", 1), h("length", a.BYTES_PER_ELEMENT * 2)], spy(DataView))); },
    function (v) { return extent(dataView(v.m, h("offset", 1), h("length", W[v.k] * 2))); }]),
  "new DataView, to the end": row(["offset", "prototype"], [function (a) { return extent(Reflect.construct(DataView, [a.buffer, h("offset", a.BYTES_PER_ELEMENT * 3)], spy(DataView))); },
    function (v) { return extent(dataView(v.m, h("offset", W[v.k] * 3))); }]),
  "from an array-like": row(["getlength", "construct", "get1", "v1", "map1", "map2", "get3"], from(mapper, false)),
  "from an array-like that changes": row(["construct", "map0", "map2"], from(ahead, false)),
  "from an iterable": row(["next1", "construct", "map0", "map1", "v2"], from(mapper, true)),
  "from an iterable that changes": row(["next3", "map1"], from(ahead, true)),
  "of": row(["construct", "v1", "v2"], [function (a) { return TA.of.call(function () { hit("construct"); return a; }, n(4)(), e("v1", 5)(), e("v2", 6)()); },
    function (v) { hit("construct"); if (valid(v) < 3) fail("TypeError"); put(v, 0, n(4)()); put(v, 1, e("v1", 5)()); put(v, 2, e("v2", 6)()); return v; }]),
  "new, of the buffer": row(["prototype", "offset", "length"], [function (a) { return Reflect.construct(a.constructor, [a.buffer, h("offset", a.BYTES_PER_ELEMENT), h("length", 2)], spy(a.constructor)); },
    function (v) { hit("prototype"); return viewOf(v.k, v.m, h("offset", W[v.k]), h("length", 2)); }]),
  "new, of the buffer to its end": row(["prototype", "offset"], [function (a) { return Reflect.construct(a.constructor, [a.buffer, h("offset", a.BYTES_PER_ELEMENT)], spy(a.constructor)); },
    function (v) { hit("prototype"); return viewOf(v.k, v.m, h("offset", W[v.k])); }]),
  "new, of the typed array": row(["prototype"], [function (a) { return Reflect.construct(a.constructor, [a], spy(a.constructor)); },
    function (v) { hit("prototype"); var len = valid(v), a = make(v.k, len); for (var k = 0; k < len; k++) put(a, k, get(v, k)); return a; }]),
  "new, of an array-like that reads the typed array": row(["get0", "get1"], [function (a) { return new a.constructor(reads(function (k) { return a[k]; })); },
    function (v) { var a = make(v.k, 3), r = reads(function (k) { return get(v, k); }); for (var k = 0; k < 3; k++) put(a, k, r[k]); return a; }])
};
// An accessor of a DataView where the typed array is. The clamped type has none; its bytes are read as the plain one's.
function viewing(real, model) {
  return [function (a) { return real(a.follows ? new DataView(a.buffer, a.byteOffset) : new DataView(a.buffer, a.byteOffset, a.byteLength), a.constructor.name.split("Clamped").join("").split("Array").join(""), a.byteLength - a.BYTES_PER_ELEMENT, a.BYTES_PER_ELEMENT); },
    function (v) { return model({ m: v.m, o: v.o, bytes: v.n === null ? null : v.n * W[v.k] }, v.k === 1 ? 0 : v.k, length(v) * W[v.k] - W[v.k], W[v.k]); }];
}
function extent(d) { return d.m ? d.o + "+" + room(d) : d.byteOffset + "+" + d.byteLength; }
function e2(name, value) { return function () { return h(name, value); }; } // an index or a string, never a BigInt
function spy(D) { return new Proxy(D, { get: function (t, k) { if (k === "prototype") hit("prototype"); return t[k]; } }); }
function reads(f) { return { length: 3, get 0() { hit("get0"); return f(0); }, get 1() { hit("get1"); return f(1); }, get 2() { return f(2); } }; }

/* ---- The axes ---- */

var ACTIONS = { // of a buffer whose elements have w bytes: what is done to the engine's, and to the model's
  "nothing": function () { return []; }, "detach": function () { return [-1]; }, "shrink to 0": function () { return [0]; }, "shrink inside": function (w) { return [2 * w]; },
  "shrink to a part": function (w) { return [w > 1 ? 2 * w + w / 2 : 1]; }, "shrink and grow back": function (w) { return [w, 4 * w]; }, "grow": function (w) { return [6 * w]; }
};
var VIEWS = { // offset and length in elements
  "fixed": [0, 4], "following": [0, undefined], "following from 1": [1, undefined], "fixed at the end": [1, 3]
};
function shown(x) { return Object.is(x, -0) ? "-0" : typeof x + String(x); }
function show(r) { // of either side
  if (r === null || typeof r !== "object") return shown(r);
  var out = [], len = r.m ? length(r) : r.length, k;
  for (k = 0; k < len; k++) out.push(shown(r.m ? get(r, k) : r[k]));
  return (r.m ? W[r.k] + " " + (len < 0 ? 0 : len) : r.BYTES_PER_ELEMENT + " " + len) + "[" + out.join() + "]";
}
function end(f, bytes) { // the answer or the error, what ran, and the buffer after it
  var r;
  log = "";
  try { r = show(f()); } catch (x) { if (!(x instanceof ModelError) && !(x instanceof TypeError) && !(x instanceof RangeError)) throw x; r = x.name; }
  var b = bytes();
  return log + "> " + r + " " + (b === null ? "detached" : b.join());
}
function realBytes(b) { return function () { return b.detached ? null : Array.from({ length: b.byteLength }, function (_, i) { return this[i]; }, new Uint8Array(b)); }; }

var cells = 0, wrong = [], fired = {};
Object.keys(ROWS).forEach(function (name) {
  var r = ROWS[name];
  for (var k = 0; k < W.length; k++) {
    big = k === 5;
    Object.keys(VIEWS).forEach(function (view) {
      r.hooks.forEach(function (hook) {
        Object.keys(ACTIONS).forEach(function (action) {
          if (hook === "" && action !== "nothing") return;
          var w = W[k], steps = ACTIONS[action](w), at = VIEWS[view], i;
          var buffer = new ArrayBuffer(4 * w, { maxByteLength: 8 * w }), all = new C[k](buffer), m = { b: [], max: 8 * w }, whole = { k: k, m: m, o: 0, n: null };
          resize(m, 4 * w);
          for (i = 0; i < 4; i++) { all[i] = n([3, 1, 200, 3][i])(); put(whole, i, n([3, 1, 200, 3][i])()); }
          var a = at[1] === undefined ? new C[k](buffer, at[0] * w) : new C[k](buffer, at[0] * w, at[1]), v = { k: k, m: m, o: at[0] * w, n: at[1] === undefined ? null : at[1] };
          a.follows = at[1] === undefined;
          if (r.before) { r.before[0](a); r.before[1](v); }
          armed = hook;
          act = function () { steps.forEach(function (s) { if (s < 0) buffer.transfer(); else buffer.resize(s); }); };
          var real = end(function () { return r.real(a); }, realBytes(buffer));
          if (armed === null) fired[name + " | " + hook] = true;
          armed = hook;
          act = function () { steps.forEach(function (s) { if (s < 0) m.b = null; else resize(m, s); }); };
          var model = end(function () { return r.model(v); }, function () { return m.b; });
          cells++;
          if (real !== model) wrong.push(name + " | " + C[k].name + " | " + view + " | " + hook + " | " + action + "\n  engine " + real + "\n  model  " + model);
        });
      });
    });
  }
});
if (wrong.length) throw new Error(wrong.length + " of " + cells + " cells are wrong:\n" + wrong.slice(0, 12).join("\n"));
Object.keys(ROWS).forEach(function (name) {
  ROWS[name].hooks.forEach(function (hook) { if (hook !== "" && !fired[name + " | " + hook]) throw new Error("no such step: " + name + " | " + hook); });
});
if (cells < 26000) throw new Error("only " + cells + " cells ran");
