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
 * The flags of a RegExp, checked in one place for a literal (an early error, clause 13.2.7.1) and for a pattern compiled at run
 * time (clause 22.2.3.3, RegExpInitialize). Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_REGEXP_PROGRAM_H
#define GHOTI_IO_GLECMA_SRC_REGEXP_PROGRAM_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "value/value.h"

#include <ghoti.io/regex/regex.h>
#include <ghoti.io/runtime-heap/type.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The flags, as bits: in the order of the `flags` getter (clause 22.2.6.4). */
enum {
  GLECMA_REGEXP_HAS_INDICES = 1u << 0,  ///< d
  GLECMA_REGEXP_GLOBAL = 1u << 1,       ///< g
  GLECMA_REGEXP_IGNORE_CASE = 1u << 2,  ///< i
  GLECMA_REGEXP_MULTILINE = 1u << 3,    ///< m
  GLECMA_REGEXP_DOT_ALL = 1u << 4,      ///< s
  GLECMA_REGEXP_UNICODE = 1u << 5,      ///< u
  GLECMA_REGEXP_UNICODE_SETS = 1u << 6, ///< v
  GLECMA_REGEXP_STICKY = 1u << 7,       ///< y
};

/** The edition of the pattern grammar, for a literal and a pattern compiled at run time alike. */
#define GLECMA_REGEXP_EDITION 17u

/** The deepest nesting a pattern may have: groups, and the alternations and classes in them. */
#define GLECMA_REGEXP_NESTING 256u

/** @brief Adds the flag that is the code unit `unit` to `*bits`.
 *  @return false, with `*bits` unchanged, for a unit that is no flag, a flag already there, or `u` and `v` together. */
GLECMA_INTERNAL_API bool glecma_regexp_flag_add(uint32_t * bits, uint32_t unit);

/** @brief The options `regex` compiles a pattern of these flags with: what `i`, `m`, `s`, `u` and `v` ask, over UTF-16. `d`,
 *  `g` and `y` do not reach the program. */
GLECMA_INTERNAL_API uint32_t glecma_regexp_options(uint32_t bits);

/**
 * @brief The compiled program of a pattern: a cell of its own, shared by every RegExp object made from the same source with the
 *   same options. What `regex` owns is not in an image: a restored program has none until the first use compiles it again.
 */
typedef struct GLECMA_RegexpProgram {
  GLECMA_Value source; ///< Traced: the [[OriginalSource]] it was compiled from.
  GLECMA_Value names;  ///< Traced: a slot array with the name of each group, or undefined for one that has none; undefined when
                       ///< no group has a name.
  GRX_Regex * regex;   ///< NULL before the compile and in a restored heap.
  GRX_Run * idle;      ///< A run nothing is using, kept for the next match; or NULL.
  uint32_t options;    ///< What `regex` was given: what `i`, `m`, `s`, `u` and `v` ask.
  uint32_t groups;     ///< Capturing groups, group 0 not counted.
} GLECMA_RegexpProgram;

GLECMA_INTERNAL_API const GRHEAP_Type * glecma_regexp_program_type(void);

/** @brief The program a word names, or NULL for any other value. */
GLECMA_INTERNAL_API GLECMA_RegexpProgram * glecma_regexp_program_of(const GLECMA_Agent * agent, GLECMA_Value v);

/**
 * @brief A match: the progress of one that is paused, and the answer of a finished one. A cell of its own, of a size that follows
 *   from the groups of its program. A run that is not finished lives in the context's allocator, and is not in an image: a cell
 *   with none starts its search again from `begin`, and `charged` keeps the work already reported from being reported twice.
 */
typedef struct GLECMA_RegexpMatch {
  GLECMA_Value program; ///< Traced.
  GLECMA_Value subject; ///< Traced: the string searched.
  GRX_Run * run;        ///< The search under way, or NULL.
  uint64_t charged;     ///< The work of the search that has been reported.
  uint32_t begin;       ///< Where the search began.
  uint32_t bits;        ///< The GLECMA_REGEXP_* flags of the object that asked.
  uint32_t groups;      ///< Capturing groups, group 0 not counted.
} GLECMA_RegexpMatch; ///< The ends of the groups follow it (::glecma_regexp_match_span).

/** @brief The ends of group 0 to `groups`, in code units, after the cell's fields: both UINT32_MAX for a group that took no
 *  part. */
static inline uint32_t * glecma_regexp_match_span(const GLECMA_RegexpMatch * m) {
  return (uint32_t *)((uintptr_t)m + sizeof(*m));
}

/** @brief The bytes of a match cell with this many capturing groups. */
static inline size_t glecma_regexp_match_size(uint32_t groups) {
  return sizeof(GLECMA_RegexpMatch) + 2u * ((size_t)groups + 1u) * sizeof(uint32_t);
}

GLECMA_INTERNAL_API const GRHEAP_Type * glecma_regexp_match_type(void);

/** @brief The match a word names, or NULL for any other value. */
GLECMA_INTERNAL_API GLECMA_RegexpMatch * glecma_regexp_match_of(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief The words of the record a RegExp object holds in its REGEXP_DATA slot (a slot array). */
enum {
  GLECMA_REGEXP_SOURCE,  ///< [[OriginalSource]].
  GLECMA_REGEXP_FLAGS,   ///< [[OriginalFlags]], as given.
  GLECMA_REGEXP_BITS,    ///< The flags as GLECMA_REGEXP_* bits, a Number.
  GLECMA_REGEXP_PROGRAM, ///< The program.
  GLECMA_REGEXP_REALM,   ///< The realm that made the object ([[Realm]] of the legacy RegExp features proposal).
  GLECMA_REGEXP_LEGACY,  ///< Whether it was made for %RegExp% itself ([[LegacyFeaturesEnabled]]).
  GLECMA_REGEXP_WORDS,
};

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_REGEXP_PROGRAM_H */
