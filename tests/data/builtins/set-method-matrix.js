// The seven set methods (clauses 24.2.4.5, 24.2.4.9 to 24.2.4.12, 24.2.4.15 and 24.2.4.16) with each place where the other operand
// runs a program's code as a hook that changes the receiver there: removes from it, removes and adds again, empties it, adds
// to it, throws. What is expected comes from a model: the steps of each clause over [[SetData]] as the edition has it, a list whose
// removed elements are left in place as "empty". No Set is in the model.
var EMPTY = {};
function same(x, y) { return x === y || (x !== x && y !== y); }
function plus(x) { return x === 0 ? 0 : x; }

/* ---- [[SetData]], and the methods an action uses ---- */
function Data(from) { this.list = from.slice(); }
Data.prototype = {
  index: function (v) {
    for (var i = 0; i < this.list.length; i++) if (this.list[i] !== EMPTY && same(this.list[i], v)) return i;
    return -1;
  },
  has: function (v) { return this.index(plus(v)) >= 0; },
  add: function (v) { if (!this.has(v)) this.list.push(plus(v)); },
  "delete": function (v) { var i = this.index(plus(v)); if (i >= 0) this.list[i] = EMPTY; },
  clear: function () { for (var i = 0; i < this.list.length; i++) this.list[i] = EMPTY; },
  count: function () { return this.list.filter(function (e) { return e !== EMPTY; }).length; }
};

/* ---- The clauses ---- */
function raise(name) { throw { name: name }; }
function setRecord(other) {
  var size = +other.size;
  if (size !== size) raise("TypeError");
  size = Math.trunc(size);
  if (size < 0) raise("RangeError");
  var has = other.has;
  if (typeof has !== "function") raise("TypeError");
  var keys = other.keys;
  if (typeof keys !== "function") raise("TypeError");
  return { object: other, size: size, has: has, keys: keys };
}
function eachKey(record, before, f) { // GetIteratorFromMethod and IteratorStepValue; `f` answers true to close the iterator
  var it = Reflect.apply(record.keys, record.object, []);
  if (Object(it) !== it) raise("TypeError");
  var next = it.next;
  before();
  for (;;) {
    var r = Reflect.apply(next, it, []);
    if (Object(r) !== r) raise("TypeError");
    if (r.done) return;
    if (f(r.value)) {
      var close = it.return;
      if (close !== undefined && close !== null && Object(Reflect.apply(close, it, [])) !== Object(close)) { /* any object will do */ }
      return;
    }
  }
}
function eachElement(O, record, f) { // the walk of the receiver, whose end moves while it goes
  for (var i = 0; i < O.list.length; i++) {
    var e = O.list[i];
    if (e !== EMPTY && f(e, !!Reflect.apply(record.has, record.object, [e]))) return true;
  }
  return false;
}
var model = {
  union: function (O, r) {
    var result;
    eachKey(r, function () { result = new Data(O.list); }, function (k) { result.add(k); });
    return result;
  },
  intersection: function (O, r) {
    var result = new Data([]);
    if (O.count() <= r.size) eachElement(O, r, function (e, inOther) { if (inOther) result.add(e); });
    else eachKey(r, function () {}, function (k) { if (O.has(k)) result.add(k); });
    return result;
  },
  difference: function (O, r) {
    var result = new Data(O.list);
    if (O.count() <= r.size) {
      for (var i = 0, n = result.list.length; i < n; i++) {
        if (result.list[i] !== EMPTY && Reflect.apply(r.has, r.object, [result.list[i]])) result.list[i] = EMPTY;
      }
    } else eachKey(r, function () {}, function (k) { result.delete(k); });
    return result;
  },
  symmetricDifference: function (O, r) {
    var result;
    eachKey(r, function () { result = new Data(O.list); }, function (k) { if (O.has(k)) result.delete(k); else result.add(k); });
    return result;
  },
  isSubsetOf: function (O, r) {
    return O.count() > r.size ? false : !eachElement(O, r, function (e, inOther) { return !inOther; });
  },
  isSupersetOf: function (O, r) {
    if (O.count() < r.size) return false;
    var all = true;
    eachKey(r, function () {}, function (k) { all = O.has(k); return !all; });
    return all;
  },
  isDisjointFrom: function (O, r) {
    if (O.count() <= r.size) return !eachElement(O, r, function (e, inOther) { return inOther; });
    var none = true;
    eachKey(r, function () {}, function (k) { none = !O.has(k); return !none; });
    return none;
  }
};

