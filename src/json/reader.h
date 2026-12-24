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
 * The reader of JSON text (ECMA-404; documentation/design.md, "JSON"): it makes the value of a text in parts of a bounded number of code units,
 * with everything it knows between two of them in one heap object, and uses no native stack however deep the text nests. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_JSON_READER_H
#define GHOTI_IO_GLECMA_SRC_JSON_READER_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "core/work.h"
#include "interp/convert.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/type.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What a part of the reading came to. */
typedef enum GLECMA_JsonStep {
  GLECMA_JSON_MORE = 0, ///< There is more to read.
  GLECMA_JSON_DONE,     ///< The value is made.
  GLECMA_JSON_SYNTAX,   ///< The text is no JSON text from the unit `at` on, or ends too soon when that is its length.
  GLECMA_JSON_NESTING,  ///< More containers are open at `at` than the cap lets there be.
  GLECMA_JSON_THREW,    ///< An array or an object could not take what the text has for it: the exception is pending.
} GLECMA_JsonStep;

/** @brief The reader's state between two parts. Where it is in the grammar, and nothing of the text: the text is given again to each part. */
typedef struct GLECMA_JsonReader {
  GLECMA_Value container; ///< The innermost open array or object, or undefined.
  GLECMA_Value key;       ///< The property the next value is for, when the container is an object.
  GLECMA_Value children;  ///< The records of the container's values: an array of them, or an object without a prototype, by name.
  GLECMA_Value levels;    ///< The containers around it: a slot array, linked to the one before it.
  GLECMA_Value token;     ///< The string being written.
  GLECMA_Value value;     ///< The value just read.
  GLECMA_Value record;    ///< Its record, where records are kept.
  uint64_t nesting;       ///< How many containers may be open.
  uint64_t open;          ///< How many are.
  uint64_t first_level;   ///< The level the stretch in `levels` begins with.
  uint32_t phase;         ///< Where in the grammar the reader is.
  uint32_t records;       ///< Whether records are kept.
  uint32_t at;            ///< The next unit to read.
  uint32_t start;         ///< Where the token began.
  uint32_t end;           ///< Where its content ended.
  uint32_t length;        ///< The units of the string the token stands for.
  uint32_t written;       ///< Those that have been written.
  uint32_t wide;          ///< The string has a unit above U+00FF.
  uint32_t escaped;       ///< The token has an escape.
  uint32_t naming;        ///< The string is a property's name.
  uint32_t negative;      ///< The numeral begins with a minus sign.
  uint32_t below;         ///< Its exponent does.
  int64_t exponent;       ///< The exponent.
  GLECMA_Digits digits;   ///< The numeral's digits.
} GLECMA_JsonReader;

/** @brief The reader's heap type. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_json_reader_type(void);

/** @brief Whether a word names a reader. */
GLECMA_INTERNAL_API bool glecma_value_is_json_reader(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief A new reader at the start of a text, with at most `nesting` containers open at a time. */
GLECMA_INTERNAL_API GLECMA_Result glecma_json_reader_new(GLECMA_Agent * agent, bool records, uint64_t nesting, GLECMA_Handle * out_reader,
    GLECMA_Failure * failure);

/**
 * @brief Reads on, until `units` of work are done or the reading has ended, and at most ::GLECMA_WORK_CHUNK more than that. Objects are of the
 *   running realm.
 *
 * Without records the value is what the text means. With them it is a record: an array without a prototype of the value and, for a
 * primitive, where its source text begins and ends; for an array, an array of its elements' records; for an object, an object
 * without a prototype that has its properties' records by name.
 *
 * @param text The String, the same in every part.
 * @param out Written with ::GLECMA_JSON_DONE: the value or its record.
 * @param out_at The unit reached.
 * @param out_spent The work done.
 * @param poll For a name longer than a part, which becomes a key at once; may be NULL.
 * @return ::GLECMA_OK with `*out_step`; else a refusal for memory (the reader goes on from the last thing it finished), or ::GLECMA_ERR_LIMIT
 *   with `poll->aborted` set.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_json_read(GLECMA_Agent * agent, GLECMA_Handle reader, GLECMA_Handle text, uint32_t units,
    GLECMA_Handle out, GLECMA_JsonStep * out_step, uint32_t * out_at, uint64_t * out_spent, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_JSON_READER_H */
