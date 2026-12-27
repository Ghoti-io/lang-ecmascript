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
 * The function properties of the minimal intrinsics (builtins.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "builtins/builtins.h"
#include "buffer/convert.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "interp/interp.h"
#include "interp/convert.h"
#include "interp/kernel.h"
#include "key/key.h"
#include "key/key_internal.h"
#include "object/array.h"
#include "object/function.h"
#include "object/islots.h"
#include "object/object.h"
#include "object/proxy.h"
#include "object/object_internal.h"
#include "object/string_object.h"
#include "realm/realm.h"
#include "regexp/program.h"
#include "string/str.h"
#include "value/equal.h"

#include <math.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The tokens of builtins.def that name no intrinsic. */
#define GLECMA_INTRINSIC_NONE GLECMA_INTRINSIC_COUNT
#define GLECMA_INTRINSIC_GLOBAL GLECMA_INTRINSIC_COUNT
#define GLECMA_INTRINSIC_HIDDEN (GLECMA_INTRINSIC_COUNT + 1)

/* builtins.def is walked several times below, each walk defining the three row macros as it needs them. */

/* The steps of a row that is a C routine: declared first, defined below. */
#define DECL_UNIT(r)
#define DECL_CTOR(r)
#define DECL_NATIVE(r)                                                                                         \
  static GLECMA_Result r(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value, GLECMA_Handle arguments, \
      GLECMA_Outcome * out, GLECMA_Failure * failure);
#define DECL_DIRECT(r) DECL_NATIVE(r)
#define DECL_KCTOR(r) DECL_NATIVE(r)
#define GLECMA_OBJECT(p_group, p_id, p_made, p_proto)
#define GLECMA_VALUE(p_group, p_owner, p_key, p_attrs, p_value, p_option, p_feature)
#define GLECMA_FUNCTION(p_row, p_group, p_role, p_kind, p_owner, p_key, p_name, p_length, p_attrs, p_routine, p_slot, \
    p_data, p_fast, p_ef, p_option, p_feature)                                                                \
  DECL_##p_kind(p_routine)
#include "builtins/builtins.def"
#undef GLECMA_OBJECT
#undef GLECMA_VALUE
#undef GLECMA_FUNCTION

static GLECMA_Result trampoline(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure);

