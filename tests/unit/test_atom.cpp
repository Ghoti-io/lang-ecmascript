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

// Atoms, the atom table and the hash seed: interning by content, the weak
// table read only through the heap's weak-read entry (and the poison arm that
// catches a plain load), collection of an atom nothing reaches, the lifetime
// hint, the seed's draw and the host's override, the flooding tests, and the
// rehash that changes no lookup and no order. Every suite here uses the
// fixture, so the torture gates run it again with a collection, a move or a
// marking step at every GC point.

#include "../agent_fixture.h"

#include "agent/agent_internal.h"
#include "key/key_internal.h"
#include "string/str.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/weak.h>

#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace glecma_test;

// The hash seed a master seed of 0x0123456789ABCDEF gives, and the hash of
// "prototype" under it: the draw and the hash are fixed functions, so these
// are the same on every run and every target.
#define GLECMA_TEST_PINNED_SEED UINT64_C(152146917109625782)
#define GLECMA_TEST_PINNED_HASH UINT32_C(1493037485)

namespace {

// Whether a torture mode is on: a test that makes a million objects makes
// fewer under one, where every allocation collects.
bool tortured() {
  return env_on("GRHEAP_TORTURE") || env_on("GRHEAP_MARK_TORTURE");
}

GLECMA_Value atom(GLECMA_Agent * agent, const std::string & name) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_atom_from_latin1(agent, reinterpret_cast<const uint8_t *>(name.data()), name.size(), &h, &f),
      GLECMA_OK)
      << (f.message ? f.message : "");
  return get(agent, h);
}

GLECMA_Handle atom_h(GLECMA_Agent * agent, const std::string & name) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_atom_from_latin1(agent, reinterpret_cast<const uint8_t *>(name.data()), name.size(), &h, nullptr),
      GLECMA_OK);
  return h;
}

GLECMA_Handle atom16_h(GLECMA_Agent * agent, const std::u16string & name) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_atom_from_utf16(agent, reinterpret_cast<const uint16_t *>(name.data()), name.size(), &h, nullptr),
      GLECMA_OK);
  return h;
}

GLECMA_Handle string16(GLECMA_Agent * agent, const std::u16string & text) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_utf16(agent, reinterpret_cast<const uint16_t *>(text.data()), text.size(), &h, nullptr),
      GLECMA_OK);
  return h;
}

std::u16string units_of(GLECMA_Value s) {
  std::u16string out;
  for (uint32_t i = 0; i < glecma_string_value_length(s); i++) {
    out.push_back(static_cast<char16_t>(glecma_string_value_unit_at(s, i)));
  }
  return out;
}

// The forms strings are made in, restored when the block ends.
struct Form {
  bool was;
  explicit Form(bool latin1) : was(glecma_string_latin1_form()) { glecma_string_set_latin1_form(latin1); }
  ~Form() { glecma_string_set_latin1_form(was); }
  Form(const Form &) = delete;
  Form & operator=(const Form &) = delete;
};

struct HeapState {
  uint64_t live_objects;
  uint32_t depth;
  uint64_t atoms;
  uint64_t seed;
  bool operator==(const HeapState & o) const {
    return live_objects == o.live_objects && depth == o.depth && atoms == o.atoms && seed == o.seed;
  }
  static HeapState of(const World & w) {
    return {w.stats().live_objects, glecma_scope_depth(w.agent), glecma_atom_count(w.agent),
        glecma_agent_hash_seed(w.agent)};
  }
};

std::string name_of(uint64_t i) {
  return "name" + std::to_string(i);
}

}  // namespace

/* ---- The heap types -------------------------------------------------------------- */

TEST(AtomTypes, TheTableIsAWeakArrayOfEncodedWordsAndEveryTypeNamesTheCodec) {
  const GRHEAP_Type * table = glecma_atom_table_type();
  ASSERT_TRUE(grheap_type_valid(table));
  ASSERT_NE(table->weak, nullptr);
  EXPECT_EQ(table->weak->kind, GRHEAP_WEAK_ARRAY) << "one weak array, not a weak cell per atom";
  EXPECT_TRUE(table->weak->encoded) << "the slots hold value words";
  EXPECT_EQ(table->weak->target_offset, GLECMA_ATOM_TABLE_SLOTS);
  EXPECT_NE(table->weak->cleared, nullptr) << "the table counts its atoms from the heap's cleared report";
  EXPECT_EQ(table->trace, nullptr) << "the heap handles the weak slots; the header is plain data";
  for (const GRHEAP_Type * t : {table, glecma_hash_index_type(), glecma_record_type()}) {
    EXPECT_TRUE(grheap_type_valid(t));
    EXPECT_EQ(t->codec, &glecma_value_codec) << t->name;
    EXPECT_NE(t->snapshot, nullptr) << t->name;
    EXPECT_NE(t->restore, nullptr) << t->name;
  }
}

/* ---- Interning -------------------------------------------------------------------- */

