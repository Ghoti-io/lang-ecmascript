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
 * The native function and the error object: their layouts, their types and
 * the native entry's cell. See function.h.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "call/call.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/function.h"
#include "realm/realm.h"
#include "object/object_internal.h"
#include "string/str.h"

#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/store.h>

#include <stdint.h>
#include <string.h>

/* ---- Layouts ------------------------------------------------------------------------------- */

/** @brief A native function's tail: its cell (traced) and its entry (a
 *  pointer to static data, not a value). */
typedef struct {
  GLECMA_Value cell;
  const GLECMA_Native * entry;
} NativeTail;

/** @brief An error's tail: its kind, an int32 Number word. */
typedef struct {
  GLECMA_Value kind;
} ErrorTail;

static GRHEAP_Result no_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result no_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static void native_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Object * o = payload;
  glecma_object_trace_common(tracer, o);
  NativeTail * t = glecma_object_tail(o);
  grheap_trace_word(tracer, &t->cell);
}

static void error_trace(GRHEAP_Tracer * tracer, void * payload) {
  glecma_object_trace_common(tracer, payload); // the kind is a Number
}

static const GRHEAP_Type native_function_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript native function",
    GLECMA_OBJECT_HEADER + sizeof(NativeTail), native_trace, NULL, NULL, no_snapshot, no_restore,
    &glecma_value_codec);

static const GRHEAP_Type error_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript error",
    GLECMA_OBJECT_HEADER + sizeof(ErrorTail), error_trace, NULL, NULL, no_snapshot, no_restore,
    &glecma_value_codec);

const GRHEAP_Type * glecma_native_function_heap_type(void) {
  return &native_function_type;
}

const GRHEAP_Type * glecma_error_heap_type(void) {
  return &error_type;
}

/* ---- Types ----------------------------------------------------------------------------------- */

// The native function's table: the Ordinary methods, and [[Call]] (clause
// 10.3.1), which is the call seam's.
static const GLECMA_ObjectMethods native_methods = {
    (uint32_t)sizeof(GLECMA_ObjectMethods),
    0u,
    glecma_ordinary_get_prototype_of,
    glecma_ordinary_set_prototype_of,
    glecma_ordinary_is_extensible,
    glecma_ordinary_prevent_extensions,
    glecma_ordinary_get_own_property,
    glecma_ordinary_define_own_property,
    glecma_ordinary_has_property,
    glecma_ordinary_get,
    glecma_ordinary_set,
    glecma_ordinary_delete_property,
    glecma_ordinary_own_property_keys,
    glecma_call_native,
    NULL,
};

static const GLECMA_ObjectTypeIdentity native_identity = {0, 0, "lang-ecmascript native function", 1};
static const GLECMA_ObjectTypeIdentity error_identity = {0, 0, "lang-ecmascript error", 1};

static GLECMA_Result type_of(GLECMA_Agent * agent, uint32_t * slot, const GLECMA_ObjectTypeIdentity * identity,
    const GLECMA_ObjectMethods * methods, GLECMA_Failure * failure) {
  if (*slot != 0) {
    return GLECMA_OK;
  }
  return glecma_object_type_register_entry(agent, identity, methods, NULL, slot, failure);
}

/* ---- Native functions ------------------------------------------------------------------------- */

static NativeTail * native_tail(GLECMA_Value function) {
  return glecma_object_tail(glecma_cell_of(function));
}

bool glecma_value_is_native_function(const GLECMA_Agent * agent, GLECMA_Value v) {
  return agent != NULL && glecma_value_is_object(v) &&
         grheap_type_of(agent->heap, glecma_value_cell(v)) == &native_function_type;
}

const GLECMA_Native * glecma_native_entry(const GLECMA_Agent * agent, GLECMA_Value function) {
  return glecma_value_is_native_function(agent, function) ? native_tail(function)->entry : NULL;
}

