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
 * Private names and private elements (object/private.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "object/host.h"
#include "object/object_internal.h"
#include "object/private.h"

#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/image.h>
#include <ghoti.io/runtime-heap/store.h>

#include <stdint.h>

/* ---- Private names ------------------------------------------------------------------------- */

typedef struct {
  GLECMA_Value description;
} PrivateName;

static void private_name_trace(GRHEAP_Tracer * tracer, void * payload) {
  grheap_trace_word(tracer, &((PrivateName *)payload)->description);
}

// A private name holds one value word, its description, which the heap's codec
// carries: the image needs nothing of it the heap does not write already.
static GRHEAP_Result private_name_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result private_name_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type private_name_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript private name",
    sizeof(PrivateName), private_name_trace, NULL, NULL, private_name_snapshot, private_name_restore,
    &glecma_value_codec);

const GRHEAP_Type * glecma_private_name_heap_type(void) {
  return &private_name_type;
}

bool glecma_value_is_private_name(const GLECMA_Agent * agent, GLECMA_Value v) {
  return agent != NULL && glecma_value_is_object(v) &&
         grheap_type_of(agent->heap, glecma_value_cell(v)) == &private_name_type;
}

GLECMA_Value glecma_private_name_description(const GLECMA_Agent * agent, GLECMA_Value name) {
  return glecma_value_is_private_name(agent, name) ? ((PrivateName *)glecma_value_cell(name))->description
                                                   : GLECMA_UNDEFINED;
}

GLECMA_Result glecma_private_name_new(GLECMA_Agent * agent, GLECMA_Handle description, GLECMA_Handle * out_name,
    GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value d = GLECMA_UNDEFINED;
  if (agent == NULL || out_name == NULL ||
      (description != GLECMA_NO_HANDLE &&
          (glecma_handle_get(agent, description, &d) != GLECMA_OK || !glecma_value_is_string(d)))) {
    return glecma_object_invalid(failure, "A NULL agent or output, or a description that is not a string");
  }
  GLECMA_Handle h;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &h, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, &private_name_type, sizeof(PrivateName), &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  PrivateName * n = cell;
  n->description = GLECMA_UNDEFINED;
  glecma_store(agent, n, &n->description, description == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED
                                                                          : glecma_hv(agent, description));
  (void)glecma_handle_set(agent, h, glecma_value_from_cell(GLECMA_TAG_OBJECT, n));
  *out_name = h;
  return glecma_object_ok(failure);
}

/* ---- The list ------------------------------------------------------------------------------ */

#define ROW 4u

// The list's word, or undefined.
static GLECMA_Value list_of(GLECMA_Value object) {
  const GLECMA_Object * o = glecma_cell_of(object);
  if (!glecma_value_is_object(o->info)) {
    return GLECMA_UNDEFINED;
  }
  return ((const GLECMA_ProtoInfo *)glecma_cell_of(o->info))->privates;
}

// The row index of `name`, or -1; `*free_row` receives the first free row or -1.
static int64_t find_row(GLECMA_Value list, GLECMA_Value name, int64_t * free_row) {
  if (free_row != NULL) {
    *free_row = -1;
  }
  if (list == GLECMA_UNDEFINED) {
    return -1;
  }
  uint32_t n = 0;
  const GLECMA_Value * w = glecma_slots_value_words(list, &n);
  for (uint32_t r = 0; r + ROW <= n; r += ROW) {
    if (w[r] == name) {
      return r / ROW;
    }
    if (w[r] == GLECMA_UNDEFINED) {
      // Rows are filled in order and never freed: the first free row ends the list.
      if (free_row != NULL) {
        *free_row = r / ROW;
      }
      return -1;
    }
  }
  return -1;
}

bool glecma_private_element_find(const GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value name,
    GLECMA_PrivateElement * out_element) {
  if (!glecma_value_is_ordinary_object(agent, object) || !glecma_value_is_private_name(agent, name)) {
    return false;
  }
  GLECMA_Value list = list_of(object);
  int64_t row = find_row(list, name, NULL);
  if (row < 0) {
    return false;
  }
  if (out_element != NULL) {
    uint32_t n = 0;
    const GLECMA_Value * w = glecma_slots_value_words(list, &n);
    const GLECMA_Value * e = &w[(uint32_t)row * ROW];
    out_element->kind = (GLECMA_PrivateKind)glecma_value_int32(e[1]);
    out_element->value = e[2];
    out_element->set = e[3];
  }
  return true;
}

