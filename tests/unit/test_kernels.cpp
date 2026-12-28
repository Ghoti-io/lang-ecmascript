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

/**
 * @file
 *
 * Kernels: the KernelCall instruction against the kernel list, the poll interval and the fuel a kernel's work
 * costs, a verdict and a bounded run under a tiny fuel budget, and the statuses a test kernel answers.
 */

#include "../agent_fixture.h"
#include "../object_helpers.h"
#include "../unit_assembler.h"
#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "builtins/builtins.h"
#include "collection/table.h"
#include "collection/registry.h"
#include "collection/weak_table.h"
#include "compile/compile.h"
#include "interp/interp.h"
#include "interp/kernel.h"
#include "object/array.h"
#include "object/buffer_object.h"
#include "object/view_object.h"
#include "object/elements.h"
#include "object/islots.h"
#include "object/methods.h"
#include "heap/heap.h"
#include "realm/realm.h"
#include "regexp/program.h"
#include "unit/frame.h"
#include "string/str.h"
#include "unit/records.h"
#include "value/value.h"

#include <ghoti.io/lang-ecmascript/options.h>
#include <ghoti.io/lang-ecmascript/source.h>
#include <ghoti.io/lang-ecmascript/tree.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <map>
#include <sstream>
#include <cstring>
#include <string>

using namespace glecma_test;

namespace {

struct KRig {
  World w;
  Scope scope;
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  std::vector<GLECMA_Unit *> held;

  explicit KRig(const WorldConfig & c = WorldConfig()) : w(c), scope(w.agent) {
    EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
  }
  ~KRig() {
    for (auto * u : held) {
      glecma_unit_release(u);
    }
  }

  // A privileged unit comes from the image only.
  GLECMA_Handle install(Asm & s) {
    s.u->privileged = 1;
    s.u->visibility = GLECMA_VISIBILITY_PRIVATE_HELPER;
    EXPECT_EQ(glecma_unit_add_set(s.u, GLECMA_SET_PRIVILEGED, GLECMA_PRIVILEGED_VERSION), GLECMA_OK);
    EXPECT_EQ(s.seal(GLECMA_ORIGIN_IMAGE), GLECMA_OK) << glecma_verify_rule_name(s.error.rule);
    GLECMA_Handle record = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_unit_record_bind(w.agent, realm, s.u->identity, s.u->ordinal, &record, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_unit_record_install(w.agent, record, s.u, nullptr), GLECMA_OK);
    return record;
  }

  GRCORE_Result run(GLECMA_Handle record, GRCORE_Outcome * outcome, GLECMA_Handle this_value) {
    EXPECT_EQ(glecma_run_prepare_script(w.agent, record, this_value, nullptr), GLECMA_OK);
    return grcore_run(w.ctx, glecma_agent_entry, w.agent, outcome);
  }
  GLECMA_Value result() const {
    return glecma_agent_root(w.agent, GLECMA_ROOT_RUN_RESULT);
  }
};

GLECMA_Handle string_of_a(KRig & r, size_t n) {
  std::string text(n, 'a');
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_latin1(r.w.agent, reinterpret_cast<const uint8_t *>(text.data()), n, &h, nullptr),
      GLECMA_OK);
  return h;
}

// this -> slots 0 and 1; slot 2 = concat(this, this); then compare(slot 2, slot 2) into slot 4; status in the raw
// slot 3 of each; returns the compare's answer.
void concat_then_compare(Asm & s) {
  s.raw(3);
  s.raw(5);
  s.emit(GLECMA_OP_Entry);
  s.emit(GLECMA_OP_LoadThis, {0});
  s.emit(GLECMA_OP_Mov, {1, 0});
  s.emit(GLECMA_OP_KernelCall, {3, 2, static_cast<int64_t>(glecma_kernel_find("string_concat")), 0, 2});
  s.emit(GLECMA_OP_Mov, {6, 2});
  s.emit(GLECMA_OP_Mov, {7, 2});
  s.emit(GLECMA_OP_KernelCall, {5, 4, static_cast<int64_t>(glecma_kernel_find("string_compare")), 6, 2});
  s.emit(GLECMA_OP_Return, {4});
}

GLECMA_KernelStatus g_status = GLECMA_KSTATUS_DONE;

GLECMA_KernelStatus status_kernel(GLECMA_KernelCall * call) {
  call->result = GLECMA_NO_HANDLE;
  return g_status;
}

}  // namespace

// The list and the two figures the design names.
TEST(Kernels, TheListHasItsRowsAndTheFiguresAreTheDocumentedOnes) {
  EXPECT_EQ(GLECMA_KERNEL_POLL_INTERVAL, 4096u);
  EXPECT_EQ(GLECMA_KERNEL_UNITS_PER_FUEL, 16u);
  EXPECT_EQ(GLECMA_KERNEL_FUEL_PER_POLL, 256u);
  ASSERT_GE(glecma_kernel_count(), 3u);
  for (uint32_t i = 0; i < glecma_kernel_count(); i++) {
    const GLECMA_KernelInfo * k = glecma_kernel_info(i);
    ASSERT_NE(k, nullptr);
    EXPECT_NE(k->fn, nullptr) << k->id;
    EXPECT_EQ(glecma_kernel_find(k->id), i) << k->id;
  }
  EXPECT_EQ(glecma_kernel_find("no_such_kernel"), UINT32_MAX);
  EXPECT_EQ(glecma_kernel_info(glecma_kernel_count()), nullptr);
}

// A kernel's work is polled once for every interval of it, whatever the operand: 2 * 100000 units of concat and of
// compare make forty-eight polls each, and each poll charges the fuel of an interval.
TEST(Kernels, AStringKernelPollsOncePerIntervalAndChargesTheFuelOfItsWork) {
  KRig r;
  Asm s(8);
  concat_then_compare(s);
  GLECMA_Handle record = r.install(s);
  GLECMA_Handle big = string_of_a(r, 100000);
  GRCORE_Outcome outcome;
  ASSERT_EQ(r.run(record, &outcome, big), GRCORE_OK);
  EXPECT_EQ(outcome, GRCORE_OUTCOME_FINISHED);
  EXPECT_EQ(glecma_number_value(r.result()), 0.0);
  GLECMA_InterpStats st = glecma_interp_stats(r.w.agent);
  uint64_t polls = 2u * (200000u / GLECMA_KERNEL_POLL_INTERVAL);
  EXPECT_EQ(st.runtime_polls, polls);
  EXPECT_EQ(grcore_context_fuel_used(r.w.ctx) - st.fuel_charged, polls * GLECMA_KERNEL_FUEL_PER_POLL);
  EXPECT_EQ(glecma_kernel_fuel_for(200000u), (200000u / GLECMA_KERNEL_POLL_INTERVAL) * GLECMA_KERNEL_FUEL_PER_POLL);
}

// An adversarial operand under a tiny fuel scope gets a verdict, and the fuel past the budget is bounded by one
// interval's charge: the kernel stops at the first poll that finds the scope's budget gone.
TEST(Kernels, ATinyFuelScopeEndsTheKernelWithinOneIntervalOfTheBudget) {
  KRig r;
  Asm s(8);
  concat_then_compare(s);
  GLECMA_Handle record = r.install(s);
  GLECMA_Handle big = string_of_a(r, 1000000);
  uint64_t scope = 0;
  ASSERT_EQ(grcore_context_fuel_scope_open(r.w.ctx, 200, GRCORE_SCOPE_POLICY_UNWIND, &scope), GRCORE_OK);
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  GRCORE_Result res = r.run(record, &outcome, big);
  EXPECT_EQ(res, GRCORE_ERR_LIMIT) << "the run was not stopped by the scope";
  uint64_t used = grcore_context_fuel_used(r.w.ctx);
  EXPECT_LE(used, 200u + GLECMA_KERNEL_FUEL_PER_POLL + 16u);
  EXPECT_LE(glecma_interp_stats(r.w.agent).runtime_polls, 8u);
  EXPECT_EQ(glecma_interp_stats(r.w.agent).deferred_pauses, 0u);
}