// Equal code units give one atom, whatever they were made from and in either
// form; different units give different atoms.
TEST(AtomIntern, EqualUnitsGiveOneAtomAndDifferentUnitsDifferentAtoms) {
  for (bool latin1 : {true, false}) {
    Form form(latin1);
    World w;
    Scope scope(w.agent);
    // Every word is read from its handle at the comparison: under the
    // relocation torture an atom moves at every GC point, and a word kept in
    // a C variable across one names where it was.
    GLECMA_Handle length = atom_h(w.agent, "length");
    EXPECT_TRUE(glecma_value_is_atom(w.agent, get(w.agent, length)));
    GLECMA_Handle again = atom_h(w.agent, "length");
    EXPECT_EQ(get(w.agent, again), get(w.agent, length));
    GLECMA_Handle wide = atom16_h(w.agent, u"length");
    EXPECT_EQ(get(w.agent, wide), get(w.agent, length));
    for (const char * other : {"Length", "lengt", "length ", ""}) {
      GLECMA_Handle h = atom_h(w.agent, other);
      EXPECT_NE(get(w.agent, h), get(w.agent, length)) << other;
    }
    GLECMA_Handle empty = atom_h(w.agent, "");
    GLECMA_Handle empty16 = atom16_h(w.agent, u"");
    EXPECT_EQ(get(w.agent, empty16), get(w.agent, empty));
    // NUL, a lone surrogate and an astral pair are code units like any other.
    std::u16string odd(u"a\0b", 3);
    odd.push_back(static_cast<char16_t>(0xD800));
    odd += u"\U0001F600";
    GLECMA_Handle o = atom16_h(w.agent, odd);
    EXPECT_EQ(units_of(get(w.agent, o)), odd);
    GLECMA_Handle o2 = atom16_h(w.agent, odd);
    EXPECT_EQ(get(w.agent, o2), get(w.agent, o));
    // A string with the units: its atom is the existing one, and an atom's
    // atom is itself.
    GLECMA_Handle s = string16(w.agent, u"length");
    EXPECT_FALSE(glecma_value_is_atom(w.agent, get(w.agent, s))) << "a string made as a string is not an atom";
    GLECMA_Handle a;
    ASSERT_EQ(glecma_atom_from_string(w.agent, s, &a, nullptr), GLECMA_OK);
    EXPECT_EQ(get(w.agent, a), get(w.agent, length));
    ASSERT_EQ(glecma_atom_from_string(w.agent, a, &a, nullptr), GLECMA_OK);
    EXPECT_EQ(get(w.agent, a), get(w.agent, length));
  }
}

// A string whose units have no atom yet becomes the atom itself: no copy.
TEST(AtomIntern, AStringWithNoAtomBecomesTheAtom) {
  World w;
  Scope scope(w.agent);
  GLECMA_Handle s = string16(w.agent, u"fresh");
  GLECMA_Value before = get(w.agent, s);
  GLECMA_Handle a;
  ASSERT_EQ(glecma_atom_from_string(w.agent, s, &a, nullptr), GLECMA_OK);
  EXPECT_EQ(get(w.agent, a), get(w.agent, s)) << "the string itself is the atom";
  EXPECT_TRUE(glecma_value_is_atom(w.agent, get(w.agent, s)));
  if (!tortured()) {
    EXPECT_EQ(get(w.agent, s), before) << "nothing moved it in a steady heap";
  }
  EXPECT_EQ(atom(w.agent, "fresh"), get(w.agent, a));
}

// In parts that report their work, a string is given the same atom: its own when it has none, the table's when an equal
// string is one, and never the atom of another text that has its hash and its length. A caller that stops it changes
// nothing, whether it stops the hash or the comparison.
TEST(AtomIntern, InPartsAStringIsGivenTheSameAtom) {
  const uint64_t seed = UINT64_C(0x0F0F0F0F12345678);
  std::map<uint32_t, std::string> seen;
  std::vector<std::pair<std::string, std::string>> pairs;
  for (uint32_t i = 100000; i < 1000000 && pairs.size() < 3; i++) {
    const std::string n = "k" + std::to_string(i);
    const auto [at, fresh] = seen.emplace(glecma_string_hash_latin1(seed, reinterpret_cast<const uint8_t *>(n.data()), n.size()), n);
    if (!fresh) {
      pairs.emplace_back(at->second, n);
    }
  }
  ASSERT_EQ(pairs.size(), 3u);
  WorldConfig c;
  c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set_hash_seed(o, UINT64_C(0x0F0F0F0F12345678)), GLECMA_OK); };
  World w(c);
  Scope scope(w.agent);
  struct Stop {
    uint64_t units = 0, stop_at = UINT64_MAX;
    static bool take(void * context, uint64_t n) {
      Stop * s = static_cast<Stop *>(context);
      s->units += n;
      return s->units < s->stop_at;
    }
  };
  const auto intern = [&](GLECMA_Handle s, uint64_t stop_at, GLECMA_Handle * out, uint64_t * units) {
    Stop stop;
    stop.stop_at = stop_at;
    GLECMA_WorkPoll poll = {Stop::take, &stop, false};
    const GLECMA_Result r = glecma_atom_from_string_polled(w.agent, s, out, &poll, nullptr);
    EXPECT_EQ(poll.aborted, r != GLECMA_OK);
    *units = stop.units;
    return r;
  };
  uint64_t units = 0;
  for (const auto & [a, b] : pairs) {
    GLECMA_Handle one = GLECMA_NO_HANDLE, two = GLECMA_NO_HANDLE, again = GLECMA_NO_HANDLE;
    ASSERT_EQ(intern(string16(w.agent, std::u16string(a.begin(), a.end())), UINT64_MAX, &one, &units), GLECMA_OK);
    ASSERT_EQ(intern(string16(w.agent, std::u16string(b.begin(), b.end())), UINT64_MAX, &two, &units), GLECMA_OK);
    EXPECT_NE(get(w.agent, one), get(w.agent, two)) << a << " and " << b;
    ASSERT_EQ(intern(string16(w.agent, std::u16string(b.begin(), b.end())), UINT64_MAX, &again, &units), GLECMA_OK);
    EXPECT_EQ(get(w.agent, again), get(w.agent, two)) << b;
    EXPECT_EQ(atom(w.agent, a), get(w.agent, one));
  }
  std::u16string text(20000, u'q');
  GLECMA_Handle first = string16(w.agent, text), second = string16(w.agent, text), out = GLECMA_NO_HANDLE;
  EXPECT_EQ(intern(first, 9000, &out, &units), GLECMA_ERR_LIMIT) << "stopped in the hash";
  EXPECT_LE(units, 9000u + 4096u);
  EXPECT_FALSE(glecma_value_is_atom(w.agent, get(w.agent, first)));
  ASSERT_EQ(intern(first, UINT64_MAX, &out, &units), GLECMA_OK);
  EXPECT_EQ(units, 20000u);
  EXPECT_EQ(get(w.agent, out), get(w.agent, first));
  EXPECT_EQ(intern(second, 30000, &out, &units), GLECMA_ERR_LIMIT) << "stopped in the comparison";
  EXPECT_FALSE(glecma_value_is_atom(w.agent, get(w.agent, second)));
  ASSERT_EQ(intern(second, UINT64_MAX, &out, &units), GLECMA_OK);
  EXPECT_EQ(units, 20000u) << "its hash was kept";
  EXPECT_EQ(get(w.agent, out), get(w.agent, first));
}

