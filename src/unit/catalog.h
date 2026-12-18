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
 * @stability free
 *
 * The instruction catalog, unit/catalog.def, as a table: what every opcode's
 * operands are, what it costs, the steps at which it can run script, its
 * effects and the kinds of its sites. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_UNIT_CATALOG_H
#define GHOTI_IO_GLECMA_SRC_UNIT_CATALOG_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The extension sets. A set's number is never reused. */
typedef enum GLECMA_UnitSet {
  GLECMA_SET_CORE = 1,       ///< Every instruction user code compiles to.
  GLECMA_SET_PRIVILEGED = 2, ///< Intrinsics, host operations, kernel calls.
  GLECMA_SET_COVERAGE = 3,   ///< The block-range table.
  GLECMA_SET_DISPOSAL = 4,   ///< The disposal-scope handler and scope kinds.
} GLECMA_UnitSet;

/** @brief What an operand is: its role and what it names. */
typedef enum GLECMA_OperandKind {
  GLECMA_OPERAND_NONE = 0,
  GLECMA_OPERAND_R,        ///< A value slot, read.
  GLECMA_OPERAND_W,        ///< A value slot, written.
  GLECMA_OPERAND_RW,       ///< A value slot, both.
  GLECMA_OPERAND_RAW_R,    ///< A raw slot, read.
  GLECMA_OPERAND_RAW_W,    ///< A raw slot, written.
  GLECMA_OPERAND_RANGE,    ///< The first of COUNT consecutive value slots, read.
  GLECMA_OPERAND_COUNT,    ///< How many slots the RANGE before it has.
  GLECMA_OPERAND_IMM,      ///< A signed integer.
  GLECMA_OPERAND_FLAGS,    ///< Bits the instruction defines.
  GLECMA_OPERAND_ID,       ///< A small number the instruction defines: an id of a list.
  GLECMA_OPERAND_ERRCODE,  ///< A row of the engine's error table.
  GLECMA_OPERAND_DEPTH,    ///< Environments to walk outward.
  GLECMA_OPERAND_ENV_R,    ///< A binding index at that depth, read.
  GLECMA_OPERAND_ENV_W,    ///< A binding index at that depth, written.
  GLECMA_OPERAND_ENV_RW,   ///< A binding index at that depth, both.
  GLECMA_OPERAND_NAME,     ///< A string of the unit's name table.
  GLECMA_OPERAND_PRIVNAME, ///< A private name of the unit's name table.
  GLECMA_OPERAND_SCOPE,    ///< An entry of the scope table.
  GLECMA_OPERAND_SITE,     ///< A template site.
  GLECMA_OPERAND_KVALUE,   ///< A constant that is a Number, a BigInt or a string.
  GLECMA_OPERAND_KSTRING,  ///< A string constant.
  GLECMA_OPERAND_KCLOSURE, ///< A nested unit or an uncompiled-function constant.
  GLECMA_OPERAND_KUNIT,    ///< A nested unit.
  GLECMA_OPERAND_KTABLE,   ///< A jump-table constant.
  GLECMA_OPERAND_FB,       ///< A feedback slot of the instruction's site kind.
  GLECMA_OPERAND_JUMP,     ///< A signed byte offset from the instruction's start.
  GLECMA_OPERAND_KIND_COUNT,
} GLECMA_OperandKind;

/** @name Effects. */
///@{
#define GLECMA_EFFECT_THROW 1u ///< Can throw: a throw point.
#define GLECMA_EFFECT_RUN 2u   ///< Can run script or a host callback.
#define GLECMA_EFFECT_ALLOC 4u ///< Can allocate: may take an allocation poll.
///@}

/** @name Classes of state an instruction reads or writes (slots are the operands). */
///@{
#define GLECMA_STATE_ENV 1u     ///< Environments.
#define GLECMA_STATE_OBJECT 2u  ///< Objects' properties and internal slots.
#define GLECMA_STATE_GLOBAL 4u  ///< The global object and environment.
#define GLECMA_STATE_REALM 8u   ///< The realm: intrinsics and templates.
#define GLECMA_STATE_FRAME 16u  ///< The frame header.
#define GLECMA_STATE_AGENT 32u  ///< The pending exception and the job queue.
#define GLECMA_STATE_ALL 63u
///@}

/** @brief The location kind an instruction may carry that no other may. */
typedef enum GLECMA_OpBreak {
  GLECMA_OPBREAK_NONE = 0,
  GLECMA_OPBREAK_CALL,
  GLECMA_OPBREAK_RETURN,
  GLECMA_OPBREAK_RESUMPTION,
  GLECMA_OPBREAK_DEBUGGER,
} GLECMA_OpBreak;