// A pause the budget votes during a kernel's poll is deferred to the next guest poll: the kernel finishes its
// whole work, the poll counts the deferral, and the pause is taken afterwards.
TEST(Kernels, ACeilingPauseVotedInAKernelIsDeferredNotTaken) {
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(grcore_options_set_fuel(o, 200), GRCORE_OK); };
  KRig r(c);
  Asm s(8);
  concat_then_compare(s);
  GLECMA_Handle record = r.install(s);
  GLECMA_Handle big = string_of_a(r, 100000);
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  ASSERT_EQ(r.run(record, &outcome, big), GRCORE_OK);
  GLECMA_InterpStats st = glecma_interp_stats(r.w.agent);
  EXPECT_EQ(st.runtime_polls, 2u * (200000u / GLECMA_KERNEL_POLL_INTERVAL));
  EXPECT_GT(st.deferred_pauses, 0u);
}

// The string cap is the kernel's own throw, and a status of THREW takes the handler path.
TEST(Kernels, AConcatOverTheCapThrowsARangeError) {
  KRig r;
  Asm s(8);
  concat_then_compare(s);
  GLECMA_Handle record = r.install(s);
  uint64_t cap = glecma_agent_option(r.w.agent, GLECMA_OPTION_STRING_UNITS);
  GLECMA_Handle big = string_of_a(r, static_cast<size_t>(cap / 2u + 1u));
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  GRCORE_Result res = r.run(record, &outcome, big);
  EXPECT_NE(res, GRCORE_OK);
  EXPECT_FALSE(glecma_value_is_undefined(glecma_agent_root(r.w.agent, GLECMA_ROOT_PENDING_EXCEPTION)));
}

// Every status of a kernel is the number a Switch on the raw slot branches on; MORE and NOT_APPLICABLE leave the
// result undefined, and a test kernel is reachable only by a number in the test range.
TEST(Kernels, TheStatusIsTheRawSlotTheSwitchBranchesOn) {
  const uint32_t number = GLECMA_KERNEL_TEST_BASE + 1u;
  for (int status = 0; status <= GLECMA_KSTATUS_NOT_APPLICABLE; status++) {
    if (status == GLECMA_KSTATUS_THREW || status == GLECMA_KSTATUS_RETRY_MEMORY || status == GLECMA_KSTATUS_UNWIND) {
      continue;  // each has its own test: they end or retry the instruction
    }
    KRig r;
    GLECMA_KernelInfo info = {"status", status_kernel, "status_kernel", GLECMA_KCLASS_BOUNDED, GLECMA_KUNIT_NONE, 0,
        0, 0, 0};
    ASSERT_EQ(glecma_kernel_register_test(r.w.agent, number, &info, nullptr), GLECMA_OK);
    g_status = static_cast<GLECMA_KernelStatus>(status);
    Asm s(8);
    s.raw(3);
    int l[6];
    for (int & x : l) {
      x = s.label();
    }
    uint32_t table = s.table({l[0], l[1], l[2], l[3], l[4], l[5]});
    s.emit(GLECMA_OP_Entry);
    s.emit(GLECMA_OP_KernelCall, {3, 2, static_cast<int64_t>(number), 0, 0});
    s.emit(GLECMA_OP_Switch, {3, static_cast<int64_t>(table)});
    for (int i = 0; i < 6; i++) {
      s.bind(l[i]);
      s.emit(GLECMA_OP_LoadInt, {4, 40 + i});
      s.emit(GLECMA_OP_Return, {4});
    }
    GLECMA_Handle record = r.install(s);
    GRCORE_Outcome outcome = GRCORE_OUTCOME_PAUSED;
    ASSERT_EQ(r.run(record, &outcome, GLECMA_NO_HANDLE), GRCORE_OK) << status;
    EXPECT_EQ(glecma_number_value(r.result()), 40.0 + status) << status;
  }
  KRig r;
  EXPECT_EQ(glecma_kernel_register_test(r.w.agent, 5, nullptr, nullptr), GLECMA_ERR_INVALID);
  EXPECT_EQ(glecma_kernel_lookup(r.w.agent, GLECMA_KERNEL_TEST_BASE + 9u), nullptr);
}

// ---- The gate rows: tests/data-kernels.tsv -------------------------------------------------------------------

namespace {

struct Row {
  std::string id, operand;
  uint64_t units = 0, fuel_budget = 0;
};

// The entries of a weak collection's row where each allocation collects: the setup makes an object for each, so its time grows with the square
// of them. Enough to pass the poll interval once, as the row does five times.
constexpr uint64_t kTorturedWeakEntries = 5000;
static_assert(kTorturedWeakEntries > GLECMA_KERNEL_POLL_INTERVAL);

std::vector<Row> rows() {
  std::vector<Row> out;
  std::ifstream file("tests/data-kernels.tsv");
  std::string line;
  while (std::getline(file, line)) {
    if (line.empty() || line[0] == '#' || line.rfind("id\t", 0) == 0) {
      continue;
    }
    std::istringstream f(line);
    Row r;
    std::string a, b;
    std::getline(f, r.id, '\t');
    std::getline(f, r.operand, '\t');
    std::getline(f, a, '\t');
    std::getline(f, b, '\t');
    r.units = std::stoull(a);
    r.fuel_budget = std::stoull(b);
    if (r.operand == "weak_entries" && tortured()) {
      r.units = std::min(r.units, kTorturedWeakEntries);
    }
    out.push_back(r);
  }
  return out;
}

// The id of an operation the dialect calls with %Ordinary: its place in the list.
int64_t ordinary_operation(const std::string & name) {
  static const char * const names[] = {
#define GLECMA_IORDINARY(id, text, arity) text,
#include "interp/internal-ops.def"
#undef GLECMA_IORDINARY
  };
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
    if (name == names[i]) {
      return static_cast<int64_t>(i);
    }
  }
  ADD_FAILURE() << name;
  return -1;
}