// Many atoms: the table is built again as it fills, and every name keeps its
// one atom through every build.
TEST(AtomIntern, EveryNameKeepsItsAtomAsTheTableGrows) {
  World w;
  Scope scope(w.agent);
  const uint32_t n = tortured() ? 300 : 20000;
  GLECMA_Handle keep;
  ASSERT_EQ(glecma_slots_new(w.agent, n, &keep, nullptr), GLECMA_OK);
  for (uint32_t i = 0; i < n; i++) {
    Scope inner(w.agent);
    ASSERT_EQ(glecma_slots_set(w.agent, keep, i, atom(w.agent, name_of(i))), GLECMA_OK);
  }
  std::set<GLECMA_Value> distinct;
  for (uint32_t i = 0; i < n; i++) {
    Scope inner(w.agent);
    GLECMA_Value kept;
    ASSERT_EQ(glecma_slots_get(w.agent, keep, i, &kept), GLECMA_OK);
    ASSERT_EQ(atom(w.agent, name_of(i)), kept) << i;
    distinct.insert(kept);
  }
  EXPECT_EQ(distinct.size(), n);
  EXPECT_EQ(glecma_atom_count(w.agent), n + GLECMA_WELL_KNOWN_COUNT) << "the well-known descriptions are atoms too";
  GLECMA_AtomTableStats st;
  glecma_atom_table_stats(w.agent, &st);
  EXPECT_GE(st.capacity, n + GLECMA_WELL_KNOWN_COUNT);
  EXPECT_EQ(st.buckets, st.capacity * 2) << "the index is at most half full when every slot is";
}

/* ---- Weak holding ------------------------------------------------------------------ */

// An atom nothing else reaches is collected and its slot cleared; one held is
// kept; a name interned again after its atom died gets a new atom, and the
// table still has one atom per name.
TEST(AtomWeak, AnAtomNoLongerReferencedIsCollected) {
  World w(steady());
  Scope scope(w.agent);
  GLECMA_Value kept_word = atom(w.agent, "kept"); // in the outer scope's handle
  uint64_t base = glecma_atom_count(w.agent);
  {
    Scope inner(w.agent);
    for (int i = 0; i < 100; i++) {
      atom(w.agent, name_of(i));
    }
    EXPECT_EQ(glecma_atom_count(w.agent), base + 100);
  }
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  EXPECT_EQ(glecma_atom_count(w.agent), base) << "the dropped atoms were collected and their slots cleared";
  EXPECT_GE(w.stats().weak_cleared, 100u);
  EXPECT_EQ(atom(w.agent, "kept"), kept_word) << "a held atom is kept";
  GLECMA_Value again = atom(w.agent, name_of(7));
  EXPECT_EQ(units_of(again), u"name7");
  EXPECT_EQ(atom(w.agent, name_of(7)), again);
  EXPECT_EQ(glecma_atom_count(w.agent), base + 1);
}

// A name whose atom dies and is made again takes the hash index entry its dead atom left: a name made and collected
// over and over does not lengthen its bucket's walk.
TEST(AtomWeak, ANameMadeAgainAfterItsAtomDiedReusesItsIndexEntry) {
  World w(steady());
  Scope scope(w.agent);
  atom(w.agent, "kept"); // the first atom made brings the well-known ones
  uint64_t base = glecma_atom_count(w.agent);
  GLECMA_AtomTableStats first;
  for (int round = 0; round < 20; round++) {
    {
      Scope inner(w.agent);
      EXPECT_EQ(units_of(atom(w.agent, "again and again")), u"again and again");
      GLECMA_AtomTableStats now;
      glecma_atom_table_stats(w.agent, &now);
      if (round == 0) {
        first = now;
      }
      EXPECT_EQ(now.indexed, first.indexed) << "round " << round;
    }
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    ASSERT_EQ(glecma_atom_count(w.agent), base);
  }
}

