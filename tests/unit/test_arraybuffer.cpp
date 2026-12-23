// SPDX-License-Identifier: LGPL-3.0-only
//
// ArrayBuffer objects (src/object/buffer_object.h) and the element layer
// (src/buffer/element.h, convert.h): the object's end and its block's payer,
// detachment and its key, resizing through the object, the pressure of
// buffers that are dropped, what an image refuses; then every kind's bits to
// a value and back, a NaN's payload, the mask, accesses with no room, copies
// that overlap, and a shared region read and written by two threads.

#include "../agent_fixture.h"
#include "../object_helpers.h"

#include "buffer/convert.h"
#include "buffer/element.h"
#include "object/buffer_object.h"
#include "object/function.h"
#include "object/object.h"

#include <algorithm>
#include <ghoti.io/runtime-core/b/budget.h>

// ArrayBuffer in script (clause 25.1): the constructor, the getters, resize, slice, transfer and transferToFixedLength, over
// buffers that are fixed, resizable, detached and a host's; a conversion or a species that changes the buffer it was asked for;
// and every refusal, after which nothing is changed. No view reads the bytes here: the tests do, from the block.

#include "../machine_copies.h"

#include "buffer/block.h"
#include "object/buffer_object.h"

#include <cstring>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

// buf(n, max): a buffer. is(b): its length, maximum, and r (resizable) or d (detached). v: a value whose conversion logs, and
// may do something. kill(b): detaches b. made(b, f): b with the species f.
const char * const kPrelude =
    "var log = ''; function buf(n, max) { return max === undefined ? new ArrayBuffer(n) : new ArrayBuffer(n, {maxByteLength: max}); }"
    " function is(b) { return b.byteLength + '/' + b.maxByteLength + (b.resizable ? 'r' : '') + (b.detached ? 'd' : ''); }"
    " function v(name, value, f) { return {valueOf: function () { log += name + ' '; if (f) f(); return value; }}; }"
    " function kill(b) { b.transfer(); } function made(b, f) { b.constructor = {[Symbol.species]: f}; return b; } var P = ArrayBuffer.prototype;"
    " function getter(k) { return Object.getOwnPropertyDescriptor(P, k).get; } 0;";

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

GLECMA_Handle global_of(Machine & m) {
  GLECMA_Handle global = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
  return global;
}

GLECMA_DataBlock * block_named(Machine & m, const char * name) {
  Scope inner(m.w.agent);
  return glecma_buffer_block(m.w.agent, get_value(m.w.agent, global_of(m), name_key(m.w.agent, name)));
}

// The bytes 1, 2, 3 and so on, modulo 251, in the buffer of a global variable.
void number(Machine & m, const char * name) {
  GLECMA_DataBlock * b = block_named(m, name);
  ASSERT_NE(b, nullptr);
  for (size_t i = 0; i < b->length; i++) {
    b->base[i] = static_cast<uint8_t>(1 + i % 251);
  }
}

// Whether the buffer of a global variable holds the numbered bytes from `first` on, `count` of them, and zero after.
bool numbered(Machine & m, const char * name, size_t first, size_t count) {
  GLECMA_DataBlock * b = block_named(m, name);
  if (b == nullptr) {
    return false;
  }
  for (size_t i = 0; i < b->length; i++) {
    if (b->base[i] != (i < count ? static_cast<uint8_t>(1 + (first + i) % 251) : 0)) {
      return false;
    }
  }
  return true;
}

}  // namespace