// The arguments of a row whose operand is an array or an ArrayBuffer: that object (T), a Number, false (F), undefined (U), a
// walk's list (W), a string (S), a string as long and with the same text as the one key of the collection that is T (K),
// a new, empty Map (E).
const std::vector<const char *> * elements_row(const Row & row) {
  static const std::map<std::string, std::vector<const char *>> list = {
      {"array_next_index", {"T", "1", "4294967294", "W"}},
      {"array_previous_index", {"T", "4294967294", "0", "W"}},
      {"array_join_copy", {"T", "S"}},
      {"array_copy_run", {"T", "0", "T", "0", "50000", "F"}},
      {"array_fill_run", {"T", "0", "7", "50000"}},
      {"arraybuffer_allocate", {"1000000", "U", "T"}},
      {"arraybuffer_resize", {"T", "2000000"}},
      {"arraybuffer_transfer", {"T", "2000000", "U", "T"}},
      {"arraybuffer_copy", {"T", "1", "T", "0", "999999", "0"}},
      {"sharedarraybuffer_allocate", {"1000000", "U", "T"}},
      {"sharedarraybuffer_grow", {"T", "2000000"}},
      {"typedarray_convert", {"T", "1", "T", "0", "999999", "0"}},
      {"typedarray_fill", {"T", "0", "1000000", "7"}},
      {"typedarray_reverse", {"T"}},
      {"typedarray_search", {"T", "7", "0", "1000000", "1"}},
      {"typedarray_sort", {"T"}},
      {"uint8array_to_base64", {"T", "F", "F", "U"}},
      {"uint8array_to_hex", {"T", "U"}},
      {"map_get", {"T", "K"}},
      {"map_has", {"T", "K"}},
      {"map_set", {"T", "K", "1"}},
      {"map_get_or_insert", {"T", "K", "1"}},
      {"map_delete", {"T", "K"}},
      {"map_iterator_next", {"T"}},
      {"set_has", {"T", "K"}},
      {"set_add", {"T", "K"}},
      {"set_delete", {"T", "K"}},
      {"set_iterator_next", {"T"}},
      {"regexp_match", {"T", "K", "0", "U"}},
      {"regexp_match_all", {"T", "K", "0", "0", "U"}},
      {"regexp_static", {"3", "T"}},
      {"collection_copy", {"E", "T", "0"}},
      {"cursor_next", {"T"}},
      {"weakmap_get", {"T", "T"}},
      {"weakmap_has", {"T", "T"}},
      {"weakmap_set", {"T", "T", "1"}},
      {"weakmap_get_or_insert", {"T", "T", "1"}},
      {"weakmap_delete", {"T", "T"}},
      {"weakset_has", {"T", "T"}},
      {"weakset_add", {"T", "T"}},
      {"weakset_delete", {"T", "T"}},
      {"finreg_register", {"T", "T", "U", "T"}},
      {"finreg_unregister", {"T", "T"}},
      {"finreg_take", {"T", "U"}},
      {"json_enter", {"T", "E"}},
  };
  const auto found = list.find(row.id);
  return found == list.end() ? nullptr : &found->second;
}

// The arguments of a text_ or measured_ row: the string repeats `unit` and ends in `last`, and each argument is that string
// again (T), `undefined` (U), null (N), false (F), or the Number of its digits.
struct TextRow {
  const char * kernel;
  char16_t unit, last;
  std::vector<const char *> arguments;
};

const TextRow * text_row(const Row & row) {
  static const std::vector<TextRow> list = {
      {"string_substring", u'a', u'a', {"T", "0", "120000"}},
      {"string_search", u'a', u'a', {"T", "T", "0", "0"}},
      {"string_is_well_formed", u'\u0100', u'\u0100', {"T"}},
      {"string_to_well_formed", u'\u0100', 0xD800, {"T"}},
      {"string_trim", u' ', u' ', {"T", "3"}},
      {"string_repeat", u'a', u'a', {"T", "2"}},
      {"string_pad", u'a', u'a', {"T", "2000000", "T", "U"}},
      {"string_substitute", u'a', u'a', {"T", "T", "T", "U"}},
      {"string_html", u'a', u'a', {"T", "0", "T"}},
      {"string_from_units", 0, 0, {"T", "U"}},
      {"string_split", u'a', u'a', {"T", "T", "100"}},
      {"string_normalize", u'\u00E9', u'\u00E9', {"T", "1", "U"}},
      {"string_case_map", u'\u0100', u'\u0100', {"T", "U", "U"}},
      {"string_collate", u'a', u'a', {"T", "T", "U"}},
      {"uint8array_from_base64", u'A', u'A', {"T", "U", "0", "U", "N", "U"}},
      {"uint8array_from_hex", u'A', u'A', {"T", "U", "N", "U"}},
      {"json_parse", u' ', u'1', {"T", "F", "U"}},
      {"json_quote", u'\u0100', u'\n', {"T"}},
      {"regexp_compile", u'a', u'a', {"T", "Z", "U"}}, // Z: the empty string
      {"regexp_source", u'/', u'/', {"T"}},
      {"regexp_escape", u'a', u'a', {"T"}},
  };
  if (elements_row(row) != nullptr) {
    return nullptr;
  }
  if (row.operand.rfind("text_", 0) != 0 && row.operand.rfind("measured_", 0) != 0) {
    return nullptr;
  }
  for (const TextRow & t : list) {
    if (row.id == t.kernel) {
      return &t;
    }
  }
  ADD_FAILURE() << row.id << " has no arguments here";
  return nullptr;
}

