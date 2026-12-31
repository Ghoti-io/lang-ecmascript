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

// The code unit: its encoding, its verifier rule by rule, the liveness table,
// the dump and the serialized form.

#include "../unit_assembler.h"
#include "unit/identity.h"

#include <functional>
#include <filesystem>
#include <fstream>
#include <set>

using glecma_test::Asm;
using glecma_test::dump_of;

namespace {

// The smallest unit that verifies.
void minimal(Asm & a) {
  a.emit(GLECMA_OP_Entry);
  a.emit(GLECMA_OP_LoadUndefined, {0});
  a.emit(GLECMA_OP_Return, {0});
}

// A nested unit for the sample: an arrow that returns its parameter.
GLECMA_Unit * child_of(Asm & a) {
  a.u->kind = GLECMA_FNKIND_ARROW;
  a.u->ordinal = 1;
  a.u->source_start = 10;
  a.u->source_end = 20;
  a.u->param_count = 1;
  a.u->formal_length = 1;
  a.emit(GLECMA_OP_Entry);
  a.emit(GLECMA_OP_Return, {0});
  EXPECT_EQ(a.seal(), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
  return a.u;
}

// A unit that uses every table: a counted loop, a protected call with a
// handler, a switch, a closure of a nested unit and of an uncompiled function,
// a scope, a template site and a restart description.
void sample(Asm & a) {
  Asm child(4);
  GLECMA_Unit * nested = child_of(child);
  a.raw(7);
  a.u->param_count = 1;
  a.u->formal_length = 1;
  uint32_t n_x = a.name("x");
  uint32_t k_text = a.string("hello\n");
  uint32_t k_child = a.unit(nested);

  uint32_t k_later;
  GLECMA_Constant * later = a.constant(GLECMA_CONSTANT_UNCOMPILED, &k_later);
  later->u.uncompiled.start = 100;
  later->u.uncompiled.end = 140;
  later->u.uncompiled.kind = GLECMA_FNKIND_METHOD;
  later->u.uncompiled.flags = GLECMA_CONTEXT_STRICT | GLECMA_CONTEXT_NEW_TARGET | GLECMA_CONTEXT_SUPER_PROPERTY;
  later->u.uncompiled.private_names = static_cast<uint32_t *>(glecma_unit_alloc(a.u, 1, sizeof(uint32_t)));
  later->u.uncompiled.private_names[0] = n_x;
  later->u.uncompiled.private_name_count = 1;
  later->u.uncompiled.summary = GLECMA_SUMMARY_EVAL;
  later->u.uncompiled.ordinal = 2;
  later->u.uncompiled.level = 0;
  later->u.uncompiled.formal_length = 2;
  later->u.uncompiled.free = static_cast<GLECMA_FreeBinding *>(glecma_unit_alloc(a.u, 2, sizeof(GLECMA_FreeBinding)));
  later->u.uncompiled.free[0] = GLECMA_FreeBinding{n_x, 1, 3, GLECMA_FREE_ENVIRONMENT, GLECMA_BKIND_LET, 1, 0};
  later->u.uncompiled.free[1] = GLECMA_FreeBinding{n_x, 0, 0, GLECMA_FREE_GLOBAL, GLECMA_BKIND_CONST, 0, 0};
  later->u.uncompiled.free_count = 2;

  GLECMA_TemplateSite * site = glecma_unit_add_site(a.u);
  site->count = 1;
  site->raw = static_cast<GLECMA_UString *>(glecma_unit_alloc(a.u, 1, sizeof(GLECMA_UString)));
  site->cooked = static_cast<GLECMA_UString *>(glecma_unit_alloc(a.u, 1, sizeof(GLECMA_UString)));
  site->cooked_present = static_cast<uint8_t *>(glecma_unit_alloc(a.u, 1, 1));
  std::vector<uint16_t> t = glecma_test::u16("t");
  ASSERT_EQ(glecma_unit_string(a.u, &site->raw[0], t.data(), t.size()), GLECMA_OK);

  int loop = a.label(), done = a.label(), tried = a.label(), tried_end = a.label(), handler = a.label(),
      one = a.label(), join = a.label();
  a.emit(GLECMA_OP_Entry);
  uint32_t scope_start = a.u->code_size;
  a.emit(GLECMA_OP_LoadInt, {1, 0});
  a.bind(loop);
  uint32_t fb_less = a.site(GLECMA_SITE_COMPARISON);
  a.emit(GLECMA_OP_LessThanImm, {2, 1, 10, fb_less});
  uint32_t fb_branch = a.site(GLECMA_SITE_BRANCH);
  a.emit(GLECMA_OP_JumpIfFalse, {2, fb_branch, done});
  uint32_t fb_add = a.site(GLECMA_SITE_ARITHMETIC);
  a.emit(GLECMA_OP_Add, {1, 1, 0, fb_add});
  a.emit(GLECMA_OP_JumpLoop, {loop});
  a.bind(done);
  a.emit(GLECMA_OP_Debugger);
  a.emit(GLECMA_OP_LoadConst, {3, k_text});
  a.bind(tried);
  uint32_t fb_call = a.site(GLECMA_SITE_CALL);
  a.emit(GLECMA_OP_Call, {4, 3, 1, 1, fb_call});
  a.bind(tried_end);
  a.emit(GLECMA_OP_LoadRaw, {7, 0});
  a.emit(GLECMA_OP_Switch, {7, a.table({one})});
  a.emit(GLECMA_OP_Jump, {join});
  a.bind(one);
  a.emit(GLECMA_OP_Jump, {join});
  a.bind(handler);
  a.emit(GLECMA_OP_Rethrow, {5});
  a.bind(join);
  uint32_t fb_closure = a.site(GLECMA_SITE_LITERAL);
  a.emit(GLECMA_OP_CreateClosure, {6, k_child, fb_closure});
  uint32_t fb_method = a.site(GLECMA_SITE_LITERAL);
  a.emit(GLECMA_OP_CreateClosure, {6, k_later, fb_method});
  a.emit(GLECMA_OP_GetTemplateObject, {6, 0});
  uint32_t scope_end = a.u->code_size;
  a.emit(GLECMA_OP_Return, {4});
  a.handler(GLECMA_HANDLER_FINALLY, tried, tried_end, handler, 5);

  GLECMA_UnitScope * scope = glecma_unit_add_scope(a.u);
  scope->kind = GLECMA_SCOPE_BLOCK;
  scope->parent = GLECMA_NO_INDEX;
  scope->start = scope_start;
  scope->end = scope_end;
  scope->binding_count = 1;
  scope->bindings = static_cast<GLECMA_Binding *>(glecma_unit_alloc(a.u, 1, sizeof(GLECMA_Binding)));
  scope->bindings[0] = {n_x, 1, GLECMA_HOME_SLOT, 1, GLECMA_BKIND_LET};
  a.u->written_params = static_cast<uint32_t *>(glecma_unit_alloc(a.u, 1, sizeof(uint32_t)));
  a.u->written_params[0] = 0;
  a.u->written_param_count = 1;
}

void expect_rule(Asm & a, GLECMA_VerifyRule rule, uint32_t origin = GLECMA_ORIGIN_COMPILER,
    GLECMA_Result result = GLECMA_ERR_CORRUPT) {
  EXPECT_EQ(a.seal(origin), result);
  EXPECT_EQ(a.error.rule, rule) << "got " << glecma_verify_rule_name(a.error.rule) << ", wanted "
                                << glecma_verify_rule_name(rule);
  EXPECT_EQ(a.u->code, nullptr) << "a refused unit stays a draft";
}

std::vector<uint8_t> serialize(const GLECMA_Unit * u, GLECMA_SerialPurpose purpose = GLECMA_SERIAL_CACHE) {
  uint8_t * out = nullptr;
  size_t size = 0;
  EXPECT_EQ(glecma_unit_serialize(u, purpose, nullptr, &out, &size, nullptr), GLECMA_OK);
  std::vector<uint8_t> v(out, out + size);
  glecma_allocator_default()->free_fn(glecma_allocator_default()->ctx, out);
  return v;
}

GLECMA_Result load(const std::vector<uint8_t> & bytes, GLECMA_Unit ** out, GLECMA_VerifyError * error = nullptr,
    GLECMA_Failure * failure = nullptr, GLECMA_UnitOrigin origin = GLECMA_ORIGIN_COMPILER) {
  return glecma_unit_deserialize(bytes.data(), bytes.size(), origin, nullptr, nullptr, out, error, failure);
}

// ---- The catalog and the encoding ------------------------------------------------------------

TEST(Catalog, EveryRowIsReachableByItsNumberAndNoPrefixIsAnInstruction) {
  size_t rows = 0;
  std::set<std::string> names;
  for (uint32_t op = 0; op < 256; op++) {
    const GLECMA_OpInfo * info = glecma_op_info(op);
    if (info == nullptr) {
      continue;
    }
    rows++;
    EXPECT_TRUE(names.insert(info->name).second) << info->name;
    // Only a Break (it is the poll that follows a loop) and a throw (a throw-point poll, no fuel) cost nothing.
    bool free_op = op == GLECMA_OP_Break || op == GLECMA_OP_Throw || op == GLECMA_OP_Rethrow;
    EXPECT_GE(info->cost + (free_op ? 1 : 0), 1) << info->name << " is free";
    // An instruction that can run script states its steps, and one with steps can run script.
    EXPECT_EQ((info->effects & GLECMA_EFFECT_RUN) != 0, info->step_count != 0) << info->name;
    // A site has a slot kind and a feedback operand, and nothing else has either.
    bool fb = false;
    for (uint32_t i = 0; i < info->operand_count; i++) {
      fb = fb || info->operands[i] == GLECMA_OPERAND_FB;
      if (info->operands[i] == GLECMA_OPERAND_RANGE) {
        ASSERT_LT(i + 1, info->operand_count) << info->name;
        EXPECT_EQ(info->operands[i + 1], GLECMA_OPERAND_COUNT) << info->name;
      }
    }
    EXPECT_EQ(fb, info->site != GLECMA_SITE_NONE) << info->name;
    EXPECT_EQ(glecma_site_slot_kind(static_cast<GLECMA_SiteKind>(info->site)) != GLECMA_FEEDBACK_NONE, fb)
        << info->name;
  }
  EXPECT_GT(rows, 150u);
  EXPECT_EQ(glecma_op_info(GLECMA_PREFIX_WIDE), nullptr);
  EXPECT_EQ(glecma_op_info(GLECMA_PREFIX_EXTRA_WIDE), nullptr);
}

TEST(Encoding, AnOperandTakesTheSmallestScaleAndReadsBackSigned) {
  struct Case {
    int64_t destination;
    int64_t imm;
    uint32_t scale;
    uint32_t length;
  } cases[] = {
      {0, 0, 1, 3}, {255, 127, 1, 3}, {255, -128, 1, 3}, {256, 0, 2, 6}, {0, 128, 2, 6}, {0, -129, 2, 6},
      {65535, 32767, 2, 6}, {65536, 0, 4, 10}, {0, 32768, 4, 10}, {0, INT32_MIN, 4, 10},
  };
  for (const Case & c : cases) {
    Asm a(1);
    a.emit(GLECMA_OP_LoadInt, {c.destination, c.imm});
    GLECMA_Instruction in;
    ASSERT_TRUE(glecma_decode(a.u->bytes, a.u->code_size, 0, &in));
    EXPECT_EQ(in.scale, c.scale) << c.destination << " " << c.imm;
    EXPECT_EQ(in.length, c.length);
    EXPECT_EQ(in.operands[0], c.destination);
    EXPECT_EQ(in.operands[1], c.imm);
  }
}

TEST(Encoding, AJumpTakesTwoBytesAndFourUnderAPrefix) {
  Asm a(1);
  int64_t back[1] = {-300};
  ASSERT_EQ(glecma_unit_emit(a.u, GLECMA_OP_Jump, back, 1), GLECMA_OK);
  ASSERT_EQ(glecma_unit_emit(a.u, GLECMA_OP_Jump, back, 2), GLECMA_OK);
  GLECMA_Instruction in;
  ASSERT_TRUE(glecma_decode(a.u->bytes, a.u->code_size, 0, &in));
  EXPECT_EQ(in.length, 3u);
  EXPECT_EQ(in.operands[0], -300);
  ASSERT_TRUE(glecma_decode(a.u->bytes, a.u->code_size, 3, &in));
  EXPECT_EQ(in.length, 6u);
  EXPECT_EQ(in.operands[0], -300);
  EXPECT_FALSE(glecma_decode(a.u->bytes, a.u->code_size - 1, 3, &in)) << "an instruction that straddles the end";
}

// ---- A unit that verifies --------------------------------------------------------------------

TEST(Unit, TheSampleSealsAndItsDumpShowsEveryPart) {
  Asm a;
  sample(a);
  ASSERT_EQ(a.seal(), GLECMA_OK) << glecma_verify_rule_name(a.error.rule) << " at " << a.error.offset;
  EXPECT_EQ(a.u->depth, 2u);
  EXPECT_EQ(glecma_unit_refcount(a.u), 1u);
  std::string text = dump_of(a.u);
  for (const char * part : {"unit u0 script ordinal 0", "unit u1 arrow ordinal 1", "core 1 sets none",
           "flags strict", "privileged 0 visibility none", "identity 000102", "raw 7", "written-params 0",
           "LessThanImm w:r2, r:r1, imm:10, fb:0 (operand)", "JumpIfFalse", "JumpLoop to:@",
           "string \"hello\\u000A\"", "closure:k1 (unit u1)", "closure:k2 (uncompiled)",
           "uncompiled range 100..140 kind method context strict new-target super-property", "private \"x\"",
           "summary eval free \"x\"=env 1:3 kind 2 check \"x\"=global kind 3",
           "ordinal 2 level 0 length 2", "template-sites", "raw \"t\" cooked undefined", "c0 block", "\"x\" slot 1 let tdz",
           "finally @", "polls @0 @", "block-ranges 0 counters 0", "f0 comparison operand", "f1 branch branch"}) {
    EXPECT_NE(text.find(part), std::string::npos) << part << "\n" << text;
  }
}

TEST(Unit, EveryInstructionHasALocationAndTheKindBelongsToItsFirstByte) {
  Asm a;
  a.position(0, 1, 0, GLECMA_LOCATION_STATEMENT);
  minimal(a);
  a.position(1, 2, 4, GLECMA_LOCATION_NONE);
  ASSERT_EQ(a.seal(), GLECMA_OK);
  for (uint32_t at = 0; at < a.u->code_size; at++) {
    const GLECMA_Position * p = glecma_unit_position(a.u, at);
    ASSERT_NE(p, nullptr) << at;
    EXPECT_EQ(p->line, at == 0 ? 1u : 2u);
  }
  EXPECT_EQ(glecma_unit_position(a.u, a.u->code_size), nullptr);
}

TEST(Unit, AUnitCountsItsReferencesAndItsNestedUnitsOutliveTheirMakers) {
  Asm parent;
  GLECMA_Unit * nested;
  {
    Asm child(4);
    nested = child_of(child);
    uint32_t k = parent.unit(nested);
    EXPECT_EQ(glecma_unit_refcount(nested), 2u);
    minimal(parent);
    parent.emit(GLECMA_OP_CreateClosure, {0, k, parent.site(GLECMA_SITE_LITERAL)});
    parent.emit(GLECMA_OP_Return, {0});
  }
  EXPECT_EQ(glecma_unit_refcount(nested), 1u) << "the constant holds it";
  ASSERT_EQ(parent.seal(), GLECMA_OK) << glecma_verify_rule_name(parent.error.rule);
  EXPECT_EQ(glecma_unit_retain(parent.u), parent.u);
  EXPECT_EQ(glecma_unit_refcount(parent.u), 2u);
  glecma_unit_release(parent.u);
  EXPECT_EQ(glecma_unit_refcount(parent.u), 1u);
}

// ---- The verifier, rule by rule --------------------------------------------------------------

TEST(Verifier, RefusesACoreVersionItDoesNotRead) {
  Asm a;
  minimal(a);
  a.u->core_version = GLECMA_CORE_VERSION + 1;
  expect_rule(a, GLECMA_VERIFY_CORE_VERSION, GLECMA_ORIGIN_COMPILER, GLECMA_ERR_UNSUPPORTED);
  EXPECT_STREQ(a.failure.feature, "core");
}

TEST(Verifier, RefusesAnUnknownSetAndAKnownOneAtAHigherVersionByName) {
  {
    Asm a;
    minimal(a);
    ASSERT_EQ(glecma_unit_add_set(a.u, 99, 0), GLECMA_OK);
    expect_rule(a, GLECMA_VERIFY_SET, GLECMA_ORIGIN_COMPILER, GLECMA_ERR_UNSUPPORTED);
    EXPECT_STREQ(a.failure.feature, "an unknown set");
  }
  {
    Asm a;
    minimal(a);
    ASSERT_EQ(glecma_unit_add_set(a.u, GLECMA_SET_COVERAGE, GLECMA_COVERAGE_VERSION + 1), GLECMA_OK);
    expect_rule(a, GLECMA_VERIFY_SET, GLECMA_ORIGIN_COMPILER, GLECMA_ERR_UNSUPPORTED);
    EXPECT_STREQ(a.failure.feature, "coverage");
  }
  {
    Asm a;
    minimal(a);
    ASSERT_EQ(glecma_unit_add_set(a.u, GLECMA_SET_DISPOSAL, 0), GLECMA_OK);
    ASSERT_EQ(glecma_unit_add_set(a.u, GLECMA_SET_COVERAGE, 0), GLECMA_OK);
    expect_rule(a, GLECMA_VERIFY_SET);
  }
  {
    Asm a;
    minimal(a);
    ASSERT_EQ(glecma_unit_add_set(a.u, GLECMA_SET_COVERAGE, 0), GLECMA_OK);
    ASSERT_EQ(glecma_unit_add_set(a.u, GLECMA_SET_DISPOSAL, 0), GLECMA_OK);
    EXPECT_EQ(a.seal(), GLECMA_OK) << "a reserved set at its version, empty, is read";
    EXPECT_NE(dump_of(a.u).find("sets coverage@0 disposal@0"), std::string::npos);
  }
}

TEST(Verifier, RefusesAModuleRecordThatPointsNowhere) {
  // A module unit with one export of one of its module scope's bindings, then one fault each.
  auto record = [](Asm & a) {
    minimal(a);
    a.u->kind = GLECMA_UNITKIND_MODULE;
    a.u->flags |= GLECMA_UNIT_STRICT | GLECMA_UNIT_MODULE_CODE;
    const uint16_t x[] = {'x'};
    const uint32_t name = a.u->name_count;
    GLECMA_UString * s = glecma_unit_add_name(a.u);
    ASSERT_NE(s, nullptr);
    ASSERT_EQ(glecma_unit_string(a.u, s, x, 1), GLECMA_OK);
    GLECMA_ModuleRequest * r = glecma_unit_add_module_request(a.u);
    ASSERT_NE(r, nullptr);
    *r = {name, 0, 0};
    GLECMA_ModuleEntry * e = glecma_unit_add_module_entry(a.u);
    ASSERT_NE(e, nullptr);
    *e = {GLECMA_MODULE_IMPORT, 0, name, name};
  };
  std::function<void(GLECMA_Unit *)> breaks[] = {
      [](GLECMA_Unit *) {}, // the local name of an import is no binding of a module scope
      [](GLECMA_Unit * u) { u->module_entries[0].kind = GLECMA_MODULE_ENTRY_COUNT; },
      [](GLECMA_Unit * u) { u->module_entries[0].request = 1; },
      [](GLECMA_Unit * u) { u->module_entries[0].name = GLECMA_NO_INDEX; },
      [](GLECMA_Unit * u) { u->module_requests[0].specifier = u->name_count; },
      [](GLECMA_Unit * u) { u->module_requests[0].attribute_count = 1; },
      [](GLECMA_Unit * u) { u->kind = GLECMA_UNITKIND_SCRIPT; u->flags &= ~GLECMA_UNIT_MODULE_CODE; },
  };
  for (auto & spoil : breaks) {
    Asm a;
    record(a);
    spoil(a.u);
    expect_rule(a, GLECMA_VERIFY_MODULE);
  }
  // The same record with the entry made an indirect export, which names no binding, is accepted.
  Asm a;
  record(a);
  a.u->module_entries[0].kind = GLECMA_MODULE_EXPORT_INDIRECT;
  EXPECT_EQ(a.seal(), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
}

TEST(Verifier, RefusesAFeatureTheBuildLacks) {
  Asm a;
  minimal(a);
  ASSERT_EQ(glecma_feature_set_add(&a.u->features, "no-such-feature"), GLECMA_OK);
  expect_rule(a, GLECMA_VERIFY_FEATURE, GLECMA_ORIGIN_COMPILER, GLECMA_ERR_UNSUPPORTED);
  EXPECT_STREQ(a.failure.feature, "no-such-feature");
}

TEST(Verifier, RefusesHeaderFieldsOutOfRange) {
  std::function<void(GLECMA_Unit *)> breaks[] = {
      [](GLECMA_Unit * u) { u->kind = 0; },
      [](GLECMA_Unit * u) { u->kind = 14; },
      [](GLECMA_Unit * u) { u->flags |= GLECMA_UNIT_FLAGS_MASK + 1; },
      [](GLECMA_Unit * u) { u->flags |= GLECMA_UNIT_GENERATOR; },
      [](GLECMA_Unit * u) { u->kind = GLECMA_FNKIND_ASYNC_ARROW; },
      [](GLECMA_Unit * u) { u->visibility = GLECMA_VISIBILITY_PUBLIC_BUILTIN; },
      [](GLECMA_Unit * u) { u->source_start = u->source_end + 1; },
  };
  for (auto & spoil : breaks) {
    Asm a;
    minimal(a);
    spoil(a.u);
    expect_rule(a, GLECMA_VERIFY_HEADER);
  }
}

TEST(Verifier, RefusesAFeedbackSlotOfNoSiteKindEvenIfNoInstructionNamesIt) {
  const uint8_t kinds[] = {GLECMA_SITE_NONE, GLECMA_SITE_KIND_COUNT, 255};
  for (const uint8_t kind : kinds) {
    SCOPED_TRACE(static_cast<int>(kind));
    Asm a;
    minimal(a);
    ASSERT_EQ(glecma_unit_add_feedback(a.u, GLECMA_SITE_NONE), GLECMA_OK);
    a.u->feedback[0] = kind;
    expect_rule(a, GLECMA_VERIFY_FEEDBACK);
  }
}

TEST(Verifier, RefusesSlotsThatDoNotFitTheFrame) {
  {
    Asm a(2);
    minimal(a);
    a.u->param_count = 3;
    expect_rule(a, GLECMA_VERIFY_SLOTS);
  }
  {
    Asm a(2);
    minimal(a);
    a.u->formal_length = 1;
    expect_rule(a, GLECMA_VERIFY_SLOTS);
  }
  {
    Asm a(2);
    minimal(a);
    a.u->param_count = 1;
    a.raw(0);
    expect_rule(a, GLECMA_VERIFY_SLOTS);
  }
}

TEST(Verifier, RefusesARestartDescriptionThatNamesNoParameter) {
  Asm a;
  minimal(a);
  a.u->written_params = static_cast<uint32_t *>(glecma_unit_alloc(a.u, 1, sizeof(uint32_t)));
  a.u->written_param_count = 1;
  expect_rule(a, GLECMA_VERIFY_RESTART);
  // One parameter named twice.
  Asm twice;
  minimal(twice);
  twice.u->param_count = 1;
  twice.u->written_params = static_cast<uint32_t *>(glecma_unit_alloc(twice.u, 2, sizeof(uint32_t)));
  twice.u->written_param_count = 2;
  expect_rule(twice, GLECMA_VERIFY_RESTART);
}

TEST(Verifier, RefusesBytesThatAreNoInstructionAndOneThatStraddlesTheEnd) {
  {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    a.bytes({0});
    expect_rule(a, GLECMA_VERIFY_DECODE);
  }
  {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    a.bytes({GLECMA_OP_Mov, 0});
    expect_rule(a, GLECMA_VERIFY_DECODE);
  }
  {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    a.bytes({GLECMA_PREFIX_WIDE, GLECMA_PREFIX_WIDE, GLECMA_OP_Debugger});
    expect_rule(a, GLECMA_VERIFY_DECODE);
  }
}

TEST(Verifier, RefusesTheBreakInstruction) {
  Asm a;
  a.emit(GLECMA_OP_Entry);
  a.emit(GLECMA_OP_Break);
  a.emit(GLECMA_OP_Return, {0});
  expect_rule(a, GLECMA_VERIFY_BREAK);
}

TEST(Verifier, RefusesASlotOperandOfTheWrongKindOrPastTheFrame) {
  std::function<void(Asm &)> breaks[] = {
      [](Asm & a) { a.emit(GLECMA_OP_Mov, {0, 8}); },
      [](Asm & a) { a.emit(GLECMA_OP_Mov, {8, 0}); },
      [](Asm & a) { a.emit(GLECMA_OP_Mov, {0, 7}); },
      [](Asm & a) { a.emit(GLECMA_OP_LoadRaw, {0, 1}); },
      [](Asm & a) { a.emit(GLECMA_OP_IntrinsicThrow, {0, 0, 9}); },
      [](Asm & a) { a.emit(GLECMA_OP_Call, {0, 0, 6, 2, a.site(GLECMA_SITE_CALL)}); },
  };
  int n = 0;
  for (auto & spoil : breaks) {
    Asm a;
    a.raw(7);
    a.emit(GLECMA_OP_Entry);
    bool privileged = n == 4;
    if (privileged) {
      a.u->privileged = 1;
      a.u->visibility = GLECMA_VISIBILITY_PRIVATE_HELPER;
      ASSERT_EQ(glecma_unit_add_set(a.u, GLECMA_SET_PRIVILEGED, GLECMA_PRIVILEGED_VERSION), GLECMA_OK);
    }
    spoil(a);
    a.emit(GLECMA_OP_Return, {0});
    SCOPED_TRACE(n++);
    expect_rule(a, GLECMA_VERIFY_SLOT_OPERAND, privileged ? GLECMA_ORIGIN_IMAGE : GLECMA_ORIGIN_COMPILER);
  }
}

TEST(Verifier, RefusesAConstantOfTheWrongTypeOrPastThePool) {
  {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_LoadConst, {0, 0});
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_CONSTANT_OPERAND);
  }
  {
    Asm a;
    uint32_t k = a.number(0);
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_CreateClosure, {0, k, a.site(GLECMA_SITE_LITERAL)});
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_CONSTANT_OPERAND);
  }
  {
    Asm a; // A constant of the pool, and not a string.
    uint32_t k = a.number(0);
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_RegExpLiteral, {0, k, k, a.site(GLECMA_SITE_LITERAL)});
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_CONSTANT_OPERAND);
  }
}