// The same under whatever the environment's torture mode does, with the
// table built again over cleared slots: the build copies only live atoms.
TEST(AtomWeak, ABuildCopiesOnlyTheLiveAtomsInTheirOrder) {
  World w;
  Scope scope(w.agent);
  const int rounds = tortured() ? 3 : 20;
  std::vector<std::string> held_names;
  GLECMA_Handle keep;
  ASSERT_EQ(glecma_slots_new(w.agent, rounds, &keep, nullptr), GLECMA_OK);
  for (int r = 0; r < rounds; r++) {
    {
      Scope inner(w.agent);
      for (int i = 0; i < 40; i++) {
        atom(w.agent, "dropped" + std::to_string(r) + "_" + std::to_string(i));
      }
    }
    Scope inner(w.agent);
    std::string held = "held" + std::to_string(r);
    ASSERT_EQ(glecma_slots_set(w.agent, keep, r, atom(w.agent, held)), GLECMA_OK);
    held_names.push_back(held);
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
  }
  // The live atoms, in the table's order: the well-known descriptions, then
  // the held names in the order they were interned.
  std::vector<GLECMA_Value> listed(glecma_atom_count(w.agent));
  size_t count = 0;
  glecma_atom_list(w.agent, listed.data(), listed.size(), &count);
  ASSERT_EQ(count, GLECMA_WELL_KNOWN_COUNT + static_cast<size_t>(rounds));
  for (unsigned i = 0; i < GLECMA_WELL_KNOWN_COUNT; i++) {
    std::string d = glecma_well_known_description(static_cast<GLECMA_WellKnown>(i));
    EXPECT_EQ(units_of(listed[i]), std::u16string(d.begin(), d.end()));
  }
  for (int r = 0; r < rounds; r++) {
    GLECMA_Value kept;
    ASSERT_EQ(glecma_slots_get(w.agent, keep, r, &kept), GLECMA_OK);
    EXPECT_EQ(listed[GLECMA_WELL_KNOWN_COUNT + r], kept) << r;
  }
}

// The table counts its atoms from the heap's cleared report, not by scanning:
// after every collection, whatever the environment's torture mode does, the
// count is the number of atoms a weak read of every slot finds, through
// interns, drops, builds and collections.
TEST(AtomWeak, TheCountTheReportKeepsIsTheCountByWeakRead) {
  World w;
  Scope scope(w.agent);
  const int rounds = tortured() ? 4 : 40;
  GLECMA_Handle keep;
  ASSERT_EQ(glecma_slots_new(w.agent, static_cast<uint32_t>(rounds), &keep, nullptr), GLECMA_OK);
  auto by_read = [&]() {
    size_t count = 0;
    glecma_atom_list(w.agent, nullptr, 0, &count);
    return static_cast<uint64_t>(count);
  };
  for (int r = 0; r < rounds; r++) {
    {
      Scope inner(w.agent);
      for (int i = 0; i < 25 + r * 7; i++) {
        atom(w.agent, "gone" + std::to_string(r) + "_" + std::to_string(i));
      }
      EXPECT_EQ(glecma_atom_count(w.agent), by_read()) << r << ": before the collection";
    }
    Scope inner(w.agent);
    ASSERT_EQ(glecma_slots_set(w.agent, keep, static_cast<uint32_t>(r), atom(w.agent, "stays" + std::to_string(r))),
        GLECMA_OK);
    if (r % 3 != 2) {
      ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
      EXPECT_EQ(glecma_atom_count(w.agent), by_read()) << r << ": after the collection";
      EXPECT_EQ(glecma_atom_count(w.agent), GLECMA_WELL_KNOWN_COUNT + static_cast<uint64_t>(r) + 1u) << r;
    }
  }
}

// The verify arm that poisons weak slots: with it on, the table's slots in
// memory are not the atoms' words, so a plain load reads a wrong word, and
// every lookup, which reads through the weak-read entry, is unchanged.
TEST(AtomWeak, UnderThePoisonArmASlotInMemoryIsNotTheWordAndLookupsAreUnchanged) {
  WorldConfig c;
  c.weak_poison = 1;
  World w(c);
  Scope scope(w.agent);
  GLECMA_Value a = atom(w.agent, "poisoned");
  EXPECT_EQ(atom(w.agent, "poisoned"), a);
  const GLECMA_AgentRecord * record = glecma_agent_record(w.agent);
  ASSERT_NE(record, nullptr);
  const void * table = glecma_value_cell(record->atoms);
  const auto * slots =
      reinterpret_cast<const uint64_t *>(static_cast<const unsigned char *>(table) + GLECMA_ATOM_TABLE_SLOTS);
  GLECMA_AtomTableStats st;
  glecma_atom_table_stats(w.agent, &st);
  bool found = false;
  for (uint32_t i = 0; i < st.used; i++) {
    uint64_t read = grheap_weak_read_word(w.heap, table, &slots[i]);
    if (read == a) {
      found = true;
      EXPECT_NE(slots[i], a) << "the arm is on: a plain load of the slot is a wrong word";
    }
  }
  EXPECT_TRUE(found);
}

