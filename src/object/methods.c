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
 * The method table and its dispatch, the outcomes, the routine ids, the
 * descriptor operations (clause 6.2.6) and the operations on objects (clause
 * 7.3). Nothing here calls a function value's code: [[Call]] and
 * [[Construct]] are dispatched by the call seam (`src/call/`), and every
 * call an operation needs is returned as a delegate.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/function.h"
#include "object/methods.h"
#include "object/object_internal.h"
#include "object/string_object.h"
#include "object/view_object.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* ---- Routine ids ------------------------------------------------------------------------------ */

static const char * const routine_names[GLECMA_ROUTINE_COUNT] = {
    [GLECMA_ROUTINE_NONE] = "none",
#define GLECMA_DELEGATE(id, name, arity, producers) [GLECMA_ROUTINE_##id] = name,
#include "object/delegates.def"
#undef GLECMA_DELEGATE
};

uint32_t glecma_routine_by_name(const char * name) {
  for (uint32_t i = 1; i < GLECMA_ROUTINE_COUNT; i++) {
    if (strcmp(routine_names[i], name) == 0) {
      return i;
    }
  }
  return GLECMA_ROUTINE_NONE;
}

const char * glecma_routine_name(uint32_t routine) {
  return routine < GLECMA_ROUTINE_COUNT ? routine_names[routine] : NULL;
}

/* ---- Outcomes ------------------------------------------------------------------------------- */

static bool failure_ok(const GLECMA_Failure * failure) {
  return failure == NULL || failure->size >= GLECMA_FAILURE_HEADER_SIZE;
}

// Makes the handles of `h[0..n)` that are not valid, holding undefined; on a
// refusal the ones made are dropped again.
static GLECMA_Result prepare_handles(GLECMA_Agent * agent, GLECMA_Handle * const * h, uint32_t n,
    GLECMA_Failure * failure) {
  uint32_t made = 0;
  for (uint32_t i = 0; i < n; i++) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    if (glecma_handle_get(agent, *h[i], &v) == GLECMA_OK) {
      (void)glecma_handle_set(agent, *h[i], GLECMA_UNDEFINED);
      continue;
    }
    GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, h[i], failure);
    if (r != GLECMA_OK) {
      while (made-- > 0) {
        glecma_handle_drop_last(agent);
      }
      return r;
    }
    made++;
  }
  return GLECMA_OK;
}

GLECMA_Result glecma_outcome_prepare(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (agent == NULL || out == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or outcome");
  }
  out->completion = GLECMA_DONE;
  out->routine = GLECMA_ROUTINE_NONE;
  out->boolean = false;
  GLECMA_Handle * const h[3] = {&out->value, &out->receiver, &out->arguments};
  return prepare_handles(agent, h, 3, failure);
}

GLECMA_Result glecma_desc_prepare(GLECMA_Agent * agent, GLECMA_PropertyDescriptor * desc, GLECMA_Failure * failure) {
  if (agent == NULL || desc == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or descriptor");
  }
  desc->fields = 0;
  desc->writable = desc->enumerable = desc->configurable = false;
  GLECMA_Handle * const h[3] = {&desc->value, &desc->get, &desc->set};
  return prepare_handles(agent, h, 3, failure);
}

