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
 * What a context keeps about the code units it runs: the unit record, one for
 * each (unit identity, realm) pair, and the evaluation record, one for each
 * evaluation of a parse. Both are heap objects. Never installed.
 *
 * A unit record lives in its realm's unit-record table and dies with its
 * realm. It holds the counted reference to the unit, so a function object
 * holds none: a function object holds its evaluation record and its ordinal.
 * Every record and value here is reached through a handle, as any heap object
 * of the engine is.
 */

#ifndef GHOTI_IO_GLECMA_SRC_UNIT_RECORDS_H
#define GHOTI_IO_GLECMA_SRC_UNIT_RECORDS_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "unit/unit.h"

#include <ghoti.io/runtime-heap/type.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What a unit record holds that is not a heap reference. */
typedef struct GLECMA_UnitRecordView {
  uint32_t number;              ///< The per-context number, the `function` of a poll identity.
  uint32_t ordinal;             ///< The unit's ordinal in its source.
  GLECMA_Unit * unit;           ///< Borrowed; NULL while the record has none.
  const uint8_t * instructions; ///< The stream dispatch reads; NULL with no unit.
  GRCORE_Code * entry;          ///< Compiled code; NULL until a compiler tier exists.
  uint32_t call_count;          ///< Laid out; nothing writes it yet.
  uint32_t backedge_count;      ///< Laid out; nothing writes it yet.
  bool has_coverage;            ///< Reserved: always false in this milestone.
} GLECMA_UnitRecordView;

/** @brief The heap types. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_unit_table_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_unit_record_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_feedback_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_evaluation_type(void);

/** @brief An empty unit-record table, in a new handle. A realm makes one. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_table_new(GLECMA_Agent * agent, GLECMA_Handle * out,
    GLECMA_Failure * failure);

/** @brief The records a table holds; 0 for a handle that is not a table. */
GLECMA_INTERNAL_API uint32_t glecma_unit_table_count(const GLECMA_Agent * agent, GLECMA_Handle table);

/**
 * @brief The bind point: the record of (identity, ordinal) in the realm, made
 *   with no unit and numbered when the realm has none. A GC point.
 *
 * Numbers are per context, start at 1, rise in the order records are made and
 * are never reused.
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID; ::GLECMA_ERR_LIMIT naming
 *   `memory`; ::GLECMA_ERR_OOM. A refusal makes and numbers nothing.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_record_bind(GLECMA_Agent * agent, GLECMA_Handle realm,
    const uint8_t identity[GLECMA_IDENTITY_SIZE], uint32_t ordinal, GLECMA_Handle * out_record,
    GLECMA_Failure * failure);

/** @brief The record of (identity, ordinal) in the realm, or `*out_found` false. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_record_find(GLECMA_Agent * agent, GLECMA_Handle realm,
    const uint8_t identity[GLECMA_IDENTITY_SIZE], uint32_t ordinal, GLECMA_Handle * out_record,
    bool * out_found, GLECMA_Failure * failure);

/**
 * @brief Gives a record its unit, or replaces it: the record takes a counted
 *   reference, and new constants and feedback slots; the number stays. A GC
 *   point.
 * @return ::GLECMA_ERR_INVALID for a unit that is not sealed, or whose
 *   identity or ordinal is not the record's.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_record_install(GLECMA_Agent * agent, GLECMA_Handle record,
    GLECMA_Unit * unit, GLECMA_Failure * failure);

/**
 * @brief The key a record keeps for name `index` of `unit`, or undefined: none
 *   kept yet, or a record that does not have this unit installed.
 *
 * Not an inline cache: it holds nothing about any object, only the atom the
 * name's text is interned as. It neither allocates nor collects.
 */
GLECMA_INTERNAL_API GLECMA_Value glecma_unit_record_name(const GLECMA_Agent * agent, GLECMA_Value record,
    const GLECMA_Unit * unit, uint32_t index);

/** @brief Keeps `key`, the atom of name `index` of `unit`, in the record that has
 *  the unit installed; nothing for another. Neither allocates nor collects. */
GLECMA_INTERNAL_API void glecma_unit_record_keep_name(GLECMA_Agent * agent, GLECMA_Value record,
    const GLECMA_Unit * unit, uint32_t index, GLECMA_Value key);

/** @brief Releases the record's unit, constants, names and feedback; the record and
 *  its number stay. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_record_flush(GLECMA_Agent * agent, GLECMA_Handle record,
    GLECMA_Failure * failure);

GLECMA_INTERNAL_API GLECMA_Result glecma_unit_record_view(const GLECMA_Agent * agent, GLECMA_Handle record,
    GLECMA_UnitRecordView * out);

/** @brief The unit of the record `record` names, or NULL: a word read now, with no handle, so there is nothing to refuse. */
GLECMA_INTERNAL_API const GLECMA_Unit * glecma_unit_record_unit(const GLECMA_Agent * agent, GLECMA_Value record);

