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

#include <ghoti.io/runtime-core/b/budget.h>

// The views of a buffer (object/view_object.h): what one read of a view answers as its buffer shrinks, grows and goes, and
// the internal methods of clause 10.4.5, driven by script over views made here.

#include "../machine_copies.h"

#include "bigint/bigint.h"
#include "buffer/block.h"
#include "interp/convert.h"
#include "object/buffer_object.h"
#include "object/view_object.h"

#include <cstring>
#include <functional>
#include <string>
#include <vector>

using namespace glecma_test;

namespace {

GLECMA_Handle buffer_of(GLECMA_Agent * agent, uint64_t length, uint64_t max = GLECMA_BLOCK_FIXED) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_BlockAnswer answer = GLECMA_BLOCK_OOM;
  EXPECT_EQ(glecma_array_buffer_create(agent, GLECMA_NO_HANDLE, length, max, &h, &answer, nullptr), GLECMA_OK);
  EXPECT_EQ(answer, GLECMA_BLOCK_DONE);
  return h;
}

GLECMA_Handle view_of(GLECMA_Agent * agent, GLECMA_ElementKind kind, GLECMA_Handle buffer, uint64_t offset, uint64_t length,
    GLECMA_Handle proto = GLECMA_NO_HANDLE) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(kind == GLECMA_KIND_COUNT
          ? glecma_data_view_create(agent, proto, buffer, offset, length, &h, nullptr)
          : glecma_typed_array_create(agent, proto, kind, buffer, offset, length, &h, nullptr),
      GLECMA_OK);
  return h;
}

struct Case {
  const char * source;
  const char * value;
};

void define(Machine & m, const char * name, GLECMA_Handle value) {
  GLECMA_Handle global = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
  GLECMA_PropertyDescriptor d{};
  d.fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
  d.writable = d.enumerable = d.configurable = true;
  d.value = value;
  bool ok = false;
  ASSERT_EQ(glecma_object_define_own_property(m.w.agent, global, name_key(m.w.agent, name), &d, &ok, nullptr), GLECMA_OK);
  ASSERT_TRUE(ok);
}

// Each case in a machine of its own, twice: with the fast paths and without. In it: `fb`, a fixed buffer of 8 bytes, and `f`,
// a Uint8 view of all of it; `rb`, a buffer of 8 bytes that can have 16, with `t` (Uint8, tracking), `t4` (Int32, tracking
// from byte 4), `r` (Uint8, bytes 2 to 5), `d` (Float64, tracking) and `big` (BigInt64, tracking); `dv`, a DataView of fb. The
// views' prototype is `vp`, an ordinary object with a property `9`, one `1.5` and one `named`.
template <size_t N>
void check(const Case (&cases)[N]) {
  for (bool general : {false, true}) {
    for (const Case & c : cases) {
      Machine m;
      GLECMA_Agent * a = m.w.agent;
      glecma_agent_set_slow_paths_only(a, general);
      Eval(m, "var vp = {9: 'proto', '1.5': 'proto', '-0': 'proto', named: 'proto'}; var log = '';"
              " function v(name, value, f) { return {valueOf: function () { log += name + ' '; if (f) f(); return value; }}; }"
              " function own(o, k) { var d = Object.getOwnPropertyDescriptor(o, k); return d && [d.value, d.writable, d.enumerable, d.configurable].join(); }"
              " 0;");
      {
        Scope scope(a);
        GLECMA_Handle global = GLECMA_NO_HANDLE;
        ASSERT_EQ(glecma_realm_global_object(a, m.realm, &global, nullptr), GLECMA_OK);
        GLECMA_Handle proto = hold(a, get_value(a, global, name_key(a, "vp")));
        // The buffers' prototype is the program's, so that a case can resize one.
        Eval(m, "var fb = new ArrayBuffer(8), rb = new ArrayBuffer(8, {maxByteLength: 16});");
        GLECMA_Handle fb = hold(a, get_value(a, global, name_key(a, "fb"))), rb = hold(a, get_value(a, global, name_key(a, "rb")));
        define(m, "f", view_of(a, GLECMA_KIND_UINT8, fb, 0, 8, proto));
        define(m, "t", view_of(a, GLECMA_KIND_UINT8, rb, 0, GLECMA_VIEW_TRACKS, proto));
        define(m, "t4", view_of(a, GLECMA_KIND_INT32, rb, 4, GLECMA_VIEW_TRACKS, proto));
        define(m, "r", view_of(a, GLECMA_KIND_UINT8, rb, 2, 4, proto));
        define(m, "d", view_of(a, GLECMA_KIND_FLOAT64, rb, 0, GLECMA_VIEW_TRACKS, proto));
        define(m, "big", view_of(a, GLECMA_KIND_BIGINT64, rb, 0, GLECMA_VIEW_TRACKS, proto));
        define(m, "dv", view_of(a, GLECMA_KIND_COUNT, fb, 0, 8, proto));
      }
      EXPECT_EQ(Eval(m, std::string("var __r; try { __r = String((") + c.source + ")); } catch (e) { __r = e.name || e; } log + __r;"), c.value)
          << c.source << (general ? " (general)" : "");
    }
  }
}

}  // namespace

