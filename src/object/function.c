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
#include "builtins/builtins.h"
#include "object/array.h"
#include "call/call.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/error_stack.h"
#include "object/function.h"

#include "unit/records.h"
#include "object/islots.h"
#include "object/proxy.h"
#include "realm/realm.h"
#include "object/object_internal.h"
#include "object/namespace.h"
#include "object/buffer_object.h"
#include "object/view_object.h"
#include "object/string_object.h"
#include "string/str.h"

#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/image.h>
#include <ghoti.io/runtime-heap/store.h>

#include <stdint.h>
#include <string.h>

/* ---- Layouts ------------------------------------------------------------------------------- */

/** @brief A native function's tail: its cell (traced) and its entry (a
 *  pointer to static data, not a value). */
typedef struct {
  GLECMA_Value cell;
  const GLECMA_Native * entry;
  GLECMA_Value realm; ///< [[Realm]]: the realm that was current when the function was made; undefined for none.
} NativeTail;

/** @brief An error's tail: its kind, an int32 Number word, and the stable code the engine gave it (0 for none). */
typedef struct {
  GLECMA_Value kind;
  GLECMA_Value trace; ///< The structured stack trace (object/error_stack.h); undefined for none.
  uint32_t code;
  uint32_t reserved;
} ErrorTail;

// An error's tail is an int32 Number word, and its type is an ordinal the
// shape names: an image needs nothing named.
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

// A native function's entry is the address of a table in the host's image, which
// an image holds in no form: the copy has it cleared and the registered id of
// the entry written beside it (see "Registered natives" in design.md). An entry
// with no id refuses the image, naming this type.
static GRHEAP_Result native_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  const GLECMA_Agent * agent = glecma_agent_of(context);
  if (agent == NULL) {
    return GRHEAP_ERR_INVALID;
  }
  NativeTail * t = glecma_object_tail(payload);
  uint32_t id = glecma_native_id_of(agent, t->entry);
  if (id == 0) {
    return GRHEAP_ERR_INVALID;
  }
  t->entry = NULL;
  return grheap_image_writer_u32(writer, id);
}

static GRHEAP_Result native_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)user;
  const GLECMA_Agent * agent = glecma_agent_of(context);
  uint32_t id = 0;
  if (agent == NULL || grheap_image_reader_u32(reader, &id) != GRHEAP_OK) {
    return GRHEAP_ERR_INVALID;
  }
  const GLECMA_Native * entry = glecma_native_by_id(agent, id);
  if (entry == NULL) {
    return GRHEAP_ERR_INVALID;
  }
  ((NativeTail *)glecma_object_tail(payload))->entry = entry;
  return GRHEAP_OK;
}

static void native_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Object * o = payload;
  glecma_object_trace_common(tracer, o);
  NativeTail * t = glecma_object_tail(o);
  grheap_trace_word(tracer, &t->cell);
  grheap_trace_word(tracer, &t->realm);
}

static void error_trace(GRHEAP_Tracer * tracer, void * payload) {
  glecma_object_trace_common(tracer, payload); // the kind is a Number
  ErrorTail * t = glecma_object_tail(payload);
  grheap_trace_word(tracer, &t->trace);
}

static const GRHEAP_Type native_function_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript native function",
    GLECMA_OBJECT_HEADER + sizeof(NativeTail), native_trace, NULL, NULL, native_snapshot, native_restore,
    &glecma_value_codec);

/** @brief A script function's tail. */
typedef struct {
  GLECMA_Value evaluation;
  GLECMA_Value environment; ///< The environment the closure was made in (undefined for none).
  GLECMA_Value this_value;  ///< An arrow function's `this`.
  GLECMA_Value new_target;  ///< An arrow function's new.target.
  GLECMA_Value origin;      ///< The unit record of the code that made the closure; undefined for none.
  GLECMA_Value home;        ///< [[HomeObject]] (clause 10.2): the object a method or constructor was defined on; undefined for none.
  GLECMA_Value outer;       ///< An arrow function's enclosing function that is not an arrow (its [[HomeObject]] and constructor are the arrow's); undefined for none.
  uint32_t ordinal;
  uint32_t index;           ///< The constant of that unit the closure was made from.
} ScriptTail;

