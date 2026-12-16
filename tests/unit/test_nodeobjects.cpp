/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */


// The Node differential of the object model (CAP-12): generated sequences of
// operations on a pool of objects, written as JavaScript programs that run in
// the pinned Node (V8), with the trace the reference model says they print.
// tools/check-node-objects.py runs them and compares line by line; a line that
// differs is classified in tests/data-node-object-differences.tsv or fails the
// gate. The reference model is the one the engine is held to by test_objdiff,
// so a line the engine and the model agree on and Node does not is a point
// where V8 differs from the specification's clauses, or this library's reading
// of them is wrong, and which it is gets decided and written down.
//
// Without GLECMA_NODE_OBJECT_DIR the test checks the generator: the programs
// it makes are deterministic, every program prints as many lines as it states
// expectations, and each operation of the set appears. With the variable set
// (by `make check-node-objects`) it writes NNNN.js, NNNN.expected and
// NNNN.ops (one line per output line naming the operation) there,
// GLECMA_NODE_OBJECT_COUNT of them (default 300).

#include "../objdiff.h"

#include <cstdlib>
#include <fstream>
#include <map>
#include <set>

using namespace glecma_test;
using namespace glecma_objdiff;

namespace {

const char * const key_js[KEYS] = {"'a'", "'b'", "'c'", "'constructor'", "'length'", "'x'", "'0'", "'1'", "'2'", "'3'",
    "'7'", "'100'", "'4294967294'", "'4294967295'", "'9007199254740991'", "SYM"};

struct Program {
  std::string js;
  std::vector<std::string> expected;
  std::vector<std::string> ops;
  std::set<std::string> kinds;
};

std::string show(const MV & v) {
  switch (v.kind) {
    case MV::NUM: return "n" + std::to_string(v.n);
    case MV::UNDEF: return "u";
    case MV::TRUE_: return "t";
    case MV::FALSE_: return "f";
    case MV::OBJ: return "o" + std::to_string(v.obj);
    case MV::STR: return "s:" + v.s;
  }
  return "?";
}

std::string value_js(const MV & v) {
  switch (v.kind) {
    case MV::NUM: return std::to_string(v.n);
    case MV::UNDEF: return "undefined";
    case MV::TRUE_: return "true";
    case MV::FALSE_: return "false";
    case MV::OBJ: return "O[" + std::to_string(v.obj) + "]";
    case MV::STR: return "'" + v.s + "'";
  }
  return "undefined";
}

// A getter or a setter position: the function that stands for object i.
std::string fn_js(const MV & v, const char * table) {
  return v.kind == MV::OBJ ? std::string(table) + "[" + std::to_string(v.obj) + "]" : "undefined";
}

std::string bool_s(bool b) {
  return b ? "t" : "f";
}

std::string show_prop(const MProp * p) {
  if (p == nullptr) {
    return "-";
  }
  std::string e = std::string(p->e ? "e" : "") + (p->c ? "c" : "");
  if (p->accessor) {
    return "acc " + (p->get.kind == MV::OBJ ? "G" + std::to_string(p->get.obj) : std::string("u")) + " " +
           (p->set.kind == MV::OBJ ? "S" + std::to_string(p->set.obj) : std::string("u")) + " " + e;
  }
  MV v = p->lazy ? MV{MV::STR, 0, -1, std::to_string(p->arg)} : p->value;
  return "data " + show(v) + " " + (p->w ? "w" : "") + e;
}

// The key listing the model expects: array indices ascending, then strings
// in creation order, then symbols.
std::string model_keys(Model & m, int o) {
  const int kind[KEYS] = {1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2};
  std::string out;
  for (int pass = 0; pass < 3; pass++) {
    std::vector<int> group;
    for (const MProp & p : m.objs[o].props) {
      if (kind[p.key] == pass) {
        group.push_back(p.key);
      }
    }
    if (pass == 0) {
      std::sort(group.begin(), group.end());
    }
    for (int k : group) {
      out += (out.empty() ? "" : ",") + std::to_string(k);
    }
  }
  return out;
}

const char * const preamble = R"(
const out = [];
const SYM = Symbol('sym');
const K = ['a', 'b', 'c', 'constructor', 'length', 'x', '0', '1', '2', '3', '7', '100', '4294967294', '4294967295',
  '9007199254740991', SYM];
const O = [];
const Fg = [], Fs = [];
let setterCalled = -1;
for (let i = 0; i < POOL; i++) {
  Fg[i] = function () { return { getter: i }; };
  Fs[i] = function (v) { setterCalled = i; };
}
function ix(v) { return O.indexOf(v); }
function show(v) {
  if (v === undefined) return 'u';
  if (v === true) return 't';
  if (v === false) return 'f';
  if (typeof v === 'number') return 'n' + v;
  if (typeof v === 'string') return 's:' + v;
  if (v !== null && typeof v === 'object' && 'getter' in v) return 'G' + v.getter;
  if (typeof v === 'function') {
    const g = Fg.indexOf(v); if (g >= 0) return 'G' + g;
    const s = Fs.indexOf(v); if (s >= 0) return 'S' + s;
  }
  return 'o' + ix(v);
}
function fnshow(f) {
  if (f === undefined) return 'u';
  const g = Fg.indexOf(f); if (g >= 0) return 'G' + g;
  return 'S' + Fs.indexOf(f);
}
function prop(o, k) {
  const d = Reflect.getOwnPropertyDescriptor(o, k);
  if (d === undefined) return '-';
  const f = (d.enumerable ? 'e' : '') + (d.configurable ? 'c' : '');
  if ('get' in d) return 'acc ' + fnshow(d.get) + ' ' + fnshow(d.set) + ' ' + f;
  return 'data ' + show(d.value) + ' ' + (d.writable ? 'w' : '') + f;
}
function keys(o) { return Reflect.ownKeys(o).map((k) => K.indexOf(k)).join(','); }
)";