// A kernel called from C, with no work long enough to be stopped.
GLECMA_Handle called(GLECMA_Agent * agent, const char * id, std::vector<GLECMA_Handle> args) {
  GLECMA_KernelCall call = {agent, args.data(), static_cast<uint32_t>(args.size()), GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
  EXPECT_EQ(glecma_kernel_info(glecma_kernel_find(id))->fn(&call), GLECMA_KSTATUS_DONE) << id;
  return call.result;
}

// A Map or a Set: with one key, a string of `units` units (collection_key); or of two and a half times `units` Numbers, of which all from
// the second on, `units` of them, were removed (collection_entries), and then the iterator, or the cursor, that has to pass over those next.
GLECMA_Handle collection_of(KRig & r, const Row & row) {
  GLECMA_Agent * agent = r.w.agent;
  const bool set = row.id.rfind("set_", 0) == 0;
  EXPECT_EQ(glecma_realm_set_current(agent, r.realm, nullptr), GLECMA_OK);
  const auto number = [agent](double v) { return hold(agent, glecma_number(v)); };
  const GLECMA_Handle collection = called(agent, "collection_create", {new_object(agent), number(set ? 1 : 0)});
  GLECMA_Value word = GLECMA_UNDEFINED;
  EXPECT_TRUE(glecma_islot_get(agent, get(agent, collection), set ? GLECMA_ISLOT_SET_DATA : GLECMA_ISLOT_MAP_DATA, &word));
  const GLECMA_Handle table = hold(agent, word), value = set ? GLECMA_NO_HANDLE : number(1);
  GLECMA_MapPlace place{};
  if (row.operand == "collection_key") {
    const GLECMA_Handle key = string_of_a(r, static_cast<size_t>(row.units));
    EXPECT_EQ(glecma_map_table_find(agent, table, key, &place, nullptr, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_map_table_reserve(agent, table, nullptr, nullptr), GLECMA_OK);
    glecma_map_table_append(agent, table, key, value, place.hash);
    return collection;
  }
  for (uint64_t i = 0; i < row.units * 5u / 2u; i++) {
    Scope inner(agent);
    const GLECMA_Handle key = number(static_cast<double>(i));
    EXPECT_EQ(glecma_map_table_find(agent, table, key, &place, nullptr, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_map_table_reserve(agent, table, nullptr, nullptr), GLECMA_OK);
    glecma_map_table_append(agent, table, key, value, place.hash);
  }
  for (uint64_t i = 1; i <= row.units; i++) {
    Scope inner(agent);
    EXPECT_EQ(glecma_map_table_find(agent, table, number(static_cast<double>(i)), &place, nullptr, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_map_table_remove(agent, table, place, nullptr, nullptr), GLECMA_OK);
  }
  EXPECT_EQ(glecma_islot_set(agent, collection, set ? GLECMA_ISLOT_SET_DATA : GLECMA_ISLOT_MAP_DATA, table, nullptr), GLECMA_OK);
  if (row.id == "collection_copy") {
    return collection;
  }
  const bool walk = row.id == "cursor_next";
  const GLECMA_Handle cursor = called(agent, "cursor_open", {collection, number(set ? 1 : 0), number(walk ? 3 : 0)});
  if (walk) {
    (void)called(agent, "cursor_next", {cursor});
    return cursor;
  }
  const GLECMA_Handle iterator = new_object(agent);
  EXPECT_EQ(glecma_islot_set(agent, iterator, set ? GLECMA_ISLOT_SET_ITERATOR : GLECMA_ISLOT_MAP_ITERATOR, cursor, nullptr), GLECMA_OK);
  (void)called(agent, set ? "set_iterator_next" : "map_iterator_next", {iterator});
  return iterator;
}

// The operand a row names: a string of `units` code units (string_pair); a BigInt of `units` bits (bigint); or a
// script function whose source is `units` code units long (script_function), made by running a script that evaluates
// to it.
GLECMA_Handle operand_of(KRig & r, const Row & row) {
  GLECMA_Agent * agent = r.w.agent;
  if (row.operand.rfind("bigint", 0) == 0) {
    std::vector<uint32_t> limbs(static_cast<size_t>(row.units / 32u + 1u), 0xFFFFFFFFu);
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_bigint_from_limbs(agent, false, limbs.data(), limbs.size(), &h, nullptr), GLECMA_OK);
    return h;
  }
  if (row.operand == "bound_chain") {
    // A function bound `units` times with forty arguments each time, the chain bound_unwrap walks: a link is one unit of
    // work and an argument one more, so a chain short enough to build under torture is still past the poll interval.
    GLECMA_Handle f = GLECMA_NO_HANDLE, undef = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_handle_new(agent, GLECMA_UNDEFINED, &f, nullptr), GLECMA_OK);
    GLECMA_Handle proto = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_handle_new(agent, GLECMA_NULL, &proto, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_handle_set(agent, f, GLECMA_NULL), GLECMA_OK);
    GLECMA_Value v = GLECMA_UNDEFINED;
    GLECMA_Handle list = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_slots_new(agent, 40, &list, nullptr), GLECMA_OK);
    for (uint32_t i = 0; i < row.units; i++) {
      EXPECT_EQ(glecma_scope_open(agent, nullptr), GLECMA_OK);
      GLECMA_Handle bound = GLECMA_NO_HANDLE;
      EXPECT_EQ(glecma_bound_function_create(agent, f, undef, list, 0, proto, &bound, nullptr), GLECMA_OK);
      EXPECT_EQ(glecma_handle_get(agent, bound, &v), GLECMA_OK);
      EXPECT_EQ(glecma_handle_set(agent, f, v), GLECMA_OK);
      EXPECT_EQ(glecma_scope_close(agent), GLECMA_OK);
    }
    return f;
  }
  if (row.operand == "measured_regexp_source") {
    // A RegExp object whose pattern is `units` solidi, each of which `source` writes escaped.
    const std::string pattern(static_cast<size_t>(row.units), '/');
    GLECMA_Handle source = GLECMA_NO_HANDLE, flags = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(pattern.data()), pattern.size(), &source, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(""), 0, &flags, nullptr), GLECMA_OK);
    const GLECMA_Handle undefined = hold(agent, GLECMA_UNDEFINED);
    // Of a short pattern, since a compile of the long one would poll, which a call from here has no run for; `source` reads the
    // record's string whatever the program is.
    const GLECMA_Handle program = called(agent, "regexp_compile", {flags, flags, undefined});
    const GLECMA_Handle object = called(agent, "regexp_alloc", {new_object(agent), hold(agent, GLECMA_TRUE)});
    called(agent, "regexp_install", {object, source, flags, program});
    return object;
  }
  if (row.operand == "regexp_match_object") {
    // A RegExp object whose pattern is not in the subject of `units` letters, so a search reads it all.
    GLECMA_Handle pattern = GLECMA_NO_HANDLE, flags = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>("b"), 1, &pattern, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(""), 0, &flags, nullptr), GLECMA_OK);
    const GLECMA_Handle program = called(agent, "regexp_compile", {pattern, flags, hold(agent, GLECMA_UNDEFINED)});
    const GLECMA_Handle object = called(agent, "regexp_alloc", {new_object(agent), hold(agent, GLECMA_TRUE)});
    called(agent, "regexp_install", {object, pattern, flags, program});
    return object;
  }
  if (row.operand == "regexp_match_cell" || row.operand == "regexp_statics") {
    // A finished match of "(a+)" over `units` letters, whose result copies them twice. Written here, since a search that long would
    // poll, which a call from here has no run for.
    GLECMA_Handle pattern = GLECMA_NO_HANDLE, flags = GLECMA_NO_HANDLE, subject = GLECMA_NO_HANDLE;
    const std::string letters(static_cast<size_t>(row.units), 'a');
    EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>("(a+)"), 4, &pattern, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(""), 0, &flags, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(letters.data()), letters.size(), &subject, nullptr),
        GLECMA_OK);
    const GLECMA_Handle program = called(agent, "regexp_compile", {pattern, flags, hold(agent, GLECMA_UNDEFINED)});
    void * cell = nullptr;
    EXPECT_EQ(glecma_alloc(agent, glecma_regexp_match_type(), glecma_regexp_match_size(1), &cell, nullptr), GLECMA_OK);
    auto * m = static_cast<GLECMA_RegexpMatch *>(cell);
    m->groups = 1;
    for (int i = 0; i < 2; i++) {
      glecma_regexp_match_span(m)[2 * i] = 0;
      glecma_regexp_match_span(m)[2 * i + 1] = static_cast<uint32_t>(row.units);
    }
    GLECMA_Value word = GLECMA_UNDEFINED;
    EXPECT_EQ(glecma_handle_get(agent, program, &word), GLECMA_OK);
    glecma_store(agent, m, &m->program, word);
    EXPECT_EQ(glecma_handle_get(agent, subject, &word), GLECMA_OK);
    glecma_store(agent, m, &m->subject, word);
    if (row.operand == "regexp_statics") {
      // The last match of the realm begins a tenth of the way in, so its left context is copied, not shared with the subject.
      EXPECT_EQ(glecma_realm_set_current(agent, r.realm, nullptr), GLECMA_OK);
      glecma_regexp_match_span(m)[0] = static_cast<uint32_t>(row.units / 10u);
      glecma_regexp_match_span(m)[1] = static_cast<uint32_t>(row.units);
      EXPECT_EQ(glecma_realm_regexp_matched(agent, glecma_value_from_cell(GLECMA_TAG_OBJECT, m)), GLECMA_OK);
    }
    return hold(agent, glecma_value_from_cell(GLECMA_TAG_OBJECT, m));
  }
  if (row.operand.rfind("collection_", 0) == 0) {
    return collection_of(r, row);
  }
  if (row.operand == "weak_entries") {
    // A weak collection of `units` objects whose chains are to be made again, as after an image.
    const bool set = row.id.rfind("weakset_", 0) == 0;
    const GLECMA_Handle collection = called(agent, "collection_create", {new_object(agent), hold(agent, glecma_number(set ? 3 : 2))});
    GLECMA_Value word = GLECMA_UNDEFINED;
    EXPECT_TRUE(glecma_islot_get(agent, get(agent, collection), set ? GLECMA_ISLOT_WEAK_SET_DATA : GLECMA_ISLOT_WEAK_MAP_DATA, &word));
    const GLECMA_Handle table = hold(agent, word), value = hold(agent, GLECMA_TRUE);
    GLECMA_Handle keys = GLECMA_NO_HANDLE; // which a collection meanwhile leaves
    EXPECT_EQ(glecma_slots_new(agent, static_cast<uint32_t>(row.units), &keys, nullptr), GLECMA_OK);
    for (uint64_t i = 0; i < row.units; i++) {
      Scope inner(agent);
      const GLECMA_Handle key = new_object(agent);
      EXPECT_EQ(glecma_slots_set(agent, keys, static_cast<uint32_t>(i), get(agent, key)), GLECMA_OK);
      GLECMA_MapPlace place{};
      EXPECT_EQ(glecma_weak_table_find(agent, table, key, &place, nullptr, nullptr), GLECMA_OK);
      EXPECT_EQ(glecma_weak_table_reserve(agent, table, nullptr, nullptr), GLECMA_OK);
      glecma_weak_table_add(agent, table, key, value, place.hash);
    }
    glecma_weak_table_of(agent, get(agent, table))->flags = GLECMA_WEAK_TABLE_STALE;
    EXPECT_EQ(glecma_islot_set(agent, collection, set ? GLECMA_ISLOT_WEAK_SET_DATA : GLECMA_ISLOT_WEAK_MAP_DATA, table, nullptr), GLECMA_OK);
    return collection;
  }
  if (row.operand == "registry_entries") {
    // A registry with `units` records whose chains are to be made again, as after an image.
    const GLECMA_Handle registry = called(agent, "finreg_create", {new_object(agent), new_object(agent), r.realm});
    GLECMA_Value word = GLECMA_UNDEFINED;
    EXPECT_TRUE(glecma_islot_get(agent, get(agent, registry), GLECMA_ISLOT_FINALIZATION_DATA, &word));
    const GLECMA_Handle table = hold(agent, word), none = hold(agent, GLECMA_UNDEFINED);
    for (uint64_t i = 0; i < row.units; i++) {
      EXPECT_EQ(glecma_registry_add(agent, table, registry, none, registry, nullptr, nullptr), GLECMA_OK);
    }
    glecma_registry_of(agent, get(agent, table))->flags = GLECMA_REGISTRY_STALE;
    EXPECT_EQ(glecma_islot_set(agent, registry, GLECMA_ISLOT_FINALIZATION_DATA, table, nullptr), GLECMA_OK);
    return registry;
  }
  if (row.operand == "chain") {
    // The chain of `units` objects around the one that is written next; each is the same, which that one is not.
    const GLECMA_Handle object = new_object(agent), chain = hold(agent, GLECMA_UNDEFINED);
    for (uint64_t i = 0; i < row.units; i++) {
      Scope inner(agent);
      GLECMA_Handle link = GLECMA_NO_HANDLE;
      EXPECT_EQ(glecma_slots_new(agent, 2, &link, nullptr), GLECMA_OK);
      EXPECT_EQ(glecma_slots_set(agent, link, 0, get(agent, object)), GLECMA_OK);
      EXPECT_EQ(glecma_slots_set(agent, link, 1, get(agent, chain)), GLECMA_OK);
      EXPECT_EQ(glecma_handle_set(agent, chain, get(agent, link)), GLECMA_OK);
    }
    return chain;
  }
  if (row.operand == "joining") {
    // `units` joins under way, none of them of the object asked about, all in the frame the run starts with.
    for (uint64_t i = 0; i < row.units; i++) {
      Scope inner(agent);
      GLECMA_Handle link = GLECMA_NO_HANDLE;
      EXPECT_EQ(glecma_slots_new(agent, 3, &link, nullptr), GLECMA_OK);
      EXPECT_EQ(glecma_slots_set(agent, link, 1, glecma_agent_root(agent, GLECMA_ROOT_JOINING)), GLECMA_OK);
      EXPECT_EQ(glecma_slots_set(agent, link, 2, glecma_number(1.0)), GLECMA_OK);
      EXPECT_EQ(glecma_agent_set_root(agent, GLECMA_ROOT_JOINING, get(agent, link)), GLECMA_OK);
    }
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_array_create(agent, 0, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_OK);
    return h;
  }
  if (row.operand.rfind("bytes_", 0) == 0) {
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    GLECMA_BlockAnswer answer = GLECMA_BLOCK_REFUSED;
    const bool shared = row.id.rfind("sharedarraybuffer_", 0) == 0;
    EXPECT_EQ((shared ? glecma_shared_buffer_create : glecma_array_buffer_create)(agent, GLECMA_NO_HANDLE, row.units, row.units * 4u, &h, &answer, nullptr), GLECMA_OK);
    EXPECT_EQ(answer, GLECMA_BLOCK_DONE);
    if (!shared && row.id.rfind("arraybuffer_", 0) != 0) { // a view of all of it
      GLECMA_Handle view = GLECMA_NO_HANDLE;
      EXPECT_EQ(glecma_typed_array_create(agent, GLECMA_NO_HANDLE, GLECMA_KIND_UINT8, h, 0, GLECMA_VIEW_TRACKS, &view, nullptr), GLECMA_OK);
      return view;
    }
    return h;
  }
  if (row.operand == "elements_sparse") {
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_array_create(agent, 0, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_OK);
    for (uint64_t i = 0; i < row.units; i++) {
      Scope inner(agent);
      EXPECT_TRUE(set_value(agent, h, index_key(agent, i * 1000u + 7u), num(agent, 1)));
    }
    return h;
  }
  if (row.operand == "array" || row.operand == "array_and_zero" || row.operand == "argument_list" || elements_row(row) != nullptr) {
    // An array of `units` elements, or the list of that many arguments a call keeps for its rest parameter.
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    if (row.operand == "argument_list") {
      EXPECT_EQ(glecma_slots_new(agent, static_cast<uint32_t>(row.units), &h, nullptr), GLECMA_OK);
      for (uint32_t i = 0; i < row.units; i++) {
        EXPECT_EQ(glecma_slots_set(agent, h, i, glecma_number(1.0)), GLECMA_OK);
      }
      return h;
    }
    EXPECT_EQ(glecma_array_create(agent, 0, GLECMA_NO_HANDLE, &h, nullptr), GLECMA_OK);
    for (uint32_t i = 0; i < row.units; i++) {
      // A scope per element keeps the handles of one append from piling up.
      EXPECT_EQ(glecma_scope_open(agent, nullptr), GLECMA_OK);
      GLECMA_Handle v = GLECMA_NO_HANDLE;
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      EXPECT_EQ(glecma_handle_new(agent, glecma_number(1.0), &v, nullptr), GLECMA_OK);
      EXPECT_EQ(glecma_outcome_prepare(agent, &o, nullptr), GLECMA_OK);
      EXPECT_EQ(glecma_array_append(agent, h, v, false, &o, nullptr), GLECMA_OK);
      EXPECT_EQ(glecma_scope_close(agent), GLECMA_OK);
    }
    return h;
  }
  if (row.operand == "number" || row.operand == "accumulator") {
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_handle_new(agent, glecma_number(5e-324), &h, nullptr), GLECMA_OK);
    return h;
  }
  if (row.operand == "digits") {
    std::string text(static_cast<size_t>(row.units), '9');
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(text.data()), text.size(), &h, nullptr),
        GLECMA_OK);
    return h;
  }
  const TextRow * args = text_row(row);
  if (args != nullptr && args->unit == 0) { // the list of code units string_from_units takes
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_slots_new(agent, static_cast<uint32_t>(row.units), &h, nullptr), GLECMA_OK);
    for (uint32_t i = 0; i < row.units; i++) {
      EXPECT_EQ(glecma_slots_set(agent, h, i, glecma_number(65.0)), GLECMA_OK);
    }
    return h;
  }
  if (args != nullptr) {
    EXPECT_EQ(glecma_realm_set_current(agent, r.realm, nullptr), GLECMA_OK); // whose objects json_parse makes
    std::u16string units(static_cast<size_t>(row.units), args->unit);
    units.back() = args->last;
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_string_from_utf16(agent, reinterpret_cast<const uint16_t *>(units.data()), units.size(), &h, nullptr),
        GLECMA_OK);
    return h;
  }
  if (row.operand != "script_function") {
    return string_of_a(r, static_cast<size_t>(row.units));
  }
  std::string text = "(function f() {/*" + std::string(static_cast<size_t>(row.units), 'a') + "*/})";
  GLECMA_Source * source = nullptr;
  GLECMA_Tree * tree = nullptr;
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  EXPECT_EQ(glecma_source_create_utf8(text.data(), text.size(), nullptr, nullptr, nullptr, &source), GLECMA_OK);
  EXPECT_EQ(glecma_parse(source, &options, nullptr, nullptr, &tree), GLECMA_OK);
  GLECMA_Unit * unit = nullptr;
  EXPECT_EQ(glecma_compile(tree, nullptr, nullptr, nullptr, nullptr, &unit), GLECMA_OK);
  r.held.push_back(unit);
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  EXPECT_EQ(glecma_realm_set_current(agent, r.realm, nullptr), GLECMA_OK);
  GLECMA_Handle record = GLECMA_NO_HANDLE, global = GLECMA_NO_HANDLE, out = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_unit_record_bind(agent, r.realm, unit->identity, unit->ordinal, &record, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_unit_record_install(agent, record, unit, nullptr), GLECMA_OK);
  EXPECT_EQ(glecma_realm_global_object(agent, r.realm, &global, nullptr), GLECMA_OK);
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  EXPECT_EQ(r.run(record, &outcome, global), GRCORE_OK);
  EXPECT_EQ(glecma_handle_new(agent, r.result(), &out, nullptr), GLECMA_OK);
  return out;
}

