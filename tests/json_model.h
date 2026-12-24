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

// A second reader of JSON text, for the tests and the fuzz harness of the first (src/json/reader.h): ECMA-404 read straight into recursive
// functions, which say whether a text is JSON and at which unit it stops being any; and the comparison of two values the reader made.
// C and C++.

#ifndef GHOTI_IO_GLECMA_TESTS_JSON_MODEL_H
#define GHOTI_IO_GLECMA_TESTS_JSON_MODEL_H

#include "agent/agent.h"
#include "heap/heap.h"
#include "object/array.h"
#include "object/object.h"
#include "string/str.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef enum { JSON_MODEL_GOOD, JSON_MODEL_SYNTAX, JSON_MODEL_NESTING } JsonVerdict;

// `at` is the unit read next, and where the text is wrong once `verdict` says so.
typedef struct {
  const uint16_t * units;
  size_t length, at, open, nesting;
  JsonVerdict verdict;
} JsonModel;

static inline int json_model_peek(const JsonModel * m) {
  return m->at < m->length ? (int)m->units[m->at] : -1;
}

static inline bool json_model_wrong(JsonModel * m) {
  m->verdict = JSON_MODEL_SYNTAX;
  return false;
}

static inline void json_model_space(JsonModel * m) {
  for (int c = json_model_peek(m); c == 0x20 || c == 0x09 || c == 0x0A || c == 0x0D; c = json_model_peek(m)) {
    m->at++;
  }
}

static inline bool json_model_word(JsonModel * m, const char * word) {
  for (; *word != 0; word++, m->at++) {
    if (json_model_peek(m) != (unsigned char)*word) {
      return json_model_wrong(m);
    }
  }
  return true;
}

static inline bool json_model_digits(JsonModel * m) {
  if (json_model_peek(m) < '0' || json_model_peek(m) > '9') {
    return json_model_wrong(m);
  }
  while (json_model_peek(m) >= '0' && json_model_peek(m) <= '9') {
    m->at++;
  }
  return true;
}

static inline bool json_model_number(JsonModel * m) {
  if (json_model_peek(m) == '-') {
    m->at++;
  }
  if (json_model_peek(m) == '0') {
    m->at++;
  } else if (!json_model_digits(m)) {
    return false;
  }
  if (json_model_peek(m) == '.') {
    m->at++;
    if (!json_model_digits(m)) {
      return false;
    }
  }
  if (json_model_peek(m) == 'e' || json_model_peek(m) == 'E') {
    m->at++;
    if (json_model_peek(m) == '+' || json_model_peek(m) == '-') {
      m->at++;
    }
    return json_model_digits(m);
  }
  return true;
}

static inline bool json_model_string(JsonModel * m) {
  for (m->at++;;) { // behind the quotation mark
    int c = json_model_peek(m);
    if (c < 0x20) {
      return json_model_wrong(m); // a control character, or the end
    }
    m->at++;
    if (c == '"') {
      return true;
    }
    if (c != 0x5C) {
      continue;
    }
    c = json_model_peek(m);
    if (c < 0 || c > 0x7F || strchr("\"\\/bfnrtu", c) == NULL || c == 0) {
      return json_model_wrong(m);
    }
    m->at++;
    for (int i = 0; c == 'u' && i < 4; i++, m->at++) {
      const int d = json_model_peek(m);
      if (d <= 0 || d > 0x7F || strchr("0123456789abcdefABCDEF", d) == NULL) {
        return json_model_wrong(m);
      }
    }
  }
}

static inline bool json_model_value(JsonModel * m) {
  json_model_space(m);
  const int c = json_model_peek(m);
  switch (c) {
  case '"':
    return json_model_string(m);
  case 'n':
    return json_model_word(m, "null");
  case 't':
    return json_model_word(m, "true");
  case 'f':
    return json_model_word(m, "false");
  case '[':
  case '{':
    break;
  default:
    return json_model_number(m);
  }
  if (m->open == m->nesting) {
    m->verdict = JSON_MODEL_NESTING;
    return false;
  }
  m->open++;
  m->at++;
  json_model_space(m);
  const int end = c == '[' ? ']' : '}';
  for (bool first = true; !first || json_model_peek(m) != end; first = false) {
    if (c == '{') {
      json_model_space(m);
      if (json_model_peek(m) != '"') {
        return json_model_wrong(m);
      }
      if (!json_model_string(m)) {
        return false;
      }
      json_model_space(m);
      if (json_model_peek(m) != ':') {
        return json_model_wrong(m);
      }
      m->at++;
    }
    if (!json_model_value(m)) {
      return false;
    }
    json_model_space(m);
    if (json_model_peek(m) == end) {
      break;
    }
    if (json_model_peek(m) != ',') {
      return json_model_wrong(m);
    }
    m->at++;
  }
  m->at++;
  m->open--;
  return true;
}

// Whether the units are a JSON text with at most `nesting` containers open at a time; `*out_at` is where they are not.
static inline JsonVerdict json_model(const uint16_t * units, size_t length, size_t nesting, size_t * out_at) {
  JsonModel m = {units, length, 0, 0, nesting, JSON_MODEL_GOOD};
  if (json_model_value(&m)) {
    json_model_space(&m);
    if (m.at != length) {
      m.verdict = JSON_MODEL_SYNTAX;
    }
  }
  *out_at = m.at;
  return m.verdict;
}

