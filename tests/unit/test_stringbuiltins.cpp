/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 *
 * Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License version 3
 * as published by the Free Software Foundation.
 *
 * Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
 * General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// String and the string iterator as a script sees them (clauses 22.1 and B.2.2): the order in which a method converts what
// it is given, the dispatch through the well-known symbols, the caps on a length at and one past the greatest, and the
// boundaries of the kernels that work in steps. The generated corpus against another engine is
// tools/check-node-strings.py's, and Unicode's own files are tools/check-ucd-strings.py's.

#include "../script_machine.h"

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>
#include <ghoti.io/regex/unicode.h>
#include <ghoti.io/unicode/char.h>

using namespace glecma_test;

namespace {

struct Case {
  const char * source;
  const char * value;
};

template <size_t N>
void check(const Case (&cases)[N], const char * prelude = "") {
  for (bool general : {false, true}) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, general);
    Eval(m, std::string(prelude) + ";0;");
    for (const Case & c : cases) {
      EXPECT_EQ(Eval(m, std::string("log = ''; var __r; try { __r = String(") + c.source + "); } catch (e) { __r = e.name; } log + __r;"), c.value)
          << c.source << (general ? " (general)" : "");
    }
  }
}

// A value that logs its conversions, and text with its code units in hexadecimal.
const char * const kPrelude =
    "var log = ''; function v(name, value) { return {valueOf: function () { log += name + ' '; return value; }, toString: function () { log += name + '$ '; return String(value); }}; }"
    " function hex(s) { var r = ''; for (var i = 0; i < s.length; i++) r += (i ? ' ' : '') + s.charCodeAt(i).toString(16); return r; }";

// The machine whose longest string has `units` code units.
WorldConfig longest(uint64_t units) {
  WorldConfig c;
  c.engine_options = [units](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_STRING_UNITS, units), GLECMA_OK); };
  return c;
}

}  // namespace

TEST(StringBuiltins, TheConstructorAndItsFunctions) {
  const Case cases[] = {
      {"String()", ""}, {"String(undefined)", "undefined"}, {"String(Symbol('a'))", "Symbol(a)"}, {"new String(Symbol())", "TypeError"},
      {"new String('ab').length", "2"}, {"String(v('s', 1))", "s$ 1"},
      {"String.fromCharCode()", ""}, {"hex(String.fromCharCode(65, 65601, -1, 0x1F600))", "41 41 ffff f600"}, {"String.fromCharCode(v('a', 65), v('b', 66))", "a b AB"},
      {"String.fromCharCode(1n)", "TypeError"},
      {"hex(String.fromCodePoint(65, 0x1F600, 0xD800, 0x10FFFF))", "41 d83d de00 d800 dbff dfff"}, {"String.fromCodePoint(0x110000)", "RangeError"}, {"String.fromCodePoint(-1)", "RangeError"},
      {"String.fromCodePoint(1.5)", "RangeError"}, {"String.fromCodePoint(NaN)", "RangeError"}, {"hex(String.fromCodePoint(-0))", "0"},
      // The first that is no code point ends the call before the next is converted.
      {"String.fromCodePoint(v('a', 65), v('b', -1), v('c', 67))", "a b RangeError"},
      {"String.raw`a${1}\\n${2}`", "a1\\n2"}, {"String.raw({raw: 'abc'}, 1, 2, 3)", "a1b2c"}, {"String.raw({raw: {length: 3, 0: 'x', 2: 'z'}}, '-')", "x-undefinedz"},
      {"String.raw({raw: {length: -1}})", ""}, {"String.raw({raw: 'ab'}, v('s', 5))", "s$ a5b"}, {"String.raw()", "TypeError"}, {"String.raw({})", "TypeError"},
      {"String.raw({raw: 'ab'}, Symbol())", "TypeError"}, {"new String.raw({raw: ''})", "TypeError"},
      {"String.prototype.toString.call({})", "TypeError"}, {"String.prototype.valueOf.call(new String('a'))", "a"}, {"String.prototype.toString.call('b')", "b"},
      {"String.prototype.trimLeft === String.prototype.trimStart && String.prototype.trimRight === String.prototype.trimEnd", "true"}, {"''.trimLeft.name", "trimStart"},
  };
  check(cases, kPrelude);
}