TEST(Verifier, RefusesAnIndexPastItsTable) {
  std::function<void(Asm &)> breaks[] = {
      [](Asm & a) { a.emit(GLECMA_OP_CheckTdz, {0, 0}); },
      [](Asm & a) { a.emit(GLECMA_OP_PushScope, {0}); },
      [](Asm & a) { a.emit(GLECMA_OP_GetTemplateObject, {0, 0}); },
  };
  for (auto & spoil : breaks) {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    spoil(a);
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_TABLE_OPERAND);
  }
}

TEST(Verifier, RefusesASmallOperandOutsideItsList) {
  std::function<void(Asm &)> breaks[] = {
      [](Asm & a) { a.emit(GLECMA_OP_NewArray, {0, -1, a.site(GLECMA_SITE_LITERAL)}); },
      [](Asm & a) { a.emit(GLECMA_OP_IteratorClose, {0, 2}); },
      [](Asm & a) { a.emit(GLECMA_OP_DefineMethod, {0, 0, 0, 8}); },
      [](Asm & a) {
        a.emit(GLECMA_OP_ThrowError, {200, 0});
      },
  };
  for (auto & spoil : breaks) {
    Asm a;
    a.name("n");
    a.emit(GLECMA_OP_Entry);
    spoil(a);
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_SMALL_OPERAND);
  }
}

