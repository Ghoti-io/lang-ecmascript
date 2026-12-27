/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// Atomics (clause 25.4), the operations that wait for nothing: what they take, in which order they convert, what they answer
// for each element type, that a refused allocation never makes one happen twice, and that agents on several threads lose none.

#include "../machine_copies.h"
#include "../shared_helpers.h"

#include <ghoti.io/runtime-core/b/shared.h>

#include <string>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

const char * const kPrelude =
    "var log = ''; function v(name, value, f) { return {valueOf: function () { log += name + ' '; if (f) f(); return value; }}; }"
    " var s = new SharedArrayBuffer(16), i32 = new Int32Array(s), i8 = new Int8Array(s), u8 = new Uint8Array(s), b64 = new BigInt64Array(s), u64 = new BigUint64Array(s);"
    " var r = new ArrayBuffer(8, {maxByteLength: 16}), rt = new Int32Array(r, 4), rf = new Int32Array(r, 0, 2); 0;";

template <size_t N>
void check(const Case (&cases)[N]) {
  for (const Case & c : cases) {
    Machine m(sharing_config());
    Eval(m, kPrelude);
    EXPECT_EQ(Eval(m, std::string("var __r; try { __r = String((") + c.source + ")); } catch (e) { __r = e.name || e; } log + __r;"), c.value) << c.source;
  }
}

}  // namespace