TEST(ArrayBufferBuiltins, TheConstructor) {
  const Case cases[] = {
      {"is(new ArrayBuffer())", "0/0"}, {"is(new ArrayBuffer(7))", "7/7"}, {"is(new ArrayBuffer('7'))", "7/7"}, {"is(new ArrayBuffer(7.9))", "7/7"}, {"is(new ArrayBuffer(-0.9))", "0/0"},
      {"is(new ArrayBuffer(NaN))", "0/0"}, {"new ArrayBuffer(-1)", "RangeError"}, {"new ArrayBuffer(2 ** 53)", "RangeError"}, {"new ArrayBuffer(7 * 2 ** 50)", "RangeError"}, {"new ArrayBuffer(1n)", "TypeError"},
      {"new ArrayBuffer(Symbol())", "TypeError"}, {"ArrayBuffer(1)", "TypeError"}, {"ArrayBuffer.call({}, v('length', 1))", "TypeError"},
      {"is(new ArrayBuffer(3, {maxByteLength: 9}))", "3/9r"}, {"is(new ArrayBuffer(3, {maxByteLength: 3}))", "3/3r"}, {"is(new ArrayBuffer(0, {maxByteLength: 0}))", "0/0r"}, {"is(new ArrayBuffer(3, {maxByteLength: undefined}))", "3/3"},
      {"is(new ArrayBuffer(3, {}))", "3/3"}, {"is(new ArrayBuffer(3, null))", "3/3"}, {"is(new ArrayBuffer(3, 9))", "3/3"}, {"is(new ArrayBuffer(0, {maxByteLength: null}))", "0/0r"},
      {"is(new ArrayBuffer(3, Object.assign(function () {}, {maxByteLength: 9})))", "3/9r"}, {"new ArrayBuffer(4, {maxByteLength: 3})", "RangeError"}, {"new ArrayBuffer(0, {maxByteLength: -1})", "RangeError"},
      {"new ArrayBuffer(0, {maxByteLength: 7 * 2 ** 50})", "RangeError"},
      // The order: the length, the option, its conversion, their comparison, the prototype, the bytes.
      {"Reflect.construct(ArrayBuffer, [v('length', 1), {get maxByteLength() { log += 'get '; return v('max', 2); }}], new Proxy(function () {}, {get: function (t, k) { log += k + ' '; return P; }})).byteLength",
          "length get max prototype 1"},
      {"Reflect.construct(ArrayBuffer, [v('length', 3), {maxByteLength: v('max', 2)}], new Proxy(function () {}, {get: function (t, k) { log += k + ' '; }}))", "length max RangeError"},
      {"Reflect.construct(ArrayBuffer, [7 * 2 ** 50], new Proxy(function () {}, {get: function (t, k) { log += k + ' '; }}))", "prototype RangeError"},
      {"new (class A extends ArrayBuffer { get x() { return is(this); } })(5).x", "5/5"},
      {"Object.getPrototypeOf(Reflect.construct(ArrayBuffer, [1], Object)) === Object.prototype", "true"},
      {"Object.isExtensible(buf(1)) + '' + Reflect.ownKeys(buf(1)).length + Object.prototype.toString.call(buf(1))", "true0[object ArrayBuffer]"},
      {"ArrayBuffer[Symbol.species] === ArrayBuffer", "true"}, {"ArrayBuffer.isView() + '' + ArrayBuffer.isView(buf(1)) + ArrayBuffer.isView({})", "falsefalsefalse"},
      // An own property of the program's beside the bytes: they are not elements.
      {"(function () { var b = buf(4); b[0] = 'x'; b.byteLength = 9; return b[0] + b[1] + b.byteLength; })()", "xundefined4"},
  };
  check(cases);
}

TEST(ArrayBufferBuiltins, TheGettersWantABuffer) {
  const Case cases[] = {
      {"['byteLength', 'maxByteLength', 'resizable', 'detached'].map(function (k) { return [P, {}, 1, undefined, buf(2)].map(function (o) { try { return getter(k).call(o); } catch (e) { return e.name[0]; } }).join(''); }).join()",
          "TTTT2,TTTT2,TTTTfalse,TTTTfalse"},
      {"(function () { var b = buf(3, 9); kill(b); return is(b); })()", "0/0rd"}, {"(function () { var b = buf(3); kill(b); return is(b); })()", "0/0d"},
      {"['slice', 'resize', 'transfer', 'transferToFixedLength'].map(function (k) { return [P, {}, 1, undefined].map(function (o) { try { return P[k].call(o, v(k, 1)); } catch (e) { return e.name[0]; } }).join(''); }).join()",
          "TTTT,TTTT,TTTT,TTTT"},
  };
  check(cases);
}