// One more pair of values to compare: a cell of the two and the pairs behind them.
static inline bool json_same_later(GLECMA_Agent * agent, GLECMA_Handle pairs, GLECMA_Handle a, GLECMA_Handle b) {
  GLECMA_Handle cell = GLECMA_NO_HANDLE;
  GLECMA_Value x = GLECMA_UNDEFINED, y = GLECMA_UNDEFINED, next = GLECMA_UNDEFINED;
  return glecma_slots_new(agent, 3, &cell, NULL) == GLECMA_OK && glecma_handle_get(agent, a, &x) == GLECMA_OK &&
      glecma_handle_get(agent, b, &y) == GLECMA_OK && glecma_handle_get(agent, pairs, &next) == GLECMA_OK &&
      glecma_slots_set(agent, cell, 0, x) == GLECMA_OK && glecma_slots_set(agent, cell, 1, y) == GLECMA_OK &&
      glecma_slots_set(agent, cell, 2, next) == GLECMA_OK && glecma_handle_get(agent, cell, &next) == GLECMA_OK &&
      glecma_handle_set(agent, pairs, next) == GLECMA_OK;
}

// Compares the first pair; of two objects, the prototypes, the keys and the attributes, and the values become pairs.
static inline bool json_same_step(GLECMA_Agent * agent, GLECMA_Handle pairs) {
  GLECMA_Handle a = GLECMA_NO_HANDLE, b = GLECMA_NO_HANDLE, p = GLECMA_NO_HANDLE, q = GLECMA_NO_HANDLE, keys = GLECMA_NO_HANDLE, others = GLECMA_NO_HANDLE;
  GLECMA_Value x = GLECMA_UNDEFINED, y = GLECMA_UNDEFINED, next = GLECMA_UNDEFINED;
  if (glecma_slots_get(agent, pairs, 0, &x) != GLECMA_OK || glecma_slots_get(agent, pairs, 1, &y) != GLECMA_OK ||
      glecma_slots_get(agent, pairs, 2, &next) != GLECMA_OK || glecma_handle_set(agent, pairs, next) != GLECMA_OK) {
    return false;
  }
  if (glecma_value_is_number(x) && glecma_value_is_number(y)) {
    const double m = glecma_number_value(x), n = glecma_number_value(y);
    return memcmp(&m, &n, sizeof m) == 0;
  }
  if (glecma_value_is_string(x) && glecma_value_is_string(y)) {
    return glecma_string_value_equal(x, y);
  }
  if (!glecma_value_is_object(x) || !glecma_value_is_object(y)) {
    return x == y;
  }
  uint32_t n = 0, m = 0;
  bool same = glecma_value_is_array(agent, x) == glecma_value_is_array(agent, y) && glecma_handle_new(agent, x, &a, NULL) == GLECMA_OK &&
      glecma_handle_new(agent, y, &b, NULL) == GLECMA_OK && glecma_object_get_prototype(agent, a, &p, NULL) == GLECMA_OK &&
      glecma_object_get_prototype(agent, b, &q, NULL) == GLECMA_OK && glecma_handle_get(agent, p, &x) == GLECMA_OK &&
      glecma_handle_get(agent, q, &y) == GLECMA_OK && x == y && glecma_object_own_keys(agent, a, &keys, NULL) == GLECMA_OK &&
      glecma_object_own_keys(agent, b, &others, NULL) == GLECMA_OK && glecma_slots_length(agent, keys, &n) == GLECMA_OK &&
      glecma_slots_length(agent, others, &m) == GLECMA_OK && n == m;
  for (uint32_t i = 0; same && i < n && (same = glecma_scope_open(agent, NULL) == GLECMA_OK); i++) {
    GLECMA_Handle key = GLECMA_NO_HANDLE;
    GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT, e = GLECMA_PROPERTY_DESCRIPTOR_INIT;
    bool found = false, also = false;
    same = glecma_slots_get(agent, keys, i, &x) == GLECMA_OK && glecma_slots_get(agent, others, i, &y) == GLECMA_OK && x == y &&
        glecma_handle_new(agent, x, &key, NULL) == GLECMA_OK && glecma_object_get_own_property(agent, a, key, &found, &d, NULL) == GLECMA_OK &&
        glecma_object_get_own_property(agent, b, key, &also, &e, NULL) == GLECMA_OK && found && also && d.fields == e.fields &&
        d.writable == e.writable && d.enumerable == e.enumerable && d.configurable == e.configurable &&
        json_same_later(agent, pairs, d.value, e.value);
    (void)glecma_scope_close(agent);
  }
  return same;
}

// Whether two values are the same all through: Numbers by their bits, objects by their prototypes, keys in order and attributes. A
// refusal counts as a difference.
static inline bool json_same(GLECMA_Agent * agent, GLECMA_Handle a, GLECMA_Handle b) {
  GLECMA_Handle pairs = GLECMA_NO_HANDLE;
  GLECMA_Value rest = GLECMA_UNDEFINED;
  if (glecma_scope_open(agent, NULL) != GLECMA_OK) {
    return false;
  }
  bool same = glecma_handle_new(agent, GLECMA_UNDEFINED, &pairs, NULL) == GLECMA_OK && json_same_later(agent, pairs, a, b);
  while (same && glecma_handle_get(agent, pairs, &rest) == GLECMA_OK && !glecma_value_is_undefined(rest)) {
    same = glecma_scope_open(agent, NULL) == GLECMA_OK;
    if (same) {
      same = json_same_step(agent, pairs);
      (void)glecma_scope_close(agent);
    }
  }
  (void)glecma_scope_close(agent);
  return same;
}

#endif // GHOTI_IO_GLECMA_TESTS_JSON_MODEL_H
