/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// DataView in script (clause 25.3): the constructor, the getters, and every accessor at every offset in both orders against a
// model over the bytes, by the fast path and without it. The calls that run a program's code are in the matrix
// (tests/data/builtins/typed-array-matrix.js).

#include "../machine_copies.h"

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

// buf(n, max): a buffer. v: a value whose conversion logs, and may do something. names: what the accessors read. host: whether
// the host is little-endian. d(x): a view's extent. kill(b): detaches b. log: what was done, before the answer.
const char * const kPrelude =
    "var log = '';"
    " function buf(n, max) { return max === undefined ? new ArrayBuffer(n) : new ArrayBuffer(n, {maxByteLength: max}); }"
    " function v(name, value, f) { return {valueOf: function () { log += name + ' '; if (f) f(); return value; }}; }"
    " var names = ['Int8', 'Uint8', 'Int16', 'Uint16', 'Int32', 'Uint32', 'Float16', 'Float32', 'Float64', 'BigInt64', 'BigUint64'], host = new Uint8Array(new Uint16Array([1]).buffer)[0] === 1;"
    " function d(x) { return x.byteLength + '@' + x.byteOffset + ' '; }"
    " function kill(b) { b.transfer(); }"
    " 0;";

template <size_t N>
void check(const Case (&cases)[N]) {
  for (bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, kPrelude);
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("log = ''; var __r; try { __r = String((") + c.source + ")); } catch (e) { __r = e.name || e; } log + __r;"), c.value)
          << c.source << (general ? " (general)" : "");
    }
  }
}

}  // namespace

TEST(DataView, TheObjects) {
  const Case cases[] = {
      {"[DataView.name, DataView.length, Object.getPrototypeOf(DataView) === Function.prototype, Object.getPrototypeOf(DataView.prototype) === Object.prototype, DataView.prototype.constructor === DataView].join()", "DataView,1,true,true,true"},
      {"Reflect.ownKeys(DataView.prototype).map(String).join()",
          "constructor,buffer,byteLength,byteOffset,getInt8,setInt8,getUint8,setUint8,getInt16,setInt16,getUint16,setUint16,getInt32,setInt32,getUint32,setUint32,getFloat16,setFloat16,getFloat32,setFloat32,"
          "getFloat64,setFloat64,getBigInt64,setBigInt64,getBigUint64,setBigUint64,Symbol(Symbol.toStringTag)"},
      {"Object.prototype.toString.call(new DataView(buf(1)))", "[object DataView]"},
      {"DataView(buf(1))", "TypeError"}, {"new DataView()", "TypeError"}, {"new DataView({})", "TypeError"}, {"new DataView(new Int8Array(1))", "TypeError"}, {"new DataView({}, v('offset', 0))", "TypeError"},
      {"d(new DataView(buf(8))) + d(new DataView(buf(8), 3)) + d(new DataView(buf(8), 3, 2)) + d(new DataView(buf(8), 8)) + d(new DataView(buf(8), undefined, undefined)) + d(new DataView(buf(8), '1', 2.9))", "8@0 5@3 2@3 0@8 8@0 2@1 "},
      {"new DataView(buf(8), 9)", "RangeError"}, {"new DataView(buf(8), -1)", "RangeError"}, {"new DataView(buf(8), 0, 9)", "RangeError"}, {"new DataView(buf(8), 5, 4)", "RangeError"}, {"new DataView(buf(8), 0, -1)", "RangeError"},
      {"new DataView(buf(8), 9007199254740992)", "RangeError"}, {"new DataView(buf(8), 9, v('length', 1))", "RangeError"}, {"new DataView(buf(8), v('offset', 1), v('length', 1)).byteLength", "offset length 1"},
      {"(function () { var b = buf(8); return new DataView(b, v('offset', 0, function () { kill(b); }), v('length', 1)); })()", "offset TypeError"},
      {"(function () { class D extends DataView {} var x = new D(buf(2), 1); return (x instanceof D) + d(x); })()", "true1@1 "},
      // One that follows its buffer, and one that does not, as the buffer changes: the getters throw where a typed array's answer 0.
      {"(function () { var b = buf(8, 16), t = new DataView(b, 2), f = new DataView(b, 2, 2), r = ''; [8, 16, 3, 2, 1, 4].forEach(function (n) { b.resize(n); [t, f].forEach(function (x) { try { r += d(x); } catch (e) { r += e.name + ' '; } }); }); return r; })()",
          "6@2 2@2 14@2 2@2 1@2 TypeError 0@2 TypeError TypeError TypeError 2@2 2@2 "},
      {"(function () { var b = buf(8), x = new DataView(b), r = (x.buffer === b) + ' '; kill(b); r += (x.buffer === b) + ' '; ['byteLength', 'byteOffset'].forEach(function (k) { try { x[k]; } catch (e) { r += e.name + ' '; } }); try { x.getInt8(0); } catch (e) { r += e.name; } return r; })()",
          "true true TypeError TypeError TypeError"},
      {"['buffer', 'byteLength', 'byteOffset'].map(function (k) { var g = Object.getOwnPropertyDescriptor(DataView.prototype, k).get; return [DataView.prototype, {}, 1, buf(1), new Int8Array(1)].map(function (x) { try { g.call(x); return '-'; } catch (e) { return e.name[0]; } }).join(''); }).join()", "TTTTT,TTTTT,TTTTT"},
  };
  check(cases);
}

