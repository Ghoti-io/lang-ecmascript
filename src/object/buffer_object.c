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
 * The ArrayBuffer brand (object/buffer_object.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/buffer_object.h"

#include "agent/agent_internal.h"
#include "object/function.h"
#include "object/object_internal.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/image.h>

/** @brief The object's own words, the same for both types. */
typedef struct {
  GLECMA_DataBlock * block; ///< One reference; NULL once detached, which a SharedArrayBuffer never is.
  uint64_t max_length;      ///< ::GLECMA_BLOCK_FIXED when the length is fixed.
} BufferTail;

static void buffer_trace(GRHEAP_Tracer * tracer, void * payload) {
  glecma_object_trace_common(tracer, payload);
}

// Runs with the heap busy, and perhaps after the agent is gone: only the block knows what to do.
static void buffer_destroy(void * payload) {
  BufferTail * t = glecma_object_tail(payload);
  glecma_block_let_go(t->block);
  t->block = NULL;
}

// What an image holds of a buffer: whether it has a block, and the block's bytes. The maximum is in the payload.
static GRHEAP_Result buffer_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  BufferTail * t = glecma_object_tail(payload);
  const GLECMA_DataBlock * block = t->block;
  t->block = NULL;
  GRHEAP_Result r = grheap_image_writer_u32(writer, block == NULL ? 0u : 1u);
  if (r != GRHEAP_OK || block == NULL) {
    return r;
  }
  return glecma_block_to_image(block, writer);
}

static GRHEAP_Result buffer_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)user;
  BufferTail * t = glecma_object_tail(payload);
  GLECMA_Agent * agent = glecma_agent_of(context);
  uint32_t live = 0;
  GRHEAP_Result r = grheap_image_reader_u32(reader, &live);
  if (r != GRHEAP_OK || live == 0) {
    return r;
  }
  return agent == NULL ? GRHEAP_ERR_INVALID : glecma_block_from_image(agent, t->max_length, reader, &t->block);
}

static const GRHEAP_Type array_buffer_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript array buffer",
    GLECMA_OBJECT_HEADER + sizeof(BufferTail), buffer_trace, buffer_destroy, NULL, buffer_snapshot, buffer_restore,
    &glecma_value_codec);

const GRHEAP_Type * glecma_array_buffer_heap_type(void) {
  return &array_buffer_type;
}

// A region belongs to a live cluster, and other agents may be writing it: no image has one, and none is read back.
static GRHEAP_Result shared_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_ERR_INVALID;
}

static GRHEAP_Result shared_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)context;
  (void)reader;
  (void)user;
  ((BufferTail *)glecma_object_tail(payload))->block = NULL;
  return GRHEAP_ERR_CORRUPT;
}

static const GRHEAP_Type shared_buffer_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript shared array buffer",
    GLECMA_OBJECT_HEADER + sizeof(BufferTail), buffer_trace, buffer_destroy, NULL, shared_snapshot, shared_restore,
    &glecma_value_codec);

const GRHEAP_Type * glecma_shared_buffer_heap_type(void) {
  return &shared_buffer_type;
}

static const GLECMA_ObjectMethods buffer_methods = {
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
    NULL,
    NULL,
};
static const GLECMA_ObjectTypeIdentity buffer_identity = {0, 0, "lang-ecmascript array buffer", 1};
static const GLECMA_ObjectTypeIdentity shared_identity = {0, 0, "lang-ecmascript shared array buffer", 1};

GLECMA_Result glecma_buffer_type_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  GLECMA_Result r = GLECMA_OK;
  if (agent->array_buffer_type == 0) {
    r = glecma_object_type_register_entry(agent, &buffer_identity, &buffer_methods, NULL, &agent->array_buffer_type,
        failure);
  }
  if (r == GLECMA_OK && agent->shared_buffer_type == 0) {
    r = glecma_object_type_register_entry(agent, &shared_identity, &buffer_methods, NULL, &agent->shared_buffer_type,
        failure);
  }
  return r;
}

/* ---- The object ------------------------------------------------------------------------------------------------------ */

bool glecma_value_is_array_buffer(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_object(v) && grheap_type_of(agent->heap, glecma_value_cell(v)) == &array_buffer_type;
}

bool glecma_value_is_shared_buffer(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_object(v) && grheap_type_of(agent->heap, glecma_value_cell(v)) == &shared_buffer_type;
}

static BufferTail * tail_of(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_array_buffer(agent, v) || glecma_value_is_shared_buffer(agent, v)
      ? glecma_object_tail(glecma_cell_of(v))
      : NULL;
}

static GLECMA_Result of_block(GLECMA_Agent * agent, bool shared, GLECMA_Handle proto, GLECMA_DataBlock * block,
    uint64_t max_length, GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Handle object = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_object_alloc(agent, shared ? agent->shared_buffer_type : agent->array_buffer_type,
      shared ? &shared_buffer_type : &array_buffer_type, sizeof(BufferTail), proto, &object, failure);
  if (r == GLECMA_OK) {
    BufferTail * t = tail_of(agent, glecma_hv(agent, object));
    t->block = block;
    t->max_length = max_length;
    *out = object;
  }
  return r;
}

GLECMA_Result glecma_array_buffer_of_block(GLECMA_Agent * agent, GLECMA_Handle proto, GLECMA_DataBlock * block,
    uint64_t max_length, GLECMA_Handle * out, GLECMA_Failure * failure) {
  return of_block(agent, false, proto, block, max_length, out, failure);
}

