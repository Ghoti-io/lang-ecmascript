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
 * Strings: immutable sequences of UTF-16 code units, lone surrogates and NUL
 * included (ECMA-262 clause 6.1.4), held as heap cells under the String tag
 * of the value word. Never installed.
 *
 * A string's text is a movable heap object. No pointer into it is kept
 * across a GC point: every function here that allocates takes its operands
 * as handles and finds them again after the allocation, and the functions on
 * words (`glecma_string_value_*`) never allocate.
 *
 * Two flat forms are built, chosen by the representation measurement in
 * documentation/design.md, "Strings": a string whose code units all fit in
 * eight bits is held as one byte a unit (::GLECMA_STRING_LATIN1), any other
 * as sixteen bits a unit (::GLECMA_STRING_UTF16). Which form holds a string
 * is never observable: equality, ordering and the hash are over code units
 * and agree across forms, and a test instrument
 * (::glecma_string_set_latin1_form) makes every string in the sixteen-bit
 * form so that every pair of forms is checked.
 *
 * A long concatenation or substring may share text, and so the form, with the string it is made
 * from instead of copying it (documentation/design.md, "Strings"). That is not
 * observable either: such a string is read like any other, reading it never
 * allocates, and its text never changes.
 *
 * Every string's length is at most the agent's `string_units` option; an
 * operation whose result would be longer is refused with ::GLECMA_ERR_LIMIT
 * naming `string_units`, and nothing changes.
 */

#ifndef GHOTI_IO_GLECMA_SRC_STRING_STR_H
#define GHOTI_IO_GLECMA_SRC_STRING_STR_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "value/value.h"

#include <ghoti.io/cutil/utf.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/type.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The kinds a string's header can name. The field is eight bits wide. */
typedef enum {
  GLECMA_STRING_LATIN1 = 0, ///< One byte a code unit; every unit is below 0x100.
  GLECMA_STRING_UTF16 = 1,  ///< Sixteen bits a code unit, host byte order.
  GLECMA_STRING_KIND_COUNT
} GLECMA_StringKind;

/** @brief The largest value the `string_units` option accepts: every length
 *  and every index is then an int32, so a string's `length` is always a
 *  Number in the int32 form. */
#define GLECMA_STRING_UNITS_MAX UINT32_C(0x7FFFFFFF)

/** @brief The heap types: a string that holds its text, a leaf (it holds no
 *  reference); a string whose text another cell holds; and text that several
 *  strings share and a concatenation adds to, which is no string. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_string_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_string_view_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_string_buffer_type(void);

/**
 * @brief Whether strings whose units all fit in eight bits are made in the
 *   Latin-1 form (the default), and the test instrument that forces every
 *   string made afterwards into the sixteen-bit form. Process-wide; set only
 *   while no other thread uses the library.
 */
GLECMA_INTERNAL_API bool glecma_string_latin1_form(void);
GLECMA_INTERNAL_API void glecma_string_set_latin1_form(bool on);

/* ---- Making a string ------------------------------------------------------ */

/**
 * @brief Makes a string of `n` code units, one per byte of `units` (each byte
 *   is the code unit of the same value), and a handle to it in the top scope.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `string_units` when `n` is
 *   above the agent's cap (nothing of `units` is read), `handles` or
 *   `memory`; ::GLECMA_ERR_OOM; ::GLECMA_ERR_INVALID for a NULL agent or
 *   output, NULL `units` with `n` above zero, or no open scope. A refusal
 *   leaves the heap and the scope as they were.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_from_latin1(GLECMA_Agent * agent,
    const uint8_t * units, size_t n, GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief Makes a string of `n` UTF-16 code units, any values, lone
 *  surrogates included. As ::glecma_string_from_latin1. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_from_utf16(GLECMA_Agent * agent,
    const uint16_t * units, size_t n, GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/**
 * @brief Makes a string from `n` bytes of UTF-8, converted by cutil's
 *   length-delimited conversion under `rule`: ::GCU_UTF_REFUSE refuses
 *   ill-formed input, ::GCU_UTF_REPLACE makes each ill-formed piece U+FFFD,
 *   ::GCU_UTF_CARRY reads an unpaired surrogate's three-byte form (WTF-8) as
 *   that code unit. NUL is an ordinary character.
 * @return As ::glecma_string_from_latin1 (the cap is applied to the code units
 *   the conversion gives), and ::GLECMA_ERR_CORRUPT for input the rule
 *   refuses, with the byte offset of the first refused sequence in the
 *   failure record's `location.offset`; ::GLECMA_ERR_INVALID also for a rule
 *   outside the list.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_from_utf8(GLECMA_Agent * agent,
    const char * bytes, size_t n, GCU_Utf_Rule rule, GLECMA_Handle * out_handle,
    GLECMA_Failure * failure);

/**
 * @brief Concatenates two strings (the `+` of two strings, in
 *   ApplyStringOrNumericBinaryOperator, clause 13.15.3): a new string of `a`'s units then `b`'s, and a
 *   handle to it. When either is empty the handle names the other.
 * @return As ::glecma_string_from_latin1, ::GLECMA_ERR_LIMIT naming
 *   `string_units` when the sum of the lengths is above the cap, and
 *   ::GLECMA_ERR_INVALID when a handle does not hold a string.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_concat(GLECMA_Agent * agent, GLECMA_Handle a,
    GLECMA_Handle b, GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The most code units a string operation handles between two reports of its work to a polling caller:
 *  the engine's poll interval (documentation/design.md, "Kernels"). */
