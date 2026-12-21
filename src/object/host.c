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
 * Host-defined objects and the foreign reference (object/host.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "object/host.h"
#include "object/object_internal.h"

#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/host.h>
#include <ghoti.io/runtime-heap/image.h>
#include <ghoti.io/runtime-heap/store.h>

#include <stdint.h>
#include <string.h>

/* ---- Heap types ---------------------------------------------------------------------------- */

/** The tail of a host object: its descriptor and its instance. */
typedef struct {
  const GRCORE_HostType * type;
  GLECMA_Value instance;
} HostTail;

static void host_object_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Object * o = payload;
  glecma_object_trace_common(tracer, o);
  HostTail * t = glecma_object_tail(o);
  grheap_trace_word(tracer, &t->instance);
}

// The tail names a descriptor by address, which an image cannot hold: the copy
// has it cleared and the descriptor's identity (its name and version, the key
// the heap registers a host type under) written beside it. A restore finds the
// descriptor the destination registered under that identity, and refuses the
// image when it has none.
static GRHEAP_Result host_object_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  HostTail * t = glecma_object_tail(payload);
  GRCORE_HostType view;
  if (t->type == NULL || grcore_host_type_check(t->type, &view) != GRCORE_OK) {
    return GRHEAP_ERR_INVALID;
  }
  GRHEAP_Result r = grheap_image_writer_string(writer, view.name);
  if (r == GRHEAP_OK) {
    r = grheap_image_writer_u32(writer, view.version);
  }
  t->type = NULL;
  return r;
}

static GRHEAP_Result host_object_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)user;
  const char * name = NULL;
  uint32_t version = 0;
  GRHEAP_Heap * heap = grheap_heap_get(context);
  if (heap == NULL || grheap_image_reader_string(reader, &name, NULL) != GRHEAP_OK ||
      grheap_image_reader_u32(reader, &version) != GRHEAP_OK) {
    return GRHEAP_ERR_INVALID;
  }
  const GRCORE_HostType * type = grheap_host_type_find(heap, name, version);
  if (type == NULL) {
    return GRHEAP_ERR_INVALID;
  }
  ((HostTail *)glecma_object_tail(payload))->type = type;
  return GRHEAP_OK;
}

static const GRHEAP_Type host_object_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript host object",
    GLECMA_OBJECT_HEADER + sizeof(HostTail), host_object_trace, NULL, NULL, host_object_snapshot,
    host_object_restore, &glecma_value_codec);

static const GRHEAP_Type host_instance_type =
    GRHEAP_HOST_INSTANCE_TYPE("lang-ecmascript host instance", &glecma_value_codec, false, NULL);
static const GRHEAP_Type host_instance_finalized_type =
    GRHEAP_HOST_INSTANCE_TYPE("lang-ecmascript host instance, finalized", &glecma_value_codec, true, NULL);

const GRHEAP_Type * glecma_host_object_heap_type(void) {
  return &host_object_type;
}

const GRHEAP_Type * glecma_host_instance_heap_type(bool finalized) {
  return finalized ? &host_instance_finalized_type : &host_instance_type;
}

bool glecma_heap_type_is_host_instance(const GRHEAP_Type * type) {
  return type == &host_instance_type || type == &host_instance_finalized_type;
}

/* ---- The descriptor -------------------------------------------------------------------------- */

GLECMA_HostTable * glecma_host_type_table(const GRCORE_HostType * type) {
  if (grcore_host_type_check(type, NULL) != GRCORE_OK) {
    return NULL;
  }
  GLECMA_HostTable * t = (GLECMA_HostTable *)(uintptr_t)grcore_host_type_table(type);
  if (((uintptr_t)t % _Alignof(GLECMA_HostTable)) != 0 || t->table_size != sizeof(GLECMA_HostTable) ||
      t->methods.size != sizeof(GLECMA_ObjectMethods) || (t->flags & ~GLECMA_HOST_FLAGS_KNOWN) != 0 ||
      t->reserved != 0 || t->reserved_operations != 0 || (t->operation_count != 0 && t->operations == NULL)) {
    return NULL;
  }
  for (uint32_t i = 0; i < t->operation_count; i++) {
    const GLECMA_HostOperation * op = &t->operations[i];
    if (op->entry.size != sizeof(GLECMA_Native) || op->entry.fn == NULL || op->kind > GLECMA_HOST_OPERATION_OPAQUE ||
        op->reserved != 0) {
      return NULL; // an operation that is not complete, or a kind this build does not know
    }
  }
  return t;
}