/* The layer-1 fast paths the rows name, defined below. */
static GLECMA_Result fast_object_has_own_property(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_array_push(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_array_pop(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_number_to_string(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_number_to_fixed(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_parse_float(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_parse_int(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);

static GLECMA_Result fast_regexp_exec(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_regexp_test(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_string_char_code_at(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_string_code_point_at(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_string_char_at(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_string_index_of(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_string_slice(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_string_substring(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_array_index_of(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_array_includes(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
static GLECMA_Result fast_object_keys(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);

/* DataView's accessors, two for each element type but Uint8Clamped, which no DataView reads. */
#define DATA_VIEW_KINDS(X) \
  X(INT8) \
  X(UINT8) \
  X(INT16) \
  X(UINT16) \
  X(INT32) \
  X(UINT32) \
  X(FLOAT16) \
  X(FLOAT32) \
  X(FLOAT64) \
  X(BIGINT64) \
  X(BIGUINT64)
#define DATA_VIEW_FAST(kind)                                                                                           \
  static GLECMA_Result fast_data_view_get_##kind(GLECMA_Agent * agent, GLECMA_Handle this_value,                      \
      GLECMA_Handle arguments, GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);                          \
  static GLECMA_Result fast_data_view_set_##kind(GLECMA_Agent * agent, GLECMA_Handle this_value,                      \
      GLECMA_Handle arguments, GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
DATA_VIEW_KINDS(DATA_VIEW_FAST)
#undef DATA_VIEW_FAST

/* The kernels of numbers a fast path runs on arguments that are Numbers already: the kernel, and how many it takes. */
#define NUMBER_KERNELS(X)                                                                                              \
  X(math_abs, 1) \
  X(math_acos, 1) \
  X(math_acosh, 1) \
  X(math_asin, 1) \
  X(math_asinh, 1) \
  X(math_atan, 1) \
  X(math_atanh, 1) \
  X(math_cbrt, 1) \
  X(math_ceil, 1) \
  X(math_cos, 1) \
  X(math_cosh, 1) \
  X(math_exp, 1) \
  X(math_expm1, 1) \
  X(math_floor, 1) \
  X(math_fround, 1) \
  X(math_f16round, 1) \
  X(math_log, 1) \
  X(math_log1p, 1) \
  X(math_log10, 1) \
  X(math_log2, 1) \
  X(math_round, 1) \
  X(math_sign, 1) \
  X(math_sin, 1) \
  X(math_sinh, 1) \
  X(math_sqrt, 1) \
  X(math_tan, 1) \
  X(math_tanh, 1) \
  X(math_trunc, 1) \
  X(math_atan2, 2) \
  X(math_hypot, 2) \
  X(math_max, 2) \
  X(math_min, 2) \
  X(math_pow, 2) \
  X(number_is_nan, 1) \
  X(number_is_finite, 1)

#define X(name, count)                                                                                                 \
  static GLECMA_Result fast_##name(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,            \
      GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure);
NUMBER_KERNELS(X)
#undef X

#define FN_UNIT(r) trampoline
#define FN_CTOR(r) trampoline
#define FN_NATIVE(r) r
#define FN_DIRECT(r) r
#define FN_KCTOR(r) r
#define NAME_UNIT(r) #r
#define NAME_CTOR(r) #r
#define NAME_NATIVE(r) NULL
#define NAME_DIRECT(r) NULL
#define NAME_KCTOR(r) NULL
#define FASTPTR_NONE NULL
#define FASTPTR_fast_object_has_own_property fast_object_has_own_property
#define FASTPTR_fast_array_push fast_array_push
#define FASTPTR_fast_array_pop fast_array_pop
#define FASTPTR_fast_number_to_string fast_number_to_string
#define FASTPTR_fast_number_to_fixed fast_number_to_fixed
#define FASTPTR_fast_parse_float fast_parse_float
#define FASTPTR_fast_parse_int fast_parse_int
#define FASTPTR_fast_string_char_code_at fast_string_char_code_at
#define FASTPTR_fast_regexp_exec fast_regexp_exec
#define FASTPTR_fast_regexp_test fast_regexp_test
#define FASTPTR_fast_string_code_point_at fast_string_code_point_at
#define FASTPTR_fast_string_char_at fast_string_char_at
#define FASTPTR_fast_string_index_of fast_string_index_of
#define FASTPTR_fast_string_slice fast_string_slice
#define FASTPTR_fast_string_substring fast_string_substring
#define FASTPTR_fast_array_index_of fast_array_index_of
#define FASTPTR_fast_array_includes fast_array_includes
#define FASTPTR_fast_object_keys fast_object_keys
#define FASTPTR_fast_data_view_get_INT8 fast_data_view_get_INT8
#define FASTPTR_fast_data_view_set_INT8 fast_data_view_set_INT8
#define FASTPTR_fast_data_view_get_UINT8 fast_data_view_get_UINT8
#define FASTPTR_fast_data_view_set_UINT8 fast_data_view_set_UINT8
#define FASTPTR_fast_data_view_get_INT16 fast_data_view_get_INT16
#define FASTPTR_fast_data_view_set_INT16 fast_data_view_set_INT16
#define FASTPTR_fast_data_view_get_UINT16 fast_data_view_get_UINT16
#define FASTPTR_fast_data_view_set_UINT16 fast_data_view_set_UINT16
#define FASTPTR_fast_data_view_get_INT32 fast_data_view_get_INT32
#define FASTPTR_fast_data_view_set_INT32 fast_data_view_set_INT32
#define FASTPTR_fast_data_view_get_UINT32 fast_data_view_get_UINT32
#define FASTPTR_fast_data_view_set_UINT32 fast_data_view_set_UINT32
#define FASTPTR_fast_data_view_get_FLOAT16 fast_data_view_get_FLOAT16
#define FASTPTR_fast_data_view_set_FLOAT16 fast_data_view_set_FLOAT16
#define FASTPTR_fast_data_view_get_FLOAT32 fast_data_view_get_FLOAT32
#define FASTPTR_fast_data_view_set_FLOAT32 fast_data_view_set_FLOAT32
#define FASTPTR_fast_data_view_get_FLOAT64 fast_data_view_get_FLOAT64
#define FASTPTR_fast_data_view_set_FLOAT64 fast_data_view_set_FLOAT64
#define FASTPTR_fast_data_view_get_BIGINT64 fast_data_view_get_BIGINT64
#define FASTPTR_fast_data_view_set_BIGINT64 fast_data_view_set_BIGINT64
#define FASTPTR_fast_data_view_get_BIGUINT64 fast_data_view_get_BIGUINT64
#define FASTPTR_fast_data_view_set_BIGUINT64 fast_data_view_set_BIGUINT64
#define FASTPTR_fast_math_abs fast_math_abs
#define FASTPTR_fast_math_acos fast_math_acos
#define FASTPTR_fast_math_acosh fast_math_acosh
#define FASTPTR_fast_math_asin fast_math_asin
#define FASTPTR_fast_math_asinh fast_math_asinh
#define FASTPTR_fast_math_atan fast_math_atan
#define FASTPTR_fast_math_atanh fast_math_atanh
#define FASTPTR_fast_math_cbrt fast_math_cbrt
#define FASTPTR_fast_math_ceil fast_math_ceil
#define FASTPTR_fast_math_cos fast_math_cos
#define FASTPTR_fast_math_cosh fast_math_cosh
#define FASTPTR_fast_math_exp fast_math_exp
#define FASTPTR_fast_math_expm1 fast_math_expm1
#define FASTPTR_fast_math_floor fast_math_floor
#define FASTPTR_fast_math_fround fast_math_fround
#define FASTPTR_fast_math_f16round fast_math_f16round
#define FASTPTR_fast_math_log fast_math_log
#define FASTPTR_fast_math_log1p fast_math_log1p
#define FASTPTR_fast_math_log10 fast_math_log10
#define FASTPTR_fast_math_log2 fast_math_log2
#define FASTPTR_fast_math_round fast_math_round
#define FASTPTR_fast_math_sign fast_math_sign
#define FASTPTR_fast_math_sin fast_math_sin
#define FASTPTR_fast_math_sinh fast_math_sinh
#define FASTPTR_fast_math_sqrt fast_math_sqrt
#define FASTPTR_fast_math_tan fast_math_tan
#define FASTPTR_fast_math_tanh fast_math_tanh
#define FASTPTR_fast_math_trunc fast_math_trunc
#define FASTPTR_fast_math_atan2 fast_math_atan2
#define FASTPTR_fast_math_hypot fast_math_hypot
#define FASTPTR_fast_math_max fast_math_max
#define FASTPTR_fast_math_min fast_math_min
#define FASTPTR_fast_math_pow fast_math_pow
#define FASTPTR_fast_number_is_nan fast_number_is_nan
#define FASTPTR_fast_number_is_finite fast_number_is_finite

/* The entries of the function rows, by the row's place among them. */
static const GLECMA_Native entries[] = {
#define GLECMA_OBJECT(p_group, p_id, p_made, p_proto)
#define GLECMA_VALUE(p_group, p_owner, p_key, p_attrs, p_value, p_option, p_feature)
#define GLECMA_FUNCTION(p_row, p_group, p_role, p_kind, p_owner, p_key, p_name, p_length, p_attrs, p_routine, p_slot, \
    p_data, p_fast, p_ef, p_option, p_feature)                                                                \
  {sizeof(GLECMA_Native), p_length, p_name, FN_##p_kind(p_routine)},
#include "builtins/builtins.def"
#undef GLECMA_OBJECT
#undef GLECMA_VALUE
#undef GLECMA_FUNCTION
};

#define ROW_COUNT (sizeof(entries) / sizeof(entries[0]))

/* The position of each function row in `entries` and `fn_rows`, which are both in the order of the rows. */
enum {
#define GLECMA_OBJECT(p_group, p_id, p_made, p_proto)
#define GLECMA_VALUE(p_group, p_owner, p_key, p_attrs, p_value, p_option, p_feature)
#define GLECMA_FUNCTION(p_row, p_group, p_role, p_kind, p_owner, p_key, p_name, p_length, p_attrs, p_routine, p_slot, \
    p_data, p_fast, p_ef, p_option, p_feature)                                                                \
  FNROW_##p_row,
#include "builtins/builtins.def"
#undef GLECMA_OBJECT
#undef GLECMA_VALUE
#undef GLECMA_FUNCTION
};
#define NATIVE_ID_BASE 16u

/* What a call needs of a function row: its kind, its unit, its data word and its fast path. */
typedef struct {
  uint8_t kind;
  const char * unit;
  uint32_t data;
  GLECMA_FastPath fast;
  uint16_t owner;  ///< The intrinsic whose property the function is.
} FunctionRow;

static const FunctionRow fn_rows[] = {
#define GLECMA_OBJECT(p_group, p_id, p_made, p_proto)
#define GLECMA_VALUE(p_group, p_owner, p_key, p_attrs, p_value, p_option, p_feature)
#define GLECMA_FUNCTION(p_row, p_group, p_role, p_kind, p_owner, p_key, p_name, p_length, p_attrs, p_routine, p_slot, \
    p_data, p_fast, p_ef, p_option, p_feature)                                                                \
  {GLECMA_FKIND_##p_kind, NAME_##p_kind(p_routine), p_data, FASTPTR_##p_fast, GLECMA_INTRINSIC_##p_owner},
#include "builtins/builtins.def"
#undef GLECMA_OBJECT
#undef GLECMA_VALUE
#undef GLECMA_FUNCTION
};

/* The production tables as rows the generic loader walks and the gate reads (builtins.h). */
#define ATTRS_NONE 0u
#define ATTRS_W GLECMA_PROP_W
#define ATTRS_E GLECMA_PROP_E
#define ATTRS_C GLECMA_PROP_C
#define ATTRS_WE (GLECMA_PROP_W | GLECMA_PROP_E)
#define ATTRS_WC (GLECMA_PROP_W | GLECMA_PROP_C)
#define ATTRS_EC (GLECMA_PROP_E | GLECMA_PROP_C)
#define ATTRS_WEC (GLECMA_PROP_W | GLECMA_PROP_E | GLECMA_PROP_C)
#define EFFECT_ GLECMA_EFFECT_UNSTATED
#define EFFECT_YES GLECMA_EFFECT_YES
#define EFFECT_NO GLECMA_EFFECT_NO

#define VALUEFIELDS_INTRINSIC(x) .vkind = GLECMA_VK_INTRINSIC, .vintrinsic = GLECMA_INTRINSIC_##x
#define VALUEFIELDS_STRING(t) .vkind = GLECMA_VK_STRING, .vstring = t
#define VALUEFIELDS_NUMBER(x) .vkind = GLECMA_VK_NUMBER, .vnumber = (double)(x)
#define VALUEFIELDS_UNDEFINED .vkind = GLECMA_VK_UNDEFINED
#define VALUEFIELDS_WELL_KNOWN(x) .vkind = GLECMA_VK_WELL_KNOWN, .vwell_known = (uint8_t)GLECMA_WELL_KNOWN_##x
#define VALUEFIELDS_GLOBAL_OBJECT .vkind = GLECMA_VK_GLOBAL_OBJECT
#define VALUEFIELDS_THROWER .vkind = GLECMA_VK_THROWER
#define VALUEFIELDS_NAMES(t) .vkind = GLECMA_VK_NAMES, .vstring = t
#define VALUEFIELDS_CREATION_NUMBER(x) .vkind = GLECMA_VK_CREATION_NUMBER, .vnumber = (double)(x)

const GLECMA_PropertyRow glecma_builtin_rows[] = {
#define GLECMA_OBJECT(p_group, p_id, p_made, p_proto)                                                          \
  {.type = GLECMA_ROW_OBJECT, .group_id = #p_group, .row_id = #p_id, .made = GLECMA_MADE_##p_made,           \
      .owner = GLECMA_INTRINSIC_##p_id, .parent = GLECMA_INTRINSIC_##p_proto},
#define GLECMA_VALUE(p_group, p_owner, p_key, p_attrs, p_value, p_option, p_feature)                          \
  {.type = GLECMA_ROW_VALUE, .group_id = #p_group, .owner = GLECMA_INTRINSIC_##p_owner, .key = p_key,        \
      .attrs = ATTRS_##p_attrs, VALUEFIELDS_##p_value, .build_option = p_option, .feature = p_feature},
#define GLECMA_FUNCTION(p_row, p_group, p_role, p_kind, p_owner, p_key, p_name, p_length, p_attrs, p_routine, p_slot, \
    p_data, p_fast, p_ef, p_option, p_feature)                                                                \
  {.type = GLECMA_ROW_FUNCTION, .group_id = #p_group, .row_id = #p_row, .role = GLECMA_ROLE_##p_role,        \
      .kind = GLECMA_FKIND_##p_kind, .owner = GLECMA_INTRINSIC_##p_owner, .key = p_key, .name = p_name,      \
      .length = p_length, .attrs = ATTRS_##p_attrs, .routine = #p_routine, .slot = GLECMA_INTRINSIC_##p_slot, \
      .data = p_data, .fast_name = #p_fast, .effect_free = EFFECT_##p_ef, .build_option = p_option,           \
      .feature = p_feature},
#include "builtins/builtins.def"
#undef GLECMA_OBJECT
#undef GLECMA_VALUE
#undef GLECMA_FUNCTION
};

void glecma_builtins_count_fast(GLECMA_Agent * agent) {
  agent->builtin_fast_taken++;
}

uint64_t glecma_builtins_fast_taken(const GLECMA_Agent * agent) {
  return agent->builtin_fast_taken;
}

const size_t glecma_builtin_row_count = sizeof(glecma_builtin_rows) / sizeof(glecma_builtin_rows[0]);

uint32_t glecma_builtin_count(void) {
  return (uint32_t)ROW_COUNT;
}

const char * glecma_builtin_unit_name(uint32_t index) {
  return index < ROW_COUNT ? fn_rows[index].unit : NULL;
}

static GLECMA_Result bound_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure);
static GLECMA_Result bound_construct(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle arguments,
    GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * failure);

// The entry of every bound function (clause 10.4.1): one entry, the target and the bound values in the object's slots.
static const GLECMA_Native bound_entry = {sizeof(GLECMA_Native), 0, "", bound_call};


GLECMA_Result glecma_builtins_natives_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  for (uint32_t i = 0; i < ROW_COUNT; i++) {
    GLECMA_Result r = glecma_native_register_engine(agent, NATIVE_ID_BASE + i, &entries[i], failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  return glecma_native_register_engine(agent, NATIVE_ID_BASE + (uint32_t)ROW_COUNT, &bound_entry, failure);
}

/* ---- Entering a built-in unit ------------------------------------------------------------------------------ */

// The routine form of a delegate: the unit of row `index` runs with (this, new.target, callee, data, the argument
// list, the first three arguments). The list is allocated first and every word is read after it, so no word is held
// across the one GC point.
static GLECMA_Result enter_unit(GLECMA_Agent * agent, uint32_t index, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle new_target, GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Handle list;
  GLECMA_Result r = glecma_slots_new(agent, 8, &list, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, this_value, &v);
  (void)glecma_slots_set(agent, list, 0, v);
  v = GLECMA_UNDEFINED;
  if (new_target != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, new_target, &v);
  }
  (void)glecma_slots_set(agent, list, 1, v);
  (void)glecma_handle_get(agent, callee, &v);
  (void)glecma_slots_set(agent, list, 2, v);
  (void)glecma_slots_set(agent, list, 3, glecma_number_from_int32((int32_t)fn_rows[index].data));
  v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, arguments, &v);
  (void)glecma_slots_set(agent, list, 4, v);
  if (glecma_value_is_object(v)) {
    uint32_t n = 0;
    const GLECMA_Value * words = glecma_slots_value_words(v, &n);
    for (uint32_t i = 0; i < n && i < 3u; i++) {
      (void)glecma_slots_set(agent, list, 5u + i, words[i]);
    }
  }
  (void)glecma_handle_set(agent, out->arguments, glecma_hv(agent, list));
  (void)glecma_handle_set(agent, out->value, GLECMA_UNDEFINED);
  (void)glecma_handle_set(agent, out->receiver, GLECMA_UNDEFINED);
  out->completion = GLECMA_DELEGATE;
  out->routine = GLECMA_BUILTIN_ROUTINE_BASE + index;
  return GLECMA_OK;
}

static GLECMA_Result trampoline(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Value f = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, callee, &f);
  const GLECMA_Native * entry = glecma_native_entry(agent, f);
  if (entry < entries || entry >= entries + ROW_COUNT) {
    return glecma_object_invalid(failure, "Not a built-in function");
  }
  uint32_t index = (uint32_t)(entry - entries);
  // Layer 1: the row's C fast path completes the call or declines before anything observable has happened; a call
  // the agent is set to take down the general path only (the differential's second run) always declines.
  if (fn_rows[index].fast != NULL && !agent->slow_paths_only) {
    bool taken = false;
    GLECMA_Result r = fn_rows[index].fast(agent, this_value, arguments, out, &taken, failure);
    if (taken) {
      agent->builtin_fast_taken++;
    }
    if (r != GLECMA_OK || taken) {
      return r;
    }
  }
  return enter_unit(agent, index, callee, this_value, GLECMA_NO_HANDLE, arguments, out, failure);
}

static GLECMA_Result proxy_constructor(GLECMA_Agent * agent, GLECMA_Handle arguments, GLECMA_Outcome * out,
    GLECMA_Failure * failure);

GLECMA_Result glecma_builtin_construct(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle arguments,
    GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Value f = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, callee, &f);
  const GLECMA_Native * entry = glecma_native_entry(agent, f);
  if (entry == &bound_entry) {
    return bound_construct(agent, callee, arguments, new_target, out, failure);
  }
  if (entry >= entries && entry < entries + ROW_COUNT && fn_rows[entry - entries].kind == GLECMA_FKIND_KCTOR) {
    return proxy_constructor(agent, arguments, out, failure); // Proxy: the one kernel bound as a constructor
  }
  if (entry < entries || entry >= entries + ROW_COUNT || fn_rows[entry - entries].kind != GLECMA_FKIND_CTOR) {
    return glecma_object_invalid(failure, "Not a built-in constructor");
  }
  GLECMA_Handle undef;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = enter_unit(agent, (uint32_t)(entry - entries), callee, undef, new_target, arguments, out, failure);
  return r;
}

/* ---- The routines that are C ------------------------------------------------------------------------------- */

static GLECMA_Value argument_word(const GLECMA_Agent * agent, GLECMA_Handle arguments, uint32_t i) {
  GLECMA_Value a = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, arguments, &a);
  uint32_t n = 0;
  if (!glecma_value_is_object(a)) {
    return GLECMA_UNDEFINED;
  }
  const GLECMA_Value * words = glecma_slots_value_words(a, &n);
  return i < n ? words[i] : GLECMA_UNDEFINED;
}

// The call form: fn.[[Call]](receiver, the words of `list`), `list` a slot array or no handle.
static GLECMA_Result call_form(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Handle fn, GLECMA_Handle receiver,
    GLECMA_Handle list) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, fn, &v);
  (void)glecma_handle_set(agent, out->value, v);
  (void)glecma_handle_get(agent, receiver, &v);
  (void)glecma_handle_set(agent, out->receiver, v);
  v = GLECMA_UNDEFINED;
  if (list != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, list, &v);
  }
  (void)glecma_handle_set(agent, out->arguments, v);
  out->completion = GLECMA_DELEGATE;
  out->routine = GLECMA_ROUTINE_NONE;
  return GLECMA_OK;
}

const char * glecma_builtin_initial_name(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_native_function(agent, v)) {
    return NULL;
  }
  const GLECMA_Native * entry = glecma_native_entry(agent, v);
  return entry >= entries && entry < entries + ROW_COUNT ? entry->name : NULL;
}

bool glecma_builtin_only_enters(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_native_function(agent, v)) {
    return false;
  }
  const GLECMA_Native * entry = glecma_native_entry(agent, v);
  if (entry < entries || entry >= entries + ROW_COUNT) {
    return false;
  }
  const uint32_t kind = fn_rows[entry - entries].kind;
  // A kernel that is refused has changed nothing (documentation/design.md, "What a refused step may have done").
  return kind == GLECMA_FKIND_DIRECT ||
      ((kind == GLECMA_FKIND_UNIT || kind == GLECMA_FKIND_CTOR) && fn_rows[entry - entries].fast == NULL);
}

bool glecma_builtin_is_adder(const GLECMA_Agent * agent, GLECMA_Value v, uint32_t which) {
  if (!glecma_value_is_native_function(agent, v)) {
    return false;
  }
  const GLECMA_Native * entry = glecma_native_entry(agent, v);
  static const GLECMA_NativeFn adders[] = {builtin_kernel_map_set, builtin_kernel_set_add, builtin_kernel_weakmap_set,
    builtin_kernel_weakset_add};
  return entry >= entries && entry < entries + ROW_COUNT && entry->fn == adders[which];
}

bool glecma_builtin_qualified_name(const GLECMA_Agent * agent, GLECMA_Value v, char * out, size_t size) {
  if (!glecma_value_is_native_function(agent, v)) {
    return false;
  }
  const GLECMA_Native * entry = glecma_native_entry(agent, v);
  if (entry < entries || entry >= entries + ROW_COUNT) {
    return false;
  }
  const uint16_t owner = fn_rows[entry - entries].owner;
  // %Array.prototype% owns Array.map: the percent signs and the .prototype are not part of the name.
  const char * holder = owner == GLECMA_INTRINSIC_GLOBAL || owner == GLECMA_INTRINSIC_HIDDEN
      ? NULL
      : glecma_intrinsic_name((GLECMA_Intrinsic)owner);
  if (holder == NULL || holder[0] != '%') {
    snprintf(out, size, "%s", entry->name);
    return true;
  }
  const char * end = strstr(holder, ".prototype%");
  const int n = (int)(end != NULL ? end - holder - 1 : (ptrdiff_t)strlen(holder) - 2);
  snprintf(out, size, "%.*s.%s", n, holder + 1, entry->name);
  return true;
}

// What a call or a construct of a bound function comes to, the whole chain of binds at once (the kernel
// bound_unwrap): the target, the this it is given, the new target and the arguments.
static GLECMA_Result bound_parts(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle arguments,
    GLECMA_Handle new_target, GLECMA_Handle parts[4], GLECMA_Failure * failure) {
  const GLECMA_Handle operands[3] = {callee, arguments, new_target};
  GLECMA_KernelCall call = {agent, operands, 3, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
  switch (glecma_kernel_bound_unwrap(&call)) {
  case GLECMA_KSTATUS_DONE: break;
  case GLECMA_KSTATUS_RETRY_MEMORY: return call.failure;
  case GLECMA_KSTATUS_UNWIND: return GLECMA_ERR_LIMIT; // the run is unwinding, and the loop goes on with it
  default: return GLECMA_ERR_INTERNAL;
  }
  GLECMA_Result r = GLECMA_OK;
  for (uint32_t i = 0; r == GLECMA_OK && i < 4; i++) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_slots_get(agent, call.result, i, &v);
    r = glecma_handle_new(agent, v, &parts[i], failure);
  }
  return r;
}

// [[Call]] of a bound function (clause 10.4.1.1): a delegation to the target, so a bind is no frame and no C recursion.
static GLECMA_Result bound_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)this_value;
  GLECMA_Handle parts[4], undef;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, failure);
  if (r == GLECMA_OK) {
    r = bound_parts(agent, callee, arguments, undef, parts, failure);
  }
  return r == GLECMA_OK ? call_form(agent, out, parts[0], parts[1], parts[3]) : r;
}

// [[Construct]] of a bound function (clause 10.4.1.2), delegated to a routine that constructs the target.
static GLECMA_Result bound_construct(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle arguments,
    GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Handle parts[4];
  GLECMA_Result r = bound_parts(agent, callee, arguments, new_target, parts, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_Handle whole[3] = {parts[0], parts[3], parts[2]};
  return glecma_delegate_routine(agent, out, GLECMA_ROUTINE_BOUND_CONSTRUCT, 3, whole, NULL, failure);
}

GLECMA_Result glecma_bound_function_create(GLECMA_Agent * agent, GLECMA_Handle target, GLECMA_Handle bound_this,
    GLECMA_Handle list, uint32_t skip, GLECMA_Handle proto, GLECMA_Handle * out_function, GLECMA_Failure * failure) {
  GLECMA_Value lv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, list, &lv);
  uint32_t n = 0;
  if (glecma_value_is_object(lv)) {
    (void)glecma_slots_value_words(lv, &n);
  }
  uint32_t count = n > skip ? n - skip : 0u;
  GLECMA_Handle bound;
  GLECMA_Result r = glecma_slots_new(agent, count, &bound, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  (void)glecma_handle_get(agent, list, &lv);
  if (count > 0) {
    const GLECMA_Value * words = glecma_slots_value_words(lv, &n);
    for (uint32_t i = 0; i < count; i++) {
      (void)glecma_slots_set(agent, bound, i, words[skip + i]);
    }
  }
  GLECMA_Handle fn;
  GLECMA_Value tv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, target, &tv);
  r = glecma_value_is_constructor(agent, tv) ? glecma_native_constructor_new(agent, &bound_entry, proto, &fn, failure)
                                             : glecma_native_function_new(agent, &bound_entry, proto, &fn, failure);
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, fn, GLECMA_ISLOT_BOUND_TARGET, target, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, fn, GLECMA_ISLOT_BOUND_THIS, bound_this, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, fn, GLECMA_ISLOT_BOUND_ARGUMENTS, bound, failure);
  }
  *out_function = fn;
  return r;
}

