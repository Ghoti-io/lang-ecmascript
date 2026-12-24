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
 * The weak cell of WeakRef and the kept objects (collection/weak_ref.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "collection/weak_ref.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"

#include <ghoti.io/runtime-heap/weak.h>

#include <stddef.h>

static GRHEAP_Result no_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GLECMA_Value word_in(const GLECMA_Agent * agent, GLECMA_Handle handle) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, handle, &v);
  return v;
}

/* The turns of one agent say nothing in another. */
static GRHEAP_Result ref_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)context;
  (void)reader;
  (void)user;
  ((GLECMA_WeakRef *)payload)->kept_turn = 0;
  return GRHEAP_OK;
}

static const GRHEAP_WeakSpec ref_weak = {GRHEAP_WEAK_CELL, offsetof(GLECMA_WeakRef, target), 0, 0, true, NULL};

static const GRHEAP_Type ref_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript weak ref", sizeof(GLECMA_WeakRef), NULL, NULL, &ref_weak,
    no_snapshot, ref_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_weak_ref_type(void) {
  return &ref_type;
}

GLECMA_Result glecma_weak_ref_new(GLECMA_Agent * agent, GLECMA_Handle target, GLECMA_Handle * out_ref, GLECMA_Failure * failure) {
  GLECMA_Handle made;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &made, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, &ref_type, sizeof(GLECMA_WeakRef), &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  glecma_store(agent, cell, &((GLECMA_WeakRef *)cell)->target, word_in(agent, target));
  (void)glecma_handle_set(agent, made, glecma_value_from_cell(GLECMA_TAG_OBJECT, cell));
  *out_ref = made;
  return GLECMA_OK;
}

/* The words of a cell of the kept objects: one of them, and the cell of the one before it. */
enum { KEPT_TARGET, KEPT_BEFORE, KEPT_WORDS };

GLECMA_Result glecma_weak_ref_read(GLECMA_Agent * agent, GLECMA_Handle ref, GLECMA_Handle out, GLECMA_Failure * failure) {
  const GLECMA_WeakRef * cell = glecma_value_cell(word_in(agent, ref));
  const GLECMA_Value target = grheap_weak_read_word(agent->heap, cell, &cell->target);
  (void)glecma_handle_set(agent, out, target == 0 ? GLECMA_UNDEFINED : target); // held from here on: what follows may collect
  if (target == 0 || cell->kept_turn == agent->kept_turn) {
    return GLECMA_OK;
  }
  GLECMA_Handle kept;
  const GLECMA_Result r = glecma_slots_new(agent, KEPT_WORDS, &kept, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  (void)glecma_slots_set(agent, kept, KEPT_TARGET, word_in(agent, out));
  (void)glecma_slots_set(agent, kept, KEPT_BEFORE, agent->roots[GLECMA_ROOT_KEPT_ALIVE]);
  (void)glecma_agent_set_root(agent, GLECMA_ROOT_KEPT_ALIVE, word_in(agent, kept));
  ((GLECMA_WeakRef *)glecma_value_cell(word_in(agent, ref)))->kept_turn = agent->kept_turn;
  glecma_handle_drop_last(agent);
  return GLECMA_OK;
}
