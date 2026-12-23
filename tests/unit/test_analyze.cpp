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

// The scope summary of every function, computed from the builder's events: the same under the
// tree builder and under the checking builder (which builds no function body), function by function;
// and what the analysis says of captured bindings, free names, `arguments`, `eval`, `with` and `super`.

#include "compile/analyze.h"

#include "parse/builder.h"
#include "parse/parse_internal.h"

#include "../parse_test_support.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

using glecma_test::Parse;
using glecma_test::Parsed;

namespace {

std::string name_of(const GLECMA_Analysis * a, uint32_t symbol) {
  std::string s;
  for (uint32_t i = 0; i < a->symbol_lengths[symbol]; i++) {
    s += static_cast<char>(a->symbol_units[symbol][i]);
  }
  return s;
}

const char * kind_name(uint32_t kind) {
  switch (kind) {
  case 1: return "script";
  case 2: return "function";
  case 3: return "arrow";
  case 8: return "static";
  case 9: return "field";
  case 11: return "module";
  default: return "?";
  }
}

// One line per function-like scope, in source order: kind, range, flags, free names.
std::string summaries(const GLECMA_Analysis * a) {
  std::string out;
  for (uint32_t i = 0; i < a->scope_count; i++) {
    const GLECMA_ScopeInfo & s = a->scopes[i];
    if (!glecma_scope_is_function_like(s.kind)) {
      continue;
    }
    out += std::string(kind_name(s.kind)) + "@" + std::to_string(s.start) + "-" + std::to_string(s.end) + " flags=" +
        std::to_string(s.flags) + " free=[";
    std::vector<std::string> names;
    for (uint32_t k = 0; k < s.free_count; k++) {
      names.push_back(name_of(a, a->free_names[s.free_first + k]));
    }
    std::sort(names.begin(), names.end());
    for (size_t k = 0; k < names.size(); k++) {
      out += (k ? "," : "") + names[k];
    }
    out += "]\n";
  }
  return out;
}

struct Analyzed {
  Parsed parsed;
  GLECMA_Analysis * analysis = nullptr;
  explicit Analyzed(Parsed && p) : parsed(std::move(p)) {
    EXPECT_EQ(parsed.result, GLECMA_OK);
    EXPECT_EQ(glecma_analyze(parsed.tree, nullptr, &analysis), GLECMA_OK);
  }
  ~Analyzed() {
    glecma_analysis_destroy(analysis);
  }
  // The declaration of `name` directly in the first scope of the given kind that has it.
  const GLECMA_Decl * decl(const char * name) const {
    std::vector<uint16_t> units(name, name + std::strlen(name));
    uint32_t symbol = glecma_analysis_symbol(analysis, units.data(), units.size());
    if (symbol == GLECMA_NO_SYMBOL) {
      return nullptr;
    }
    for (uint32_t i = 0; i < analysis->scope_count; i++) {
      uint32_t d = glecma_analysis_find(analysis, i, symbol);
      if (d != GLECMA_NO_DECL) {
        return &analysis->decls[d];
      }
    }
    return nullptr;
  }
  uint32_t flags_of_function(size_t index) const {
    size_t seen = 0;
    for (uint32_t i = 0; i < analysis->scope_count; i++) {
      if (glecma_scope_is_function_like(analysis->scopes[i].kind) && seen++ == index) {
        return analysis->scopes[i].flags;
      }
    }
    return UINT32_MAX;
  }
  std::string free_of_function(size_t index) const {
    std::string all = summaries(analysis);
    size_t at = 0;
    for (size_t k = 0; k < index; k++) {
      at = all.find('\n', at) + 1;
    }
    size_t end = all.find('\n', at);
    std::string line = all.substr(at, end - at);
    return line.substr(line.find("free="));
  }
};

const char * kPrograms[] = {
  "var a = 1; function f(x) { return x + a; }",
  "function f() { var n = 0; return function () { return ++n; }; }",
  "let x = 1; { let y = x; function g() { return y; } }",
  "function f() { return () => arguments[0]; }",
  "function f(a, b) { var arguments; return arguments; }",
  "function f() { eval('1'); return g; }",
  "function f(o) { with (o) { return p + q; } }",
  "function f() { return this; } var g = () => this;",
  "class A { m() { return super.m(); } }",
  "function f() { try { } catch (e) { return () => e; } }",
  "for (let i = 0; i < 3; i++) { fs.push(() => i); }",
  "function f() { { function h() {} } return h; }",
  "function f(a = () => b, b) { return a; }",
  "var f = function g() { return g; };",
  "function f() { return new.target; } var g = () => new.target;",
  "function a() { function b() { function c() { return x + y; } var y; } var x; }",
  "typeof undefinedName; delete globalThis.q;",
  "function f() { for (var i of []) { } for (const k in {}) { } }",
  "function* g() { yield 1; } async function h() { await 1; }",
  "label: { let z; break label; } switch (1) { case 1: let w = 2; function q() { return w; } }",
};

}  // namespace

