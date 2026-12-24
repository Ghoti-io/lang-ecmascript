/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// SharedArrayBuffer in script (clause 25.2): the constructor and what the host must grant for it, the getters, grow, and slice
// with its species; two buffers of one region; the maximum and the cap; and every refusal, after which nothing is changed.

#include "../agent_fixture.h"
#include "../machine_copies.h"
#include "../shared_helpers.h"

#include <ghoti.io/runtime-core/b/budget.h>

#include <cstring>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

// As the prelude of test_arraybuffer.cpp: sab(n, max) is a buffer, is(b) its length, maximum, and g when it is growable.
const char * const kPrelude =
    "var log = ''; function sab(n, max) { return max === undefined ? new SharedArrayBuffer(n) : new SharedArrayBuffer(n, {maxByteLength: max}); }"
    " function is(b) { return b.byteLength + '/' + b.maxByteLength + (b.growable ? 'g' : ''); }"
    " function v(name, value, f) { return {valueOf: function () { log += name + ' '; if (f) f(); return value; }}; }"
    " function made(b, f) { b.constructor = {[Symbol.species]: f}; return b; } var P = SharedArrayBuffer.prototype;"
    " function getter(k) { return Object.getOwnPropertyDescriptor(P, k).get; }"
    " function thrown(f) { try { return f(); } catch (e) { return e.name; } } 0;";

WorldConfig granted(WorldConfig c = WorldConfig()) {
  c.capabilities = GRCORE_CAPABILITY_SHARED_MEMORY;
  return c;
}

template <size_t N>
void check(const Case (&cases)[N], const WorldConfig & config = granted()) {
  for (bool general : {false, true}) {
    Machine m(config);
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, kPrelude);
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("log = ''; var __r; try { __r = String((") + c.source + ")); } catch (e) { __r = e.name || e; } log + __r;"), c.value)
          << c.source << (general ? " (general)" : "");
    }
  }
}

}  // namespace

TEST(SharedBuffers, TheConstructor) {
  const Case cases[] = {
      {"is(new SharedArrayBuffer())", "0/0"}, {"is(new SharedArrayBuffer(7))", "7/7"}, {"is(new SharedArrayBuffer('7'))", "7/7"}, {"is(new SharedArrayBuffer(7.9))", "7/7"},
      {"is(new SharedArrayBuffer(-0.9))", "0/0"}, {"new SharedArrayBuffer(-1)", "RangeError"}, {"new SharedArrayBuffer(2 ** 53)", "RangeError"}, {"new SharedArrayBuffer(7 * 2 ** 50)", "RangeError"},
      {"new SharedArrayBuffer(1n)", "TypeError"}, {"SharedArrayBuffer(1)", "TypeError"}, {"SharedArrayBuffer.call({}, v('length', 1))", "TypeError"},
      {"is(new SharedArrayBuffer(3, {maxByteLength: 9}))", "3/9g"}, {"is(new SharedArrayBuffer(3, {maxByteLength: 3}))", "3/3g"}, {"is(new SharedArrayBuffer(0, {maxByteLength: 0}))", "0/0g"},
      {"is(new SharedArrayBuffer(3, {maxByteLength: undefined}))", "3/3"}, {"is(new SharedArrayBuffer(3, null))", "3/3"}, {"new SharedArrayBuffer(4, {maxByteLength: 3})", "RangeError"},
      {"new SharedArrayBuffer(0, {maxByteLength: 7 * 2 ** 50})", "RangeError"},
      // The order: the length, the option, its conversion, their comparison, the prototype, the bytes.
      {"Reflect.construct(SharedArrayBuffer, [v('length', 1), {get maxByteLength() { log += 'get '; return v('max', 2); }}], new Proxy(function () {}, {get: function (t, k) { log += k + ' '; return P; }})).byteLength",
          "length get max prototype 1"},
      {"Reflect.construct(SharedArrayBuffer, [v('length', 3), {maxByteLength: v('max', 2)}], new Proxy(function () {}, {get: function (t, k) { log += k + ' '; }}))", "length max RangeError"},
      {"Reflect.construct(SharedArrayBuffer, [7 * 2 ** 50], new Proxy(function () {}, {get: function (t, k) { log += k + ' '; }}))", "prototype RangeError"},
      {"new (class A extends SharedArrayBuffer { get x() { return is(this); } })(5).x", "5/5"},
      {"Object.getPrototypeOf(Reflect.construct(SharedArrayBuffer, [1], Object)) === Object.prototype", "true"},
      {"Object.isExtensible(sab(1)) + '' + Reflect.ownKeys(sab(1)).length + Object.prototype.toString.call(sab(1))", "true0[object SharedArrayBuffer]"},
      {"SharedArrayBuffer[Symbol.species] === SharedArrayBuffer", "true"}, {"ArrayBuffer.isView(sab(1))", "false"},
  };
  check(cases);
}