TEST(Views, OneReadOfAViewAnswersItsBoundsAndItsLength) {
  World w;
  Scope scope(w.agent);
  const uint64_t tracks = GLECMA_VIEW_TRACKS;
  const struct {
    GLECMA_ElementKind kind;
    uint64_t offset, length;
    uint64_t bytes; // the buffer's length now, of at most 64
    bool out;
    uint64_t expected;
  } rows[] = {
      {GLECMA_KIND_UINT8, 0, 8, 8, false, 8}, {GLECMA_KIND_UINT8, 0, 8, 7, true, 0}, {GLECMA_KIND_UINT8, 0, 8, 64, false, 8},
      {GLECMA_KIND_UINT8, 8, 0, 8, false, 0}, {GLECMA_KIND_UINT8, 8, 0, 7, true, 0}, {GLECMA_KIND_INT32, 4, 2, 12, false, 2},
      {GLECMA_KIND_INT32, 4, 2, 11, true, 0}, {GLECMA_KIND_INT32, 4, 2, 0, true, 0}, {GLECMA_KIND_INT32, 0, 0, 0, false, 0},
      {GLECMA_KIND_UINT8, 0, tracks, 0, false, 0}, {GLECMA_KIND_UINT8, 3, tracks, 3, false, 0}, {GLECMA_KIND_UINT8, 3, tracks, 2, true, 0},
      {GLECMA_KIND_INT32, 4, tracks, 15, false, 2}, {GLECMA_KIND_INT32, 4, tracks, 16, false, 3}, {GLECMA_KIND_INT32, 4, tracks, 7, false, 0},
      {GLECMA_KIND_FLOAT64, 8, tracks, 23, false, 1}, {GLECMA_KIND_COUNT, 3, 5, 8, false, 5}, {GLECMA_KIND_COUNT, 3, 5, 7, true, 0},
      {GLECMA_KIND_COUNT, 3, tracks, 10, false, 7}, {GLECMA_KIND_COUNT, 3, tracks, 2, true, 0},
      // Lengths whose product with the width wraps 64 bits, and an offset past every address: neither passes for a small one.
      {GLECMA_KIND_FLOAT64, 0, uint64_t{1} << 61, 64, true, 0}, {GLECMA_KIND_INT32, 0, (uint64_t{1} << 62) + 1, 64, true, 0},
      {GLECMA_KIND_UINT8, UINT64_MAX - 7, tracks, 64, true, 0},
  };
  for (const auto & row : rows) {
    Scope inner(w.agent);
    GLECMA_Handle b = buffer_of(w.agent, 0, 64);
    GLECMA_Handle v = view_of(w.agent, row.kind, b, row.offset, row.length);
    ASSERT_EQ(glecma_buffer_resize(w.agent, b, row.bytes, nullptr, nullptr), GLECMA_BLOCK_DONE);
    const GLECMA_Witness n = glecma_witness_of_view(w.agent, get(w.agent, v), GLECMA_LENGTH_SEQ_CST);
    EXPECT_EQ(n.out_of_bounds, row.out) << row.kind << " " << row.offset << " " << row.length << " " << row.bytes;
    EXPECT_EQ(n.length, row.expected) << row.kind << " " << row.offset << " " << row.length << " " << row.bytes;
    EXPECT_EQ(n.buffer_length, row.bytes);
    EXPECT_EQ(n.width, row.kind == GLECMA_KIND_COUNT ? 1u : glecma_kind_width(row.kind));
    if (!row.out) {
      EXPECT_EQ(n.start, row.offset);
    }
    EXPECT_EQ(glecma_view_tracks(w.agent, get(w.agent, v)), row.length == tracks);
    EXPECT_EQ(glecma_view_byte_offset(w.agent, get(w.agent, v)), row.offset);
    EXPECT_EQ(glecma_view_buffer(w.agent, get(w.agent, v)), get(w.agent, b));
    EXPECT_EQ(glecma_typed_array_kind(w.agent, get(w.agent, v)), row.kind);
    EXPECT_EQ(glecma_value_is_typed_array(w.agent, get(w.agent, v)), row.kind != GLECMA_KIND_COUNT);
    EXPECT_EQ(glecma_value_is_data_view(w.agent, get(w.agent, v)), row.kind == GLECMA_KIND_COUNT);
    // Detached: out of bounds, whatever it was.
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    ASSERT_EQ(glecma_buffer_detach(w.agent, b, nullptr, &out, nullptr), GLECMA_OK);
    const GLECMA_Witness gone = glecma_witness_of_view(w.agent, get(w.agent, v), GLECMA_LENGTH_SEQ_CST);
    EXPECT_TRUE(gone.out_of_bounds);
    EXPECT_EQ(gone.length, 0u);
  }
  // What is no view.
  GLECMA_Handle b = buffer_of(w.agent, 8);
  for (GLECMA_Value v : {GLECMA_UNDEFINED, glecma_number(1), get(w.agent, b)}) {
    EXPECT_TRUE(glecma_witness_of_view(w.agent, v, GLECMA_LENGTH_SEQ_CST).out_of_bounds);
    EXPECT_EQ(glecma_view_buffer(w.agent, v), GLECMA_UNDEFINED);
    EXPECT_EQ(glecma_typed_array_kind(w.agent, v), GLECMA_KIND_COUNT);
    EXPECT_FALSE(glecma_view_tracks(w.agent, v));
  }
}

