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
 * The value of a numeric literal: computed here from the literal's source text,
 * and converted by `math` (the correctly rounded decimal, binary, octal and
 * hexadecimal readings, and the exact integer reading of a BigInt literal).
 * Nothing in this file converts a digit string itself, and no C library
 * conversion is called (check-libm).
 */

#ifndef GHOTI_IO_GLECMA_SRC_COMPILE_LITERAL_H
#define GHOTI_IO_GLECMA_SRC_COMPILE_LITERAL_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/allocator.h>
#include <ghoti.io/lang-ecmascript/core.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The Number a numeric literal denotes (clause 12.9.3, StringNumericValue's
 *   rounding).
 * @param text The literal's source units, as written: prefix, digits and separators.
 * @param legacy_octal The literal is a LegacyOctalIntegerLiteral (`017`).
 * @param non_octal_decimal The literal is a NonOctalDecimalIntegerLiteral (`089`).
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for text that is not a literal; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_literal_number(const GLECMA_Allocator * allocator, const uint16_t * text,
    size_t length, bool legacy_octal, bool non_octal_decimal, double * out);

/**
 * @brief The BigInt a BigInt literal denotes (clause 12.9.4): its magnitude as 32-bit words, least
 *   significant first with no high zero word, allocated from `allocator` (free it with
 *   `gcu_allocator_free`); zero has no words.
 * @param text The literal's source units, `n` suffix included.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_literal_bigint(const GLECMA_Allocator * allocator, const uint16_t * text,
    size_t length, uint32_t ** out_words, uint32_t * out_count);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_COMPILE_LITERAL_H */
