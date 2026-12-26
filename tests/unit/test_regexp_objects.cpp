// SPDX-License-Identifier: LGPL-3.0-only
//
// RegExp objects (clause 22.2): making them from a literal and from the constructor, their strings and flags, `compile`, and
// what else of the language asks whether a value is one.

#include <gtest/gtest.h>

#include "../agent_fixture.h"
#include "../object_helpers.h"
#include "../script_machine.h"

#include "buffer/block.h"

#include <ghoti.io/runtime-core/b/charge.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <tuple>
#include <vector>

using namespace glecma_test;

namespace {

std::string Js(const std::string & source) {
  Machine m;
  return Eval(m, source);
}

// The name of the error the expression threw, or "no error".
std::string Thrown(const std::string & expression) {
  return Js("var r = 'no error'; try { " + expression + "; } catch (e) { r = e.constructor.name; } r");
}

struct Answer {
  const char * script;
  const char * expected;
};

#include "regexp_answers.h"

// Every script, with the fast column and without it. A table is run in parts, each a test of its own, so that the torture
// gates can share them out among their shards.
constexpr size_t kPart = 8;

template <size_t N> constexpr int parts(const Answer (&)[N]) { return static_cast<int>((N + kPart - 1) / kPart); }

template <size_t N> void expect_answers(const Answer (&answers)[N], int part) {
  for (size_t i = static_cast<size_t>(part) * kPart; i < N && i < static_cast<size_t>(part + 1) * kPart; i++) {
    const Answer & a = answers[i];
    for (bool general : {false, true}) {
      Machine m;
      glecma_agent_set_slow_paths_only(m.w.agent, general);
      EXPECT_EQ(Eval(m, a.script), a.expected) << (general ? "general: " : "fast: ") << a.script;
    }
  }
}

}  // namespace

#define ANSWERS(name, table)                                                        \
  class name : public ::testing::TestWithParam<int> {};                             \
  TEST_P(name, AsNodeAnswers) { expect_answers(table, GetParam()); }                \
  INSTANTIATE_TEST_SUITE_P(RegExpAnswers, name, ::testing::Range(0, parts(table)))

ANSWERS(EveryGetSetAndCallOfTheSymbolMethodsAndOfExec, kObservation);
ANSWERS(AScriptThatChangesTheObjectFromWithinAMethod, kScript);
ANSWERS(LoneSurrogatesAndPlacesInsideAPair, kText);
ANSWERS(SplitAtEveryLimitAndTheStaticsAfterIt, kSplit);
ANSWERS(TheStaticsAfterEveryWayOfMatching, kStatics);

// Matches in a loop are paused by fuel between them and resumed, with the answers of a run that never paused; a search
// that does not end is stopped from inside, by a request to terminate, and no handler of the script runs.
TEST(RegExpRun, MatchesArePausedAndResumedAndASearchWithoutEndIsTerminated) {
  Machine m;
  m.resume_pauses = false;
  ASSERT_EQ(grcore_context_set_fuel(m.w.ctx, grcore_context_fuel_used(m.w.ctx) + 2000), GRCORE_OK);
  Ran r = m.Run("var n = 0; for (var i = 0; i < 2000; i++) { n += /(a*)*b/.exec('aaab')[0].length + 'xayaz'.split(/a/).length } n");
  int pauses = 0;
  while (r.result == GRCORE_OK && r.outcome == GRCORE_OUTCOME_PAUSED) {
    pauses++;
    ASSERT_EQ(grcore_context_set_fuel(m.w.ctx, grcore_context_fuel_used(m.w.ctx) + 2000), GRCORE_OK);
    ASSERT_EQ(grcore_resume(m.w.ctx, &r.outcome), GRCORE_OK);
  }
  EXPECT_GT(pauses, 10);
  EXPECT_EQ(Machine::Describe(glecma_agent_root(m.w.agent, GLECMA_ROOT_RUN_RESULT)), "14000");
}

TEST(RegExpRun, OneLongSearchIsPausedManyTimes) {
  Machine m;
  Eval(m, "var s = 'a'.repeat(2000), r = /(a+)\\1(?!)/");
  m.resume_pauses = false;
  ASSERT_EQ(grcore_context_set_fuel(m.w.ctx, grcore_context_fuel_used(m.w.ctx) + 2000), GRCORE_OK);
  Ran ran = m.Run("String(r.test(s))");
  int pauses = 0;
  while (ran.result == GRCORE_OK && ran.outcome == GRCORE_OUTCOME_PAUSED) {
    pauses++;
    ASSERT_EQ(grcore_context_set_fuel(m.w.ctx, grcore_context_fuel_used(m.w.ctx) + 2000), GRCORE_OK);
    ASSERT_EQ(grcore_resume(m.w.ctx, &ran.outcome), GRCORE_OK);
  }
  // The search is over a million units of work and a call of it does a few thousand, so the fuel stops it over and over.
  EXPECT_GT(pauses, 100);
  EXPECT_EQ(Machine::Describe(glecma_agent_root(m.w.agent, GLECMA_ROOT_RUN_RESULT)), "false");
}

struct Terminator {
  int seen = 0;
  int at = 0;
};

void terminator_poll(GRCORE_Context * context, void * value, GRCORE_PollCall *) {
  auto * t = static_cast<Terminator *>(value);
  if (++t->seen == t->at) {
    (void)grcore_context_terminate(context);
  }
}

const GRCORE_Key terminator_key = GRCORE_KEY_INIT("test terminator regexp", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE,
    nullptr, terminator_poll, nullptr, nullptr, nullptr, nullptr);