#define GLECMA_STRING_WORK_CHUNK 4096u

/** @brief A caller that wants to know how much work a long string operation has done: `work` is called with each
 *  chunk's code units, between chunks, and answers false to stop (the run is unwinding). */
typedef struct GLECMA_StringPoll {
  bool (*work)(void * context, uint64_t units);
  void * context;
  bool aborted; ///< Set when `work` answered false; the operation then answered ::GLECMA_ERR_LIMIT.
} GLECMA_StringPoll;

/** @brief ::glecma_string_concat, reporting its work in chunks. `poll` may be NULL. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_concat_polled(GLECMA_Agent * agent, GLECMA_Handle a,
    GLECMA_Handle b, GLECMA_Handle * out_handle, GLECMA_StringPoll * poll, GLECMA_Failure * failure);

/** @brief ::glecma_string_compare in chunks that report their work; `out_order` is -1, 0 or 1. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_compare_polled(GLECMA_Agent * agent, GLECMA_Handle a,
    GLECMA_Handle b, int * out_order, GLECMA_StringPoll * poll, GLECMA_Failure * failure);

/** @brief ::glecma_string_equal in chunks that report their work. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_equal_polled(GLECMA_Agent * agent, GLECMA_Handle a,
    GLECMA_Handle b, bool * out_equal, GLECMA_StringPoll * poll, GLECMA_Failure * failure);

/**
 * @brief The substring of the units from `start` up to, not including, `end`
 *   (clause 6.1.4's substring), and a handle to it. The whole string is the
 *   string itself.
 * @return As ::glecma_string_concat; ::GLECMA_ERR_INVALID for `start` above
 *   `end` or `end` above the length.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_substring(GLECMA_Agent * agent, GLECMA_Handle s,
    uint32_t start, uint32_t end, GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief ::glecma_string_substring, reporting its work in chunks. `poll` may be NULL. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_substring_polled(GLECMA_Agent * agent, GLECMA_Handle s,
    uint32_t start, uint32_t end, GLECMA_Handle * out_handle, GLECMA_StringPoll * poll, GLECMA_Failure * failure);

/* ---- Reading a string ----------------------------------------------------- */

/** @brief A string's length in code units. ::GLECMA_ERR_INVALID when the
 *  handle does not hold a string of the agent's heap. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_length(const GLECMA_Agent * agent, GLECMA_Handle s,
    uint32_t * out_length);

/** @brief The code unit at `index`; ::GLECMA_ERR_INVALID at or past the end. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_unit_at(const GLECMA_Agent * agent, GLECMA_Handle s,
    uint32_t index, uint16_t * out_unit);

/** @brief Copies `count` code units from `start` into `out` as UTF-16;
 *  ::GLECMA_ERR_INVALID for a range past the end. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_units(const GLECMA_Agent * agent, GLECMA_Handle s,
    uint32_t start, uint32_t count, uint16_t * out);

/** @brief The form a string is held in, for a test. ::GLECMA_ERR_INVALID
 *  when the handle does not hold a string. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_kind(const GLECMA_Agent * agent, GLECMA_Handle s,
    GLECMA_StringKind * out_kind);

/** @brief Whether two strings have the same code units, whatever their
 *  forms. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_equal(const GLECMA_Agent * agent, GLECMA_Handle a,
    GLECMA_Handle b, bool * out_equal);

/** @brief The specification's code-unit order (IsLessThan of two strings,
 *  clause 7.2.12): negative when `a` is before `b`, zero when equal,
 *  positive after. A proper prefix is before. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_compare(const GLECMA_Agent * agent, GLECMA_Handle a,
    GLECMA_Handle b, int * out_order);

/** @brief The string's hash under the agent's hash seed, over its code units,
 *  so that equal strings hash equally in every form. Cached in the header. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_hash(GLECMA_Agent * agent, GLECMA_Handle s,
    uint32_t * out_hash);

/**
 * @brief Converts a string to UTF-8 by cutil's length-delimited conversion:
 *   a pair of surrogates is its four-byte scalar; an unpaired surrogate is
 *   refused under ::GCU_UTF_REFUSE (the well-formed conversion), is U+FFFD
 *   under ::GCU_UTF_REPLACE (the specification's lossy rule, as
 *   `String.prototype.toWellFormed` replaces it), and is its three-byte form
 *   under ::GCU_UTF_CARRY. No terminator is written.
 * @param out The destination, or NULL to measure (then `capacity` is 0).
 * @param written Receives the bytes written, or needed when measuring or
 *   when `capacity` is too small.
 * @return ::GLECMA_OK; ::GLECMA_ERR_CORRUPT under ::GCU_UTF_REFUSE for an
 *   unpaired surrogate, its index in `location.offset`;
 *   ::GLECMA_ERR_INVALID for a destination too small (nothing is written),
 *   a handle that does not hold a string, or a rule outside the list.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_to_utf8(const GLECMA_Agent * agent, GLECMA_Handle s,
    GCU_Utf_Rule rule, char * out, size_t capacity, size_t * written, GLECMA_Failure * failure);

/* ---- The same on words, which never allocate ------------------------------ */