// Each of the two types refuses the other's objects, whichever slots they share.
TEST(SharedBuffers, TheMethodsWantTheirOwnType) {
  const Case cases[] = {
      {"['byteLength', 'maxByteLength', 'growable'].map(function (k) { return [P, {}, 1, undefined, new ArrayBuffer(2), new ArrayBuffer(2, {maxByteLength: 4}), sab(2)].map(function (o) { try { return getter(k).call(o); } catch (e) { return e.name[0]; } }).join(''); }).join()",
          "TTTTTT2,TTTTTT2,TTTTTTfalse"},
      {"['slice', 'grow'].map(function (k) { return [P, {}, 1, undefined, new ArrayBuffer(2), new ArrayBuffer(2, {maxByteLength: 4})].map(function (o) { try { return P[k].call(o, v(k, 1)); } catch (e) { return e.name[0]; } }).join(''); }).join()",
          "TTTTTT,TTTTTT"},
      {"(function (A) { return ['byteLength', 'maxByteLength', 'resizable', 'detached'].map(function (k) { return thrown(function () { return Object.getOwnPropertyDescriptor(A, k).get.call(sab(2, 4)); }); }).join(); })(ArrayBuffer.prototype)",
          "TypeError,TypeError,TypeError,TypeError"},
      {"(function (A) { return ['slice', 'resize', 'transfer', 'transferToFixedLength'].map(function (k) { return thrown(function () { return A[k].call(sab(2, 4), v(k, 1)); }); }).join(); })(ArrayBuffer.prototype)",
          "TypeError,TypeError,TypeError,TypeError"},
  };
  check(cases);
}

TEST(SharedBuffers, Grow) {
  const Case cases[] = {
      {"(function () { var b = sab(3, 9); return String(b.grow(5)) + is(b) + b.grow('9') + is(b) + b.grow(9) + is(b); })()", "undefined5/9gundefined9/9gundefined9/9g"},
      {"(function () { var b = sab(3, 9); return [10, 2, -1, undefined].map(function (n) { return thrown(function () { b.grow(n); }); }).join() + is(b); })()", "RangeError,RangeError,RangeError,RangeError3/9g"},
      {"(function () { var b = sab(0, 0); return String(b.grow(0)) + thrown(function () { b.grow(1); }) + is(b); })()", "undefinedRangeError0/0g"},
      {"sab(3).grow(v('n', 3))", "TypeError"},
      // The conversion, then the length: one that grew the buffer meanwhile counts.
      {"(function () { var b = sab(3, 9); b.grow(v('n', 5, function () { b.grow(7); })); })()", "n RangeError"}, {"(function () { var b = sab(3, 9); b.grow(v('n', 7, function () { b.grow(5); })); return is(b); })()", "n 7/9g"},
  };
  check(cases);
}

TEST(SharedBuffers, SliceAndItsSpecies) {
  const Case cases[] = {
      {"[[], [2], [2, 5], [-3], [-3, -1], [5, 2], [99], [0, 99], [-99, 1], [undefined, undefined], [NaN, null], [1.9, 3.9]].map(function (a) { return P.slice.apply(sab(8), a).byteLength; }).join()", "8,6,3,3,2,0,0,8,1,8,0,2"},
      {"is(sab(8, 16).slice(2))", "6/6"}, {"sab(8).slice(v('start', 1), v('end', 3)).byteLength", "start end 2"}, {"Object.prototype.toString.call(sab(8).slice())", "[object SharedArrayBuffer]"},
      {"made(sab(8), function (n) { log += arguments.length + ':' + n + ' '; return sab(20); }).slice(1, 3).byteLength", "1:2 20"},
      {"made(sab(8), function (n) { return {}; }).slice()", "TypeError"}, {"made(sab(8), function (n) { return new ArrayBuffer(n); }).slice()", "TypeError"}, {"made(sab(8), function (n) { return sab(n - 1); }).slice()", "TypeError"},
      {"(function () { var b = made(sab(8), function () { return b; }); b.slice(); })()", "TypeError"}, {"(function () { var b = made(sab(8), function () { return b; }); b.slice(8); })()", "TypeError"},
      {"made(sab(8), 5).slice()", "TypeError"}, {"is(made(sab(8), undefined).slice())", "8/8"}, {"is(made(sab(8), null).slice())", "8/8"}, {"(function () { var b = sab(8); b.constructor = undefined; return is(b.slice()); })()", "8/8"},
      // The length is the one from before: a buffer that grew meanwhile is copied no further.
      {"(function () { var b = sab(8, 16); return is(b.slice(v('start', 0, function () { b.grow(16); }))); })()", "start 8/8"},
      {"(function () { class A extends SharedArrayBuffer {} return new A(4).slice(1) instanceof A; })()", "true"},
  };
  check(cases);
}