TEST(Views, ANumericKeyIsTheTextOfANumber) {
  World w;
  Scope scope(w.agent);
  const uint64_t none = UINT64_MAX;
  const struct {
    const char * text;
    bool numeric;
    uint64_t index;
  } rows[] = {
      {"0", true, 0}, {"7", true, 7}, {"4294967294", true, 4294967294u}, {"4294967295", true, 4294967295u}, {"9007199254740991", true, 9007199254740991u},
      {"9007199254740992", true, none}, {"-0", true, none}, {"-1", true, none}, {"1.5", true, none}, {"0.1", true, none}, {"1e+21", true, none},
      {"1e-7", true, none}, {"-1.7976931348623157e+308", true, none}, {"5e-324", true, none}, {"Infinity", true, none}, {"-Infinity", true, none}, {"NaN", true, none},
      {"", false, none}, {"00", false, none}, {"01", false, none}, {"1.0", false, none}, {"+1", false, none}, {"1e21", false, none}, {"1E+21", false, none}, {".5", false, none},
      {"0x1", false, none}, {" 1", false, none}, {"1 ", false, none}, {"-", false, none}, {"--1", false, none}, {"-00", false, none}, {"9007199254740993", false, none}, {"nan", false, none},
      {"-NaN", false, none}, {"NaN ", false, none}, {"Infinit", false, none}, {"Name", false, none}, {"I", false, none}, {"length", false, none},
      {"1111111111111111111111111111111111111111111111111111111111", false, none},
  };
  for (const auto & row : rows) {
    uint64_t index = 5;
    EXPECT_EQ(glecma_key_numeric(get(w.agent, name_key(w.agent, row.text)), &index), row.numeric) << row.text;
    EXPECT_EQ(index, row.index) << row.text;
  }
}