TEST(Verifier, RefusesAFeedbackSlotOfAnotherSiteKindOrPastTheCount) {
  {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_Add, {0, 0, 0, a.site(GLECMA_SITE_COMPARISON)});
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_FEEDBACK);
  }
  {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_Add, {0, 0, 0, 0});
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_FEEDBACK);
  }
}

TEST(Verifier, RefusesAJumpOrSwitchTargetThatStartsNoInstruction) {
  {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_Jump, {a.label()});
    a.finish();
    // A displacement into the middle of the jump itself.
    a.u->bytes[2] = 1;
    a.u->bytes[3] = 0;
    expect_rule(a, GLECMA_VERIFY_JUMP_TARGET);
  }
  {
    Asm a;
    a.raw(7);
    int end = a.label();
    a.emit(GLECMA_OP_Entry);
    uint32_t k = a.table({end});
    a.emit(GLECMA_OP_Switch, {7, k});
    a.bind(end);
    a.emit(GLECMA_OP_Return, {0});
    a.finish();
    a.u->constants[k].u.table.targets[0] = 0; // Behind the switch.
    expect_rule(a, GLECMA_VERIFY_JUMP_TARGET);
  }
}

TEST(Verifier, RefusesABackwardJumpThatDoesNotPollAndAPollingJumpThatGoesForward) {
  {
    Asm a;
    int top = a.label();
    a.emit(GLECMA_OP_Entry);
    a.bind(top);
    a.emit(GLECMA_OP_Debugger);
    a.emit(GLECMA_OP_Jump, {top});
    expect_rule(a, GLECMA_VERIFY_BACKWARD_JUMP);
  }
  {
    Asm a;
    int end = a.label();
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_JumpLoop, {end});
    a.bind(end);
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_BACKWARD_JUMP);
  }
}