// The unit of one row: the kernel called with `arity` copies of `this` (a compare or an equal of a string with
// itself reads every unit), the status switched away and the result returned. A BigInt kernel's first operand is its
// operator, multiply (which is bitwise not of one) or add, or a width; an incremental kernel's last is its progress, and
// it is called again while it answers MORE, by the loop the compiler makes for it.
void row_unit(Asm & s, uint32_t number, const Row & row) {
  const GLECMA_KernelInfo * info = glecma_kernel_info(number);
  const uint32_t arity = info->arity;
  s.raw(8);
  s.emit(GLECMA_OP_Entry);
  const std::vector<const char *> * elements = elements_row(row);
  EXPECT_TRUE(elements == nullptr || elements->size() == arity) << row.id;
  for (uint32_t i = 0; elements != nullptr && i < arity; i++) {
    const char * a = (*elements)[i];
    const int64_t slot = static_cast<int64_t>(i);
    if (a[0] == 'T') {
      s.emit(GLECMA_OP_LoadThis, {slot});
    } else if (a[0] == 'F') {
      s.emit(GLECMA_OP_LoadFalse, {slot});
    } else if (a[0] == 'U') {
      s.emit(GLECMA_OP_LoadUndefined, {slot});
    } else if (a[0] == 'S') {
      s.emit(GLECMA_OP_LoadConst, {slot, static_cast<int64_t>(s.string("ab"))});
    } else if (a[0] == 'E') {
      s.emit(GLECMA_OP_NewObject, {slot, static_cast<int64_t>(s.site(GLECMA_SITE_LITERAL))});
      s.emit(GLECMA_OP_LoadInt, {slot + 1, 0}, 4);
      s.emit(GLECMA_OP_KernelCall, {8, slot, static_cast<int64_t>(glecma_kernel_find("collection_create")), slot, 2});
    } else if (a[0] == 'K') {
      s.emit(GLECMA_OP_LoadConst, {slot, static_cast<int64_t>(s.string(std::string(static_cast<size_t>(row.units), 'a').c_str()))});
    } else if (a[0] == 'W') {
      s.emit(GLECMA_OP_LoadInt, {slot, 3}, 4);
      s.emit(GLECMA_OP_IntrinsicOrdinary, {slot, ordinary_operation("KeyList"), slot, 1});
    } else {
      s.emit(GLECMA_OP_LoadInt, {slot, std::stoll(a) > INT32_MAX ? INT32_MAX : std::stoll(a)}, 4);
    }
  }
  const TextRow * text = text_row(row);
  EXPECT_TRUE(text == nullptr || text->arguments.size() == arity) << row.id;
  for (uint32_t i = 0; text != nullptr && i < arity; i++) {
    const char * a = text->arguments[i];
    if (a[0] == 'T') {
      s.emit(GLECMA_OP_LoadThis, {static_cast<int64_t>(i)});
    } else if (a[0] == 'U') {
      s.emit(GLECMA_OP_LoadUndefined, {static_cast<int64_t>(i)});
    } else if (a[0] == 'F') {
      s.emit(GLECMA_OP_LoadFalse, {static_cast<int64_t>(i)});
    } else if (a[0] == 'N') {
      s.emit(GLECMA_OP_LoadNull, {static_cast<int64_t>(i)});
    } else if (a[0] == 'Z') {
      s.emit(GLECMA_OP_LoadConst, {static_cast<int64_t>(i), static_cast<int64_t>(s.string(""))});
    } else {
      s.emit(GLECMA_OP_LoadInt, {static_cast<int64_t>(i), std::stoll(a)}, 4);
    }
  }
  for (uint32_t i = 0; text == nullptr && elements == nullptr && i < arity; i++) {
    const int64_t first = row.operand == "bigint_op" ? 2 : row.operand == "bigint_width" ? static_cast<int64_t>(row.units) : 0;
    if (i == 0 && row.operand.rfind("bigint_", 0) == 0) {
      s.emit(GLECMA_OP_LoadInt, {0, first}, 4);
    } else if (i + 1u == arity && info->kind == GLECMA_KCLASS_INCREMENTAL) {
      s.emit(GLECMA_OP_LoadUndefined, {static_cast<int64_t>(i)});
    } else if (i == 0 && row.operand == "accumulator") {
      s.emit(GLECMA_OP_LoadUndefined, {0});
    } else if (i == 1 && row.operand == "array_and_zero") {
      s.emit(GLECMA_OP_LoadInt, {1, 0}, 4);
    } else if (i == 1 && (row.operand == "number" || row.operand == "digits")) {
      s.emit(GLECMA_OP_LoadInt, {1, row.operand == "digits" ? 10 : static_cast<int64_t>(row.units)}, 4);
    } else {
      s.emit(GLECMA_OP_LoadThis, {static_cast<int64_t>(i)});
    }
  }
  const int head = s.label(), more = s.label(), done = s.label();
  s.bind(head);
  s.emit(GLECMA_OP_KernelCall, {8, 9, static_cast<int64_t>(number), 0, static_cast<int64_t>(arity)});
  if (info->kind == GLECMA_KCLASS_INCREMENTAL) {
    s.emit(GLECMA_OP_Switch, {8, static_cast<int64_t>(s.table({done, done, done, done, more, done}))});
    s.bind(more);
    s.emit(GLECMA_OP_Mov, {static_cast<int64_t>(arity) - 1, 9});
    s.emit(GLECMA_OP_JumpLoop, {head});
  }
  s.bind(done);
  s.emit(GLECMA_OP_Return, {9});
}