GLECMA_Result glecma_done_boolean(GLECMA_Outcome * out, bool answer, GLECMA_Failure * failure) {
  out->completion = GLECMA_DONE;
  out->routine = GLECMA_ROUTINE_NONE;
  out->boolean = answer;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_done_value(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Value value,
    GLECMA_Failure * failure) {
  if (glecma_handle_set(agent, out->value, value) != GLECMA_OK) {
    return glecma_object_invalid(failure, "An outcome that was not prepared");
  }
  out->completion = GLECMA_DONE;
  out->routine = GLECMA_ROUTINE_NONE;
  return glecma_object_ok(failure);
}

// A slot array of the words of `handles` (or `immediates` where a handle is
// none) written through the outcome's arguments handle. A GC point.
static GLECMA_Result argument_list(GLECMA_Agent * agent, GLECMA_Outcome * out, uint32_t n,
    const GLECMA_Handle * handles, const GLECMA_Value * immediates, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle list;
  r = glecma_slots_new(agent, n, &list, failure);
  if (r == GLECMA_OK) {
    for (uint32_t i = 0; i < n; i++) {
      GLECMA_Value v = GLECMA_UNDEFINED;
      if (handles != NULL && handles[i] != GLECMA_NO_HANDLE) {
        v = glecma_hv(agent, handles[i]);
      } else if (immediates != NULL) {
        v = immediates[i];
      }
      (void)glecma_slots_set(agent, list, i, v);
    }
    if (glecma_handle_set(agent, out->arguments, glecma_hv(agent, list)) != GLECMA_OK) {
      r = glecma_object_invalid(failure, "An outcome that was not prepared");
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_delegate_call(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Handle callee,
    GLECMA_Handle receiver, uint32_t n, const GLECMA_Handle * arguments, GLECMA_Failure * failure) {
  GLECMA_Result r = GLECMA_OK;
  if (n > 0) {
    r = argument_list(agent, out, n, arguments, NULL, failure);
  } else if (glecma_handle_set(agent, out->arguments, GLECMA_UNDEFINED) != GLECMA_OK) {
    r = glecma_object_invalid(failure, "An outcome that was not prepared");
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value rv = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, receiver, &rv);
  if (glecma_handle_set(agent, out->value, glecma_hv(agent, callee)) != GLECMA_OK ||
      glecma_handle_set(agent, out->receiver, rv) != GLECMA_OK) {
    return glecma_object_invalid(failure, "An outcome that was not prepared");
  }
  out->completion = GLECMA_DELEGATE;
  out->routine = GLECMA_ROUTINE_NONE;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_delegate_routine(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Routine routine,
    uint32_t n, const GLECMA_Handle * handles, const GLECMA_Value * immediates, GLECMA_Failure * failure) {
  if (routine == GLECMA_ROUTINE_NONE || routine >= GLECMA_ROUTINE_COUNT) {
    return glecma_object_invalid(failure, "A routine id outside the list");
  }
  GLECMA_Result r = argument_list(agent, out, n, handles, immediates, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  (void)glecma_handle_set(agent, out->value, GLECMA_UNDEFINED);
  (void)glecma_handle_set(agent, out->receiver, GLECMA_UNDEFINED);
  out->completion = GLECMA_DELEGATE;
  out->routine = (uint32_t)routine;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_threw(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Value value, GLECMA_Failure * failure) {
  (void)glecma_agent_set_root(agent, GLECMA_ROOT_PENDING_EXCEPTION, value);
  out->completion = GLECMA_THREW;
  out->routine = GLECMA_ROUTINE_NONE;
  return glecma_object_ok(failure);
}

/* Builds the error, gives it its code and puts it in the pending-exception slot. */
static GLECMA_Result throw_with_code(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_ErrorKind kind, uint32_t code,
    const char * message, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle error;
  r = glecma_error_new(agent, kind, message, &error, failure);
  if (r == GLECMA_OK) {
    r = glecma_error_set_code(agent, error, code);
  }
  if (r == GLECMA_OK) {
    r = glecma_threw(agent, out, glecma_hv(agent, error), failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_throw_error(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_ErrorKind kind,
    const char * message, GLECMA_Failure * failure) {
  return throw_with_code(agent, out, kind, GLECMA_ERROR_CODE_HOST_RAISED, message, failure);
}

GLECMA_Result glecma_throw_code(GLECMA_Agent * agent, GLECMA_Outcome * out, uint32_t code, const char * detail,
    GLECMA_Failure * failure) {
  GLECMA_ErrorKind kind;
  const char * format;
  if (!glecma_error_code_row(code, &kind, &format) || kind >= GLECMA_ERROR_KIND_COUNT) {
    return glecma_object_invalid(failure, "An error code with no row, or the host's");
  }
  char text[320];
  const char * percent = strstr(format, "%s");
  if (percent == NULL) {
    return throw_with_code(agent, out, kind, code, format, failure);
  }
  snprintf(text, sizeof(text), "%.*s%s%s", (int)(percent - format), format, detail != NULL ? detail : "the value",
      percent + 2);
  return throw_with_code(agent, out, kind, code, text, failure);
}

GLECMA_Result glecma_throw_type_error(GLECMA_Agent * agent, GLECMA_Outcome * out, const char * message,
    GLECMA_Failure * failure) {
  return glecma_throw_error(agent, out, GLECMA_ERROR_TYPE, message, failure);
}

/* ---- The table ------------------------------------------------------------------------------- */

GLECMA_Result glecma_methods_fill(GLECMA_ObjectMethods * table) {
  // A table of another size is refused rather than read or written past its
  // author's end (a later registry converts an older author's table).
  if (table == NULL || table->size != sizeof(GLECMA_ObjectMethods)) {
    return GLECMA_ERR_INVALID;
  }
  const GLECMA_ObjectMethods * ordinary = glecma_ordinary_methods();
#define FILL(entry)                                                                                                    \
  if (table->entry == NULL) {                                                                                          \
    table->entry = ordinary->entry;                                                                                    \
  }
  FILL(get_prototype_of)
  FILL(set_prototype_of)
  FILL(is_extensible)
  FILL(prevent_extensions)
  FILL(get_own_property)
  FILL(define_own_property)
  FILL(has_property)
  FILL(get)
  FILL(set)
  FILL(delete_property)
  FILL(own_property_keys)
#undef FILL
  return GLECMA_OK;
}

static bool table_complete(const GLECMA_ObjectMethods * m) {
  return m->size == sizeof(GLECMA_ObjectMethods) && m->get_prototype_of != NULL && m->set_prototype_of != NULL &&
         m->is_extensible != NULL && m->prevent_extensions != NULL && m->get_own_property != NULL &&
         m->define_own_property != NULL && m->has_property != NULL && m->get != NULL && m->set != NULL &&
         m->delete_property != NULL && m->own_property_keys != NULL;
}

GLECMA_Result glecma_object_type_register_methods(GLECMA_Agent * agent, const GLECMA_ObjectTypeIdentity * identity,
    const GLECMA_ObjectMethods * methods, uint32_t * out_type, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (methods == NULL || !table_complete(methods)) {
    return glecma_object_invalid(failure, "A method table with an essential entry unset (glecma_methods_fill)");
  }
  return glecma_object_type_register_entry(agent, identity, methods, NULL, out_type, failure);
}

static const GLECMA_ObjectMethods * table_of(const GLECMA_Agent * agent, GLECMA_Value object) {
  uint32_t type = glecma_shape_of_object(object)->type;
  return type == GLECMA_OBJECT_TYPE_ORDINARY ? glecma_ordinary_methods() : agent->types[type - 1u].methods;
}

bool glecma_is_callable(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_script_function(agent, v) ||
         (glecma_value_is_ordinary_object(agent, v) && table_of(agent, v)->call != NULL);
}

bool glecma_is_constructor(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_ordinary_object(agent, v) && table_of(agent, v)->construct != NULL;
}

/* ---- Dispatch ---------------------------------------------------------------------------------- */

// Whether a dispatcher may answer by the fast path: the object's own entry is
// the Ordinary one, whose checks dispatch_begin has made and whose outcome it
// has prepared. A thread that does not own the agent is left to the entry,
// which refuses it.
#define FAST_ENTRY(agent, table, entry) \
  ((table)->entry == glecma_ordinary_##entry && glecma_owner_ok(agent))

// The checks every dispatcher makes, then the outcome prepared; `*out_table`
// is the object's table.
static GLECMA_Result dispatch_begin(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, bool keyed,
    GLECMA_Outcome * out, const GLECMA_ObjectMethods ** out_table, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or outcome");
  }
  GLECMA_Value o = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, object, &o) != GLECMA_OK || !glecma_value_is_ordinary_object(agent, o)) {
    return glecma_object_invalid(failure, "The handle does not hold an object of this engine");
  }
  if (keyed) {
    GLECMA_Value k = GLECMA_UNDEFINED;
    if (glecma_handle_get(agent, key, &k) != GLECMA_OK || !glecma_object_is_key(agent, k)) {
      return glecma_object_invalid(failure, "The handle does not hold a property key");
    }
  }
  *out_table = table_of(agent, o);
  return glecma_outcome_prepare(agent, out, failure);
}

GLECMA_Result glecma_obj_get_prototype_of(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, GLECMA_NO_HANDLE, false, out, &m, failure);
  return r == GLECMA_OK ? m->get_prototype_of(agent, object, out, failure) : r;
}

GLECMA_Result glecma_obj_set_prototype_of(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle proto,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, GLECMA_NO_HANDLE, false, out, &m, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value p = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, proto, &p) != GLECMA_OK || (p != GLECMA_NULL && !glecma_value_is_ordinary_object(agent, p))) {
    return glecma_object_invalid(failure, "The prototype is neither an object nor null");
  }
  return m->set_prototype_of(agent, object, proto, out, failure);
}

GLECMA_Result glecma_obj_is_extensible(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, GLECMA_NO_HANDLE, false, out, &m, failure);
  return r == GLECMA_OK ? m->is_extensible(agent, object, out, failure) : r;
}

GLECMA_Result glecma_obj_prevent_extensions(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, GLECMA_NO_HANDLE, false, out, &m, failure);
  return r == GLECMA_OK ? m->prevent_extensions(agent, object, out, failure) : r;
}

GLECMA_Result glecma_obj_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, key, true, out, &m, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (out_desc == NULL) {
    return glecma_object_invalid(failure, "A NULL descriptor output");
  }
  r = glecma_desc_prepare(agent, out_desc, failure);
  return r == GLECMA_OK ? m->get_own_property(agent, object, key, out_desc, out, failure) : r;
}

GLECMA_Result glecma_obj_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, key, true, out, &m, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (desc == NULL || (glecma_desc_is_accessor(desc) && glecma_desc_is_data(desc))) {
    return glecma_object_invalid(failure, "A NULL descriptor, or one with both data and accessor fields");
  }
  return m->define_own_property(agent, object, key, desc, out, failure);
}

GLECMA_Result glecma_obj_has_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, key, true, out, &m, failure);
  bool has = false;
  if (r == GLECMA_OK && FAST_ENTRY(agent, m, has_property) &&
      glecma_object_fast_has(agent, glecma_hv(agent, object), glecma_hv(agent, key), &has)) {
    return glecma_done_boolean(out, has, failure);
  }
  return r == GLECMA_OK ? m->has_property(agent, object, key, out, failure) : r;
}