// The receiver first, then each argument once, in the order of the parameters; what is refused is refused before what
// follows it is asked.
TEST(StringBuiltins, ArgumentsAreConvertedInOrder) {
  const Case cases[] = {
      {"''.at.call(v('t', 'abc'), v('i', 1))", "t$ i b"}, {"''.charAt.call(v('t', 'abc'), v('i', 9))", "t$ i "}, {"''.charCodeAt.call(v('t', 'abc'), v('i', -1))", "t$ i NaN"},
      {"''.codePointAt.call(v('t', 'abc'), v('i', 3))", "t$ i undefined"}, {"''.concat.call(v('t', 'a'), v('x', 1), v('y', 2))", "t$ x$ y$ a12"},
      {"''.indexOf.call(v('t', 'abcabc'), v('s', 'c'), v('p', 3))", "t$ s$ p 5"}, {"''.lastIndexOf.call(v('t', 'abcabc'), v('s', 'c'), v('p', 3))", "t$ s$ p 2"},
      {"''.includes.call(v('t', 'abc'), v('s', 'c'), v('p', 3))", "t$ s$ p false"}, {"''.startsWith.call(v('t', 'abc'), v('s', 'c'), v('p', 2))", "t$ s$ p true"},
      {"''.endsWith.call(v('t', 'abc'), v('s', 'b'), v('p', 2))", "t$ s$ p true"}, {"''.localeCompare.call(v('t', 'a'), v('s', 'b'), v('l', 1))", "t$ s$ -1"},
      {"''.normalize.call(v('t', 'a'), v('f', 'x'))", "t$ f$ RangeError"}, {"''.padStart.call(v('t', 'a'), v('n', 3), v('f', 'xy'))", "t$ n f$ xya"},
      // The fill is not asked for where the length needs none.
      {"''.padStart.call(v('t', 'a'), v('n', 1), v('f', 'xy'))", "t$ n a"}, {"''.repeat.call(v('t', 'a'), v('n', -1))", "t$ n RangeError"},
      {"''.replace.call(v('t', 'abc'), v('s', 'b'), v('r', '$&$&'))", "t$ s$ r$ abbc"}, {"''.replaceAll.call(v('t', 'abc'), v('s', 'z'), v('r', 1))", "t$ s$ r$ abc"},
      {"''.slice.call(v('t', 'abc'), v('a', 1), v('b', -1))", "t$ a b b"}, {"''.substring.call(v('t', 'abc'), v('a', 2), v('b', 1))", "t$ a b b"}, {"''.substr.call(v('t', 'abc'), v('a', -2), v('b', 1))", "t$ a b b"},
      // The limit is converted before the separator, and before a limit of zero ends the call.
      {"''.split.call(v('t', 'a,b'), v('s', ','), v('n', 0)).length", "t$ n s$ 0"}, {"''.split.call(v('t', 'a,b'), v('s', ','), v('n', 1)).length", "t$ n s$ 1"},
      {"''.anchor.call(v('t', 'a'), v('n', '\"'))", "t$ n$ <a name=\"&quot;\">a</a>"}, {"''.big.call(v('t', 'a'), v('n', 1))", "t$ <big>a</big>"},
      {"''.trim.call(v('t', ' a '))", "t$ a"}, {"''.toUpperCase.call(v('t', 'a'))", "t$ A"}, {"''.isWellFormed.call(v('t', 'a'))", "t$ true"},
      {"''.at.call(null, v('i', 1))", "TypeError"}, {"''.replace.call(undefined, v('s', 1))", "TypeError"}, {"''.repeat.call(Symbol(), v('n', 1))", "TypeError"},
      // What the locale methods are given is reserved, and nothing asks for it.
      {"'a'.toLocaleUpperCase({get length() { log += 'asked '; }})", "A"}, {"'a'.localeCompare('b', {get length() { log += 'asked '; }})", "-1"},
  };
  check(cases, kPrelude);
}

