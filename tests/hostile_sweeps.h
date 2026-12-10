// SPDX-License-Identifier: LGPL-3.0-only
//
// Copyright (C) 2026 Corey Pennycuff
//
// This file is part of Ghoti.io Lang-ecmascript.
//
// Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
// modify it under the terms of the GNU Lesser General Public License version 3
// as published by the Free Software Foundation.
//
// Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
// General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// The doubling sweeps over hostile input, shared by the memory checks of
// `make test` (tests/unit/test_hostile.cpp) and the wall-clock checks of
// `make test-timing` (tests/timing/timing_hostile.cpp): the families of input,
// one run of each at a size with its time and its exactly counted memory, and
// a sweep over the sizes. Time is a ratio of wall-clock figures and moves with
// the load of the host, so only the timing gate, meant for a quiet host,
// asserts it; memory is counted by a metering allocator and is the same on any
// host, so `make test` asserts it.

#ifndef GHOTI_IO_GLECMA_TESTS_HOSTILE_SWEEPS_H
#define GHOTI_IO_GLECMA_TESTS_HOSTILE_SWEEPS_H

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include <gtest/gtest.h>

#include <time.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "test_helpers.h"

namespace glecma_hostile {


// ---- The factor the sweeps stay linear within -------------------------------------------

// The cost per unit of input, at the largest size of a sweep divided by the
// cost per unit at its smallest, must not pass these. 1.0 would be exactly
// linear; a quadratic cost grows by the ratio of the largest size to the
// smallest (32 here), so these are two orders of magnitude from the failure
// they are there to see, and one order from what a quiet machine measures
// (documentation/design.md, "Hostile input", gives the figures taken). Time
// is the least of several runs, and is measured with a deadline over the
// whole sweep, so that a cost that does not finish fails and does not hang.
inline constexpr double kTimeFactor = 3.0;
// Memory is counted exactly (every allocation the library makes, through a
// metering allocator), so the bound is on the library's arenas, which double
// as they grow: a table that has just doubled holds up to twice what it
// needs, and a sweep that lands on one holds that more per unit.
inline constexpr double kMemoryFactor = 2.5;
// The sizes of a sweep: the smallest, doubled this many times.
inline constexpr int kDoublings = 5;

inline double Now() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

// Valgrind and ThreadSanitizer make a run much slower, and so does an emulator;
// the sweeps then use smaller sizes (the cost per byte is a ratio, so it still
// says what it says). `make test-valgrind` and `make test-tsan` set
// GLECMA_TEST_SLOW, a run under Valgrind that did not is noticed by its
// preload, and a cross gate under qemu sets it.
inline bool Slow() {
  const char * preload = std::getenv("LD_PRELOAD");
  if (preload != nullptr && (std::strstr(preload, "vgpreload") != nullptr || std::strstr(preload, "valgrind") != nullptr)) {
    return true;
  }
  return std::getenv("GLECMA_TEST_SLOW") != nullptr;
}

inline bool Verbose() { return std::getenv("GLECMA_TEST_VERBOSE") != nullptr; }

struct Measure {
  size_t n = 0;
  size_t bytes = 0;
  double seconds = 0;
  size_t peak = 0;
  size_t calls = 0;
  GLECMA_Result result = GLECMA_OK;
};

enum class What { Parse, DecodeUtf8, DecodeUtf16, Stream };

struct Family {
  const char * name;
  size_t base;  // n at the smallest size
  std::function<std::string(size_t)> make;
  uint32_t goal = GLECMA_PARSE_SCRIPT;
  What what = What::Parse;
};

struct OneByteReader {
  const std::string * text;
  size_t at;
};

inline GLECMA_Result ReadOneByte(void * context, void * buffer, size_t capacity, size_t * out_read) {
  auto * reader = static_cast<OneByteReader *>(context);
  size_t n = reader->at < reader->text->size() && capacity > 0 ? 1 : 0;
  if (n != 0) {
    std::memcpy(buffer, reader->text->data() + reader->at, 1);
    reader->at++;
  }
  *out_read = n;
  return GLECMA_OK;
}

// One run of the work: returns false when the result was not what a valid
// input gives.
inline Measure Run(const Family & family, size_t n, int repeats) {
  const std::string text = family.make(n);
  Measure m;
  m.n = n;
  m.bytes = text.size();
  m.seconds = 1e300;
  std::vector<uint16_t> wide;
  if (family.what == What::DecodeUtf16) {
    for (unsigned char c : text) {
      wide.push_back(c);  // the families are ASCII, and the UTF-16 decoder is measured on it
    }
  }
  for (int r = 0; r < repeats; r++) {
    glecma_test::MeteringAllocator meter;
    GLECMA_Source * source = nullptr;
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    double begin = 0, end = 0;
    GLECMA_Result result = GLECMA_OK;
    if (family.what == What::DecodeUtf8) {
      begin = Now();
      result = glecma_source_create_utf8(text.data(), text.size(), nullptr, meter.get(), &failure, &source);
      end = Now();
    } else if (family.what == What::DecodeUtf16) {
      begin = Now();
      result = glecma_source_create_utf16(wide.data(), wide.size(), nullptr, meter.get(), &failure, &source);
      end = Now();
    } else if (family.what == What::Stream) {
      OneByteReader reader{&text, 0};
      GLECMA_Stream * stream = nullptr;
      EXPECT_EQ(glecma_stream_create_callback(&ReadOneByte, nullptr, &reader, meter.get(), &stream), GLECMA_OK);
      begin = Now();
      result = glecma_source_create_stream(stream, GLECMA_ENCODING_UTF8, nullptr, meter.get(), &failure, &source);
      end = Now();
      glecma_stream_destroy(stream);
    } else {
      EXPECT_EQ(glecma_source_create_utf8(text.data(), text.size(), nullptr, meter.get(), &failure, &source), GLECMA_OK);
      // A sanitizer's frames are twice as large, and the families that nest at the cap would meet the
      // default grant of stack before the cap; the grant here is what the main thread has to give.
      GLECMA_Limits limits = GLECMA_LIMITS_INIT;
      limits.native_stack_bytes = uint64_t{6} << 20;
      GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
      options.goal = family.goal;
      options.limits = &limits;
      GLECMA_Tree * tree = nullptr;
      begin = Now();
      result = glecma_parse(source, &options, meter.get(), &failure, &tree);
      end = Now();
      glecma_tree_destroy(tree);
    }
    m.result = result;
    if (result != GLECMA_OK) {
      ADD_FAILURE() << family.name << " n=" << n << ": " << (failure.message != nullptr ? failure.message : "?")
                    << " at " << failure.location.offset;
      glecma_source_release(source);
      return m;
    }
    glecma_source_release(source);
    EXPECT_EQ(meter.live_bytes(), 0u) << family.name;
    m.seconds = std::min(m.seconds, end - begin);
    m.peak = meter.peak_bytes();
    m.calls = meter.calls();
  }
  return m;
}

// A sweep of one family: the sizes, the cost per unit of the text at each, and
// the factor of the largest over the smallest.
// What a sweep asserts: the time factor (the timing gate's, on a quiet host)
// or the memory factor (counted exactly, so the same under any load).
enum class Check { Time, Memory };

inline void Sweep(const Family & family, Check check, double * worst_time, double * worst_memory) {
  const int doublings = Slow() ? kDoublings - 2 : kDoublings;
  std::vector<Measure> runs;
  for (int k = 0; k <= doublings; k++) {
    const size_t n = std::max<size_t>(family.base / (Slow() ? 8 : 2), 1) << k;
    // The smaller runs repeat more, since they are the ones a timer disturbs.
    // Memory is counted exactly and needs one run.
    runs.push_back(Run(family, n, check == Check::Memory ? 1 : k < 3 ? 5 : 3));
    if (runs.back().result != GLECMA_OK) {
      return;
    }
  }
  auto per_byte_time = [&](const Measure & m) { return m.seconds / static_cast<double>(m.bytes); };
  auto per_byte_memory = [&](const Measure & m) { return static_cast<double>(m.peak) / static_cast<double>(m.bytes); };
  // The least per-unit cost at the three smallest sizes is the baseline: the
  // smallest alone carries the fixed cost of the tables a parse starts with.
  double base_time = 1e300, base_memory = 1e300;
  for (int k = 0; k < 3; k++) {
    base_time = std::min(base_time, per_byte_time(runs[static_cast<size_t>(k)]));
    base_memory = std::min(base_memory, per_byte_memory(runs[static_cast<size_t>(k)]));
  }
  double time_factor = 0, memory_factor = 0;
  for (size_t k = 3; k < runs.size(); k++) {
    time_factor = std::max(time_factor, per_byte_time(runs[k]) / base_time);
    memory_factor = std::max(memory_factor, per_byte_memory(runs[k]) / base_memory);
  }
  if (Verbose()) {
    std::printf("%-26s %8zu..%-9zu bytes  time x%.2f  memory x%.2f  (%.1f ns/byte, %.1f bytes/byte at the smallest)\n",
        family.name, runs.front().bytes, runs.back().bytes, time_factor, memory_factor,
        base_time * 1e9, base_memory);
  }
  *worst_time = std::max(*worst_time, time_factor);
  *worst_memory = std::max(*worst_memory, memory_factor);
  if (check == Check::Time) {
    EXPECT_LE(time_factor, kTimeFactor) << family.name << ": the cost per byte grew by this factor as the input grew "
                                        << (1 << doublings) << " times";
  } else {
    EXPECT_LE(memory_factor, kMemoryFactor) << family.name << ": the memory per byte grew by this factor";
  }
}

inline std::string Repeat(const std::string & unit, size_t n) {
  std::string s;
  s.reserve(unit.size() * n);
  for (size_t i = 0; i < n; i++) {
    s += unit;
  }
  return s;
}

// `unit` with each `@` replaced by the number i, repeated for i below n.
inline std::string Numbered(const std::string & unit, size_t n) {
  std::string s;
  for (size_t i = 0; i < n; i++) {
    for (char c : unit) {
      if (c == '@') {
        s += std::to_string(i);
      } else {
        s += c;
      }
    }
  }
  return s;
}

// The first and last of a nest that is `depth` deep around `middle`.
inline std::string Nest(const std::string & open, const std::string & middle, const std::string & close, size_t depth) {
  std::string s;
  for (size_t i = 0; i < depth; i++) {
    s += open;
  }
  s += middle;
  for (size_t i = 0; i < depth; i++) {
    s += close;
  }
  return s;
}

inline std::vector<Family> Families() {
  std::vector<Family> f;
  // Many of one thing.
  f.push_back({"statements", 4096, [](size_t n) { return Repeat("x = 1;\n", n); }});
  f.push_back({"distinct-var-names", 2048, [](size_t n) { return Numbered("var v@;\n", n); }});
  f.push_back({"distinct-let-names", 2048, [](size_t n) { return Numbered("let v@;\n", n); }});
  f.push_back({"one-name-redeclared", 4096, [](size_t n) { return Repeat("var a;\n", n); }});
  f.push_back({"distinct-references", 2048, [](size_t n) { return Numbered("r@;\n", n); }});
  f.push_back({"functions", 1024, [](size_t n) { return Numbered("function f@(a, b) { return a + b; }\n", n); }});
  f.push_back({"duplicate-parameters", 2048, [](size_t n) {
    std::string s = "function f(";
    for (size_t i = 0; i < n; i++) {
      s += i == 0 ? "a" : ", a";
    }
    return s + ") {}";
  }});
  f.push_back({"many-parameters", 2048, [](size_t n) {
    std::string s = "function f(";
    for (size_t i = 0; i < n; i++) {
      s += (i == 0 ? "p" : ", p") + std::to_string(i);
    }
    return s + ") {}";
  }});
  f.push_back({"labels-and-jumps", 1024, [](size_t n) { return Numbered("l@: for (;;) { break l@; continue l@; }\n", n); }});
  f.push_back({"switch-cases", 2048, [](size_t n) {
    std::string s = "switch (x) {\n";
    for (size_t i = 0; i < n; i++) {
      s += "case " + std::to_string(i) + ": f(); break;\n";
    }
    return s + "}";
  }});
  // One long thing.
  f.push_back({"binary-chain", 8192, [](size_t n) { return "x = a" + Repeat(" + a", n) + ";"; }});
  f.push_back({"member-chain", 8192, [](size_t n) { return "x = a" + Repeat(".b", n) + ";"; }});
  f.push_back({"call-chain", 8192, [](size_t n) { return "x = f" + Repeat("()", n) + ";"; }});
  f.push_back({"optional-chain", 8192, [](size_t n) { return "x = a" + Repeat("?.b", n) + ";"; }});
  f.push_back({"comma-sequence", 8192, [](size_t n) { return "x = (a" + Repeat(", a", n) + ");"; }});
  f.push_back({"conditional-chains", 2048, [](size_t n) { return Repeat("y = a ? b : c ? d : e;\n", n); }});
  f.push_back({"array-literal", 8192, [](size_t n) { return "x = [" + Repeat("1, ", n) + "];"; }});
  f.push_back({"array-holes", 8192, [](size_t n) { return "x = [" + Repeat(",", n) + "];"; }});
  f.push_back({"object-distinct-keys", 2048, [](size_t n) { return "x = {" + Numbered("k@: 1, ", n) + "};"; }});
  f.push_back({"object-repeated-key", 2048, [](size_t n) { return "x = {" + Repeat("k: 1, ", n) + "};"; }});
  f.push_back({"object-shorthand", 2048, [](size_t n) { return "x = {" + Numbered("s@, ", n) + "};"; }});
  f.push_back({"spread-arguments", 4096, [](size_t n) { return "f(" + Repeat("...a, ", n) + ");"; }});
  // The cover grammars, where a parenthesis is not known to be an arrow function's head until its end.
  f.push_back({"arrow-parameter-list", 2048, [](size_t n) {
    std::string s = "x = (";
    for (size_t i = 0; i < n; i++) {
      s += (i == 0 ? "a" : ", a") + std::to_string(i);
    }
    return s + ") => 1;";
  }});
  f.push_back({"parenthesized-list-not-an-arrow", 2048, [](size_t n) {
    std::string s = "x = (";
    for (size_t i = 0; i < n; i++) {
      s += (i == 0 ? "a" : ", a") + std::to_string(i);
    }
    return s + ");";
  }});
  f.push_back({"arrow-candidates-in-sequence", 2048, [](size_t n) { return Repeat("(a, b = 1, ...c) => a;\n(a, b);\nasync (a, b);\nasync (a, b) => a;\n", n); }});
  f.push_back({"parenthesized-pattern-candidates", 2048, [](size_t n) { return Repeat("([a, {b = 1}], c = [d]) => a;\n[(a), b] = c;\n({e = 1} = f);\n", n); }});
  f.push_back({"destructuring-pattern", 2048, [](size_t n) { return "[" + Numbered("p@, ", n) + "] = x;"; }});
  f.push_back({"destructuring-object-pattern", 2048, [](size_t n) { return "({" + Numbered("p@, ", n) + "} = x);"; }});
  f.push_back({"nested-arrow-bodies-in-sequence", 1024, [](size_t n) { return Repeat("a => b => c => d => e;\n", n); }});
  // Templates, strings, comments, regular expressions.
  f.push_back({"template-substitutions", 4096, [](size_t n) { return "x = `" + Repeat("${a}", n) + "`;"; }});
  f.push_back({"template-text", 65536, [](size_t n) { return "x = `" + Repeat("t", n) + "`;"; }});
  f.push_back({"tagged-templates", 2048, [](size_t n) { return Repeat("tag`a${b}c${d}`;\n", n); }});
  f.push_back({"template-in-template", 2048, [](size_t n) { return Repeat("x = `a${`b${`c`}`}`;\n", n); }});
  f.push_back({"string-literal", 65536, [](size_t n) { return "x = '" + Repeat("s", n) + "';"; }});
  f.push_back({"string-escapes", 2048, [](size_t n) { return "x = '" + Repeat("\\n\\x41\\u0042\\u{43}", n) + "';"; }});
  f.push_back({"line-comment", 65536, [](size_t n) { return "// " + Repeat("c", n) + "\nx;"; }});
  f.push_back({"block-comment", 65536, [](size_t n) { return "/* " + Repeat("c\n", n) + "*/ x;"; }});
  f.push_back({"many-comments", 4096, [](size_t n) { return Repeat("/* c */ x; // d\n", n); }});
  f.push_back({"long-identifier", 65536, [](size_t n) { return Repeat("i", n) + ";"; }});
  f.push_back({"escaped-identifier", 8192, [](size_t n) { return Repeat("\\u0069", n) + ";"; }});
  f.push_back({"regexp-literals", 2048, [](size_t n) { return Repeat("x = /a(b|c)*[d-f]+\\d{2,3}/gi;\n", n); }});
  f.push_back({"long-regexp-literal", 16384, [](size_t n) { return "x = /" + Repeat("a", n) + "/;"; }});
  f.push_back({"regexp-alternation", 8192, [](size_t n) { return "x = /a" + Repeat("|a", n) + "/;"; }});
  f.push_back({"regexp-groups", 4096, [](size_t n) { return "x = /" + Repeat("(a)", n) + "/;"; }});
  f.push_back({"numeric-literals", 4096, [](size_t n) { return Repeat("x = 0x1F + 1_000.5e3 + 0b101n + 077;\n", n); }});
  // Lines, and the source's own work.
  f.push_back({"lines-lf", 16384, [](size_t n) { return Repeat("\n", n) + "x;"; }});
  f.push_back({"lines-crlf", 16384, [](size_t n) { return Repeat("\r\n", n) + "x;"; }});
  f.push_back({"decode-utf8", 65536, [](size_t n) { return Repeat("a", n); }, GLECMA_PARSE_SCRIPT, What::DecodeUtf8});
  f.push_back({"decode-utf16", 65536, [](size_t n) { return Repeat("a", n); }, GLECMA_PARSE_SCRIPT, What::DecodeUtf16});
  f.push_back({"decode-from-one-byte-reads", 16384, [](size_t n) { return Repeat("a", n); }, GLECMA_PARSE_SCRIPT, What::Stream});
  // Classes, private names and modules.
  f.push_back({"class-members", 1024, [](size_t n) { return "class C {" + Numbered("m@() {} static s@ = 1; #p@ = 1; get g@() { return this.#p@; }\n", n) + "}"; }});
  f.push_back({"private-name-references", 1024, [](size_t n) { return "class C { #p; m() {" + Repeat("this.#p; #p in this;", n) + "} }"; }});
  f.push_back({"classes-in-sequence", 512, [](size_t n) { return Numbered("class C@ extends B { #p = 1; static { s; } m(a = 1) { return super.m(a) + this.#p; } }\n", n); }});
  f.push_back({"module-exports", 1024, [](size_t n) { return Numbered("export const e@ = 1;\n", n); }, GLECMA_PARSE_MODULE});
  f.push_back({"module-export-list", 1024, [](size_t n) { return "const a = 1;\nexport {" + Numbered("a as x@, ", n) + "};"; }, GLECMA_PARSE_MODULE});
  f.push_back({"module-imports", 1024, [](size_t n) { return Numbered("import i@ from 'm@';\n", n) + "export {};"; }, GLECMA_PARSE_MODULE});
  f.push_back({"module-import-names", 1024, [](size_t n) { return "import {" + Numbered("n@ as l@, ", n) + "} from 'm';"; }, GLECMA_PARSE_MODULE});
  f.push_back({"module-top-level-await", 2048, [](size_t n) { return Repeat("await x;\n", n); }, GLECMA_PARSE_MODULE});
  // Many nests, each at (near) the nesting cap.
  f.push_back({"parenthesis-nests-at-the-cap", 16, [](size_t n) { return Repeat(Nest("(", "x", ")", 240) + ";\n", n); }});
  f.push_back({"array-nests-at-the-cap", 16, [](size_t n) { return Repeat(Nest("[", "x", "]", 240) + ";\n", n); }});
  f.push_back({"function-nests-at-the-cap", 16, [](size_t n) { return Repeat(Nest("function f() {", "", "}", 200) + "\n", n); }});
  f.push_back({"arrow-nests-at-the-cap", 16, [](size_t n) { return Repeat(Nest("(a) => ", "x", "", 240) + ";\n", n); }});
  f.push_back({"arrow-parameter-nests-at-the-cap", 16, [](size_t n) { return Repeat(Nest("(a = ", "x", ") => 0", 120) + ";\n", n); }});
  f.push_back({"template-nests-at-the-cap", 16, [](size_t n) { return Repeat(Nest("`${", "x", "}`", 100) + ";\n", n); }});
  f.push_back({"call-nests-at-the-cap", 16, [](size_t n) { return Repeat(Nest("f(", "x", ")", 240) + ";\n", n); }});
  f.push_back({"conditional-nests-at-the-cap", 16, [](size_t n) { return Repeat(Nest("a ? b : ", "x", "", 240) + ";\n", n); }});
  f.push_back({"pattern-nests-at-the-cap", 16, [](size_t n) { return Repeat(Nest("[", "x", "]", 240) + " = y;\n", n); }});
  f.push_back({"block-nests-at-the-cap", 16, [](size_t n) { return Repeat(Nest("{", "", "}", 240) + "\n", n); }});
  return f;
}


// ---- Nests ----------------------------------------------------------------------------------

// The cost per byte of a nest as its depth grows, the total levels being the
// same in all: a cost that depends on the depth of a nest, and not only on how
// many there are, is what changes. A nest of constructs the grammar cannot
// classify until its end (a parenthesis that turns out to be arrow parameters,
// an array literal that turns out to be a pattern) is read as one thing and
// read again as the other (clause 13.15.5, and the builder's rewind), so its
// cost per byte grows in proportion to its depth: quadratic in the depth of one
// nest, and bounded by the nesting cap. Every other nest costs the same per
// byte at any depth. The sweep says which is which, and a cost that grows
// faster than the depth, or any growth at all in a nest that is not one of the
// two, fails it.
struct Shape {
  const char * name;
  bool cover;  // read twice (arrow parameters or a pattern): cost per byte may grow with the depth
  std::function<std::string(size_t depth, size_t repeats)> make;
};


}  // namespace glecma_hostile

#endif /* GHOTI_IO_GLECMA_TESTS_HOSTILE_SWEEPS_H */