TEST(Verifier, RefusesControlThatFallsOffTheEnd) {
  Asm a;
  a.emit(GLECMA_OP_Entry);
  a.emit(GLECMA_OP_LoadUndefined, {0});
  expect_rule(a, GLECMA_VERIFY_FALL_OFF);
}

TEST(Verifier, RefusesAUnitWithoutOneEntryAtItsStart) {
  {
    Asm a;
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_ENTRY);
  }
  {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_ENTRY);
  }
  {
    Asm a;
    expect_rule(a, GLECMA_VERIFY_ENTRY);
  }
}

TEST(Verifier, ThePollTableIsExactlyTheEntryAndThePollingJumps) {
  {
    Asm a; // An entry planted at an instruction that does not poll.
    minimal(a);
    *glecma_unit_add_poll(a.u) = 1;
    expect_rule(a, GLECMA_VERIFY_POLL_TABLE);
  }
  {
    Asm a; // The entry poll left out.
    a.auto_polls = false;
    minimal(a);
    expect_rule(a, GLECMA_VERIFY_POLL_TABLE);
  }
  {
    Asm a; // A back edge left out.
    int top = a.label();
    a.emit(GLECMA_OP_Entry);
    a.auto_polls = false;
    a.bind(top);
    a.emit(GLECMA_OP_JumpLoop, {top});
    *glecma_unit_add_poll(a.u) = 0;
    expect_rule(a, GLECMA_VERIFY_POLL_TABLE);
  }
}

// Two loops that cross, and a jump into the middle of one.
TEST(Verifier, RefusesLoopsThatCrossOrAreEnteredBesideTheirHeader) {
  {
    Asm a;
    int first = a.label(), second = a.label(), out = a.label();
    a.emit(GLECMA_OP_Entry);
    a.bind(first);
    a.emit(GLECMA_OP_Debugger);
    a.bind(second);
    a.emit(GLECMA_OP_JumpIfTrue, {0, a.site(GLECMA_SITE_BRANCH), out});
    a.emit(GLECMA_OP_JumpLoop, {first});
    a.emit(GLECMA_OP_JumpLoop, {second});
    a.bind(out);
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_LOOPS);
  }
  {
    Asm a;
    int top = a.label(), middle = a.label();
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_JumpIfTrue, {0, a.site(GLECMA_SITE_BRANCH), middle});
    a.bind(top);
    a.emit(GLECMA_OP_Debugger);
    a.bind(middle);
    a.emit(GLECMA_OP_JumpLoop, {top});
    expect_rule(a, GLECMA_VERIFY_LOOPS);
  }
}

// A protected call and its handler.
void protected_call(Asm & a, uint32_t kind, uint8_t flags) {
  int from = a.label(), to = a.label(), target = a.label(), end = a.label();
  a.emit(GLECMA_OP_Entry);
  a.bind(from);
  a.emit(GLECMA_OP_Call, {1, 0, 2, 0, a.site(GLECMA_SITE_CALL)});
  a.bind(to);
  a.emit(GLECMA_OP_Jump, {end});
  a.bind(target);
  a.emit(GLECMA_OP_Rethrow, {3});
  a.bind(end);
  a.emit(GLECMA_OP_Return, {1});
  a.handler(kind, from, to, target, 3);
  a.finish();
  a.u->handlers[0].flags = flags;
}

