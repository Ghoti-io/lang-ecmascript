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

// Unit records and evaluation records: the bind point and its numbering, the
// counted reference a record holds and a function object does not, template
// objects per evaluation, and the weak feedback slots.

#include "../agent_fixture.h"
#include "../object_helpers.h"
#include "../unit_assembler.h"

#include "object/function.h"
#include "agent/agent_internal.h"
#include "key/key.h"
#include "realm/realm.h"
#include "unit/frame.h"
#include "unit/records.h"

#include <ghoti.io/runtime-core/a/continuation.h>
#include <ghoti.io/runtime-core/a/engine.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/poll.h>

#include <array>
#include <vector>

using namespace glecma_test;

namespace {

using Identity = std::array<uint8_t, GLECMA_IDENTITY_SIZE>;

Identity identity_of(uint8_t first) {
  Identity id{};
  for (size_t i = 0; i < id.size(); i++) {
    id[i] = static_cast<uint8_t>(first + i);
  }
  return id;
}

// A sealed unit of one string constant and two feedback slots, with the
// identity the assembler gives every unit and the ordinal asked for.
GLECMA_Unit * unit_of(Asm & a, uint32_t ordinal = 0) {
  a.u->ordinal = ordinal;
  GLECMA_Constant * c = glecma_unit_add_constant(a.u);
  c->type = GLECMA_CONSTANT_STRING;
  std::vector<uint16_t> text = u16("materialized");
  EXPECT_EQ(glecma_unit_string(a.u, &c->u.string, text.data(), text.size()), GLECMA_OK);
  EXPECT_EQ(glecma_unit_add_feedback(a.u, GLECMA_SITE_CALL), GLECMA_OK);
  EXPECT_EQ(glecma_unit_add_feedback(a.u, GLECMA_SITE_BRANCH), GLECMA_OK);
  a.emit(GLECMA_OP_Entry);
  a.emit(GLECMA_OP_LoadUndefined, {0});
  a.emit(GLECMA_OP_Return, {0});
  EXPECT_EQ(a.seal(), GLECMA_OK) << glecma_verify_rule_name(a.error.rule);
  return a.u;
}

Identity identity_of(const GLECMA_Unit * u) {
  Identity id{};
  std::memcpy(id.data(), u->identity, id.size());
  return id;
}

GLECMA_Handle make_realm(GLECMA_Agent * a, GLECMA_RealmKind kind = GLECMA_REALM_HOST_HELD) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_realm_create(a, kind, nullptr, &h, nullptr), GLECMA_OK);
  return h;
}

GLECMA_Handle bind_record(GLECMA_Agent * a, GLECMA_Handle realm, const Identity & id, uint32_t ordinal) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_unit_record_bind(a, realm, id.data(), ordinal, &h, &f), GLECMA_OK) << (f.reason ? f.reason : "");
  return h;
}

GLECMA_UnitRecordView view(GLECMA_Agent * a, GLECMA_Handle record) {
  GLECMA_UnitRecordView v{};
  EXPECT_EQ(glecma_unit_record_view(a, record, &v), GLECMA_OK);
  return v;
}

GLECMA_Handle evaluation(GLECMA_Agent * a, GLECMA_Handle realm, const Identity & id) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_evaluation_new(a, realm, id.data(), &h, nullptr), GLECMA_OK);
  return h;
}

}  // namespace

