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
 * The C fast paths of the script-running conversions (ToPrimitive, ToString, ToNumber, ToPropertyKey and the
 * object-reading half of ToPropertyDescriptor). Each one completes, or declines, or reports the TypeError the
 * clause throws, and does so before anything observable has happened: a declined operand (an object whose
 * conversion would run script or read an accessor) is left exactly as it was. Until the routines of milestone 3
 * story 3a exist, a declined operand ends the run with the internal unsupported reason.
 */

#ifndef GHOTI_IO_GLECMA_SRC_INTERP_CONVERT_H
#define GHOTI_IO_GLECMA_SRC_INTERP_CONVERT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "object/object.h"
#include "string/str.h"
#include "value/value.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What a fast path did. */
typedef enum {
  GLECMA_CONV_DONE = 0,  ///< The conversion is complete; the output is set.
  GLECMA_CONV_DECLINED,  ///< Nothing happened; the general routine must run (an object, a BigInt, a long String).
  GLECMA_CONV_TYPE_ERROR ///< The clause throws a TypeError (a Symbol, a BigInt to a Number).
} GLECMA_ConvStatus;

/** @brief The significant digits of a numeral that are kept. No double and no point halfway between two neighbors has more than 767 of them, so
 *  past this many all that can matter is whether one is not zero, which a last digit 1 stands for. */
#define GLECMA_DIGITS_KEPT 800u

/** @brief The digits of a numeral as they are read. A numeral of any length is read exactly, in parts, and without an allocation. */
typedef struct GLECMA_Digits {
  char kept[GLECMA_DIGITS_KEPT + 1u]; ///< The digits, from the first that is not zero on.
  uint32_t count;                     ///< How many are kept.
  int64_t scale;                      ///< The value is the kept digits times the radix to this power.
  bool any;                           ///< A digit was read, a leading zero among them.
  bool more;                          ///< A digit that was not kept is not zero.
} GLECMA_Digits;

/** @brief No digits yet. */
GLECMA_INTERNAL_API void glecma_digits_begin(GLECMA_Digits * d);

/** @brief The next digit, `fraction` when it is behind the point. */
GLECMA_INTERNAL_API void glecma_digits_take(GLECMA_Digits * d, char c, bool fraction);

/** @brief The Number nearest to the decimal digits taken, times ten to the scale. Ends the taking. */
GLECMA_INTERNAL_API double glecma_digits_decimal(GLECMA_Digits * d, bool negative);

/** @brief Number::toString (clause 6.1.6.1.20) of `d` in radix 10: writes its characters, with no terminator, and answers
 *  how many. */
#define GLECMA_NUMBER_TEXT_MAX 48u
GLECMA_INTERNAL_API size_t glecma_number_text(double d, char text[GLECMA_NUMBER_TEXT_MAX]);

/** @brief The same as a new string in a handle. */
GLECMA_INTERNAL_API GLECMA_Result glecma_number_to_string(GLECMA_Agent * agent, double d, GLECMA_Handle * out,
    GLECMA_Failure * failure);

/** @brief Number::exponentiate (clause 6.1.6.1.3), of `**` and of Math.pow: `math`'s power but for a NaN exponent, and
 *  for an infinite one of a base of magnitude 1, which are NaN here and 1 in IEEE 754. */
GLECMA_INTERNAL_API double glecma_number_exponentiate(double base, double exponent);

/** @brief Whether `v` is a String of a poll interval's code units or more: work on all of its units is then a polled
 *  kernel's, never a fast path's. */
GLECMA_INTERNAL_API bool glecma_value_is_long_text(GLECMA_Value v);

/** @brief Whether `v` is long text that no property key has been made of: a String ::glecma_value_is_long_text says is
 *  long and that is no atom. Making a key of it reads all of it, which the polled kernel `string_to_key` does. */
GLECMA_INTERNAL_API bool glecma_value_is_unkeyed_text(GLECMA_Value v);

/** @brief StringToNumber (clause 7.1.4.1.1) of a String, reporting the units it reads; NaN for a string that is no
 *  numeric literal. False, with `poll->aborted` set, when the poll ended the run. */
GLECMA_INTERNAL_API bool glecma_string_to_number_polled(GLECMA_Agent * agent, GLECMA_Handle string, double * out,
    GLECMA_WorkPoll * poll);

/** @brief parseFloat (clause 19.2.4) of a String, and parseInt (clause 19.2.5) of a String and a radix, 0 for none
 *  given; as ::glecma_string_to_number_polled. */
GLECMA_INTERNAL_API bool glecma_string_parse_float_polled(GLECMA_Agent * agent, GLECMA_Handle string, double * out,
    GLECMA_WorkPoll * poll);
GLECMA_INTERNAL_API bool glecma_string_parse_int_polled(GLECMA_Agent * agent, GLECMA_Handle string, int32_t radix,
    double * out, GLECMA_WorkPoll * poll);

/** @brief Whether a code unit is white space or a line terminator (clauses 12.2 and 12.3), as the string-to-number and
 *  string-to-BigInt conversions trim them. */
GLECMA_INTERNAL_API bool glecma_unit_is_space(uint16_t unit);

/** @brief ToPrimitive of `v`: DONE with `*out` the value for a primitive, DECLINED for an object. */
GLECMA_INTERNAL_API GLECMA_ConvStatus glecma_fast_to_primitive(GLECMA_Value v, GLECMA_Value * out);

/** @brief ToNumber of `v`. DECLINED for an object and for a String ::glecma_value_is_long_text says is long; a BigInt
 *  operand is a TYPE_ERROR (clause 7.1.4). */
GLECMA_INTERNAL_API GLECMA_ConvStatus glecma_fast_to_number(GLECMA_Value v, double * out);

/** @brief ToString of `v` as a handle to a String. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_fast_to_string(GLECMA_Agent * agent, GLECMA_Value v, GLECMA_Handle * out,
    GLECMA_ConvStatus * status, GLECMA_Failure * failure);

/** @brief ToPropertyKey of `v` as a handle to a key. DECLINED for an object, a BigInt, and a String
 *  ::glecma_value_is_unkeyed_text names, which an instruction makes a key of first. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_fast_to_property_key(GLECMA_Agent * agent, GLECMA_Value v,
    GLECMA_Handle * out, GLECMA_ConvStatus * status, GLECMA_Failure * failure);

/**
 * @brief The object-reading half of ToPropertyDescriptor (clause 6.2.6.5, steps 2 to 12): the six fields read as
 *   [[HasProperty]] and [[Get]] read them. DECLINED, with nothing observed, unless the object and every object on
 *   its prototype chain is ordinary and the fields found are data properties. A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_fast_to_property_descriptor(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_PropertyDescriptor * out, GLECMA_ConvStatus * status, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_INTERP_CONVERT_H */
