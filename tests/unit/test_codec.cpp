/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// Uint8Array in base64 and hexadecimal (clause 23.3): the order of the steps, what is refused, and what a view that changes
// between two steps of a kernel comes to. The alphabets and the rules of the last group are compared with the edition's
// algorithms over many texts by tests/data/builtins/uint8array-codec.js.

#include "../machine_copies.h"

#include "buffer/block.h"
#include "interp/kernel.h"
#include "object/buffer_object.h"
#include "object/view_object.h"

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

// buf(n, max): a buffer. v: a value whose conversion logs, and may do something. look(o): the options o, each read logged. d(x): a view's extent. kill(b): detaches b. log: what was done, before the answer.
const char * const kPrelude =
    "var log = '';"
    " function buf(n, max) { return max === undefined ? new ArrayBuffer(n) : new ArrayBuffer(n, {maxByteLength: max}); }"
    " function v(name, value, f) { return {valueOf: function () { log += name + ' '; if (f) f(); return value; }}; }"
    ""
    " function JSONish(r) { return '{' + Object.keys(r).map(function (k) { return k + ':' + r[k]; }).join() + '}'; }"
    " function look(o) { return new Proxy(o, {get: function (t, k) { log += String(k) + ' '; return t[k]; }}); }"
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

TEST(Codec, TheMethods) {
  const Case cases[] = {
      {"['fromBase64', 'fromHex'].map(function (k) { var f = Uint8Array[k]; return f.name + f.length; }).join()", "fromBase641,fromHex1"},
      {"['toBase64', 'setFromBase64', 'toHex', 'setFromHex'].map(function (k) { var f = Uint8Array.prototype[k]; return f.name + f.length; }).join()", "toBase640,setFromBase641,toHex0,setFromHex1"},
      {"'fromHex' in Uint8ClampedArray || 'toHex' in Int8Array.prototype || 'fromBase64' in Object.getPrototypeOf(Uint8Array)", "false"},
      {"new Uint8Array([72, 105, 33, 255]).toBase64()", "SGkh/w=="}, {"new Uint8Array([255, 239]).toBase64({alphabet: 'base64url', omitPadding: 1})", "_-8"}, {"new Uint8Array([0, 171]).toHex()", "00ab"}, {"new Uint8Array(0).toHex() + new Uint8Array(0).toBase64()", ""},
      {"Uint8Array.fromBase64('SGkh/w==').join()", "72,105,33,255"}, {"Uint8Array.fromHex('00aB').join()", "0,171"},
      {"(function () { var t = new Uint8Array(4), r = t.setFromBase64('SGkh/w=='); return t.join() + JSONish(r); })()", "72,105,33,255{read:8,written:4}"},
      {"(function () { var t = new Uint8Array(3), r = t.setFromHex('01020304'); return t.join() + JSONish(r); })()", "1,2,3{read:6,written:3}"},
      // What is not coerced, and whose object is made: always a Uint8Array.
      {"Uint8Array.fromBase64(v('text', ''))", "TypeError"}, {"Uint8Array.fromHex(12)", "TypeError"}, {"new Uint8Array(1).setFromHex(v('text', ''))", "TypeError"}, {"new Uint8Array(1).setFromBase64({}, look({}))", "TypeError"},
      {"(function () { class D extends Uint8Array {} return [D.fromHex('00').constructor === Uint8Array, Uint8Array.fromHex.call(undefined, '00').length, Object.getPrototypeOf(Uint8Array.fromBase64('AA==').buffer) === ArrayBuffer.prototype].join(); })()", "true,1,true"},
      {"['toHex', 'toBase64', 'setFromHex', 'setFromBase64'].map(function (k) { return [undefined, {}, new Int8Array(1), new Uint8ClampedArray(1), buf(1), new DataView(buf(1))].map(function (x) { try { Uint8Array.prototype[k].call(x, '', look({})); return '-'; } catch (e) { return e.name[0]; } }).join(''); }).join()", "TTTTTT,TTTTTT,TTTTTT,TTTTTT"},
      // The options: read in order, each checked before the next is read, none coerced but omitPadding.
      {"Uint8Array.fromBase64('AA', look({})).length", "alphabet lastChunkHandling 1"}, {"new Uint8Array(1).toBase64(look({}))", "alphabet omitPadding AA=="}, {"new Uint8Array(1).setFromBase64('AA', look({})).read", "alphabet lastChunkHandling 2"},
      {"Uint8Array.fromBase64('AA', look({alphabet: 'BASE64'}))", "alphabet TypeError"}, {"Uint8Array.fromBase64('AA', look({alphabet: Object('base64')}))", "alphabet TypeError"}, {"Uint8Array.fromBase64('AA', look({alphabet: null}))", "alphabet TypeError"},
      {"Uint8Array.fromBase64('!', look({lastChunkHandling: 'none'}))", "alphabet lastChunkHandling TypeError"}, {"new Uint8Array(1).toBase64(look({alphabet: v('a', 'base64')}))", "alphabet TypeError"},
      {"[null, 1, '', true, Symbol()].map(function (o) { try { return Uint8Array.fromBase64('', o).length; } catch (e) { return e.name; } }).join()", "TypeError,TypeError,TypeError,TypeError,TypeError"},
      {"Uint8Array.fromBase64('', function () {}).length", "0"}, {"new Uint8Array(1).toBase64({omitPadding: v('omit', 0)})", "AA"},
      // The view is measured after the options, and before the text is looked at.
      {"(function () { var b = buf(2), t = new Uint8Array(b); return t.toBase64({get alphabet() { log += 'alphabet '; kill(b); }}); })()", "alphabet TypeError"},
      {"(function () { var b = buf(2), t = new Uint8Array(b); return t.setFromBase64('!', {get lastChunkHandling() { log += 'last '; kill(b); }}); })()", "last TypeError"},
      {"(function () { var b = buf(4, 8), t = new Uint8Array(b); return JSONish(t.setFromBase64('AAAAAAAA', {get alphabet() { b.resize(3); }})); })()", "{read:4,written:3}"},
      {"(function () { var b = buf(4, 8), t = new Uint8Array(b, 1); return t.toBase64({get omitPadding() { b.resize(3); }}); })()", "AAA="},
      {"(function () { var b = buf(2), t = new Uint8Array(b); kill(b); return ['toHex', 'setFromHex'].map(function (k) { try { t[k]('0'); } catch (e) { return e.name; } }).join(); })()", "TypeError,TypeError"},
      // What stood before an error of the text is written.
      {"(function () { var t = new Uint8Array(4); try { t.setFromHex('0102!!'); } catch (e) { return e.name + t.join(); } })()", "SyntaxError1,2,0,0"},
      {"(function () { var t = new Uint8Array(4); try { t.setFromBase64('AQID!'); } catch (e) { return e.name + t.join(); } })()", "SyntaxError1,2,3,0"},
      {"(function () { var t = new Uint8Array(2); return [JSONish(t.setFromHex('0102!!')), JSONish(t.setFromBase64('AQID!!')), JSONish(t.subarray(2).setFromBase64('!'))].join(); })()", "{read:4,written:2},{read:0,written:0},{read:0,written:0}"},
      {"new Uint8Array(0).setFromHex('0')", "SyntaxError"},
  };
  check(cases);
}