TEST(Analyze, TheSummariesAgreeUnderTheTreeBuilderAndTheCheckingBuilder) {
  for (const char * program : kPrograms) {
    for (bool strict : {false, true}) {
      Parsed probe = Parse(program, strict);
      if (probe.result != GLECMA_OK) {
        continue; // refused in this mode (`with` and `var arguments` in strict code)
      }
      Analyzed tree(Parse(program, strict));
      Analyzed checked(Parse(program, strict, GLECMA_PARSE_INTERNAL_CHECKING));
      ASSERT_TRUE(glecma_tree_is_checking(checked.parsed.tree)) << program;
      ASSERT_FALSE(glecma_tree_is_checking(tree.parsed.tree)) << program;
      EXPECT_EQ(summaries(tree.analysis), summaries(checked.analysis)) << program;
      EXPECT_EQ(tree.analysis->decl_count, checked.analysis->decl_count) << program;
      for (uint32_t i = 0; i < tree.analysis->decl_count; i++) {
        EXPECT_EQ(tree.analysis->decls[i].flags, checked.analysis->decls[i].flags) << program;
      }
    }
  }
}

TEST(Analyze, ACapturedBindingIsOneANestedFunctionMentions) {
  Analyzed a(Parse("function f() { var n = 0, m = 1; return function () { return ++n; }; }"));
  ASSERT_NE(a.decl("n"), nullptr);
  EXPECT_NE(a.decl("n")->flags & GLECMA_DF_CAPTURED, 0u);
  EXPECT_EQ(a.decl("m")->flags & GLECMA_DF_CAPTURED, 0u);
}

TEST(Analyze, ABlockBindingMentionedFromAClosureInTheBlockIsCaptured) {
  Analyzed a(Parse("{ let y = 1; let z = 2; function g() { return y; } }"));
  EXPECT_NE(a.decl("y")->flags & GLECMA_DF_CAPTURED, 0u);
  EXPECT_EQ(a.decl("z")->flags & GLECMA_DF_CAPTURED, 0u);
}

TEST(Analyze, FreeNamesAreWhatAFunctionMentionsAndNothingInsideBinds) {
  Analyzed a(Parse("var x; function f(p) { var q; return p + q + x + g(y); }"));
  EXPECT_EQ(a.free_of_function(1), "free=[g,x,y]");
  // The script declares x itself, so only what nothing declares is free there.
  EXPECT_EQ(a.free_of_function(0), "free=[g,y]");
}

TEST(Analyze, ANestedFunctionPutsItsFreeNamesInEveryFunctionAroundIt) {
  Analyzed a(Parse("function a() { var x; function b() { var y; function c() { return x + y + z; } } }"));
  EXPECT_EQ(a.free_of_function(1), "free=[z]");
  EXPECT_EQ(a.free_of_function(2), "free=[x,z]");
  EXPECT_EQ(a.free_of_function(3), "free=[x,y,z]");
}

TEST(Analyze, ArgumentsIsAnImplicitBindingOfTheNearestNonArrowFunction) {
  Analyzed a(Parse("function f() { return () => arguments[0]; } function g() { return 1; }"));
  EXPECT_NE(a.flags_of_function(1) & GLECMA_SF_ARGUMENTS, 0u);
  EXPECT_EQ(a.flags_of_function(2) & GLECMA_SF_ARGUMENTS, 0u);
  EXPECT_EQ(a.flags_of_function(3) & GLECMA_SF_ARGUMENTS, 0u);
  ASSERT_NE(a.decl("arguments"), nullptr);
  EXPECT_NE(a.decl("arguments")->flags & GLECMA_DF_CAPTURED, 0u); // the arrow reads it
  EXPECT_EQ(a.decl("arguments")->kind, GLECMA_ADECL_ARGUMENTS);
}

TEST(Analyze, ADeclaredArgumentsIsNotTheImplicitOne) {
  Analyzed a(Parse("function f(arguments) { return arguments; }"));
  EXPECT_EQ(a.flags_of_function(1) & GLECMA_SF_ARGUMENTS, 0u);
  EXPECT_EQ(a.decl("arguments")->kind, static_cast<uint32_t>(GLECMA_BDECL_PARAM));
}

TEST(Analyze, DirectEvalAndWithAreSeenInEveryFunctionThatContainsThem) {
  Analyzed e(Parse("function f() { function g() { eval('x'); } }"));
  EXPECT_NE(e.flags_of_function(0) & GLECMA_SF_EVAL, 0u);
  EXPECT_NE(e.flags_of_function(1) & GLECMA_SF_EVAL, 0u);
  EXPECT_NE(e.flags_of_function(2) & GLECMA_SF_EVAL, 0u);
  Analyzed w(Parse("function f(o) { var v = 1; with (o) { v; } } function h() {}"));
  EXPECT_NE(w.flags_of_function(1) & GLECMA_SF_WITH, 0u);
  EXPECT_EQ(w.flags_of_function(2) & GLECMA_SF_WITH, 0u);
  EXPECT_NE(w.decl("v")->flags & GLECMA_DF_CAPTURED, 0u); // a name under `with` is looked up by name
}