TEST(Views, TheInternalMethodsOfAnElement) {
  const Case cases[] = {
      // [[Get]] and [[HasProperty]]: a numeric key never reaches the prototype.
      {"[f[0], f[7], f[8], f[9], f['9'], f[-1], f['-0'], f[-0], f['1.5'], f[1.5], f.named, f['1.0']].join()", "0,0,,,,,,0,,,proto,"},
      {"[0 in f, 8 in f, 9 in f, '-0' in f, 1.5 in f, 'named' in f, 'x' in f].join()", "true,false,false,false,false,true,false"},
      {"Reflect.get(f, '9', 1) === undefined && Reflect.has(f, '7')", "true"},
      // [[Set]].
      {"(f[1] = 257, f[2] = -1, f[3] = '3.9', f[4] = null, f[5] = true, f[6] = undefined, f[7] = NaN, [0,1,2,3,4,5,6,7].map(function (i) { return f[i]; }).join())", "0,1,255,3,0,1,0,0"},
      {"(f[8] = 1, f['-0'] = 1, f['1.5'] = 1, f[-1] = 1, f[NaN] = 1, Reflect.ownKeys(f).join())", "0,1,2,3,4,5,6,7"},
      {"(function () { 'use strict'; f[8] = 1; f['1.5'] = 2; f[0] = 3; return f[0] + '' + f[8]; })()", "3undefined"},
      {"(f['1.0'] = 1, f['1e21'] = 2, Reflect.ownKeys(f).join())", "0,1,2,3,4,5,6,7,1.0,1e21"},
      {"[Reflect.set(f, 0, 9), Reflect.set(f, 99, 9), f[0]].join()", "true,true,9"},
      {"(function () { var o = {}; return [Reflect.set(f, 0, 9, o), o[0], f[0], Reflect.set(f, 99, 9, o), 99 in o].join(); })()", "true,9,0,true,false"},
      {"(function () { var o = {}; return [Reflect.set(o, 0, 300, f), f[0], Reflect.set(o, 99, 9, f), Reflect.set(f, 0, 7, t), t[0], Reflect.set(f, 0, 7, 1)].join(); })()", "true,44,false,true,7,false"},
      // [[GetOwnProperty]] and [[DefineOwnProperty]].
      {"(f[2] = 5, [own(f, 2), own(f, 8), own(f, '-0'), own(f, 'x')].join('|'))", "5,true,true,true|||"},
      {"[{value: 5}, {value: 6, writable: true, enumerable: true, configurable: true}, {}, {writable: false}, {enumerable: false}, {configurable: false}, {get: function () {}}, {set: undefined}]"
       ".map(function (d) { return Reflect.defineProperty(f, 1, d) + '' + f[1]; }).join()", "true5,true6,true6,false6,false6,false6,false6,false6"},
      {"[8, '-0', '1.5', -1].map(function (k) { return Reflect.defineProperty(f, k, {value: v('no', 1)}); }).join()", "false,false,false,false"},
      {"Object.defineProperty(f, 8, {value: 1})", "TypeError"},
      {"(Object.defineProperty(f, 'x', {value: 1}), own(f, 'x'))", "1,false,false,false"},
      // [[Delete]].
      {"[delete f[0], delete f[8], delete f['-0'], delete f['1.5'], delete f.x].join()", "false,true,true,true,true"},
      {"(function () { 'use strict'; delete f[0]; })()", "TypeError"}, {"(function () { 'use strict'; return delete f[8]; })()", "true"},
      // [[OwnPropertyKeys]]: the indices, the strings in the order made, the symbols.
      {"(f.b = 1, f[Symbol.iterator] = 1, f.a = 1, Reflect.ownKeys(f).map(String).join())", "0,1,2,3,4,5,6,7,b,a,Symbol(Symbol.iterator)"},
      {"(function () { var k = ''; r.x = 1; for (var i in r) k += i + ' '; return k; })()", "0 1 2 3 x named "},
      {"(rb.resize(5), [Reflect.ownKeys(t).length, Reflect.ownKeys(t4).length, Reflect.ownKeys(r).length].join())", "5,0,0"},
      {"Object.assign({}, r)[3] + Object.values(r).length", "4"},
      // [[PreventExtensions]].
      {"[f, t, r, d, dv].map(function (o) { return Reflect.preventExtensions(o) + '' + Object.isExtensible(o); }).join()", "truefalse,falsetrue,falsetrue,falsetrue,truefalse"},
      {"Object.freeze(f)", "TypeError"}, {"Object.freeze(t)", "TypeError"}, {"Object.isSealed(Object.seal(f))", "TypeError"}, {"Object.isFrozen(Object.freeze(dv))", "true"},
      // A DataView's indices are ordinary properties.
      {"(dv[0] = 'x', dv['1.5'] = 'y', [dv[0], dv[1], dv['1.5'], dv[9], own(dv, 0), Reflect.ownKeys(dv).join('/')].join())", "x,,y,proto,x,true,true,true,0/1.5"},
      {"[f, t, d, dv, big, fb, {}, 1].map(ArrayBuffer.isView).join()", "true,true,true,true,true,false,false,false"},
  };
  check(cases);
}