TEST(SharedBuffers, SliceCopiesItsBytes) {
  Machine m(granted());
  for (size_t length : {size_t{0}, size_t{1}, size_t{7}, size_t{4096}, size_t{20001}}) {
    Eval(m, std::string(kPrelude) + "var n = " + std::to_string(length) + ", a = sab(n, 3 * n), b; 0;");
    GLECMA_DataBlock * a = block_named(m, "a");
    for (size_t i = 0; i < length; i++) {
      a->base[i] = static_cast<uint8_t>(1 + i % 251);
    }
    Eval(m, "b = a.slice(n >> 1); a.grow(3 * n); 0;");
    const GLECMA_DataBlock * b = block_named(m, "b");
    ASSERT_NE(b, a);
    ASSERT_EQ(glecma_block_length(b, GLECMA_LENGTH_SEQ_CST), length - length / 2);
    EXPECT_EQ(std::memcmp(b->base, a->base + length / 2, length - length / 2), 0) << length;
    for (size_t i = length; i < 3 * length; i++) {
      ASSERT_EQ(a->base[i], 0) << "a growth is zero at " << i;
    }
  }
}

// Two objects of one region are one memory: slice may not be given its own back, whichever object it comes in.
TEST(SharedBuffers, TwoObjectsOfOneRegionAreTheSameMemory) {
  Machine m(granted());
  Eval(m, std::string(kPrelude) + "var a = sab(8, 16), c = sab(8, 16); 0;");
  const Token t = token_of(m, "a");
  receive(m, t, "twin");
  grcore_region_release(t.region);
  EXPECT_EQ(Eval(m, "a.grow(12); twin !== a && is(twin);"), "12/16g");
  EXPECT_EQ(Eval(m, "thrown(function () { return made(a, function () { return twin; }).slice(0, 4).byteLength; });"), "TypeError");
  EXPECT_EQ(Eval(m, "thrown(function () { return made(a, function () { return c; }).slice(0, 4).byteLength; });"), "8");
}

// A context the host has granted nothing has the constructor and may not use it; it is asked before any argument is.
TEST(SharedBuffers, TheHostGrantsSharedMemory) {
  const Case cases[] = {
      {"typeof SharedArrayBuffer", "function"}, {"new SharedArrayBuffer(v('length', 1), {get maxByteLength() { log += 'get '; }})", "TypeError"},
      {"SharedArrayBuffer()", "TypeError"}, {"new ArrayBuffer(3).byteLength", "3"},
  };
  check(cases, WorldConfig());
}

TEST(SharedBuffers, TheCapOfTheHost) {
  WorldConfig c = granted();
  c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_BUFFER_BYTES, 1000), GLECMA_OK); };
  const Case cases[] = {
      {"is(sab(1000))", "1000/1000"}, {"sab(1001)", "RangeError"}, {"is(sab(0, 1000))", "0/1000g"}, {"sab(0, 1001)", "RangeError"}, {"(function () { var b = sab(0, 1000); b.grow(1000); return is(b); })()", "1000/1000g"},
      {"(function () { var b = sab(0, 1000); return thrown(function () { b.grow(1001); }) + is(b); })()", "RangeError0/1000g"},
  };
  check(cases, c);
}

// A buffer dropped by script gives its region back, whatever else the program allocates.
TEST(SharedBuffers, BuffersThatAreDroppedAreGivenBack) {
  WorldConfig c = granted();
  c.torture = 0;
  c.mark_torture = 0;
  Machine m(c);
  EXPECT_EQ(Eval(m, "for (var i = 0; i < 1000; i++) new SharedArrayBuffer(1 << 20); i;"), "1000");
  EXPECT_LE(grcore_group_region_count(m.w.group), 40u);
  ASSERT_EQ(grheap_collect(m.w.heap), GRHEAP_OK);
  glecma_shared_blocks_sweep(m.w.agent);
  EXPECT_LE(grcore_group_region_count(m.w.group), 1u) << "what a frame may still hold";
}