/* ---- The record and the root slot --------------------------------------------------- */

// The well-known-symbols root slot names the record once anything is
// interned; the root source reports six agent slots with ten atoms and with a
// million.
TEST(AtomRecord, TheRootSlotNamesTheRecordAndTheSlotCountDoesNotGrow) {
  World w;
  EXPECT_TRUE(glecma_value_is_undefined(glecma_agent_root(w.agent, GLECMA_ROOT_WELL_KNOWN_SYMBOLS)))
      << "empty until the first atom";
  Scope scope(w.agent);
  for (uint64_t total : {uint64_t{10}, tortured() ? uint64_t{500} : uint64_t{1000000}}) {
    GLECMA_Handle keep;
    ASSERT_EQ(glecma_slots_new(w.agent, static_cast<uint32_t>(total), &keep, nullptr), GLECMA_OK);
    for (uint64_t i = 0; i < total; i++) {
      Scope inner(w.agent);
      ASSERT_EQ(glecma_slots_set(w.agent, keep, static_cast<uint32_t>(i), atom(w.agent, name_of(i))), GLECMA_OK);
    }
    GLECMA_Value root = glecma_agent_root(w.agent, GLECMA_ROOT_WELL_KNOWN_SYMBOLS);
    ASSERT_TRUE(glecma_value_is_object(root));
    EXPECT_EQ(grheap_type_of(w.heap, glecma_value_cell(root)), glecma_record_type());
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    uint64_t agent_slots = 0, handle_slots = 0;
    glecma_agent_root_counts(w.agent, &agent_slots, &handle_slots);
    EXPECT_EQ(agent_slots, static_cast<uint64_t>(GLECMA_ROOT_COUNT)) << total << " atoms";
    EXPECT_GE(glecma_atom_count(w.agent), total);
  }
}

// The atom table and its index, and the registry and its index, are
// allocated with the long-lifetime hint.
TEST(AtomRecord, TheTablesAreAllocatedWithTheLifetimeHint) {
  World w(steady());
  Scope scope(w.agent);
  uint64_t before = w.stats().long_lived_allocations;
  atom(w.agent, "first");
  GLECMA_AtomTableStats st;
  glecma_atom_table_stats(w.agent, &st);
  ASSERT_GT(st.capacity, 0u);
  // The record, the table and its index, and the atoms the record's
  // descriptions and the name are.
  EXPECT_GE(w.stats().long_lived_allocations - before, 3u);
  uint64_t mid = w.stats().long_lived_allocations;
  GLECMA_Handle key = string16(w.agent, u"registered"), sym;
  ASSERT_EQ(glecma_symbol_for(w.agent, key, &sym, nullptr), GLECMA_OK);
  EXPECT_GE(w.stats().long_lived_allocations - mid, 2u) << "the registry and its index";
}

/* ---- Refusals ------------------------------------------------------------------------ */

TEST(AtomRefusals, TheCapTheBudgetAndArgumentsChangeNothing) {
  {
    WorldConfig c;
    c.engine_options = [](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_STRING_UNITS, 8), GLECMA_OK); };
    World w(c);
    Scope scope(w.agent);
    GLECMA_Value eight = atom(w.agent, "12345678");
    EXPECT_TRUE(glecma_value_is_atom(w.agent, eight)) << "exactly the cap";
    HeapState before = HeapState::of(w);
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_atom_from_latin1(w.agent, reinterpret_cast<const uint8_t *>("123456789"), 9, &h, &f),
        GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "string_units");
    EXPECT_EQ(h, GLECMA_NO_HANDLE);
    EXPECT_TRUE(HeapState::of(w) == before);
    // The well-known descriptions are longer than the cap and exist anyway:
    // the cap bounds a program's strings, not the engine's own names.
    GLECMA_Handle it;
    ASSERT_EQ(glecma_symbol_well_known(w.agent, GLECMA_WELL_KNOWN_IS_CONCAT_SPREADABLE, &it, nullptr), GLECMA_OK);
  }
  {
    World w;
    GLECMA_Handle h;
    EXPECT_EQ(glecma_atom_from_latin1(w.agent, reinterpret_cast<const uint8_t *>("x"), 1, &h, nullptr),
        GLECMA_ERR_INVALID)
        << "no scope is open";
    Scope scope(w.agent);
    EXPECT_EQ(glecma_atom_from_latin1(w.agent, nullptr, 1, &h, nullptr), GLECMA_ERR_INVALID);
    EXPECT_EQ(glecma_atom_from_latin1(nullptr, reinterpret_cast<const uint8_t *>("x"), 1, &h, nullptr),
        GLECMA_ERR_INVALID);
    GLECMA_Handle num;
    ASSERT_EQ(glecma_handle_new(w.agent, glecma_number(1.0), &num, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_atom_from_string(w.agent, num, &h, nullptr), GLECMA_ERR_INVALID) << "a Number is no string";
  }
}