TEST(UnitRecords, OneUnitBoundInTwoRealmsHasTwoRecordsAndTwoNumbers) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  Asm s;
  GLECMA_Unit * u = unit_of(s);
  GLECMA_Handle one = make_realm(a), two = make_realm(a);
  GLECMA_Handle r1 = bind_record(a, one, identity_of(u), 0), r2 = bind_record(a, two, identity_of(u), 0);
  EXPECT_NE(get(a, r1), get(a, r2));
  EXPECT_EQ(view(a, r1).number, 1u);
  EXPECT_EQ(view(a, r2).number, 2u);
  EXPECT_EQ(get(a, bind_record(a, one, identity_of(u), 0)), get(a, r1)) << "a second bind finds the first";
  EXPECT_EQ(view(a, bind_record(a, two, identity_of(u), 1)).number, 3u) << "another ordinal is another unit";
  GLECMA_Handle found = GLECMA_NO_HANDLE;
  bool is_there = true;
  ASSERT_EQ(glecma_unit_record_find(a, one, identity_of(9).data(), 0, &found, &is_there, nullptr), GLECMA_OK);
  EXPECT_FALSE(is_there);
  ASSERT_EQ(glecma_unit_record_find(a, two, identity_of(u).data(), 0, &found, &is_there, nullptr), GLECMA_OK);
  ASSERT_TRUE(is_there);
  EXPECT_EQ(get(a, found), get(a, r2));
}

TEST(UnitRecords, TheSameProgramInTwoContextsGivesTheSameNumbers) {
  std::vector<uint32_t> numbers[2];
  for (int run = 0; run < 2; run++) {
    World w;
    Scope scope(w.agent);
    GLECMA_Handle realm = make_realm(w.agent);
    for (uint32_t ordinal : {0u, 3u, 1u, 3u, 0u}) {
      numbers[run].push_back(view(w.agent, bind_record(w.agent, realm, identity_of(7), ordinal)).number);
    }
  }
  EXPECT_EQ(numbers[0], (std::vector<uint32_t>{1, 2, 3, 2, 1}));
  EXPECT_EQ(numbers[0], numbers[1]);
}

TEST(UnitRecords, ManyRecordsAreEachFoundAfterTheTableGrows) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle realm = make_realm(a);
  const uint32_t count = tortured() ? 40u : 300u;
  for (uint32_t i = 0; i < count; i++) {
    Scope each(a);
    ASSERT_EQ(view(a, bind_record(a, realm, identity_of(static_cast<uint8_t>(i % 5)), i)).number, i + 1);
  }
  GLECMA_Handle units;
  ASSERT_EQ(glecma_realm_units(a, realm, &units, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_unit_table_count(a, units), count);
  collect(w);
  for (uint32_t i = 0; i < count; i++) {
    Scope each(a);
    ASSERT_EQ(view(a, bind_record(a, realm, identity_of(static_cast<uint8_t>(i % 5)), i)).number, i + 1);
  }
}

TEST(UnitRecords, ARecordWithNoUnitGainsOneWithoutChangingItsNumber) {
  Asm s, other;
  GLECMA_Unit * u = unit_of(s);
  GLECMA_Unit * wrong = unit_of(other, 1);
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle realm = make_realm(a);
  GLECMA_Handle r = bind_record(a, realm, identity_of(u), 0);
  EXPECT_EQ(view(a, r).unit, nullptr);
  EXPECT_EQ(view(a, r).instructions, nullptr);
  EXPECT_EQ(view(a, r).entry, nullptr) << "no compiled code";
  EXPECT_FALSE(view(a, r).has_coverage) << "reserved and empty";
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_unit_record_install(a, r, wrong, &f), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_unit_refcount(wrong), 1u);
  ASSERT_EQ(glecma_unit_record_install(a, r, u, &f), GLECMA_OK) << (f.reason ? f.reason : "");
  EXPECT_EQ(view(a, r).unit, u);
  EXPECT_EQ(view(a, r).instructions, u->bytes);
  EXPECT_EQ(view(a, r).number, 1u);
  EXPECT_EQ(glecma_unit_refcount(u), 2u);
  // Replaced by itself: the counts stay right.
  ASSERT_EQ(glecma_unit_record_install(a, r, u, &f), GLECMA_OK);
  EXPECT_EQ(glecma_unit_refcount(u), 2u);
  ASSERT_EQ(glecma_unit_record_flush(a, r, &f), GLECMA_OK);
  EXPECT_EQ(view(a, r).unit, nullptr);
  EXPECT_EQ(view(a, r).number, 1u);
  EXPECT_EQ(glecma_unit_refcount(u), 1u);
}