GLECMA_Result glecma_shared_buffer_of_block(GLECMA_Agent * agent, GLECMA_Handle proto, GLECMA_DataBlock * block,
    uint64_t max_length, GLECMA_Handle * out, GLECMA_Failure * failure) {
  return of_block(agent, true, proto, block, max_length, out, failure);
}

static GLECMA_Result create(GLECMA_Agent * agent, bool shared, GLECMA_Handle proto, uint64_t length, uint64_t max_length,
    GLECMA_Handle * out, GLECMA_BlockAnswer * out_answer, GLECMA_Failure * failure) {
  // The object first, as the edition has it: a block that is refused then leaves only garbage.
  *out_answer = GLECMA_BLOCK_DONE;
  GLECMA_Result r = of_block(agent, shared, proto, NULL, max_length, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_DataBlock * block = NULL;
  *out_answer = shared ? glecma_shared_block_new(agent, length, max_length, &block, failure)
                       : glecma_block_new(agent, length, max_length, &block, failure);
  if (*out_answer != GLECMA_BLOCK_DONE) {
    glecma_handle_drop_last(agent);
    *out = GLECMA_NO_HANDLE;
    return *out_answer == GLECMA_BLOCK_OOM ? GLECMA_ERR_OOM : *out_answer == GLECMA_BLOCK_LIMIT ? GLECMA_ERR_LIMIT
                                                                                                : GLECMA_OK;
  }
  glecma_buffer_put_block(agent, glecma_hv(agent, *out), block);
  return GLECMA_OK;
}

GLECMA_Result glecma_array_buffer_create(GLECMA_Agent * agent, GLECMA_Handle proto, uint64_t length, uint64_t max_length,
    GLECMA_Handle * out, GLECMA_BlockAnswer * out_answer, GLECMA_Failure * failure) {
  return create(agent, false, proto, length, max_length, out, out_answer, failure);
}

GLECMA_Result glecma_shared_buffer_create(GLECMA_Agent * agent, GLECMA_Handle proto, uint64_t length, uint64_t max_length,
    GLECMA_Handle * out, GLECMA_BlockAnswer * out_answer, GLECMA_Failure * failure) {
  return create(agent, true, proto, length, max_length, out, out_answer, failure);
}

GLECMA_DataBlock * glecma_buffer_block(const GLECMA_Agent * agent, GLECMA_Value buffer) {
  const BufferTail * t = tail_of(agent, buffer);
  return t == NULL ? NULL : t->block;
}

uint64_t glecma_buffer_max_length(const GLECMA_Agent * agent, GLECMA_Value buffer) {
  const BufferTail * t = tail_of(agent, buffer);
  return t == NULL ? GLECMA_BLOCK_FIXED : t->max_length;
}

GLECMA_DataBlock * glecma_buffer_move_out(GLECMA_Agent * agent, GLECMA_Value buffer) {
  BufferTail * t = tail_of(agent, buffer);
  GLECMA_DataBlock * block = t == NULL ? NULL : t->block;
  if (block != NULL) {
    t->block = NULL;
  }
  return block;
}

void glecma_buffer_put_block(GLECMA_Agent * agent, GLECMA_Value buffer, GLECMA_DataBlock * block) {
  tail_of(agent, buffer)->block = block;
}

// The key is compared before anything changes (clause 25.1.3.5 steps 2 and 3).
static GLECMA_Result key_checked(GLECMA_Agent * agent, GLECMA_Handle buffer, const void * key, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_outcome_prepare(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_DataBlock * block = glecma_buffer_block(agent, glecma_hv(agent, buffer));
  if (block != NULL && glecma_block_detach_key(block) != key) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_BUFFER_DETACH_KEY, NULL, failure);
  }
  return glecma_done_boolean(out, true, failure);
}

GLECMA_Result glecma_buffer_detach(GLECMA_Agent * agent, GLECMA_Handle buffer, const void * key, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = key_checked(agent, buffer, key, out, failure);
  if (r == GLECMA_OK && out->completion == GLECMA_DONE) {
    glecma_block_let_go(glecma_buffer_move_out(agent, glecma_hv(agent, buffer)));
  }
  return r;
}

GLECMA_Result glecma_buffer_take(GLECMA_Agent * agent, GLECMA_Handle buffer, const void * key,
    GLECMA_DataBlock ** out_block, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  *out_block = NULL;
  GLECMA_Result r = key_checked(agent, buffer, key, out, failure);
  if (r == GLECMA_OK && out->completion == GLECMA_DONE) {
    *out_block = glecma_buffer_move_out(agent, glecma_hv(agent, buffer));
    if (*out_block != NULL) {
      glecma_block_to_flight(*out_block);
    }
  }
  return r;
}

GLECMA_BlockAnswer glecma_buffer_resize(GLECMA_Agent * agent, GLECMA_Handle buffer, uint64_t length,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_DataBlock * old = glecma_buffer_block(agent, glecma_hv(agent, buffer));
  if (old == NULL) {
    return GLECMA_BLOCK_REFUSED;
  }
  GLECMA_DataBlock * fresh = NULL;
  GLECMA_BlockAnswer answer = glecma_block_resize(agent, old, length,
      glecma_buffer_max_length(agent, glecma_hv(agent, buffer)), poll, &fresh, failure);
  if (fresh != NULL) {
    // The copy polled, so the buffer may have been detached under it.
    BufferTail * t = tail_of(agent, glecma_hv(agent, buffer));
    if (t->block == old) {
      t->block = fresh;
      glecma_block_let_go(old);
    } else {
      glecma_block_let_go(fresh);
    }
    glecma_block_release(old);
  }
  return answer;
}
