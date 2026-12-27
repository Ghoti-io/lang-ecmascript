/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// Typed arrays and DataViews over a SharedArrayBuffer: what script sees of them alone, which order each operation asks for
// the length in (clause 10.4.5.9), and what agents on several threads see of each other: whole elements, and a growth.

#include "../shared_helpers.h"

#include "buffer/element.h"
#include "object/view_object.h"

#include <algorithm>
#include <string>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

// g: growable, 8 bytes of 16, with t (Uint8, tracking), t4 (Int32, tracking from byte 4), f (Uint8, bytes 2 to 5), d a DataView
// that tracks; s: fixed, 8 bytes, with u over all of it.
const char * const kPrelude =
    "var g = new SharedArrayBuffer(8, {maxByteLength: 16}), t = new Uint8Array(g), t4 = new Int32Array(g, 4), f = new Uint8Array(g, 2, 4), d = new DataView(g);"
    " var s = new SharedArrayBuffer(8), u = new Uint8Array(s); u.set([5, 3, 9, 1, 7, 2, 8, 6]); t.set(u);"
    " function thrown(f) { try { return f(); } catch (e) { return e.name; } }"
    " function growing(v) { return {valueOf: function () { g.grow(16); return v; }}; } 0;";

struct Asked {
  std::string orders;
  GRCORE_Region * grow = nullptr; // grown by 8 bytes after each read
  static void Watch(void * context, GLECMA_LengthOrder order) {
    auto * self = static_cast<Asked *>(context);
    self->orders += order == GLECMA_LENGTH_SEQ_CST ? 's' : 'u';
    if (self->grow != nullptr) {
      EXPECT_EQ(grcore_region_grow(self->grow, grcore_region_length(self->grow) + 8), GRCORE_OK);
    }
  }
};

}  // namespace

// In eight parts, since a torture run of all the rows at once takes too long.
class SharedViewsPart : public ::testing::TestWithParam<size_t> {};
INSTANTIATE_TEST_SUITE_P(Each, SharedViewsPart, ::testing::Range(size_t{0}, size_t{8}));

TEST_P(SharedViewsPart, InScript) {
  const Case cases[] = {
      {"[t.length, t4.length, f.length, d.byteLength, u.length].join()", "8,1,4,8,8"},
      {"g.grow(15); [t.length, t4.length, f.length, d.byteLength, t4.byteLength].join()", "15,2,4,15,8"},
      {"t.buffer === g && d.buffer === g && u.buffer === s", "true"},
      {"new Uint8Array(s, 4).join() + '/' + new Uint8Array(s, 2, 3).join() + '/' + new Uint8Array(s, 8).length", "7,2,8,6/9,1,7/0"},
      {"thrown(function () { new Uint8Array(s, 9); }) + thrown(function () { new Uint8Array(s, 4, 5); }) + thrown(function () { new Int32Array(s, 2); }) + thrown(function () { new Int32Array(new SharedArrayBuffer(7)); })",
          "RangeErrorRangeErrorRangeErrorRangeError"},
      {"new Int32Array(new SharedArrayBuffer(7, {maxByteLength: 9})).length", "1"},
      {"thrown(function () { new DataView(s, 9); }) + thrown(function () { new DataView(s, 4, 5); }) + new DataView(s, 4).byteLength", "RangeErrorRangeError4"},
      {"new DataView(s, growing(1), 2).byteLength + '/' + new Uint8Array(g, growing(8)).length", "2/8"},
      // The elements of a fixed length over a shared buffer cannot go, so it may be frozen; of any that can come, not.
      {"[t, t4, f, u].map(function (a) { return thrown(function () { return Object.isExtensible(Object.preventExtensions(a)); }); }).join()", "TypeError,TypeError,false,false"},
      {"var r = new Uint8Array(new ArrayBuffer(4, {maxByteLength: 8}), 0, 2); thrown(function () { Object.preventExtensions(r); })", "TypeError"},
      // Every operation that reads or writes in bulk.
      {"u.slice(2, 5).join() + (u.slice().buffer instanceof ArrayBuffer)", "9,1,7true"}, {"u.subarray(2, 5).join() + (u.subarray(1).buffer === s)", "9,1,7true"},
      {"u.sort().join()", "1,2,3,5,6,7,8,9"}, {"u.reverse().join()", "6,8,2,7,1,9,3,5"}, {"u.fill(4, 2, 5).join()", "5,3,4,4,4,2,8,6"},
      {"u.copyWithin(1, 0, 5).join()", "5,5,3,9,1,7,8,6"}, {"u.copyWithin(0, 3).join()", "1,7,2,8,6,2,8,6"}, {"u.set(u.subarray(0, 4), 2); u.join()", "5,3,5,3,9,1,8,6"},
      {"var w = new Uint16Array(s, 0, 2); w.set(u.subarray(0, 2)); w.join() + '/' + u[4]", "5,3/7"}, {"new Float64Array(u).join()", "5,3,9,1,7,2,8,6"},
      {"u.toReversed().join() + '/' + u.toSorted().join() + '/' + u.with(0, 1).join()", "6,8,2,7,1,9,3,5/1,2,3,5,6,7,8,9/1,3,9,1,7,2,8,6"},
      {"u.indexOf(9) + '' + u.lastIndexOf(6) + u.includes(4)", "27false"}, {"u.toHex() + '/' + u.toBase64()", "0503090107020806/BQMJAQcCCAY="},
      {"u.setFromHex('ff00').written + u.join()", "2255,0,9,1,7,2,8,6"}, {"Array.from(u.entries()).length + Reflect.ownKeys(u).length", "16"},
      {"d.setFloat64(0, 1.5); d.setInt16(3, -2, true); d.getInt16(3, true) + '/' + d.getUint8(0) + '/' + thrown(function () { d.getInt32(5); })", "-2/63/RangeError"},
      // A species that gives a view of the same memory is written in ascending order, an element seeing those before it.
      {"u.constructor = {[Symbol.species]: function (n) { return new Uint8Array(s, 1, n); }}; u.slice(0, 6); u.join()", "5,5,5,5,5,5,5,6"},
      {"var w = new Uint16Array(s); w.set([1, 2, 3, 4]); w.constructor = {[Symbol.species]: function (n) { return new Uint16Array(s, 2, n); }}; w.slice(0, 3); w.join()", "1,1,1,1"},
      {"t.fill(growing(3)); t.join()", "3,3,3,3,3,3,3,3,0,0,0,0,0,0,0,0"}, {"t[9] = 4; t[9] + '/' + (9 in t) + g.grow(16) + (9 in t) + t[9]", "undefined/falseundefinedtrue0"},
  };
  for (bool general : {false, true}) {
    for (size_t i = GetParam(); i < std::size(cases); i += 8) {
      const Case & c = cases[i];
      Machine m(sharing_config());
      glecma_agent_set_slow_paths_only(m.w.agent, general);
      Eval(m, kPrelude);
      EXPECT_EQ(Eval(m, c.source), c.value) << c.source << (general ? " (general)" : "");
    }
  }
}