Program generate(uint32_t seed, int steps, int pool) {
  std::mt19937 rng(seed);
  Program p;
  Model m;
  auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<uint32_t>(n)); };
  auto coin = [&]() { return (rng() & 1u) != 0; };
  auto random_value = [&]() {
    switch (pick(5)) {
      case 0: return undef_v();
      case 1: { MV v; v.kind = coin() ? MV::TRUE_ : MV::FALSE_; return v; }
      case 2: return obj_v(pick(pool));
      default: return num_v(pick(1000) - 100);
    }
  };
  std::string body;
  auto emit = [&](const std::string & op, const std::string & js, const std::string & expect) {
    body += "out.push(" + js + ");\n";
    p.expected.push_back(expect);
    p.ops.push_back(op);
    p.kinds.insert(op.substr(0, op.find(' ')));
  };
  body += "for (let i = 0; i < POOL; i++) O[i] = Object.create(null);\n";
  // The pool's prototypes, as the differential makes them.
  for (int i = 0; i < pool; i++) {
    MObj mo;
    mo.proto = i == 0 ? -1 : pick(i + 1) - 1;
    m.objs.push_back(mo);
    if (mo.proto >= 0) {
      body += "Reflect.setPrototypeOf(O[" + std::to_string(i) + "], O[" + std::to_string(mo.proto) + "]);\n";
    }
  }
  for (int step = 0; step < steps; step++) {
    int o = pick(pool), k = pick(KEYS), op = pick(100);
    std::string oj = "O[" + std::to_string(o) + "]", kj = "K[" + std::to_string(k) + "]";
    std::string name = " o" + std::to_string(o) + " k" + std::to_string(k);
    if (op < 24) {
      MDesc d;
      bool accessor = pick(4) == 0;
      if (accessor) {
        d.hg = coin();
        d.hs = coin() || !d.hg;
        d.get = coin() ? obj_v(pick(pool)) : undef_v();
        d.set = coin() ? obj_v(pick(pool)) : undef_v();
      } else if (pick(6) != 0) {
        d.hv = coin() || pick(3) != 0;
        d.hw = coin();
        d.value = random_value();
        d.w = pick(4) != 0;
      }
      d.he = coin();
      d.e = coin();
      d.hc = coin();
      d.c = pick(4) != 0;
      std::string desc = "{";
      auto add = [&](const std::string & s) { desc += (desc.size() > 1 ? ", " : "") + s; };
      if (d.hv) add("value: " + value_js(d.value));
      if (d.hw) add(std::string("writable: ") + (d.w ? "true" : "false"));
      if (d.hg) add("get: " + fn_js(d.get, "Fg"));
      if (d.hs) add("set: " + fn_js(d.set, "Fs"));
      if (d.he) add(std::string("enumerable: ") + (d.e ? "true" : "false"));
      if (d.hc) add(std::string("configurable: ") + (d.c ? "true" : "false"));
      desc += "}";
      bool ok = m.define(o, k, d);
      emit("define" + name, "show(Reflect.defineProperty(" + oj + ", " + kj + ", " + desc + "))", bool_s(ok));
    } else if (op < 29) {
      int32_t arg = pick(100000);
      uint32_t attrs = static_cast<uint32_t>(pick(8));
      bool want = m.objs[o].find(k) == nullptr && m.objs[o].ext;
      if (want) {
        MProp q;
        q.key = k;
        q.lazy = true;
        q.arg = arg;
        q.w = attrs & GLECMA_ATTR_WRITABLE;
        q.e = attrs & GLECMA_ATTR_ENUMERABLE;
        q.c = attrs & GLECMA_ATTR_CONFIGURABLE;
        m.objs[o].props.push_back(q);
      }
      emit("lazy" + name,
          "(Object.hasOwn(" + oj + ", " + kj + ") || !Object.isExtensible(" + oj + ") ? 'f' : (Reflect.defineProperty(" + oj +
              ", " + kj + ", {value: '" + std::to_string(arg) + "', writable: " + (attrs & GLECMA_ATTR_WRITABLE ? "true" : "false") +
              ", enumerable: " + (attrs & GLECMA_ATTR_ENUMERABLE ? "true" : "false") + ", configurable: " +
              (attrs & GLECMA_ATTR_CONFIGURABLE ? "true" : "false") + "}), 't'))",
          bool_s(want));
    } else if (op < 38) {
      bool ok = m.del(o, k);
      emit("delete" + name, "show(Reflect.deleteProperty(" + oj + ", " + kj + "))", bool_s(ok));
    } else if (op < 54) {
      int receiver = pick(4) == 0 ? pick(pool) : o;
      bool primitive = pick(20) == 0;
      MV v = random_value();
      bool setter = false;
      bool ok = m.set(o, k, v, primitive ? -1 : receiver, &setter);
      std::string rj = primitive ? "1" : "O[" + std::to_string(receiver) + "]";
      std::string expect = setter ? "setter" : bool_s(ok);
      emit("set" + name + " r" + (primitive ? std::string("-1") : std::to_string(receiver)),
          "(setterCalled = -1, (r => setterCalled >= 0 ? 'setter' : show(r))(Reflect.set(" + oj + ", " + kj + ", " +
              value_js(v) + ", " + rj + ")))",
          expect);
    } else if (op < 64) {
      bool getter = false;
      MV v = m.get(o, k, &getter);
      emit("get" + name, "show(Reflect.get(" + oj + ", " + kj + ", " + oj + "))",
          getter ? "G" + std::to_string(v.obj) : show(v));
    } else if (op < 69) {
      emit("has" + name, "show(Reflect.has(" + oj + ", " + kj + "))", bool_s(m.has(o, k)));
    } else if (op < 76) {
      m.materialize(o, k);
      emit("own" + name, "prop(" + oj + ", " + kj + ")", show_prop(m.objs[o].find(k)));
    } else if (op < 82) {
      int pr = pick(pool + 1) - 1;
      bool ok = m.set_proto(o, pr);
      emit("proto o" + std::to_string(o) + " " + std::to_string(pr),
          "show(Reflect.setPrototypeOf(" + oj + ", " + (pr < 0 ? std::string("null") : "O[" + std::to_string(pr) + "]") + "))",
          bool_s(ok));
    } else if (op < 84) {
      m.objs[o].ext = false;
      emit("prevent o" + std::to_string(o), "show(Reflect.preventExtensions(" + oj + "))", "t");
    } else if (op < 86) {
      bool frozen = coin();
      for (int key = 0; key < KEYS; key++) {
        m.materialize(o, key);
      }
      m.integrity(o, frozen);
      emit(std::string(frozen ? "freeze" : "seal") + " o" + std::to_string(o),
          std::string("(Object.") + (frozen ? "freeze" : "seal") + "(" + oj + "), 't')", "t");
    } else if (op < 90) {
      bool frozen = coin();
      // IsFrozen/IsSealed consult properties without materializing a lazy one:
      // a lazy slot is a data property with the attributes it was made with.
      emit(std::string(frozen ? "isfrozen" : "issealed") + " o" + std::to_string(o),
          std::string("show(Object.") + (frozen ? "isFrozen" : "isSealed") + "(" + oj + "))",
          bool_s(m.test_integrity(o, frozen)));
    } else {
      emit("keys o" + std::to_string(o), "keys(" + oj + ")", model_keys(m, o));
    }
  }
  // The whole state at the end.
  for (int o = 0; o < pool; o++) {
    for (int k = 0; k < KEYS; k++) {
      m.materialize(o, k);
      emit("dump o" + std::to_string(o) + " k" + std::to_string(k),
          "prop(O[" + std::to_string(o) + "], K[" + std::to_string(k) + "])", show_prop(m.objs[o].find(k)));
    }
    emit("dump keys o" + std::to_string(o), "keys(O[" + std::to_string(o) + "])", model_keys(m, o));
    emit("dump proto o" + std::to_string(o), "ix(Reflect.getPrototypeOf(O[" + std::to_string(o) + "]))",
        std::to_string(m.objs[o].proto));
    emit("dump extensible o" + std::to_string(o), "show(Reflect.isExtensible(O[" + std::to_string(o) + "]))",
        bool_s(m.objs[o].ext));
  }
  p.js = "'use strict';\nconst POOL = " + std::to_string(pool) + ";\n" + preamble + body +
         "console.log(out.join('\\n'));\n";
  return p;
}

}  // namespace