// The rows in parts, each a test of its own, so that the arms of a long run can share them. Neighbors, which are often as long as each other, are in
// different parts; every row is in one.
constexpr size_t kRowParts = 16;
std::vector<Row> part_of_rows(size_t part) {
  const std::vector<Row> all = rows();
  std::vector<Row> out;
  for (size_t i = part; i < all.size(); i += kRowParts) {
    out.push_back(all[i]);
  }
  EXPECT_FALSE(out.empty());
  return out;
}

class KernelRows : public ::testing::TestWithParam<size_t> {};
INSTANTIATE_TEST_SUITE_P(Part, KernelRows, ::testing::Range(size_t{0}, kRowParts));

}  // namespace

// Every kernel has a row and every row a kernel (the check-kernels script also gates this on the source tree).
TEST(Kernels, EveryKernelHasARowAndEveryRowAKernel) {
  std::vector<Row> r = rows();
  EXPECT_EQ(r.size(), glecma_kernel_count());
  for (const Row & row : r) {
    EXPECT_NE(glecma_kernel_find(row.id.c_str()), UINT32_MAX) << row.id;
  }
  for (uint32_t i = 0; i < glecma_kernel_count(); i++) {
    bool found = false;
    for (const Row & row : r) {
      found = found || row.id == glecma_kernel_info(i)->id;
    }
    EXPECT_TRUE(found) << glecma_kernel_info(i)->id;
  }
}