TEST(ArrayBufferBuiltins, Resize) {
  const Case cases[] = {
      {"(function () { var b = buf(3, 9); return String(b.resize(9)) + is(b) + b.resize(0) + is(b) + b.resize('4') + is(b) + b.resize() + is(b); })()", "undefined9/9rundefined0/9rundefined4/9rundefined0/9r"},
      {"(function () { var b = buf(3, 9); try { b.resize(10); } catch (e) { return e.name + is(b); } })()", "RangeError3/9r"}, {"buf(3, 9).resize(-1)", "RangeError"}, {"buf(3).resize(3)", "TypeError"},
      // The slot, then the conversion, then the detachment, then the maximum.
      {"buf(3).resize(v('n', 1))", "TypeError"}, {"(function () { var b = buf(3, 9); b.resize(v('n', 1, function () { kill(b); })); })()", "n TypeError"},
      {"(function () { var b = buf(3, 9); b.resize(v('n', 10, function () { kill(b); })); })()", "n TypeError"}, {"(function () { var b = buf(3, 9); b.resize(v('n', 5, function () { b.resize(1); })); return is(b); })()", "n 5/9r"},
  };
  check(cases);
}

TEST(ArrayBufferBuiltins, SliceAndItsSpecies) {
  const Case cases[] = {
      {"[[], [2], [2, 5], [-3], [-3, -1], [5, 2], [99], [0, 99], [-99, 1], [undefined, undefined], [NaN, null], [1.9, 3.9]].map(function (a) { return P.slice.apply(buf(8), a).byteLength; }).join()", "8,6,3,3,2,0,0,8,1,8,0,2"},
      {"is(buf(8, 16).slice(2))", "6/6"}, {"buf(8).slice(v('start', 1), v('end', 3)).byteLength", "start end 2"},
      {"(function () { var b = buf(8); kill(b); b.slice(v('start', 1)); })()", "TypeError"},
      {"made(buf(8), function (n) { log += arguments.length + ':' + n + ' '; return buf(20); }).slice(1, 3).byteLength", "1:2 20"},
      {"made(buf(8), function (n) { return {}; }).slice()", "TypeError"}, {"made(buf(8), function (n) { return buf(n - 1); }).slice()", "TypeError"},
      {"(function () { var b = made(buf(8), function () { return b; }); b.slice(); })()", "TypeError"}, {"made(buf(8), function (n) { var r = buf(n); kill(r); return r; }).slice()", "TypeError"},
      {"made(buf(8), function (n) { var r = buf(n); kill(r); return r; }).slice(8)", "TypeError"}, {"made(buf(8), 5).slice()", "TypeError"}, {"is(made(buf(8), undefined).slice())", "8/8"}, {"is(made(buf(8), null).slice())", "8/8"},
      {"(function () { var b = buf(8); b.constructor = undefined; return is(b.slice()); })()", "8/8"}, {"(function () { var b = buf(8); b.constructor = 1; b.slice(); })()", "TypeError"},
      {"(function () { var b = made(buf(8), function (n) { kill(b); return buf(n); }); b.slice(); })()", "TypeError"}, {"(function () { var b = buf(8, 8); return is(b.slice(v('start', 0, function () { kill(b); }))); })()", "start TypeError"},
      {"(function () { class A extends ArrayBuffer {} return new A(4).slice(1) instanceof A; })()", "true"},
  };
  check(cases);
}