GLECMA_Result glecma_host_type_fill(GRCORE_HostType * type) {
  GLECMA_HostTable * t = glecma_host_type_table(type);
  return t == NULL ? GLECMA_ERR_INVALID : glecma_methods_fill(&t->methods);
}

GLECMA_Result glecma_host_type_register(GLECMA_Agent * agent, GRCORE_HostType * type, uint32_t * out_type,
    GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_type == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output");
  }
  GLECMA_HostTable * t = glecma_host_type_table(type);
  if (t == NULL) {
    return glecma_object_invalid(failure, "A host type whose header or table this build refuses");
  }
  GRCORE_HostType view;
  (void)grcore_host_type_check(type, &view);
  if (view.weak_slot_count != 0) {
    return glecma_object_invalid(failure, "A host type with weak slots, which this build does not make yet");
  }
  const GRCORE_HostType * known = grheap_host_type_find(glecma_agent_heap(agent), view.name, view.version);
  if (known != NULL && known != type) {
    return glecma_object_invalid(failure, "A host type's name and version registered with another descriptor");
  }
  GLECMA_Result r = glecma_host_type_fill(type);
  if (r != GLECMA_OK) {
    return glecma_object_invalid(failure, "A host type whose table cannot be filled");
  }
  r = glecma_agent_heap_result(agent, grheap_host_type_register(glecma_agent_heap(agent), type), failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_ObjectTypeIdentity identity = {0, 0, view.name, view.version};
  return glecma_object_type_register_entry(agent, &identity, &t->methods, type, out_type, failure);
}

/* ---- Host objects --------------------------------------------------------------------------- */

static HostTail * host_tail(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (agent == NULL || !glecma_value_is_object(v) ||
      grheap_type_of(agent->heap, glecma_value_cell(v)) != &host_object_type) {
    return NULL;
  }
  return glecma_object_tail(glecma_cell_of(v));
}

static GRHEAP_HostInstance * instance_of(const GLECMA_Agent * agent, GLECMA_Value v) {
  HostTail * t = host_tail(agent, v);
  return t == NULL || !glecma_value_is_object(t->instance) ? NULL : glecma_value_cell(t->instance);
}

GLECMA_Result glecma_host_object_new(GLECMA_Agent * agent, uint32_t type, GLECMA_Handle proto,
    GLECMA_Handle * out_object, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  const GLECMA_ObjectTypeEntry * entry = glecma_object_type_entry(agent, type);
  if (entry == NULL || entry->host == NULL || out_object == NULL) {
    return glecma_object_invalid(failure, "A NULL agent or output, or a type that is not a host type");
  }
  const GRCORE_HostType * host = entry->host;
  GLECMA_Handle object;
  GLECMA_Result r = glecma_object_alloc(agent, type, &host_object_type, sizeof(HostTail), proto, &object, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  {
    // Until its instance exists the tail names none.
    HostTail * t = glecma_object_tail(glecma_cell_of(glecma_hv(agent, object)));
    t->type = host;
    glecma_store(agent, glecma_cell_of(glecma_hv(agent, object)), &t->instance, GLECMA_UNDEFINED);
  }
  GRHEAP_HostInstance * instance = NULL;
  GRCORE_HostType view;
  (void)grcore_host_type_check(host, &view);
  r = glecma_agent_heap_result(agent,
      grheap_host_instance_alloc(glecma_agent_heap(agent),
          view.finalizer != NULL ? &host_instance_finalized_type : &host_instance_type, host, 0u, &instance),
      failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  // The instance's slots are the word 0 as the heap makes them; this engine
  // reads them as undefined from the start.
  for (uint32_t i = 0; i < view.slot_count; i++) {
    grheap_store_word(glecma_agent_heap(agent), instance, grheap_host_instance_slot(instance, i), GLECMA_UNDEFINED);
  }
  void * cell = glecma_cell_of(glecma_hv(agent, object)); // the allocation may have moved it
  HostTail * t = glecma_object_tail(cell);
  glecma_store(agent, cell, &t->instance, glecma_value_from_cell(GLECMA_TAG_OBJECT, instance));
  *out_object = object;
  return glecma_object_ok(failure);
}

bool glecma_value_is_host_object(const GLECMA_Agent * agent, GLECMA_Value v) {
  return host_tail(agent, v) != NULL;
}

bool glecma_value_is_htmldda(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return false;
  }
  const HostTail * t = host_tail(agent, v);
  if (t == NULL || t->type == NULL) {
    return false;
  }
  // The descriptor was checked when its type was registered, and the table's flags are read there, so no check here.
  const GLECMA_HostTable * table = (const GLECMA_HostTable *)(uintptr_t)grcore_host_type_table(t->type);
  return (table->flags & GLECMA_HOST_IS_HTMLDDA) != 0;
}

const GRCORE_HostType * glecma_host_object_type(const GLECMA_Agent * agent, GLECMA_Value v) {
  HostTail * t = host_tail(agent, v);
  return t == NULL ? NULL : t->type;
}

GLECMA_Result glecma_host_object_slot_get(const GLECMA_Agent * agent, GLECMA_Value object, uint32_t index,
    GLECMA_Value * out_value) {
  GRHEAP_HostInstance * instance = instance_of(agent, object);
  uint64_t * slot = instance == NULL ? NULL : grheap_host_instance_slot(instance, index);
  if (slot == NULL || out_value == NULL) {
    return GLECMA_ERR_INVALID;
  }
  *out_value = *slot;
  return GLECMA_OK;
}

GLECMA_Result glecma_host_object_slot_set(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t index,
    GLECMA_Value value) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (agent == NULL || glecma_handle_get(agent, object, &v) != GLECMA_OK) {
    return GLECMA_ERR_INVALID;
  }
  GRHEAP_HostInstance * instance = instance_of(agent, v);
  uint64_t * slot = instance == NULL ? NULL : grheap_host_instance_slot(instance, index);
  if (slot == NULL) {
    return GLECMA_ERR_INVALID;
  }
  grheap_store_word(glecma_agent_heap(agent), instance, slot, value);
  return GLECMA_OK;
}

