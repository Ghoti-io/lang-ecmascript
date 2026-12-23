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
 * The mapped arguments exotic object (clause 10.4.4): an object whose first indices read and write the parameter
 * bindings of the function call that made it. The parameters live in the call's environment, slot i for the
 * parameter at position i, which is the whole of the map: the object holds that environment and a flag per index
 * that says whether the index is still mapped (a delete, an accessor definition or a non-writable definition
 * unmaps it). Its other internal methods are the Ordinary ones.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "env/env.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/function.h"
#include "object/methods.h"
#include "object/object_internal.h"
#include "string/str.h"
#include "value/equal.h"

#include <ghoti.io/runtime-heap/heap.h>

#include <stdint.h>

typedef struct {
  GLECMA_Value environment; ///< The environment of the call (undefined once nothing is mapped).
  GLECMA_Value flags;       ///< A slots array: ::GLECMA_TRUE at an index that is mapped.
  uint32_t count;           ///< The indices that were mapped when the object was made.
  uint32_t reserved;
} ArgumentsTail;

static void arguments_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Object * o = payload;
  glecma_object_trace_common(tracer, o);
  ArgumentsTail * t = glecma_object_tail(o);
  grheap_trace_word(tracer, &t->environment);
  grheap_trace_word(tracer, &t->flags);
}

static GRHEAP_Result no_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result no_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type arguments_heap_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript mapped arguments",
    GLECMA_OBJECT_HEADER + sizeof(ArgumentsTail), arguments_trace, NULL, NULL, no_snapshot, no_restore,
    &glecma_value_codec);

const GRHEAP_Type * glecma_arguments_heap_type(void) {
  return &arguments_heap_type;
}

static ArgumentsTail * tail_of(GLECMA_Value object) {
  return glecma_object_tail(glecma_cell_of(object));
}

/* The index `key` names when it is one of the object's mapped indices. `object` is a word read now. */
static bool mapped_index(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, uint32_t * out) {
  GLECMA_Value ov = GLECMA_UNDEFINED, kv = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, object, &ov) != GLECMA_OK || glecma_handle_get(agent, key, &kv) != GLECMA_OK ||
      !glecma_key_is_index(kv)) {
    return false;
  }
  const ArgumentsTail * t = tail_of(ov);
  double d = glecma_number_value(kv);
  if (d >= (double)t->count || !glecma_value_is_object(t->flags)) {
    return false;
  }
  uint32_t n = 0;
  const GLECMA_Value * words = glecma_slots_value_words(t->flags, &n);
  uint32_t i = (uint32_t)d;
  if (i >= n || words[i] != GLECMA_TRUE) {
    return false;
  }
  *out = i;
  return true;
}

static void unmap(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t index) {
  GLECMA_Value ov = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, object, &ov) != GLECMA_OK) {
    return;
  }
  // Written in place, with no handle: an index left mapped after its property is deleted would answer for the parameter.
  uint32_t n = 0;
  GLECMA_Value flags = tail_of(ov)->flags;
  GLECMA_Value * words = glecma_slots_value_words(flags, &n);
  if (words != NULL && index < n) {
    glecma_store(agent, glecma_value_cell(flags), &words[index], GLECMA_FALSE);
  }
}

/* The value of the mapped parameter binding, as a word (read now, used before the next collection point). */
static GLECMA_Result read_mapped(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t index, GLECMA_Value * out) {
  GLECMA_Value ov = GLECMA_UNDEFINED;
  GLECMA_Result r = glecma_scope_open(agent, NULL);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle env;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  (void)glecma_handle_get(agent, object, &ov);
  r = glecma_handle_new(agent, tail_of(ov)->environment, &env, NULL);
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &o, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_env_slot_get(agent, env, index, &o, NULL);
  }
  if (r == GLECMA_OK) {
    r = o.completion == GLECMA_DONE ? glecma_handle_get(agent, o.value, out) : GLECMA_ERR_INTERNAL;
  }
  (void)glecma_scope_close(agent);
  return r;
}

static GLECMA_Result write_mapped(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t index, GLECMA_Handle value) {
  GLECMA_Value ov = GLECMA_UNDEFINED;
  GLECMA_Result r = glecma_scope_open(agent, NULL);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle env;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  (void)glecma_handle_get(agent, object, &ov);
  r = glecma_handle_new(agent, tail_of(ov)->environment, &env, NULL);
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &o, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_env_slot_set(agent, env, index, value, false, &o, NULL);
  }
  (void)glecma_scope_close(agent);
  return r;
}

/* ---- The internal methods ------------------------------------------------------------------------ */

static GLECMA_Result arguments_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_ordinary_get_own_property(agent, object, key, out_desc, out, failure);
  uint32_t index;
  if (r != GLECMA_OK || out->completion != GLECMA_DONE || !out->boolean || !mapped_index(agent, object, key, &index)) {
    return r;
  }
  GLECMA_Value v;
  r = read_mapped(agent, object, index, &v);
  if (r == GLECMA_OK) {
    r = glecma_handle_set(agent, out_desc->value, v);
  }
  return r;
}