// Interns held atoms until the table is full and its slots alone take a
// mapping of their own, so that its next build's two allocations are each
// a block the budget can refuse (a small object is carved from a block
// already paid for, which a budget set to what is in use cannot refuse).
static void fill_large(World & w, GLECMA_Handle * keep) {
  const uint32_t most = 1u << 18;
  ASSERT_EQ(glecma_slots_new(w.agent, most, keep, nullptr), GLECMA_OK);
  GLECMA_AtomTableStats st{};
  for (uint32_t i = 0; i < most; i++) {
    Scope inner(w.agent);
    ASSERT_EQ(glecma_slots_set(w.agent, *keep, i, atom(w.agent, name_of(i))), GLECMA_OK);
    glecma_atom_table_stats(w.agent, &st);
    if (st.used == st.capacity && st.capacity >= (1u << 17)) {
      return;
    }
  }
  FAIL() << "the table never filled";
}

// The budget is raised from what is in use a step at a time, so that each
// allocation of an intern in turn is the one refused: for a full table the
// build's slots and its index, then the string (made large, so that it too
// is a block of its own); for a table with room, the string alone. Each
// refusal is the memory limit and leaves no handle, no atom and the table as
// it was, and the name interns once the budget allows. Under a torture mode,
// where every allocation collects, the hundred thousand atoms are too slow
// to make: the refusals are about the budget, not the GC points.
TEST(AtomRefusals, EachAllocationRefusedInTurnLeavesTheTableAsItWas) {
  if (tortured()) {
    GTEST_SKIP() << "a quarter of a million interns under a torture mode";
  }
  for (bool full : {true, false}) {
    WorldConfig c = steady();
    c.reserve = 0;
    World w(c);
    Scope scope(w.agent);
    GLECMA_Handle keep;
    if (full) {
      fill_large(w, &keep);
    } else {
      atom(w.agent, "warm");
    }
    GLECMA_AtomTableStats st;
    glecma_atom_table_stats(w.agent, &st);
    ASSERT_EQ(st.used == st.capacity, full);
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK); // the earlier builds' garbage freed first
    const std::string n(1u << 20, 's');
    int refusals = 0;
    // Steps of 512 KiB: smaller than each of the three blocks, so that each
    // is refused at some step.
    for (uint64_t extra = 0;; extra += 512 * 1024) {
      HeapState before = HeapState::of(w);
      ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx) + extra), GRCORE_OK);
      GLECMA_Handle h = GLECMA_NO_HANDLE;
      GLECMA_Failure f = GLECMA_FAILURE_INIT;
      GLECMA_Result r =
          glecma_atom_from_latin1(w.agent, reinterpret_cast<const uint8_t *>(n.data()), n.size(), &h, &f);
      ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
      if (r == GLECMA_OK) {
        EXPECT_EQ(atom(w.agent, n), get(w.agent, h));
        break;
      }
      refusals++;
      ASSERT_EQ(r, GLECMA_ERR_LIMIT) << extra;
      EXPECT_STREQ(f.limit, "memory");
      EXPECT_EQ(h, GLECMA_NO_HANDLE);
      GLECMA_AtomTableStats st_after;
      glecma_atom_table_stats(w.agent, &st_after);
      EXPECT_EQ(st_after.capacity, st.capacity) << extra;
      EXPECT_EQ(st_after.used, st.used) << extra;
      HeapState after = HeapState::of(w);
      after.live_objects = before.live_objects; // a build's first object, unreached, is garbage
      EXPECT_TRUE(after == before) << extra;
      ASSERT_LT(extra, uint64_t{64} << 20) << "the intern never succeeded";
    }
    // Three blocks for a full table, one for a table with room, each
    // refused at least once as the budget rose past the one before.
    EXPECT_GE(refusals, full ? 3 : 1);
  }
}

/* ---- The hash seed --------------------------------------------------------------------- */

// The hash seed is draw 0 of the context's seed; the host's seed replaces it,
// zero included; nothing else decides it.
TEST(AtomSeed, TheSeedIsDrawZeroAndTheHostsSeedReplacesIt) {
  {
    World w;
    EXPECT_EQ(glecma_agent_hash_seed(w.agent), grcore_context_seed_draw(w.ctx, 0));
  }
  for (uint64_t host : {uint64_t{0}, uint64_t{42}, UINT64_MAX}) {
    WorldConfig c;
    c.engine_options = [host](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set_hash_seed(o, host), GLECMA_OK); };
    World w(c);
    EXPECT_EQ(glecma_agent_hash_seed(w.agent), host);
    Scope scope(w.agent);
    GLECMA_Value a = atom(w.agent, "constructor");
    EXPECT_EQ(glecma_string_value_hash(w.agent, a),
        glecma_string_hash_latin1(host, reinterpret_cast<const uint8_t *>("constructor"), 11))
        << "a host-supplied seed reproduces the same hashes";
  }
  GRCORE_Options * o = nullptr;
  ASSERT_EQ(grcore_options_create(nullptr, &o), GRCORE_OK);
  uint64_t seed = 1;
  EXPECT_FALSE(glecma_options_get_hash_seed(o, &seed));
  ASSERT_EQ(glecma_options_set_hash_seed(o, 0), GLECMA_OK);
  EXPECT_TRUE(glecma_options_get_hash_seed(o, &seed));
  EXPECT_EQ(seed, 0u);
  ASSERT_EQ(glecma_options_set(o, GLECMA_OPTION_STRING_UNITS, 99), GLECMA_OK);
  EXPECT_TRUE(glecma_options_get_hash_seed(o, &seed)) << "setting an option kept the seed";
  EXPECT_EQ(glecma_options_get(o, GLECMA_OPTION_STRING_UNITS), 99u);
  EXPECT_EQ(glecma_options_set_hash_seed(nullptr, 1), GLECMA_ERR_INVALID);
  grcore_options_destroy(o);
}