class AtomicsOfType : public ::testing::TestWithParam<const char *> {};
INSTANTIATE_TEST_SUITE_P(Each, AtomicsOfType, ::testing::Values("Int8Array", "Uint8Array", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array", "BigInt64Array", "BigUint64Array"),
    [](const auto & info) { return std::string(info.param); });

TEST_P(AtomicsOfType, EveryOperation) {
  Machine m(sharing_config());
  // Against the operation written out, for values that carry, borrow and wrap; on shared memory and on an ordinary buffer.
  EXPECT_EQ(Eval(m, std::string("var K = ") + GetParam() + "; 0;"), "0");
  EXPECT_EQ(Eval(m,
                "var bad = '', done = 0; var ops = {add: function (a, b) { return a + b; }, sub: function (a, b) { return a - b; }, and: function (a, b) { return a & b; },"
                " or: function (a, b) { return a | b; }, xor: function (a, b) { return a ^ b; }, exchange: function (a, b) { return b; }};"
                " var big = K === BigInt64Array || K === BigUint64Array, n = K.BYTES_PER_ELEMENT * 8, one = big ? 1n : 1, top = big ? 1n << BigInt(n - 1) : 2 ** (n - 1);"
                " var values = [one - one, one, -one, top, top - one, -top, top + top - one, one + one + one];"
                " [SharedArrayBuffer, ArrayBuffer].forEach(function (B) { var a = new K(new B(32)), t = new K(1); a.fill(one, 0, 4);"
                " function put(x) { t[0] = x; return t[0]; }"
                " values.forEach(function (x) { values.forEach(function (y) { for (var name in ops) { a[1] = x; var before = a[1], want = put(ops[name](before, put(y)));"
                " var got = Atomics[name](a, 1, y); done++; if (got !== before || a[1] !== want || a[0] !== one || a[2] !== one) bad += K.name + '.' + name + '(' + x + ', ' + y + ') '; }"
                " if (Atomics.store(a, 1, x) !== x || Atomics.load(a, 1) !== put(x)) bad += K.name + ' store ' + x + ' ';"
                " var was = a[1]; if (Atomics.compareExchange(a, 1, y, big ? 5n : 5) !== was || a[1] !== (was === put(y) ? put(big ? 5n : 5) : was)) bad += K.name + ' cas ' + x + ' ' + y + ' ';"
                " }); }); }); bad || done;"),
      "768");
}

TEST(Atomics, WhatIsTakenAndInWhatOrder) {
  const Case cases[] = {
      // The array first, before anything is converted; no floating type, and none that is clamped.
      {"[Float16Array, Float32Array, Float64Array, Uint8ClampedArray].map(function (K) { try { Atomics.load(new K(2), v('index', 0)); } catch (e) { return e.name; } }).join()", "TypeError,TypeError,TypeError,TypeError"},
      {"[undefined, 1, {}, [], s, new DataView(s)].map(function (o) { try { Atomics.add(o, v('index', 0), v('value', 0)); } catch (e) { return e.name[0]; } }).join('')", "TTTTTT"},
      {"Atomics.add(i32, v('index', 1), v('value', 2))", "index value 0"}, {"Atomics.compareExchange(i32, v('index', 1), v('expected', 0), v('replacement', 2))", "index expected replacement 0"},
      {"Atomics.store(i32, v('index', 1), v('value', 2.9))", "index value 2"}, {"Atomics.load(i32, v('index', 1), v('value', 2))", "index 0"},
      // The index is refused before the value is converted.
      {"Atomics.add(i32, v('index', 4), v('value', 2))", "index RangeError"}, {"Atomics.add(i32, v('index', -1), v('value', 2))", "index RangeError"}, {"Atomics.add(i32, 2 ** 53, 0)", "RangeError"},
      {"Atomics.add(i32, '1', 0) + Atomics.add(i32, 1.9, 0) + Atomics.add(i32, undefined, 0) + Atomics.add(i32, -0.9, 0)", "0"},
      {"Atomics.add(b64, 0, 1)", "TypeError"}, {"Atomics.add(i32, 0, 1n)", "TypeError"}, {"Atomics.store(b64, 0, 1)", "TypeError"}, {"Atomics.store(b64, 0, 2n ** 64n + 3n) + '/' + b64[0]", "18446744073709551619/3"},
      {"Object.is(Atomics.store(i32, 0, -0), 0) + '' + Atomics.store(i32, 0, NaN) + Atomics.store(i32, 0, Infinity) + i32[0] + Atomics.store(i32, 0, 2 ** 32 + 5) + '/' + i32[0]", "true0Infinity04294967301/5"},
      // An expected value is compared as an element would hold it. (The arrays share their bytes, and which of
      // them is the low byte of a BigInt element is the host's, so the element is written before it is compared.)
      {"[Atomics.compareExchange(i8, 0, 256, 7), i8[0], (b64[0] = 7n, Atomics.compareExchange(b64, 0, 2n ** 64n + 7n, -1n)), b64[0], Atomics.load(u64, 0)].join()", "0,7,7,-1,18446744073709551615"},
      {"Atomics[Symbol.toStringTag] + typeof Atomics + Object.prototype.toString.call(Atomics)", "Atomicsobject[object Atomics]"}, {"new Atomics.add(i32, 0, 0)", "TypeError"}, {"Atomics()", "TypeError"},
  };
  check(cases);
}

TEST(Atomics, TheSizesThatTakeNoLock) {
  Machine m(sharing_config());
  const std::string eight = grcore_shared_is_lock_free(8) ? "1" : "0";
  EXPECT_EQ(Eval(m, "[1, 2, 4, 8, '4', 4.9, 3, 16, 0, -1, NaN, Infinity, 2 ** 32 + 4, undefined].map(function (n) { return +Atomics.isLockFree(n); }).join('');"), "111" + eight + "1100000000");
#if defined(__x86_64__) || defined(__aarch64__)
  EXPECT_EQ(eight, "1") << "no lock is taken where the machine has the instructions";
#endif
}

// A conversion that changes the buffer: the place is looked at again before the element is touched.
TEST(Atomics, ThePlaceIsValidatedAgainAfterTheConversions) {
  const Case cases[] = {
      {"Atomics.add(rt, 0, v('value', 1, function () { r.resize(4); }))", "value RangeError"}, {"Atomics.add(rt, 0, v('value', 1, function () { r.resize(0); }))", "value TypeError"},
      {"Atomics.add(rf, 0, v('value', 1, function () { r.resize(4); }))", "value TypeError"}, {"Atomics.add(rt, 0, v('value', 1, function () { r.transfer(); }))", "value TypeError"},
      {"Atomics.load(rt, v('index', 0, function () { r.resize(4); }))", "index RangeError"}, {"Atomics.store(rf, v('index', 0, function () { r.resize(0); }), v('value', 1))", "index value TypeError"},
      // An element that is there in part is not there: the last two of its bytes would be past the buffer.
      {"Atomics.add(rt, 0, v('value', 1, function () { r.resize(6); }))", "value RangeError"}, {"Atomics.store(rt, 0, v('value', 1, function () { r.resize(7); }))", "value RangeError"},
      {"Atomics.exchange(rt, 0, v('value', 1, function () { r.resize(8); })) + '/' + rt[0]", "value 0/1"}, {"Atomics.compareExchange(rt, 0, 0, v('value', 1, function () { r.resize(5); }))", "value RangeError"},
      // The index was compared with the length from before its conversion.
      {"Atomics.load(rt, v('index', 1, function () { r.resize(16); }))", "index RangeError"},
  };
  check(cases);
}

// Every allocation refused in turn, and every handle: whatever the run does after it, the element was changed once.
struct Refused {
  Case row;
  bool pages = false; // it takes pages for a region: its refused allocations are test_sharedbuffer.cpp's, since script can catch them
};

const Refused refused_rows[] = {
      {{"Atomics.add(a, 0, 1)", "7/8"}}, {{"Atomics.sub(a, 0, 1)", "7/6"}}, {{"Atomics.xor(a, 0, 1)", "7/6"}}, {{"Atomics.exchange(a, 0, 5)", "7/5"}}, {{"Atomics.store(a, 0, 5)", "5/5"}}, {{"Atomics.compareExchange(a, 0, 7, 9)", "7/9"}},
      {{"Atomics.add(b, 1, 1n)", "18446744073709551615/0"}}, {{"Atomics.exchange(b, 1, 5n)", "18446744073709551615/5"}}, {{"Atomics.compareExchange(b, 1, -1n, 9n)", "18446744073709551615/9"}}, {{"Atomics.isLockFree(4)", "true/7"}}, {{"s.byteLength", "16/7"}}, {{"s.growable", "false/7"}}, {{"s.maxByteLength", "16/7"}}, {{"Atomics.load(a, 0)", "7/7"}}, {{"Atomics.load(b, 1)", "18446744073709551615/18446744073709551615"}},
      {{"new SharedArrayBuffer(8).byteLength", "8/7"}, true}, {{"new SharedArrayBuffer(8, {maxByteLength: 16}).grow(16)", "undefined/7"}, true},
      {{"s.slice(8).byteLength", "8/7"}, true},
};

class AtomicsRefused : public ::testing::TestWithParam<size_t> {};
INSTANTIATE_TEST_SUITE_P(Each, AtomicsRefused, ::testing::Range(size_t{0}, std::size(refused_rows)));

TEST_P(AtomicsRefused, NeverMakesAnOperationHappenTwice) {
  const Case & row = refused_rows[GetParam()].row;
  WorldConfig config = sharing_config();
  config.reserve = 0;
  Copies<Machine> machines([config] {
    auto m = std::make_unique<Machine>(config);
    Eval(*m, "var s = new SharedArrayBuffer(16), a = new Int32Array(s), b = new BigUint64Array(s); a[0] = 7; b[1] = -1n; 0;");
    return m;
  });
  const std::string at = std::string(row.source).find("(b,") != std::string::npos ? "b[1]" : "a[0]";
  const std::string source = std::string("var got = ") + row.source + "; got + '/' + " + at + ";";
  for (const bool handles : {false, true}) {
    if (!handles && refused_rows[GetParam()].pages) {
      continue;
    }
    for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
      size_t refused = 0;
      for (uint64_t n = 1; !HasFailure(); n++) {
        ASSERT_LT(n, 5000u) << source;
        const StepResult out = machines.step([&](Machine & m, StepResult & result) {
          m.fault_handles = handles;
          const Ran ran = m.Run(source, false, kind, n);
          result.n[0] = m.fault_left != 0;
          if (ran.result == GRCORE_OK) {
            EXPECT_EQ(ran.text, row.value) << source << " " << n;
            return;
          }
          // The run was ended: the element has its old value or its new one.
          m.fault_handles = false;
          const std::string now = Eval(m, "String(" + at + ");"), all = row.value;
          EXPECT_TRUE(now == all.substr(all.find('/') + 1) || now == (at == "b[1]" ? "18446744073709551615" : "7")) << source << " " << n << " left " << now;
        });
        if (out.n[0] != 0) {
          break;
        }
        refused++;
      }
      EXPECT_GE(refused, 1u) << source << (handles ? " handles" : " allocations");
    }
  }
}