TEST(ArrayBufferBuiltins, Transfer) {
  const Case cases[] = {
      {"[[], [0], [3], [20], [undefined]].map(function (a) { var b = buf(8), c = P.transfer.apply(b, a); return is(b) + '>' + is(c); }).join()", "0/0d>8/8,0/0d>0/0,0/0d>3/3,0/0d>20/20,0/0d>8/8"},
      {"[[], [0], [3], [16]].map(function (a) { var b = buf(8, 16), c = P.transfer.apply(b, a); return is(b) + '>' + is(c); }).join()", "0/0rd>8/16r,0/0rd>0/16r,0/0rd>3/16r,0/0rd>16/16r"},
      {"[[], [0], [3], [20]].map(function (a) { var b = buf(8, 16), c = P.transferToFixedLength.apply(b, a); return is(b) + '>' + is(c); }).join()", "0/0rd>8/8,0/0rd>0/0,0/0rd>3/3,0/0rd>20/20"},
      {"(function () { var b = buf(8, 16); try { b.transfer(17); } catch (e) { return e.name + is(b); } })()", "RangeError8/16r"}, {"(function () { var b = buf(8); try { b.transfer(7 * 2 ** 50); } catch (e) { return e.name + is(b); } })()", "RangeError8/8"},
      {"(function () { var b = buf(8); kill(b); b.transfer(v('n', 1)); })()", "n TypeError"}, {"(function () { var b = buf(8); kill(b); b.transfer(-1); })()", "RangeError"}, {"(function () { var b = buf(8); kill(b); b.transfer(); })()", "TypeError"},
      {"(function () { var b = buf(8); b.transfer(v('n', 1, function () { kill(b); })); })()", "n TypeError"},
      // No species, no subclass, no property but the intrinsic prototype.
      {"(function () { class A extends ArrayBuffer {} var b = made(new A(4), function () { log += 'species '; }), c = b.transfer(); return (c instanceof A) + '' + (Object.getPrototypeOf(c) === P) + Reflect.ownKeys(c).length; })()", "falsetrue0"},
  };
  check(cases);
}

// What is copied, moved, zeroed: read from the blocks.
TEST(ArrayBufferBuiltins, TheBytesFollow) {
  for (size_t length : {size_t{0}, size_t{1}, size_t{7}, size_t{4096}, size_t{20001}}) {
    Machine m;
    Eval(m, std::string(kPrelude) + "var n = " + std::to_string(length) + ", a = buf(n, 3 * n), b, c; 0;");
    number(m, "a");
    Eval(m, "b = a.slice(); c = a.slice(n >> 1); 0;");
    EXPECT_TRUE(numbered(m, "b", 0, length)) << length;
    EXPECT_TRUE(numbered(m, "c", length / 2, length - length / 2)) << length;
    Eval(m, "a.resize(3 * n); 0;");
    EXPECT_TRUE(numbered(m, "a", 0, length)) << length;
    Eval(m, "a.resize(n >> 1); a.resize(n); 0;");
    EXPECT_TRUE(numbered(m, "a", 0, length / 2)) << length << ": a shrink leaves its bytes to be read by a growth";
    // The block itself moves when the length stays.
    const GLECMA_DataBlock * was = block_named(m, "b");
    Eval(m, "c = b.transfer(); 0;");
    EXPECT_EQ(block_named(m, "c"), was) << length;
    EXPECT_EQ(block_named(m, "b"), nullptr);
    EXPECT_TRUE(numbered(m, "c", 0, length));
    Eval(m, "b = c.transfer(2 * n + 1); 0;");
    EXPECT_TRUE(numbered(m, "b", 0, length)) << length;
    Eval(m, "c = b.transferToFixedLength(n >> 1); 0;");
    EXPECT_TRUE(numbered(m, "c", 0, length / 2)) << length;
    // A source that the species shortened: what is left is copied, and the rest is as the constructor left it.
    Eval(m, "a = buf(n, n); 0;");
    number(m, "a");
    Eval(m, "made(a, function (k) { a.resize(n >> 1); return buf(k + 3); }); b = a.slice(n >> 2); 0;");
    EXPECT_EQ(block_named(m, "b")->length, length - length / 4 + 3);
    EXPECT_TRUE(numbered(m, "b", length / 4, length / 2 - length / 4)) << length;
  }
}

