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

// The assembler of the test tree: hand-written and hostile code units. It
// fills a draft through the functions the compiler and the loader use, lays
// down the poll table from the instructions it emits (a test can then spoil
// it), and resolves forward jumps by label.

#ifndef GHOTI_IO_GLECMA_TESTS_UNIT_ASSEMBLER_H
#define GHOTI_IO_GLECMA_TESTS_UNIT_ASSEMBLER_H

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "unit/unit.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace glecma_test {

inline std::vector<uint16_t> u16(const char * s) {
  return std::vector<uint16_t>(s, s + std::strlen(s));
}

// One unit being written. `operands` of emit() are the catalog's, in order; a
// jump's operand is a label number, resolved by finish().
class Asm {
 public:
  GLECMA_Unit * u = nullptr;
  bool auto_polls = true;
  bool auto_position = true;

  explicit Asm(uint32_t slots = 8, const GLECMA_Allocator * allocator = nullptr) {
    EXPECT_EQ(glecma_unit_new(allocator, &u, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_unit_set_slots(u, slots), GLECMA_OK);
    u->kind = GLECMA_UNITKIND_SCRIPT;
    u->flags = GLECMA_UNIT_STRICT;
    u->source_end = 1000;
    for (int i = 0; i < static_cast<int>(GLECMA_IDENTITY_SIZE); i++) {
      u->identity[i] = static_cast<uint8_t>(i);
    }
  }
  Asm(const Asm &) = delete;
  Asm & operator=(const Asm &) = delete;
  ~Asm() {
    glecma_unit_release(u);
  }

  void raw(uint32_t slot) {
    u->slot_types[slot] = GLECMA_SLOT_RAW;
  }

  int label() {
    labels_.push_back(UINT32_MAX);
    return static_cast<int>(labels_.size()) - 1;
  }
  void bind(int l) {
    labels_[l] = u->code_size;
  }
  uint32_t at(int l) const {
    return labels_[l];
  }

  uint32_t emit(uint32_t op, std::initializer_list<int64_t> operands = {}, uint32_t scale = 1) {
    uint32_t offset = u->code_size;
    const GLECMA_OpInfo * info = glecma_op_info(op);
    int64_t values[GLECMA_OPERANDS_MAX] = {0};
    uint32_t i = 0;
    int jump_label = -1;
    for (int64_t v : operands) {
      if (info != nullptr && info->operands[i] == GLECMA_OPERAND_JUMP) {
        jump_label = static_cast<int>(v);
        values[i] = 0;
      }
      else {
        values[i] = v;
      }
      i++;
    }
    EXPECT_EQ(i, info->operand_count) << info->name;
    EXPECT_EQ(glecma_unit_emit(u, op, values, scale), GLECMA_OK) << info->name;
    if (jump_label >= 0) {
      fixups_.push_back({offset, jump_label});
    }
    if (info->poll != GLECMA_POLL_NONE && auto_polls) {
      *glecma_unit_add_poll(u) = offset;
    }
    return offset;
  }

  void bytes(std::initializer_list<uint8_t> raw_bytes) {
    std::vector<uint8_t> v(raw_bytes);
    EXPECT_EQ(glecma_unit_append_code(u, v.data(), v.size()), GLECMA_OK);
  }

  uint32_t site(GLECMA_SiteKind kind) {
    uint32_t index = u->feedback_count;
    EXPECT_EQ(glecma_unit_add_feedback(u, kind), GLECMA_OK);
    return index;
  }

  uint32_t name(const char * s) {
    uint32_t index = u->name_count;
    GLECMA_UString * n = glecma_unit_add_name(u);
    std::vector<uint16_t> units = u16(s);
    EXPECT_EQ(glecma_unit_string(u, n, units.data(), units.size()), GLECMA_OK);
    return index;
  }

  GLECMA_Constant * constant(uint32_t type, uint32_t * index) {
    *index = u->constant_count;
    GLECMA_Constant * k = glecma_unit_add_constant(u);
    k->type = type;
    return k;
  }
  uint32_t number(uint64_t bits) {
    uint32_t i;
    constant(GLECMA_CONSTANT_NUMBER, &i)->u.number_bits = bits;
    return i;
  }
  uint32_t string(const char * s) {
    uint32_t i;
    GLECMA_Constant * k = constant(GLECMA_CONSTANT_STRING, &i);
    std::vector<uint16_t> units = u16(s);
    EXPECT_EQ(glecma_unit_string(u, &k->u.string, units.data(), units.size()), GLECMA_OK);
    return i;
  }
  uint32_t table(std::initializer_list<int> labels) {
    uint32_t i;
    GLECMA_Constant * k = constant(GLECMA_CONSTANT_TABLE, &i);
    k->u.table.count = static_cast<uint32_t>(labels.size());
    k->u.table.targets = static_cast<uint32_t *>(glecma_unit_alloc(u, labels.size(), sizeof(uint32_t)));
    uint32_t t = 0;
    for (int l : labels) {
      table_fixups_.push_back({i, t++, l});
    }
    return i;
  }
  // The constant takes a reference of its own.
  uint32_t unit(GLECMA_Unit * child) {
    uint32_t i;
    constant(GLECMA_CONSTANT_UNIT, &i)->u.unit = glecma_unit_retain(child);
    return i;
  }

  void handler(uint32_t kind, int start, int end, int target, uint32_t slot) {
    handlers_.push_back({kind, start, end, target, slot});
  }

  void position(uint32_t offset, uint32_t line, uint32_t column, uint32_t kind = GLECMA_LOCATION_NONE) {
    GLECMA_Position * p = glecma_unit_add_position(u);
    p->offset = offset;
    p->line = line;
    p->column = column;
    p->kind = kind;
    p->source_offset = column;
  }

  // Resolves the labels and writes the tables. Call once, before seal.
  void finish() {
    if (finished_) {
      return;
    }
    finished_ = true;
    for (const auto & f : fixups_) {
      GLECMA_Instruction in;
      ASSERT_TRUE(glecma_decode(u->bytes, u->code_size, f.first, &in));
      uint32_t at_byte = f.first + (in.scale == 1 ? 1u : 2u);
      for (uint32_t i = 0; i < in.info->operand_count; i++) {
        if (in.info->operands[i] == GLECMA_OPERAND_JUMP) {
          break;
        }
        at_byte += in.scale;
      }
      int64_t displacement = static_cast<int64_t>(labels_[f.second]) - static_cast<int64_t>(f.first);
      uint32_t width = in.scale == 1 ? 2 : 4;
      for (uint32_t b = 0; b < width; b++) {
        u->bytes[at_byte + b] = static_cast<uint8_t>(static_cast<uint64_t>(displacement) >> (8 * b));
      }
    }
    for (const auto & f : table_fixups_) {
      u->constants[f.constant].u.table.targets[f.entry] = labels_[f.label];
    }
    for (const auto & h : handlers_) {
      GLECMA_Handler * out = glecma_unit_add_handler(u);
      out->kind = static_cast<uint8_t>(h.kind);
      out->start = labels_[h.start];
      out->end = labels_[h.end];
      out->target = labels_[h.target];
      out->slot = h.slot;
    }
    if (u->position_count == 0 && auto_position) {
      position(0, 1, 0);
    }
  }

  GLECMA_Result seal(uint32_t origin = GLECMA_ORIGIN_COMPILER, const GLECMA_Limits * limits = nullptr) {
    finish();
    error = {GLECMA_VERIFY_OK, 0};
    failure = GLECMA_Failure{};
    failure.size = sizeof(failure);
    GLECMA_SealOptions options = {origin, limits, &error};
    return glecma_unit_seal(u, &options, &failure);
  }

  GLECMA_VerifyError error = {GLECMA_VERIFY_OK, 0};
  GLECMA_Failure failure{};

 private:
  struct TableFix {
    uint32_t constant;
    uint32_t entry;
    int label;
  };
  struct HandlerFix {
    uint32_t kind;
    int start;
    int end;
    int target;
    uint32_t slot;
  };
  std::vector<uint32_t> labels_;
  std::vector<std::pair<uint32_t, int>> fixups_;
  std::vector<TableFix> table_fixups_;
  std::vector<HandlerFix> handlers_;
  bool finished_ = false;
};

inline std::string dump_of(const GLECMA_Unit * u) {
  char * text = nullptr;
  size_t size = 0;
  EXPECT_EQ(glecma_unit_dump(u, nullptr, &text, &size), GLECMA_OK);
  std::string s = text != nullptr ? std::string(text, size) : std::string();
  if (text != nullptr) {
    glecma_allocator_default()->free_fn(glecma_allocator_default()->ctx, text);
  }
  return s;
}

} // namespace glecma_test

#endif // GHOTI_IO_GLECMA_TESTS_UNIT_ASSEMBLER_H