GLECMA_Result glecma_obj_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle receiver,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, key, true, out, &m, failure);
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (r == GLECMA_OK && glecma_handle_get(agent, receiver, &v) != GLECMA_OK) {
    r = glecma_object_invalid(failure, "A receiver handle that is not valid");
  }
  if (r == GLECMA_OK && FAST_ENTRY(agent, m, get) &&
      glecma_object_fast_get(agent, glecma_hv(agent, object), glecma_hv(agent, key), &v)) {
    return glecma_done_value(agent, out, v, failure);
  }
  return r == GLECMA_OK ? m->get(agent, object, key, receiver, out, failure) : r;
}

GLECMA_Result glecma_obj_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle value,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, key, true, out, &m, failure);
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (r == GLECMA_OK &&
      (glecma_handle_get(agent, value, &v) != GLECMA_OK || glecma_handle_get(agent, receiver, &v) != GLECMA_OK)) {
    r = glecma_object_invalid(failure, "A value or receiver handle that is not valid");
  }
  if (r == GLECMA_OK && FAST_ENTRY(agent, m, set) &&
      glecma_object_fast_set(agent, glecma_hv(agent, object), glecma_hv(agent, key), glecma_hv(agent, value),
          glecma_hv(agent, receiver))) {
    return glecma_done_boolean(out, true, failure);
  }
  return r == GLECMA_OK ? m->set(agent, object, key, value, receiver, out, failure) : r;
}

