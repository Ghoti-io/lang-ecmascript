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
 * The registered materializers of lazy data slots (materializers.def). A
 * lazy slot names its materializer by id, never by address, so an image
 * names it by id too. The two rows here are for the tests; the built-ins
 * that use lazy slots add theirs.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "interp/interp.h"
#include "object/object_internal.h"
#include "string/str.h"

#include <stdio.h>
#include <string.h>

static const struct {
  const char * name;
  GLECMA_MaterializeFn fn;
} materializers[GLECMA_MATERIALIZER_COUNT] = {
#define GLECMA_MATERIALIZER(id, name, fn) [GLECMA_MATERIALIZER_##id] = {name, fn},
#include "object/materializers.def"
#undef GLECMA_MATERIALIZER
};

const char * glecma_materializer_name(GLECMA_Materializer id) {
  return (unsigned)id < GLECMA_MATERIALIZER_COUNT ? materializers[id].name : NULL;
}

GLECMA_MaterializeFn glecma_materializer_fn(GLECMA_Materializer id) {
  return (unsigned)id < GLECMA_MATERIALIZER_COUNT ? materializers[id].fn : NULL;
}

GLECMA_Result glecma_materialize_function_caller(GLECMA_Agent * agent, GLECMA_Value argument, GLECMA_Handle out,
    GLECMA_Failure * failure) {
  (void)failure;
  return glecma_interp_function_caller(agent, argument, out);
}

GLECMA_Result glecma_materialize_function_arguments(GLECMA_Agent * agent, GLECMA_Value argument, GLECMA_Handle out,
    GLECMA_Failure * failure) {
  (void)failure;
  return glecma_interp_function_arguments(agent, argument, out);
}

static double number_of(GLECMA_Value v) {
  if (glecma_value_is_int32(v)) {
    return (double)(int32_t)(uint32_t)v;
  }
  return glecma_value_is_double(v) ? glecma_bits_double(v) : 0.0;
}

// The decimal digits of the argument's integer part, as a string.
GLECMA_Result glecma_materialize_test_digits(GLECMA_Agent * agent, GLECMA_Value argument, GLECMA_Handle out,
    GLECMA_Failure * failure) {
  char digits[32];
  int n = snprintf(digits, sizeof(digits), "%lld", (long long)number_of(argument));
  GLECMA_Handle s;
  GLECMA_Result r = glecma_string_from_latin1(agent, (const uint8_t *)digits, (size_t)n, &s, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value v = glecma_hv(agent, s);
  glecma_handle_drop_last(agent);
  (void)glecma_handle_set(agent, out, v);
  return GLECMA_OK;
}

// A string of as many 'z' as the argument says: large enough that the
// budget refuses it, for the refusal tests.
GLECMA_Result glecma_materialize_test_large(GLECMA_Agent * agent, GLECMA_Value argument, GLECMA_Handle out,
    GLECMA_Failure * failure) {
  double d = number_of(argument);
  size_t n = d > 0 ? (size_t)d : 0;
  uint64_t refusals = grcore_context_memory_refusals(agent->context);
  uint8_t * units = gcu_allocator_malloc(agent->allocator, n == 0 ? 1u : n);
  if (units == NULL) {
    return glecma_agent_alloc_failed(agent->context, refusals, failure);
  }
  memset(units, 'z', n);
  GLECMA_Handle s;
  GLECMA_Result r = glecma_string_from_latin1(agent, units, n, &s, failure);
  gcu_allocator_free(agent->allocator, units);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value v = glecma_hv(agent, s);
  glecma_handle_drop_last(agent);
  (void)glecma_handle_set(agent, out, v);
  return GLECMA_OK;
}