TEST(UnitRecords, TwoContextsRunOneUnitAndEachReleasesItsReference) {
  Asm s;
  GLECMA_Unit * u = unit_of(s);
  {
    World one, two;
    for (World * w : {&one, &two}) {
      Scope scope(w->agent);
      GLECMA_Handle r = bind_record(w->agent, make_realm(w->agent), identity_of(u), 0);
      ASSERT_EQ(glecma_unit_record_install(w->agent, r, u, nullptr), GLECMA_OK);
    }
    EXPECT_EQ(glecma_unit_refcount(u), 3u);
  }
  EXPECT_EQ(glecma_unit_refcount(u), 1u) << "a context that ends gives its references back";
}

TEST(UnitRecords, ACollectedRealmGivesItsReferencesBack) {
  Asm s;
  GLECMA_Unit * u = unit_of(s);
  World w(steady());
  {
    Scope scope(w.agent);
    GLECMA_Handle r = bind_record(w.agent, make_realm(w.agent, GLECMA_REALM_COLLECTABLE), identity_of(u), 0);
    ASSERT_EQ(glecma_unit_record_install(w.agent, r, u, nullptr), GLECMA_OK);
    collect(w);
    EXPECT_EQ(glecma_unit_refcount(u), 2u) << "the control: the realm is still held";
  }
  collect(w);
  collect(w);
  EXPECT_EQ(glecma_unit_refcount(u), 1u);
}

TEST(UnitRecords, AStringConstantIsMadeOnceAndKept) {
  Asm s;
  GLECMA_Unit * u = unit_of(s);
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle r = bind_record(a, make_realm(a), identity_of(u), 0);
  ASSERT_EQ(glecma_unit_record_install(a, r, u, nullptr), GLECMA_OK);
  GLECMA_Handle first, second;
  ASSERT_EQ(glecma_unit_record_string(a, r, 0, &first, nullptr), GLECMA_OK);
  collect(w);
  ASSERT_EQ(glecma_unit_record_string(a, r, 0, &second, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, first), get(a, second));
  EXPECT_EQ(string_of(get(a, first)), "materialized");
  EXPECT_EQ(glecma_unit_record_string(a, r, 1, &second, nullptr), GLECMA_ERR_INVALID);
}