// Outside the access of one element the edition reads a length in the one order of all sequentially consistent accesses, so
// that an agent which was told of a growth another way sees it. `synchronizing` is how many such reads the operation makes at
// least, the first of all being one; 0 for an access of an element, which makes none.
TEST_P(SharedViewsPart, TheOrderEachOperationReadsTheLengthIn) {
  const struct {
    const char * source;
    size_t synchronizing;
  } rows[] = {
      {"g.byteLength", 1}, {"g.slice(0, 1)", 1}, {"g.grow(9)", 1}, {"new Uint8Array(g)", 1}, {"new DataView(g)", 2}, {"t.length", 1}, {"t.byteLength", 1},
      {"t.byteOffset", 1}, {"d.byteLength", 1}, {"d.byteOffset", 1}, {"new Uint8Array(t)", 1}, {"new Uint16Array(t)", 1}, {"Uint8Array.from(t)", 1},
      {"t.at(0)", 1}, {"t.copyWithin(1, 0)", 2}, {"t.entries()", 1}, {"t.keys().next()", 2}, {"t.values().next()", 2}, {"[...t]", 2},
      {"t.every(function () { return true; })", 1}, {"t.fill(1)", 2}, {"t.filter(function () { return true; })", 1}, {"t.find(function () {})", 1},
      {"t.findIndex(function () {})", 1}, {"t.findLast(function () {})", 1}, {"t.findLastIndex(function () {})", 1}, {"t.forEach(function () {})", 1},
      {"t.includes(1)", 1}, {"t.indexOf(1)", 1}, {"t.lastIndexOf(1)", 1}, {"t.join()", 1}, {"t.toLocaleString()", 1}, {"t.map(function () { return 1; })", 1},
      {"t.reduce(function () {})", 1}, {"t.reduceRight(function () {})", 1}, {"t.reverse()", 1}, {"t.set([1])", 1}, {"t.set(u)", 1}, {"u.set(t)", 1},
      {"t.set(t)", 2}, {"t.slice(0, 1)", 2}, {"t.some(function () {})", 1}, {"t.sort()", 1}, {"t.sort(function () { return 0; })", 1}, {"t.subarray(1)", 2},
      {"t.toReversed()", 1}, {"t.toSorted()", 1}, {"t.with(0, 1)", 1}, {"Reflect.ownKeys(t)", 1}, {"t.toHex()", 1}, {"t.toBase64()", 1}, {"t.setFromHex('00')", 1},
      {"t.setFromBase64('AA==')", 1},
      {"t[0]", 0}, {"t[0] = 1", 0}, {"t[99]", 0}, {"0 in t", 0}, {"t['0']", 0}, {"Reflect.getOwnPropertyDescriptor(t, 0)", 0}, {"Reflect.defineProperty(t, 0, {value: 1})", 0},
      {"delete t[99]", 0}, {"Reflect.set(t, 0, 1)", 0}, {"d.getInt8(0)", 0}, {"d.setInt8(0, 1)", 0}, {"d.getFloat64(0)", 0},
  };
  for (bool general : {false, true}) {
    Machine m(sharing_config());
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    for (size_t i = GetParam(); i < std::size(rows); i += 8) {
      const auto & row = rows[i];
      Eval(m, std::string(kPrelude));
      Asked asked;
      GLECMA_DataBlock * block = block_named(m, "g");
      block->length_watch_context = &asked;
      block->length_watch = Asked::Watch;
      Eval(m, std::string(row.source) + "; 0;");
      block->length_watch = nullptr;
      const auto count = static_cast<size_t>(std::count(asked.orders.begin(), asked.orders.end(), 's'));
      EXPECT_FALSE(asked.orders.empty()) << row.source << " reads no length";
      if (row.synchronizing == 0) {
        EXPECT_EQ(count, 0u) << row.source << " " << asked.orders;
      } else {
        EXPECT_GE(count, row.synchronizing) << row.source << " " << asked.orders;
        EXPECT_EQ(asked.orders[0], 's') << row.source << " " << asked.orders;
      }
    }
  }
}