TEST(NodeObjectPrograms, TheGeneratorIsDeterministicAndStatesAnExpectationForEveryLine) {
  const char * dir = std::getenv("GLECMA_NODE_OBJECT_DIR");
  int count = 300;
  if (const char * n = std::getenv("GLECMA_NODE_OBJECT_COUNT")) {
    count = std::atoi(n);
  }
  if (dir == nullptr) {
    count = 12;
  }
  std::set<std::string> kinds;
  for (int i = 0; i < count; i++) {
    uint32_t seed = 20261215u + static_cast<uint32_t>(i) * 104729u;
    Program a = generate(seed, 120, 6);
    if (dir == nullptr) {
      Program b = generate(seed, 120, 6);
      EXPECT_EQ(a.js, b.js) << "the generator is not deterministic";
      EXPECT_EQ(a.expected, b.expected);
    }
    EXPECT_EQ(a.expected.size(), a.ops.size());
    size_t pushes = 0;
    for (size_t at = a.js.find("out.push("); at != std::string::npos; at = a.js.find("out.push(", at + 1)) {
      pushes++;
    }
    EXPECT_EQ(pushes, a.expected.size()) << "a statement prints one line";
    kinds.insert(a.kinds.begin(), a.kinds.end());
    if (dir != nullptr) {
      char name[32];
      std::snprintf(name, sizeof name, "%04d", i);
      std::string base = std::string(dir) + "/" + name;
      std::ofstream(base + ".js") << a.js;
      std::ofstream expected(base + ".expected");
      std::ofstream ops(base + ".ops");
      for (size_t l = 0; l < a.expected.size(); l++) {
        expected << a.expected[l] << "\n";
        ops << a.ops[l] << "\n";
      }
    }
  }
  for (const char * k : {"define", "lazy", "delete", "set", "get", "has", "own", "proto", "prevent", "keys", "dump"}) {
    EXPECT_TRUE(kinds.count(k) != 0) << "no program exercises " << k;
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
