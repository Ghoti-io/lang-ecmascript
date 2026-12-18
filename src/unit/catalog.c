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
 * The instruction catalog as a table, built from unit/catalog.def.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "unit/catalog.h"

/* The words a catalog row is written in. */
#define SET_CORE GLECMA_SET_CORE
#define SET_PRIVILEGED GLECMA_SET_PRIVILEGED

/* The effect and state columns are expressions of bare words. */
enum {
  NONE = 0,
  THROW = GLECMA_EFFECT_THROW,
  RUN = GLECMA_EFFECT_RUN,
  ALLOC = GLECMA_EFFECT_ALLOC,
  ENV = GLECMA_STATE_ENV,
  OBJECT = GLECMA_STATE_OBJECT,
  GLOBAL = GLECMA_STATE_GLOBAL,
  REALM = GLECMA_STATE_REALM,
  FRAME = GLECMA_STATE_FRAME,
  AGENT = GLECMA_STATE_AGENT,
  ALL = GLECMA_STATE_ALL,
};

#define OPS0() 0, {0}
#define OPS1(a) 1, {GLECMA_OPERAND_##a}
#define OPS2(a, b) 2, {GLECMA_OPERAND_##a, GLECMA_OPERAND_##b}
#define OPS3(a, b, c) 3, {GLECMA_OPERAND_##a, GLECMA_OPERAND_##b, GLECMA_OPERAND_##c}
#define OPS4(a, b, c, d) \
  4, {GLECMA_OPERAND_##a, GLECMA_OPERAND_##b, GLECMA_OPERAND_##c, GLECMA_OPERAND_##d}
#define OPS5(a, b, c, d, e) \
  5, {GLECMA_OPERAND_##a, GLECMA_OPERAND_##b, GLECMA_OPERAND_##c, GLECMA_OPERAND_##d, GLECMA_OPERAND_##e}

#define STEPS0() 0, ""
#define STEPS1(a) 1, a

static const GLECMA_OpInfo ops[256] = {
#define GLECMA_OP(name, number, set, operands, cost, steps, effects, reads, writes, breakable, site, poll, flow) \
  [number] = {#name, SET_##set, operands, cost, effects, reads, writes,            \
      GLECMA_OPBREAK_##breakable, GLECMA_SITE_##site, GLECMA_POLL_##poll, GLECMA_FLOW_##flow, steps},
#include "unit/catalog.def"
#undef GLECMA_OP
};

const GLECMA_OpInfo * glecma_op_table_entry(uint32_t opcode) {
  return &ops[opcode & 255u];
}

const GLECMA_OpInfo * glecma_op_info(uint32_t opcode) {
  if (opcode >= 256u || ops[opcode].name == NULL) {
    return NULL;
  }
  return &ops[opcode];
}

GLECMA_SlotKind glecma_site_slot_kind(GLECMA_SiteKind site) {
  switch (site) {
    case GLECMA_SITE_ARITHMETIC:
    case GLECMA_SITE_COMPARISON:
    case GLECMA_SITE_UNARY:
    case GLECMA_SITE_CONVERSION:
      return GLECMA_FEEDBACK_OPERAND;
    case GLECMA_SITE_CALL:
    case GLECMA_SITE_CONSTRUCT:
      return GLECMA_FEEDBACK_CALL_TARGET;
    case GLECMA_SITE_NAMED:
    case GLECMA_SITE_KEYED:
      return GLECMA_FEEDBACK_ELEMENT;
    case GLECMA_SITE_LITERAL:
      return GLECMA_FEEDBACK_ALLOCATION;
    case GLECMA_SITE_BRANCH:
      return GLECMA_FEEDBACK_BRANCH;
    case GLECMA_SITE_NONE:
    case GLECMA_SITE_KIND_COUNT:
      break;
  }
  return GLECMA_FEEDBACK_NONE;
}

bool glecma_operand_signed(GLECMA_OperandKind kind) {
  return kind == GLECMA_OPERAND_IMM || kind == GLECMA_OPERAND_JUMP;
}