static void script_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Object * o = payload;
  glecma_object_trace_common(tracer, o);
  ScriptTail * t = glecma_object_tail(o);
  grheap_trace_word(tracer, &t->evaluation);
  grheap_trace_word(tracer, &t->environment);
  grheap_trace_word(tracer, &t->this_value);
  grheap_trace_word(tracer, &t->new_target);
  grheap_trace_word(tracer, &t->origin);
  grheap_trace_word(tracer, &t->home);
  grheap_trace_word(tracer, &t->outer);
}

static const GRHEAP_Type script_function_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript script function",
    GLECMA_OBJECT_HEADER + sizeof(ScriptTail), script_trace, NULL, NULL, no_snapshot, no_restore,
    &glecma_value_codec);

static const GRHEAP_Type error_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript error",
    GLECMA_OBJECT_HEADER + sizeof(ErrorTail), error_trace, NULL, NULL, no_snapshot, no_restore,
    &glecma_value_codec);

const GRHEAP_Type * glecma_native_function_heap_type(void) {
  return &native_function_type;
}

const GRHEAP_Type * glecma_script_function_heap_type(void) {
  return &script_function_type;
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

// A built-in constructor: a native function that also has [[Construct]] (clause 10.3.1 and 10.3.2), which is the
// built-ins' own (src/builtins/builtins.c).
static const GLECMA_ObjectMethods native_constructor_methods = {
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
    glecma_builtin_construct,
};

static const GLECMA_ObjectTypeIdentity native_constructor_identity = {0, 0, "lang-ecmascript native constructor", 1};

static const GLECMA_ObjectTypeIdentity native_identity = {0, 0, "lang-ecmascript native function", 1};
static const GLECMA_ObjectTypeIdentity script_identity = {0, 0, "lang-ecmascript script function", 1};
static const GLECMA_ObjectTypeIdentity error_identity = {0, 0, "lang-ecmascript error", 1};

static GLECMA_Result type_of(GLECMA_Agent * agent, uint32_t * slot, const GLECMA_ObjectTypeIdentity * identity,
    const GLECMA_ObjectMethods * methods, GLECMA_Failure * failure) {
  if (*slot != 0) {
    return GLECMA_OK;
  }
  return glecma_object_type_register_entry(agent, identity, methods, NULL, slot, failure);
}

// The engine's own object types are registered when an agent attaches, native
// function first, error second and script function third, so that a host's types take the ordinals
// after them and a heap image's destination, which registers the same types in
// the same order, finds every shape's type at the ordinal the image recorded.
GLECMA_Result glecma_function_types_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  GLECMA_Result r = type_of(agent, &agent->native_function_type, &native_identity, &native_methods, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = type_of(agent, &agent->error_type, &error_identity, glecma_ordinary_methods(), failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = type_of(agent, &agent->script_function_type, &script_identity, glecma_ordinary_methods(), failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_arguments_type_register(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = type_of(agent, &agent->native_constructor_type, &native_constructor_identity, &native_constructor_methods,
      failure);
  r = r == GLECMA_OK ? glecma_array_type_register(agent, failure) : r;
  r = r == GLECMA_OK ? glecma_string_object_type_register(agent, failure) : r;
  r = r == GLECMA_OK ? glecma_buffer_type_register(agent, failure) : r;
  r = r == GLECMA_OK ? glecma_view_types_register(agent, failure) : r;
  r = r == GLECMA_OK ? glecma_namespace_type_register(agent, failure) : r;
  return r == GLECMA_OK ? glecma_proxy_types_register(agent, failure) : r;
}

/* ---- Native functions ------------------------------------------------------------------------- */

static NativeTail * native_tail(GLECMA_Value function) {
  return glecma_object_tail(glecma_cell_of(function));
}

bool glecma_value_is_native_function(const GLECMA_Agent * agent, GLECMA_Value v) {
  return agent != NULL && glecma_value_is_object(v) &&
         glecma_type_of(agent, glecma_value_cell(v)) == &native_function_type;
}

bool glecma_value_is_script_function(const GLECMA_Agent * agent, GLECMA_Value v) {
  return agent != NULL && glecma_value_is_object(v) &&
         glecma_type_of(agent, glecma_value_cell(v)) == &script_function_type;
}

GLECMA_Value glecma_function_realm_word(const GLECMA_Agent * agent, GLECMA_Value function) {
  if (glecma_value_is_native_function(agent, function)) {
    return native_tail(function)->realm;
  }
  if (glecma_value_is_script_function(agent, function)) {
    const ScriptTail * t = glecma_object_tail(glecma_cell_of(function));
    return glecma_evaluation_realm_word(agent, t->evaluation);
  }
  return GLECMA_UNDEFINED;
}

void glecma_native_function_set_realm(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle realm) {
  const GLECMA_Value fv = glecma_hv(agent, function);
  if (glecma_value_is_native_function(agent, fv)) {
    glecma_store(agent, glecma_cell_of(fv), &native_tail(fv)->realm, glecma_hv(agent, realm));
  }
}

GLECMA_Value glecma_get_function_realm(const GLECMA_Agent * agent, GLECMA_Value function, bool * out_revoked) {
  *out_revoked = false;
  GLECMA_Value target = GLECMA_UNDEFINED;
  for (;;) {
    if (glecma_value_is_proxy(agent, function)) {
      function = glecma_proxy_target(agent, function); // a proxy: its target's (step 4)
      if (glecma_value_is_null(function)) {
        *out_revoked = true;
        return GLECMA_UNDEFINED;
      }
    } else if (glecma_islot_get(agent, function, GLECMA_ISLOT_BOUND_TARGET, &target)) {
      function = target; // a bound function: its target's (step 3)
    } else {
      break;
    }
  }
  const GLECMA_Value realm = glecma_function_realm_word(agent, function);
  return glecma_value_is_undefined(realm) ? glecma_realm_current_word(agent) : realm;
}

const GLECMA_Native * glecma_native_entry(const GLECMA_Agent * agent, GLECMA_Value function) {
  return glecma_value_is_native_function(agent, function) ? native_tail(function)->entry : NULL;
}

/* ---- Registered natives ---------------------------------------------------------------------- */

const GLECMA_Native * glecma_native_by_id(const GLECMA_Agent * agent, uint32_t id) {
  if (agent == NULL || id == 0) {
    return NULL;
  }
  for (uint32_t i = 0; i < agent->native_count; i++) {
    if (agent->natives[i].id == id) {
      return agent->natives[i].entry;
    }
  }
  return NULL;
}

uint32_t glecma_native_id_of(const GLECMA_Agent * agent, const GLECMA_Native * entry) {
  if (agent == NULL || entry == NULL) {
    return 0;
  }
  for (uint32_t i = 0; i < agent->native_count; i++) {
    if (agent->natives[i].entry == entry) {
      return agent->natives[i].id;
    }
  }
  return 0;
}

static GLECMA_Result native_register(GLECMA_Agent * agent, uint32_t id, const GLECMA_Native * entry,
    GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || id == 0 || entry == NULL || entry->size != sizeof(GLECMA_Native) || entry->fn == NULL ||
      entry->name == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or entry, an entry that is not complete, or the id zero");
  }
  const GLECMA_Native * known = glecma_native_by_id(agent, id);
  uint32_t known_id = glecma_native_id_of(agent, entry);
  if (known == entry) {
    return glecma_object_ok(failure);
  }
  if (known != NULL || known_id != 0) {
    return glecma_object_invalid(failure, "The id has another entry, or the entry has another id");
  }
  if (agent->native_count == agent->native_capacity) {
    uint32_t capacity = agent->native_capacity == 0 ? 8u : agent->native_capacity * 2u;
    uint64_t refusals = grcore_context_memory_refusals(agent->context);
    GLECMA_NativeRow * grown = gcu_allocator_calloc(agent->allocator, capacity, sizeof(GLECMA_NativeRow));
    if (grown == NULL) {
      return glecma_agent_alloc_failed(agent->context, refusals, failure);
    }
    if (agent->native_count > 0) {
      memcpy(grown, agent->natives, (size_t)agent->native_count * sizeof(GLECMA_NativeRow));
    }
    gcu_allocator_free(agent->allocator, agent->natives);
    agent->natives = grown;
    agent->native_capacity = capacity;
  }
  agent->natives[agent->native_count].id = id;
  agent->natives[agent->native_count].entry = entry;
  agent->native_count++;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_native_register(GLECMA_Agent * agent, uint32_t id, const GLECMA_Native * entry,
    GLECMA_Failure * failure) {
  if ((id & GLECMA_NATIVE_ID_ENGINE) != 0) {
    return glecma_object_invalid(failure, "The ids with the top bit set are the engine's own");
  }
  return native_register(agent, id, entry, failure);
}

GLECMA_Result glecma_native_register_engine(GLECMA_Agent * agent, uint32_t index, const GLECMA_Native * entry,
    GLECMA_Failure * failure) {
  if (index == 0 || (index & GLECMA_NATIVE_ID_ENGINE) != 0) {
    return glecma_object_invalid(failure, "An engine native's index is non-zero and below the engine's bit");
  }
  return native_register(agent, GLECMA_NATIVE_ID_ENGINE | index, entry, failure);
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

static GLECMA_Result native_function_make(GLECMA_Agent * agent, const GLECMA_Native * entry, GLECMA_Handle proto,
    bool constructor, GLECMA_Handle * out_function, GLECMA_Failure * failure) {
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
  if (constructor) {
    r = type_of(agent, &agent->native_constructor_type, &native_constructor_identity, &native_constructor_methods,
        failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  r = glecma_object_alloc(agent, constructor ? agent->native_constructor_type : agent->native_function_type,
      &native_function_type, sizeof(NativeTail), proto, &function, failure);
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
    t = native_tail(glecma_hv(agent, function));
    glecma_store(agent, glecma_cell_of(glecma_hv(agent, function)), &t->realm, glecma_realm_current_word(agent));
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

GLECMA_Result glecma_native_function_new(GLECMA_Agent * agent, const GLECMA_Native * entry, GLECMA_Handle proto,
    GLECMA_Handle * out_function, GLECMA_Failure * failure) {
  return native_function_make(agent, entry, proto, false, out_function, failure);
}

GLECMA_Result glecma_native_constructor_new(GLECMA_Agent * agent, const GLECMA_Native * entry, GLECMA_Handle proto,
    GLECMA_Handle * out_function, GLECMA_Failure * failure) {
  return native_function_make(agent, entry, proto, true, out_function, failure);
}

/* ---- Script functions ------------------------------------------------------------------------- */

GLECMA_Result glecma_script_function_new(GLECMA_Agent * agent, GLECMA_Handle evaluation, uint32_t ordinal,
    GLECMA_Handle proto, GLECMA_Handle * out_function, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value e = GLECMA_UNDEFINED;
  if (agent == NULL || out_function == NULL || glecma_handle_get(agent, evaluation, &e) != GLECMA_OK ||
      !glecma_value_is_object(e) || glecma_type_of(agent, glecma_value_cell(e)) != glecma_evaluation_type()) {
    return glecma_object_invalid(failure, "A NULL agent or output, or not an evaluation record");
  }
  GLECMA_Result r = type_of(agent, &agent->script_function_type, &script_identity, glecma_ordinary_methods(),
      failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_object_alloc(agent, agent->script_function_type, &script_function_type, sizeof(ScriptTail), proto,
      out_function, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, *out_function));
  ScriptTail * t = glecma_object_tail(o);
  t->ordinal = ordinal;
  t->index = UINT32_MAX;
  glecma_store(agent, o, &t->origin, GLECMA_UNDEFINED);
  glecma_store(agent, o, &t->evaluation, glecma_hv(agent, evaluation));
  glecma_store(agent, o, &t->environment, GLECMA_UNDEFINED);
  glecma_store(agent, o, &t->this_value, GLECMA_UNDEFINED);
  glecma_store(agent, o, &t->new_target, GLECMA_UNDEFINED);
  glecma_store(agent, o, &t->home, GLECMA_UNDEFINED);
  glecma_store(agent, o, &t->outer, GLECMA_UNDEFINED);
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_script_function_set_captures(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle environment, GLECMA_Handle this_value, GLECMA_Handle new_target) {
  GLECMA_Value f = GLECMA_UNDEFINED;
  if (agent == NULL || glecma_handle_get(agent, function, &f) != GLECMA_OK || !glecma_value_is_object(f) ||
      glecma_type_of(agent, glecma_value_cell(f)) != &script_function_type) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Object * o = glecma_cell_of(f);
  ScriptTail * t = glecma_object_tail(o);
  GLECMA_Value e = GLECMA_UNDEFINED, th = GLECMA_UNDEFINED, nt = GLECMA_UNDEFINED;
  if (environment != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, environment, &e);
  }
  if (this_value != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, this_value, &th);
  }
  if (new_target != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, new_target, &nt);
  }
  glecma_store(agent, o, &t->environment, e);
  glecma_store(agent, o, &t->this_value, th);
  glecma_store(agent, o, &t->new_target, nt);
  return GLECMA_OK;
}

bool glecma_script_function_parts(const GLECMA_Agent * agent, GLECMA_Value function, GLECMA_Value * out_evaluation,
    uint32_t * out_ordinal) {
  if (!glecma_value_is_script_function(agent, function)) {
    return false;
  }
  const ScriptTail * t = glecma_object_tail(glecma_cell_of(function));
  *out_evaluation = t->evaluation;
  *out_ordinal = t->ordinal;
  return true;
}

GLECMA_Result glecma_script_function_captures(GLECMA_Agent * agent, GLECMA_Value function,
    GLECMA_Value * out_environment, GLECMA_Value * out_this, GLECMA_Value * out_new_target) {
  if (agent == NULL || !glecma_value_is_object(function) ||
      glecma_type_of(agent, glecma_value_cell(function)) != &script_function_type) {
    return GLECMA_ERR_INVALID;
  }
  const ScriptTail * t = glecma_object_tail(glecma_cell_of(function));
  *out_environment = t->environment;
  *out_this = t->this_value;
  *out_new_target = t->new_target;
  return GLECMA_OK;
}

GLECMA_Result glecma_script_function_set_home(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle home,
    GLECMA_Handle outer) {
  GLECMA_Value f = GLECMA_UNDEFINED, h = GLECMA_UNDEFINED, ou = GLECMA_UNDEFINED;
  if (agent == NULL || glecma_handle_get(agent, function, &f) != GLECMA_OK || !glecma_value_is_object(f) ||
      glecma_type_of(agent, glecma_value_cell(f)) != &script_function_type) {
    return GLECMA_ERR_INVALID;
  }
  if (home != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, home, &h);
  }
  if (outer != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, outer, &ou);
  }
  GLECMA_Object * o = glecma_cell_of(f);
  ScriptTail * t = glecma_object_tail(o);
  glecma_store(agent, o, &t->home, h);
  glecma_store(agent, o, &t->outer, ou);
  return GLECMA_OK;
}

GLECMA_Result glecma_script_function_home(GLECMA_Agent * agent, GLECMA_Value function, GLECMA_Value * out_home,
    GLECMA_Value * out_outer) {
  if (agent == NULL || !glecma_value_is_object(function) ||
      glecma_type_of(agent, glecma_value_cell(function)) != &script_function_type) {
    return GLECMA_ERR_INVALID;
  }
  const ScriptTail * t = glecma_object_tail(glecma_cell_of(function));
  *out_home = t->home;
  *out_outer = t->outer;
  return GLECMA_OK;
}

GLECMA_Result glecma_script_function_set_origin(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle record,
    uint32_t index) {
  GLECMA_Value f = GLECMA_UNDEFINED, v = GLECMA_UNDEFINED;
  if (agent == NULL || glecma_handle_get(agent, function, &f) != GLECMA_OK || !glecma_value_is_object(f) ||
      glecma_type_of(agent, glecma_value_cell(f)) != &script_function_type) {
    return GLECMA_ERR_INVALID;
  }
  if (record != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, record, &v);
  }
  GLECMA_Object * o = glecma_cell_of(f);
  ScriptTail * t = glecma_object_tail(o);
  glecma_store(agent, o, &t->origin, v);
  t->index = index;
  return GLECMA_OK;
}

GLECMA_Result glecma_script_function_origin(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle * out_record,
    uint32_t * out_index) {
  GLECMA_Value f = GLECMA_UNDEFINED;
  if (agent == NULL || out_record == NULL || out_index == NULL || glecma_handle_get(agent, function, &f) != GLECMA_OK ||
      !glecma_value_is_object(f) || glecma_type_of(agent, glecma_value_cell(f)) != &script_function_type) {
    return GLECMA_ERR_INVALID;
  }
  const ScriptTail * t = glecma_object_tail(glecma_cell_of(f));
  *out_index = t->index;
  *out_record = GLECMA_NO_HANDLE;
  if (glecma_value_is_undefined(t->origin)) {
    return GLECMA_OK;
  }
  return glecma_handle_new(agent, t->origin, out_record, NULL);
}

GLECMA_Result glecma_script_function_info(GLECMA_Agent * agent, GLECMA_Handle function,
    GLECMA_Handle * out_evaluation, uint32_t * out_ordinal, GLECMA_Failure * failure) {
  GLECMA_Value f = GLECMA_UNDEFINED;
  if (agent == NULL || out_evaluation == NULL || out_ordinal == NULL ||
      glecma_handle_get(agent, function, &f) != GLECMA_OK || !glecma_value_is_object(f) ||
      glecma_type_of(agent, glecma_value_cell(f)) != &script_function_type) {
    return glecma_object_invalid(failure, "Not a script function, or a NULL output");
  }
  const ScriptTail * t = glecma_object_tail(glecma_cell_of(f));
  *out_ordinal = t->ordinal;
  GLECMA_Result r = glecma_handle_new(agent, t->evaluation, out_evaluation, failure);
  return r == GLECMA_OK ? glecma_object_ok(failure) : r;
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
  if (agent == NULL || !glecma_value_is_object(v) || glecma_type_of(agent, glecma_value_cell(v)) != &error_type) {
    return false;
  }
  if (out_kind != NULL) {
    const ErrorTail * t = glecma_object_tail(glecma_cell_of(v));
    *out_kind = (GLECMA_ErrorKind)glecma_value_int32(t->kind);
  }
  return true;
}

typedef struct {
  uint32_t code;
  GLECMA_ErrorKind kind;
  const char * format;
} ErrorCodeRow;

#define GLECMA_ERROR_ANY GLECMA_ERROR_KIND_COUNT
static const ErrorCodeRow error_code_rows[] = {
#define GLECMA_ECODE(id, number, kind, message) {number, GLECMA_ERROR_##kind, message},
#include "object/error-codes.def"
#undef GLECMA_ECODE
};

bool glecma_error_code_row(uint32_t code, GLECMA_ErrorKind * out_kind, const char ** out_format) {
  for (size_t i = 0; i < sizeof(error_code_rows) / sizeof(error_code_rows[0]); i++) {
    if (error_code_rows[i].code == code) {
      if (out_kind != NULL) {
        *out_kind = error_code_rows[i].kind;
      }
      if (out_format != NULL) {
        *out_format = error_code_rows[i].format;
      }
      return true;
    }
  }
  return false;
}

uint32_t glecma_error_code_count(void) {
  return (uint32_t)(sizeof(error_code_rows) / sizeof(error_code_rows[0]));
}

uint32_t glecma_error_code_at(uint32_t index) {
  return index < glecma_error_code_count() ? error_code_rows[index].code : 0;
}

uint32_t glecma_error_code_of_name(uint32_t index) {
  static const uint32_t named[] = {
#define GLECMA_ERROR(id, ctor, msg) GLECMA_ERROR_CODE_##id,
#include "unit/errors.def"
#undef GLECMA_ERROR
  };
  return index < sizeof(named) / sizeof(named[0]) ? named[index] : 0;
}

uint32_t glecma_error_code(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (agent == NULL || !glecma_value_is_object(v) || glecma_type_of(agent, glecma_value_cell(v)) != &error_type) {
    return 0;
  }
  const ErrorTail * t = glecma_object_tail(glecma_cell_of(v));
  return t->code;
}

GLECMA_Result glecma_error_set_code(GLECMA_Agent * agent, GLECMA_Handle error, uint32_t code) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (agent == NULL || glecma_handle_get(agent, error, &v) != GLECMA_OK || !glecma_value_is_object(v) ||
      glecma_type_of(agent, glecma_value_cell(v)) != &error_type) {
    return GLECMA_ERR_INVALID;
  }
  ErrorTail * t = glecma_object_tail(glecma_cell_of(v));
  t->code = code;
  return GLECMA_OK;
}

GLECMA_Result glecma_error_create(GLECMA_Agent * agent, GLECMA_ErrorKind kind, GLECMA_Handle proto,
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
  r = glecma_object_alloc(agent, agent->error_type, &error_type, sizeof(ErrorTail), proto, out_error, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  ErrorTail * t = glecma_object_tail(glecma_cell_of(glecma_hv(agent, *out_error)));
  t->kind = glecma_number_from_int32((int32_t)kind);
  glecma_store(agent, glecma_cell_of(glecma_hv(agent, *out_error)), &t->trace, GLECMA_UNDEFINED);
  return glecma_object_ok(failure);
}

void glecma_error_set_trace(GLECMA_Agent * agent, GLECMA_Handle error, GLECMA_Handle trace) {
  GLECMA_Value v = GLECMA_UNDEFINED, t = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, error, &v) != GLECMA_OK || glecma_handle_get(agent, trace, &t) != GLECMA_OK ||
      !glecma_value_is_object(v) || glecma_type_of(agent, glecma_value_cell(v)) != &error_type) {
    return;
  }
  ErrorTail * tail = glecma_object_tail(glecma_cell_of(v));
  glecma_store(agent, glecma_cell_of(v), &tail->trace, t);
}

GLECMA_Result glecma_error_trace(GLECMA_Agent * agent, GLECMA_Handle error, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  *out = GLECMA_NO_HANDLE;
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, error, &v) != GLECMA_OK || !glecma_value_is_object(v) ||
      glecma_type_of(agent, glecma_value_cell(v)) != &error_type) {
    return glecma_object_ok(failure);
  }
  const ErrorTail * t = glecma_object_tail(glecma_cell_of(v));
  if (glecma_value_is_undefined(t->trace)) {
    return glecma_object_ok(failure);
  }
  return glecma_handle_new(agent, t->trace, out, failure);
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
  glecma_store(agent, glecma_cell_of(glecma_hv(agent, error)), &t->trace, GLECMA_UNDEFINED);
  // The trace is taken here, and `stack` is the object's first property, as an Error constructor makes it.
  r = glecma_scope_open(agent, failure);
  if (r == GLECMA_OK) {
    GLECMA_Handle text, trace = GLECMA_NO_HANDLE, stack = GLECMA_NO_HANDLE;
    r = glecma_stack_capture(agent, GLECMA_NO_HANDLE, &trace, failure);
    if (r == GLECMA_OK && trace != GLECMA_NO_HANDLE) {
      r = glecma_handle_new(agent, GLECMA_UNDEFINED, &stack, failure);
      if (r == GLECMA_OK) {
        r = glecma_stack_define(agent, error, stack, failure);
      }
    }
    if (r == GLECMA_OK && message != NULL) {
      r = glecma_string_from_latin1(agent, (const uint8_t *)message, strlen(message), &text, failure);
      if (r == GLECMA_OK) {
        r = own_data(agent, error, "message", text, true, failure);
      }
    }
    // Last, once the header can read the message and the prototype's name.
    if (r == GLECMA_OK && trace != GLECMA_NO_HANDLE) {
      r = glecma_stack_format(agent, error, trace, &stack, failure);
      if (r == GLECMA_OK) {
        r = glecma_stack_define(agent, error, stack, failure);
      }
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
  if (proto != GLECMA_NO_HANDLE) {
    // One handle for the caller: the prototype's, now holding the error.
    (void)glecma_handle_set(agent, proto, glecma_hv(agent, error));
    glecma_handle_drop_last(agent);
    error = proto;
  }
  *out_error = error;
  return glecma_object_ok(failure);
}

GLECMA_Result glecma_native_function_to_string(GLECMA_Agent * agent, GLECMA_Handle name, GLECMA_Handle * out_text,
    GLECMA_Failure * failure) {
  static const uint8_t head[] = "function ";
  static const uint8_t tail[] = "() { [native code] }";
  GLECMA_Handle h = GLECMA_NO_HANDLE, t = GLECMA_NO_HANDLE, joined = GLECMA_NO_HANDLE;
  GLECMA_Result s = glecma_string_from_latin1(agent, head, sizeof(head) - 1, &h, failure);
  if (s == GLECMA_OK && name != GLECMA_NO_HANDLE) {
    s = glecma_string_concat(agent, h, name, &joined, failure);
    h = joined;
  }
  if (s == GLECMA_OK) {
    s = glecma_string_from_latin1(agent, tail, sizeof(tail) - 1, &t, failure);
  }
  if (s == GLECMA_OK) {
    s = glecma_string_concat(agent, h, t, out_text, failure);
  }
  return s;
}

bool glecma_value_is_constructor(GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return false;
  }
  if (!glecma_value_is_script_function(agent, v)) {
    return glecma_is_constructor(agent, v);
  }
  // Words, not handles: a refused handle would read as "not a constructor".
  const ScriptTail * t = glecma_object_tail(glecma_cell_of(v));
  const uint32_t index = t->index;
  const GLECMA_Unit * unit = glecma_unit_record_unit(agent, t->origin);
  if (unit == NULL || index >= unit->constant_count) {
    return false;
  }
  const GLECMA_Constant * c = &unit->constants[index];
  uint32_t kind = c->type == GLECMA_CONSTANT_UNIT         ? c->u.unit->kind
                  : c->type == GLECMA_CONSTANT_UNCOMPILED ? c->u.uncompiled.kind
                                                          : 0u;
  return kind == GLECMA_FNKIND_FUNCTION || kind == GLECMA_FNKIND_CONSTRUCTOR ||
         kind == GLECMA_FNKIND_DERIVED_CONSTRUCTOR;
}