// Four agents at once: every operation counts, whatever its width.
TEST(Atomics, NoOperationIsLostBetweenAgents) {
  Machine m(sharing_config());
  Eval(m, "var s = new SharedArrayBuffer(128); 0;");
  const std::string rounds = std::to_string(tortured() ? 50 : 20000);
  for (const char * kind : {"Int8Array", "Uint16Array", "Int32Array", "BigInt64Array"}) {
    const bool big = std::string(kind) == "BigInt64Array";
    const std::string one = big ? "1n" : "1", zero = big ? "0n" : "0";
    Eval(m, "new Uint8Array(s).fill(0); 0;");
    // [0] added to, [1] subtracted from, [2] added to by compareExchange, [3] a token that is exchanged, [4] a bit for each agent.
    together(m, {"s"}, 3, [&](Machine & w, int who) {
      const std::string bit = std::to_string(1 << who) + (big ? "n" : "");
      EXPECT_EQ(Eval(w, std::string("var a = new ") + kind + "(s), bad = 0, seen, next, mine = " + one + "; for (var i = 0; i < " + rounds + "; i++) { Atomics.add(a, 0, " + one + "); Atomics.sub(a, 1, " + one + ");"
                " for (seen = Atomics.load(a, 2); (next = Atomics.compareExchange(a, 2, seen, seen + " + one + ")) !== seen; seen = next);"
                " mine = Atomics.exchange(a, 3, mine);"
                " if (Atomics.or(a, 4, " + bit + ") & " + bit + ") bad++; if (!(Atomics.xor(a, 4, " + bit + ") & " + bit + ")) bad++; }"
                " Atomics.add(a, 5, mine); bad;"), "0") << kind << who;
    });
    EXPECT_EQ(Eval(m, std::string("var a = new ") + kind + "(s), t = new " + kind + "(1); t[0] = " + one + " * " + (big ? "BigInt" : "Number") + "(4 * " + rounds + "); var up = t[0]; t[0] = -t[0];"
              " [a[0] === up, a[1] === t[0], a[2] === up, a[3] + a[5] === " + (big ? "4n" : "4") + ", a[4] === " + zero + "].join();"), "true,true,true,true,true") << kind;
  }
}