uint32_t glecma_private_element_count(const GLECMA_Agent * agent, GLECMA_Value object) {
  if (!glecma_value_is_ordinary_object(agent, object)) {
    return 0;
  }
  GLECMA_Value list = list_of(object);
  if (list == GLECMA_UNDEFINED) {
    return 0;
  }
  int64_t free_row = -1;
  (void)find_row(list, GLECMA_HOLE, &free_row); // no row holds the hole: walks to the end
  uint32_t n = 0;
  (void)glecma_slots_value_words(list, &n);
  return free_row < 0 ? n / ROW : (uint32_t)free_row;
}

/* ---- The operations -------------------------------------------------------------------------- */

static GLECMA_Result begin(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle name, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value o = GLECMA_UNDEFINED, n = GLECMA_UNDEFINED;
  if (agent == NULL || out == NULL || glecma_handle_get(agent, object, &o) != GLECMA_OK ||
      glecma_handle_get(agent, name, &n) != GLECMA_OK || !glecma_value_is_ordinary_object(agent, o) ||
      !glecma_value_is_private_name(agent, n)) {
    return glecma_object_invalid(failure, "A NULL agent or outcome, an object that is not one, or not a private name");
  }
  return glecma_outcome_prepare(agent, out, failure);
}

// HostEnsureCanAddPrivateElement (clause 7.3.29): the clause allows a refusal
// only for a host-defined exotic object, so an object of no host type is
// never refused and the agent's row is not asked about it. For a host object,
// the type's flag, then the agent's row. Plain C: neither runs script nor
// allocates.
static bool can_add(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Value object) {
  const GRCORE_HostType * host = glecma_host_object_type(agent, object);
  if (host == NULL) {
    return true;
  }
  const GLECMA_HostTable * t = glecma_host_type_table(host);
  if (t != NULL && (t->flags & GLECMA_HOST_REFUSES_PRIVATE) != 0) {
    return false;
  }
  if (agent->hooks.can_add_private_element != NULL) {
    GLECMA_Value r = realm == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED : glecma_hv(agent, realm);
    return agent->hooks.can_add_private_element(agent->hooks.can_add_private_element_user, agent, r, object);
  }
  return true;
}

// The shared steps of PrivateFieldAdd and PrivateMethodOrAccessorAdd.
static GLECMA_Result add(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Handle object, GLECMA_Handle name,
    GLECMA_PrivateKind kind, GLECMA_Handle value, GLECMA_Handle set, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, object, name, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!can_add(agent, realm, glecma_hv(agent, object))) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_PRIVATE_ADD_REFUSED, NULL, failure); // step 1
  }
  int64_t free_row = -1;
  if (find_row(list_of(glecma_hv(agent, object)), glecma_hv(agent, name), &free_row) >= 0) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_PRIVATE_ADD_TWICE, NULL, failure); // steps 2 and 3 (PrivateMethodOrAccessorAdd: 3 and 4)
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  // Step 4 (5): the list grows by doubling; the side record first, then the list
  // (both GC points), then the row, which cannot fail.
  r = glecma_proto_info_ensure(agent, object, failure);
  GLECMA_Handle list = GLECMA_NO_HANDLE;
  uint32_t length = 0;
  if (r == GLECMA_OK) {
    GLECMA_Value old = list_of(glecma_hv(agent, object));
    if (old != GLECMA_UNDEFINED) {
      (void)glecma_slots_value_words(old, &length);
    }
    r = glecma_handle_new(agent, old, &list, failure);
  }
  if (r == GLECMA_OK && free_row < 0) {
    free_row = length / ROW;
    uint32_t rows = length == 0 ? 2u : (length / ROW) * 2u;
    GLECMA_Handle grown = GLECMA_NO_HANDLE;
    r = glecma_hv(agent, list) == GLECMA_UNDEFINED ? glecma_slots_new(agent, rows * ROW, &grown, failure)
                                                    : glecma_slots_resize(agent, list, rows * ROW, &grown, failure);
    if (r == GLECMA_OK) {
      list = grown;
      GLECMA_Object * o = glecma_cell_of(glecma_hv(agent, object));
      GLECMA_ProtoInfo * pi = glecma_cell_of(o->info);
      glecma_store(agent, pi, &pi->privates, glecma_hv(agent, list));
    }
  }
  if (r == GLECMA_OK) {
    uint32_t at = (uint32_t)free_row * ROW;
    (void)glecma_slots_set(agent, list, at + 1u, glecma_number_from_int32((int32_t)kind));
    (void)glecma_slots_set(agent, list, at + 2u, value == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED : glecma_hv(agent, value));
    (void)glecma_slots_set(agent, list, at + 3u, set == GLECMA_NO_HANDLE ? GLECMA_UNDEFINED : glecma_hv(agent, set));
    (void)glecma_slots_set(agent, list, at, glecma_hv(agent, name)); // the name last: the row is then in use
  }
  (void)glecma_scope_close(agent);
  return r == GLECMA_OK ? glecma_done_value(agent, out, GLECMA_UNDEFINED, failure) : r;
}