TEST(UnitRecords, ANameIsKeptAcrossCollectionsUntilTheRecordIsFlushed) {
  Asm s;
  std::vector<uint16_t> text = u16("aNameNothingElseSpells");
  uint32_t index = s.name("aNameNothingElseSpells");
  GLECMA_Unit * u = unit_of(s);
  // Under torture an object nothing traces is moved from or poisoned at the next
  // collection, so a record that did not trace its names would be caught.
  WorldConfig config;
  config.torture = 1;
  World w(config);
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle r = bind_record(a, make_realm(a), identity_of(u), 0);
  ASSERT_EQ(glecma_unit_record_install(a, r, u, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_unit_record_name(a, get(a, r), u, index), GLECMA_UNDEFINED) << "nothing until first used";
  {
    Scope inner(a);
    GLECMA_Handle atom = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_atom_from_utf16(a, text.data(), text.size(), &atom, nullptr), GLECMA_OK);
    glecma_unit_record_keep_name(a, get(a, r), u, index, get(a, atom));
    glecma_unit_record_keep_name(a, get(a, r), u, index + 1000u, get(a, atom));  // no such name: nothing
  }
  collect(w);
  collect(w);
  const GLECMA_Value kept = glecma_unit_record_name(a, get(a, r), u, index);
  ASSERT_NE(kept, GLECMA_UNDEFINED);
  EXPECT_EQ(string_of(kept), "aNameNothingElseSpells");
  EXPECT_EQ(glecma_unit_record_name(a, get(a, r), u, index + 1000u), GLECMA_UNDEFINED);
  EXPECT_EQ(glecma_unit_record_name(a, get(a, r), nullptr, index), GLECMA_UNDEFINED) << "not the installed unit";
  ASSERT_EQ(glecma_unit_record_flush(a, r, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_unit_record_name(a, get(a, r), u, index), GLECMA_UNDEFINED);
}

TEST(UnitRecords, AFeedbackSlotKeepsNothingAliveAndHasItsFailedBit) {
  Asm s;
  GLECMA_Unit * u = unit_of(s);
  World w(steady());
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle r = bind_record(a, make_realm(a), identity_of(u), 0);
  ASSERT_EQ(glecma_unit_record_install(a, r, u, nullptr), GLECMA_OK);
  GLECMA_Handle held = new_object(a);
  ASSERT_EQ(glecma_unit_record_set_feedback(a, r, 0, held, nullptr), GLECMA_OK);
  {
    Scope inner(a);
    ASSERT_EQ(glecma_unit_record_set_feedback(a, r, 1, new_object(a), nullptr), GLECMA_OK);
  }
  collect(w);
  collect(w);
  GLECMA_Handle out;
  ASSERT_EQ(glecma_unit_record_feedback(a, r, 0, &out, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, out), get(a, held));
  ASSERT_EQ(glecma_unit_record_feedback(a, r, 1, &out, nullptr), GLECMA_OK);
  EXPECT_TRUE(glecma_value_is_undefined(get(a, out))) << "cleared, so the slot held it weakly";
  EXPECT_FALSE(glecma_unit_record_speculation_failed(a, r, 1));
  ASSERT_EQ(glecma_unit_record_fail_speculation(a, r, 1, nullptr), GLECMA_OK);
  EXPECT_TRUE(glecma_unit_record_speculation_failed(a, r, 1));
  EXPECT_FALSE(glecma_unit_record_speculation_failed(a, r, 0));
  EXPECT_EQ(glecma_unit_record_set_feedback(a, r, 2, held, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_unit_record_fail_speculation(a, r, 2, nullptr), GLECMA_ERR_INVALID);
}

TEST(FunctionObjects, MakingAndCollectingThemLeavesTheUnitsReferenceCountAlone) {
  Asm s;
  GLECMA_Unit * u = unit_of(s);
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle realm = make_realm(a);
  GLECMA_Handle r = bind_record(a, realm, identity_of(u), 0);
  ASSERT_EQ(glecma_unit_record_install(a, r, u, nullptr), GLECMA_OK);
  GLECMA_Handle e = evaluation(a, realm, identity_of(u));
  for (int i = 0; i < 50; i++) {
    Scope each(a);
    GLECMA_Handle fn, got;
    uint32_t ordinal = 99;
    ASSERT_EQ(glecma_script_function_new(a, e, 0, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_script_function_info(a, fn, &got, &ordinal, nullptr), GLECMA_OK);
    EXPECT_EQ(get(a, got), get(a, e));
    EXPECT_EQ(ordinal, 0u);
    EXPECT_EQ(glecma_unit_refcount(u), 2u);
  }
  collect(w);
  EXPECT_EQ(glecma_unit_refcount(u), 2u);
  GLECMA_Handle fn;
  EXPECT_EQ(glecma_script_function_new(a, realm, 0, GLECMA_NO_HANDLE, &fn, nullptr), GLECMA_ERR_INVALID);
}

TEST(Evaluations, OneProgramBoundTwiceHasDistinctTemplateObjectsForOneSite) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle realm = make_realm(a);
  GLECMA_Handle one = evaluation(a, realm, identity_of(3)), two = evaluation(a, realm, identity_of(3));
  GLECMA_Handle got;
  bool found = true;
  ASSERT_EQ(glecma_evaluation_template(a, one, 2, 1, &got, &found, nullptr), GLECMA_OK);
  EXPECT_FALSE(found);
  GLECMA_Handle first = new_object(a), second = new_object(a);
  ASSERT_EQ(glecma_evaluation_set_template(a, one, 2, 1, 2, first, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_evaluation_set_template(a, two, 2, 1, 2, second, nullptr), GLECMA_OK);
  // A later unit, far enough to grow the table by ordinal.
  ASSERT_EQ(glecma_evaluation_set_template(a, one, 40, 0, 1, second, nullptr), GLECMA_OK);
  collect(w);
  ASSERT_EQ(glecma_evaluation_template(a, one, 2, 1, &got, &found, nullptr), GLECMA_OK);
  ASSERT_TRUE(found);
  EXPECT_EQ(get(a, got), get(a, first));
  ASSERT_EQ(glecma_evaluation_template(a, two, 2, 1, &got, &found, nullptr), GLECMA_OK);
  ASSERT_TRUE(found);
  EXPECT_EQ(get(a, got), get(a, second));
  ASSERT_EQ(glecma_evaluation_template(a, one, 2, 0, &got, &found, nullptr), GLECMA_OK);
  EXPECT_FALSE(found) << "the other site of the unit";
  EXPECT_EQ(glecma_evaluation_set_template(a, one, 2, 1, 2, second, nullptr), GLECMA_ERR_INVALID) << "once";
  EXPECT_EQ(glecma_evaluation_set_template(a, one, 2, 2, 2, second, nullptr), GLECMA_ERR_INVALID);
  GLECMA_Handle r;
  uint8_t id[GLECMA_IDENTITY_SIZE];
  ASSERT_EQ(glecma_evaluation_info(a, one, &r, id, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, r), get(a, realm));
  EXPECT_EQ(std::memcmp(id, identity_of(3).data(), sizeof(id)), 0);
}

TEST(UnitRecords, AUnitMadeThroughTheGroupsAllocatorIsChargedToIt) {
  World w;
  const uint64_t before = grcore_group_memory_in_use(w.group);
  {
    Asm s(8, grcore_group_allocator(w.group));
    (void)unit_of(s);
    EXPECT_GT(grcore_group_memory_in_use(w.group), before);
  }
  EXPECT_EQ(grcore_group_memory_in_use(w.group), before);
}

// The identity at a poll of each kind: entry and back-edge (step 0), a throw
// point or allocation poll (the operation's step), and a poll inside a host
// callback (the callback's step and the count of its polls). There is no
// interpreter, so the test does what one does at each.
TEST(Frames, ThePollIdentityAtAPollOfEachKind) {
  World w;
  GRCORE_Context * context = w.agent->context;
  static const GRCORE_EngineDescriptor descriptor = GRCORE_ENGINE_DESCRIPTOR_INIT(
      "frame test", nullptr, nullptr, nullptr, {nullptr, nullptr, nullptr}, {0, 0, 0}, nullptr, nullptr, nullptr,
      nullptr);
  GRCORE_EngineId engine = 0;
  ASSERT_EQ(grcore_engine_register(context, &descriptor, &engine), GRCORE_OK);
  GRCORE_Stack * stack = grcore_context_stack(context);
  GRCORE_FrameRef frame;
  ASSERT_EQ(grcore_stack_push(stack, engine, GLECMA_FRAME_HEADER_SLOTS + 2, &frame), GRCORE_OK);
  ASSERT_EQ(grcore_stack_slot_set(stack, frame, GLECMA_FRAME_ARGUMENTS,
                glecma_frame_arguments(GLECMA_FRAME_SCRIPT, 3)),
      GRCORE_OK);
  auto poll_at = [&](uint32_t offset, uint32_t step) {
    EXPECT_EQ(grcore_stack_slot_set(stack, frame, GLECMA_FRAME_OPERATION, glecma_frame_operation(offset, step)),
        GRCORE_OK);
    grcore_stack_poll(context, 7, offset);
  };
  auto expect = [&](uint32_t offset, uint32_t step, uint32_t index) {
    GLECMA_PollIdentity id{};
    ASSERT_TRUE(glecma_frame_poll_identity(stack, frame, &id));
    EXPECT_EQ(id.record, 7u);
    EXPECT_EQ(id.offset, offset);
    EXPECT_EQ(id.step, step);
    EXPECT_EQ(id.poll_index, index);
    EXPECT_EQ(id.continuation, 0u);
  };
  poll_at(0, 0); // Entry.
  expect(0, 0, 0);
  poll_at(40, 0); // Back edge.
  expect(40, 0, 0);
  poll_at(12, 2); // A throw point, or an allocation, in the third step.
  expect(12, 2, 0);
  ASSERT_EQ(grcore_stack_callback_begin(stack, frame, 1), GRCORE_OK);
  expect(12, 1, 0);
  grcore_runtime_poll(context, 1, GRCORE_Location{nullptr, 0});
  grcore_runtime_poll(context, 1, GRCORE_Location{nullptr, 0});
  expect(12, 1, 1); // The index of the latest poll, from 0.
  ASSERT_EQ(grcore_stack_callback_end(stack, frame), GRCORE_OK);
  expect(12, 2, 0);

  // The callback returns PENDING: the boundary frame carries the identity of
  // the operation it continues, and waits for continuation 0. Its slots are
  // core's, whatever a saved value looks like.
  ASSERT_EQ(grcore_stack_callback_begin(stack, frame, 1), GRCORE_OK);
  const uint64_t saved[2] = {glecma_frame_arguments(GLECMA_FRAME_SCRIPT, 0), 0};
  GRCORE_FrameRef record;
  ASSERT_EQ(grcore_continuation_push(stack, engine, 1, 0, 1, saved, 2, &record), GRCORE_OK);
  GLECMA_PollIdentity boundary{};
  ASSERT_TRUE(glecma_frame_poll_identity(stack, record, &boundary));
  EXPECT_EQ(boundary.record, 7u);
  EXPECT_EQ(boundary.offset, 12u);
  EXPECT_EQ(boundary.step, 1u);
  EXPECT_EQ(boundary.poll_index, 0u);
  EXPECT_EQ(boundary.continuation, 1u);
  // The continuation runs with the record popped, and its polls are told apart
  // from the first body's.
  ASSERT_EQ(grcore_continuation_deliver(stack, record, GRCORE_CALLEE_RETURNED, 0), GRCORE_OK);
  GRCORE_FrameRef below;
  ASSERT_EQ(grcore_continuation_resume(stack, record, &below), GRCORE_OK);
  grcore_runtime_poll(context, 1, GRCORE_Location{nullptr, 0});
  GLECMA_PollIdentity continued{};
  ASSERT_TRUE(glecma_frame_poll_identity(stack, below, &continued));
  EXPECT_EQ(continued.step, 1u);
  EXPECT_EQ(continued.poll_index, 0u);
  EXPECT_EQ(continued.continuation, 1u);
  ASSERT_EQ(grcore_stack_callback_end(stack, frame), GRCORE_OK);

  // Not a script frame, and a header that disagrees with the poll.
  GLECMA_PollIdentity id{};
  ASSERT_EQ(grcore_stack_slot_set(stack, frame, GLECMA_FRAME_OPERATION, glecma_frame_operation(13, 0)), GRCORE_OK);
  EXPECT_FALSE(glecma_frame_poll_identity(stack, frame, &id));
  ASSERT_EQ(grcore_stack_slot_set(stack, frame, GLECMA_FRAME_OPERATION, glecma_frame_operation(12, 0)), GRCORE_OK);
  ASSERT_EQ(grcore_stack_slot_set(stack, frame, GLECMA_FRAME_ARGUMENTS,
                glecma_frame_arguments(GLECMA_FRAME_NATIVE, 3)),
      GRCORE_OK);
  EXPECT_FALSE(glecma_frame_poll_identity(stack, frame, &id));
  EXPECT_EQ(grcore_stack_pop(stack), GRCORE_OK);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