TEST(Verifier, RefusesAHandlerTableThatIsNotWellFormed) {
  std::function<void(GLECMA_Handler *)> breaks[] = {
      [](GLECMA_Handler * h) { h->start = h->end; },
      [](GLECMA_Handler * h) { h->start += 1; },
      [](GLECMA_Handler * h) { h->target = h->start; },
      [](GLECMA_Handler * h) { h->slot = 8; },
      [](GLECMA_Handler * h) { h->kind = 0; },
  };
  for (auto & spoil : breaks) {
    Asm a;
    protected_call(a, GLECMA_HANDLER_CATCH, 0);
    spoil(&a.u->handlers[0]);
    expect_rule(a, GLECMA_VERIFY_HANDLERS);
  }
  {
    Asm a;
    protected_call(a, GLECMA_HANDLER_CATCH, 0);
    ASSERT_EQ(a.seal(), GLECMA_OK) << "the control: the unspoiled table";
  }
  {
    // Two ranges that cross.
    Asm a;
    protected_call(a, GLECMA_HANDLER_CATCH, 0);
    GLECMA_Handler first = a.u->handlers[0];
    GLECMA_Handler * second = glecma_unit_add_handler(a.u);
    *second = first;
    second->start = first.end;
    second->end = first.target;
    a.u->handlers[0].start = 0;
    a.u->handlers[0].end = first.target;
    second->start = first.start;
    second->end = first.target + 2;
    second->target = first.target + 2;
    expect_rule(a, GLECMA_VERIFY_HANDLERS);
  }
}

TEST(Verifier, RefusesTheReservedDisposalHandlerAndAFlagBit) {
  {
    Asm a;
    protected_call(a, GLECMA_HANDLER_DISPOSAL, 0);
    expect_rule(a, GLECMA_VERIFY_HANDLER_RESERVED);
  }
  {
    Asm a;
    protected_call(a, GLECMA_HANDLER_CATCH, GLECMA_HANDLER_ASYNC_HINT);
    expect_rule(a, GLECMA_VERIFY_HANDLER_RESERVED);
  }
}

GLECMA_UnitScope * one_scope(Asm & a, uint32_t kind) {
  minimal(a);
  a.name("v");
  GLECMA_UnitScope * s = glecma_unit_add_scope(a.u);
  s->kind = kind;
  s->parent = GLECMA_NO_INDEX;
  s->end = a.u->code_size;
  s->binding_count = 1;
  s->bindings = static_cast<GLECMA_Binding *>(glecma_unit_alloc(a.u, 1, sizeof(GLECMA_Binding)));
  s->bindings[0] = {0, 0, GLECMA_HOME_ENVIRONMENT, 0, GLECMA_BKIND_VAR};
  return s;
}

TEST(Verifier, RefusesAScopeTableThatDoesNotNestOrNamesWhatIsNotThere) {
  std::function<void(GLECMA_UnitScope *)> breaks[] = {
      [](GLECMA_UnitScope * s) { s->kind = 0; },
      [](GLECMA_UnitScope * s) { s->parent = 0; },
      [](GLECMA_UnitScope * s) { s->end += 1; },
      [](GLECMA_UnitScope * s) { s->bindings[0].name = 1; },
      [](GLECMA_UnitScope * s) { s->bindings[0].index = 1; },
      [](GLECMA_UnitScope * s) { s->bindings[0].tdz = 2; },
      [](GLECMA_UnitScope * s) { s->bindings[0].kind = GLECMA_BKIND_COUNT; },
      [](GLECMA_UnitScope * s) {
        s->bindings[0].home = GLECMA_HOME_SLOT;
        s->bindings[0].index = 8;
      },
  };
  for (auto & spoil : breaks) {
    Asm a;
    spoil(one_scope(a, GLECMA_SCOPE_BLOCK));
    expect_rule(a, GLECMA_VERIFY_SCOPES);
  }
  Asm a;
  one_scope(a, GLECMA_SCOPE_BLOCK);
  EXPECT_EQ(a.seal(), GLECMA_OK);
}

TEST(Verifier, RefusesTheReservedDisposableScope) {
  Asm a;
  one_scope(a, GLECMA_SCOPE_DISPOSABLE);
  expect_rule(a, GLECMA_VERIFY_SCOPE_RESERVED);
}

TEST(Verifier, RefusesAPositionTableThatDoesNotCoverTheCodeInOrder) {
  {
    Asm a;
    a.auto_position = false;
    minimal(a);
    expect_rule(a, GLECMA_VERIFY_POSITIONS);
  }
  {
    Asm a; // The first instruction uncovered.
    minimal(a);
    a.position(1, 1, 0);
    expect_rule(a, GLECMA_VERIFY_POSITIONS);
  }
  {
    Asm a;
    a.position(0, 1, 0);
    a.position(0, 1, 1);
    minimal(a);
    expect_rule(a, GLECMA_VERIFY_POSITIONS);
  }
  {
    Asm a; // Lines count from one.
    a.position(0, 0, 0);
    minimal(a);
    expect_rule(a, GLECMA_VERIFY_POSITIONS);
  }
  {
    Asm a; // Inside an instruction.
    a.position(0, 1, 0);
    minimal(a);
    a.position(2, 1, 1);
    expect_rule(a, GLECMA_VERIFY_POSITIONS);
  }
}

