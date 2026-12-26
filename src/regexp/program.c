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
 * Patterns of RegExp: what a literal's check and a compile at run time share (documentation/design.md, "Regular expression
 * literals").
 */

#include "regexp/program.h"

#include "agent/agent_internal.h"

#include <ghoti.io/runtime-heap/heap.h>

bool glecma_regexp_flag_add(uint32_t * bits, uint32_t unit) {
  static const char letters[] = "dgimsuvy"; // the order of the bits
  uint32_t bit = 0;
  for (unsigned i = 0; i < sizeof(letters) - 1u; i++) {
    if (unit == (uint32_t)letters[i]) {
      bit = 1u << i;
    }
  }
  const uint32_t with = *bits | bit;
  const uint32_t unicode = GLECMA_REGEXP_UNICODE | GLECMA_REGEXP_UNICODE_SETS;
  if (bit == 0 || (*bits & bit) != 0 || (with & unicode) == unicode) {
    return false;
  }
  *bits = with;
  return true;
}

uint32_t glecma_regexp_options(uint32_t bits) {
  uint32_t options = GRX_OPT_UTF16;
  options |= (bits & GLECMA_REGEXP_IGNORE_CASE) != 0 ? (uint32_t)GRX_OPT_CASELESS : 0u;
  options |= (bits & GLECMA_REGEXP_MULTILINE) != 0 ? (uint32_t)GRX_OPT_MULTILINE : 0u;
  options |= (bits & GLECMA_REGEXP_DOT_ALL) != 0 ? (uint32_t)GRX_OPT_DOTALL : 0u;
  options |= (bits & GLECMA_REGEXP_UNICODE) != 0 ? (uint32_t)GRX_OPT_UTF : 0u;
  options |= (bits & GLECMA_REGEXP_UNICODE_SETS) != 0 ? (uint32_t)(GRX_OPT_UTF | GRX_OPT_UNICODE_SETS) : 0u;
  return options;
}

/* ---- The program's cell ---------------------------------------------------------------------------------------------- */

static void program_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_RegexpProgram * p = payload;
  grheap_trace_word(tracer, &p->source);
  grheap_trace_word(tracer, &p->names);
}

// The run reads nothing of the regex when it is destroyed (regex's run.h), and each was made with the context's allocator, which
// a destroy hook may use.
static void program_destroy(void * payload) {
  GLECMA_RegexpProgram * p = payload;
  grx_run_destroy(p->idle);
  grx_regex_free(p->regex);
  p->idle = NULL;
  p->regex = NULL;
}

// No form `regex` owns is stored: the copy an image takes has neither pointer.
static GRHEAP_Result program_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)writer;
  GLECMA_RegexpProgram * p = payload;
  p->regex = NULL;
  p->idle = NULL;
  return GRHEAP_OK;
}

// A restore hook may not allocate, so the program stays empty and the first use compiles it. An image that names a pointer all the
// same is not one this engine wrote.
static GRHEAP_Result program_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)reader;
  (void)user;
  GLECMA_RegexpProgram * p = payload;
  size_t size = 0;
  const bool whole = grheap_size_of(grheap_heap_get(context), payload, &size) == GRHEAP_OK && size == sizeof(*p);
  const bool empty = whole && p->regex == NULL && p->idle == NULL;
  p->regex = NULL;
  p->idle = NULL;
  return empty ? GRHEAP_OK : GRHEAP_ERR_INVALID;
}

static const GRHEAP_Type program_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript regexp program", sizeof(GLECMA_RegexpProgram),
    program_trace, program_destroy, NULL, program_snapshot, program_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_regexp_program_type(void) {
  return &program_type;
}

GLECMA_RegexpProgram * glecma_regexp_program_of(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return grheap_type_of(agent->heap, cell) == &program_type ? cell : NULL;
}

/* ---- The match cell -------------------------------------------------------------------------------------------------- */

static void match_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_RegexpMatch * m = payload;
  grheap_trace_word(tracer, &m->program);
  grheap_trace_word(tracer, &m->subject);
}

// A run reads nothing of its regex when it is destroyed, so a program and its match may die in one collection in either order.
static void match_destroy(void * payload) {
  GLECMA_RegexpMatch * m = payload;
  grx_run_destroy(m->run);
  m->run = NULL;
}

static GRHEAP_Result match_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)writer;
  GLECMA_RegexpMatch * m = payload;
  m->run = NULL;
  return GRHEAP_OK;
}

static GRHEAP_Result match_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)reader;
  (void)user;
  GLECMA_RegexpMatch * m = payload;
  size_t size = 0;
  const bool whole = grheap_size_of(grheap_heap_get(context), payload, &size) == GRHEAP_OK && size >= sizeof(*m) &&
      m->groups < (UINT32_MAX - sizeof(*m)) / (2u * sizeof(uint32_t)) - 1u && size == glecma_regexp_match_size(m->groups);
  const bool empty = whole && m->run == NULL;
  m->run = NULL;
  return empty ? GRHEAP_OK : GRHEAP_ERR_INVALID;
}

static const GRHEAP_Type match_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript regexp match", sizeof(GLECMA_RegexpMatch),
    match_trace, match_destroy, NULL, match_snapshot, match_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_regexp_match_type(void) {
  return &match_type;
}

GLECMA_RegexpMatch * glecma_regexp_match_of(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return grheap_type_of(agent->heap, cell) == &match_type ? cell : NULL;
}