/** @brief The feedback site an instruction is, or none. */
typedef enum GLECMA_SiteKind {
  GLECMA_SITE_NONE = 0,
  GLECMA_SITE_ARITHMETIC,
  GLECMA_SITE_COMPARISON,
  GLECMA_SITE_UNARY,
  GLECMA_SITE_CONVERSION,
  GLECMA_SITE_CALL,
  GLECMA_SITE_CONSTRUCT,
  GLECMA_SITE_NAMED,
  GLECMA_SITE_KEYED,
  GLECMA_SITE_LITERAL,
  GLECMA_SITE_BRANCH,
  GLECMA_SITE_KIND_COUNT,
} GLECMA_SiteKind;

/** @brief What a feedback slot holds; each kind has one failed-speculation bit. */
typedef enum GLECMA_SlotKind {
  GLECMA_FEEDBACK_NONE = 0,
  GLECMA_FEEDBACK_OPERAND,
  GLECMA_FEEDBACK_CALL_TARGET,
  GLECMA_FEEDBACK_ELEMENT,
  GLECMA_FEEDBACK_ALLOCATION,
  GLECMA_FEEDBACK_BRANCH,
} GLECMA_SlotKind;

/** @brief Whether the instruction is a table poll. */
typedef enum GLECMA_PollKind {
  GLECMA_POLL_NONE = 0,
  GLECMA_POLL_ENTRY,
  GLECMA_POLL_BACKEDGE,
} GLECMA_PollKind;

/** @brief Where control goes after the instruction. */
typedef enum GLECMA_Flow {
  GLECMA_FLOW_NEXT = 0, ///< The next instruction.
  GLECMA_FLOW_END,      ///< Nowhere in the unit.
  GLECMA_FLOW_JUMP,     ///< The jump target.
  GLECMA_FLOW_BRANCH,   ///< The next instruction or the jump target.
  GLECMA_FLOW_SWITCH,   ///< The next instruction or a jump table's entry.
} GLECMA_Flow;

/** @brief The most operands an instruction has. */
#define GLECMA_OPERANDS_MAX 5u

/** @brief One row of the catalog. */
typedef struct GLECMA_OpInfo {
  const char * name;                  ///< NULL for a number with no instruction.
  uint8_t set;                        ///< A ::GLECMA_UnitSet.
  uint8_t operand_count;
  uint8_t operands[GLECMA_OPERANDS_MAX]; ///< ::GLECMA_OperandKind.
  uint8_t cost;                       ///< Fuel units.
  uint8_t effects;                    ///< GLECMA_EFFECT_ bits.
  uint8_t reads;                      ///< GLECMA_STATE_ bits.
  uint8_t writes;                     ///< GLECMA_STATE_ bits.
  uint8_t breakable;                  ///< A ::GLECMA_OpBreak.
  uint8_t site;                       ///< A ::GLECMA_SiteKind.
  uint8_t poll;                       ///< A ::GLECMA_PollKind.
  uint8_t flow;                       ///< A ::GLECMA_Flow.
  uint8_t step_count;                 ///< Dispatch steps; 0 when it runs no script.
  const char * steps;                 ///< The steps, in order; "" for none.
} GLECMA_OpInfo;

/** @brief The opcode numbers. */
enum {
  GLECMA_OP_INVALID = 0,
#define GLECMA_OP(name, number, ...) GLECMA_OP_##name = number,
#include "unit/catalog.def"
#undef GLECMA_OP
};

/** @brief The wide prefix: the operands of the next instruction are two bytes. */
#define GLECMA_PREFIX_WIDE 254u
/** @brief The extra-wide prefix: the operands of the next instruction are four bytes. */
#define GLECMA_PREFIX_EXTRA_WIDE 255u

/** @brief The row of an opcode; NULL for a number with no instruction, a prefix included. */
GLECMA_INTERNAL_API const GLECMA_OpInfo * glecma_op_info(uint32_t opcode);

/** @brief The table row of an opcode with no check that it names an instruction: for the loop, which
 *  runs only verified code. */
GLECMA_INTERNAL_API const GLECMA_OpInfo * glecma_op_table_entry(uint32_t opcode);

/** @brief The slot kind of a site. */
GLECMA_INTERNAL_API GLECMA_SlotKind glecma_site_slot_kind(GLECMA_SiteKind site);

/** @brief Whether an operand kind is read as a signed number. */
GLECMA_INTERNAL_API bool glecma_operand_signed(GLECMA_OperandKind kind);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLECMA_SRC_UNIT_CATALOG_H
