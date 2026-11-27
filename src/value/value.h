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
 * The value word: how every ECMAScript language value and every internal
 * sentinel is held in one 64-bit word. Never installed.
 *
 * The encoding is NaN-boxing with references tagged (candidate A of the
 * value-word measurement in documentation/design.md, "The value word"). A
 * Number that is not an int32 is its IEEE 754 bit pattern, with every NaN
 * canonicalized to one pattern; every other kind lives in the negative
 * quiet-NaN space, which no canonical double occupies, with a tag in bits 48
 * to 63 and a payload in bits 0 to 47:
 *
 * | Bits 63..48 | Kind | Payload |
 * | --- | --- | --- |
 * | below 0xFFF8 (and 0x7FF8 for NaN) | a Number held as a double | the rest of the bits |
 * | 0xFFF8 | never a word (the pattern some hardware gives a NaN result) | |
 * | 0xFFF9 | a Number held as an int32 | the int32, in bits 0..31 |
 * | 0xFFFA | undefined, null, a Boolean or an internal sentinel | its code |
 * | 0xFFFB | reserved: the spare reference-like tag, for an immediate the optimizing tier may add | none; unused |
 * | 0xFFFC | an object, or an internal heap cell script never sees | the address |
 * | 0xFFFD | a String | the address |
 * | 0xFFFE | a Symbol | the address |
 * | 0xFFFF | a BigInt | the address |
 *
 * The word encodes 48 address bits on every target. An address is the
 * payload as it is, with no shift and no base; nothing here assumes the top
 * byte of a pointer is zero: the attach check refuses a heap whose reported
 * address range is wider than ::GLECMA_VALUE_ADDRESS_BITS, and the heap then
 * refuses any block it is given above that range, so every address the engine
 * encodes fits.
 *
 * Every word is reached through the functions in this header, so a change of
 * encoding is contained here (the measurement is taken again under the
 * interpreter's dispatch loop, which decides whether it stands).
 */

#ifndef GHOTI_IO_GLECMA_SRC_VALUE_VALUE_H
#define GHOTI_IO_GLECMA_SRC_VALUE_VALUE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/runtime-core/b/roots.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One value word. */
typedef uint64_t GLECMA_Value;

/** @brief How many address bits a reference word encodes, on every target. */
#define GLECMA_VALUE_ADDRESS_BITS 48u

/** @brief The bits of a reference word that carry the address. */
#define GLECMA_VALUE_ADDRESS_MASK UINT64_C(0x0000FFFFFFFFFFFF)

/** @brief The one NaN a Number word holds. */
#define GLECMA_VALUE_CANONICAL_NAN UINT64_C(0x7FF8000000000000)

/** @brief The tags, the top sixteen bits of a word that is not a double. */
#define GLECMA_TAG_INT32 UINT64_C(0xFFF9)
#define GLECMA_TAG_MISC UINT64_C(0xFFFA)
/** The spare reference-like tag: reserved for an immediate the optimizing
 *  tier may add (a small BigInt, if a measurement there asks for one). Nothing
 *  makes or reads a word with it before then. */
#define GLECMA_TAG_SPARE UINT64_C(0xFFFB)
#define GLECMA_TAG_OBJECT UINT64_C(0xFFFC)
#define GLECMA_TAG_STRING UINT64_C(0xFFFD)
#define GLECMA_TAG_SYMBOL UINT64_C(0xFFFE)
#define GLECMA_TAG_BIGINT UINT64_C(0xFFFF)

#define GLECMA_VALUE_TAG_SHIFT 48u

/** @brief The first word that is not a double: everything at or above it is
 *  tagged. (0xFFF8..., the pattern below the first tag, is never made.) */
#define GLECMA_VALUE_FIRST_TAGGED (GLECMA_TAG_INT32 << GLECMA_VALUE_TAG_SHIFT)

/** @brief The reference tag test: a word is a reference exactly when these
 *  bits are all set (the four reference tags 0xFFFC to 0xFFFF). */
#define GLECMA_VALUE_REFERENCE_BITS UINT64_C(0xFFFC000000000000)

/** @brief The codes of the words under ::GLECMA_TAG_MISC. */
typedef enum {
  GLECMA_MISC_UNDEFINED = 0,
  GLECMA_MISC_NULL = 1,
  GLECMA_MISC_FALSE = 2,
  GLECMA_MISC_TRUE = 3,
  /** A binding that exists and has not been initialized (the temporal dead
   *  zone). No script value equals it. */
  GLECMA_MISC_UNINITIALIZED = 4,
  /** An element slot that holds nothing. No script value equals it. */
  GLECMA_MISC_HOLE = 5,
  /** Absent or pending: a result not yet produced, a lookup that found
   *  nothing. No script value equals it. */
  GLECMA_MISC_ABSENT = 6,
  GLECMA_MISC_COUNT
} GLECMA_MiscCode;

static inline GLECMA_Value glecma_value_tagged(uint64_t tag, uint64_t payload) {
  return (tag << GLECMA_VALUE_TAG_SHIFT) | (payload & GLECMA_VALUE_ADDRESS_MASK);
}

static inline uint64_t glecma_value_tag(GLECMA_Value v) {
  return v >> GLECMA_VALUE_TAG_SHIFT;
}

#define GLECMA_UNDEFINED glecma_value_tagged(GLECMA_TAG_MISC, GLECMA_MISC_UNDEFINED)
#define GLECMA_NULL glecma_value_tagged(GLECMA_TAG_MISC, GLECMA_MISC_NULL)
#define GLECMA_FALSE glecma_value_tagged(GLECMA_TAG_MISC, GLECMA_MISC_FALSE)
#define GLECMA_TRUE glecma_value_tagged(GLECMA_TAG_MISC, GLECMA_MISC_TRUE)
#define GLECMA_UNINITIALIZED glecma_value_tagged(GLECMA_TAG_MISC, GLECMA_MISC_UNINITIALIZED)
#define GLECMA_HOLE glecma_value_tagged(GLECMA_TAG_MISC, GLECMA_MISC_HOLE)
#define GLECMA_ABSENT glecma_value_tagged(GLECMA_TAG_MISC, GLECMA_MISC_ABSENT)

/* ---- Classes ------------------------------------------------------------ */

/** @brief Whether the word is a Number held as a double. */
static inline bool glecma_value_is_double(GLECMA_Value v) {
  return v < GLECMA_VALUE_FIRST_TAGGED;
}

/** @brief Whether the word is a Number held as an int32. */
static inline bool glecma_value_is_int32(GLECMA_Value v) {
  return glecma_value_tag(v) == GLECMA_TAG_INT32;
}

/** @brief Whether the word is a Number, in either form. */
static inline bool glecma_value_is_number(GLECMA_Value v) {
  return v < (GLECMA_TAG_MISC << GLECMA_VALUE_TAG_SHIFT);
}

/** @brief Whether the word names a heap cell: the reference tag test, which is
 *  exactly the one this engine's codec states. */
static inline bool glecma_value_is_reference(GLECMA_Value v) {
  return (v & GLECMA_VALUE_REFERENCE_BITS) == GLECMA_VALUE_REFERENCE_BITS;
}

static inline bool glecma_value_is_object(GLECMA_Value v) {
  return glecma_value_tag(v) == GLECMA_TAG_OBJECT;
}
static inline bool glecma_value_is_string(GLECMA_Value v) {
  return glecma_value_tag(v) == GLECMA_TAG_STRING;
}
static inline bool glecma_value_is_symbol(GLECMA_Value v) {
  return glecma_value_tag(v) == GLECMA_TAG_SYMBOL;
}
static inline bool glecma_value_is_bigint(GLECMA_Value v) {
  return glecma_value_tag(v) == GLECMA_TAG_BIGINT;
}
static inline bool glecma_value_is_undefined(GLECMA_Value v) {
  return v == GLECMA_UNDEFINED;
}
static inline bool glecma_value_is_null(GLECMA_Value v) {
  return v == GLECMA_NULL;
}
static inline bool glecma_value_is_boolean(GLECMA_Value v) {
  return v == GLECMA_TRUE || v == GLECMA_FALSE;
}
/** @brief Whether the word is one of the internal sentinels, which no script
 *  value equals. */
static inline bool glecma_value_is_sentinel(GLECMA_Value v) {
  return v == GLECMA_UNINITIALIZED || v == GLECMA_HOLE || v == GLECMA_ABSENT;
}

/* ---- References --------------------------------------------------------- */

/** @brief A reference word for a heap cell. `tag` is one of the four reference
 *  tags; `cell` is a payload start the heap gave, which the attach check
 *  guarantees fits ::GLECMA_VALUE_ADDRESS_BITS. */
static inline GLECMA_Value glecma_value_from_cell(uint64_t tag, const void * cell) {
  return (tag << GLECMA_VALUE_TAG_SHIFT) | ((uint64_t)(uintptr_t)cell & GLECMA_VALUE_ADDRESS_MASK);
}

/** @brief The cell a reference word names. Only for a word that passes
 *  ::glecma_value_is_reference. */
static inline void * glecma_value_cell(GLECMA_Value v) {
  return (void *)(uintptr_t)(v & GLECMA_VALUE_ADDRESS_MASK);
}

/* ---- Booleans ----------------------------------------------------------- */

static inline GLECMA_Value glecma_value_from_bool(bool b) {
  return b ? GLECMA_TRUE : GLECMA_FALSE;
}

/* ---- Numbers ------------------------------------------------------------ */

/** @brief A double's bit pattern, independent of byte order. */
static inline uint64_t glecma_double_bits(double d) {
  uint64_t bits;
  memcpy(&bits, &d, sizeof(bits));
  return bits;
}

static inline double glecma_bits_double(uint64_t bits) {
  double d;
  memcpy(&d, &bits, sizeof(d));
  return d;
}

/**
 * @brief The one internal constructor of a Number from a double.
 *
 * Every NaN becomes ::GLECMA_VALUE_CANONICAL_NAN, so that no payload a double
 * carries in from outside the engine can forge a tagged word. An integral
 * value in int32 range other than -0 is held as an int32 while the int32 form
 * is on (::glecma_value_int32_form); which form holds a Number is never
 * observable.
 */
GLECMA_INTERNAL_API GLECMA_Value glecma_number(double d);

/** @brief The Number an int32 makes; always the int32 form while it is on. */
GLECMA_INTERNAL_API GLECMA_Value glecma_number_from_int32(int32_t i);

/** @brief The double a Number word holds, in either form. Only for a word that
 *  passes ::glecma_value_is_number. */
static inline double glecma_number_value(GLECMA_Value v) {
  if (glecma_value_is_int32(v)) {
    return (double)(int32_t)(uint32_t)v;
  }
  return glecma_bits_double(v);
}

/** @brief The int32 of a word in the int32 form. */
static inline int32_t glecma_value_int32(GLECMA_Value v) {
  return (int32_t)(uint32_t)v;
}

/**
 * @brief Whether the int32 form is used for integral Numbers (the default),
 *   and the test instrument that forces it off.
 *
 * Every operation that could tell the forms apart is tested with the form
 * forced each way. The switch is process-wide and is set only while no other
 * thread uses the library.
 */
GLECMA_INTERNAL_API bool glecma_value_int32_form(void);
GLECMA_INTERNAL_API void glecma_value_set_int32_form(bool on);

/** @brief Number::equal (clause 6.1.6.1.13): IEEE equality; NaN equals
 *  nothing and the two zeros are equal. */
GLECMA_INTERNAL_API bool glecma_number_equal(GLECMA_Value x, GLECMA_Value y);

/** @brief Number::sameValue (clause 6.1.6.1.14): NaN is NaN, and the two
 *  zeros differ. */
GLECMA_INTERNAL_API bool glecma_number_same_value(GLECMA_Value x, GLECMA_Value y);

/** @brief Number::sameValueZero (clause 6.1.6.1.15): NaN is NaN, and the two
 *  zeros are the same. */
GLECMA_INTERNAL_API bool glecma_number_same_value_zero(GLECMA_Value x, GLECMA_Value y);

/* ---- The codecs --------------------------------------------------------- */

/**
 * @brief This engine's value codec: the reference tag test and the decode
 *   (`address = word & GLECMA_VALUE_ADDRESS_MASK`). Every heap type of this
 *   engine and its root source name it, so the words are read this way
 *   whatever codec the heap or another engine uses.
 */
extern const GRCORE_ValueCodec glecma_value_codec;

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_VALUE_VALUE_H */