void * glecma_host_object_bytes(const GLECMA_Agent * agent, GLECMA_Value object, size_t * out_count) {
  GRHEAP_HostInstance * instance = instance_of(agent, object);
  if (instance == NULL || instance->type == NULL) {
    return NULL;
  }
  if (out_count != NULL) {
    *out_count = instance->type->byte_count;
  }
  return grheap_host_instance_bytes(instance);
}

/* ---- The foreign reference ------------------------------------------------------------------- */

void glecma_foreign_ref_trace(GRHEAP_Tracer * tracer, void * payload) {
  grheap_trace_word(tracer, &((GLECMA_ForeignRef *)payload)->word);
}

GRHEAP_Result glecma_foreign_ref_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

GRHEAP_Result glecma_foreign_ref_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static bool foreign_type(const GRHEAP_Type * type) {
  return type != NULL && type->trace == glecma_foreign_ref_trace && type->codec != NULL &&
         type->size == sizeof(GLECMA_ForeignRef);
}

static GLECMA_ForeignRef * foreign_of(const GLECMA_Agent * agent, GLECMA_Value v, const GRHEAP_Type * type) {
  if (agent == NULL || !foreign_type(type) || !glecma_value_is_object(v) ||
      grheap_type_of(agent->heap, glecma_value_cell(v)) != type) {
    return NULL;
  }
  return glecma_value_cell(v);
}

GLECMA_Result glecma_foreign_ref_new(GLECMA_Agent * agent, const GRHEAP_Type * type, uint64_t word,
    GLECMA_Handle * out_ref, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || out_ref == NULL || !foreign_type(type)) {
    return glecma_object_invalid(failure, "A NULL agent or output, or a type that is not a foreign reference's");
  }
  // The handle first, so that once the reference exists nothing can fail.
  GLECMA_Handle h;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &h, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, type, sizeof(GLECMA_ForeignRef), &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_ForeignRef * ref = cell;
  ref->word = 0;
  grheap_store_word(glecma_agent_heap(agent), ref, &ref->word, word);
  (void)glecma_handle_set(agent, h, glecma_value_from_cell(GLECMA_TAG_OBJECT, ref));
  *out_ref = h;
  return glecma_object_ok(failure);
}

bool glecma_foreign_ref_get(const GLECMA_Agent * agent, GLECMA_Value ref, const GRHEAP_Type * type,
    uint64_t * out_word) {
  GLECMA_ForeignRef * f = foreign_of(agent, ref, type);
  if (f == NULL || out_word == NULL) {
    return false;
  }
  *out_word = f->word;
  return true;
}

bool glecma_foreign_ref_set(GLECMA_Agent * agent, GLECMA_Value ref, const GRHEAP_Type * type, uint64_t word) {
  GLECMA_ForeignRef * f = foreign_of(agent, ref, type);
  if (f == NULL) {
    return false;
  }
  grheap_store_word(glecma_agent_heap(agent), f, &f->word, word);
  return true;
}