// A pattern that is an object is asked for its method, before anything of the receiver is converted; a primitive is not
// asked (the 17th edition), whatever is on its prototype.
TEST(StringBuiltins, PatternsDispatchThroughTheirSymbols) {
  const Case cases[] = {
      {"''.replace.call(v('t', 1), p('replace'), v('r', 2))", "get call:object,object "}, {"''.replaceAll.call(v('t', 1), p('replace'), 3)", "get call:object,number "},
      {"''.search.call(v('t', 1), p('search'))", "get call:object "}, {"''.split.call(v('t', 1), p('split'), v('n', 2))", "get call:object,object "}, {"''.match.call(v('t', 1), p('match'))", "get call:object "},
      {"''.matchAll.call(v('t', 1), p('matchAll'))", "get call:object "},
      {"'a5a'.replace(plain, 'x')", "a5a"}, {"'a[object Object]a'.split(plain).length", "2"}, {"'a'.replace({[Symbol.replace]: 1}, 'x')", "TypeError"},
      {"'a5a'.replace(5, 'x')", "axa"}, {"'a5a'.split(5).length", "2"}, {"'a5a'.replaceAll(5, 'x')", "axa"},
      // An object that says it is a regular expression.
      {"'a'.includes({[Symbol.match]: true})", "TypeError"}, {"'a'.startsWith({[Symbol.match]: 1})", "TypeError"}, {"'a'.endsWith({[Symbol.match]: 'x'})", "TypeError"},
      {"'aq'.includes({[Symbol.match]: false, toString: function () { return 'q'; }})", "true"}, {"'a'.indexOf({[Symbol.match]: true, toString: function () { return 'a'; }})", "0"},
      {"'a'.replaceAll({[Symbol.match]: true, flags: 'i', [Symbol.replace]: function () { return 1; }}, '')", "TypeError"},
      {"'a'.replaceAll({[Symbol.match]: true, flags: 'ig', [Symbol.replace]: function () { return 1; }}, '')", "1"},
      {"'a'.replaceAll({[Symbol.match]: true, flags: null}, '')", "TypeError"}, {"'a'.matchAll({[Symbol.match]: true, flags: ''})", "TypeError"},
  };
  check(cases, (std::string(kPrelude) + " var plain = {}; function p(name) { return {get [Symbol[name]]() { log += 'get '; return function () { log += 'call:'; for (var i = 0; i < arguments.length; i++) log += (i ? ',' : '') +"
      " typeof arguments[i]; log += ' '; return ''; }; }, toString: function () { log += 'converted '; return ''; }}; } Number.prototype[Symbol.replace] = Number.prototype[Symbol.split] = function () { return 'asked'; }").c_str());
}

TEST(StringBuiltins, ReplacementsAndTheirTemplates) {
  const Case cases[] = {
      {"'abcabc'.replace('b', \"[$$|$&|$`|$'|$1|$<x>|$]\")", "a[$|b|a|cabc|$1|$<x>|$]cabc"}, {"'abcabc'.replaceAll('b', \"$`$'\")", "aacabccaabcacc"},
      {"'abc'.replaceAll('', '-')", "-a-b-c-"}, {"''.replaceAll('', 'x')", "x"}, {"'aaa'.replaceAll('aa', 'b')", "ba"},
      {"'abab'.replaceAll('b', function (m, i, s) { return m + i + s + arguments.length + (this === undefined || this === globalThis); })", "ab1abab3trueab3abab3true"},
      {"'abab'.replace('b', function () {})", "aundefinedab"}, {"'aba'.replaceAll('a', function (m, i) { log += i + ' '; return v('r' + i, i); })", "0 r0$ 2 r2$ 0b2"},
      {"'aba'.replaceAll('a', function (m, i) { if (i) throw new EvalError(); return ''; })", "EvalError"},
      {"'aa'.replaceAll('a', () => Symbol())", "TypeError"}, {"'a,b,,c'.split(',').length", "4"}, {"'ab'.split('').length", "2"}, {"''.split('').length", "0"}, {"''.split(',').length", "1"},
      {"'a,b,c'.split(',', -1).length", "3"}, {"'a,b,c'.split(',', 2 ** 32 + 1).length", "1"}, {"'ab'.split(undefined, 0).length", "0"}, {"'ab'.split()[0]", "ab"},
  };
  check(cases, kPrelude);
}

// The full mappings, without a language: SpecialCasing's rows of more than one unit, and the final sigma, whose context can lie
// any number of steps away.
TEST(StringBuiltins, CaseMappingIsFullAndKnowsTheFinalSigma) {
  const Case cases[] = {
      {"hex('\\u00df\\ufb01\\u0130\\u0149'.toUpperCase())", "53 53 46 49 130 2bc 4e"}, {"hex('\\u0130I'.toLowerCase())", "69 307 69"}, {"hex('\\u00b5\\u00ff'.toUpperCase())", "39c 178"},
      {"hex('\\u212a\\u2126'.toLowerCase())", "6b 3c9"}, {"hex('\\ud801\\udc00\\ud801'.toLowerCase())", "d801 dc28 d801"},
      {"hex('\\u0391\\u03a3'.toLowerCase())", "3b1 3c2"}, {"hex('\\u03a3'.toLowerCase())", "3c3"}, {"hex('\\u0391\\u03a3\\u0391'.toLowerCase())", "3b1 3c3 3b1"},
      {"hex('\\u0391\\u0301\\u03a3\\u0301.'.toLowerCase())", "3b1 301 3c2 301 2e"}, {"hex('\\u0391\\u03a3.\\u0391'.toLowerCase())", "3b1 3c3 2e 3b1"}, {"hex('\\u0391 \\u03a3'.toLowerCase())", "3b1 20 3c3"},
      // Marks that are skipped, past the reach of one step on each side.
      {"(function () { var m = '\\u0301'.repeat(9000), s = ('\\u0391' + m + '\\u03a3' + m).toLowerCase(); return hex(s[9001]); })()", "3c2"},
      {"(function () { var m = '\\u0301'.repeat(9000), s = ('\\u0391' + m + '\\u03a3' + m + '\\u0391').toLowerCase(); return hex(s[9001]); })()", "3c3"},
      {"(function () { var m = '\\u0301'.repeat(9000), s = (m + '\\u03a3' + m).toLowerCase(); return hex(s[9000]); })()", "3c3"},
  };
  check(cases, kPrelude);
}

