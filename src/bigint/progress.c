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
 * The progress object of an incremental kernel (bigint/progress.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "bigint/progress.h"

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"

_Static_assert(sizeof(GLECMA_Progress) % 8u == 0 && sizeof(GMATH_IntJob) % 8u == 0, "the tail is 8-aligned");

static void progress_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Progress * p = payload;
  grheap_trace_word(tracer, &p->out);
  grheap_trace_word(tracer, &p->source);
}

// Two value words and plain data: an image of a run paused inside a long operation needs nothing named.
static GRHEAP_Result progress_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result progress_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type progress_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript kernel progress",
    sizeof(GLECMA_Progress), progress_trace, NULL, NULL, progress_snapshot, progress_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_progress_type(void) {
  return &progress_type;
}

GLECMA_Result glecma_progress_new(GLECMA_Agent * agent, bool job, uint64_t scratch, uint64_t bytes,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure) {
  const uint64_t job_bytes = job ? sizeof(GMATH_IntJob) : 0u;
  scratch += scratch & 1u; // the bytes after it are 8-aligned
  const uint64_t room = (uint64_t)(SIZE_MAX / 2u) - sizeof(GLECMA_Progress);
  if (scratch > (room - job_bytes) / sizeof(GMATH_Limb) || bytes > room - job_bytes - scratch * sizeof(GMATH_Limb)) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "The operation needs more memory than the target addresses", NULL, NULL,
        0, NULL);
    return GLECMA_ERR_OOM;
  }
  GLECMA_Handle handle;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, &progress_type,
      sizeof(GLECMA_Progress) + (size_t)(job_bytes + scratch * sizeof(GMATH_Limb) + bytes), &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Progress * p = cell; // the heap gives it zeroed
  p->job = job_bytes;
  p->scratch = scratch;
  p->bytes = bytes;
  glecma_store(agent, p, &p->out, GLECMA_UNDEFINED);
  glecma_store(agent, p, &p->source, GLECMA_UNDEFINED);
  (void)glecma_handle_set(agent, handle, glecma_value_from_cell(GLECMA_TAG_OBJECT, p));
  *out_handle = handle;
  return GLECMA_OK;
}

GLECMA_Progress * glecma_progress_of(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return grheap_type_of(agent->heap, cell) == &progress_type ? cell : NULL;
}

void glecma_progress_set_out(GLECMA_Agent * agent, GLECMA_Progress * p, GLECMA_Value v) {
  glecma_store(agent, p, &p->out, v);
}

void glecma_progress_set_source(GLECMA_Agent * agent, GLECMA_Progress * p, GLECMA_Value v) {
  glecma_store(agent, p, &p->source, v);
}