// A block that somebody else reads is not changed under them: the buffer goes on with another. The growth is past the
// capacity under every page granule, up to 65536; one inside it is in place.
TEST(ArrayBufferBuiltins, ARetainedBlockIsLeftAsItIs) {
  Machine m;
  Eval(m, std::string(kPrelude) + "var a = buf(9000, 400000), b, c = buf(9000); 0;");
  number(m, "a");
  number(m, "c");
  GLECMA_DataBlock * held = block_named(m, "a");
  GLECMA_DataBlock * other = block_named(m, "c");
  glecma_block_retain(held);
  glecma_block_retain(other);
  Eval(m, "a.resize(100000); b = c.transfer(100); 0;");
  EXPECT_NE(block_named(m, "a"), held);
  EXPECT_NE(block_named(m, "b"), other);
  EXPECT_TRUE(numbered(m, "a", 0, 9000));
  EXPECT_TRUE(numbered(m, "b", 0, 100));
  EXPECT_EQ(gcu_atomic_size_load(&held->refs), 1u);
  EXPECT_EQ(gcu_atomic_size_load(&other->refs), 1u);
  EXPECT_EQ(held->length, 9000u);
  EXPECT_EQ(held->base[8999], 1 + 8999 % 251);
  EXPECT_EQ(other->length, 9000u);
  EXPECT_EQ(other->base[8999], 1 + 8999 % 251);
  glecma_block_release(held);
  glecma_block_release(other);
  // The same length moves the block, whoever else has it.
  held = block_named(m, "a");
  glecma_block_retain(held);
  Eval(m, "b = a.transfer(); 0;");
  EXPECT_EQ(block_named(m, "b"), held);
  EXPECT_EQ(gcu_atomic_size_load(&held->refs), 2u);
  glecma_block_release(held);
}

struct HostBytes {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(10008, 0);
  int released = 0;
};

// A buffer over a host's storage: transfer copies the bytes and gives the storage back, and one with a key is not detached.
TEST(ArrayBufferBuiltins, AHostsStorageIsCopiedAndGivenBack) {
  Machine m;
  Eval(m, kPrelude);
  static int key = 0;
  for (const void * detach_key : {static_cast<const void *>(nullptr), static_cast<const void *>(&key)}) {
    for (const char * call : {"b = a.transfer(); 0;", "b = a.transfer(12000); 0;", "b = a.transfer(5); 0;"}) {
      HostBytes host;
      GLECMA_DataBlockOps ops{};
      ops.struct_size = sizeof(ops);
      ops.release = [](void * user, void *, size_t) { static_cast<HostBytes *>(user)->released++; };
      ops.detach_key = detach_key;
      GLECMA_DataBlock * block = nullptr;
      ASSERT_EQ(glecma_block_new_host(m.w.agent, &ops, &host, host.bytes.data(), 10000, 10008, &block, nullptr), GLECMA_BLOCK_DONE);
      {
        Scope inner(m.w.agent);
        GLECMA_Handle object = GLECMA_NO_HANDLE;
        ASSERT_EQ(glecma_array_buffer_of_block(m.w.agent, GLECMA_NO_HANDLE, block, GLECMA_BLOCK_FIXED, &object, nullptr), GLECMA_OK);
        ASSERT_TRUE(set_value(m.w.agent, global_of(m), name_key(m.w.agent, "a"), object));
      }
      number(m, "a");
      Eval(m, "Object.setPrototypeOf(a, P); var b = null; 0;");
      if (detach_key != nullptr) {
        EXPECT_EQ(Eval(m, std::string("var r; try { ") + call + " } catch (e) { r = e.name + is(a) + b; } r;"), "TypeError10000/10000null");
        EXPECT_EQ(host.released, 0);
        Scope inner(m.w.agent);
        GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
        ASSERT_EQ(glecma_buffer_detach(m.w.agent, hold(m.w.agent, get_value(m.w.agent, global_of(m), name_key(m.w.agent, "a"))), detach_key, &out, nullptr), GLECMA_OK);
        EXPECT_EQ(host.released, 1);
      } else {
        Eval(m, call);
        EXPECT_EQ(host.released, 1) << call;
        const size_t length = block_named(m, "b")->length;
        EXPECT_TRUE(numbered(m, "b", 0, length < 10000 ? length : 10000)) << call;
        EXPECT_EQ(Eval(m, "is(a);"), "0/0d");
      }
    }
  }
}

