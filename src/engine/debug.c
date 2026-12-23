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
 * The engine's answers to the shared debugger model (runtime-core's `a/debug.h`): the calls about frames and sources
 * that a debugger asks of any engine. Child values, evaluation, variable writes, source replacement, break arming and
 * watches are not answered here (a call to one is runtime-core's GRCORE_ERR_UNSUPPORTED): no debugger is built in this
 * milestone, and each of those belongs to the tool that needs it.
 *
 * - A logical activation is one call of a function. Every resumption of a generator or async function is the same
 *   logical activation (the id is made from the suspended-frame cell's stable ID); any other script frame is its own,
 *   and its id is its place on the guest stack, so it is distinct from every other live frame of the context.
 * - The frames a proper tail call dropped from under a frame are counted in its header.
 * - A function is blackboxed when a tool asked for its unit record's number (seam.h).
 * - The outermost frame of an evaluation is one a tool marked before it re-entered (seam.h).
 * - The breakable locations of a registered source are the position-table rows of its unit tree that name a breakable
 *   kind, for each unit already bound in the current realm (a unit with no record has no function number to report,
 *   and is reported once it is bound).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "engine/engine.h"
#include "interp/seam.h"
#include "realm/realm.h"
#include "unit/frame.h"
#include "unit/records.h"
#include "unit/unit.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/a/continuation.h>
#include <ghoti.io/runtime-core/a/debug.h>
#include <ghoti.io/runtime-core/a/frame.h>
#include <ghoti.io/runtime-core/a/stack.h>
#include <ghoti.io/runtime-heap/id.h>

#include <stdint.h>
#include <string.h>

// The frame's slots when it is a script frame the interpreter pushed (not a compiled frame, not a native or boundary
// frame); NULL otherwise.
static const uint64_t * script_slots(const GRCORE_AbstractFrame * frame, size_t * out_index) {
  if (frame == NULL || frame->context == NULL || frame->native_base != 0) {
    return NULL;
  }
  GRCORE_Stack * stack = grcore_context_stack(frame->context);
  size_t count = grcore_stack_frame_count(stack);
  GRCORE_FrameKind kind;
  if (stack == NULL || frame->depth >= count || grcore_stack_frame_kind(stack, frame->frame, &kind) != GRCORE_OK ||
      kind != GRCORE_FRAME_GUEST || frame->slot_count < GLECMA_FRAME_HEADER_SLOTS) {
    return NULL;
  }
  const uint64_t * s = grcore_stack_slots(stack, frame->frame);
  if (s == NULL || glecma_frame_kind(s[GLECMA_FRAME_ARGUMENTS]) != GLECMA_FRAME_SCRIPT) {
    return NULL;
  }
  *out_index = count - 1u - frame->depth;
  return s;
}

static GRCORE_Result logical_activation(const GRCORE_AbstractFrame * frame, uint64_t * out_id) {
  size_t index = 0;
  const uint64_t * s = script_slots(frame, &index);
  if (s == NULL) {
    return GRCORE_ERR_UNSUPPORTED;
  }
  const GLECMA_Value cell = (GLECMA_Value)s[GLECMA_FRAME_COROUTINE];
  if (glecma_value_is_object(cell)) {
    GLECMA_Agent * agent = glecma_agent_of(frame->context);
    uint64_t id = 0;
    if (agent == NULL || grheap_id_of(agent->heap, glecma_value_cell(cell), &id) != GRHEAP_OK) {
      return GRCORE_ERR_OOM;
    }
    *out_id = (id << 1) | 1u;
    return GRCORE_OK;
  }
  *out_id = (uint64_t)index << 1;
  return GRCORE_OK;
}

static size_t elided_frames(const GRCORE_AbstractFrame * frame) {
  size_t index = 0;
  const uint64_t * s = script_slots(frame, &index);
  return s == NULL ? 0 : glecma_frame_elided(s[GLECMA_FRAME_ARGUMENTS]);
}

static bool blackboxed(const GRCORE_Context * context, GRCORE_EngineId engine, uint64_t function) {
  (void)engine;
  const GLECMA_Agent * agent = glecma_agent_of(context);
  return agent != NULL && glecma_debug_blackboxed(agent, function);
}

static bool evaluation_boundary(const GRCORE_AbstractFrame * frame) {
  size_t index = 0;
  if (script_slots(frame, &index) == NULL) {
    return false;
  }
  const GLECMA_Agent * agent = glecma_agent_of(frame->context);
  return agent != NULL && glecma_debug_evaluation_boundary(agent, (uint32_t)index);
}

typedef struct Collect {
  GLECMA_Agent * agent;
  GLECMA_Handle realm;
  uint32_t first, last;
  GRCORE_BreakLocation * out;
  size_t capacity;
  size_t count;
} Collect;

static GRCORE_Result collect_unit(Collect * c, const GLECMA_Unit * unit, uint32_t depth) {
  if (depth > 256u) {
    return GRCORE_ERR_LIMIT; // a tree this deep is not one the compiler makes (the nesting limit is far lower)
  }
  GLECMA_Handle record = GLECMA_NO_HANDLE;
  bool found = false;
  GLECMA_UnitRecordView view;
  if (glecma_unit_record_find(c->agent, c->realm, unit->identity, unit->ordinal, &record, &found, NULL) != GLECMA_OK) {
    return GRCORE_ERR_OOM; // with the unit left out, the list would look whole
  }
  if (found && glecma_unit_record_view(c->agent, record, &view) == GLECMA_OK) {
    for (uint32_t i = 0; i < unit->position_count; i++) {
      const GLECMA_Position * p = &unit->positions[i];
      if (p->kind == GLECMA_LOCATION_NONE || p->line < c->first || p->line > c->last) {
        continue;
      }
      if (c->count < c->capacity) {
        c->out[c->count].function = view.number;
        c->out[c->count].offset = p->offset;
        c->out[c->count].line = p->line;
        c->out[c->count].column = p->column + 1u;
      }
      c->count++;
    }
  }
  for (uint32_t i = 0; i < unit->constant_count; i++) {
    if (unit->constants[i].type == GLECMA_CONSTANT_UNIT) {
      const GRCORE_Result r = collect_unit(c, unit->constants[i].u.unit, depth + 1u);
      if (r != GRCORE_OK) {
        return r;
      }
    }
  }
  return GRCORE_OK;
}

static GRCORE_Result breakable_locations(const GRCORE_Context * context, GRCORE_EngineId engine, const char * source,
    uint32_t first_line, uint32_t last_line, GRCORE_BreakLocation * out, size_t capacity, size_t * out_count) {
  (void)engine;
  GLECMA_Agent * agent = glecma_agent_of(context);
  const GLECMA_Unit * root = agent == NULL ? NULL : glecma_debug_source_find(agent, source);
  if (root == NULL) {
    return GRCORE_ERR_INVALID;
  }
  Collect c = {agent, GLECMA_NO_HANDLE, first_line, last_line, out, capacity, 0};
  if (glecma_scope_open(agent, NULL) != GLECMA_OK) {
    return GRCORE_ERR_OOM;
  }
  GRCORE_Result result = GRCORE_OK;
  if (glecma_realm_current(agent, &c.realm, NULL) != GLECMA_OK) {
    result = GRCORE_ERR_OOM;
  } else if (c.realm == GLECMA_NO_HANDLE) {
    result = GRCORE_ERR_INVALID; // no current realm: nothing is bound
  } else {
    result = collect_unit(&c, root, 0);
  }
  (void)glecma_scope_close(agent);
  *out_count = c.count;
  return result;
}

const GRCORE_DebugInterface glecma_engine_debug = GRCORE_DEBUG_INTERFACE_INIT(
    .breakable_locations = breakable_locations,
    .logical_activation = logical_activation,
    .elided_frames = elided_frames,
    .blackboxed = blackboxed,
    .evaluation_boundary = evaluation_boundary);