/**
 * @brief The stream dispatch reads for a frame: the record's own (the per-context, per-unit stream
 *   a patch replaces), or the unit's bytes when the value is no record or the record has none.
 *   Plain C, no GC point; the pointer is good until the next GC point or patch.
 */
GLECMA_INTERNAL_API const uint8_t * glecma_unit_record_stream(const GLECMA_Agent * agent, GLECMA_Value record,
    const GLECMA_Unit * unit);

/**
 * @brief The heap string of a string constant of the record's unit, made on
 *   first use and then the same one. A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_record_string(GLECMA_Agent * agent, GLECMA_Handle record,
    uint32_t constant, GLECMA_Handle * out, GLECMA_Failure * failure);

/** @brief What a feedback slot names, weakly: undefined when empty or cleared. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_record_feedback(GLECMA_Agent * agent, GLECMA_Handle record,
    uint32_t slot, GLECMA_Handle * out, GLECMA_Failure * failure);
/** @brief Writes a feedback slot; the slot keeps nothing alive. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_record_set_feedback(GLECMA_Agent * agent, GLECMA_Handle record,
    uint32_t slot, GLECMA_Handle value, GLECMA_Failure * failure);
/** @brief Whether speculation on the slot has failed; false out of range. */
/** @brief The program the RegExp literal at feedback slot `slot` of the record (a word) made before, or undefined. Plain C. */
GLECMA_INTERNAL_API GLECMA_Value glecma_unit_record_program(const GLECMA_Agent * agent, GLECMA_Value record, uint32_t slot);
/** @brief Keeps `program` as the one of the literal at `slot`. A record with no unit keeps none. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_record_keep_program(GLECMA_Agent * agent, GLECMA_Handle record, uint32_t slot,
    GLECMA_Handle program, GLECMA_Failure * failure);
GLECMA_INTERNAL_API bool glecma_unit_record_speculation_failed(const GLECMA_Agent * agent,
    GLECMA_Handle record, uint32_t slot);
/** @brief Sets the slot's failed-speculation bit. */
GLECMA_INTERNAL_API GLECMA_Result glecma_unit_record_fail_speculation(GLECMA_Agent * agent,
    GLECMA_Handle record, uint32_t slot, GLECMA_Failure * failure);

/** @brief A new evaluation record for one evaluation in `realm` of the parse
 *  `identity` names. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_evaluation_new(GLECMA_Agent * agent, GLECMA_Handle realm,
    const uint8_t identity[GLECMA_IDENTITY_SIZE], GLECMA_Handle * out, GLECMA_Failure * failure);
/** @brief The record (ordinal) of the evaluation's realm and source, as a word, with its unit (NULL: none yet) and
 *  number; undefined when the realm has none, which the bind point then makes. Plain C: nothing is made. */
GLECMA_INTERNAL_API GLECMA_Value glecma_unit_record_peek(const GLECMA_Agent * agent, GLECMA_Value evaluation,
    uint32_t ordinal, const GLECMA_Unit ** out_unit, uint32_t * out_number);
/** @brief The evaluation's realm as a word, or undefined for a value that is no evaluation record. Plain C. */
GLECMA_INTERNAL_API GLECMA_Value glecma_evaluation_realm_word(const GLECMA_Agent * agent, GLECMA_Value evaluation);
/** @brief The evaluation's realm, in a new handle, and its source identity. */
GLECMA_INTERNAL_API GLECMA_Result glecma_evaluation_info(GLECMA_Agent * agent, GLECMA_Handle evaluation,
    GLECMA_Handle * out_realm, uint8_t out_identity[GLECMA_IDENTITY_SIZE], GLECMA_Failure * failure);
/** @brief The template object of site `site` of the unit `ordinal`, or
 *  `*out_found` false. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_evaluation_template(GLECMA_Agent * agent, GLECMA_Handle evaluation,
    uint32_t ordinal, uint32_t site, GLECMA_Handle * out, bool * out_found, GLECMA_Failure * failure);
/**
 * @brief Stores a site's template object, once. A GC point.
 * @param site_count The unit's template sites.
 * @return ::GLECMA_ERR_INVALID for a site that has its object already.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_evaluation_set_template(GLECMA_Agent * agent,
    GLECMA_Handle evaluation, uint32_t ordinal, uint32_t site, uint32_t site_count, GLECMA_Handle object,
    GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLECMA_SRC_UNIT_RECORDS_H