GLECMA_Result glecma_obj_delete(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, key, true, out, &m, failure);
  return r == GLECMA_OK ? m->delete_property(agent, object, key, out, failure) : r;
}

GLECMA_Result glecma_obj_own_property_keys(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  const GLECMA_ObjectMethods * m = NULL;
  GLECMA_Result r = dispatch_begin(agent, object, GLECMA_NO_HANDLE, false, out, &m, failure);
  return r == GLECMA_OK ? m->own_property_keys(agent, object, out, failure) : r;
}

static GLECMA_Value word_or_undefined(const GLECMA_Agent * agent, GLECMA_Handle h);

bool glecma_value_lists_own_keys(const GLECMA_Agent * agent, GLECMA_Value object) {
  const GLECMA_OwnPropertyKeysFn keys = glecma_methods_of(agent, object)->own_property_keys;
  return keys == glecma_ordinary_own_property_keys || keys == glecma_indexed_own_property_keys;
}

// The indices an object has beside its storage: a String object's units, a typed array's elements.
static uint64_t indices_of(const GLECMA_Agent * agent, GLECMA_Value object) {
  if (glecma_value_is_typed_array(agent, object)) {
    return glecma_witness_of_view(agent, object, GLECMA_LENGTH_SEQ_CST).length;
  }
  return glecma_value_is_string_object(agent, object) ? glecma_string_object_length(agent, object) : 0u;
}

bool glecma_value_has_many_keys(const GLECMA_Agent * agent, GLECMA_Value object) {
  return glecma_value_lists_own_keys(agent, object) &&
      indices_of(agent, object) + glecma_object_own_key_count(object) > GLECMA_WORK_CHUNK;
}

GLECMA_Result glecma_value_own_keys_polled(GLECMA_Agent * agent, GLECMA_Handle object, bool * out_listed,
    GLECMA_Handle * out_keys, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  const GLECMA_Value o = word_or_undefined(agent, object);
  const uint64_t indices = indices_of(agent, o);
  *out_listed = indices < UINT32_MAX - (uint64_t)glecma_object_own_key_count(o);
  return *out_listed ? glecma_object_own_keys_after_polled(agent, object, (uint32_t)indices, out_keys, poll, failure) : GLECMA_OK;
}

GLECMA_Result glecma_indexed_own_property_keys(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Handle keys = GLECMA_NO_HANDLE;
  bool listed;
  GLECMA_Result r = glecma_value_own_keys_polled(agent, object, &listed, &keys, NULL, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!listed) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_INVALID_ARRAY_LENGTH, NULL, failure);
  }
  r = glecma_done_value(agent, out, word_or_undefined(agent, keys), failure);
  glecma_handle_drop_last(agent);
  return r;
}

/* ---- Descriptors (clause 6.2.6) ------------------------------------------------------------------- */

bool glecma_desc_is_accessor(const GLECMA_PropertyDescriptor * desc) {
  return desc != NULL && (desc->fields & (GLECMA_DESC_GET | GLECMA_DESC_SET)) != 0;
}

bool glecma_desc_is_data(const GLECMA_PropertyDescriptor * desc) {
  return desc != NULL && (desc->fields & (GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE)) != 0;
}

bool glecma_desc_is_generic(const GLECMA_PropertyDescriptor * desc) {
  return desc != NULL && !glecma_desc_is_accessor(desc) && !glecma_desc_is_data(desc);
}

static GLECMA_Value word_or_undefined(const GLECMA_Agent * agent, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (h != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, h, &v);
  }
  return v;
}