GLECMA_Result glecma_private_field_add(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Handle object,
    GLECMA_Handle name, GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return add(agent, realm, object, name, GLECMA_PRIVATE_FIELD, value, GLECMA_NO_HANDLE, out, failure);
}

GLECMA_Result glecma_private_method_or_accessor_add(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Handle object,
    GLECMA_Handle name, GLECMA_PrivateKind kind, GLECMA_Handle value, GLECMA_Handle set, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  if (kind != GLECMA_PRIVATE_METHOD && kind != GLECMA_PRIVATE_ACCESSOR) {
    return glecma_object_invalid(failure, "A private method or accessor of another kind");
  }
  return add(agent, realm, object, name, kind, value, kind == GLECMA_PRIVATE_METHOD ? GLECMA_NO_HANDLE : set, out,
      failure);
}

GLECMA_Result glecma_private_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle name,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, object, name, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_PrivateElement e;
  if (!glecma_private_element_find(agent, glecma_hv(agent, object), glecma_hv(agent, name), &e)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_PRIVATE_MISSING, NULL, failure); // step 2
  }
  if (e.kind != GLECMA_PRIVATE_ACCESSOR) {
    return glecma_done_value(agent, out, e.value, failure); // step 3.a
  }
  if (e.value == GLECMA_UNDEFINED) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_PRIVATE_NO_GETTER, NULL, failure); // step 5
  }
  // Step 7: Call(getter, O), as the call form.
  (void)glecma_handle_set(agent, out->value, e.value);
  return glecma_delegate_call(agent, out, out->value, object, 0, NULL, failure);
}

GLECMA_Result glecma_private_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle name,
    GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, object, name, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value o = glecma_hv(agent, object);
  GLECMA_Value list = list_of(o);
  int64_t row = find_row(list, glecma_hv(agent, name), NULL);
  if (row < 0) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_PRIVATE_MISSING, NULL, failure); // step 2
  }
  GLECMA_PrivateElement e;
  (void)glecma_private_element_find(agent, o, glecma_hv(agent, name), &e);
  if (e.kind == GLECMA_PRIVATE_FIELD) {
    // Step 3.a: the field's value, written through the list's barrier.
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    r = glecma_handle_new(agent, list, &h, failure);
    if (r == GLECMA_OK) {
      r = glecma_slots_set(agent, h, (uint32_t)row * ROW + 2u, glecma_hv(agent, value));
    }
    (void)glecma_scope_close(agent);
    return r == GLECMA_OK ? glecma_done_value(agent, out, GLECMA_UNDEFINED, failure) : r;
  }
  if (e.kind == GLECMA_PRIVATE_METHOD) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_PRIVATE_METHOD_ASSIGNED, NULL, failure); // step 4.a
  }
  if (e.set == GLECMA_UNDEFINED) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_PRIVATE_NO_SETTER, NULL, failure); // step 5.b
  }
  // Step 5.d: Call(setter, O, « value »), as the call form.
  (void)glecma_handle_set(agent, out->value, e.set);
  return glecma_delegate_call(agent, out, out->value, object, 1, &value, failure);
}

bool glecma_private_field_replace(GLECMA_Agent * agent, GLECMA_Value object, GLECMA_Value name, GLECMA_Value value) {
  GLECMA_PrivateElement e;
  if (!glecma_private_element_find(agent, object, name, &e) || e.kind != GLECMA_PRIVATE_FIELD) {
    return false;
  }
  const GLECMA_Value list = list_of(object);
  uint32_t n = 0;
  GLECMA_Value * words = glecma_slots_value_words(list, &n);
  glecma_store(agent, glecma_value_cell(list), &words[(uint32_t)find_row(list, name, NULL) * ROW + 2u], value);
  return true;
}