TEST(Analyze, EvalCapturesEverythingItCanSee) {
  Analyzed a(Parse("function f(p) { var v; let l; eval('p'); } var outer;"));
  EXPECT_NE(a.decl("p")->flags & GLECMA_DF_CAPTURED, 0u);
  EXPECT_NE(a.decl("v")->flags & GLECMA_DF_CAPTURED, 0u);
  EXPECT_NE(a.decl("l")->flags & GLECMA_DF_CAPTURED, 0u);
  EXPECT_NE(a.decl("outer")->flags & GLECMA_DF_CAPTURED, 0u);
  EXPECT_NE(a.flags_of_function(1) & GLECMA_SF_ARGUMENTS, 0u); // eval code may read it
}

TEST(Analyze, ThisNewTargetAndSuperBelongToTheFunctionThatBindsThemAndTheArrowsBetween) {
  Analyzed a(Parse("function f() { return () => () => this; } function g() { return 1; }"));
  EXPECT_NE(a.flags_of_function(1) & GLECMA_SF_THIS, 0u);
  EXPECT_NE(a.flags_of_function(2) & GLECMA_SF_THIS, 0u);
  EXPECT_NE(a.flags_of_function(3) & GLECMA_SF_THIS, 0u);
  EXPECT_EQ(a.flags_of_function(4) & GLECMA_SF_THIS, 0u);
  EXPECT_EQ(a.flags_of_function(0) & GLECMA_SF_THIS, 0u);
  Analyzed n(Parse("function f() { return () => new.target; }"));
  EXPECT_NE(n.flags_of_function(1) & GLECMA_SF_NEW_TARGET, 0u);
  Analyzed s(Parse("var o = { m() { return super.x; } };"));
  EXPECT_NE(s.flags_of_function(1) & GLECMA_SF_SUPER, 0u);
  EXPECT_EQ(s.flags_of_function(1) & GLECMA_SF_SUPER_CALL, 0u);
}

TEST(Analyze, AFunctionDeclaredInABlockIsLexicalThereAndAnnexBGivesItAVar) {
  Analyzed a(Parse("function f() { { function h() {} } return h; }"));
  const GLECMA_Decl * d = nullptr;
  for (uint32_t i = 0; i < a.analysis->decl_count; i++) {
    if (name_of(a.analysis, a.analysis->decls[i].symbol) == "h" && (a.analysis->decls[i].flags & GLECMA_DF_BLOCK_FUNCTION)) {
      d = &a.analysis->decls[i];
    }
  }
  ASSERT_NE(d, nullptr);
  EXPECT_NE(d->flags & GLECMA_DF_ANNEX_B, 0u);
  bool var = false;
  for (uint32_t i = 0; i < a.analysis->decl_count; i++) {
    var = var || ((a.analysis->decls[i].flags & GLECMA_DF_ANNEX_B_VAR) != 0 && name_of(a.analysis, a.analysis->decls[i].symbol) == "h");
  }
  EXPECT_TRUE(var);
}

// Annex B.3.2 is of FunctionDeclaration: a generator or an async function declared in a block is of the block alone.
TEST(Analyze, AnnexBIsOfPlainFunctionsOnly) {
  for (const char * h : {"function* h() {}", "async function h() {}", "async function* h() {}"}) {
    Analyzed a(Parse(std::string("function f() { { ") + h + " } switch (0) { default: " + h + " } }"));
    uint32_t seen = 0;
    for (uint32_t i = 0; i < a.analysis->decl_count; i++) {
      if (name_of(a.analysis, a.analysis->decls[i].symbol) == "h") {
        seen++;
        EXPECT_NE(a.analysis->decls[i].flags & GLECMA_DF_BLOCK_FUNCTION, 0u) << h;
        EXPECT_EQ(a.analysis->decls[i].flags & (GLECMA_DF_ANNEX_B | GLECMA_DF_ANNEX_B_VAR), 0u) << h;
      }
    }
    EXPECT_EQ(seen, 2u) << h;
  }
}

TEST(Analyze, AnnexBIsRefusedWhereAVarWouldBeAnEarlyError) {
  Analyzed a(Parse("function f() { let h; { function h() {} } } function g(h) { { function h() {} } }"));
  for (uint32_t i = 0; i < a.analysis->decl_count; i++) {
    if (name_of(a.analysis, a.analysis->decls[i].symbol) == "h") {
      EXPECT_EQ(a.analysis->decls[i].flags & (GLECMA_DF_ANNEX_B | GLECMA_DF_ANNEX_B_VAR), 0u);
    }
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