TEST(Views, AnElementIsReadAndWrittenAsItsKind) {
  const Case cases[] = {
      {"(d[0] = 1.5, [d[0], t[7], t[6], t4[0]].join())", "1.5,63,248,1073217536"},
      {"(big[0] = -1n, [typeof big[0], big[0], t[3], d[0]].join())", "bigint,-1,255,NaN"},
      {"(big[0] = '258', big[0] += 1n, big[0])", "259"}, {"(big[0] = true, big[0])", "1"},
      {"(big[0] = 2n ** 64n + 5n, big[0])", "5"},
      {"big[0] = 1", "TypeError"}, {"big[5] = 1", "TypeError"}, {"big[0] = undefined", "TypeError"}, {"big[0] = 'x'", "SyntaxError"}, {"big[0] = Symbol()", "TypeError"},
      {"t[0] = 1n", "TypeError"}, {"t[99] = 1n", "TypeError"}, {"t[0] = Symbol()", "TypeError"}, {"t['-0'] = Symbol()", "TypeError"},
      {"(t[0] = '0x' + '0'.repeat(5000) + '7', t[0])", "7"}, {"(t[0] = 7, t[0]++, t[0] += 2, t[0] <<= 1, t[0])", "20"},
      {"(function () { for (var i = 0; i < 8; i++) t[i] = i; rb.resize(6); rb.resize(16); return [0,1,2,3,4,5,6,7,8,15,16].map(function (i) { return t[i]; }).join(); })()", "0,1,2,3,4,5,0,0,0,0,"},
  };
  check(cases);
}

TEST(Views, AValueIsConvertedBeforeTheIndexIsLookedAt) {
  const Case cases[] = {
      {"(t[0] = v('a', 5), t[0])", "a 5"}, {"(t[99] = v('a', 5), t[99])", "a undefined"}, {"(t['-0'] = v('a', 5), t['-0'])", "a undefined"},
      {"(t[1] = v('gone', 5, function () { rb.transfer(); }), t[1])", "gone undefined"},
      {"(t[6] = v('shrunk', 5, function () { rb.resize(3); }), rb.resize(8), t[6])", "shrunk 0"},
      {"(t[12] = v('grown', 5, function () { rb.resize(16); }), t[12])", "grown 5"},
      {"(function () { 'use strict'; t[1] = v('gone', 5, function () { rb.transfer(); }); return t[1]; })()", "gone undefined"},
      {"(big[0] = {valueOf: function () { log += 'b '; return 7n; }}, big[0])", "b 7"}, {"big[0] = v('n', 7)", "n TypeError"},
      {"[Reflect.set(t, 1, v('s', 3)), t[1], Reflect.defineProperty(t, 1, {value: v('d', 4)}), t[1]].join()", "s d true,3,true,4"},
      {"Reflect.defineProperty(t, 1, {value: v('d', 4, function () { rb.transfer(); })})", "d true"},
      {"Reflect.defineProperty(t, 99, {value: v('d', 4)})", "false"}, {"Reflect.set({}, 1, v('r', 4), t)", "r true"},
      {"(t[0] = v('t', 1, function () { throw new RangeError; }))", "t RangeError"},
      {"[t[0] = v('x', 1), 2].length", "x 2"},
  };
  check(cases);
}