// Defines one data property of a fresh ordinary object made in C: writable,
// enumerable and configurable (CreateDataPropertyOrThrow on an extensible
// ordinary object, which cannot fail but for a refusal).
static GLECMA_Result put_field(GLECMA_Agent * agent, GLECMA_Handle object, const char * name, GLECMA_Value v,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle key, value;
  r = glecma_handle_new(agent, v, &value, failure);
  if (r == GLECMA_OK) {
    r = glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &key, failure);
  }
  if (r == GLECMA_OK) {
    GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                       GLECMA_DESC_CONFIGURABLE,
        true, true, true, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    bool ok = false;
    r = glecma_object_define_own_property(agent, object, key, &d, &ok, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_from_property_descriptor(GLECMA_Agent * agent, const GLECMA_PropertyDescriptor * desc,
    GLECMA_Handle proto, GLECMA_Handle * out_object, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_object == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  if (desc == NULL) {
    // Step 1: undefined for an undefined descriptor.
    return glecma_handle_new(agent, GLECMA_UNDEFINED, out_object, failure);
  }
  GLECMA_Handle object;
  GLECMA_Result r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, &object, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  // Steps 4 to 9, in the clause's order.
  if (r == GLECMA_OK && (desc->fields & GLECMA_DESC_VALUE)) {
    r = put_field(agent, object, "value", word_or_undefined(agent, desc->value), failure);
  }
  if (r == GLECMA_OK && (desc->fields & GLECMA_DESC_WRITABLE)) {
    r = put_field(agent, object, "writable", desc->writable ? GLECMA_TRUE : GLECMA_FALSE, failure);
  }
  if (r == GLECMA_OK && (desc->fields & GLECMA_DESC_GET)) {
    r = put_field(agent, object, "get", word_or_undefined(agent, desc->get), failure);
  }
  if (r == GLECMA_OK && (desc->fields & GLECMA_DESC_SET)) {
    r = put_field(agent, object, "set", word_or_undefined(agent, desc->set), failure);
  }
  if (r == GLECMA_OK && (desc->fields & GLECMA_DESC_ENUMERABLE)) {
    r = put_field(agent, object, "enumerable", desc->enumerable ? GLECMA_TRUE : GLECMA_FALSE, failure);
  }
  if (r == GLECMA_OK && (desc->fields & GLECMA_DESC_CONFIGURABLE)) {
    r = put_field(agent, object, "configurable", desc->configurable ? GLECMA_TRUE : GLECMA_FALSE, failure);
  }
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  *out_object = object;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_to_property_descriptor_fields(GLECMA_Agent * agent, const GLECMA_PropertyDescriptor * desc,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || desc == NULL || out == NULL) {
    return glecma_object_invalid(failure, "A NULL agent, descriptor or outcome");
  }
  GLECMA_Result r = glecma_outcome_prepare(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  // Steps 13 and 14: a getter or setter neither callable nor undefined.
  GLECMA_Value g = word_or_undefined(agent, desc->get);
  if ((desc->fields & GLECMA_DESC_GET) && g != GLECMA_UNDEFINED && !glecma_is_callable(agent, g)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_GETTER_NOT_FUNCTION, NULL, failure);
  }
  GLECMA_Value s = word_or_undefined(agent, desc->set);
  if ((desc->fields & GLECMA_DESC_SET) && s != GLECMA_UNDEFINED && !glecma_is_callable(agent, s)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_SETTER_NOT_FUNCTION, NULL, failure);
  }
  // Step 15: accessor fields with data fields.
  if (glecma_desc_is_accessor(desc) && glecma_desc_is_data(desc)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_DESCRIPTOR_MIXED, NULL, failure);
  }
  return glecma_done_boolean(out, true, failure);
}

void glecma_complete_property_descriptor(GLECMA_PropertyDescriptor * desc) {
  if (desc == NULL) {
    return;
  }
  // Steps 2 and 3: a generic or data descriptor gets the data defaults; an
  // accessor descriptor the accessor defaults. Step 4: the booleans.
  if (glecma_desc_is_generic(desc) || glecma_desc_is_data(desc)) {
    if ((desc->fields & GLECMA_DESC_VALUE) == 0) {
      desc->fields |= GLECMA_DESC_VALUE;
      desc->value = GLECMA_NO_HANDLE;
    }
    if ((desc->fields & GLECMA_DESC_WRITABLE) == 0) {
      desc->fields |= GLECMA_DESC_WRITABLE;
      desc->writable = false;
    }
  } else {
    if ((desc->fields & GLECMA_DESC_GET) == 0) {
      desc->fields |= GLECMA_DESC_GET;
      desc->get = GLECMA_NO_HANDLE;
    }
    if ((desc->fields & GLECMA_DESC_SET) == 0) {
      desc->fields |= GLECMA_DESC_SET;
      desc->set = GLECMA_NO_HANDLE;
    }
  }
  if ((desc->fields & GLECMA_DESC_ENUMERABLE) == 0) {
    desc->fields |= GLECMA_DESC_ENUMERABLE;
    desc->enumerable = false;
  }
  if ((desc->fields & GLECMA_DESC_CONFIGURABLE) == 0) {
    desc->fields |= GLECMA_DESC_CONFIGURABLE;
    desc->configurable = false;
  }
}

/* ---- Operations on objects (clause 7.3) ------------------------------------------------------------- */

static GLECMA_Outcome sub_outcome(void) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  return o;
}