// Sequential consistency: of two agents that each store and then load the other's cell, one at least sees the store.
TEST(Atomics, StoresAndLoadsAreInOneOrder) {
  Machine m(sharing_config());
  Eval(m, "var s = new SharedArrayBuffer(1024), seen = new SharedArrayBuffer(100002); 0;");
  const std::string rounds = std::to_string(tortured() ? 50 : 50000);
  together(m, {"s", "seen"}, 1, [&](Machine & w, int who) {
    Eval(w, "var me = " + std::to_string(who) + ", a = new Int32Array(s), o = new Uint8Array(seen); for (var r = 1; r <= " + rounds + "; r++) {"
         " Atomics.store(a, 128 + 64 * me, r); while (Atomics.load(a, 192 - 64 * me) < r); Atomics.store(a, 64 * me, r); o[2 * (r - 1) + me] = Atomics.load(a, 64 - 64 * me) >= r ? 1 : 0; } 0;");
  });
  EXPECT_EQ(Eval(m, "var o = new Uint8Array(seen), neither = 0; for (var r = 0; r < " + rounds + "; r++) if (!o[2 * r] && !o[2 * r + 1]) neither++; neither;"), "0");
}

// Operations of eight bytes beside narrower ones on the same bytes: clause 29 lets such a race mix them, and here nothing else
// is asked than that each byte is one that was written, and that an ordered handover is seen whole. (Where eight bytes take
// a lock, the narrower ones do not.)
TEST(Atomics, MixedWidthsOnTheSameBytes) {
  Machine m(sharing_config());
  Eval(m, "var s = new SharedArrayBuffer(24); 0;");
  const std::string rounds = std::to_string(tortured() ? 50 : 20000);
  together(m, {"s"}, 1, [&](Machine & w, int who) {
    if (who == 0) {
      EXPECT_EQ(Eval(w, "var a = new BigUint64Array(s), n = new Int32Array(s), bad = 0, x, i, b; for (var r = 1; r <= " + rounds + "; r++) {"
                " x = Atomics.load(a, 0); for (i = 0; i < 8; i++) { b = Number(x >> BigInt(8 * i) & 255n); if (b !== 0 && b !== 0x11 && b !== 0x22) bad++; } Atomics.store(a, 0, 0x1111111111111111n);"
                " Atomics.store(a, 1, BigInt(r)); Atomics.store(n, 4, r); while (Atomics.load(n, 5) < r); } bad;"), "0");
      return;
    }
    // The handover: once cell 4 says r, both halves of the second element are those of r.
    EXPECT_EQ(Eval(w, "var a = new BigUint64Array(s), n = new Int32Array(s), bad = 0; for (var r = 1; r <= " + rounds + "; r++) { while (Atomics.load(n, 4) < r) Atomics.store(n, r & 1, 0x22222222);"
              " if (Atomics.load(n, 2) + Atomics.load(n, 3) !== r || Atomics.load(a, 1) !== BigInt(r)) bad++; Atomics.store(n, 5, r); } bad;"), "0");
  });
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