// A sequence that a step's end cuts at any of its places gives what it gives alone.
TEST(StringBuiltins, AStepsEndChangesNoAnswer) {
  Machine m;
  const std::string from = tortured() ? "8191" : "4086", to = tortured() ? "8193" : "8200";
  EXPECT_EQ(Eval(m, "(function () { var bad = '', samples = ['e\\u0301', '\\u1100\\u1161\\u11a8', 'q\\u0307\\u0323', '\\ud834\\udd5e', '\\ufb01', '\\u00df', '\\u0130', '\\u1e9b\\u0323', '\\ud801', '\\u0344'];"
                    " var forms = ['NFC', 'NFD', 'NFKC', 'NFKD'];"
                    " for (var n = " + from + "; n < " + to + "; n += (n === 4104 ? 4080 : 1)) { var pad = '\\u4e00'.repeat(n);"
                    "   for (var i = 0; i < samples.length; i++) { var s = samples[i], t = pad + s + 'z';"
                    "     for (var f = 0; f < 4; f++) if (t.normalize(forms[f]) !== pad + (s + 'z').normalize(forms[f])) bad += ' ' + forms[f] + i + ':' + n;"
                    "     if (t.toUpperCase() !== pad + (s + 'z').toUpperCase() || t.toLowerCase() !== pad + (s + 'z').toLowerCase()) bad += ' case' + i + ':' + n;"
                    "     if (t.localeCompare(pad + s + 'y') !== 1 || t.localeCompare(pad + s.normalize('NFD') + 'z') !== 0) bad += ' order' + i + ':' + n; } } return bad; })();"),
      "");
}

// The root collation: accents after letters, case after accents, canonical equivalents equal. An unpaired surrogate is ordered
// as a code point that is not assigned: after every letter and Han character, by its value, and never equal to another.
TEST(StringBuiltins, LocaleCompareIsTheRootCollation) {
  const Case cases[] = {
      {"'a'.localeCompare('B')", "-1"}, {"'a'.localeCompare('A')", "-1"}, {"'\\u00e9'.localeCompare('f')", "-1"}, {"'r\\u00e9sum\\u00e9'.localeCompare('resume')", "1"},
      {"'\\u00e9'.localeCompare('e\\u0301')", "0"}, {"'\\uac00'.localeCompare('\\u1100\\u1161')", "0"}, {"'a'.localeCompare()", "-1"}, {"'undefined'.localeCompare()", "0"}, {"''.localeCompare('')", "0"},
      {"'co-op'.localeCompare('coop')", "-1"}, {"'10'.localeCompare('9')", "-1"}, {"'\\u0000'.localeCompare('')", "0"},
      {"'\\ud800'.localeCompare('\\u4e00')", "1"}, {"'\\ud800'.localeCompare('\\ud801')", "-1"}, {"'\\udc00'.localeCompare('\\ud801')", "1"}, {"'\\ud800'.localeCompare('\\ud800')", "0"},
      {"'\\ud800'.localeCompare('\\ufffd')", "-1"}, {"'\\ud800a'.localeCompare('\\ud800b')", "-1"},
  };
  check(cases, kPrelude);
}

TEST(StringBuiltins, TheIterator) {
  const Case cases[] = {
      {"(function () { var r = ''; for (var c of 'a\\ud83d\\ude00\\ud800b\\udc00') r += c.length; return r; })()", "12111"}, {"''[Symbol.iterator]().next().done", "true"},
      {"(function () { var i = 'a'[Symbol.iterator](); i.next(); i.next(); return i.next().done + String(i.next().value); })()", "trueundefined"},
      {"'a'[Symbol.iterator]().next.call({})", "TypeError"}, {"'a'[Symbol.iterator]().next.call('a')", "TypeError"}, {"''[Symbol.iterator].call(null)", "TypeError"},
      {"Object.prototype.toString.call(''[Symbol.iterator]())", "[object String Iterator]"}, {"''[Symbol.iterator].call(v('t', 'x')).next().value", "t$ x"},
  };
  check(cases, kPrelude);
}