// A kernel bound directly as a built-in (documentation/builtins-catalog.tsv): its operand is the `this` value, or the
// first argument or two, or both, or it has none. A polled one can be unwound, which the call that returns from the native
// notices whatever the native answered.
typedef enum DirectOperand {
  DIRECT_THIS, DIRECT_ARGUMENT, DIRECT_PAIR, DIRECT_NONE, DIRECT_THIS_ARGUMENT, DIRECT_THIS_PAIR, DIRECT_THIS_TRIPLE
} DirectOperand;

static GLECMA_Result direct_kernel(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, GLECMA_Failure * failure, GLECMA_KernelFn kernel, DirectOperand from) {
  static const struct { uint32_t receiver, arguments; } takes[] = {
    [DIRECT_THIS] = {1, 0}, [DIRECT_ARGUMENT] = {0, 1}, [DIRECT_PAIR] = {0, 2}, [DIRECT_NONE] = {0, 0},
    [DIRECT_THIS_ARGUMENT] = {1, 1}, [DIRECT_THIS_PAIR] = {1, 2}, [DIRECT_THIS_TRIPLE] = {1, 3},
  };
  GLECMA_Handle operands[4] = {this_value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  const uint32_t first = takes[from].receiver, count = first + takes[from].arguments;
  for (uint32_t i = first; i < count; i++) {
    const GLECMA_Result r = glecma_handle_new(agent, argument_word(agent, arguments, i - first), &operands[i], failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  GLECMA_KernelCall call = {agent, operands, count, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
  GLECMA_Value result = GLECMA_UNDEFINED;
  switch (kernel(&call)) {
  case GLECMA_KSTATUS_DONE:
    if (call.result != GLECMA_NO_HANDLE) {
      (void)glecma_handle_get(agent, call.result, &result);
    }
    return glecma_done_value(agent, out, result, failure);
  case GLECMA_KSTATUS_THREW:
    out->completion = GLECMA_THREW; // the exception is in the pending slot, where the kernel put it
    out->routine = GLECMA_ROUTINE_NONE;
    return GLECMA_OK;
  case GLECMA_KSTATUS_RETRY_MEMORY: return call.failure;
  case GLECMA_KSTATUS_UNWIND: return GLECMA_ERR_LIMIT; // the run is unwinding, and the loop goes on with it
  default: return GLECMA_ERR_INTERNAL;
  }
}

#define DIRECT_BUILTIN(name, from)                                                                                    \
  static GLECMA_Result builtin_kernel_##name(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,   \
      GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {                                     \
    (void)callee;                                                                                                    \
    return direct_kernel(agent, this_value, arguments, out, failure, glecma_kernel_##name, from);                    \
  }

DIRECT_BUILTIN(object_is, DIRECT_PAIR)
DIRECT_BUILTIN(array_is_array, DIRECT_ARGUMENT)
DIRECT_BUILTIN(function_to_string, DIRECT_THIS)
DIRECT_BUILTIN(boolean_value_of, DIRECT_THIS)
DIRECT_BUILTIN(boolean_to_string, DIRECT_THIS)
DIRECT_BUILTIN(symbol_value_of, DIRECT_THIS)
DIRECT_BUILTIN(symbol_to_primitive, DIRECT_THIS)
DIRECT_BUILTIN(symbol_to_string, DIRECT_THIS)
DIRECT_BUILTIN(symbol_get_description, DIRECT_THIS)
DIRECT_BUILTIN(symbol_key_for, DIRECT_ARGUMENT)
DIRECT_BUILTIN(error_is_error, DIRECT_ARGUMENT)
DIRECT_BUILTIN(json_is_raw_json, DIRECT_ARGUMENT)
DIRECT_BUILTIN(function_throw_type_error, DIRECT_NONE)
DIRECT_BUILTIN(number_is_finite, DIRECT_ARGUMENT)
DIRECT_BUILTIN(number_is_integer, DIRECT_ARGUMENT)
DIRECT_BUILTIN(number_is_nan, DIRECT_ARGUMENT)
DIRECT_BUILTIN(number_is_safe_integer, DIRECT_ARGUMENT)
DIRECT_BUILTIN(number_value_of, DIRECT_THIS)
DIRECT_BUILTIN(bigint_value_of, DIRECT_THIS)
DIRECT_BUILTIN(math_random, DIRECT_NONE)
DIRECT_BUILTIN(string_iterator_next, DIRECT_THIS)
DIRECT_BUILTIN(arraybuffer_is_view, DIRECT_ARGUMENT)
DIRECT_BUILTIN(arraybuffer_get_byte_length, DIRECT_THIS)
DIRECT_BUILTIN(arraybuffer_get_max_byte_length, DIRECT_THIS)
DIRECT_BUILTIN(arraybuffer_get_resizable, DIRECT_THIS)
DIRECT_BUILTIN(arraybuffer_get_detached, DIRECT_THIS)
DIRECT_BUILTIN(sharedarraybuffer_get_byte_length, DIRECT_THIS)
DIRECT_BUILTIN(sharedarraybuffer_get_growable, DIRECT_THIS)
DIRECT_BUILTIN(sharedarraybuffer_get_max_byte_length, DIRECT_THIS)
DIRECT_BUILTIN(typedarray_get_buffer, DIRECT_THIS)
DIRECT_BUILTIN(typedarray_get_byte_length, DIRECT_THIS)
DIRECT_BUILTIN(typedarray_get_byte_offset, DIRECT_THIS)
DIRECT_BUILTIN(typedarray_get_length, DIRECT_THIS)
DIRECT_BUILTIN(typedarray_get_to_string_tag, DIRECT_THIS)
DIRECT_BUILTIN(dataview_get_buffer, DIRECT_THIS)
DIRECT_BUILTIN(dataview_get_byte_length, DIRECT_THIS)
DIRECT_BUILTIN(dataview_get_byte_offset, DIRECT_THIS)
DIRECT_BUILTIN(map_get, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(map_set, DIRECT_THIS_PAIR)
DIRECT_BUILTIN(map_has, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(map_delete, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(map_clear, DIRECT_THIS)
DIRECT_BUILTIN(map_get_size, DIRECT_THIS)
DIRECT_BUILTIN(map_get_or_insert, DIRECT_THIS_PAIR)
DIRECT_BUILTIN(map_iterator_next, DIRECT_THIS)
DIRECT_BUILTIN(set_has, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(set_add, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(set_delete, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(set_clear, DIRECT_THIS)
DIRECT_BUILTIN(set_get_size, DIRECT_THIS)
DIRECT_BUILTIN(set_iterator_next, DIRECT_THIS)
DIRECT_BUILTIN(weakmap_get, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(weakmap_set, DIRECT_THIS_PAIR)
DIRECT_BUILTIN(weakmap_has, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(weakmap_delete, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(weakmap_get_or_insert, DIRECT_THIS_PAIR)
DIRECT_BUILTIN(weakset_has, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(weakset_add, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(weakset_delete, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(weakref_deref, DIRECT_THIS)
DIRECT_BUILTIN(finreg_register, DIRECT_THIS_TRIPLE)
DIRECT_BUILTIN(finreg_unregister, DIRECT_THIS_ARGUMENT)
DIRECT_BUILTIN(date_now, DIRECT_NONE)
DIRECT_BUILTIN(date_value_of, DIRECT_THIS)
DIRECT_BUILTIN(date_get_year, DIRECT_THIS)
DIRECT_BUILTIN(date_get_full_year, DIRECT_THIS)
DIRECT_BUILTIN(date_get_month, DIRECT_THIS)
DIRECT_BUILTIN(date_get_date, DIRECT_THIS)
DIRECT_BUILTIN(date_get_day, DIRECT_THIS)
DIRECT_BUILTIN(date_get_hours, DIRECT_THIS)
DIRECT_BUILTIN(date_get_minutes, DIRECT_THIS)
DIRECT_BUILTIN(date_get_seconds, DIRECT_THIS)
DIRECT_BUILTIN(date_get_milliseconds, DIRECT_THIS)
DIRECT_BUILTIN(date_get_timezone_offset, DIRECT_THIS)
DIRECT_BUILTIN(date_get_utc_full_year, DIRECT_THIS)
DIRECT_BUILTIN(date_get_utc_month, DIRECT_THIS)
DIRECT_BUILTIN(date_get_utc_date, DIRECT_THIS)
DIRECT_BUILTIN(date_get_utc_day, DIRECT_THIS)
DIRECT_BUILTIN(date_get_utc_hours, DIRECT_THIS)
DIRECT_BUILTIN(date_get_utc_minutes, DIRECT_THIS)
DIRECT_BUILTIN(date_get_utc_seconds, DIRECT_THIS)
DIRECT_BUILTIN(date_get_utc_milliseconds, DIRECT_THIS)

DIRECT_BUILTIN(proxy_revocable, DIRECT_PAIR)

// new Proxy(target, handler) (clause 28.2.1.1): the kernel; new.target plays no part (ProxyCreate takes none).
static GLECMA_Result proxy_constructor(GLECMA_Agent * agent, GLECMA_Handle arguments, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  return direct_kernel(agent, GLECMA_NO_HANDLE, arguments, out, failure, glecma_kernel_proxy_construct, DIRECT_PAIR);
}

// Proxy called without `new` (clause 28.2.1.1 step 1).
static GLECMA_Result builtin_kernel_proxy_construct(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  (void)arguments;
  return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_PROXY_REQUIRES_NEW, NULL, failure);
}

// A revocation function's [[Call]] (clause 28.2.2.1): the kernel, with the function itself as its operand.
static GLECMA_Result builtin_kernel_proxy_revoke(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)this_value;
  (void)arguments;
  return direct_kernel(agent, callee, GLECMA_NO_HANDLE, out, failure, glecma_kernel_proxy_revoke, DIRECT_THIS);
}

GLECMA_Result glecma_builtin_revoker_new(GLECMA_Agent * agent, GLECMA_Handle proxy, GLECMA_Handle * out_function,
    GLECMA_Failure * failure) {
  GLECMA_Handle realm = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
  bool populated = false;
  GLECMA_Result r = glecma_realm_current(agent, &realm, failure);
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &proto, &populated, failure);
  }
  if (r == GLECMA_OK) {
    size_t i = 0;
    while (i + 1u < ROW_COUNT && entries[i].fn != builtin_kernel_proxy_revoke) {
      i++; // the row no property holds: a revocation function is made only here
    }
    r = glecma_native_function_new(agent, &entries[i], proto, out_function, failure);
  }
  return r == GLECMA_OK ? glecma_islot_set(agent, *out_function, GLECMA_ISLOT_REVOCABLE_PROXY, proxy, failure) : r;
}

// Function.prototype.call (clause 20.2.3.3): the whole remainder is the call of `this` with the other arguments,
// which the interpreter performs as a tail call; no frame of ours is left.
static GLECMA_Result builtin_native_function_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  GLECMA_Value f = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, this_value, &f);
  if (!glecma_is_callable(agent, f)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_NOT_CALLABLE, "Function.prototype.call", failure); // step 1
  }
  GLECMA_Handle receiver, rest;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &receiver, failure);
  uint32_t n = 0;
  if (r == GLECMA_OK) {
    GLECMA_Value a = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, arguments, &a);
    if (glecma_value_is_object(a)) {
      (void)glecma_slots_value_words(a, &n);
    }
    r = glecma_slots_new(agent, n > 1u ? n - 1u : 0u, &rest, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  (void)glecma_handle_set(agent, receiver, argument_word(agent, arguments, 0));
  for (uint32_t i = 1; i < n; i++) {
    (void)glecma_slots_set(agent, rest, i - 1u, argument_word(agent, arguments, i));
  }
  return call_form(agent, out, this_value, receiver, rest);
}

// The most arguments Function.prototype.apply spreads (an array-like longer than this is a RangeError, as the
// engines' own argument limits are).
#define APPLY_LIMIT 65536.0

/* CreateListFromArrayLike (clause 7.3.19) of a dense plain array: its elements, a hole as undefined, read from storage.
 * `*copied` false, with nothing observable done, for anything else; an array longer than the calls allow is left to the
 * caller's own refusal. */
static GLECMA_Result copy_dense(GLECMA_Agent * agent, GLECMA_Handle array, GLECMA_Handle * out_list, bool * copied,
    GLECMA_Failure * failure) {
  *copied = false;
  GLECMA_Value a = glecma_hv(agent, array), length = GLECMA_UNDEFINED;
  bool writable = false;
  if (!glecma_object_fast_dense(agent, a) ||
      !glecma_object_own_data(agent, a, glecma_atom_peek_latin1(agent, (const uint8_t *)"length", 6), &length,
          &writable) || !glecma_value_is_number(length) || glecma_number_value(length) > APPLY_LIMIT) {
    return GLECMA_OK;
  }
  const uint32_t n = (uint32_t)glecma_number_value(length);
  GLECMA_Result r = glecma_slots_new(agent, n, out_list, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  a = glecma_hv(agent, array); // the allocation may have moved it
  for (uint32_t i = 0; i < n; i++) {
    GLECMA_Value element = GLECMA_UNDEFINED;
    bool has = false;
    if (!glecma_array_dense_element(agent, a, i, &element, &has)) {
      return GLECMA_OK; // an accessor: the list is dropped and the elements are read as any array-like's
    }
    r = glecma_slots_set(agent, *out_list, i, element);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  *copied = true;
  return GLECMA_OK;
}

// Function.prototype.apply (clause 20.2.3.1). It completes or throws here when the array-like is read without running
// script; one with an accessor (or a length that is no Number) is read by the routine apply_array_like into an array
// that has none, which then calls this function again. Either way no frame of ours is left under the callee.
static GLECMA_Result builtin_native_function_apply(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Value f = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, this_value, &f);
  if (!glecma_is_callable(agent, f)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_NOT_CALLABLE, "Function.prototype.apply", failure); // step 1
  }
  GLECMA_Handle receiver, array;
  GLECMA_Result r = glecma_handle_new(agent, argument_word(agent, arguments, 0), &receiver, failure);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, argument_word(agent, arguments, 1), &array, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value av = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, array, &av);
  if (glecma_value_is_undefined(av) || glecma_value_is_null(av)) {
    return call_form(agent, out, this_value, receiver, GLECMA_NO_HANDLE); // step 2
  }
  if (!glecma_value_is_object(av)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_NOT_AN_OBJECT, NULL, failure); // CreateListFromArrayLike step 1
  }
  GLECMA_Handle key, list;
  bool copied = false;
  r = copy_dense(agent, array, &list, &copied, failure);
  if (r != GLECMA_OK || copied) {
    return r != GLECMA_OK ? r : call_form(agent, out, this_value, receiver, list);
  }
  GLECMA_Outcome got = GLECMA_OUTCOME_INIT;
  r = glecma_key_from_latin1(agent, (const uint8_t *)"length", 6, &key, failure);
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &got, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_op_get(agent, array, key, &got, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value lv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, got.value, &lv);
  const GLECMA_Handle whole[4] = {callee, this_value, receiver, array};
  if (got.completion != GLECMA_DONE || !glecma_value_is_number(lv)) {
    return glecma_delegate_routine(agent, out, GLECMA_ROUTINE_APPLY_ARRAY_LIKE, 4, whole, NULL, failure);
  }
  double d = glecma_number_value(lv);
  d = (d != d || d <= 0.0) ? 0.0 : floor(d);
  if (d > APPLY_LIMIT) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_STACK_BYTES, NULL, failure);
  }
  uint32_t n = (uint32_t)d;
  r = glecma_slots_new(agent, n, &list, failure);
  for (uint32_t i = 0; r == GLECMA_OK && i < n; i++) {
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    GLECMA_Handle ik;
    GLECMA_Outcome g = GLECMA_OUTCOME_INIT;
    r = glecma_key_from_uint64(agent, i, &ik, failure);
    if (r == GLECMA_OK) {
      r = glecma_outcome_prepare(agent, &g, failure);
    }
    if (r == GLECMA_OK) {
      r = glecma_op_get(agent, array, ik, &g, failure);
    }
    if (r == GLECMA_OK && g.completion != GLECMA_DONE) {
      (void)glecma_scope_close(agent);
      return glecma_delegate_routine(agent, out, GLECMA_ROUTINE_APPLY_ARRAY_LIKE, 4, whole, NULL, failure);
    }
    if (r == GLECMA_OK) {
      GLECMA_Value ev = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, g.value, &ev);
      (void)glecma_slots_set(agent, list, i, ev);
    }
    (void)glecma_scope_close(agent);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  return call_form(agent, out, this_value, receiver, list);
}

GLECMA_Result glecma_builtin_function_new(GLECMA_Agent * agent, const char * routine, GLECMA_Handle proto,
    GLECMA_Handle * out_function, GLECMA_Failure * failure) {
  for (uint32_t i = 0; i < ROW_COUNT; i++) {
    if (fn_rows[i].unit != NULL && strcmp(fn_rows[i].unit, routine) == 0) {
      return glecma_native_function_new(agent, &entries[i], proto, out_function, failure);
    }
  }
  return glecma_object_invalid(failure, "No built-in of that name");
}

/* ---- The layer-1 fast paths ------------------------------------------------------------------------------- */

// A fast path completes the call or declines, and declines before anything observable has happened: it reads storage
// and decides, then acts, and everything that can make it decline is decided before the act. It never runs script and
// never throws (a throw is the general path's). `*taken` says which it was; with it false nothing was done.

// Object.prototype.hasOwnProperty (clause 20.1.3.2) for a string or symbol key on an ordinary object: the answer is a
// lookup of the object's own storage. ToPropertyKey of a primitive string or symbol runs no script, and ToObject of an
// object is the object, so no step is observable. Every other call (a key that is an object or a number, or long text no
// key was made of, a primitive receiver, an exotic receiver, a watched shape) is the general path's.
static GLECMA_Result fast_object_has_own_property(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  GLECMA_Value receiver = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, this_value, &receiver);
  GLECMA_Value key_word = argument_word(agent, arguments, 0);
  if (!glecma_value_is_object(receiver) || !(glecma_value_is_string(key_word) || glecma_value_is_symbol(key_word)) ||
      glecma_value_is_unkeyed_text(key_word)) {
    return GLECMA_OK;
  }
  GLECMA_Handle key_source, key;
  if (glecma_handle_new(agent, key_word, &key_source, NULL) != GLECMA_OK) {
    return GLECMA_OK;
  }
  GLECMA_Result r = glecma_value_is_symbol(key_word) ? glecma_key_from_symbol(agent, key_source, &key, NULL)
                                                      : glecma_key_from_string(agent, key_source, &key, NULL);
  if (r != GLECMA_OK) {
    return GLECMA_OK; // the general path meets the same refusal in its own place
  }
  GLECMA_Value receiver_word = GLECMA_UNDEFINED, key_value = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, this_value, &receiver_word);
  (void)glecma_handle_get(agent, key, &key_value);
  bool has = false;
  if (!glecma_object_fast_has_own(agent, receiver_word, key_value, &has)) {
    return GLECMA_OK;
  }
  *taken = true;
  return glecma_done_value(agent, out, glecma_value_from_bool(has), failure);
}

// How many arguments a call gave.
static uint32_t argument_count(const GLECMA_Agent * agent, GLECMA_Handle arguments) {
  GLECMA_Value list = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, arguments, &list);
  uint32_t n = 0;
  if (glecma_value_is_object(list)) {
    (void)glecma_slots_value_words(list, &n);
  }
  return n;
}

// A kernel on operands that are primitives already, as a call's whole work. Anything but its answer declines, and the
// general path then meets a refusal in its own place. A kernel here writes nothing before it answers anything else, and what
// dataview_set writes it would write the same again.
static GLECMA_Result fast_kernel(GLECMA_Agent * agent, const GLECMA_Value * operands, uint32_t count, GLECMA_Outcome * out,
    bool * taken, GLECMA_Failure * failure, GLECMA_KernelFn kernel) {
  GLECMA_Handle handles[5] = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  for (uint32_t i = 0; i < count; i++) {
    if (glecma_handle_new(agent, operands[i], &handles[i], NULL) != GLECMA_OK) {
      return GLECMA_OK;
    }
  }
  GLECMA_KernelCall call = {agent, handles, count, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
  if (kernel(&call) != GLECMA_KSTATUS_DONE) {
    return GLECMA_OK;
  }
  GLECMA_Value result = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, call.result, &result);
  *taken = true;
  return glecma_done_value(agent, out, result, failure);
}

// A function of numbers called with exactly the Numbers it takes: nothing is converted.
static GLECMA_Result fast_numbers(GLECMA_Agent * agent, GLECMA_Handle arguments, uint32_t count, GLECMA_Outcome * out,
    bool * taken, GLECMA_Failure * failure, GLECMA_KernelFn kernel) {
  const GLECMA_Value operands[2] = {argument_word(agent, arguments, 0), argument_word(agent, arguments, 1)};
  if (argument_count(agent, arguments) != count || !glecma_value_is_number(operands[0]) ||
      (count == 2u && !glecma_value_is_number(operands[1]))) {
    return GLECMA_OK;
  }
  return fast_kernel(agent, operands, count, out, taken, failure, kernel);
}

#define X(name, count)                                                                                                 \
  static GLECMA_Result fast_##name(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,            \
      GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {                                                  \
    (void)this_value;                                                                                                  \
    return fast_numbers(agent, arguments, count, out, taken, failure, glecma_kernel_##name);                           \
  }
NUMBER_KERNELS(X)
#undef X

// Whether a word is an integral Number from `low` to `high`.
static bool integral_between(GLECMA_Value v, double low, double high) {
  return glecma_value_is_number(v) && glecma_number_value(v) >= low && glecma_number_value(v) <= high &&
         glecma_number_value(v) == (double)(int32_t)glecma_number_value(v);
}

// Number.prototype.toString (clause 21.1.3.6) of a Number in radix 10, which is what no argument means.
static GLECMA_Result fast_number_to_string(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  GLECMA_Value number = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, this_value, &number);
  const GLECMA_Value radix = argument_word(agent, arguments, 0);
  GLECMA_Handle text;
  if (!glecma_value_is_number(number) || !(glecma_value_is_undefined(radix) || integral_between(radix, 10.0, 10.0)) ||
      glecma_number_to_string(agent, glecma_number_value(number), &text, NULL) != GLECMA_OK) {
    return GLECMA_OK;
  }
  (void)glecma_handle_get(agent, text, &number);
  *taken = true;
  return glecma_done_value(agent, out, number, failure);
}

// Number.prototype.toFixed (clause 21.1.3.3) of a Number to a count of digits in range, or to none.
static GLECMA_Result fast_number_to_fixed(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  GLECMA_Value operands[2] = {GLECMA_UNDEFINED, argument_word(agent, arguments, 0)};
  (void)glecma_handle_get(agent, this_value, &operands[0]);
  if (glecma_value_is_undefined(operands[1])) {
    operands[1] = glecma_number_from_int32(0);
  }
  if (!glecma_value_is_number(operands[0]) || !integral_between(operands[1], 0.0, 100.0)) {
    return GLECMA_OK;
  }
  return fast_kernel(agent, operands, 2, out, taken, failure, glecma_kernel_number_to_fixed);
}

// The longest text a fast path parses. A shorter one than a poll interval reaches no poll, so nothing can unwind there.
enum { FAST_TEXT = 256 };

static bool is_short_text(GLECMA_Value v) {
  return glecma_value_is_string(v) && glecma_string_value_length(v) <= FAST_TEXT;
}

// parseFloat (clause 19.2.4) of a short string.
static GLECMA_Result fast_parse_float(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  (void)this_value;
  const GLECMA_Value text = argument_word(agent, arguments, 0);
  return is_short_text(text) ? fast_kernel(agent, &text, 1, out, taken, failure, glecma_kernel_number_parse_float) : GLECMA_OK;
}

// parseInt (clause 19.2.5) of a short string, with no radix or a radix that ToInt32 leaves as it is.
static GLECMA_Result fast_parse_int(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  (void)this_value;
  GLECMA_Value operands[2] = {argument_word(agent, arguments, 0), argument_word(agent, arguments, 1)};
  if (glecma_value_is_undefined(operands[1])) {
    operands[1] = glecma_number_from_int32(0);
  }
  if (!is_short_text(operands[0]) || !integral_between(operands[1], 0.0, 36.0)) {
    return GLECMA_OK;
  }
  return fast_kernel(agent, operands, 2, out, taken, failure, glecma_kernel_number_parse_int);
}

// An argument that is a position: a Number, or absent, which is `absent`.
static bool position_word(const GLECMA_Agent * agent, GLECMA_Handle arguments, uint32_t i, double absent, double * position) {
  const GLECMA_Value v = argument_word(agent, arguments, i);
  *position = glecma_value_is_number(v) ? glecma_number_value(v) : absent;
  return glecma_value_is_number(v) || glecma_value_is_undefined(v);
}

// The longest array a search here reads, and the most own keys Object.keys lists here: the general path polls as it
// goes, and this is a bound on the work done between two polls.
#define SEARCH_LIMIT 65536.0
#define KEYS_LIMIT 4096u
// The longest string a search here compares element by element.
#define NEEDLE_LIMIT 256u

// Array.prototype.indexOf and includes (clauses 23.1.3.17 and 23.1.3.16) of a dense plain array: elements from storage.
// Anything a read would do more for declines; a search has no effect, so nothing is left behind.
static GLECMA_Result fast_array_search(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure, bool includes) {
  GLECMA_Value array = GLECMA_UNDEFINED, length = GLECMA_UNDEFINED;
  bool writable = false;
  (void)glecma_handle_get(agent, this_value, &array);
  const GLECMA_Value needle = argument_word(agent, arguments, 0), from_word = argument_word(agent, arguments, 1);
  if (!glecma_object_fast_dense(agent, array) ||
      !glecma_object_own_data(agent, array, glecma_atom_peek_latin1(agent, (const uint8_t *)"length", 6), &length,
          &writable) || !glecma_value_is_number(length) || glecma_number_value(length) > SEARCH_LIMIT ||
      (glecma_value_is_string(needle) && glecma_string_value_length(needle) > NEEDLE_LIMIT) ||
      !(glecma_value_is_undefined(from_word) || glecma_value_is_number(from_word))) {
    return GLECMA_OK;
  }
  const uint32_t n = (uint32_t)glecma_number_value(length);
  double from = glecma_value_is_number(from_word) ? glecma_number_value(from_word) : 0.0;
  // ToIntegerOrInfinity (clause 7.1.5), before it is made relative; the sum makes -0 the +0 an index of 0 is answered as.
  from = from != from ? 0.0 : trunc(from) + 0.0;
  from = from >= 0.0 ? from : (from + (double)n > 0.0 ? from + (double)n : 0.0);
  double found = -1.0;
  for (double k = from < (double)n ? from : (double)n; k < (double)n; k += 1.0) {
    GLECMA_Value element = GLECMA_UNDEFINED;
    bool has = false;
    if (!glecma_array_dense_element(agent, array, (uint32_t)k, &element, &has)) {
      return GLECMA_OK;
    }
    if (includes ? glecma_same_value_zero(element, needle) : has && glecma_is_strictly_equal(element, needle)) {
      found = k;
      break;
    }
  }
  *taken = true;
  return glecma_done_value(agent, out, includes ? glecma_value_from_bool(found >= 0.0) : glecma_number(found), failure);
}

static GLECMA_Result fast_array_index_of(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  return fast_array_search(agent, this_value, arguments, out, taken, failure, false);
}

static GLECMA_Result fast_array_includes(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  return fast_array_search(agent, this_value, arguments, out, taken, failure, true);
}

// Object.keys (clause 20.1.2.17) of an object whose own keys are what its storage says. Every step before the answer makes
// only objects nothing else can see, so a refused one declines and the general path does it all again.
static GLECMA_Result fast_object_keys(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  (void)this_value;
  const GLECMA_Value o = argument_word(agent, arguments, 0);
  if (!glecma_object_fast_keys_ok(agent, o) || glecma_object_own_key_count(o) > KEYS_LIMIT) {
    return GLECMA_OK;
  }
  GLECMA_Handle object = GLECMA_NO_HANDLE, keys = GLECMA_NO_HANDLE, realm = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE,
                result = GLECMA_NO_HANDLE, item = GLECMA_NO_HANDLE;
  GLECMA_Outcome appended = GLECMA_OUTCOME_INIT;
  GLECMA_Result r = glecma_handle_new(agent, o, &object, NULL);
  if (r == GLECMA_OK) {
    r = glecma_object_own_keys(agent, object, &keys, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_current(agent, &realm, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &proto, NULL, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_array_create(agent, 0, proto, &result, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &item, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &appended, NULL);
  }
  uint32_t n = 0, count = 0;
  if (r == GLECMA_OK) {
    (void)glecma_slots_value_words(glecma_hv(agent, keys), &n);
  }
  for (uint32_t i = 0; r == GLECMA_OK && i < n; i++) {
    uint32_t have = 0;
    const GLECMA_Value key = glecma_slots_value_words(glecma_hv(agent, keys), &have)[i];
    if (glecma_key_is_symbol(key) || !glecma_object_own_is_enumerable(agent, glecma_hv(agent, object), key)) {
      continue;
    }
    r = glecma_scope_open(agent, NULL);
    if (r != GLECMA_OK) {
      break;
    }
    if (glecma_key_is_index(key)) {
      GLECMA_Handle text = GLECMA_NO_HANDLE;
      r = glecma_number_to_string(agent, (double)glecma_key_index(key), &text, NULL);
      if (r == GLECMA_OK) {
        r = glecma_handle_set(agent, item, glecma_hv(agent, text));
      }
    } else {
      r = glecma_handle_set(agent, item, key);
    }
    if (r == GLECMA_OK) {
      bool added = false;
      r = glecma_object_fast_add(agent, glecma_hv(agent, result), glecma_key_of_index(count), glecma_hv(agent, item), &added);
      if (r == GLECMA_OK && !added) {
        r = glecma_array_append(agent, result, item, false, &appended, NULL);
      }
      count++;
    }
    (void)glecma_scope_close(agent);
  }
  if (r != GLECMA_OK) {
    return GLECMA_OK;
  }
  *taken = true;
  return glecma_done_value(agent, out, glecma_hv(agent, result), failure);
}

// charCodeAt, codePointAt and charAt (clauses 22.1.3.2 to 22.1.3.4) of a string at a Number: `what` is the kernel's operand.
static GLECMA_Result fast_string_unit(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure, int32_t what) {
  GLECMA_Value operands[3] = {GLECMA_UNDEFINED, GLECMA_UNDEFINED, glecma_number_from_int32(what)};
  double at = 0.0;
  (void)glecma_handle_get(agent, this_value, &operands[0]);
  if (!glecma_value_is_string(operands[0]) || !position_word(agent, arguments, 0, 0.0, &at)) {
    return GLECMA_OK;
  }
  operands[1] = glecma_number(at);
  return fast_kernel(agent, operands, 3, out, taken, failure, glecma_kernel_string_unit_at);
}

static GLECMA_Result fast_string_char_code_at(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  return fast_string_unit(agent, this_value, arguments, out, taken, failure, 0);
}

static GLECMA_Result fast_string_code_point_at(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  return fast_string_unit(agent, this_value, arguments, out, taken, failure, 1);
}

static GLECMA_Result fast_string_char_at(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  return fast_string_unit(agent, this_value, arguments, out, taken, failure, 2);
}

// String.prototype.indexOf (clause 22.1.3.9) of a short string in a short string.
static GLECMA_Result fast_string_index_of(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  GLECMA_Value operands[4] = {GLECMA_UNDEFINED, argument_word(agent, arguments, 0), GLECMA_UNDEFINED, glecma_number_from_int32(0)};
  double from = 0.0;
  (void)glecma_handle_get(agent, this_value, &operands[0]);
  if (!is_short_text(operands[0]) || !is_short_text(operands[1]) || !position_word(agent, arguments, 1, 0.0, &from)) {
    return GLECMA_OK;
  }
  operands[2] = glecma_number(from);
  return fast_kernel(agent, operands, 4, out, taken, failure, glecma_kernel_string_search);
}

// A short part of a string from `from` to `to`, which are in its length.
static GLECMA_Result fast_string_part(GLECMA_Agent * agent, GLECMA_Value text, double from, double to, GLECMA_Outcome * out,
    bool * taken, GLECMA_Failure * failure) {
  const GLECMA_Value operands[3] = {text, glecma_number(from), glecma_number(to)};
  return to - from <= (double)FAST_TEXT ? fast_kernel(agent, operands, 3, out, taken, failure, glecma_kernel_string_substring)
                                        : GLECMA_OK;
}

/* ---- RegExp: exec and test of an object nothing has touched (documentation/design.md, "Regular expressions") --------- */

// Whether RegExpExec of the object would run the realm's own `exec`: no `exec` of its own, the realm's RegExp.prototype as
// its prototype, and that object as it was made.
static bool regexp_exec_is_initial(GLECMA_Agent * agent, GLECMA_Handle object) {
  GLECMA_Handle realm = GLECMA_NO_HANDLE, cell = GLECMA_NO_HANDLE, initial = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE,
      key = GLECMA_NO_HANDLE;
  GLECMA_Value word = GLECMA_UNDEFINED, expected = GLECMA_UNDEFINED, actual = GLECMA_NULL;
  bool own = true;
  GLECMA_PropertyDescriptor d = {0};
  if (glecma_realm_current(agent, &realm, NULL) != GLECMA_OK ||
      glecma_realm_regexp_prototype_cell(agent, realm, &cell, NULL) != GLECMA_OK ||
      glecma_handle_get(agent, cell, &word) != GLECMA_OK || !glecma_cell_value_valid(agent, word) ||
      glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_REG_EXP_PROTOTYPE, &initial, NULL, NULL) != GLECMA_OK ||
      glecma_object_get_prototype(agent, object, &proto, NULL) != GLECMA_OK ||
      glecma_handle_get(agent, initial, &expected) != GLECMA_OK ||
      (proto != GLECMA_NO_HANDLE && glecma_handle_get(agent, proto, &actual) != GLECMA_OK)) {
    return false;
  }
  return actual == expected && glecma_key_from_latin1(agent, (const uint8_t *)"exec", 4, &key, NULL) == GLECMA_OK &&
      glecma_object_get_own_property(agent, object, key, &own, &d, NULL) == GLECMA_OK && !own;
}

// RegExpBuiltinExec when nothing it reads can run script and one step of the search decides it: `taken` false otherwise,
// with nothing changed that a program can see, and the general path does the whole of it again. The fuel of a step that did
// not decide is spent all the same, or a pattern made for it would have that much free at each call.
static GLECMA_Result fast_regexp(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments, GLECMA_Outcome * out,
    bool * taken, GLECMA_Failure * failure, bool test) {
  GLECMA_Value record = GLECMA_UNDEFINED, object = GLECMA_UNDEFINED;
  if (!glecma_value_is_string(argument_word(agent, arguments, 0)) ||
      glecma_handle_get(agent, this_value, &object) != GLECMA_OK || !glecma_value_is_object(object) ||
      !glecma_islot_get(agent, object, GLECMA_ISLOT_REGEXP_DATA, &record) || glecma_value_is_undefined(record)) {
    return GLECMA_OK;
  }
  uint32_t count = 0;
  const GLECMA_Value * fields = glecma_slots_value_words(record, &count);
  if (count != GLECMA_REGEXP_WORDS) {
    return GLECMA_OK;
  }
  const uint32_t bits = (uint32_t)glecma_number_value(fields[GLECMA_REGEXP_BITS]);
  const bool stores = (bits & (GLECMA_REGEXP_GLOBAL | GLECMA_REGEXP_STICKY)) != 0;
  GLECMA_Handle key = GLECMA_NO_HANDLE;
  bool found = false;
  GLECMA_PropertyDescriptor d = {0};
  GLECMA_Value last = GLECMA_UNDEFINED;
  if (glecma_key_from_latin1(agent, (const uint8_t *)"lastIndex", 9, &key, NULL) != GLECMA_OK ||
      glecma_object_get_own_property(agent, this_value, key, &found, &d, NULL) != GLECMA_OK || !found ||
      (d.fields & GLECMA_DESC_VALUE) == 0 || (stores && !d.writable) ||
      glecma_handle_get(agent, d.value, &last) != GLECMA_OK || !glecma_value_is_number(last)) {
    return GLECMA_OK;
  }
  const double at = glecma_number_value(last);
  if (!(at >= 0.0 && at <= (double)INT32_MAX && at == (double)(uint32_t)at) || __builtin_signbit(at) ||
      (test && !regexp_exec_is_initial(agent, this_value))) {
    return GLECMA_OK;
  }
  const double start = stores ? at : 0.0;
  GLECMA_Handle match = GLECMA_NO_HANDLE, built = GLECMA_NO_HANDLE;
  GLECMA_Value answer = test ? GLECMA_FALSE : GLECMA_NULL;
  uint32_t end = 0;
  if (start <= (double)glecma_string_value_length(argument_word(agent, arguments, 0))) {
    GLECMA_Handle operands[4] = {this_value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    if (glecma_handle_new(agent, argument_word(agent, arguments, 0), &operands[1], NULL) != GLECMA_OK ||
        glecma_handle_new(agent, glecma_number(start), &operands[2], NULL) != GLECMA_OK ||
        glecma_handle_new(agent, GLECMA_UNDEFINED, &operands[3], NULL) != GLECMA_OK) {
      return GLECMA_OK;
    }
    GLECMA_KernelCall call = {agent, operands, 4, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
    const GLECMA_KernelStatus status = glecma_kernel_regexp_match(&call);
    if (status == GLECMA_KSTATUS_UNWIND) {
      *taken = true;
      return GLECMA_ERR_LIMIT;
    }
    GLECMA_Value word = GLECMA_UNDEFINED;
    if (status != GLECMA_KSTATUS_DONE || glecma_handle_get(agent, call.result, &word) != GLECMA_OK) {
      return GLECMA_OK; // not decided in one step, or refused: the general path meets it
    }
    if (word != GLECMA_NULL) {
      match = call.result;
      end = glecma_regexp_match_span(glecma_regexp_match_of(agent, word))[1];
      answer = GLECMA_TRUE;
    }
  }
  if (match != GLECMA_NO_HANDLE && !test) {
    GLECMA_KernelCall call = {agent, &match, 1, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
    const GLECMA_KernelStatus status = glecma_kernel_regexp_build_result(&call);
    if (status == GLECMA_KSTATUS_UNWIND) {
      *taken = true;
      return GLECMA_ERR_LIMIT;
    }
    if (status != GLECMA_KSTATUS_DONE) {
      return GLECMA_OK;
    }
    built = call.result;
  }
  // From here the call has happened.
  *taken = true;
  GLECMA_Result r = GLECMA_OK;
  if (stores) {
    GLECMA_Handle value = GLECMA_NO_HANDLE;
    bool ok = false;
    r = glecma_handle_new(agent, glecma_number((double)end), &value, failure);
    if (r == GLECMA_OK) {
      const GLECMA_PropertyDescriptor set = {GLECMA_DESC_VALUE, false, false, false, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
      r = glecma_object_define_own_property(agent, this_value, key, &set, &ok, failure);
    }
  }
  if (r == GLECMA_OK && match != GLECMA_NO_HANDLE) {
    GLECMA_KernelCall call = {agent, &match, 1, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
    r = glecma_kernel_regexp_matched(&call) == GLECMA_KSTATUS_DONE ? GLECMA_OK : GLECMA_ERR_INTERNAL;
  }
  if (r == GLECMA_OK && built != GLECMA_NO_HANDLE) {
    r = glecma_handle_get(agent, built, &answer);
  }
  return r == GLECMA_OK ? glecma_done_value(agent, out, answer, failure) : r;
}

static GLECMA_Result fast_regexp_exec(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  return fast_regexp(agent, this_value, arguments, out, taken, failure, false);
}

static GLECMA_Result fast_regexp_test(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  return fast_regexp(agent, this_value, arguments, out, taken, failure, true);
}

// A position in a string of `length` units: the integer of `at`, no less than 0 and no more than the length. A negative one
// counts from the end when `relative`.
static double clamped(double at, double length, bool relative) {
  at = at != at ? 0.0 : trunc(at);
  if (at < 0.0) {
    at = relative && at + length > 0.0 ? at + length : 0.0;
  }
  return at < length ? at : length;
}

// slice (clause 22.1.3.22) and substring (clause 22.1.3.25) of a string between two Numbers.
static GLECMA_Result fast_string_slice(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  GLECMA_Value text = GLECMA_UNDEFINED;
  double from = 0.0, to = 0.0;
  (void)glecma_handle_get(agent, this_value, &text);
  if (!glecma_value_is_string(text)) {
    return GLECMA_OK;
  }
  const double n = (double)glecma_string_value_length(text);
  if (!position_word(agent, arguments, 0, 0.0, &from) || !position_word(agent, arguments, 1, n, &to)) {
    return GLECMA_OK;
  }
  from = clamped(from, n, true);
  to = clamped(to, n, true);
  return fast_string_part(agent, text, from, to > from ? to : from, out, taken, failure);
}

static GLECMA_Result fast_string_substring(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  GLECMA_Value text = GLECMA_UNDEFINED;
  double from = 0.0, to = 0.0;
  (void)glecma_handle_get(agent, this_value, &text);
  if (!glecma_value_is_string(text)) {
    return GLECMA_OK;
  }
  const double n = (double)glecma_string_value_length(text);
  if (!position_word(agent, arguments, 0, 0.0, &from) || !position_word(agent, arguments, 1, n, &to)) {
    return GLECMA_OK;
  }
  from = clamped(from, n, false);
  to = clamped(to, n, false);
  return fast_string_part(agent, text, from < to ? from : to, from < to ? to : from, out, taken, failure);
}

// Array.prototype.pop (clause 23.1.3.22) of an array whose last element is a plain one.
static GLECMA_Result fast_array_pop(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  (void)arguments;
  return glecma_array_fast_pop(agent, this_value, taken, out, failure);
}

// Array.prototype.push (clause 23.1.3.23) of one value onto an Array exotic object whose chain has no indexed property:
// Set(O, len, E, true) is then a CreateDataProperty at the end and the length follows from it (object/array.c).
static GLECMA_Result fast_array_push(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {
  *taken = false;
  GLECMA_Value list = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, arguments, &list);
  uint32_t n = 0;
  if (glecma_value_is_object(list)) {
    (void)glecma_slots_value_words(list, &n);
  }
  if (n != 1u) {
    return GLECMA_OK;
  }
  GLECMA_Handle value;
  GLECMA_Result r = glecma_handle_new(agent, argument_word(agent, arguments, 0), &value, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  return glecma_array_fast_push(agent, this_value, value, taken, out, failure);
}

// DataView's accessors (clause 25.3.4) when nothing is to be converted: an index that is an integer inside the view, an order
// that is a Boolean or absent, and for a set a value of the type's content. The kernel looks, and declines otherwise.
static GLECMA_Result fast_data_view(GLECMA_Agent * agent, GLECMA_Handle this_value, GLECMA_Handle arguments,
    GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure, GLECMA_ElementKind kind, bool set) {
  GLECMA_Value operands[5] = {GLECMA_UNDEFINED, argument_word(agent, arguments, 0), argument_word(agent, arguments, 1)};
  (void)glecma_handle_get(agent, this_value, &operands[0]);
  uint32_t n = 3;
  if (set) {
    operands[n++] = argument_word(agent, arguments, 2);
  }
  operands[n++] = glecma_number_from_int32((int32_t)kind);
  return fast_kernel(agent, operands, n, out, taken, failure, set ? glecma_kernel_dataview_set : glecma_kernel_dataview_get);
}

#define DATA_VIEW_FAST(kind)                                                                                           \
  static GLECMA_Result fast_data_view_get_##kind(GLECMA_Agent * agent, GLECMA_Handle this_value,                      \
      GLECMA_Handle arguments, GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {                         \
    return fast_data_view(agent, this_value, arguments, out, taken, failure, GLECMA_KIND_##kind, false);               \
  }                                                                                                                    \
  static GLECMA_Result fast_data_view_set_##kind(GLECMA_Agent * agent, GLECMA_Handle this_value,                      \
      GLECMA_Handle arguments, GLECMA_Outcome * out, bool * taken, GLECMA_Failure * failure) {                         \
    return fast_data_view(agent, this_value, arguments, out, taken, failure, GLECMA_KIND_##kind, true);                \
  }
DATA_VIEW_KINDS(DATA_VIEW_FAST)
#undef DATA_VIEW_FAST

/* ---- Installing the tables --------------------------------------------------------------------------------- */

GLECMA_Result glecma_builtin_key(GLECMA_Agent * agent, const char * key, GLECMA_Handle * out, GLECMA_Failure * failure) {
  if (key[0] == '@' && key[1] == '@') {
    static const struct {
      const char * name;
      GLECMA_WellKnown which;
    } symbols[] = {
#define GLECMA_WELL_KNOWN(id, name) {name, GLECMA_WELL_KNOWN_##id},
#include "key/wellknown.def"
#undef GLECMA_WELL_KNOWN
    };
    for (size_t i = 0; i < sizeof(symbols) / sizeof(symbols[0]); i++) {
      if (strcmp(symbols[i].name + strlen("Symbol."), key + 2) == 0) {
        GLECMA_Handle sym;
        GLECMA_Result r = glecma_symbol_well_known(agent, symbols[i].which, &sym, failure);
        return r == GLECMA_OK ? glecma_key_from_symbol(agent, sym, out, failure) : r;
      }
    }
    return GLECMA_ERR_INVALID;
  }
  return glecma_key_from_latin1(agent, (const uint8_t *)key, strlen(key), out, failure);
}

static GLECMA_Result define_data(GLECMA_Agent * agent, GLECMA_Handle holder, GLECMA_Handle key, GLECMA_Handle value,
    uint8_t attrs, GLECMA_Failure * failure) {
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      (attrs & GLECMA_PROP_W) != 0, (attrs & GLECMA_PROP_E) != 0, (attrs & GLECMA_PROP_C) != 0, value, GLECMA_NO_HANDLE,
      GLECMA_NO_HANDLE};
  bool ok = false;
  GLECMA_Result r = glecma_object_define_own_property(agent, holder, key, &d, &ok, failure);
  return r == GLECMA_OK && !ok ? GLECMA_ERR_INTERNAL : r;
}

// An accessor's two halves arrive as two rows; each defines its own half, the first with the attributes.
static GLECMA_Result define_accessor_half(GLECMA_Agent * agent, GLECMA_Handle holder, GLECMA_Handle key, GLECMA_Handle fn,
    bool getter, uint8_t attrs, GLECMA_Failure * failure) {
  GLECMA_PropertyDescriptor d = {(getter ? GLECMA_DESC_GET : GLECMA_DESC_SET) | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      false, (attrs & GLECMA_PROP_E) != 0, (attrs & GLECMA_PROP_C) != 0, GLECMA_NO_HANDLE, getter ? fn : GLECMA_NO_HANDLE,
      getter ? GLECMA_NO_HANDLE : fn};
  bool ok = false;
  GLECMA_Result r = glecma_object_define_own_property(agent, holder, key, &d, &ok, failure);
  return r == GLECMA_OK && !ok ? GLECMA_ERR_INTERNAL : r;
}

// Whether a row is part of this build and this realm: its build_option is one the build has, its feature one the
// realm's feature set has.
static bool option_in(const char * const * options, const char * name) {
  for (size_t i = 0; options != NULL && options[i] != NULL; i++) {
    if (strcmp(options[i], name) == 0) {
      return true;
    }
  }
  return false;
}

// The rows of the stack extension: Error.captureStackTrace and Error.stackTraceLimit.
static bool is_stack_row(const GLECMA_PropertyRow * row) {
  return row->owner == GLECMA_INTRINSIC_ERROR && row->type != GLECMA_ROW_OBJECT &&
      (strcmp(row->key, "captureStackTrace") == 0 || strcmp(row->key, "stackTraceLimit") == 0);
}

// The rows of the legacy RegExp extension: the static accessors of %RegExp%.
static bool is_regexp_legacy_row(const GLECMA_PropertyRow * row) {
  return row->owner == GLECMA_INTRINSIC_REG_EXP && (row->role == GLECMA_ROLE_GETTER || row->role == GLECMA_ROLE_SETTER) &&
      row->key[0] != '@';
}

static bool row_active(const GLECMA_Agent * agent, GLECMA_Handle realm, const GLECMA_PropertyRow * row,
    const char * const * options) {
  if (row->build_option != NULL && !option_in(options, row->build_option)) {
    return false;
  }
  // An extension is read from the realm's option by the code that knows its rows, not stated as a condition of them.
  if (is_stack_row(row)) {
    return glecma_realm_extension_enabled(agent, realm, GLECMA_EXTENSION_STACK);
  }
  if (is_regexp_legacy_row(row)) {
    return glecma_realm_extension_enabled(agent, realm, GLECMA_EXTENSION_REGEXP_LEGACY_STATICS);
  }
  if (row->feature != NULL && !glecma_realm_has_feature(agent, realm, row->feature)) {
    return false;
  }
  return true;
}

// The handle of the object that holds a row's property, or no handle when the intrinsic that holds it is not in this
// realm (a feature-conditioned intrinsic its feature set lacks).
static GLECMA_Result holder_of(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Handle global, uint16_t owner,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  if (owner == GLECMA_INTRINSIC_GLOBAL) {
    *out = global;
    return GLECMA_OK;
  }
  bool populated = false;
  GLECMA_Result r = glecma_realm_intrinsic(agent, realm, (GLECMA_Intrinsic)owner, out, &populated, failure);
  if (r == GLECMA_OK && !populated) {
    *out = GLECMA_NO_HANDLE;
  }
  return r;
}

static const GLECMA_PropertyRow * header_of(const GLECMA_PropertyRow * rows, size_t count, uint16_t intrinsic) {
  for (size_t i = 0; i < count; i++) {
    if (rows[i].type == GLECMA_ROW_OBJECT && rows[i].owner == intrinsic) {
      return &rows[i];
    }
  }
  return NULL;
}

// Pass 0: the objects the tables make. A prototype that is made after the object that has it is waited for: the rows
// are walked until a walk makes nothing.
static GLECMA_Result make_objects(GLECMA_Agent * agent, GLECMA_Handle realm, const GLECMA_PropertyRow * rows, size_t count,
    GLECMA_Failure * failure) {
  bool progress = true;
  bool * done = calloc(count > 0 ? count : 1u, sizeof(bool));
  if (done == NULL) {
    return GLECMA_ERR_OOM;
  }
  GLECMA_Result r = GLECMA_OK;
  while (progress && r == GLECMA_OK) {
    progress = false;
    for (size_t i = 0; i < count && r == GLECMA_OK; i++) {
      const GLECMA_PropertyRow * row = &rows[i];
      if (done[i] || row->type != GLECMA_ROW_OBJECT || row->made == GLECMA_MADE_REALM ||
          row->made == GLECMA_MADE_FUNCTION) {
        continue;
      }
      r = glecma_scope_open(agent, failure);
      if (r != GLECMA_OK) {
        break;
      }
      GLECMA_Handle parent, object;
      bool populated = false;
      r = glecma_realm_intrinsic(agent, realm, (GLECMA_Intrinsic)row->parent, &parent, &populated, failure);
      if (r == GLECMA_OK && populated) {
        switch (row->made) {
          case GLECMA_MADE_ARRAY:
            // An Array exotic object (clause 23.1.3 for %Array.prototype%).
            r = glecma_array_create(agent, 0, parent, &object, failure);
            break;
          case GLECMA_MADE_STRING: {
            // A String exotic object whose [[StringData]] is the empty string (clause 22.1.3 for %String.prototype%).
            GLECMA_Handle empty;
            r = glecma_string_from_latin1(agent, (const uint8_t *)"", 0, &empty, failure);
            if (r == GLECMA_OK) {
              r = glecma_string_object_create(agent, empty, parent, &object, failure);
            }
            break;
          }
          default:
            r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, parent, &object, failure);
            break;
        }
        if (r == GLECMA_OK) {
          r = glecma_realm_set_intrinsic(agent, realm, (GLECMA_Intrinsic)row->owner, object);
          done[i] = true;
          progress = true;
        }
      }
      (void)glecma_scope_close(agent);
    }
  }
  for (size_t i = 0; r == GLECMA_OK && i < count; i++) {
    if (rows[i].type == GLECMA_ROW_OBJECT && !done[i] && rows[i].made != GLECMA_MADE_REALM &&
        rows[i].made != GLECMA_MADE_FUNCTION) {
      r = GLECMA_ERR_INTERNAL; // a prototype that no row makes
    }
  }
  free(done);
  return r;
}

// An ordinary object with no prototype whose own properties are the names of a list, in order, each true.
static GLECMA_Result names_object(GLECMA_Agent * agent, const char * names, GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Handle yes;
  GLECMA_Result r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, out, failure);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_TRUE, &yes, failure);
  }
  while (r == GLECMA_OK && *names != '\0') {
    const size_t n = strcspn(names, " ");
    GLECMA_Handle key;
    r = glecma_key_from_latin1(agent, (const uint8_t *)names, n, &key, failure);
    if (r == GLECMA_OK) {
      r = define_data(agent, *out, key, yes, GLECMA_PROP_W | GLECMA_PROP_E | GLECMA_PROP_C, failure);
    }
    names += n + strspn(names + n, " ");
  }
  return r;
}

// A value row's value, in a new handle.
static GLECMA_Result value_of(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Handle global,
    const GLECMA_PropertyRow * row, GLECMA_Handle * out, GLECMA_Failure * failure) {
  switch (row->vkind) {
    case GLECMA_VK_INTRINSIC: {
      bool populated = false;
      GLECMA_Result r = glecma_realm_intrinsic(agent, realm, (GLECMA_Intrinsic)row->vintrinsic, out, &populated, failure);
      return r == GLECMA_OK && !populated ? GLECMA_ERR_INTERNAL : r;
    }
    case GLECMA_VK_STRING:
      return glecma_string_from_latin1(agent, (const uint8_t *)row->vstring, strlen(row->vstring), out, failure);
    case GLECMA_VK_NAMES:
      return names_object(agent, row->vstring, out, failure);
    case GLECMA_VK_NUMBER:
      return glecma_handle_new(agent, glecma_number(row->vnumber), out, failure);
    case GLECMA_VK_UNDEFINED:
      return glecma_handle_new(agent, GLECMA_UNDEFINED, out, failure);
    case GLECMA_VK_WELL_KNOWN:
      return glecma_symbol_well_known(agent, (GLECMA_WellKnown)row->vwell_known, out, failure);
    case GLECMA_VK_GLOBAL_OBJECT:
      return glecma_handle_new(agent, glecma_hv(agent, global), out, failure);
    case GLECMA_VK_THROWER: {
      bool populated = false;
      GLECMA_Result r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_THROW_TYPE_ERROR, out, &populated, failure);
      return r == GLECMA_OK && !populated ? GLECMA_ERR_INTERNAL : r;
    }
    default:
      return GLECMA_ERR_INTERNAL;
  }
}

GLECMA_Result glecma_builtins_install_rows(GLECMA_Agent * agent, GLECMA_Handle realm, const GLECMA_PropertyRow * rows,
    size_t count, const GLECMA_Native * function_entries, const char * const * build_options, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  size_t functions = 0;
  for (size_t i = 0; i < count; i++) {
    functions += rows[i].type == GLECMA_ROW_FUNCTION ? 1u : 0u;
  }
  GLECMA_Handle global, made = GLECMA_NO_HANDLE;
  r = glecma_realm_global_object(agent, realm, &global, failure);
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, (uint32_t)(functions > 0 ? functions : 1u), &made, failure);
  }
  if (r == GLECMA_OK) {
    r = make_objects(agent, realm, rows, count, failure);
  }
  // Pass 1: the function objects, and the intrinsics some of them are.
  size_t ordinal = 0;
  for (size_t i = 0; r == GLECMA_OK && i < count; i++) {
    const GLECMA_PropertyRow * row = &rows[i];
    if (row->type != GLECMA_ROW_FUNCTION) {
      continue;
    }
    size_t mine = ordinal++;
    if ((row->owner == GLECMA_INTRINSIC_HIDDEN && row->slot == GLECMA_INTRINSIC_NONE) ||
        !row_active(agent, realm, row, build_options)) {
      continue; // a function the engine makes by name when it needs one, or a row this build or realm lacks
    }
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    GLECMA_Handle fn, parent;
    const GLECMA_PropertyRow * header = row->slot != GLECMA_INTRINSIC_NONE ? header_of(rows, count, row->slot) : NULL;
    r = glecma_realm_intrinsic(agent, realm,
        header != NULL ? (GLECMA_Intrinsic)header->parent : GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &parent, NULL, failure);
    if (r == GLECMA_OK) {
      r = row->kind == GLECMA_FKIND_CTOR || row->kind == GLECMA_FKIND_KCTOR ? glecma_native_constructor_new(agent, &function_entries[mine], parent, &fn, failure)
                                         : glecma_native_function_new(agent, &function_entries[mine], parent, &fn, failure);
    }
    if (r == GLECMA_OK) {
      (void)glecma_slots_set(agent, made, (uint32_t)mine, glecma_hv(agent, fn));
      if (row->slot != GLECMA_INTRINSIC_NONE) {
        r = glecma_realm_set_intrinsic(agent, realm, (GLECMA_Intrinsic)row->slot, fn);
      }
    }
    // %ThrowTypeError% is frozen (clause 10.2.4.1): its "length" and "name" cannot be changed and nothing added.
    if (r == GLECMA_OK && row->slot == GLECMA_INTRINSIC_THROW_TYPE_ERROR) {
      r = glecma_object_set_integrity(agent, fn, GLECMA_INTEGRITY_FROZEN, failure);
    }
    (void)glecma_scope_close(agent);
  }
  // Pass 2: the properties, in the tables' order.
  ordinal = 0;
  for (size_t i = 0; r == GLECMA_OK && i < count; i++) {
    const GLECMA_PropertyRow * row = &rows[i];
    if (row->type == GLECMA_ROW_OBJECT) {
      continue;
    }
    size_t mine = row->type == GLECMA_ROW_FUNCTION ? ordinal++ : 0;
    if (row->owner == GLECMA_INTRINSIC_HIDDEN || !row_active(agent, realm, row, build_options)) {
      continue;
    }
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    GLECMA_Handle holder, key, value;
    r = holder_of(agent, realm, global, row->owner, &holder, failure);
    if (r == GLECMA_OK && holder == GLECMA_NO_HANDLE) {
      // The intrinsic that holds the row is a feature's and this realm lacks it. A row of a build's own table with no
      // holder is a defect of the table.
      r = glecma_intrinsic_feature((GLECMA_Intrinsic)row->owner) != NULL ? GLECMA_OK : GLECMA_ERR_INTERNAL;
      (void)glecma_scope_close(agent);
      continue;
    }
    if (r == GLECMA_OK) {
      r = glecma_builtin_key(agent, row->key, &key, failure);
    }
    if (r == GLECMA_OK && row->type == GLECMA_ROW_FUNCTION) {
      GLECMA_Value fv = GLECMA_UNDEFINED;
      (void)glecma_slots_get(agent, made, (uint32_t)mine, &fv);
      r = glecma_handle_new(agent, fv, &value, failure);
      if (r == GLECMA_OK) {
        r = row->role == GLECMA_ROLE_DATA ? define_data(agent, holder, key, value, row->attrs, failure)
                                          : define_accessor_half(agent, holder, key, value,
                                                row->role == GLECMA_ROLE_GETTER, row->attrs, failure);
      }
    } else if (r == GLECMA_OK && row->vkind != GLECMA_VK_CREATION_NUMBER) {
      r = value_of(agent, realm, global, row, &value, failure);
      if (r == GLECMA_OK && row->vkind == GLECMA_VK_THROWER) {
        r = define_accessor_half(agent, holder, key, value, true, row->attrs, failure);
        if (r == GLECMA_OK) {
          r = define_accessor_half(agent, holder, key, value, false, row->attrs, failure);
        }
      } else if (r == GLECMA_OK) {
        r = define_data(agent, holder, key, value, row->attrs, failure);
      }
    }
    (void)glecma_scope_close(agent);
  }
  (void)glecma_scope_close(agent);
  return r;
}

// The options this build has: the image's `--enable` options, as the Makefile names them.
static const char * const build_options[] = {
#ifdef GLECMA_BUILD_OPTION_LIST
    GLECMA_BUILD_OPTION_LIST
#endif
    NULL};

// %Boolean.prototype% has [[BooleanData]] false (clause 20.3.3) and %Number.prototype% [[NumberData]] +0 (clause
// 21.1.3), so that their own methods accept them. The slot numbers are the wrapper kinds the dialect uses.
static GLECMA_Result set_primitive_prototypes(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure) {
  static const struct {
    GLECMA_Intrinsic proto;
    uint32_t slot;
  } rows[] = {{GLECMA_INTRINSIC_BOOLEAN_PROTOTYPE, 0u}, {GLECMA_INTRINSIC_NUMBER_PROTOTYPE, 1u}};
  GLECMA_Result r = GLECMA_OK;
  for (size_t i = 0; r == GLECMA_OK && i < sizeof(rows) / sizeof(rows[0]); i++) {
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    GLECMA_Handle proto, data;
    bool populated = false;
    r = glecma_realm_intrinsic(agent, realm, rows[i].proto, &proto, &populated, failure);
    if (r == GLECMA_OK && populated) {
      r = glecma_handle_new(agent,
          rows[i].slot == 0u ? glecma_value_from_bool(false) : glecma_number_from_int32(0), &data, failure);
      if (r == GLECMA_OK) {
        r = glecma_islot_set(agent, proto, rows[i].slot, data, failure);
      }
    }
    (void)glecma_scope_close(agent);
  }
  return r;
}

GLECMA_Result glecma_builtins_install(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_builtins_install_rows(agent, realm, glecma_builtin_rows, glecma_builtin_row_count, entries,
      build_options, failure);
  return r == GLECMA_OK ? set_primitive_prototypes(agent, realm, failure) : r;
}

/* ---- A call answered from the caller's slots ------------------------------------------------------------------- */

bool glecma_builtin_is_array_iterator_next(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_native_entry(agent, v) == &entries[FNROW_ARRAY_ITERATOR_PROTOTYPE_NEXT];
}

bool glecma_builtin_is_array_push(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_native_entry(agent, v) == &entries[FNROW_ARRAY_PROTOTYPE_PUSH];
}

bool glecma_builtin_spread_is_plain(const GLECMA_Agent * agent, GLECMA_Value iterable, uint32_t * out_length) {
  const GLECMA_AgentRecord * record = glecma_agent_record(agent);
  GLECMA_Value method = GLECMA_UNDEFINED, next = GLECMA_UNDEFINED, length = GLECMA_UNDEFINED;
  bool found = false, writable = false;
  if (record == NULL || !glecma_object_fast_dense(agent, iterable) ||
      !glecma_object_fast_lookup(agent, iterable, record->well_known[GLECMA_WELL_KNOWN_ITERATOR], &method, &found) ||
      !found) {
    return false;
  }
  const GLECMA_Value realm = glecma_realm_current_word(agent);
  if (method != glecma_realm_intrinsic_word(agent, realm, GLECMA_INTRINSIC_ARRAY_PROTOTYPE_VALUES) ||
      !glecma_object_fast_lookup(agent, glecma_realm_intrinsic_word(agent, realm, GLECMA_INTRINSIC_ARRAY_ITERATOR_PROTOTYPE),
          glecma_atom_peek_latin1(agent, (const uint8_t *)"next", 4), &next, &found) ||
      !found || !glecma_builtin_is_array_iterator_next(agent, next) ||
      !glecma_object_own_data(agent, iterable, glecma_atom_peek_latin1(agent, (const uint8_t *)"length", 6), &length,
          &writable) || !glecma_value_is_number(length) || glecma_number_value(length) > SEARCH_LIMIT) {
    return false;
  }
  *out_length = (uint32_t)glecma_number_value(length);
  for (uint32_t i = 0; i < *out_length; i++) {
    GLECMA_Value element = GLECMA_UNDEFINED;
    bool has = false;
    if (!glecma_array_dense_element(agent, iterable, i, &element, &has)) {
      return false; // an accessor runs script, which the general path does in its turn
    }
  }
  return true;
}

bool glecma_builtin_call_values(const GLECMA_Agent * agent, GLECMA_Value callee, GLECMA_Value this_value,
    const GLECMA_Value * args, uint32_t argc, GLECMA_Value * out) {
  const GLECMA_Native * entry = glecma_native_entry(agent, callee);
  if (agent->slow_paths_only || entry < entries || entry >= entries + ROW_COUNT) {
    return false;
  }
  const GLECMA_FastPath fast = fn_rows[entry - entries].fast;
  if (fast == NULL) {
    return false;
  }
  if (fast == fast_string_char_code_at || fast == fast_string_code_point_at) {
    const GLECMA_Value at = argc > 0u ? args[0] : GLECMA_UNDEFINED;
    return glecma_value_is_string(this_value) && (glecma_value_is_number(at) || glecma_value_is_undefined(at)) &&
        glecma_string_unit_value(this_value, glecma_value_is_number(at) ? glecma_number_value(at) : 0.0,
            fast == fast_string_code_point_at, out);
  }
  GLECMA_KernelFn kernel = NULL;
  uint32_t takes = 0;
#define X(name, count)                                                                                                 \
  if (fast == fast_##name) {                                                                                           \
    kernel = glecma_kernel_##name;                                                                                     \
    takes = count;                                                                                                     \
  }
  NUMBER_KERNELS(X)
#undef X
  if (kernel == NULL || argc != takes || takes == 0u || takes > 2u) {
    return false;
  }
  double x[2] = {0.0, 0.0};
  for (uint32_t i = 0; i < takes; i++) {
    if (!glecma_value_is_number(args[i])) {
      return false;
    }
    x[i] = glecma_number_value(args[i]);
  }
  double answer = 0.0;
  if (!glecma_math_on_doubles(kernel, x, takes, &answer)) {
    return false;
  }
  *out = glecma_number(answer);
  return true;
}