TEST(Verifier, ABreakableKindBelongsToItsInstructionAndADebuggerKindToDebugger) {
  for (uint32_t kind : {GLECMA_LOCATION_CALL, GLECMA_LOCATION_RETURN, GLECMA_LOCATION_RESUMPTION,
           GLECMA_LOCATION_DEBUGGER}) {
    Asm a;
    a.position(0, 1, 0, kind);
    minimal(a);
    expect_rule(a, GLECMA_VERIFY_BREAKABLE);
  }
  {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    uint32_t debugger = a.emit(GLECMA_OP_Debugger);
    uint32_t ret = a.emit(GLECMA_OP_Return, {0});
    a.position(0, 1, 0, GLECMA_LOCATION_STATEMENT);
    a.position(debugger, 1, 1, GLECMA_LOCATION_DEBUGGER);
    a.position(ret, 1, 2, GLECMA_LOCATION_RETURN);
    ASSERT_EQ(a.seal(), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
    EXPECT_NE(dump_of(a.u).find("debugger-statement"), std::string::npos);
  }
}

TEST(Verifier, BlockRangesNeedTheCoverageSetAndNameInstructionBoundaries) {
  auto block = [](Asm & a) {
    minimal(a);
    a.u->counter_count = 1;
    GLECMA_BlockRange * b = glecma_unit_add_block_range(a.u);
    b->end = 10;
    return b;
  };
  {
    Asm a;
    block(a);
    expect_rule(a, GLECMA_VERIFY_BLOCK_RANGES);
  }
  {
    Asm a;
    block(a)->offset = 2;
    ASSERT_EQ(glecma_unit_add_set(a.u, GLECMA_SET_COVERAGE, 0), GLECMA_OK);
    expect_rule(a, GLECMA_VERIFY_BLOCK_RANGES);
  }
  {
    Asm a;
    block(a)->counter = 1;
    ASSERT_EQ(glecma_unit_add_set(a.u, GLECMA_SET_COVERAGE, 0), GLECMA_OK);
    expect_rule(a, GLECMA_VERIFY_BLOCK_RANGES);
  }
  {
    Asm a;
    block(a);
    ASSERT_EQ(glecma_unit_add_set(a.u, GLECMA_SET_COVERAGE, 0), GLECMA_OK);
    EXPECT_EQ(a.seal(), GLECMA_OK);
    EXPECT_NE(dump_of(a.u).find("block-ranges 1 counters 1\n  @0 0..10 counter 0"), std::string::npos);
  }
}

TEST(Verifier, RefusesATailCallInsideAProtectedRangeOrInSloppyCode) {
  auto tail = [](Asm & a, bool guarded) {
    int from = a.label(), to = a.label(), target = a.label();
    a.emit(GLECMA_OP_Entry);
    a.bind(from);
    a.emit(GLECMA_OP_TailCall, {0, 1, 0, a.site(GLECMA_SITE_CALL)});
    a.bind(to);
    a.bind(target);
    a.emit(GLECMA_OP_Return, {0});
    if (guarded) {
      a.handler(GLECMA_HANDLER_CATCH, from, to, target, 2);
    }
  };
  {
    Asm a;
    tail(a, false);
    EXPECT_EQ(a.seal(), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
  }
  {
    Asm a;
    tail(a, true);
    expect_rule(a, GLECMA_VERIFY_TAIL_CALL);
  }
  {
    Asm a;
    a.u->flags = 0;
    tail(a, false);
    expect_rule(a, GLECMA_VERIFY_TAIL_CALL);
  }
}

TEST(Verifier, RefusesASuspensionInAUnitWhoseKindDoesNotAllowIt) {
  std::function<void(Asm &)> breaks[] = {
      [](Asm & a) { a.emit(GLECMA_OP_InitialYield); },
      [](Asm & a) { a.emit(GLECMA_OP_Yield, {0, 2, 1}); },
      [](Asm & a) { a.emit(GLECMA_OP_Await, {0, 2, 1}); },
      [](Asm & a) { a.emit(GLECMA_OP_ImportMeta, {0}); },
  };
  for (auto & spoil : breaks) {
    Asm a;
    a.emit(GLECMA_OP_Entry);
    spoil(a);
    a.emit(GLECMA_OP_Return, {0});
    expect_rule(a, GLECMA_VERIFY_SUSPENSION);
  }
}

TEST(Verifier, RefusesAConstantThatIsNotCanonical) {
  {
    Asm a;
    minimal(a);
    uint32_t i;
    GLECMA_Constant * k = a.constant(GLECMA_CONSTANT_BIGINT, &i);
    k->u.bigint.negative = 1; // Negative zero.
    expect_rule(a, GLECMA_VERIFY_CONSTANTS);
  }
  {
    Asm a;
    minimal(a);
    uint32_t i;
    GLECMA_Constant * k = a.constant(GLECMA_CONSTANT_BIGINT, &i);
    k->u.bigint.words = static_cast<uint32_t *>(glecma_unit_alloc(a.u, 1, sizeof(uint32_t)));
    k->u.bigint.count = 1; // A high word of zero.
    expect_rule(a, GLECMA_VERIFY_CONSTANTS);
  }
}

TEST(Verifier, RefusesAnUncompiledFunctionThatDoesNotFitItsUnit) {
  std::function<void(GLECMA_Uncompiled *)> breaks[] = {
      // What the function suspends must be what its kind says.
      [](GLECMA_Uncompiled * f) { f->suspends = GLECMA_UNIT_GENERATOR; },
      [](GLECMA_Uncompiled * f) { f->kind = GLECMA_FNKIND_GENERATOR; },
      [](GLECMA_Uncompiled * f) { f->kind = GLECMA_FNKIND_METHOD; f->suspends = 0x80000000u; },
      [](GLECMA_Uncompiled * f) { f->end = 2000; },
      [](GLECMA_Uncompiled * f) { f->start = f->end + 1; },
      [](GLECMA_Uncompiled * f) { f->kind = 0; },
      [](GLECMA_Uncompiled * f) { f->flags = GLECMA_CONTEXT_SUPER_CALL; },
      [](GLECMA_Uncompiled * f) {
        f->kind = GLECMA_FNKIND_ARROW;
        f->flags = GLECMA_FNCTX_DECLARATION;
      },
      [](GLECMA_Uncompiled * f) { f->summary = GLECMA_SUMMARY_MASK + 1; },
      [](GLECMA_Uncompiled * f) { f->ordinal = 0; },
      [](GLECMA_Uncompiled * f) { f->compiler_cap = GLECMA_CAP_COUNT; },
      [](GLECMA_Uncompiled * f) {
        f->free_count = 1;
        f->free = nullptr;
      },
  };
  for (auto & spoil : breaks) {
    Asm a;
    minimal(a);
    uint32_t i;
    GLECMA_Constant * k = a.constant(GLECMA_CONSTANT_UNCOMPILED, &i);
    k->u.uncompiled.kind = GLECMA_FNKIND_FUNCTION;
    k->u.uncompiled.end = 10;
    k->u.uncompiled.ordinal = 1;
    spoil(&k->u.uncompiled);
    expect_rule(a, GLECMA_VERIFY_UNCOMPILED);
  }
}

TEST(Verifier, RefusesANestedUnitThatIsNotPartOfItsSource) {
  std::function<void(GLECMA_Unit *)> breaks[] = {
      [](GLECMA_Unit * c) { c->identity[0] ^= 1; },
      [](GLECMA_Unit * c) { c->ordinal = 0; },
      [](GLECMA_Unit * c) { c->source_end = 2000; },
  };
  for (auto & spoil : breaks) {
    Asm child(4);
    GLECMA_Unit * nested = child_of(child);
    spoil(nested);
    Asm a;
    a.unit(nested);
    minimal(a);
    expect_rule(a, GLECMA_VERIFY_NESTED);
  }
}

TEST(Verifier, RefusesATextRangeThatDoesNotEncloseItsFunction) {
  // A nested function over 10..20 whose source text is wider (a class's constructor): the text holds the function.
  struct Case {
    uint64_t start, end;
    bool ok;
  };
  const Case cases[] = {{5, 30, true}, {10, 20, true}, {11, 30, false}, {5, 19, false}, {5, 2000, false}};
  for (const Case & c : cases) {
    Asm child(4);
    GLECMA_Unit * nested = child_of(child);
    Asm a;
    const uint32_t k = a.unit(nested);
    a.u->constants[k].text_start = c.start;
    a.u->constants[k].text_end = c.end;
    minimal(a);
    if (c.ok) {
      EXPECT_EQ(a.seal(), GLECMA_OK) << c.start << ".." << c.end << " " << glecma_verify_rule_name(a.error.rule);
    } else {
      expect_rule(a, GLECMA_VERIFY_NESTED);
    }
  }
  // A constant that is no function has no source text.
  Asm a;
  uint32_t k;
  GLECMA_Constant * number = a.constant(GLECMA_CONSTANT_NUMBER, &k);
  number->text_end = 1;
  minimal(a);
  expect_rule(a, GLECMA_VERIFY_CONSTANTS);
}

// ---- Privilege ---------------------------------------------------------------------------------

// A privileged unit that reads an internal slot.
void privileged(Asm & a) {
  a.u->privileged = 1;
  a.u->visibility = GLECMA_VISIBILITY_PRIVATE_HELPER;
  a.u->kind = GLECMA_FNKIND_FUNCTION;
  ASSERT_EQ(glecma_unit_add_set(a.u, GLECMA_SET_PRIVILEGED, GLECMA_PRIVILEGED_VERSION), GLECMA_OK);
  a.emit(GLECMA_OP_Entry);
  a.emit(GLECMA_OP_IntrinsicHasBrand, {1, 0, 0});
  a.emit(GLECMA_OP_Return, {1});
}

TEST(Verifier, APrivilegedUnitComesOnlyFromTheImage) {
  {
    Asm a;
    privileged(a);
    EXPECT_EQ(a.seal(GLECMA_ORIGIN_IMAGE), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
    EXPECT_NE(dump_of(a.u).find("privileged 1 visibility private-helper"), std::string::npos);
  }
  {
    Asm a;
    privileged(a);
    expect_rule(a, GLECMA_VERIFY_PRIVILEGE);
  }
  {
    // A privileged instruction in a unit that does not say it is privileged.
    Asm a;
    a.emit(GLECMA_OP_Entry);
    a.emit(GLECMA_OP_IntrinsicHasBrand, {1, 0, 0});
    a.emit(GLECMA_OP_Return, {1});
    expect_rule(a, GLECMA_VERIFY_PRIVILEGE);
  }
  {
    // The bit without the set.
    Asm a;
    minimal(a);
    a.u->privileged = 1;
    a.u->visibility = GLECMA_VISIBILITY_PUBLIC_BUILTIN;
    expect_rule(a, GLECMA_VERIFY_PRIVILEGE, GLECMA_ORIGIN_IMAGE);
  }
  {
    // No breakable location in a privileged unit.
    Asm a;
    a.position(0, 1, 0, GLECMA_LOCATION_STATEMENT);
    privileged(a);
    expect_rule(a, GLECMA_VERIFY_BREAKABLE, GLECMA_ORIGIN_IMAGE);
  }
}

TEST(Serialized, APrivilegedUnitIsNeverWrittenToACacheNorReadFromOne) {
  Asm a;
  privileged(a);
  ASSERT_EQ(a.seal(GLECMA_ORIGIN_IMAGE), GLECMA_OK);
  uint8_t * out = nullptr;
  size_t size = 0;
  EXPECT_EQ(glecma_unit_serialize(a.u, GLECMA_SERIAL_CACHE, nullptr, &out, &size, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(out, nullptr);
  std::vector<uint8_t> image = serialize(a.u, GLECMA_SERIAL_IMAGE);
  GLECMA_Unit * loaded = nullptr;
  GLECMA_VerifyError error;
  EXPECT_EQ(load(image, &loaded, &error), GLECMA_ERR_CORRUPT) << "bytes cannot claim the image";
  EXPECT_EQ(error.rule, GLECMA_VERIFY_PRIVILEGE);
  EXPECT_EQ(loaded, nullptr);
  EXPECT_EQ(load(image, &loaded, &error, nullptr, GLECMA_ORIGIN_IMAGE), GLECMA_OK);
  glecma_unit_release(loaded);
}

// ---- Caps ----------------------------------------------------------------------------------

TEST(UnitLimits, EachCapAdmitsItsBoundAndRefusesOneMoreByName) {
  struct Case {
    const char * name;
    uint64_t GLECMA_Limits::* field;
    uint64_t needed;
  };
  Asm probe;
  sample(probe);
  probe.finish();
  const Case cases[] = {
      {"instruction_bytes", &GLECMA_Limits::instruction_bytes, probe.u->code_size},
      {"constants", &GLECMA_Limits::constants, probe.u->feedback_count},
      {"slots", &GLECMA_Limits::slots, probe.u->slot_count},
      {"handlers", &GLECMA_Limits::handlers, probe.u->handler_count},
      {"function_depth", &GLECMA_Limits::function_depth, 2},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.name);
    {
      Asm a;
      sample(a);
      GLECMA_Limits limits = GLECMA_LIMITS_INIT;
      limits.*(c.field) = c.needed;
      EXPECT_EQ(a.seal(GLECMA_ORIGIN_COMPILER, &limits), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
    }
    {
      Asm a;
      sample(a);
      GLECMA_Limits limits = GLECMA_LIMITS_INIT;
      limits.*(c.field) = c.needed - 1;
      EXPECT_EQ(a.seal(GLECMA_ORIGIN_COMPILER, &limits), GLECMA_ERR_LIMIT);
      EXPECT_STREQ(a.failure.limit, c.name);
    }
  }
}

// ---- Resume points and liveness ------------------------------------------------------------

TEST(Unit, AResumePointIsAnInstructionAndAStepItHas) {
  Asm a;
  a.emit(GLECMA_OP_Entry);
  uint32_t call = a.emit(GLECMA_OP_Call, {1, 0, 2, 0, a.site(GLECMA_SITE_CALL)});
  uint32_t mov = a.emit(GLECMA_OP_Mov, {2, 1});
  a.emit(GLECMA_OP_Return, {2});
  ASSERT_EQ(a.seal(), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
  EXPECT_TRUE(glecma_unit_resume_point_valid(a.u, call, 0));
  EXPECT_FALSE(glecma_unit_resume_point_valid(a.u, call, 1)) << "a call has one step";
  EXPECT_TRUE(glecma_unit_resume_point_valid(a.u, mov, 0));
  EXPECT_FALSE(glecma_unit_resume_point_valid(a.u, mov, 1));
  EXPECT_FALSE(glecma_unit_resume_point_valid(a.u, call + 1, 0)) << "inside an instruction";
  EXPECT_FALSE(glecma_unit_resume_point_valid(a.u, a.u->code_size, 0));
}

uint64_t live(const GLECMA_Unit * u, uint32_t offset) {
  uint64_t bits[4] = {0};
  EXPECT_TRUE(glecma_unit_live_at(u, offset, bits)) << offset;
  return bits[0];
}

TEST(Liveness, ASlotIsLiveFromItsWriteToItsLastReadAlongEveryPath) {
  Asm a;
  int loop = a.label(), done = a.label();
  a.emit(GLECMA_OP_Entry);
  uint32_t i0 = a.emit(GLECMA_OP_LoadInt, {1, 0});
  uint32_t i1 = a.emit(GLECMA_OP_LoadInt, {2, 0});
  a.bind(loop);
  uint32_t test = a.emit(GLECMA_OP_LessThanImm, {3, 1, 10, a.site(GLECMA_SITE_COMPARISON)});
  uint32_t branch = a.emit(GLECMA_OP_JumpIfFalse, {3, a.site(GLECMA_SITE_BRANCH), done});
  uint32_t dead = a.emit(GLECMA_OP_LoadInt, {4, 7});
  uint32_t add = a.emit(GLECMA_OP_Add, {2, 2, 1, a.site(GLECMA_SITE_ARITHMETIC)});
  uint32_t back = a.emit(GLECMA_OP_JumpLoop, {loop});
  a.bind(done);
  uint32_t ret = a.emit(GLECMA_OP_Return, {2});
  ASSERT_EQ(a.seal(), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
  const uint64_t r1 = 2, r2 = 4, r3 = 8;
  EXPECT_EQ(live(a.u, i0), 0u);
  EXPECT_EQ(live(a.u, i1), r1);
  EXPECT_EQ(live(a.u, test), r1 | r2);
  EXPECT_EQ(live(a.u, branch), r1 | r2 | r3);
  EXPECT_EQ(live(a.u, dead), r1 | r2) << "r4 is never read";
  EXPECT_EQ(live(a.u, add), r1 | r2);
  EXPECT_EQ(live(a.u, back), r1 | r2) << "carried around the loop";
  EXPECT_EQ(live(a.u, ret), r2);
  uint64_t bits[4];
  EXPECT_FALSE(glecma_unit_live_at(a.u, a.u->code_size, bits));
}

// A slot read at the head of an outer loop is live in the inner loop only by
// way of the outer back edge, which one pass over the blocks has not seen.
TEST(Liveness, AnOuterLoopCarriesASlotThroughTheLoopInsideIt) {
  Asm a;
  int outer = a.label(), inner = a.label(), after = a.label();
  a.emit(GLECMA_OP_Entry);
  a.emit(GLECMA_OP_LoadInt, {1, 0});
  a.bind(outer);
  a.emit(GLECMA_OP_Mov, {2, 1});
  a.emit(GLECMA_OP_LoadTrue, {3});
  a.bind(inner);
  uint32_t branch = a.emit(GLECMA_OP_JumpIfFalse, {3, a.site(GLECMA_SITE_BRANCH), after});
  uint32_t back = a.emit(GLECMA_OP_JumpLoop, {inner});
  a.bind(after);
  a.emit(GLECMA_OP_JumpLoop, {outer});
  ASSERT_EQ(a.seal(), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
  const uint64_t r1 = 2, r3 = 8;
  EXPECT_EQ(live(a.u, branch), r1 | r3);
  EXPECT_EQ(live(a.u, back), r1 | r3);
}

TEST(Liveness, WhatAHandlerReadsIsLiveWhereAThrowCanReachIt) {
  Asm a;
  int from = a.label(), to = a.label(), target = a.label(), end = a.label();
  a.emit(GLECMA_OP_Entry);
  uint32_t load = a.emit(GLECMA_OP_LoadInt, {4, 1});
  a.bind(from);
  uint32_t call = a.emit(GLECMA_OP_Call, {4, 0, 5, 0, a.site(GLECMA_SITE_CALL)});
  a.bind(to);
  a.emit(GLECMA_OP_Jump, {end});
  a.bind(target);
  uint32_t handler = a.emit(GLECMA_OP_Mov, {1, 4});
  a.emit(GLECMA_OP_Return, {3});
  a.bind(end);
  a.emit(GLECMA_OP_Return, {1});
  a.handler(GLECMA_HANDLER_CATCH, from, to, target, 3);
  ASSERT_EQ(a.seal(), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
  const uint64_t r0 = 1, r1 = 2, r3 = 8, r4 = 16;
  EXPECT_EQ(live(a.u, handler), r3 | r4);
  // The handler reads r4 as it was before the call wrote it, and the
  // exception slot r3 is the handler's to receive.
  EXPECT_EQ(live(a.u, call), r0 | r1 | r4);
  EXPECT_EQ(live(a.u, load), r0 | r1);
}

// ---- The serialized form ---------------------------------------------------------------------

TEST(Serialized, AUnitReadsBackAsItself) {
  Asm a;
  sample(a);
  ASSERT_EQ(a.seal(), GLECMA_OK);
  std::vector<uint8_t> bytes = serialize(a.u);
  ASSERT_GT(bytes.size(), 44u);
  EXPECT_EQ(std::string(bytes.begin(), bytes.begin() + 4), "GLCU");
  GLECMA_Unit * loaded = nullptr;
  GLECMA_VerifyError error;
  ASSERT_EQ(load(bytes, &loaded, &error), GLECMA_OK) << glecma_verify_rule_name(error.rule);
  EXPECT_EQ(dump_of(loaded), dump_of(a.u));
  EXPECT_EQ(serialize(loaded), bytes) << "one unit has one form";
  glecma_unit_release(loaded);
}

TEST(Serialized, EveryTruncationAndAByteAddedAreCorrupt) {
  Asm a;
  sample(a);
  ASSERT_EQ(a.seal(), GLECMA_OK);
  std::vector<uint8_t> bytes = serialize(a.u);
  for (size_t n = 0; n < bytes.size(); n++) {
    std::vector<uint8_t> cut(bytes.begin(), bytes.begin() + static_cast<long>(n));
    GLECMA_Unit * loaded = nullptr;
    EXPECT_EQ(load(cut, &loaded), GLECMA_ERR_CORRUPT) << n;
    EXPECT_EQ(loaded, nullptr);
  }
  bytes.push_back(0);
  GLECMA_Unit * loaded = nullptr;
  EXPECT_EQ(load(bytes, &loaded), GLECMA_ERR_CORRUPT);
}

// Every single byte changed two ways: refused by name, or a unit that dumps
// and writes back.
TEST(Serialized, AChangedByteIsRefusedOrReadsAsAUnit) {
  Asm a;
  sample(a);
  ASSERT_EQ(a.seal(), GLECMA_OK);
  const std::vector<uint8_t> bytes = serialize(a.u);
  size_t accepted = 0, refused = 0;
  for (size_t at = 0; at < bytes.size(); at++) {
    for (uint8_t change : {uint8_t(1), uint8_t(0xFF)}) {
      std::vector<uint8_t> other = bytes;
      other[at] ^= change;
      GLECMA_Unit * loaded = nullptr;
      GLECMA_Result result = load(other, &loaded);
      if (result == GLECMA_OK) {
        accepted++;
        EXPECT_FALSE(dump_of(loaded).empty());
        EXPECT_EQ(serialize(loaded), other) << at;
        glecma_unit_release(loaded);
      }
      else {
        refused++;
        EXPECT_TRUE(result == GLECMA_ERR_CORRUPT || result == GLECMA_ERR_UNSUPPORTED ||
            result == GLECMA_ERR_LIMIT || result == GLECMA_ERR_OOM)
            << at << " " << result;
      }
    }
  }
  EXPECT_GT(accepted, 0u);
  EXPECT_GT(refused, bytes.size() / 2);
}

TEST(Serialized, AnotherBuildAFormatAndAContainerItCannotUseAreUnsupportedByName) {
  Asm a;
  minimal(a);
  ASSERT_EQ(a.seal(), GLECMA_OK);
  const std::vector<uint8_t> bytes = serialize(a.u);
  struct Case {
    size_t at;
    const char * named;
  };
  for (const Case & c : {Case{4, "another container kind"}, Case{8, "another format version"},
           Case{12, "another build"}, Case{43, "another build"}}) {
    std::vector<uint8_t> other = bytes;
    other[c.at] ^= 0x40;
    GLECMA_Unit * loaded = nullptr;
    GLECMA_Failure failure{};
    failure.size = sizeof(failure);
    EXPECT_EQ(load(other, &loaded, nullptr, &failure), GLECMA_ERR_UNSUPPORTED) << c.at;
    EXPECT_STREQ(failure.feature, c.named) << c.at;
  }
  std::vector<uint8_t> other = bytes;
  other[0] = 'X';
  GLECMA_Unit * loaded = nullptr;
  EXPECT_EQ(load(other, &loaded), GLECMA_ERR_CORRUPT);
}

} // namespace

// ---- The source identity -------------------------------------------------------------------

TEST(SourceIdentity, CoversTheSourceAndEveryCompileOption) {
  auto identity = [](const char * text, const GLECMA_IdentityOptions & options, bool wide = false) {
    GLECMA_Source * source = nullptr;
    if (wide) {
      std::vector<uint16_t> units = glecma_test::u16(text);
      EXPECT_EQ(glecma_source_create_utf16(units.data(), units.size(), nullptr, nullptr, nullptr, &source), GLECMA_OK);
    }
    else {
      EXPECT_EQ(glecma_source_create_utf8(text, std::strlen(text), nullptr, nullptr, nullptr, &source), GLECMA_OK);
    }
    std::string out(GLECMA_IDENTITY_SIZE, '\0');
    EXPECT_EQ(glecma_source_identity(source, &options, reinterpret_cast<uint8_t *>(&out[0])), GLECMA_OK);
    glecma_source_release(source);
    return out;
  };
  const GLECMA_IdentityOptions base = {GLECMA_PARSE_SCRIPT, 0, 0, 0, nullptr, 0, nullptr};
  const std::string plain = identity("a + 1", base);
  EXPECT_EQ(identity("a + 1", base), plain);
  std::set<std::string> all = {plain};
  auto distinct = [&](const std::string & id, const char * what) {
    EXPECT_TRUE(all.insert(id).second) << what;
  };
  distinct(identity("a + 2", base), "the source");
  distinct(identity("a + 1 ", base), "its length");
  GLECMA_IdentityOptions o = base;
  o.goal = GLECMA_PARSE_MODULE;
  distinct(identity("a + 1", o), "the goal");
  o = base;
  o.context = GLECMA_CONTEXT_STRICT;
  distinct(identity("a + 1", o), "strictness");
  o = base;
  o.kind = GLECMA_FNKIND_ARROW;
  distinct(identity("a + 1", o), "the kind of a dynamic function");
  o = base;
  o.tool_flags = GLECMA_TOOL_NO_BLOCK_RANGES;
  distinct(identity("a + 1", o), "a tool flag");
  GLECMA_FeatureSet features = GLECMA_FEATURE_SET_INIT;
  ASSERT_EQ(glecma_feature_set_add(&features, "one"), GLECMA_OK);
  ASSERT_EQ(glecma_feature_set_add(&features, "two"), GLECMA_OK);
  o = base;
  o.features = &features;
  const std::string with = identity("a + 1", o);
  distinct(with, "the feature set");
  GLECMA_FeatureSet reversed = GLECMA_FEATURE_SET_INIT;
  ASSERT_EQ(glecma_feature_set_add(&reversed, "two"), GLECMA_OK);
  ASSERT_EQ(glecma_feature_set_add(&reversed, "one"), GLECMA_OK);
  o.features = &reversed;
  EXPECT_EQ(identity("a + 1", o), with) << "a set has no order";
  const uint16_t x[] = {'x'};
  const GLECMA_PrivateName names[] = {{x, 1, 0}};
  o = base;
  o.private_name_count = 1;
  o.private_names = names;
  distinct(identity("a + 1", o), "the private names in scope");
  distinct(identity("a + 1", base, true), "the encoding the source was given in");
}

// ---- The fuzzer's seeds --------------------------------------------------------------------

// The committed seeds of tests/fuzz/fuzz_unit.c must be units this build
// reads: a seed the reader refuses at its header would leave the fuzzer
// nothing to mutate, and the replay measuring nothing. The catalog is part of
// the producer's identity, so a change of it needs them rewritten:
// GLECMA_WRITE_SEEDS=tests/fuzz/corpus/unit build/.../testUnit
TEST(FuzzSeeds, EveryCommittedSeedIsAUnitThisBuildReads) {
  const std::filesystem::path directory = "tests/fuzz/corpus/unit";
  if (const char * out = std::getenv("GLECMA_WRITE_SEEDS")) {
    std::filesystem::create_directories(out);
    auto write = [&](const char * name, const std::vector<uint8_t> & bytes) {
      std::ofstream file(std::filesystem::path(out) / name, std::ios::binary);
      file.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    };
    Asm one, two, three;
    minimal(one);
    ASSERT_EQ(one.seal(), GLECMA_OK);
    write("minimal.bin", serialize(one.u));
    sample(two);
    ASSERT_EQ(two.seal(), GLECMA_OK);
    write("every-table.bin", serialize(two.u));
    privileged(three);
    ASSERT_EQ(three.seal(GLECMA_ORIGIN_IMAGE), GLECMA_OK);
    write("privileged.bin", serialize(three.u, GLECMA_SERIAL_IMAGE));
  }
  if (std::strstr(GLECMA_VERSION_STRING, "-debug") != nullptr) {
    GTEST_SKIP() << "the seeds are written by the release build, and a debug build is another build, which refuses them";
  }
  // The other files of the directory are inputs a campaign found something with,
  // which the reader may well refuse.
  for (const char * name : {"minimal.bin", "every-table.bin", "privileged.bin"}) {
    std::ifstream file(directory / name, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    GLECMA_Unit * loaded = nullptr;
    GLECMA_VerifyError error;
    EXPECT_EQ(load(bytes, &loaded, &error, nullptr, GLECMA_ORIGIN_IMAGE), GLECMA_OK) << name;
    glecma_unit_release(loaded);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