/** @brief The cell a word names when it is a string of the agent's heap; NULL
 *  otherwise. */
GLECMA_INTERNAL_API void * glecma_string_cell(const GLECMA_Agent * agent, GLECMA_Value value);

/** @brief The length of a string word. Only for a word ::glecma_string_cell
 *  accepts. */
GLECMA_INTERNAL_API uint32_t glecma_string_value_length(GLECMA_Value s);

/** @brief The bytes of a string held in eight bits a unit, or NULL for one that is not. The address holds until the next
 *  allocation or poll. */
GLECMA_INTERNAL_API const uint8_t * glecma_string_value_latin1(GLECMA_Value s);

/** @brief The units of a string held in sixteen bits a unit, or NULL for one that is not; as
 *  ::glecma_string_value_latin1. */
GLECMA_INTERNAL_API const uint16_t * glecma_string_value_utf16(GLECMA_Value s);

/** @name A text written where it will stay
 *
 * ::glecma_string_new_space makes a string of `n` units, every one U+0000, held in sixteen bits a unit when `wide` and
 * otherwise in the form of a string of eight-bit units; the two writers fill it, before anything else sees it, and a
 * wide one is given a unit above U+00FF. Past the `string_units` cap is ::GLECMA_ERR_LIMIT; a refusal changes
 * nothing. */
///@{
GLECMA_INTERNAL_API GLECMA_Result glecma_string_new_space(GLECMA_Agent * agent, size_t n, bool wide,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);
GLECMA_INTERNAL_API void glecma_string_write_latin1(GLECMA_Value s, uint32_t at, const uint8_t * units, size_t n);
GLECMA_INTERNAL_API void glecma_string_write_utf16(GLECMA_Value s, uint32_t at, const uint16_t * units, size_t n);
///@}

/** @brief The code unit at `index` of a string word; `index` below its
 *  length. */
GLECMA_INTERNAL_API uint16_t glecma_string_value_unit_at(GLECMA_Value s, uint32_t index);

/** @brief Whether two string words have the same code units. */
GLECMA_INTERNAL_API bool glecma_string_value_equal(GLECMA_Value a, GLECMA_Value b);

/** @brief The code-unit order of two string words, as ::glecma_string_compare. */
GLECMA_INTERNAL_API int glecma_string_value_compare(GLECMA_Value a, GLECMA_Value b);

/** @brief The hash of a string word under the agent's seed; cached. */
GLECMA_INTERNAL_API uint32_t glecma_string_value_hash(const GLECMA_Agent * agent, GLECMA_Value s);

/** @brief The hash of code units under a seed, the function the cached hash
 *  is: for a test's reference. */
GLECMA_INTERNAL_API uint32_t glecma_string_hash_units(uint64_t seed, const uint16_t * units, size_t n);

/** @brief The same hash of units that each fit in a byte (the code unit of
 *  each byte's value): equal to ::glecma_string_hash_units of the same units. */
GLECMA_INTERNAL_API uint32_t glecma_string_hash_latin1(uint64_t seed, const uint8_t * units, size_t n);

/** @brief The hash of a string word under a seed, not cached: what a rehash
 *  computes before it commits the seed. */
GLECMA_INTERNAL_API uint32_t glecma_string_value_hash_under(uint64_t seed, GLECMA_Value s);

/* ---- For the atom table ---------------------------------------------------- */

/** @brief Whether a string word is an atom: the one string of its code units
 *  in the agent's atom table (src/key/). */
GLECMA_INTERNAL_API bool glecma_string_value_is_atom(GLECMA_Value s);

/** @brief Makes a string word the atom of its units. Only the atom table
 *  calls it, in the same step that puts the word in the table. */
GLECMA_INTERNAL_API void glecma_string_value_mark_atom(GLECMA_Value s);

/** @brief Whether a string word holds exactly these `n` units: bytes when
 *  `wide` is false (each the unit of its value), UTF-16 otherwise. */
GLECMA_INTERNAL_API bool glecma_string_value_equals_units(GLECMA_Value s, const void * units, size_t n,
    bool wide);

/**
 * @brief Makes a string of `n` units (bytes when `wide` is false, UTF-16
 *   otherwise) and returns its word, with no handle: the caller puts the word
 *   where the collector finds it before its next GC point. The caller applies
 *   the `string_units` cap (the engine's own names, the well-known symbols'
 *   descriptions, are made whatever it is).
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `memory`; ::GLECMA_ERR_OOM.
 *   The allocation is a GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_make_word(GLECMA_Agent * agent, const void * units, size_t n,
    bool wide, GRHEAP_Lifetime lifetime, GLECMA_Value * out_word, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_STRING_STR_H */