// Bytes that cannot be had, from the allocator or under the budget, are a RangeError the script goes on from, with every buffer
// as it was; there is no pause.
TEST(ArrayBufferBuiltins, RefusedBytesAreARangeErrorAndChangeNothing) {
  const char * const calls[] = {"buf(BIG)", "buf(BIG, 2 * BIG)", "a.resize(BIG)", "a.transfer(BIG)", "a.transferToFixedLength(BIG)", "wide.slice()"};
  for (bool budget : {false, true}) {
    for (const char * call : calls) {
      Machine m;
      Eval(m, std::string(kPrelude) + "var BIG = 4 << 20, a = buf(100, 2 * BIG), wide = buf(2, 2 * BIG), r; 0;");
      number(m, "a");
      Eval(m, "wide.resize(BIG); 0;");
      ASSERT_EQ(grheap_collect(m.w.heap), GRHEAP_OK);
      const uint64_t external = grcore_context_memory_external(m.w.ctx);
      const uint64_t refused = glecma_external_stats(m.w.agent).blocks_refused;
      const uint64_t limit = grcore_context_memory_limit(m.w.ctx);
      if (budget) {
        ASSERT_EQ(grcore_context_set_memory_bytes(m.w.ctx, grcore_context_memory_in_use(m.w.ctx) + (3 << 20)), GRCORE_OK);
      } else {
        m.w.allocator.fail_over(1 << 20);
      }
      const std::string source = std::string("r = 0; try { r = ") + call + "; } catch (e) { r = e.name + is(a) + is(wide); } r;";
      EXPECT_EQ(Eval(m, source), "RangeError100/8388608r4194304/8388608r") << call << budget;
      EXPECT_EQ(m.pauses, 0u);
      EXPECT_EQ(glecma_external_stats(m.w.agent).blocks_refused, refused + 1u) << call << budget;
      EXPECT_EQ(grcore_context_memory_external(m.w.ctx), external) << call << budget;
      EXPECT_TRUE(numbered(m, "a", 0, 100));
      m.w.allocator.reset();
      ASSERT_EQ(grcore_context_set_memory_bytes(m.w.ctx, limit), GRCORE_OK);
      EXPECT_EQ(Eval(m, std::string("r = 0; try { r = ") + call + "; r = 'had'; } catch (e) { r = e.name; } r;"), "had") << call << budget;
    }
  }
}

// The operations, over a buffer `a` of 8000 bytes that may have 200000, and a program that asks for one again when it is a
// RangeError, as it is while the bytes cannot be had, and after four of those gives up. What grows does so past the largest
// page granule, so that it asks for bytes under each.
static const char * const kOperations[] = {"buf(5000)", "buf(10, 5000)", "(a.resize(150000), a)", "(a.resize(3), a)", "a.transfer()", "a.transfer(150000)", "a.transferToFixedLength(9)", "a.slice(5)"};

static std::string operation(const char * call) {
  return std::string("var r, tries = 0; function f() { return is(") + call +
      "); } for (;;) { try { r = f(); break; } catch (e) { if (e.name !== 'RangeError') throw e; if (++tries > 3) { r = 'refused '; break; } } } r + is(a) + '#' + tries;";
}

static Copies<Machine> operation_machines() {
  WorldConfig config;
  config.reserve = 0;
  return Copies<Machine>([config] {
    auto m = std::make_unique<Machine>(config);
    Eval(*m, std::string(kPrelude) + "var a = buf(8000, 200000); 0;");
    return m;
  });
}