/* ---- The other operand: what it does is written down, and at the event `at` the action is done to the receiver ---- */
var actions = {
  nothing: function () {},
  removeAll: function (s) { s.delete(1); s.delete(2); s.delete(3); s.delete(4); },
  again: function (s) { s.delete(1); s.add(1); s.delete(3); s.add(3); },
  clear: function (s) { s.clear(); },
  refill: function (s) { s.clear(); s.add(3); s.add(7); },
  more: function (s) { s.add(5); s.add(6); s.add(-0); },
  fail: function () { throw { name: "thrown" }; }
};
function run(receiver, elements, size, keys, at, action, call, elementsOf) {
  var log = [];
  function hit(name) {
    log.push(name);
    if (log.length === at) action(receiver);
  }
  var other = {
    get size() { hit("size"); return { valueOf: function () { hit("valueOf"); return size; } }; },
    get has() {
      hit("get has");
      return function (v) { hit("has " + String(v) + (Object.is(v, -0) ? "-" : "") + (this === other) + arguments.length); return keys.some(function (k) { return same(k, v); }); };
    },
    get keys() {
      hit("get keys");
      return function () {
        hit("keys" + (this === other) + arguments.length);
        var i = 0;
        return {
          get next() {
            hit("get next");
            return function () {
              hit("next");
              return { get done() { hit("done"); return i === keys.length; }, get value() { hit("value"); return keys[i++]; } };
            };
          },
          get return() { hit("get return"); return function () { hit("return"); return {}; }; }
        };
      };
    }
  };
  var answer;
  try {
    answer = call(other);
    answer = typeof answer === "boolean" ? String(answer) : elementsOf(answer);
  } catch (e) {
    answer = "threw " + e.name;
  }
  return { events: log.length, text: log.join() + " | " + answer + " | " + elementsOf(receiver) };
}
function text(list) { return "{" + list.map(function (e) { return Object.is(e, -0) ? "-0" : String(e); }).join() + "}"; }
function ofModel(d) { return text(d.list.filter(function (e) { return e !== EMPTY; })); }
function ofSet(s) { var list = []; s.forEach(function (v) { list.push(v); }); return text(list); }

var ran = 0, wrong = [];
[[1, 2, 3, 4], [], [NaN, 0, "a"]].forEach(function (elements) {
  [[1, 2, 3, 4, 5], [], [-0, NaN, "b", -0], [9, 1, 9, 1, 3]].forEach(function (keys) {
    [0, 100, keys.length, 2.5, Infinity, -0.5, -1, NaN].forEach(function (size, plain) {
      Object.keys(model).forEach(function (name) {
        Object.keys(actions).forEach(function (which) {
          // The first two sizes take each way of every method.
          if (which !== "nothing" && (plain > 1 || elements.length === 0)) return;
          for (var at = which === "nothing" ? 0 : 1, events = 0; at <= events || at < 2; at++) {
            var data = new Data(elements), set = new Set(elements);
            var want = run(data, elements, size, keys, at, actions[which], function (o) { return model[name](data, setRecord(o)); }, ofModel);
            var got = run(set, elements, size, keys, at, actions[which], function (o) { return set[name](o); }, ofSet);
            events = want.events;
            ran++;
            if (want.text !== got.text && wrong.length < 5) {
              wrong.push([name, text(elements), text(keys), size, which, at].join(" ") + "\n  want " + want.text + "\n  got  " + got.text);
            }
            if (which === "nothing") break;
          }
        });
      });
    });
  });
});
if (wrong.length !== 0) throw new Error(wrong.join("\n"));
if (ran < 5000) throw new Error("only " + ran + " runs");