TEST(RegExpRun, ASearchWithoutEndIsTerminatedFromInside) {
  // A backreference is searched with no memo: from every place the group is tried at every length, over a million
  // units of work, many steps, and no literal to look for.
  for (const char * call : {"/(a+)\\1(?!)/.test(s)", "s.match(/(a+)\\1(?!)/g)", "s.split(/(a+)\\1(?!)/)", "s.replace(/(a+)\\1(?!)/g, '')",
                            "new RegExp('[\\p{RGI_Emoji}&&\\p{RGI_Emoji}]'.repeat(200), 'v')"}) {
    Machine m;
    // The subject is made before the request, so that every poll counted is the call's own.
    Eval(m, "var s = 'a'.repeat(2000)");
    Terminator t;
    t.at = 8;
    GRCORE_RequestKind kind;
    GRCORE_Port * port = nullptr;
    ASSERT_EQ(glecma_interp_setup(m.w.agent, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_request_kind(m.w.ctx, &terminator_key, &kind), GRCORE_OK);
    ASSERT_EQ(grcore_context_port(m.w.ctx, &port), GRCORE_OK);
    ASSERT_EQ(grcore_context_register(m.w.ctx, &terminator_key, &t), GRCORE_OK);
    ASSERT_EQ(grcore_port_post(port, kind), GRCORE_OK);
    grcore_port_release(port);
    Ran r = m.Run(std::string("var seen = 0; try { ") + call + " } catch (e) { seen = 1 } finally { seen = 2 } seen");
    EXPECT_EQ(r.result, GRCORE_ERR_LIMIT) << call << " " << t.seen;
    EXPECT_GE(t.seen, t.at) << call;
    EXPECT_LE(t.seen, t.at + 2) << call << " went on";
  }
}

// Refusing any one allocation or handle of a run that compiles, matches, replaces and splits leaves the answer of the run
// that refused nothing, or ends the run.
// The sweep refuses the first allocation, the second, and so on, a sixteenth further each time past the sixteenth. Its three
// ways of refusing are each a test, and each way is dealt out among parts, so that the torture gates can share them.
constexpr int kRefusalParts = 16;

class RegExpRefusals : public ::testing::TestWithParam<std::tuple<int, int>> {};

TEST_P(RegExpRefusals, NeverChangeAnAnswer) {
  const bool handles = std::get<0>(GetParam()) == 2;
  const GLECMA_FaultKind kind = std::get<0>(GetParam()) == 1 ? GLECMA_FAULT_BUDGET : GLECMA_FAULT_OOM;
  const int part = std::get<1>(GetParam());
  const std::string script =
      "var r = new RegExp('(?<x>a+)(b)?', 'g'); var s = 'xaabayaaab'.repeat(40); var m = r.exec(s); "
      "[m[0], m.index, m.groups.x, s.match(r).length, s.replace(r, '<$1>').length, s.split(r).length, "
      "Array.from(s.matchAll(r)).length, /c/.test(s), RegExp.lastMatch, /(x|a|y|b)*c?$/.exec(s)[0].length].join()";
  std::string expected;
  {
    Machine m;
    expected = Eval(m, script);
  }
  size_t refused = 0;
  uint64_t paused = 0;
  uint64_t at = 1;
  for (int step = 0;; step++, at += 1 + at / 16) {
    if (step % kRefusalParts != part) {
      continue;
    }
    Machine m;
    m.fault_handles = handles;
    Ran r = m.Run(script, false, kind, at);
    paused += m.pauses;
    bool finished = r.result == GRCORE_OK && r.outcome == GRCORE_OUTCOME_FINISHED && glecma_value_is_undefined(r.thrown);
    if (finished) {
      EXPECT_EQ(r.text, expected) << at << (handles ? " handle " : " allocation ") << kind;
    } else {
      refused++;
    }
    if (m.fault_left != 0) {
      break;
    }
    ASSERT_LT(at, 200000u);
  }
  // A refusal by the budget pauses the run, which goes on when the budget is raised; every other ends it.
  EXPECT_GT(kind == GLECMA_FAULT_BUDGET ? paused : refused, 0u) << kind << handles;
}

// 0: an allocation refused as out of memory. 1: refused by the budget. 2: a handle refused.
INSTANTIATE_TEST_SUITE_P(RegExpRun, RegExpRefusals,
    ::testing::Combine(::testing::Range(0, 3), ::testing::Range(0, kRefusalParts)));

// Programs of patterns nothing holds any more are released: the context's bytes do not grow with the number made.
TEST(RegExpRun, ALoopOfNewPatternsKeepsTheMemoryBounded) {
  Machine m;
  // A run that collects at every allocation has the bound at every turn, and takes a tenth of the turns.
  const std::string loop = std::string("for (var i = 0; i < ") + (tortured() ? "200" : "2000") +
                           "; i++) { new RegExp('(?:x' + (n++) + '[\\p{L}\\d]{3,9}){2}', 'u').test('a') }";
  Eval(m, std::string("var n = 0; ") + loop);
  // The bytes regex holds are outside the heap, and are counted toward the next collection.
  if (!tortured()) { // a collection takes the count back to nothing
    const GLECMA_ExternalStats counted = glecma_external_stats(m.w.agent);
    EXPECT_GT(counted.since_gc + counted.pressed, 0u);
  }
  ASSERT_EQ(grheap_collect(m.w.heap), GRHEAP_OK);
  size_t after_one = grcore_context_memory_in_use(m.w.ctx) + grcore_context_memory_external(m.w.ctx);
  for (int i = 0; i < 10; i++) {
    Eval(m, loop);
  }
  ASSERT_EQ(grheap_collect(m.w.heap), GRHEAP_OK);
  size_t after_many = grcore_context_memory_in_use(m.w.ctx) + grcore_context_memory_external(m.w.ctx);
  // Ten times as many patterns, and less than twice the memory (the atoms of the sources stay until collected).
  EXPECT_LT(after_many, 2 * after_one + (size_t{8} << 20)) << after_one << " " << after_many;
}

// A search costs at least the work it did, however long the pattern and short the subject.
TEST(RegExpRun, ALongPatternIsPaidForAtEverySearch) {
  Machine m;
  Eval(m, "var r = new RegExp('a'.repeat(4097) + '|b'); var i = 0");
  uint64_t before = grcore_context_fuel_used(m.w.ctx);
  Eval(m, "for (i = 0; i < 100; i++) { r.test('c') }");
  EXPECT_GE(grcore_context_fuel_used(m.w.ctx) - before, 100u);
}

// Every field of a pattern past its cap: a RangeError the script catches, and the next pattern works.
TEST(RegExpRun, PastACapIsCatchableAndTheNextPatternWorks) {
  EXPECT_EQ(Js("var seen = []; ['a'.repeat(1048577), '('.repeat(300) + ')'.repeat(300), '()'.repeat(32768)].forEach("
               "function (p) { try { new RegExp(p) } catch (e) { seen.push(e instanceof RangeError) } "
               "seen.push(/b+/.exec('abbc')[0]) }); seen.join()"),
      "true,bb,true,bb,true,bb");
}

TEST(RegExpObjects, ALiteralIsANewObjectEachTimeItIsEvaluated) {
  EXPECT_EQ(Js("var a = []; for (var i = 0; i < 3; i++) { a.push(/ab/g); } "
                "a[0] !== a[1] && a[1] !== a[2] && a[0] instanceof RegExp && String(a[2])"),
      "/ab/g");
  EXPECT_EQ(Js("function f() { return /x/; } var p = f(); p.lastIndex = 7; var q = f(); q.lastIndex + ':' + p.lastIndex"), "0:7");
}

TEST(RegExpObjects, TheSourceAndTheFlagsAreWrittenAsALiteralWouldReadThem) {
  EXPECT_EQ(Js("String(new RegExp('a/b', 'yvsmigd'))"), "/a\\/b/dgimsvy");
  EXPECT_EQ(Js("new RegExp('').source + String(new RegExp())"), "(?:)/(?:)/");
  EXPECT_EQ(Js("new RegExp('\\n\\r\\u2028\\u2029').source"), "\\n\\r\\u2028\\u2029");
  EXPECT_EQ(Js("new RegExp('\\\\\\n').source"), "\\n");
  EXPECT_EQ(Js("new RegExp('[/]/[\\\\]/]\\\\/').source"), "[/]\\/[\\]/]\\/");
  EXPECT_EQ(Js("/a\\/b/.source"), "a\\/b");
  EXPECT_EQ(Js("var p = RegExp.prototype; [p.source, p.flags, p.global, p.hasIndices, String(p)].join()"), "(?:),,,,/(?:)/");
  EXPECT_EQ(Js("var r = /a/dimsuy; [r.hasIndices, r.global, r.ignoreCase, r.multiline, r.dotAll, r.unicode, r.unicodeSets, "
                "r.sticky].join()"),
      "true,false,true,true,true,true,false,true");
  EXPECT_EQ(Js("var seen = ''; var o = {}; ['hasIndices', 'global', 'ignoreCase', 'multiline', 'dotAll', 'unicode', "
                "'unicodeSets', 'sticky'].forEach(function (n) { Object.defineProperty(o, n, {get: function () { "
                "seen += n[0]; return true; }}); }); "
                "Object.getOwnPropertyDescriptor(RegExp.prototype, 'flags').get.call(o) + ' ' + seen"),
      "dgimsuvy hgimduus");
}

TEST(RegExpObjects, LastIndexIsTheOnlyOwnPropertyAndIsNotConfigurable) {
  EXPECT_EQ(Js("var d = Object.getOwnPropertyDescriptor(new RegExp('a'), 'lastIndex'); "
                "[d.value, d.writable, d.enumerable, d.configurable, Object.getOwnPropertyNames(/a/)].join()"),
      "0,true,false,false,lastIndex");
}

TEST(RegExpObjects, ARefusedPatternOrFlagIsASyntaxError) {
  EXPECT_EQ(Thrown("RegExp('(')"), "SyntaxError");
  EXPECT_EQ(Thrown("RegExp('a', 'gg')"), "SyntaxError");
  EXPECT_EQ(Thrown("RegExp('a', 'uv')"), "SyntaxError");
  EXPECT_EQ(Thrown("RegExp('a', 'x')"), "SyntaxError");
  EXPECT_EQ(Thrown("RegExp('a', 'dgimsuyd')"), "SyntaxError");
  EXPECT_EQ(Thrown("RegExp('\\\\k<a>', 'u')"), "SyntaxError");
  for (const char * open : {"[", "[^", "[[", "[^[", "[a-", "[a--", "[a&&", "[\\\\q{ab", "[\\\\p{L}"}) {
    for (const char * flags : {"", "u", "v"}) {
      EXPECT_EQ(Thrown(std::string("new RegExp('") + open + "', '" + flags + "')"), "SyntaxError") << open << " " << flags;
    }
  }
}

TEST(RegExpObjects, APatternPastACapIsARangeError) {
  EXPECT_EQ(Thrown("RegExp('a'.repeat(1048577))"), "RangeError");
  EXPECT_EQ(Thrown("RegExp('('.repeat(300) + ')'.repeat(300))"), "RangeError");
  EXPECT_EQ(Thrown("RegExp('()'.repeat(32768))"), "RangeError");
  EXPECT_EQ(Js("RegExp('a'.repeat(100000)).source.length"), "100000");
}

TEST(RegExpObjects, TheConstructorAnswersItsArgumentWhereTheTextSaysSo) {
  EXPECT_EQ(Js("var r = /a/g; [RegExp(r) === r, new RegExp(r) === r, RegExp(r, 'i') === r, String(new RegExp(r)), "
                "String(RegExp(r, 'i'))].join()"),
      "true,false,false,/a/g,/a/i");
  EXPECT_EQ(Js("var seen = []; var like = {get [Symbol.match]() { seen.push('match'); return true; }, "
                "get constructor() { seen.push('constructor'); return RegExp; }, get source() { seen.push('source'); return 's'; }, "
                "get flags() { seen.push('flags'); return 'g'; }}; "
                "[RegExp(like) === like, String(new RegExp(like)), seen].join()"),
      "true,/s/g,match,constructor,match,source,flags");
  EXPECT_EQ(Js("class R extends RegExp {}; var r = new R('a', 'g'); [r instanceof R, String(r), RegExp(r) !== r].join()"),
      "true,/a/g,true");
  EXPECT_EQ(Js("RegExp[Symbol.species] === RegExp"), "true");
  EXPECT_EQ(Js("RegExp.length + ':' + RegExp.name"), "2:RegExp");
}

TEST(RegExpObjects, CompileReplacesThePatternOrChangesNothing) {
  EXPECT_EQ(Js("var r = /a/g; r.lastIndex = 5; var same = r.compile('b', 'i'); [same === r, String(r), r.lastIndex].join()"),
      "true,/b/i,0");
  EXPECT_EQ(Js("var r = /a/; r.compile(/c/m); String(r)"), "/c/m");
  EXPECT_EQ(Js("var r = /a/g; r.lastIndex = 3; var e = ''; try { r.compile('('); } catch (x) { e = x.name; } "
                "[e, String(r), r.lastIndex].join()"),
      "SyntaxError,/a/g,3");
  EXPECT_EQ(Thrown("/a/.compile(/b/, 'g')"), "TypeError");
  EXPECT_EQ(Thrown("RegExp.prototype.compile.call(RegExp.prototype, 'a')"), "TypeError");
  EXPECT_EQ(Js("var r = /a/; Object.defineProperty(r, 'lastIndex', {value: 2, writable: false}); var e = ''; "
                "try { r.compile('b'); } catch (x) { e = x.name; } [e, r.source, r.lastIndex].join()"),
      "TypeError,b,2");
}

TEST(RegExpObjects, WhatAsksForARegExpFindsOne) {
  EXPECT_EQ(Js("Object.prototype.toString.call(/a/) + Object.prototype.toString.call(RegExp.prototype)"),
      "[object RegExp][object Object]");
  EXPECT_EQ(Thrown("'a'.includes(/a/)"), "TypeError");
  EXPECT_EQ(Js("var r = /a/; r[Symbol.match] = false; '/a/'.includes(r)"), "true");
  EXPECT_EQ(Thrown("Object.getOwnPropertyDescriptor(RegExp.prototype, 'source').get.call({})"), "TypeError");
  EXPECT_EQ(Thrown("Object.getOwnPropertyDescriptor(RegExp.prototype, 'global').get.call({})"), "TypeError");
  EXPECT_EQ(Thrown("Object.getOwnPropertyDescriptor(RegExp.prototype, 'global').get.call(1)"), "TypeError");
}

TEST(RegExpObjects, APatternCompiledTwiceIsTwoObjectsAndCollects) {
  Machine m;
  EXPECT_EQ(Eval(m, "var kept; for (var i = 0; i < 40; i++) { kept = new RegExp('(?<n' + i + '>a)', 'g'); "
                    "new RegExp(kept, 'i'); } String(kept)"),
      "/(?<n39>a)/g");
  EXPECT_EQ(grheap_collect(grheap_heap_get(m.w.ctx)), GRHEAP_OK);
}

TEST(RegExpMatching, ExecAnswersTheCapturesTheirPlacesAndTheNames) {
  EXPECT_EQ(Js("var m = /b(c)?(d)/.exec('abdbcd'); [m.index, m.input, m[0], m[1], m[2], m.length, m.groups].join()"),
      "1,abdbcd,bd,,d,3,");
  EXPECT_EQ(Js("Object.keys(/a(b)/d.exec('ab')).join()"), "0,1,index,input,groups,indices");
  EXPECT_EQ(Js("var m = /(?<x>a)(?<y>b)?/d.exec('za'); [m.index, m.groups.x, m.groups.y, Object.keys(m.groups), "
               "Object.getPrototypeOf(m.groups), m.indices[0], m.indices[1], m.indices[2], m.indices.groups.x].join('|')"),
      "1|a||x,y||1,2|1,2||1,2");
  EXPECT_EQ(Js("var m = /(?:(?<n>a)|(?<n>b))c/.exec('bc'); var p = /(?:(?<n>a)|(?<n>b))c/.exec('ac'); "
               "[m.groups.n, p.groups.n, Object.keys(m.groups).length].join()"),
      "b,a,1");
  EXPECT_EQ(Js("var m = /\\u00e9+/.exec('x\\u00e9\\u00e9y'); var w = /\\u00e9+/.exec('\\u0100\\u00e9\\u00e9'); [m.index, "
               "m[0].length, w.index, w[0].length].join()"),
      "1,2,1,2");
  EXPECT_EQ(Js("/a/.exec('b') === null && /a/.exec() === null && String(/undefined/.exec())"), "undefined");
}

TEST(RegExpMatching, LastIndexIsReadAndWrittenAsTheFlagsAsk) {
  EXPECT_EQ(Js("var r = /a/g, s = 'xaxa', o = []; var m; while ((m = r.exec(s)) !== null) { o.push(m.index, r.lastIndex); } "
               "o.push(r.lastIndex); o.join()"),
      "1,2,3,4,0");
  EXPECT_EQ(Js("var r = /a/y; r.lastIndex = 1; var x = r.exec('xaa'); var y = r.lastIndex; r.lastIndex = 0; var z = r.exec('xa'); "
               "[x.index, y, z, r.lastIndex].join()"),
      "1,2,,0");
  EXPECT_EQ(Js("var r = /a/; r.lastIndex = 7; var seen = 0; r.lastIndex = {valueOf: function () { seen++; return 7; }}; "
               "var m = r.exec('a'); [m.index, seen, typeof r.lastIndex].join()"),
      "0,1,object");
  EXPECT_EQ(Js("var r = /a/g; r.lastIndex = 5; [r.exec('a'), r.lastIndex].join()"), ",0");
  EXPECT_EQ(Thrown("var r = /a/g; Object.defineProperty(r, 'lastIndex', {writable: false}); r.exec('a')"), "TypeError");
  // Inside a pair, with `u`, the matcher takes the character the unit belongs to, and the matched substring begins at
  // `lastIndex` (clause 22.2.7.2, steps 13 and 17).
  EXPECT_EQ(Js("var r = /./gu; r.lastIndex = 1; var m = r.exec('\\ud83d\\ude00'); [m.index, m[0].length, r.lastIndex].join()"),
      "1,1,2");
}

TEST(RegExpMatching, TheProgramFollowsTheFlagsThatChangeWhatItMatches) {
  EXPECT_EQ(Js("var a = /a/; var i = new RegExp(a, 'i'); [a.test('A'), i.test('A'), a.test('A')].join()"), "false,true,false");
  EXPECT_EQ(Js("var r = /a/; r.compile('b'); [r.test('a'), r.test('b')].join()"), "false,true");
}

TEST(RegExpMatching, TestAsksTheObjectsExec) {
  EXPECT_EQ(Js("var r = /a/; r.exec = function (s) { return s === 'z' ? {} : null; }; [r.test('z'), r.test('a')].join()"),
      "true,false");
  EXPECT_EQ(Thrown("var r = /a/; r.exec = function () { return 1; }; r.test('a')"), "TypeError");
  EXPECT_EQ(Js("RegExp.prototype.test.call({exec: function () { return {}; }}, 'a')"), "true");
  EXPECT_EQ(Thrown("RegExp.prototype.test.call({}, 'a')"), "TypeError");
  EXPECT_EQ(Thrown("RegExp.prototype.exec.call({}, 'a')"), "TypeError");
}

TEST(RegExpMatching, ASearchLongerThanOneStepIsTheSameSearch) {
  EXPECT_EQ(Js("var m = /(a*)b/.exec('a'.repeat(100000) + 'b'); [m.index, m[1].length].join()"), "0,100000");
  EXPECT_EQ(Js("var r = /x(?=y)/g; var s = 'x'.repeat(50000) + 'xy'; var m = r.exec(s); [m.index, r.lastIndex].join()"),
      "50000,50001");
}

TEST(RegExpSymbols, TheStringMethodsReachThem) {
  EXPECT_EQ(Js("['a1b22'.match(/\\d+/g).join('+'), 'a1b22'.match(/\\d+/).index, 'ab'.match(/x/g), "
               "'ab'.match(/x/), 'a.b'.match('.')[0], 'xyz'.search(/z/), 'xyz'.search('y'), 'x'.search(/q/)].join('|')"),
      "1+22|1|||a|2|1|-1");
  EXPECT_EQ(Js("Array.from('a1b22'.matchAll(/(\\d+)/g), m => m.index + ':' + m[1]).join()"), "1:1,3:22");
  EXPECT_EQ(Js("Array.from('a1a'.matchAll('a'), m => m.index).join()"), "0,2");
  EXPECT_EQ(Thrown("'a'.matchAll(/a/)"), "TypeError");
  EXPECT_EQ(Js("var i = 'aa'.matchAll(/a/g); [String(i), Object.getPrototypeOf(i)[Symbol.toStringTag]].join()"),
      "[object RegExp String Iterator],RegExp String Iterator");
  EXPECT_EQ(Js("var m = 'aaa'.match(/(?:)/g); [m.length, m.join('')].join()"), "4,");
  EXPECT_EQ(Js("['\\ud83d\\ude00'.match(/(?:)/gu).length, '\\ud83d\\ude00'.match(/(?:)/g).length].join()"), "2,3");
}

TEST(RegExpSymbols, ReplaceReadsTheTemplate) {
  EXPECT_EQ(Js("'abcabc'.replace(/(b)(c)?/g, '[$1$2|$&|$`|$\\'|$$|$3|$01|$0|$]')"),
      "a[bc|bc|a|abc|$|$3|b|$0|$]a[bc|bc|abca||$|$3|b|$0|$]");
  EXPECT_EQ(Js("'ab'.replace(/(?<x>a)(?<y>z)?/, '<$<x>|$<y>|$<none>|$<x') + 'ab'.replace(/a/, '$<x>')"), "<a|||$<xb$<x>b");
  EXPECT_EQ(Js("'abcdefghijk'.replace(/(a)(b)(c)(d)(e)(f)(g)(h)(i)(j)/, '$10|$11|$2')"), "j|a1|bk");
  EXPECT_EQ(Js("var seen = []; var r = 'a1b2'.replace(/[0-9]/g, function () { seen.push(Array.from(arguments).join()); "
               "return 'x'; }); [r, seen.join(';')].join()"),
      "axbx,1,1,a1b2;2,3,a1b2");
  EXPECT_EQ(Js("'ab'.replace(/(?<n>b)/, (m, c, at, s, groups) => groups.n + at)"), "ab1");
  EXPECT_EQ(Js("['aaa'.replaceAll(/a/g, 'b'), 'aaa'.replace(/a/y, 'b'), 'aaa'.replace(/(?:)/g, '-')].join()"),
      "bbb,baa,-a-a-a-");
  EXPECT_EQ(Thrown("'a'.replaceAll(/a/, 'b')"), "TypeError");
  // A result that begins before the last one ended gives nothing, though the function is called for it.
  EXPECT_EQ(Js("var n = 0, k = 0; var rx = {flags: 'g', exec: function () { k++; return k === 1 ? {0: 'bc', index: 1} : "
               "k === 2 ? {0: 'a', index: 0} : null; }}; var out = RegExp.prototype[Symbol.replace].call(rx, 'abcd', function () "
               "{ n++; return 'X'; }); [out, n].join()"),
      "aXd,2");
}

TEST(RegExpSymbols, SearchPutsLastIndexBack) {
  EXPECT_EQ(Js("var r = /b/g; r.lastIndex = 9; [r[Symbol.search]('ab'), r.lastIndex].join()"), "1,9");
}

TEST(RegExpSymbols, SplitUsesAStickyCopy) {
  EXPECT_EQ(Js("var j = function (a) { return a.length + ':' + a.join('+'); }; [j('a1b2c'.split(/(\\d)/)), j('abc'.split(/(?:)/)), "
               "j(''.split(/a/)), j(''.split(/(?:)/)), j('aaa'.split(/a/, 2)), j('ab'.split(/a*/))].join('|')"),
      "5:a+1+b+2+c|3:a+b+c|1:|0:|2:+|2:+b");
  EXPECT_EQ(Js("var seen; var r = /,/; r.constructor = {[Symbol.species]: function (p, f) { seen = f; return new RegExp(p, f); }}; "
               "[r[Symbol.split]('a,b').join('+'), seen].join()"),
      "a+b,y");
}

TEST(RegExpLegacy, TheStaticsAreTheLastMatchs) {
  EXPECT_EQ(Js("var a = function () { return [RegExp.input, RegExp.$_, RegExp.lastMatch, RegExp['$&'], RegExp.lastParen, "
               "RegExp['$+'], RegExp.leftContext, RegExp['$`'], RegExp.rightContext, RegExp[\"$'\"], RegExp.$1, RegExp.$2, "
               "RegExp.$3].join(); }; var before = a(); /(b)(c)/.exec('abcd'); [before, a()].join('/')"),
      ",,,,,,,,,,,,/abcd,abcd,bc,bc,c,c,a,a,d,d,b,c,");
  EXPECT_EQ(Js("/(a)(z)?/.test('a'); var x = [RegExp.$1, RegExp.$2, RegExp.lastParen]; /z/.test('a'); x.push(RegExp.lastMatch); "
               "x.join()"),
      "a,,,a");
  EXPECT_EQ(Js("RegExp.input = 7; var x = [RegExp.input, typeof RegExp.$_]; /b/.exec('abc'); x.push(RegExp.input); x.join()"),
      "7,string,abc");
  // A subclass's match, and one through a String method, are the last too.
  EXPECT_EQ(Js("class R extends RegExp {} new R('q').test('q'); var x = [RegExp.lastMatch]; 'xyz'.split(/y/); "
               "x.push(RegExp.lastMatch); x.join()"),
      "q,y");
}

TEST(RegExpLegacy, OnlyTheRealmsRegExpHasThemAndCompileKeepsToIt) {
  EXPECT_EQ(Thrown("class R extends RegExp {} R.lastMatch"), "TypeError");
  EXPECT_EQ(Thrown("Object.getOwnPropertyDescriptor(RegExp, '$1').get.call({})"), "TypeError");
  EXPECT_EQ(Js("var d = Object.getOwnPropertyDescriptor(RegExp, 'input'), e = Object.getOwnPropertyDescriptor(RegExp, '$1'); "
               "[d.enumerable, d.configurable, typeof d.set, typeof e.set].join()"),
      "false,true,function,undefined");
  EXPECT_EQ(Thrown("class R extends RegExp {} new R('a').compile('b')"), "TypeError");
  EXPECT_EQ(Js("var r = /a/; r.compile('b').source"), "b");
}

// Every code unit, alone, first and second, against a table made here from the text (clause 22.2.5.1), and the answer as a
// pattern matching what it was made from.
// What clause 22.2.5.1 writes for one code unit that no pair holds, as `\u` escapes of a string literal.
std::string escaped_literal(unsigned c, bool first) {
  auto unit = [](unsigned u) {
    char b[8];
    std::snprintf(b, sizeof b, "\\u%04x", u);
    return std::string(b);
  };
  auto text = [&](const std::string & ascii) {
    std::string out;
    for (char x : ascii) {
      out += unit(static_cast<unsigned char>(x));
    }
    return out;
  };
  char hex[8];
  const std::string syntax = "^$\\.*+?()[]{}|/", other = ",-=<>#&!%:;@~'`\"";
  const bool space = c == 32 || c == 160 || c == 5760 || (c >= 8192 && c <= 8202) || c == 8232 || c == 8233 || c == 8239 ||
                     c == 8287 || c == 12288 || c == 65279;
  if (first && c < 128 && std::isalnum(static_cast<int>(c))) {
    std::snprintf(hex, sizeof hex, "\\x%02x", c);
    return text(hex);
  }
  if (c < 128 && c != 0 && syntax.find(static_cast<char>(c)) != std::string::npos) {
    return unit('\\') + unit(c);
  }
  if (c >= 9 && c <= 13) {
    return unit('\\') + unit(static_cast<unsigned char>("tnvfr"[c - 9]));
  }
  if ((c < 128 && c != 0 && other.find(static_cast<char>(c)) != std::string::npos) || space || (c >= 0xd800 && c <= 0xdfff)) {
    std::snprintf(hex, sizeof hex, c <= 255 ? "\\x%02x" : "\\u%04x", c);
    return text(hex);
  }
  return unit(c);
}

TEST(RegExpEscape, EveryCodeUnit) {
  if (tortured()) {
    // The same units, many to a string, so that the run allocates a few thousand times and not a few hundred thousand: each
    // unit after a `_`, so that no two make a pair, and each of the first 256 alone, where a letter or digit is escaped. One
    // machine for them all, since a machine is what takes longest to make when every allocation collects.
    Machine m;
    for (unsigned from = 0; from <= 0xffff; from += 0x1000) {
      std::string given, wanted;
      for (unsigned c = from; c < from + 0x1000; c++) {
        char b[16];
        std::snprintf(b, sizeof b, "\\u%04x", c);
        given += std::string("\\u005f") + b;
        wanted += std::string("\\u005f") + escaped_literal(c, false);
      }
      EXPECT_EQ(Eval(m, "var s = '" + given + "', a = RegExp.escape(s); String(a === '" + wanted +
                            "' && new RegExp('^' + a + '$', 'u').test(s))"),
          "true")
          << from;
    }
    std::string alone = "var wrong = [];";
    for (unsigned c = 0; c < 256; c++) {
      char b[8];
      std::snprintf(b, sizeof b, "\\u%04x", c);
      alone += std::string("if (RegExp.escape('") + b + "') !== '" + escaped_literal(c, true) + "') { wrong.push(" +
               std::to_string(c) + "); }";
    }
    EXPECT_EQ(Eval(m, alone + "wrong.join()"), "");
    return;
  }
  EXPECT_EQ(Js(R"JS(
    var hex = function (c, n) { var s = c.toString(16); while (s.length < n) { s = '0' + s; } return s; };
    var space = [32, 160, 5760, 8192, 8193, 8194, 8195, 8196, 8197, 8198, 8199, 8200, 8201, 8202, 8232, 8233, 8239, 8287, 12288, 65279];
    var expected = function (c, first) {
      var s = String.fromCharCode(c);
      if (first && /^[0-9A-Za-z]$/.test(s)) { return '\\x' + hex(c, 2); }
      if ('^$\\.*+?()[]{}|/'.indexOf(s) >= 0) { return '\\' + s; }
      if (c >= 9 && c <= 13) { return '\\' + 'tnvfr'[c - 9]; }
      if (',-=<>#&!%:;@~\'`"'.indexOf(s) >= 0 || space.indexOf(c) >= 0 || (c >= 0xd800 && c <= 0xdfff)) {
        return c <= 255 ? '\\x' + hex(c, 2) : '\\u' + hex(c, 4);
      }
      return s;
    };
    var bad = [];
    for (var c = 0; c <= 0xffff; c++) {
      var s = String.fromCharCode(c), a = RegExp.escape(s), b = RegExp.escape('_' + s);
      if (a !== expected(c, true) || b !== '_' + expected(c, false) || !new RegExp('^' + a + '$', 'u').test(s)) { bad.push(c); }
    }
    bad.slice(0, 20).join() + ':' + bad.length
  )JS"), ":0");

}

TEST(RegExpEscape, AStringAndOnlyAString) {
  EXPECT_EQ(Js("[RegExp.escape(''), RegExp.escape('\\ud83d\\ude00x') === '\\ud83d\\ude00x', RegExp.escape('1.5'), RegExp.escape.length].join()"),
      ",true,\\x31\\.5,1");
  EXPECT_EQ(Thrown("RegExp.escape(1)"), "TypeError");
  EXPECT_EQ(Thrown("RegExp.escape(new String('a'))"), "TypeError");
}

// `exec` and `test` of an object nothing has touched are done in C. Each way of touching one must give what the clauses give.
TEST(RegExpFast, WhatTheShortCutMustNotTake) {
  EXPECT_EQ(Js("var r = /a/g; Object.freeze(r); var t = 'none'; try { r.test('a'); } catch (e) { t = e.constructor.name; } t"),
      "TypeError");
  EXPECT_EQ(Js("var r = /a/; Object.freeze(r); r.exec('xa').index"), "1");
  EXPECT_EQ(Js("var r = /a/; r.exec = function () { return null; }; r.test('a')"), "false");
  EXPECT_EQ(Js("var r = /a/; var p = {__proto__: RegExp.prototype, exec: function () { return null; }}; "
               "Object.setPrototypeOf(r, p); [r.test('a'), r.exec('a')].join()"),
      "false,");
  EXPECT_EQ(Js("var real = RegExp.prototype.exec; var r = /a/; var first = r.test('a'); var n = 0; RegExp.prototype.exec = "
               "function (s) { n++; return real.call(this, s); }; [first, r.test('a'), n].join()"),
      "true,true,1");
  EXPECT_EQ(Js("var r = /a/g, n = 0; r.lastIndex = {valueOf: function () { n++; return 1; }}; var m = r.exec('aa'); "
               "[n, m.index, r.lastIndex].join()"),
      "1,1,2");
  EXPECT_EQ(Js("var r = /a/g, s = {toString: function () { r.lastIndex = 1; return 'aa'; }}; [r.exec(s).index, r.lastIndex]"
               ".join()"),
      "1,2");
  EXPECT_EQ(Js("var r = /a/g; r.lastIndex = -0; var a = r.test('a'); r.lastIndex = 1.5; var b = r.test('aaa'); "
               "[a, b, r.lastIndex].join()"),
      "true,true,2");
  EXPECT_EQ(Js("var r = /a/y; var x = [r.test('a'), r.lastIndex, r.test('a'), r.lastIndex, RegExp.lastMatch]; x.join()"),
      "true,1,false,0,a");
  EXPECT_EQ(Js("var r = /a/g; r.lastIndex = 9; [r.exec('a'), r.lastIndex, /(b)/.test('b'), RegExp.$1].join()"), ",0,true,b");
}

// An image holds no program: a RegExp, a literal's and one of the constructor, matches after the restore as before it, and
// the bytes of an image do not depend on whether its patterns were ever compiled.
TEST(RegExpRun, AnImageHoldsNoProgramAndTheFirstMatchMakesOne) {
  const char * make = "var lit = /(?<x>a)(b)?/g; "
                      "var r = /(a)b/y, c = new RegExp('(?<y>b+)', 'g'); r.lastIndex = 0";
  const char * use = "lit.lastIndex = 0; r.lastIndex = 0; c.lastIndex = 0; [lit.exec('xab').index, lit.lastIndex, r.exec('abab')[1], r.lastIndex, 'abbbab'.replace(c, '[$<y>]'), "
                     "RegExp.lastMatch].join()";
  const char * expected = "1,3,a,2,a[bbb]a[b],b";
  GRHEAP_TypeResolver resolve = [](void *, const char * name) { return glecma_heap_type_by_name(name); };
  GRHEAP_Image * images[2] = {nullptr, nullptr};
  for (int used = 0; used < 2; used++) {
    Machine m(steady());
    Eval(m, make);
    if (used == 1) {
      EXPECT_EQ(Eval(m, use), expected);
    }
    ASSERT_EQ(glecma_agent_set_root(m.w.agent, GLECMA_ROOT_RUN_RESULT, GLECMA_UNDEFINED), GLECMA_OK);
    ASSERT_EQ(glecma_agent_set_root(m.w.agent, GLECMA_ROOT_PERSISTENT_TABLE, get(m.w.agent, m.realm)), GLECMA_OK);
    // The handles are roots an image has to find again, so none is open while it is taken.
    ASSERT_EQ(glecma_scope_close(m.w.agent), GLECMA_OK);
    EXPECT_EQ(grheap_image_take(m.w.heap, nullptr, &images[used]), GRHEAP_OK);
    ASSERT_EQ(glecma_scope_open(m.w.agent, nullptr), GLECMA_OK);
  }
  for (GRHEAP_Image * image : images) {
    WorldConfig c = steady();
    c.attach = false;
    Machine m(image, resolve, c);
    EXPECT_EQ(Eval(m, use), expected);
    EXPECT_EQ(Eval(m, use), expected);
    grheap_image_release(image);
  }
}

// A search of many steps is charged for its work once: the fuel grows as the text does, not as its square.
TEST(RegExpRun, ASearchRefusedMemoryIsBegunAgain) {
  uint64_t pauses = 0;
  for (uint64_t room = 64u << 10; room <= 64u << 20; room += room / 4) {
    Machine m;
    Eval(m, "var s = 'a'.repeat(100000) + 'c', r = /(x|a)*b/y");
    m.room = room;
    EXPECT_EQ(Eval(m, "String(r.test(s))"), "false") << room;
    pauses += m.pauses;
  }
  // Some limits refuse the search's stacks as they grow: the run pauses, and the search is begun again when it goes on.
  EXPECT_GT(pauses, 0u);
}

TEST(RegExpRun, TheFuelOfALongSearchGrowsAsItsText) {
  uint64_t fuel[2];
  for (int i = 0; i < 2; i++) {
    Machine m;
    Eval(m, std::string("var s = 'a'.repeat(") + (i == 0 ? "100000" : "400000") + ") + 'c', r = /(?:x|a)*b/y");
    const uint64_t before = grcore_context_fuel_used(m.w.ctx);
    EXPECT_EQ(Eval(m, "r.test(s)"), "false");
    fuel[i] = grcore_context_fuel_used(m.w.ctx) - before;
  }
  EXPECT_GT(fuel[0], 0u);
  EXPECT_LT(fuel[1], 6 * fuel[0]) << fuel[0] << " " << fuel[1];
}

// A literal evaluated again is not compiled again: what its pattern costs to compile is paid once, whatever is collected.
TEST(RegExpRun, ALiteralIsCompiledOnceThroughCollections) {
  Machine m;
  Eval(m, "var i, last; function f() { return /" + std::string(4000, 'a') + "/ } last = f()");
  const uint64_t before = grcore_context_fuel_used(m.w.ctx);
  Eval(m, "last = null");
  for (int i = 0; i < 20; i++) {
    ASSERT_EQ(grheap_collect(m.w.heap), GRHEAP_OK);
    Eval(m, "for (i = 0; i < 10; i++) { last = f() } last = null");
  }
  EXPECT_LT(grcore_context_fuel_used(m.w.ctx) - before, 20u * 1000u);
}

// The statics are the running realm's own.
TEST(RegExpRun, TheStaticsOfOneRealmAreNotAnothers) {
  Machine m;
  GLECMA_Handle first = m.realm, second = GLECMA_NO_HANDLE;
  EXPECT_EQ(Eval(m, "/a/.exec('a'); RegExp.lastMatch"), "a");
  ASSERT_EQ(glecma_realm_create(m.w.agent, GLECMA_REALM_HOST_HELD, nullptr, &second, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_set_current(m.w.agent, second, nullptr), GLECMA_OK);
  m.realm = second;
  EXPECT_EQ(Eval(m, "RegExp.lastMatch + '|' + /b/.exec('b')[0] + '|' + RegExp.lastMatch"), "|b|b");
  ASSERT_EQ(glecma_realm_set_current(m.w.agent, first, nullptr), GLECMA_OK);
  m.realm = first;
  EXPECT_EQ(Eval(m, "RegExp.lastMatch"), "a");
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