// A result is made at the most the text can come to, and cut; past `buffer_bytes` that is not refused, the bytes being counted
// first, and an error of the text comes before one of the length.
TEST(Codec, TheLimitIsOfWhatWasDecoded) {
  Machine m;
  Eval(m, std::string(kPrelude) + "var long = 'AAAA'.repeat(3000), spaced = 'AAAA' + ' '.repeat(12000);");
  m.w.agent->options[GLECMA_OPTION_BUFFER_BYTES] = 1000;
  const auto answer = [&](const char * call) {
    return Eval(m, std::string("var __r; try { __r = String(") + call + "); } catch (e) { __r = e.name; } __r;");
  };
  EXPECT_EQ(answer("d(Uint8Array.fromBase64(spaced)) + Uint8Array.fromBase64(spaced).buffer.byteLength"), "3@0 3");
  EXPECT_EQ(answer("Uint8Array.fromBase64(long)"), "RangeError");
  EXPECT_EQ(answer("Uint8Array.fromBase64(long + '!')"), "SyntaxError");
  EXPECT_EQ(answer("Uint8Array.fromHex(long)"), "RangeError");
  EXPECT_EQ(answer("Uint8Array.fromHex(long + '!!')"), "SyntaxError");
  EXPECT_EQ(answer("Uint8Array.fromHex('00'.repeat(1001))"), "RangeError"); // of one step
  EXPECT_EQ(answer("d(Uint8Array.fromHex('00'.repeat(1000)))"), "1000@0 ");
  m.w.agent->options[GLECMA_OPTION_STRING_UNITS] = 100;
  EXPECT_EQ(answer("new Uint8Array(50).toHex().length + new Uint8Array(75).toBase64().length"), "200");
  EXPECT_EQ(answer("new Uint8Array(51).toHex()"), "RangeError");
  EXPECT_EQ(answer("new Uint8Array(76).toBase64()"), "RangeError");
  EXPECT_EQ(answer("new Uint8Array(76).toBase64({omitPadding: true})"), "RangeError");
}