TEST(DataView, WhatAnAccessorConvertsAndInWhatOrder) {
  const Case cases[] = {
      {"names.every(function (n) { return [{}, buf(1), new Int8Array(8), undefined].every(function (x) { return ['get', 'set'].every(function (g) { try { DataView.prototype[g + n].call(x, v('index', 0), v('value', 1)); return false; } catch (e) { return e.name === 'TypeError'; } }); }); })", "true"},
      {"new DataView(buf(8)).getInt16(v('index', 1)) + new DataView(buf(8)).setInt16(v('index', 1), v('value', 5), v('order', 1))", "index index value NaN"},
      {"new DataView(buf(8)).setInt16(v('index', -1), v('value', 5))", "index RangeError"}, {"new DataView(buf(8)).setInt16(v('index', 7), v('value', 5))", "index value RangeError"},
      {"new DataView(buf(8)).setInt16(9, 1n)", "TypeError"}, {"new DataView(buf(8)).setBigInt64(9, 1)", "TypeError"}, {"new DataView(buf(8)).setBigInt64(0, '3')", "undefined"}, {"new DataView(buf(8)).setBigInt64(0)", "TypeError"},
      {"(function () { var b = buf(8), x = new DataView(b); x.setInt8(0, v('value', 1, function () { kill(b); })); })()", "value TypeError"},
      {"(function () { var b = buf(8, 8), x = new DataView(b, 0, 8); x.setInt8(0, v('value', 1, function () { b.resize(7); })); })()", "value TypeError"},
      {"(function () { var b = buf(8, 8), x = new DataView(b); x.setInt8(7, v('value', 1, function () { b.resize(7); })); })()", "value RangeError"},
      {"[NaN, -0, -0.5, undefined, null, '1', true, 1.9].map(function (i) { var x = new DataView(buf(2)); x.setInt8(1, 7); return x.getInt8(i); }).join()", "0,0,0,0,0,7,7,7"},
      {"[Infinity, -1, 8, 9007199254740991, 9007199254740992].map(function (i) { try { return new DataView(buf(8)).getInt8(i); } catch (e) { return e.name; } }).join()", "RangeError,RangeError,RangeError,RangeError,RangeError"},
      {"new DataView(buf(8)).getInt8()", "0"}, {"new DataView(buf(0)).getInt8()", "RangeError"}, {"new DataView(buf(8)).getInt8(Symbol())", "TypeError"}, {"new DataView(buf(8)).getInt8(1n)", "TypeError"},
      // The order is any value at all; none is big-endian.
      {"[undefined, false, 0, '', null, NaN, 0n, true, 1, 'a', {}, Symbol(), 1n].map(function (o) { var x = new DataView(buf(2)); x.setInt8(1, 1); return x.getInt16(0, o); }).join()", "1,1,1,1,1,1,1,256,256,256,256,256,256"},
  };
  check(cases);
}

// Every type at every offset of a view that does not begin at an even byte, in both orders, over bytes with every kind of value.
// With a collection at every point, at every eleventh offset, odd ones and even.
TEST(DataView, EveryElementIsItsBytesInTheOrderAsked) {
  for (bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, kPrelude);
    EXPECT_EQ(Eval(m, std::string("var step = ") + (tortured() ? "11" : "1") + ";"
                  " var seed = 7, wrong = '', ran = 0; function random() { seed = seed * 48271 % 2147483647; return seed >> 8 & 255; }"
                  " var bytes = new Uint8Array(40), view = new DataView(bytes.buffer, 3, 33); for (var i = 0; i < 40; i++) bytes[i] = i % 11 === 0 ? 255 : i % 7 === 0 ? 127 : random();"
                  " names.forEach(function (n) { var C = globalThis[n + 'Array'], w = C.BYTES_PER_ELEMENT; [true, false].forEach(function (little) { for (var at = 0; at <= 33 - w; at += step) {"
                  "  var part = []; for (var i = 0; i < w; i++) part.push(bytes[3 + at + i]); if (little !== host) part.reverse(); var one = new C(new Uint8Array(part).buffer)[0];"
                  "  if (!Object.is(view['get' + n](at, little), one)) wrong += 'get' + n + at + little + ' ';"
                  "  var there = new DataView(buf(48), 5, w + 9); there['set' + n](at % 10, one, little); var got = new Uint8Array(there.buffer), want = new Uint8Array(new C([one]).buffer); if (little !== host) want.reverse();"
                  "  for (i = 0; i < 48; i++) { var j = i - 5 - at % 10; if (got[i] !== (j >= 0 && j < w ? want[j] : 0)) wrong += 'set' + n + at + little + ' '; } ran++; }"
                  "  [33 - w + 1, 33, 34].forEach(function (at) { ['get', 'set'].forEach(function (g) { try { view[g + n](at, new C(1)[0], little); wrong += 'past' + n + at; } catch (e) { if (!(e instanceof RangeError)) wrong += e.name; } }); }); }); }); wrong + ran;"),
        tortured() ? "66" : "660")
        << general;
    EXPECT_EQ(Eval(m, "var x = new DataView(buf(16)); [[0, 'Uint8', 257], [0, 'Int8', 200], [0, 'Uint16', -1], [0, 'Int32', 4294967295], [0, 'Uint32', -1.9], [0, 'Float32', 0.1], [0, 'Float16', 65520], [0, 'Float64', -0], [1, 'BigUint64', -1n], [1, 'BigInt64', 1n << 63n]]"
                      ".map(function (c) { x['set' + c[1]](c[0], c[2]); var r = x['get' + c[1]](c[0]); return Object.is(r, -0) ? '-0' : String(r); }).join()"),
        "1,-56,65535,-1,4294967295,0.10000000149011612,Infinity,-0,18446744073709551615,-9223372036854775808");
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