// Every routine that delegates.def says a typed array's own methods return: returned by each of them for a real typed array, and
// performed by the image. The driver of the other objects' routines (tests/unit/test_methods.cpp) leaves these out by the names
// of their producers, so a new one has to have its case here.
TEST(Views, EveryRoutineOfATypedArrayIsReturnedAndPerformed) {
  World w;
  Scope scope(w.agent);
  Driver d(w.agent);
  d.use_image(w.ctx);
  GLECMA_Agent * a = w.agent;
  // The elements are BigInts and the value a string: its conversion is the routine's.
  const GLECMA_Handle view = view_of(a, GLECMA_KIND_BIGINT64, buffer_of(a, 16), 0, 2);
  const GLECMA_Handle key = hold(a, glecma_key_of_index(1));
  GLECMA_Handle seven = GLECMA_NO_HANDLE, nine = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>("7"), 1, &seven, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_string_from_latin1(a, reinterpret_cast<const uint8_t *>("9"), 1, &nine, nullptr), GLECMA_OK);
  struct Returned {
    GLECMA_Routine routine;
    std::function<GLECMA_Result(GLECMA_Outcome *)> run;
    int64_t element; // element 1 afterwards
  };
  const std::vector<Returned> cases = {
      {GLECMA_ROUTINE_TYPED_ARRAY_SET_ELEMENT,
          [&](GLECMA_Outcome * o) { return glecma_obj_set(a, view, key, seven, view, o, nullptr); }, 7},
      {GLECMA_ROUTINE_TYPED_ARRAY_SET_ELEMENT,
          [&](GLECMA_Outcome * o) {
            GLECMA_PropertyDescriptor desc{};
            desc.fields = GLECMA_DESC_VALUE;
            desc.value = nine;
            return glecma_obj_define_own_property(a, view, key, &desc, o, nullptr);
          },
          9},
  };
  for (const Returned & c : cases) {
    SCOPED_TRACE(glecma_routine_name(c.routine));
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    ASSERT_EQ(c.run(&o), GLECMA_OK);
    ASSERT_EQ(o.completion, GLECMA_DELEGATE);
    EXPECT_EQ(o.routine, static_cast<uint32_t>(c.routine));
    const Ans answer = d.finish(o, Kind::Bool);
    EXPECT_EQ(answer.c, GLECMA_DONE);
    EXPECT_TRUE(answer.b);
    GLECMA_Handle element = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_typed_array_get(a, get(a, view), 1, &element, nullptr), GLECMA_OK);
    bool lossless = false;
    EXPECT_EQ(glecma_bigint_value_to_int64(get(a, element), &lossless), c.element);
  }
  size_t rows = 0;