// The region grows between any two reads of its length: whatever a view answers follows from one of them.
TEST(SharedViews, OneReadOfALengthAnswersEverything) {
  Machine m(sharing_config());
  GLECMA_Agent * a = m.w.agent;
  const struct {
    GLECMA_ElementKind kind; // COUNT: a DataView
    uint64_t offset, length;
    size_t elements;
    bool out;
  } rows[] = {
      {GLECMA_KIND_INT32, 0, GLECMA_VIEW_TRACKS, 2, false}, {GLECMA_KIND_INT32, 4, GLECMA_VIEW_TRACKS, 1, false}, {GLECMA_KIND_INT32, 0, 3, 0, true},
      {GLECMA_KIND_INT32, 12, GLECMA_VIEW_TRACKS, 0, true}, {GLECMA_KIND_COUNT, 3, GLECMA_VIEW_TRACKS, 5, false}, {GLECMA_KIND_COUNT, 3, 6, 0, true},
  };
  for (const auto & row : rows) {
    Scope inner(a);
    GLECMA_Handle buffer = GLECMA_NO_HANDLE, view = GLECMA_NO_HANDLE;
    GLECMA_BlockAnswer answer = GLECMA_BLOCK_OOM;
    ASSERT_EQ(glecma_shared_buffer_create(a, GLECMA_NO_HANDLE, 8, 64, &buffer, &answer, nullptr), GLECMA_OK);
    ASSERT_EQ(answer, GLECMA_BLOCK_DONE);
    ASSERT_EQ(row.kind == GLECMA_KIND_COUNT ? glecma_data_view_create(a, GLECMA_NO_HANDLE, buffer, row.offset, row.length, &view, nullptr)
                                            : glecma_typed_array_create(a, GLECMA_NO_HANDLE, row.kind, buffer, row.offset, row.length, &view, nullptr),
        GLECMA_OK);
    GLECMA_DataBlock * block = glecma_buffer_block(a, get(a, buffer));
    Asked asked;
    asked.grow = block->region;
    block->length_watch_context = &asked;
    block->length_watch = Asked::Watch;
    const GLECMA_Witness w = glecma_witness_of_view(a, get(a, view), GLECMA_LENGTH_UNORDERED);
    block->length_watch = nullptr;
    EXPECT_EQ(asked.orders, "u");
    EXPECT_EQ(w.buffer_length, 8u);
    EXPECT_EQ(w.length, row.elements) << row.offset;
    EXPECT_EQ(w.out_of_bounds, row.out) << row.offset;
  }
}

// One agent writes elements that are one of two values, by every operation that writes; another reads by every operation that
// reads, and finds no third value. The reader goes on until it has met a copy with both, which proves that they overlap.
class WholeElements : public ::testing::TestWithParam<const char *> {};
INSTANTIATE_TEST_SUITE_P(Kinds, WholeElements, ::testing::Values("Uint16Array", "Uint32Array", "Float32Array", "Float64Array", "BigUint64Array"));

