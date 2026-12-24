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
 * How QuoteJSONString (clause 25.5.4.3) writes one code unit.
 */

#ifndef GHOTI_IO_GLECMA_SRC_JSON_QUOTE_H
#define GHOTI_IO_GLECMA_SRC_JSON_QUOTE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <stdbool.h>
#include <stdint.h>

/** @brief The most units one unit is written as. */
#define GLECMA_JSON_ESCAPE_MAX 6u

/** @brief The escape of a unit, or 0 for one that stands for itself: the letter behind the backslash, `u` for the form of six units. A
 *  surrogate is ::glecma_json_lone's to judge. */
static inline char glecma_json_escape(uint16_t c) {
  switch (c) {
  case '\b': return 'b';
  case '\t': return 't';
  case '\n': return 'n';
  case '\f': return 'f';
  case '\r': return 'r';
  case '"': return '"';
  case '\\': return '\\';
  default: return c < 0x20 ? 'u' : 0;
  }
}

/** @brief Whether a unit is a surrogate that is no half of a pair, given its neighbors (0 for none). A pair is two units that stand for
 *  themselves, and a leading one behind another is alone, so each unit is judged by those beside it. */
static inline bool glecma_json_lone(uint16_t before, uint16_t c, uint16_t after) {
  return (c & 0xF800u) == 0xD800u && (c < 0xDC00u ? (after & 0xFC00u) != 0xDC00u : (before & 0xFC00u) != 0xD800u);
}

/** @brief Writes the escape `e` of the unit `c`; how many units it is. */
static inline uint32_t glecma_json_escape_write(char e, uint16_t c, char out[GLECMA_JSON_ESCAPE_MAX]) {
  static const char hex[] = "0123456789abcdef";
  out[0] = '\\';
  out[1] = e;
  if (e != 'u') {
    return 2;
  }
  for (uint32_t i = 0; i < 4; i++) {
    out[2u + i] = hex[(c >> (12u - 4u * i)) & 15u];
  }
  return GLECMA_JSON_ESCAPE_MAX;
}

#endif // GHOTI_IO_GLECMA_SRC_JSON_QUOTE_H
