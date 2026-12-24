// Map and Set (clauses 24.1 and 24.2) under sequences of calls drawn by a generator, with iterators open all the while, against a
// model: the edition's list, whose removed entries stay in place as holes and which an iterator walks by position.
var seed = 7;
function random(n) { seed = seed * 48271 % 2147483647; return seed % n; }
function same(x, y) { return x === y || (x !== x && y !== y); }

var rope = "", object = {}, callee = function () {}, symbol = Symbol("s");
for (var i = 0; i < 40; i++) rope += "ab" + i;
var pool = [0, -0, 1, -1, 1.5, NaN, 0 / 0, Infinity, 2147483648, "", "a", "1", rope, rope.slice(0), "ab" + rope.slice(2), 1n, 2n ** 80n, 2n ** 80n,
  -(2n ** 80n), 0n, true, false, null, undefined, object, {}, callee, symbol, Symbol.iterator, Symbol.for("x"), [1], "\u0100", "a\u0100".slice(1)];
for (i = 0; i < 60; i++) pool.push(i * 7, "k" + i);

function Model() { this.list = []; }
Model.prototype = {
  at: function (k) {
    for (var i = 0; i < this.list.length; i++) if (this.list[i] !== null && same(this.list[i][0], k)) return i;
    return -1;
  },
  get: function (k) { var i = this.at(k); return i < 0 ? undefined : this.list[i][1]; },
  has: function (k) { return this.at(k) >= 0; },
  set: function (k, v) { var i = this.at(k); if (i < 0) this.list.push([k === 0 ? 0 : k, v]); else this.list[i][1] = v; },
  getOrInsert: function (k, v) { if (!this.has(k)) this.set(k, v); return this.get(k); },
  "delete": function (k) { var i = this.at(k); if (i < 0) return false; this.list[i] = null; return true; },
  clear: function () { for (var i = 0; i < this.list.length; i++) this.list[i] = null; },
  size: function () { return this.list.filter(function (e) { return e !== null; }).length; },
  walk: function (kind) { return { model: this, kind: kind, at: 0 }; }
};
function step(w) { // CreateMapIterator's closure
  while (w.model !== null) {
    if (w.at >= w.model.list.length) { w.model = null; break; }
    var e = w.model.list[w.at++];
    if (e !== null) return w.kind === "keys" ? [e[0]] : w.kind === "values" ? [e[1]] : [e[0], e[1]];
  }
  return null;
}
function check(ok, what) { if (!ok) throw new Error(what + " of " + (map ? "Map" : "Set") + " after " + done + " calls"); }
function agree(got, want, what) { check(same(got, want) && (got !== 0 || 1 / got === 1 / want), what); }

var map, done;
[true, false].forEach(function (isMap) {
  map = isMap;
  for (var round = 0; round < 9; round++) {
    done = 0;
    var c = isMap ? new Map() : new Set(), m = new Model(), walks = [], range = [4, 20, pool.length][round % 3];
    for (; done < 250; done++) {
      var k = pool[random(range) + (range === pool.length ? 0 : random(pool.length - range + 1))], v = isMap ? done : k === 0 ? 0 : k;
      switch (random(12)) {
        case 0: case 1: case 2: case 3:
          check((isMap ? c.set(k, v) : c.add(k)) === c, "the answer of an insertion");
          if (isMap || !m.has(k)) m.set(k, v);
          break;
        case 4: case 5: case 6:
          agree(c.delete(k), m.delete(k), "delete");
          break;
        case 7:
          agree(c.has(k), m.has(k), "has");
          if (isMap) agree(c.get(k), m.get(k), "get");
          break;
        case 8:
          if (isMap) agree(c.getOrInsert(k, v), m.getOrInsert(k, v), "getOrInsert");
          break;
        case 9:
          if (random(20) === 0) { c.clear(); m.clear(); }
          break;
        case 10:
          var kind = ["keys", "values", "entries"][random(3)];
          walks.push([c[kind](), m.walk(kind)]);
          if (walks.length > 6) walks.shift();
          break;
        case 11:
          for (var w = 0; w < walks.length; w++) {
            var want = step(walks[w][1]), got = walks[w][0].next(), pair = walks[w][1].kind === "entries";
            agree(got.done, want === null, "done");
            if (want === null) agree(got.value, undefined, "the value at the end");
            else if (pair) {
              agree(got.value.length, 2, "an entry's length");
              agree(got.value[0], want[0], "an entry's key");
              agree(got.value[1], want[1], "an entry's value");
            } else agree(got.value, want[0], "an iterator's value");
          }
          break;
      }
      agree(c.size, m.size(), "size");
    }
    var left = m.list.filter(function (e) { return e !== null; }), n = 0;
    c.forEach(function (value, key, whole) {
      agree(key, left[n][0], "forEach's key");
      agree(value, left[n][1], "forEach's value");
      check(whole === c && this === object, "forEach's third argument and this");
      n++;
    }, object);
    agree(n, left.length, "forEach's calls");
    [new c.constructor(c), new c.constructor([...c]), new c.constructor(c.entries !== undefined && isMap ? c.entries() : c.values())].forEach(function (copy) {
      var a = [...copy].flat(), b = [...c].flat();
      agree(a.length, b.length, "a copy's size");
      a.forEach(function (x, i) { agree(x, b[i], "a copy's entry"); });
    });
  }
});