// The cluster's limit is no budget of the context: it is a RangeError script goes on from, at once, with the buffers as they
// were; and with room again the same call works.
TEST(SharedBuffers, PagesTheClusterRefusesAreARangeErrorAndChangeNothing) {
  for (const char * call : {"sab(BIG)", "sab(BIG, 2 * BIG)", "a.grow(BIG)", "wide.slice()"}) {
    Machine m(granted());
    Eval(m, std::string(kPrelude) + "var BIG = 4 << 20, a = sab(100, 2 * BIG), wide = sab(BIG), r; 0;");
    const uint64_t bytes = grcore_group_region_bytes(m.w.group);
    ASSERT_EQ(grcore_group_set_memory_limit(m.w.group, grcore_group_memory_in_use(m.w.group) + (3 << 20)), GRCORE_OK);
    EXPECT_EQ(Eval(m, std::string("r = 0; try { r = ") + call + "; } catch (e) { r = e.name + is(a) + is(wide); } r;"), "RangeError100/8388608g4194304/4194304") << call;
    EXPECT_EQ(m.pauses, 0u);
    EXPECT_EQ(grcore_group_region_bytes(m.w.group), bytes) << call;
    ASSERT_EQ(grcore_group_set_memory_limit(m.w.group, GRCORE_UNLIMITED), GRCORE_OK);
    EXPECT_EQ(Eval(m, std::string("r = 0; try { r = ") + call + "; r = 'had'; } catch (e) { r = e.name; } r;"), "had") << call;
  }
}

static const char * const kOperations[] = {"sab(5000)", "sab(10, 5000)", "(a.grow(150000), a)", "a.slice(5)"};

static std::string operation(const char * call) {
  return std::string("var r, tries = 0; function f() { return is(") + call +
      "); } for (;;) { try { r = f(); break; } catch (e) { if (e.name !== 'RangeError') throw e; if (++tries > 3) { r = 'refused '; break; } } } r + is(a) + '#' + tries;";
}

static std::string before_tries(const std::string & text) { return text.substr(0, text.find('#')); }

// Every allocation of every operation refused in turn, as in test_arraybuffer.cpp: refused pages are the RangeError, and the
// call made again gives the answer; any other refusal of the budget is retried after a pause without a trace, and of the
// allocator ends the run.
TEST(SharedBuffers, EveryAllocationRefusedInTurnLeavesTheAnswer) {
  WorldConfig config = granted();
  config.reserve = 0;
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
    for (const char * call : kOperations) {
      if (HasFailure()) {
        return;
      }
      const std::string source = operation(call);
      Copies<Machine> machines([config] {
        auto m = std::make_unique<Machine>(config);
        Eval(*m, std::string(kPrelude) + "var a = sab(8000, 200000); 0;");
        return m;
      });
      const std::string expected = machines.step([&](Machine & m, StepResult & out) { out.text = m.Run(source).text; }).text;
      ASSERT_EQ(expected.substr(before_tries(expected).size()), "#0") << call << expected;
      size_t blocks = 0, unwound = 0, paused = 0;
      for (uint64_t n = 1; !HasFailure(); n++) {
        ASSERT_LT(n, 5000u) << call;
        const StepResult out = machines.step([&](Machine & m, StepResult & result) {
          const Ran ran = m.Run(source, false, kind, n);
          const bool hit = glecma_agent_alloc_fault_hit_block(m.w.agent);
          result.n[0] = hit;
          result.n[1] = ran.result != GRCORE_OK;
          result.n[2] = m.fault_left != 0;
          result.n[3] = m.pauses;
          if (ran.result == GRCORE_OK) {
            EXPECT_EQ(ran.text, before_tries(expected) + (hit ? "#1" : "#0")) << call << " " << n;
          } else {
            EXPECT_EQ(grcore_context_unwind_reason(m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << call << " " << n;
          }
        });
        blocks += out.n[0] != 0;
        unwound += out.n[1] != 0;
        paused += out.n[3] != 0;
        if (out.n[2] != 0) {
          break; // the run has fewer allocations than that
        }
      }
      EXPECT_EQ(blocks, 1u) << call << static_cast<int>(kind);
      EXPECT_GE(kind == GLECMA_FAULT_BUDGET ? paused : unwound, 1u) << call;
      EXPECT_LE(kind == GLECMA_FAULT_BUDGET ? unwound : paused, kind == GLECMA_FAULT_BUDGET ? 2u : 0u) << call;
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