static GLECMA_Result arguments_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  uint32_t index = 0;
  bool mapped = mapped_index(agent, object, key, &index);
  GLECMA_PropertyDescriptor adjusted = *desc;
  if (mapped && glecma_desc_is_data(desc) && (desc->fields & GLECMA_DESC_VALUE) == 0 &&
      (desc->fields & GLECMA_DESC_WRITABLE) != 0 && !desc->writable) {
    GLECMA_Value v;
    GLECMA_Result r = read_mapped(agent, object, index, &v);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Handle h;
    r = glecma_handle_new(agent, v, &h, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    adjusted.fields |= GLECMA_DESC_VALUE;
    adjusted.value = h;
  }
  GLECMA_Result r = glecma_ordinary_define_own_property(agent, object, key, &adjusted, out, failure);
  if (r != GLECMA_OK || out->completion != GLECMA_DONE || !out->boolean || !mapped) {
    return r;
  }
  if (glecma_desc_is_accessor(desc)) {
    unmap(agent, object, index);
  } else {
    if ((desc->fields & GLECMA_DESC_VALUE) != 0) {
      r = write_mapped(agent, object, index, desc->value);
      if (r != GLECMA_OK) {
        return r;
      }
    }
    if ((desc->fields & GLECMA_DESC_WRITABLE) != 0 && !desc->writable) {
      unmap(agent, object, index);
    }
  }
  return r;
}

static GLECMA_Result arguments_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  uint32_t index;
  if (!mapped_index(agent, object, key, &index)) {
    return glecma_ordinary_get(agent, object, key, receiver, out, failure);
  }
  GLECMA_Value v;
  GLECMA_Result r = read_mapped(agent, object, index, &v);
  return r == GLECMA_OK ? glecma_done_value(agent, out, v, failure) : r;
}

static GLECMA_Result arguments_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle value,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Value ov = GLECMA_UNDEFINED, rv = GLECMA_UNDEFINED;
  uint32_t index;
  (void)glecma_handle_get(agent, object, &ov);
  (void)glecma_handle_get(agent, receiver, &rv);
  if (ov == rv && mapped_index(agent, object, key, &index)) {
    GLECMA_Result r = write_mapped(agent, object, index, value);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  return glecma_ordinary_set(agent, object, key, value, receiver, out, failure);
}

static GLECMA_Result arguments_delete(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  uint32_t index = 0;
  bool mapped = mapped_index(agent, object, key, &index);
  GLECMA_Result r = glecma_ordinary_delete_property(agent, object, key, out, failure);
  if (r == GLECMA_OK && mapped && out->completion == GLECMA_DONE && out->boolean) {
    unmap(agent, object, index);
  }
  return r;
}

// Ordinary except for the five methods of clause 10.4.4; a constant, so that attaching agents on several threads
// share it without writing it.
static const GLECMA_ObjectMethods arguments_methods = {
    (uint32_t)sizeof(GLECMA_ObjectMethods),
    0u,
    glecma_ordinary_get_prototype_of,
    glecma_ordinary_set_prototype_of,
    glecma_ordinary_is_extensible,
    glecma_ordinary_prevent_extensions,
    arguments_get_own_property,
    arguments_define_own_property,
    glecma_ordinary_has_property,
    arguments_get,
    arguments_set,
    arguments_delete,
    glecma_ordinary_own_property_keys,
    NULL,
    NULL,
};
static const GLECMA_ObjectTypeIdentity arguments_identity = {0, 0, "lang-ecmascript mapped arguments", 1};

GLECMA_Result glecma_arguments_type_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  if (agent->arguments_type != 0) {
    return GLECMA_OK;
  }
  return glecma_object_type_register_entry(agent, &arguments_identity, &arguments_methods, NULL,
      &agent->arguments_type, failure);
}

GLECMA_Result glecma_mapped_arguments_new(GLECMA_Agent * agent, GLECMA_Handle environment, uint32_t count,
    const bool * mapped, GLECMA_Handle proto, GLECMA_Handle * out_object, GLECMA_Failure * failure) {
  GLECMA_Handle flags;
  GLECMA_Result r = glecma_slots_new(agent, count, &flags, failure);
  if (r == GLECMA_OK) {
    r = glecma_object_alloc(agent, agent->arguments_type, &arguments_heap_type, sizeof(ArgumentsTail), proto,
        out_object, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value ov = GLECMA_UNDEFINED, fv = GLECMA_UNDEFINED, ev = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, *out_object, &ov);
  (void)glecma_handle_get(agent, flags, &fv);
  (void)glecma_handle_get(agent, environment, &ev);
  for (uint32_t i = 0; i < count; i++) {
    r = glecma_slots_set(agent, flags, i, mapped[i] ? GLECMA_TRUE : GLECMA_FALSE);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  ArgumentsTail * t = tail_of(ov);
  glecma_store(agent, glecma_cell_of(ov), &t->environment, ev);
  glecma_store(agent, glecma_cell_of(ov), &t->flags, fv);
  t->count = count;
  return GLECMA_OK;
}