TEST_P(WholeElements, NoReaderSeesPartOfAWrite) {
  const std::string kind = GetParam();
  Machine m(sharing_config());
  Eval(m, "var ctl = new SharedArrayBuffer(8), S = new SharedArrayBuffer(8192); 0;");
  const std::string prelude = "var c = new Int32Array(ctl), K = " + kind + ", a = new K(S), low = new K(new Uint8Array(8).fill(0x11).buffer)[0],"
      " high = new K(new Uint8Array(8).fill(0x3F).buffer)[0], n = a.length; ";
  const int rounds = tortured() ? 2 : 30;
  together(m, {"ctl", "S"}, 1, [&](Machine & w, int who) {
    if (who == 0) {
      Eval(w, prelude + "var other = new K(n), i, v = low, h = n >> 1;"
          " while (c[0] === 0) { v = v === low ? high : low; a.fill(v); for (i = 0; i < n; i += 3) a[i] = v === low ? high : low;"
          " a.copyWithin(h, 1, h); other.fill(v); a.set(other); a.subarray(0, h).reverse(); a.subarray(h).sort(); a.set(a.subarray(1, h), 2); } 0;");
      return;
    }
    // Everything it copies starts as zeros, and so may the first copy be.
    EXPECT_EQ(Eval(w, prelude + "var both = 0, bad = 0, zero = low - low, private = new K(n), D = new DataView(S), big = typeof low === 'bigint';"
        " function look(p) { var l = 0, h = 0, i, e; for (i = 0; i < p.length; i++) { e = p[i]; if (e === low) l++; else if (e === high) h++; else if (e !== zero) bad++; } if (l && h) both++; }"
        " for (var r = 0; (r < " + std::to_string(rounds) + " || both === 0) && r < 100000; r++) { private.set(a); look(private); look(a.slice()); look(new K(a)); look(a.toSorted()); look(a.toReversed()); look(a.with(0, a[0])); look(a);" +
        (tortured() ? "" : " a.join().split(',').forEach(function (t) { if (t !== String(low) && t !== String(high) && t !== '0') bad++; });") +
        " if (!big) look(new Float64Array(a)); } c[0] = 1; both > 0 && bad === 0 ? 'whole' : both + ' with both, bad ' + bad;"), "whole");
  });
}

// One agent grows a buffer byte by byte. Whatever length the other reads, the bytes below it are there, and are zero.
TEST(SharedViews, AGrowthSeenFromAnotherAgent) {
  Machine m(sharing_config());
  const std::string most = std::to_string(tortured() ? 300 : 100000);
  Eval(m, "var b = new SharedArrayBuffer(0, {maxByteLength: " + most + "}); 0;");
  together(m, {"b"}, 2, [&](Machine & w, int who) {
    if (who == 0) {
      EXPECT_EQ(Eval(w, "for (var i = 1; i <= " + most + "; i++) b.grow(i); b.byteLength;"), most);
      return;
    }
    EXPECT_EQ(Eval(w, "var t = new Uint8Array(b), last = 0, bad = '', n, x; while (last < " + most + " && !bad) { n = t.length; if (n < last) bad = 'shorter ' + n; last = n;"
        " if (n > 0 && t[n - 1] !== 0) bad = 'no byte below ' + n; x = t[n]; if (x !== undefined && x !== 0) bad = 'past ' + n; if (t.at(-1) !== (n ? 0 : t.at(-1))) bad = 'at';"
        " if (n > 0 && t.indexOf(0) !== 0) bad = 'indexOf'; } bad || 'sound';"), "sound") << who;
  });
}

// Two agents each grow a buffer of their own and then ask for the length of the other's: at least one sees the other's growth.
TEST(SharedViews, TwoGrowthsAreInOneOrder) {
  const char * const lengths[] = {"theirs.byteLength", "view.length", "(view.at(r - 1) === undefined ? r - 1 : r)"};
  const std::string rounds = std::to_string(tortured() ? 20 : 20000);
  for (const char * length : lengths) {
    Machine m(sharing_config());
    Eval(m, "var x = new SharedArrayBuffer(0, {maxByteLength: 20000}), y = new SharedArrayBuffer(0, {maxByteLength: 20000}), ctl = new SharedArrayBuffer(8), seen = new SharedArrayBuffer(40002); 0;");
    together(m, {"x", "y", "ctl", "seen"}, 1, [&](Machine & w, int who) {
      Eval(w, "var me = " + std::to_string(who) + ", mine = me ? y : x, theirs = me ? x : y, view = new Uint8Array(theirs), c = new Int32Array(ctl), s = new Uint8Array(seen);"
          " for (var r = 1; r <= " + rounds + "; r++) { c[me] = r; while (c[1 - me] < r); mine.grow(r); s[2 * r + me] = " + length + " >= r ? 2 : 1; c[me] = r; } 0;");
    });
    EXPECT_EQ(Eval(m, "var s = new Uint8Array(seen), neither = 0, r; for (r = 1; r <= " + rounds + "; r++) if (s[2 * r] + s[2 * r + 1] < 3) neither++; neither;"), "0") << length;
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