// An operation's sub-step that did not complete in C becomes the operation's
// THREW, or its routine; `routine` NONE passes the delegate up unchanged (a
// tail position).
static GLECMA_Result pass_up(GLECMA_Agent * agent, const GLECMA_Outcome * sub, GLECMA_Outcome * out,
    GLECMA_Routine routine, uint32_t n, const GLECMA_Handle * handles, const GLECMA_Value * immediates,
    GLECMA_Failure * failure) {
  if (sub->completion == GLECMA_THREW) {
    out->completion = GLECMA_THREW;
    out->routine = GLECMA_ROUTINE_NONE;
    return glecma_object_ok(failure);
  }
  return glecma_delegate_routine(agent, out, routine, n, handles, immediates, failure);
}

static GLECMA_Result op_begin(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (!failure_ok(failure)) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or outcome");
  }
  return glecma_outcome_prepare(agent, out, failure);
}

GLECMA_Result glecma_op_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  return glecma_obj_get(agent, object, key, object, out, failure); // O.[[Get]](P, O)
}

GLECMA_Result glecma_op_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle value,
    bool throw_on_false, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = op_begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!throw_on_false) {
    return glecma_obj_set(agent, object, key, value, object, out, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Outcome sub = sub_outcome();
  r = glecma_obj_set(agent, object, key, value, object, &sub, failure);
  if (r == GLECMA_OK) {
    if (sub.completion == GLECMA_DONE) {
      r = sub.boolean ? glecma_done_boolean(out, true, failure)
                      : glecma_throw_code(agent, out, GLECMA_ERROR_CODE_CANNOT_ASSIGN_READ_ONLY, NULL, failure);
    } else {
      GLECMA_Handle args[3] = {object, key, value};
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_SET_OR_THROW, 3, args, NULL, failure);
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

static GLECMA_PropertyDescriptor full_data(GLECMA_Handle value) {
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      true, true, true, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  return d;
}

GLECMA_Result glecma_op_create_data_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_PropertyDescriptor d = full_data(value);
  return glecma_obj_define_own_property(agent, object, key, &d, out, failure);
}

// A define that must succeed: false is a TypeError, a delegate the routine.
static GLECMA_Result define_or_throw(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Routine routine, GLECMA_Handle third, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = op_begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Outcome sub = sub_outcome();
  r = glecma_obj_define_own_property(agent, object, key, desc, &sub, failure);
  if (r == GLECMA_OK) {
    if (sub.completion == GLECMA_DONE) {
      r = sub.boolean ? glecma_done_boolean(out, true, failure)
                      : glecma_throw_code(agent, out, GLECMA_ERROR_CODE_CANNOT_REDEFINE_PROPERTY, NULL, failure);
    } else {
      GLECMA_Handle arg = third;
      if (sub.completion == GLECMA_DELEGATE && arg == GLECMA_NO_HANDLE) {
        r = glecma_from_property_descriptor(agent, desc, GLECMA_NO_HANDLE, &arg, failure);
      }
      if (r == GLECMA_OK) {
        GLECMA_Handle args[3] = {object, key, arg};
        r = pass_up(agent, &sub, out, routine, 3, args, NULL, failure);
      }
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_op_create_data_property_or_throw(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_PropertyDescriptor d = full_data(value);
  return define_or_throw(agent, object, key, &d, GLECMA_ROUTINE_CREATE_DATA_PROPERTY_OR_THROW, value, out, failure);
}

GLECMA_Result glecma_op_define_property_or_throw(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return define_or_throw(agent, object, key, desc, GLECMA_ROUTINE_DEFINE_PROPERTY_OR_THROW, GLECMA_NO_HANDLE, out,
      failure);
}

GLECMA_Result glecma_op_delete_property_or_throw(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = op_begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Outcome sub = sub_outcome();
  r = glecma_obj_delete(agent, object, key, &sub, failure);
  if (r == GLECMA_OK) {
    if (sub.completion == GLECMA_DONE) {
      r = sub.boolean ? glecma_done_boolean(out, true, failure)
                      : glecma_throw_code(agent, out, GLECMA_ERROR_CODE_CANNOT_DELETE_PROPERTY, NULL, failure);
    } else {
      GLECMA_Handle args[2] = {object, key};
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_DELETE_PROPERTY_OR_THROW, 2, args, NULL, failure);
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_op_has_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return glecma_obj_has_property(agent, object, key, out, failure);
}

GLECMA_Result glecma_op_has_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = op_begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Outcome sub = sub_outcome();
  GLECMA_PropertyDescriptor d = {0, false, false, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  r = glecma_obj_get_own_property(agent, object, key, &d, &sub, failure);
  if (r == GLECMA_OK) {
    if (sub.completion == GLECMA_DONE) {
      r = glecma_done_boolean(out, sub.boolean, failure);
    } else {
      GLECMA_Handle args[2] = {object, key};
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_HAS_OWN_PROPERTY, 2, args, NULL, failure);
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

static bool level_ok(GLECMA_IntegrityLevel level) {
  return level == GLECMA_INTEGRITY_SEALED || level == GLECMA_INTEGRITY_FROZEN;
}

// Whether every method SetIntegrityLevel or TestIntegrityLevel reaches is the
// Ordinary one, and the object is watched nowhere: then the storage answers,
// with nothing observable. A watched object takes the clauses' steps, whose
// [[GetOwnProperty]] and [[DefineOwnProperty]] of each key reach its watches
// as they would from anywhere else.
static bool integrity_ordinary(const GLECMA_Agent * agent, GLECMA_Value o) {
  const GLECMA_ObjectMethods * m = table_of(agent, o);
  const GLECMA_ObjectMethods * d = glecma_ordinary_methods();
  return m->prevent_extensions == d->prevent_extensions && m->is_extensible == d->is_extensible &&
         m->own_property_keys == d->own_property_keys && m->get_own_property == d->get_own_property &&
         m->define_own_property == d->define_own_property && glecma_object_value_watch_bits(o) == 0;
}

static GLECMA_Result integrity_begin(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_IntegrityLevel level,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = op_begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!level_ok(level) || !glecma_value_is_ordinary_object(agent, word_or_undefined(agent, object))) {
    return glecma_object_invalid(failure, "A level that is not sealed or frozen, or not an object of this engine");
  }
  return GLECMA_OK;
}

GLECMA_Result glecma_op_set_integrity_level(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_IntegrityLevel level,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = integrity_begin(agent, object, level, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (integrity_ordinary(agent, glecma_hv(agent, object))) {
    r = glecma_object_set_integrity(agent, object, level, failure);
    return r == GLECMA_OK ? glecma_done_boolean(out, true, failure) : r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value lv = glecma_number_from_int32((int32_t)level);
  GLECMA_Handle hs[2] = {object, GLECMA_NO_HANDLE};
  GLECMA_Value is[2] = {GLECMA_UNDEFINED, lv};
  GLECMA_Outcome sub = sub_outcome();
  r = glecma_obj_prevent_extensions(agent, object, &sub, failure); // step 1
  if (r == GLECMA_OK && sub.completion != GLECMA_DONE) {
    r = pass_up(agent, &sub, out, GLECMA_ROUTINE_SET_INTEGRITY_LEVEL, 2, hs, is, failure);
  } else if (r == GLECMA_OK && !sub.boolean) {
    r = glecma_done_boolean(out, false, failure); // step 2
  } else if (r == GLECMA_OK) {
    sub = sub_outcome();
    r = glecma_obj_own_property_keys(agent, object, &sub, failure); // step 3
    if (r == GLECMA_OK && sub.completion != GLECMA_DONE) {
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_SET_INTEGRITY_LEVEL_KEYS, 2, hs, is, failure);
    } else if (r == GLECMA_OK) {
      r = glecma_op_set_integrity_level_from(agent, object, level, sub.value, 0, GLECMA_INTEGRITY_STEP_READ, out,
          failure);
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_op_set_integrity_level_from(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_IntegrityLevel level, GLECMA_Handle keys, uint32_t index, uint32_t step, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = integrity_begin(agent, object, level, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  uint32_t n = 0;
  if (glecma_slots_length(agent, keys, &n) != GLECMA_OK || step > GLECMA_INTEGRITY_STEP_ACCESSOR) {
    return glecma_object_invalid(failure, "The keys are not a slot array, or the step is not one");
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle key;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &key, failure);
  GLECMA_Value lv = glecma_number_from_int32((int32_t)level);
  bool finished = true;
  for (uint32_t i = index; r == GLECMA_OK && finished && i < n; i++, step = GLECMA_INTEGRITY_STEP_READ) {
    // A scope for each key: an object may have more keys than one scope holds handles. What a step passes up is
    // held by the outcome, not by a handle.
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    do {
      GLECMA_Value k = GLECMA_UNDEFINED;
      (void)glecma_slots_get(agent, keys, i, &k);
      (void)glecma_handle_set(agent, key, k);
      GLECMA_Handle hs[5] = {object, GLECMA_NO_HANDLE, keys, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
      GLECMA_Value is[5] = {GLECMA_UNDEFINED, lv, GLECMA_UNDEFINED, glecma_number_from_int32((int32_t)i),
          GLECMA_UNDEFINED};
      GLECMA_PropertyDescriptor d = {GLECMA_DESC_CONFIGURABLE, false, false, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE,
          GLECMA_NO_HANDLE};
      if (level == GLECMA_INTEGRITY_FROZEN) {
        if (step == GLECMA_INTEGRITY_STEP_READ) {
          // Step 5.b.i: currentDesc.
          GLECMA_Outcome sub = sub_outcome();
          GLECMA_PropertyDescriptor current = {0, false, false, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE,
              GLECMA_NO_HANDLE};
          r = glecma_obj_get_own_property(agent, object, key, &current, &sub, failure);
          if (r == GLECMA_OK && sub.completion != GLECMA_DONE) {
            is[4] = glecma_number_from_int32((int32_t)GLECMA_INTEGRITY_STEP_READ);
            r = pass_up(agent, &sub, out, GLECMA_ROUTINE_SET_INTEGRITY_LEVEL_AT, 5, hs, is, failure);
            finished = false;
            break;
          }
          if (r != GLECMA_OK || !sub.boolean) {
            continue;
          }
          step = glecma_desc_is_accessor(&current) ? GLECMA_INTEGRITY_STEP_ACCESSOR : GLECMA_INTEGRITY_STEP_DATA;
        }
        if (step == GLECMA_INTEGRITY_STEP_DATA) {
          d.fields |= GLECMA_DESC_WRITABLE;
        }
      }
      // Steps 4.a and 5.b.ii.3: DefinePropertyOrThrow.
      GLECMA_Outcome sub = sub_outcome();
      r = glecma_obj_define_own_property(agent, object, key, &d, &sub, failure);
      if (r != GLECMA_OK) {
        break;
      }
      if (sub.completion == GLECMA_DONE && !sub.boolean) {
        r = glecma_throw_code(agent, out, GLECMA_ERROR_CODE_CANNOT_REDEFINE_PROPERTY, NULL, failure);
        finished = false;
        break;
      }
      if (sub.completion != GLECMA_DONE) {
        is[4] = glecma_number_from_int32(
            (int32_t)(level == GLECMA_INTEGRITY_FROZEN ? step : GLECMA_INTEGRITY_STEP_READ));
        r = pass_up(agent, &sub, out, GLECMA_ROUTINE_SET_INTEGRITY_LEVEL_AT, 5, hs, is, failure);
        finished = false;
        break;
      }
    } while (0);
    (void)glecma_scope_close(agent);
  }
  if (r == GLECMA_OK && finished) {
    r = glecma_done_boolean(out, true, failure); // step 6
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_op_test_integrity_level(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_IntegrityLevel level,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = integrity_begin(agent, object, level, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (integrity_ordinary(agent, glecma_hv(agent, object))) {
    bool answer = false;
    r = glecma_object_test_integrity(agent, object, level, &answer, failure);
    return r == GLECMA_OK ? glecma_done_boolean(out, answer, failure) : r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value lv = glecma_number_from_int32((int32_t)level);
  GLECMA_Handle hs[2] = {object, GLECMA_NO_HANDLE};
  GLECMA_Value is[2] = {GLECMA_UNDEFINED, lv};
  GLECMA_Outcome sub = sub_outcome();
  r = glecma_obj_is_extensible(agent, object, &sub, failure); // step 1
  if (r == GLECMA_OK && sub.completion != GLECMA_DONE) {
    r = pass_up(agent, &sub, out, GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL, 2, hs, is, failure);
  } else if (r == GLECMA_OK && sub.boolean) {
    r = glecma_done_boolean(out, false, failure); // step 2
  } else if (r == GLECMA_OK) {
    sub = sub_outcome();
    r = glecma_obj_own_property_keys(agent, object, &sub, failure); // step 3
    if (r == GLECMA_OK && sub.completion != GLECMA_DONE) {
      r = pass_up(agent, &sub, out, GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL_KEYS, 2, hs, is, failure);
    } else if (r == GLECMA_OK) {
      r = glecma_op_test_integrity_level_from(agent, object, level, sub.value, 0, out, failure);
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_op_test_integrity_level_from(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_IntegrityLevel level, GLECMA_Handle keys, uint32_t index, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = integrity_begin(agent, object, level, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  uint32_t n = 0;
  if (glecma_slots_length(agent, keys, &n) != GLECMA_OK) {
    return glecma_object_invalid(failure, "The keys are not a slot array");
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle key;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &key, failure);
  bool answer = true, finished = true;
  for (uint32_t i = index; r == GLECMA_OK && finished && answer && i < n; i++) {
    // A scope for each key: an object may have more keys than one scope holds handles. What a step passes up is
    // held by the outcome, not by a handle.
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    do {
      GLECMA_Value k = GLECMA_UNDEFINED;
      (void)glecma_slots_get(agent, keys, i, &k);
      (void)glecma_handle_set(agent, key, k);
      GLECMA_Outcome sub = sub_outcome();
      GLECMA_PropertyDescriptor current = {0, false, false, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
      r = glecma_obj_get_own_property(agent, object, key, &current, &sub, failure); // step 4.a
      if (r != GLECMA_OK) {
        break;
      }
      if (sub.completion != GLECMA_DONE) {
        GLECMA_Handle hs[4] = {object, GLECMA_NO_HANDLE, keys, GLECMA_NO_HANDLE};
        GLECMA_Value is[4] = {GLECMA_UNDEFINED, glecma_number_from_int32((int32_t)level),
            GLECMA_UNDEFINED, glecma_number_from_int32((int32_t)i)};
        r = pass_up(agent, &sub, out, GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL_AT, 4, hs, is, failure);
        finished = false;
        break;
      }
      if (sub.boolean && (current.configurable || (level == GLECMA_INTEGRITY_FROZEN &&
                                                    glecma_desc_is_data(&current) && current.writable))) {
        answer = false; // steps 4.b.i and 4.b.ii
        break;
      }
    } while (0);
    (void)glecma_scope_close(agent);
  }
  if (r == GLECMA_OK && finished) {
    r = glecma_done_boolean(out, answer, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}