// A supplied master seed gives the same hash seed, and the same hashes, on
// every run and every target: the figures are pinned here.
TEST(AtomSeed, ASuppliedMasterSeedGivesTheSameSeedOnEveryRunAndTarget) {
  WorldConfig c;
  c.master_seeded = true;
  c.master_seed = UINT64_C(0x0123456789ABCDEF);
  World w(c);
  Scope scope(w.agent);
  GLECMA_Value a = atom(w.agent, "prototype");
  EXPECT_EQ(glecma_agent_hash_seed(w.agent), GLECMA_TEST_PINNED_SEED);
  EXPECT_EQ(glecma_string_value_hash(w.agent, a), GLECMA_TEST_PINNED_HASH);
}

// Two agents of one group hash the same string differently.
TEST(AtomSeed, TwoAgentsOfOneGroupHashTheSameStringDifferently) {
  WorldConfig c;
  c.master_seeded = true;
  c.master_seed = 7;
  World w(c);
  GRCORE_Context * second = nullptr;
  ASSERT_EQ(grcore_context_create(w.group, nullptr, &second), GRCORE_OK);
  GRHEAP_Heap * heap = nullptr;
  ASSERT_EQ(grheap_heap_create(second, nullptr, &heap), GRHEAP_OK);
  GLECMA_Agent * other = nullptr;
  ASSERT_EQ(glecma_agent_attach(second, nullptr, &other), GLECMA_OK);
  EXPECT_NE(glecma_agent_hash_seed(w.agent), glecma_agent_hash_seed(other));
  {
    Scope s1(w.agent);
    Scope s2(other);
    EXPECT_NE(glecma_string_value_hash(w.agent, atom(w.agent, "constructor")),
        glecma_string_value_hash(other, atom(other, "constructor")));
  }
  ASSERT_EQ(grcore_context_destroy(second), GRCORE_OK);
}

// A set of names that collide in a table's low bits under one seed is
// spread out under another: which names collide is the seed's.
TEST(AtomSeed, ACollisionSetForOneSeedDoesNotCollideUnderAnother) {
  const uint64_t a = UINT64_C(0xA5A5A5A5DEADBEEF), b = UINT64_C(0x0F0F0F0F12345678);
  const uint32_t mask = 0xFFF; // 4,096 buckets
  std::vector<std::string> set;
  for (uint64_t i = 0; set.size() < 32 && i < 10000000; i++) {
    std::string n = "k" + std::to_string(i);
    if ((glecma_string_hash_latin1(a, reinterpret_cast<const uint8_t *>(n.data()), n.size()) & mask) == 0x5A5) {
      set.push_back(n);
    }
  }
  ASSERT_EQ(set.size(), 32u);
  std::map<uint32_t, int> buckets;
  int worst = 0;
  for (const std::string & n : set) {
    uint32_t h = glecma_string_hash_latin1(b, reinterpret_cast<const uint8_t *>(n.data()), n.size()) & mask;
    worst = std::max(worst, ++buckets[h]);
  }
  EXPECT_LE(worst, 3) << "32 names that share a bucket under one seed share few under another";
  // And the table itself: interned under seed b, the set probes as any 32 names.
  WorldConfig c;
  c.engine_options = [b](GRCORE_Options * o) { ASSERT_EQ(glecma_options_set_hash_seed(o, b), GLECMA_OK); };
  World w(c);
  Scope scope(w.agent);
  std::set<GLECMA_Value> atoms;
  for (const std::string & n : set) {
    atoms.insert(atom(w.agent, n));
  }
  EXPECT_EQ(atoms.size(), set.size());
}

/* ---- The rehash ----------------------------------------------------------------------- */