// At the greatest length a method gives its string; one past it is a RangeError, thrown before anything is allocated.
TEST(StringBuiltins, ALengthPastTheLongestIsARangeError) {
  Machine m(longest(1000));
  Eval(m, "var s = 'x'.repeat(500), k = 'x'.repeat(1000), r = 0; function named(text, make) { var y = Symbol(text); return make(y)[y].name; }");
  struct Cap { const char *at, *past; };
  for (const Cap & c : {Cap{"'a'.repeat(1000)", "'a'.repeat(1001)"}, Cap{"'ab'.repeat(500)", "'ab'.repeat(501)"}, Cap{"'a'.padStart(1000)", "'a'.padStart(1001)"}, Cap{"'a'.padEnd(1000, 'xyz')", "'a'.padEnd(1001, 'xyz')"},
           Cap{"s.concat(s)", "s.concat(s, 'a')"}, Cap{"s + s", "k + 'a'"}, Cap{"s.replaceAll('x', '$&$&')", "(s + 'x').replaceAll('x', '$&$&')"}, Cap{"s.replaceAll('x', () => 'ab')", "(s + 'x').replaceAll('x', () => 'ab')"},
           Cap{"s.replace('x', s + 'x')", "s.replace('x', s + 'xx')"}, Cap{"'\\u00df'.repeat(500).toUpperCase()", "('a' + '\\u00df'.repeat(500)).toUpperCase()"},
           Cap{"'\\u0344'.repeat(500).normalize()", "'\\u0344'.repeat(501).normalize('NFD')"}, Cap{"k + ''", "k + 1n"}, Cap{"'' + k", "1 + k"},
           Cap{"named(k.slice(2), y => ({[y]: function () {}}))", "named(k, y => ({[y]: function () {}}))"}, Cap{"named(k.slice(2), y => ({[y]: class {}}))", "named(k, y => ({[y]: class {}}))"},
           Cap{"named(k.slice(6), y => ({[y]: Object.getOwnPropertyDescriptor({get [y]() { return 1; }}, y).get}))", "named(k.slice(4), y => ({get [y]() { return 1; }}))"},
           Cap{"k.slice(11).big()", "k.slice(10).big()"}, Cap{"String.raw({raw: [s, s]})", "String.raw({raw: [s, s]}, 1)"}}) {
    EXPECT_EQ(Eval(m, std::string("(") + c.at + ").length;"), "1000") << c.at;
    EXPECT_EQ(Eval(m, std::string("try { r = ") + c.past + "; } catch (e) { r = e.name; } r;"), "RangeError") << c.past;
  }
  for (const char * call : {"'a'.repeat(Infinity)", "'a'.repeat(2 ** 53)", "'a'.padStart(2 ** 53 - 1)", "'a'.padEnd(Infinity)", "'a'.repeat(2 ** 32 + 1)"}) {
    EXPECT_EQ(Eval(m, std::string("try { r = ") + call + "; } catch (e) { r = e.name; } r;"), "RangeError") << call;
  }
  EXPECT_EQ(Eval(m, "''.repeat(2 ** 53) + 'a'.padStart(2 ** 53, '') + ''.repeat(0);"), "a");
}

// Under the longest an engine takes by default, a RangeError charges nothing that shows.
TEST(StringBuiltins, ARefusalAtTheDefaultCapAllocatesNoText) {
  Machine m;
  Eval(m, "var r, half = 'ab', e = null; 0;");
  const uint64_t before = grcore_context_memory_in_use(m.w.ctx);
  for (const char * call : {"half.repeat(2 ** 29)", "'a'.padStart(2 ** 30)", "'a'.padEnd(2 ** 30, 'xyz')"}) {
    EXPECT_EQ(Eval(m, std::string("try { r = ") + call + "; } catch (x) { r = x.name; } r;"), "RangeError") << call;
  }
  EXPECT_LT(grcore_context_memory_in_use(m.w.ctx), before + (UINT64_C(1) << 22));
}

// Case mapping, normalization, collation, identifiers and regular expressions read one version of Unicode: a second one linked
// beside it fails here.
TEST(StringBuiltins, OneVersionOfUnicode) {
  EXPECT_STREQ(glecma_unicode_version(), GLECMA_UNICODE_VERSION);
  EXPECT_STREQ(guni_ucd_version(), GLECMA_UNICODE_VERSION);
  EXPECT_STREQ(grx_unicode_version(), GLECMA_UNICODE_VERSION);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