// A pause between two steps may run code that changes the buffer. Each step looks again: a decode whose target became shorter
// ends there and says how much it wrote, one whose target grew keeps the length it began with, and an encode whose source
// became shorter is a TypeError.
TEST(Codec, AStepLooksAtTheViewAgain) {
  Machine m;
  Eval(m, "var b = new ArrayBuffer(9000, {maxByteLength: 20000}), t = new Uint8Array(b);");
  GLECMA_Agent * agent = m.w.agent;
  GLECMA_Handle view = hold(agent, m.Run("t").value), buffer = hold(agent, m.Run("b").value);
  GLECMA_Handle text = hold(agent, m.Run("'abcd'.repeat(5000)").value);
  GLECMA_Handle undefined = hold(agent, GLECMA_UNDEFINED), zero = hold(agent, glecma_number(0.0));
  // Runs a kernel to its end, the buffer given another length after the first step; the status it ended with.
  const auto run = [&](const char * id, std::vector<GLECMA_Handle> args, uint64_t length, GLECMA_Handle * out) {
    const GLECMA_KernelInfo * info = glecma_kernel_info(glecma_kernel_find(id));
    EXPECT_EQ(info->arity, args.size()) << id;
    EXPECT_EQ(glecma_buffer_resize(agent, buffer, 9000, nullptr, nullptr), GLECMA_BLOCK_DONE);
    args.back() = hold(agent, GLECMA_UNDEFINED);
    for (int step = 0;; step++) {
      GLECMA_KernelCall call = {agent, args.data(), info->arity, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
      const GLECMA_KernelStatus status = info->fn(&call);
      if (status != GLECMA_KSTATUS_MORE) {
        EXPECT_GE(step, 1) << id;
        *out = call.result;
        return status;
      }
      EXPECT_EQ(glecma_handle_set(agent, args.back(), get(agent, call.result)), GLECMA_OK);
      if (step == 0) {
        EXPECT_EQ(glecma_buffer_resize(agent, buffer, length, nullptr, nullptr), GLECMA_BLOCK_DONE);
      }
    }
  };
  const auto written = [&](GLECMA_Handle list) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    EXPECT_EQ(glecma_slots_get(agent, list, 1, &v), GLECMA_OK);
    return glecma_number_value(v);
  };
  // Whether the buffer is `length` bytes, the first 9000 of them the pattern over and over and the rest zero.
  const auto holds = [&](uint64_t length, const std::vector<uint8_t> & pattern) {
    const GLECMA_DataBlock * block = glecma_buffer_block(agent, get(agent, buffer));
    bool same = block->length == length;
    for (size_t i = 0; same && i < block->length; i++) {
      same = block->base[i] == (i < 9000 ? pattern[i % pattern.size()] : 0);
    }
    return same;
  };
  GLECMA_Handle out = GLECMA_NO_HANDLE;
  for (const uint64_t length : {0u, 100u, 3072u, 4000u, 8999u, 9000u, 20000u}) {
    // A step of base64 stores 3072 bytes, and one of hexadecimal 2048.
    const double most = static_cast<double>(std::min<uint64_t>(length, 9000u));
    ASSERT_EQ(run("uint8array_from_base64", {text, undefined, zero, view, undefined, undefined}, length, &out), GLECMA_KSTATUS_DONE);
    EXPECT_EQ(written(out), std::max(most, 3072.0)) << length;
    EXPECT_TRUE(holds(length, {105, 183, 29})) << length;
    ASSERT_EQ(run("uint8array_from_hex", {text, view, undefined, undefined}, length, &out), GLECMA_KSTATUS_DONE);
    EXPECT_EQ(written(out), std::max(most, 2048.0)) << length;
    EXPECT_TRUE(holds(length, {171, 205})) << length;
    for (const char * id : {"uint8array_to_base64", "uint8array_to_hex"}) {
      const bool base64 = std::strcmp(id, "uint8array_to_base64") == 0;
      const GLECMA_KernelStatus status = base64 ? run(id, {view, undefined, undefined, undefined}, length, &out) : run(id, {view, undefined}, length, &out);
      ASSERT_EQ(status, length < 9000u ? GLECMA_KSTATUS_THREW : GLECMA_KSTATUS_DONE) << id << length;
      if (status == GLECMA_KSTATUS_DONE) {
        EXPECT_EQ(glecma_string_value_length(get(agent, out)), base64 ? 12000u : 18000u) << length;
      } else {
        (void)glecma_agent_set_root(agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
      }
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