// Each row, under a tiny fuel scope: a verdict, and the fuel charged past the scope's budget at most one
// interval's worth, however many units the operand has.
TEST_P(KernelRows, EachGivesAVerdictUnderATinyFuelScope) {
  for (const Row & row : part_of_rows(GetParam())) {
    uint32_t number = glecma_kernel_find(row.id.c_str());
    ASSERT_NE(number, UINT32_MAX) << row.id;
    const GLECMA_KernelInfo * info = glecma_kernel_info(number);
    KRig r;
    Asm s(10);
    row_unit(s, number, row);
    GLECMA_Handle record = r.install(s);
    GLECMA_Handle big = operand_of(r, row);
    uint64_t scope = 0;
    ASSERT_EQ(grcore_context_fuel_scope_open(r.w.ctx, row.fuel_budget, GRCORE_SCOPE_POLICY_UNWIND, &scope), GRCORE_OK);
    GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
    GRCORE_Result res = r.run(record, &outcome, big);
    uint64_t used = grcore_context_fuel_used(r.w.ctx);
    if (row.operand == "sleeper") {
      EXPECT_EQ(res, GRCORE_OK) << row.id << ": it did work";
    } else if (info->kind != GLECMA_KCLASS_BOUNDED) {
      EXPECT_EQ(res, GRCORE_ERR_LIMIT) << row.id << ": not stopped by the scope";
      EXPECT_LE(used, row.fuel_budget + GLECMA_KERNEL_FUEL_PER_POLL + 16u) << row.id;
    }
    EXPECT_LE(glecma_interp_stats(r.w.agent).runtime_polls, row.fuel_budget / GLECMA_KERNEL_FUEL_PER_POLL + 2u)
        << row.id;
  }
}

// Each row under a memory budget below what is held: a verdict, and nothing allocated (the kernel is refused,
// changes nothing, and the allocation poll decides).
TEST_P(KernelRows, EachGivesAVerdictUnderASmallMemoryBudget) {
  for (const Row & row : part_of_rows(GetParam())) {
    uint32_t number = glecma_kernel_find(row.id.c_str());
    ASSERT_NE(number, UINT32_MAX) << row.id;
    const GLECMA_KernelInfo * info = glecma_kernel_info(number);
    if ((info->effects & GLECMA_EFFECT_ALLOC) == 0) {
      continue;  // a kernel that does not allocate has no memory refusal to take
    }
    if (row.units < 4096 || row.operand == "string_key" || row.id == "string_trim" || row.id == "string_to_key" ||
        row.id == "array_truncate" || row.id == "array_join_enter" || row.id == "array_copy_run" || row.id == "array_fill_run" ||
        row.id == "arraybuffer_copy" || row.id.rfind("typedarray_", 0) == 0 || row.id.rfind("sharedarraybuffer_", 0) == 0 ||
        row.operand == "collection_key" || row.operand == "weak_entries" || row.operand == "registry_entries" ||
        row.id == "json_parse" || row.id == "json_enter" || row.id == "cursor_next" || row.id == "map_iterator_next" || row.id == "set_iterator_next") {
      // A kernel whose allocation is one small fixed object (units below the budget; the link of a join; the empty string trim makes of white
      // space; the state of a reader and a string it did not come to; an atom table's first build; a shape whose `length` is not writable; none, for a run over places or
      // bytes that are there; pages of a region, which its cluster pays for) is not refused by a budget
      // sized for the large operands; its refusal is taken by the allocation-failure sweeps of the built-ins that
      // call it.
      continue;
    }
    KRig r;
    Asm s(10);
    row_unit(s, number, row);
    GLECMA_Handle record = r.install(s);
    GLECMA_Handle big = operand_of(r, row);
    uint64_t refusals = grcore_context_memory_refusals(r.w.ctx);
    ASSERT_EQ(glecma_run_prepare_script(r.w.agent, record, big, nullptr), GLECMA_OK);
    ASSERT_EQ(grcore_context_set_memory_bytes(r.w.ctx, 4096), GRCORE_OK);
    GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
    GRCORE_Result res = grcore_run(r.w.ctx, glecma_agent_entry, r.w.agent, &outcome);
    EXPECT_TRUE(res != GRCORE_OK || outcome != GRCORE_OUTCOME_FINISHED) << row.id << ": not stopped";
    EXPECT_GT(grcore_context_memory_refusals(r.w.ctx), refusals) << row.id;
    if (row.operand.rfind("measured_", 0) != 0) {
      EXPECT_EQ(glecma_interp_stats(r.w.agent).runtime_polls, 0u) << row.id << ": work before the refusal";
    }
  }
}

// A kernel that answers it was refused has changed nothing, since it is run again from its first step. A run of elements that
// is refused after some of them were written so answers how many those are, and one refused before that is run again.
TEST(Kernels, ARunRefusedPartWayAnswersHowFarItCame) {
  KRig r;
  GLECMA_Agent * agent = r.w.agent;
  const GLECMA_KernelInfo * info = glecma_kernel_info(glecma_kernel_find("array_fill_run"));
  GLECMA_Handle target = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_array_create(agent, 0, GLECMA_NO_HANDLE, &target, nullptr), GLECMA_OK);
  GLECMA_Outcome made{};
  ASSERT_EQ(glecma_op_create_data_property(agent, target, index_key(agent, 0), hold(agent, glecma_number(7.0)), &made, nullptr), GLECMA_OK);
  // Fewer elements than the work between two polls: nothing runs here that a poll could stop.
  const auto fill = [&](uint32_t to, uint32_t count, bool refuse, GLECMA_KernelCall & call) {
    GLECMA_Handle args[4] = {target, hold(agent, glecma_number(to)), hold(agent, glecma_number(7.0)), hold(agent, glecma_number(count))};
    call = {agent, args, 4, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
    EXPECT_EQ(glecma_agent_set_alloc_fault(agent, refuse ? GLECMA_FAULT_OOM : GLECMA_FAULT_NONE, refuse ? 1 : 0), GLECMA_OK);
    const GLECMA_KernelStatus status = info->fn(&call);
    EXPECT_EQ(glecma_agent_set_alloc_fault(agent, GLECMA_FAULT_NONE, 0), GLECMA_OK);
    return status;
  };
  GLECMA_KernelCall call{};
  ASSERT_EQ(fill(1, 499, false, call), GLECMA_KSTATUS_DONE);
  ASSERT_EQ(glecma_elements_stats(get(agent, target)).length, 500u);
  EXPECT_EQ(fill(500, 3000, true, call), GLECMA_KSTATUS_RETRY_MEMORY);
  EXPECT_EQ(glecma_elements_stats(get(agent, target)).length, 500u);
  ASSERT_EQ(fill(0, 3000, true, call), GLECMA_KSTATUS_DONE);
  EXPECT_EQ(glecma_number_value(get(agent, call.result)), 500.0);
  EXPECT_EQ(glecma_elements_stats(get(agent, target)).length, 500u);
  ASSERT_EQ(fill(500, 2500, false, call), GLECMA_KSTATUS_DONE);
  EXPECT_EQ(glecma_elements_stats(get(agent, target)).length, 3000u);
}