// A data property of a fresh object, non-writable, non-enumerable and
// configurable (SetFunctionLength, SetFunctionName), or writable and
// configurable (an error's message).
static GLECMA_Result own_data(GLECMA_Agent * agent, GLECMA_Handle object, const char * name, GLECMA_Handle value,
    bool writable, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle key;
  r = glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &key, failure);
  if (r == GLECMA_OK) {
    GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                       GLECMA_DESC_CONFIGURABLE,
        writable, false, true, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    bool ok = false;
    r = glecma_object_define_own_property(agent, object, key, &d, &ok, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_native_function_new(GLECMA_Agent * agent, const GLECMA_Native * entry, GLECMA_Handle proto,
    GLECMA_Handle * out_function, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || entry == NULL || entry->size != sizeof(GLECMA_Native) || entry->fn == NULL ||
      entry->name == NULL || out_function == NULL || entry->length > INT32_MAX) {
    return glecma_object_invalid(failure, "A NULL agent or output, or an entry that is not complete");
  }
  GLECMA_Result r = type_of(agent, &agent->native_function_type, &native_identity, &native_methods, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle function;
  r = glecma_object_alloc(agent, agent->native_function_type, &native_function_type, sizeof(NativeTail), proto,
      &function, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Handle cell, length, name;
  r = glecma_cell_new(agent, GLECMA_CELL_NATIVE_ENTRY, &cell, failure);
  if (r == GLECMA_OK) {
    NativeTail * t = native_tail(glecma_hv(agent, function));
    t->entry = entry;
    glecma_store(agent, glecma_cell_of(glecma_hv(agent, function)), &t->cell, glecma_hv(agent, cell));
    r = glecma_handle_new(agent, glecma_number_from_int32((int32_t)entry->length), &length, failure);
  }
  if (r == GLECMA_OK) {
    r = own_data(agent, function, "length", length, false, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_string_from_latin1(agent, (const uint8_t *)entry->name, strlen(entry->name), &name, failure);
  }
  if (r == GLECMA_OK) {
    r = own_data(agent, function, "name", name, false, failure);
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  *out_function = function;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_native_swap_entry(GLECMA_Agent * agent, GLECMA_Handle function, const GLECMA_Native * entry,
    GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value f = GLECMA_UNDEFINED;
  if (agent == NULL || entry == NULL || entry->size != sizeof(GLECMA_Native) || entry->fn == NULL ||
      glecma_handle_get(agent, function, &f) != GLECMA_OK || !glecma_value_is_native_function(agent, f)) {
    return glecma_object_invalid(failure, "A handle that is not a native function, or an entry that is not complete");
  }
  NativeTail * t = native_tail(f);
  t->entry = entry;
  // The cell is spent: invalidated, reported, and dropped, so the next
  // request makes a new one.
  GLECMA_Value cell = t->cell;
  glecma_store(agent, glecma_cell_of(f), &t->cell, GLECMA_UNDEFINED);
  glecma_cell_invalidate(agent, cell, GLECMA_CELL_STORE_NATIVE_ENTRY_ENTRY_SWAPPED);
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_native_cell(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle * out_cell,
    GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value f = GLECMA_UNDEFINED;
  if (agent == NULL || out_cell == NULL || glecma_handle_get(agent, function, &f) != GLECMA_OK ||
      !glecma_value_is_native_function(agent, f)) {
    return glecma_object_invalid(failure, "A handle that is not a native function, or a NULL output");
  }
  if (glecma_cell_value_valid(agent, native_tail(f)->cell)) {
    return glecma_handle_new(agent, native_tail(f)->cell, out_cell, failure);
  }
  GLECMA_Handle cell;
  GLECMA_Result r = glecma_cell_new(agent, GLECMA_CELL_NATIVE_ENTRY, &cell, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  f = glecma_hv(agent, function);
  glecma_store(agent, glecma_cell_of(f), &native_tail(f)->cell, glecma_hv(agent, cell));
  *out_cell = cell;
  return glecma_object_ok(failure);
}

/* ---- Errors -------------------------------------------------------------------------------------- */

bool glecma_error_kind(const GLECMA_Agent * agent, GLECMA_Value v, GLECMA_ErrorKind * out_kind) {
  if (agent == NULL || !glecma_value_is_object(v) || grheap_type_of(agent->heap, glecma_value_cell(v)) != &error_type) {
    return false;
  }
  if (out_kind != NULL) {
    const ErrorTail * t = glecma_object_tail(glecma_cell_of(v));
    *out_kind = (GLECMA_ErrorKind)glecma_value_int32(t->kind);
  }
  return true;
}

GLECMA_Result glecma_error_new(GLECMA_Agent * agent, GLECMA_ErrorKind kind, const char * message,
    GLECMA_Handle * out_error, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_error == NULL || (unsigned)kind >= GLECMA_ERROR_KIND_COUNT) {
    return glecma_object_invalid(failure, "A NULL agent or output, or a kind outside the list");
  }
  GLECMA_Result r = type_of(agent, &agent->error_type, &error_identity, glecma_ordinary_methods(), failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle error, proto;
  r = glecma_realm_error_prototype(agent, kind, &proto, failure); // the current realm's, or none
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_object_alloc(agent, agent->error_type, &error_type, sizeof(ErrorTail), proto, &error, failure);
  if (r != GLECMA_OK) {
    if (proto != GLECMA_NO_HANDLE) {
      glecma_handle_drop_last(agent); // the prototype's handle, made first
    }
    return r;
  }
  ErrorTail * t = glecma_object_tail(glecma_cell_of(glecma_hv(agent, error)));
  t->kind = glecma_number_from_int32((int32_t)kind); // a Number: no reference to record
  if (message != NULL) {
    r = glecma_scope_open(agent, failure);
    if (r == GLECMA_OK) {
      GLECMA_Handle text;
      r = glecma_string_from_latin1(agent, (const uint8_t *)message, strlen(message), &text, failure);
      if (r == GLECMA_OK) {
        r = own_data(agent, error, "message", text, true, failure);
      }
      (void)glecma_scope_close(agent);
    }
    if (r != GLECMA_OK) {
      glecma_handle_drop_last(agent);
      if (proto != GLECMA_NO_HANDLE) {
        glecma_handle_drop_last(agent);
      }
      return r;
    }
  }
  if (proto != GLECMA_NO_HANDLE) {
    // One handle for the caller: the prototype's, now holding the error.
    (void)glecma_handle_set(agent, proto, glecma_hv(agent, error));
    glecma_handle_drop_last(agent);
    error = proto;
  }
  *out_error = error;
  return glecma_object_ok(failure);
}