// Rebuilding every table under a fresh seed changes the seed and nothing a
// program could see: every name keeps its atom, every key its registered
// symbol, and each table its order.
TEST(AtomRehash, ANewSeedChangesNoLookupAndNoOrder) {
  World w;
  Scope scope(w.agent);
  const int names = tortured() ? 60 : 600, keys = tortured() ? 12 : 120;
  GLECMA_Handle keep;
  ASSERT_EQ(glecma_slots_new(w.agent, static_cast<uint32_t>(names + keys), &keep, nullptr), GLECMA_OK);
  for (int i = 0; i < names; i++) {
    Scope inner(w.agent);
    ASSERT_EQ(glecma_slots_set(w.agent, keep, static_cast<uint32_t>(i), atom(w.agent, name_of(i))), GLECMA_OK);
  }
  for (int i = 0; i < keys; i++) {
    Scope inner(w.agent);
    std::u16string k = u"key" + std::u16string(1, static_cast<char16_t>(u'a' + i % 26)) + std::u16string(i / 26 + 1, u'z');
    GLECMA_Handle sym;
    ASSERT_EQ(glecma_symbol_for(w.agent, string16(w.agent, k), &sym, nullptr), GLECMA_OK);
    ASSERT_EQ(glecma_slots_set(w.agent, keep, static_cast<uint32_t>(names + i), get(w.agent, sym)), GLECMA_OK);
  }
  // The order is compared by the atoms' units: a word read before the
  // rehash's allocations names where the atom was, under relocation.
  auto listing = [&w]() {
    std::vector<GLECMA_Value> words(glecma_atom_count(w.agent));
    size_t count = 0;
    glecma_atom_list(w.agent, words.data(), words.size(), &count);
    std::vector<std::u16string> units;
    for (size_t i = 0; i < count && i < words.size(); i++) {
      units.push_back(units_of(words[i]));
    }
    return units;
  };
  const std::vector<std::u16string> order_before = listing();
  uint64_t seed = glecma_agent_hash_seed(w.agent);
  uint32_t epoch = glecma_agent_hash_epoch(w.agent);
  for (uint64_t fresh : {seed ^ UINT64_C(0x5555555555555555), uint64_t{0}, seed}) {
    ASSERT_EQ(glecma_agent_rehash(w.agent, fresh, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_agent_hash_seed(w.agent), fresh);
    EXPECT_EQ(glecma_agent_hash_epoch(w.agent), ++epoch);
    EXPECT_EQ(listing(), order_before) << "the table's order";
    for (int i = 0; i < names; i++) {
      Scope inner(w.agent);
      GLECMA_Value kept;
      ASSERT_EQ(glecma_slots_get(w.agent, keep, static_cast<uint32_t>(i), &kept), GLECMA_OK);
      ASSERT_EQ(atom(w.agent, name_of(i)), kept) << i;
      EXPECT_EQ(glecma_string_value_hash(w.agent, kept),
          glecma_string_hash_latin1(fresh, reinterpret_cast<const uint8_t *>(name_of(i).data()), name_of(i).size()))
          << "a hash cached under the old seed is taken again";
    }
    for (int i = 0; i < keys; i++) {
      Scope inner(w.agent);
      GLECMA_Value kept;
      ASSERT_EQ(glecma_slots_get(w.agent, keep, static_cast<uint32_t>(names + i), &kept), GLECMA_OK);
      GLECMA_Handle again;
      GLECMA_Handle k;
      ASSERT_EQ(glecma_symbol_key_for(w.agent, [&] {
        GLECMA_Handle hh;
        EXPECT_EQ(glecma_handle_new(w.agent, kept, &hh, nullptr), GLECMA_OK);
        return hh;
      }(), &k, nullptr), GLECMA_OK);
      ASSERT_EQ(glecma_symbol_for(w.agent, k, &again, nullptr), GLECMA_OK);
      EXPECT_EQ(get(w.agent, again), kept) << i;
    }
    EXPECT_EQ(glecma_symbol_registry_count(w.agent), static_cast<uint64_t>(keys));
  }
}

// The epoch's end is refused, not wrapped, and a rehash the budget refuses
// changes nothing.
TEST(AtomRehash, RefusalsChangeNothing) {
  {
    World w;
    Scope scope(w.agent);
    GLECMA_Handle a = atom_h(w.agent, "x");
    uint64_t seed = glecma_agent_hash_seed(w.agent);
    glecma_agent_set_hash_epoch(w.agent, UINT32_MAX - 1u);
    ASSERT_EQ(glecma_agent_rehash(w.agent, 5, nullptr), GLECMA_OK) << "the last epoch";
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_agent_rehash(w.agent, 6, &f), GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "hash_epochs");
    EXPECT_EQ(glecma_agent_hash_seed(w.agent), 5u);
    EXPECT_EQ(glecma_agent_hash_epoch(w.agent), UINT32_MAX);
    GLECMA_Handle x = atom_h(w.agent, "x");
    EXPECT_EQ(get(w.agent, x), get(w.agent, a));
    (void)seed;
  }
  if (!tortured()) {
    WorldConfig c = steady();
    c.reserve = 0;
    World w(c);
    Scope scope(w.agent);
    // A table whose index is a block of its own (see fill_large), its atoms
    // held so that the collection a refused allocation runs frees nothing.
    GLECMA_Handle keep;
    fill_large(w, &keep);
    GLECMA_Handle kept = atom_h(w.agent, "kept");
    uint64_t seed = glecma_agent_hash_seed(w.agent);
    uint32_t epoch = glecma_agent_hash_epoch(w.agent);
    // The earlier builds' tables are garbage: freed now, so that the refused
    // allocation's collection has nothing to free and the retry is refused.
    ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx)), GRCORE_OK);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    GLECMA_Result r = glecma_agent_rehash(w.agent, seed + 1, &f);
    ASSERT_EQ(grcore_context_set_memory_bytes(w.ctx, GRCORE_UNLIMITED), GRCORE_OK);
    EXPECT_EQ(r, GLECMA_ERR_LIMIT);
    EXPECT_STREQ(f.limit, "memory");
    EXPECT_EQ(glecma_agent_hash_seed(w.agent), seed);
    EXPECT_EQ(glecma_agent_hash_epoch(w.agent), epoch);
    GLECMA_Handle again = atom_h(w.agent, "kept");
    EXPECT_EQ(get(w.agent, again), get(w.agent, kept));
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