// The kernels of String over text as long as the default string_units allows: each stops inside the bound the design states
// however much is left. The text is U+0000 throughout, which the heap makes without touching its pages.
TEST(Kernels, AStringKernelStopsWithinItsBoundOnTextAtTheCap) {
  for (const Row & row : rows()) {
    if (text_row(row) == nullptr || row.id == "string_from_units" || row.id == "string_trim" || row.id == "string_repeat" ||
        row.id == "string_pad" || row.id == "string_html" || row.id == "json_parse" || // U+0000 is no JSON
        row.id.rfind("uint8array_", 0) == 0 || row.id == "regexp_compile" || row.id == "regexp_source") {
      continue; // a list, or a result past the cap or text of its own, or (a pattern) refused unread past its own cap
    }
    const bool wide = row.id == "string_is_well_formed" || row.id == "string_to_well_formed" || row.id == "string_case_map" ||
        row.id == "string_normalize";
    if (wide && sizeof(void *) < 8) {
      continue;
    }
    const uint32_t number = glecma_kernel_find(row.id.c_str());
    ASSERT_NE(number, UINT32_MAX) << row.id;
    KRig r;
    Asm s(10);
    row_unit(s, number, row);
    GLECMA_Handle record = r.install(s), big = GLECMA_NO_HANDLE;
    // Where a collection moves everything it would write gigabytes at each, which says nothing of the kernel: 4,096 intervals do there.
    const uint64_t cap = tortured() ? UINT64_C(1) << 24 : glecma_agent_option(r.w.agent, GLECMA_OPTION_STRING_UNITS);
    ASSERT_EQ(glecma_agent_option(r.w.agent, GLECMA_OPTION_STRING_UNITS), (UINT64_C(1) << 30) - 1u);
    ASSERT_EQ(glecma_string_new_space(r.w.agent, static_cast<size_t>(cap), wide, &big, nullptr), GLECMA_OK) << row.id;
    uint64_t scope = 0;
    ASSERT_EQ(grcore_context_fuel_scope_open(r.w.ctx, row.fuel_budget, GRCORE_SCOPE_POLICY_UNWIND, &scope), GRCORE_OK);
    GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
    const GRCORE_Result res = r.run(record, &outcome, big);
    EXPECT_EQ(res, GRCORE_ERR_LIMIT) << row.id << ": not stopped by the scope";
    EXPECT_LE(grcore_context_fuel_used(r.w.ctx),
        row.fuel_budget + GLECMA_KERNEL_INCREMENT_UNITS_BOUND / GLECMA_KERNEL_UNITS_PER_FUEL + 16u) << row.id;
  }
}

// One call of a kernel that works in increments does at most the work its bound states, however long the text, in each of
// the ways it can work: text of bytes and of sixteen bits, that is mapped and that is not, and characters that must be
// held together because they are put in order.
TEST(Kernels, OneCallOnAStringDoesAtMostTheStatedWork) {
  World w;
  Scope scope(w.agent);
  ASSERT_EQ(glecma_interp_setup(w.agent, nullptr), GLECMA_OK);
  const size_t n = tortured() ? 20000 : 300000;
  const auto text = [&](char16_t even, char16_t odd) {
    std::u16string s(n, even);
    for (size_t i = 1; i < n; i += 2) {
      s[i] = odd;
    }
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_string_from_utf16(w.agent, reinterpret_cast<const uint16_t *>(s.data()), n, &h, nullptr), GLECMA_OK);
    return h;
  };
  const GLECMA_Handle texts[] = {text(u'a', u'B'), text(u'a', 0xE9), text(0x3B1, 0x3A3), text(u'a', 0x301), text(0x315, 0x300),
      text(0xD83D, 0xDE00), text(0xD800, 0xD800)};
  const auto check = [&](const char * id, GLECMA_Handle first, GLECMA_Value second) {
    const GLECMA_KernelInfo * info = glecma_kernel_info(glecma_kernel_find(id));
    Scope inner(w.agent);
    GLECMA_Handle args[3] = {first, hold(w.agent, second), hold(w.agent, GLECMA_UNDEFINED)};
    ASSERT_EQ(info->arity, 3u) << id;
    uint64_t calls = 0, most = 0;
    for (GLECMA_KernelStatus status = GLECMA_KSTATUS_MORE; status == GLECMA_KSTATUS_MORE; calls++) {
      Scope step(w.agent);
      GLECMA_KernelCall call = {w.agent, args, 3, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
      status = info->fn(&call);
      ASSERT_TRUE(status == GLECMA_KSTATUS_MORE || status == GLECMA_KSTATUS_DONE) << id;
      most = std::max(most, call.work_total);
      ASSERT_EQ(glecma_handle_set(w.agent, args[2], get(w.agent, call.result)), GLECMA_OK);
    }
    EXPECT_LE(most, static_cast<uint64_t>(GLECMA_KERNEL_INCREMENT_UNITS_BOUND)) << id;
    EXPECT_GE(calls, n / GLECMA_KERNEL_INCREMENT_UNITS_BOUND) << id;
  };
  for (GLECMA_Handle t : texts) {
    check("string_case_map", t, GLECMA_TRUE);
    check("string_case_map", t, GLECMA_FALSE);
    check("string_normalize", t, glecma_number(3.0)); // NFKD
    GLECMA_Handle other = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_string_substring(w.agent, t, 0, static_cast<uint32_t>(n - 2), &other, nullptr), GLECMA_OK);
    check("string_collate", t, get(w.agent, other));
  }
  // JSON text: a string with escapes and without, a numeral, and many small things.
  std::string json[] = {std::string(n, 'x'), "", std::string(n, '7'), "", std::string(n, ' ')};
  json[0] = '"' + json[0] + '"';
  json[4] += "1";
  for (json[1] = "\""; json[1].size() < n; json[1] += "ab\\u0100") {
  }
  json[1] += '"';
  for (json[3] = "[0"; json[3].size() < n; json[3] += ",{\"a\":[]},\"b\",true") {
  }
  json[3] += ']';
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_set_current(w.agent, realm, nullptr), GLECMA_OK);
  for (const std::string & source : json) {
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    ASSERT_EQ(glecma_string_from_latin1(w.agent, reinterpret_cast<const uint8_t *>(source.data()), source.size(), &h, nullptr), GLECMA_OK);
    check("json_parse", h, GLECMA_FALSE);
    check("json_parse", h, GLECMA_TRUE);
  }
  check("string_normalize", texts[2], glecma_number(0.0));
  check("string_normalize", texts[4], glecma_number(2.0));
}

// string_code_point_at(string, index): the code point at the index as a string (clause 11.1.4).
TEST(Kernels, TheCodePointAtAnIndexIsItsOneOrTwoUnits) {
  KRig r;
  GLECMA_Agent * agent = r.w.agent;
  const uint16_t units[] = {'a', 0xD83D, 0xDE00, 0xD800, 'b', 0xDC00, 0xD801};
  const uint32_t n = sizeof(units) / sizeof(units[0]);
  GLECMA_Handle text;
  ASSERT_EQ(glecma_string_from_utf16(agent, units, n, &text, nullptr), GLECMA_OK);
  const struct {
    double index;
    std::vector<uint16_t> want;
  } rows[] = {{0, {'a'}}, {1, {0xD83D, 0xDE00}}, {2, {0xDE00}}, {3, {0xD800}}, {4, {'b'}}, {5, {0xDC00}}, {6, {0xD801}}, {1.5, {0xD83D, 0xDE00}},
      {-1, {}}, {static_cast<double>(n), {}}};
  for (const auto & row : rows) {
    const GLECMA_Value got = get(agent, called(agent, "string_code_point_at", {text, hold(agent, glecma_number(row.index))}));
    ASSERT_TRUE(glecma_value_is_string(got));
    std::vector<uint16_t> have;
    for (uint32_t i = 0; i < glecma_string_value_length(got); i++) {
      have.push_back(glecma_string_value_unit_at(got, i));
    }
    EXPECT_EQ(have, row.want) << row.index;
  }
  const GLECMA_Value none = get(agent, called(agent, "string_code_point_at", {hold(agent, GLECMA_NULL), hold(agent, glecma_number(0))}));
  EXPECT_EQ(glecma_string_value_length(none), 0u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