#define GLECMA_DELEGATE(id, name, arity, producers)                                                                    \
  if (from_a_typed_array(producers)) {                                                                                 \
    rows++;                                                                                                            \
    EXPECT_GT(d.image_calls[GLECMA_ROUTINE_##id], 0u) << name << " has no case here, and no other test asks for one";  \
  }
#include "object/delegates.def"
#undef GLECMA_DELEGATE
  EXPECT_GT(rows, 0u) << "the producers' names no longer say which routines are a typed array's";
}

TEST(Views, AViewOnAPrototypeChainAnswersForEveryNumericKey) {
  const Case cases[] = {
      {"(function () { var o = Object.create(f); f[1] = 4; return [o[1], o[8], 1 in o, 8 in o, o.named, o['1.5']].join(); })()", "4,,true,false,proto,"},
      // The set of a key the object lacks is the view's: of an index not valid, answered true and nothing made; of a valid one,
      // an own property of the receiver.
      {"(function () { var o = Object.create(f); o[1] = 300; o[8] = 5; o['-0'] = 5; o.x = 1; return [o[1], f[1], Reflect.ownKeys(o).join('/')].join(); })()", "300,0,1/x"},
      {"(function () { 'use strict'; var o = Object.create(f); o[8] = 5; return 8 in o; })()", "false"},
      {"(function () { var a = [1, , 3]; Object.setPrototypeOf(a, f); f[1] = 9; a[5] = 1; a[8] = 2; a[9] = 3; return [a[1], a[4], a[5], a[8], a.length].join(); })()", "9,0,1,,6"},
      {"(function () { var a = []; Object.setPrototypeOf(a, f); a[0] = 1; for (var i = 1; i < 12; i++) a[i] = i; return a.length + '' + Object.keys(a).length; })()", "88"},
      {"(function () { var a = [, , ]; Object.setPrototypeOf(a, f); f[0] = 6; return Array.prototype.join.call(a) + Array.prototype.indexOf.call(a, 6); })()", "6,00"},
      {"(function () { var p = new Proxy(f, {}); p[0] = 5; p[99] = 5; return [p[0], p[99], 0 in p, '1.5' in p, Reflect.ownKeys(p).length, delete p[99]].join(); })()", "5,,true,false,8,true"},
      {"(function () { var a = Array.prototype; f[3] = 3; return [a.indexOf.call(Object.defineProperty(f, 'length', {value: 8}), 3), a.join.call(f), a.reverse.call(f)[4], a.fill.call(f, 7)[0]].join('|'); })()", "3|0,0,0,3,0,0,0,0|3|7"},
      {"(function () { Object.defineProperty(f, 'length', {value: 8, writable: true}); Array.prototype.push.call(f, 1); return f.length + '' + f[8]; })()", "9undefined"},
  };
  check(cases);
}

TEST(Views, TheKeysOfALongViewAreListedInPartsAndOfATooLongOneNotAtAll) {
  Machine m;
  GLECMA_Agent * a = m.w.agent;
  // With a collection at every point: enough for a second part, and few for what allocates at each key several times.
  const uint32_t length = tortured() ? GLECMA_WORK_CHUNK + 4u : 20000u, walked = tortured() ? 40u : length;
  const std::string n = std::to_string(length), keys = std::to_string(walked + 1u);
  define(m, "v", view_of(a, GLECMA_KIND_UINT8, buffer_of(a, length), 0, length));
  define(m, "s", view_of(a, GLECMA_KIND_UINT8, buffer_of(a, walked), 0, walked));
  EXPECT_EQ(Eval(m, "v.x = 1; var k = Reflect.ownKeys(v), n = " + n + "; [k.length - n, k[0], k[n - 1] - n, k[n], typeof k[7]].join();"), "1,0,-1,x,string");
  EXPECT_EQ(Eval(m, "s.x = 1; var n = 0; for (var i in s) n++; n + ' ' + Object.keys(s).length;"), keys + " " + keys);
  // A block that says it has more elements than a list can hold; none of them is read.
  static uint8_t few[64];
  GLECMA_DataBlockOps ops{};
  ops.struct_size = sizeof(ops);
  ops.release = [](void *, void *, size_t) {};
  if (sizeof(size_t) < 8) {
    return;
  }
  const uint64_t many = (uint64_t{1} << 32) + 5;
  GLECMA_DataBlock * block = nullptr;
  ASSERT_EQ(glecma_block_new_host(a, &ops, nullptr, few, static_cast<size_t>(many), static_cast<size_t>(many), &block, nullptr), GLECMA_BLOCK_DONE);
  GLECMA_Handle h;
  ASSERT_EQ(glecma_array_buffer_of_block(a, GLECMA_NO_HANDLE, block, GLECMA_BLOCK_FIXED, &h, nullptr), GLECMA_OK);
  define(m, "w", view_of(a, GLECMA_KIND_UINT8, h, 0, many));
  EXPECT_EQ(Eval(m, "['ownKeys', 'has'].map(function (f) { try { return Reflect[f](w, 4294967299); } catch (e) { return e.name; } }).join();"), "RangeError,true");
  EXPECT_EQ(Eval(m, "try { Object.keys(w) } catch (e) { e.name }"), "RangeError");
  EXPECT_EQ(Eval(m, "try { Object.getOwnPropertyNames(new Proxy(w, {})) } catch (e) { e.name }"), "RangeError");
}

TEST(Views, AViewKeepsItsBufferAliveAndIsCollectedWithIt) {
  World w;
  {
    Scope scope(w.agent);
    GLECMA_Handle proto = new_object(w.agent), v, dv;
    {
      Scope inner(w.agent);
      GLECMA_Handle b = buffer_of(w.agent, 5000);
      glecma_buffer_block(w.agent, get(w.agent, b))->base[4999] = 7;
      ASSERT_EQ(glecma_agent_set_root(w.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(w.agent, view_of(w.agent, GLECMA_KIND_UINT8, b, 0, 5000, proto))), GLECMA_OK);
    }
    collect(w);
    v = hold(w.agent, glecma_agent_root(w.agent, GLECMA_ROOT_PERSISTENT_TABLE));
    ASSERT_TRUE(glecma_value_is_typed_array(w.agent, get(w.agent, v)));
    GLECMA_Handle element;
    ASSERT_EQ(glecma_typed_array_get(w.agent, get(w.agent, v), 4999, &element, nullptr), GLECMA_OK);
    EXPECT_EQ(get(w.agent, element), glecma_number_from_int32(7));
    // The same through a DataView, over the same buffer.
    dv = view_of(w.agent, GLECMA_KIND_COUNT, hold(w.agent, glecma_view_buffer(w.agent, get(w.agent, v))), 10, 100, proto);
    ASSERT_EQ(glecma_agent_set_root(w.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(w.agent, dv)), GLECMA_OK);
  }
  collect(w);
  EXPECT_GE(grcore_context_memory_external(w.ctx), 5000u);
  {
    Scope scope(w.agent);
    const GLECMA_Witness n = glecma_witness_of_view(w.agent, glecma_agent_root(w.agent, GLECMA_ROOT_PERSISTENT_TABLE), GLECMA_LENGTH_SEQ_CST);
    EXPECT_FALSE(n.out_of_bounds);
    EXPECT_EQ(n.length, 100u);
  }
  ASSERT_EQ(glecma_agent_set_root(w.agent, GLECMA_ROOT_PERSISTENT_TABLE, GLECMA_UNDEFINED), GLECMA_OK);
  collect(w);
  EXPECT_EQ(grcore_context_memory_external(w.ctx), 0u);
}

TEST(Views, ARefusedAllocationLeavesNoViewAndTheNextOneIsWhole) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle b = buffer_of(w.agent, 64);
  for (GLECMA_ElementKind kind : {GLECMA_KIND_BIGINT64, GLECMA_KIND_COUNT}) {
    uint64_t refused = 0;
    for (uint64_t n = 1; n < 50; n++) {
      ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, GLECMA_FAULT_OOM, n), GLECMA_OK);
      GLECMA_Handle h = GLECMA_NO_HANDLE;
      GLECMA_Result r = kind == GLECMA_KIND_COUNT
          ? glecma_data_view_create(w.agent, GLECMA_NO_HANDLE, b, 8, 16, &h, nullptr)
          : glecma_typed_array_create(w.agent, GLECMA_NO_HANDLE, kind, b, 8, 2, &h, nullptr);
      if (r == GLECMA_OK) {
        EXPECT_EQ(glecma_view_buffer(w.agent, get(w.agent, h)), get(w.agent, b));
        break;
      }
      refused++;
      EXPECT_EQ(h, GLECMA_NO_HANDLE);
    }
    ASSERT_EQ(glecma_agent_set_alloc_fault(w.agent, GLECMA_FAULT_NONE, 0), GLECMA_OK);
    EXPECT_GE(refused, 1u);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