static std::string before_tries(const std::string & text) { return text.substr(0, text.find('#')); }

// Every allocation of every operation refused in turn. Refused bytes are the RangeError, and the operation asked again gives
// the answer it has with nothing refused; any other refusal of the budget pauses the run, which goes on to the same answer
// with no try refused, and any other of the allocator ends it. No script sees either.
TEST(ArrayBufferBuiltins, EveryAllocationRefusedInTurnLeavesTheAnswer) {
  for (GLECMA_FaultKind kind : {GLECMA_FAULT_BUDGET, GLECMA_FAULT_OOM}) {
    for (const char * call : kOperations) {
      if (HasFailure()) {
        return; // the sweeps below stop at the first, and would say as much of every later call
      }
      const std::string source = operation(call);
      Copies<Machine> machines = operation_machines();
      const std::string expected = machines.step([&](Machine & m, StepResult & out) { out.text = m.Run(source).text; }).text;
      ASSERT_EQ(expected.substr(before_tries(expected).size()), "#0") << call;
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
      // A shrink and a move ask for no bytes.
      const bool asks = std::strstr(call, "(3)") == nullptr && std::strcmp(call, "a.transfer()") != 0 && std::strstr(call, "(9)") == nullptr;
      EXPECT_EQ(blocks, asks ? 1u : 0u) << call << static_cast<int>(kind);
      // A refused budget pauses, but for what a native allocates in its own C frame, which ends the run.
      EXPECT_GE(kind == GLECMA_FAULT_BUDGET ? paused : unwound, 1u) << call;
      EXPECT_LE(kind == GLECMA_FAULT_BUDGET ? unwound : paused, kind == GLECMA_FAULT_BUDGET ? 2u : 0u) << call;
    }
  }
}

// With every amount of room, from none at all: the run pauses where something other than bytes does not fit, and
// with the budget raised the step runs again, once in all; or the bytes are refused, and nothing is changed. The calls that
// make a buffer of their own pause with no room, in every arm; the others find room in the heap as it is.
TEST(ArrayBufferBuiltins, AnOperationPastTheBudgetResumesToItsAnswer) {
  for (const char * call : kOperations) {
    if (HasFailure()) {
      return;
    }
    size_t paused = 0;
    const std::string source = operation(call);
    Copies<Machine> machines = operation_machines();
    const std::string expected = machines.step([&](Machine & m, StepResult & out) { out.text = m.Run(source).text; }).text;
    for (uint64_t room = 0; !HasFailure(); room += tortured() ? std::max<uint64_t>(512, room / 2) : std::max<uint64_t>(128, room / 8)) {
      ASSERT_LT(room, 256u << 20) << call;
      const StepResult out = machines.step([&](Machine & m, StepResult & result) {
        m.room = room;
        const Ran ran = m.Run(source);
        result.n[0] = m.pauses;
        result.n[1] = ran.result == GRCORE_OK;
        result.n[2] = ran.text.compare(0, 8, "refused ") == 0;
        if (ran.result != GRCORE_OK) {
          EXPECT_EQ(grcore_context_unwind_reason(m.w.ctx), GRCORE_UNWIND_OUT_OF_MEMORY) << call << " with room " << room;
        } else if (result.n[2] != 0) {
          EXPECT_EQ(before_tries(ran.text), "refused 8000/200000r") << call << " with room " << room;
        } else {
          EXPECT_EQ(before_tries(ran.text), before_tries(expected)) << call << " with room " << room;
        }
      });
      paused += out.n[0] != 0;
      if (out.n[0] == 0 && out.n[1] != 0 && out.n[2] == 0) {
        break;
      }
    }
    if (std::strncmp(call, "buf(", 4) == 0 || std::strncmp(call, "a.slice(", 8) == 0) {
      EXPECT_GE(paused, 1u) << call;
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
