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

#include "interp/seam.h"

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "unit/records.h"
#include "value/value.h"

#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/roots.h>

#include <string.h>

typedef struct {
  uint32_t offset;
  uint32_t kinds;
  uint64_t hits;
} PatchRow;

/* The copy of one unit's stream. The unit is held, so its address names it for as long as the copy lives. */
typedef struct {
  GLECMA_Unit * unit;
  uint8_t * copy;
  PatchRow * rows;
  uint32_t row_count, row_capacity;
} UnitCopy;

typedef struct {
  uint32_t record;
  uint32_t offset;
  uint64_t count;
} CountRow;

typedef struct {
  uint32_t depth;
  uint32_t record;
  uint32_t count;
  GLECMA_Value * values;
} SideEntry;

typedef struct DebugSource {
  char * name;
  GLECMA_Unit * unit; ///< Counted; the root of the source's tree of units.
} DebugSource;

struct GLECMA_Seam {
  UnitCopy * copies;
  uint32_t copy_count, copy_capacity;
  uint32_t actions;
  CountRow * counts;
  uint32_t count_rows, count_capacity;
  bool attached;
  bool root_registered;
  uint64_t budget, bytes, refused, copies_taken;
  SideEntry * side;
  uint32_t side_count, side_capacity;
  /* What the descriptor's debugger calls read: sources a tool registered, the functions it asked to step over, and the
   * frames that begin one of its evaluations. */
  DebugSource * sources;
  uint32_t source_count, source_capacity;
  uint64_t * blackbox;
  uint32_t blackbox_count, blackbox_capacity;
  uint32_t * marks;
  uint32_t mark_count, mark_capacity;
};

/* ---- The state ------------------------------------------------------------------------------ */

static void side_enumerate(GRCORE_Context * context, void * value, const GRCORE_RootVisitor * visitor) {
  (void)context;
  const GLECMA_Seam * seam = value;
  if (visitor->slot == NULL) {
    return;
  }
  for (uint32_t i = 0; i < seam->side_count; i++) {
    for (uint32_t j = 0; j < seam->side[i].count; j++) {
      visitor->slot(visitor->user, &seam->side[i].values[j]);
    }
  }
}

static const GRCORE_RootSource side_root_source =
    GRCORE_ROOT_SOURCE_INIT_CODEC("lang-ecmascript debugger side stack", side_enumerate, &glecma_value_codec);

static GLECMA_Seam * seam_of(GLECMA_Agent * agent) {
  if (agent->seam == NULL) {
    agent->seam = gcu_allocator_calloc(agent->allocator, 1, sizeof(GLECMA_Seam));
  }
  return agent->seam;
}

static GLECMA_Result refused_memory(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  return glecma_agent_alloc_failed(agent->context, grcore_context_memory_refusals(agent->context), failure);
}

static GLECMA_Result invalid(GLECMA_Failure * failure, const char * message) {
  glecma_failure_set(failure, GLECMA_ERR_INVALID, message, NULL, NULL, 0, NULL);
  return GLECMA_ERR_INVALID;
}

void glecma_seam_release(GLECMA_Agent * agent) {
  GLECMA_Seam * seam = agent->seam;
  if (seam == NULL) {
    return;
  }
  if (seam->root_registered) {
    (void)grcore_context_remove_root_source(agent->context, &side_root_source, seam);
  }
  for (uint32_t i = 0; i < seam->copy_count; i++) {
    gcu_allocator_free(agent->allocator, seam->copies[i].copy);
    gcu_allocator_free(agent->allocator, seam->copies[i].rows);
    glecma_unit_release(seam->copies[i].unit);
  }
  for (uint32_t i = 0; i < seam->side_capacity; i++) {
    gcu_allocator_free(agent->allocator, seam->side[i].values);
  }
  for (uint32_t i = 0; i < seam->source_count; i++) {
    gcu_allocator_free(agent->allocator, seam->sources[i].name);
    glecma_unit_release(seam->sources[i].unit);
  }
  gcu_allocator_free(agent->allocator, seam->sources);
  gcu_allocator_free(agent->allocator, seam->blackbox);
  gcu_allocator_free(agent->allocator, seam->marks);
  gcu_allocator_free(agent->allocator, seam->copies);
  gcu_allocator_free(agent->allocator, seam->counts);
  gcu_allocator_free(agent->allocator, seam->side);
  gcu_allocator_free(agent->allocator, seam);
  agent->seam = NULL;
}

/* ---- Patches -------------------------------------------------------------------------------- */

static GLECMA_Unit * unit_of(const GLECMA_Agent * agent, GLECMA_Handle record) {
  GLECMA_UnitRecordView view;
  if (glecma_unit_record_view(agent, record, &view) != GLECMA_OK) {
    return NULL;
  }
  return view.unit;
}

static bool starts_instruction(const GLECMA_Unit * unit, uint32_t offset) {
  uint32_t pc = 0;
  while (pc < offset) {
    GLECMA_Instruction in;
    if (!glecma_decode(unit->bytes, unit->code_size, pc, &in)) {
      return false;
    }
    pc += in.length;
  }
  return pc == offset && offset < unit->code_size;
}

static UnitCopy * copy_of(const GLECMA_Seam * seam, const GLECMA_Unit * unit) {
  for (uint32_t i = 0; seam != NULL && i < seam->copy_count; i++) {
    if (seam->copies[i].unit == unit) {
      return &seam->copies[i];
    }
  }
  return NULL;
}

GLECMA_Result glecma_patch_set(GLECMA_Agent * agent, GLECMA_Handle record, uint32_t offset, GLECMA_PatchKind kind,
    GLECMA_Failure * failure) {
  GLECMA_Unit * unit = unit_of(agent, record);
  if (unit == NULL || (kind != GLECMA_PATCH_BREAK && kind != GLECMA_PATCH_PROBE)) {
    return invalid(failure, "Not a unit record that holds a unit, or not a patch kind");
  }
  if (kind == GLECMA_PATCH_BREAK && unit->privileged != 0) {
    return invalid(failure, "A privileged unit has no breakable location: a break patch is refused");
  }
  if (!starts_instruction(unit, offset)) {
    return invalid(failure, "The offset starts no instruction of the unit");
  }
  GLECMA_Seam * seam = seam_of(agent);
  if (seam == NULL) {
    return refused_memory(agent, failure);
  }
  UnitCopy * c = copy_of(seam, unit);
  if (c == NULL) {
    if (seam->copy_count == seam->copy_capacity) {
      uint32_t capacity = seam->copy_capacity != 0 ? seam->copy_capacity * 2u : 4u;
      UnitCopy * grown = gcu_allocator_realloc(agent->allocator, seam->copies, capacity * sizeof(*grown));
      if (grown == NULL) {
        return refused_memory(agent, failure);
      }
      seam->copies = grown;
      seam->copy_capacity = capacity;
    }
    uint8_t * bytes = gcu_allocator_calloc(agent->allocator, 1, unit->code_size);
    if (bytes == NULL) {
      return refused_memory(agent, failure);
    }
    memcpy(bytes, unit->bytes, unit->code_size);
    c = &seam->copies[seam->copy_count++];
    memset(c, 0, sizeof(*c));
    c->unit = glecma_unit_retain(unit);
    c->copy = bytes;
  }
  PatchRow * row = NULL;
  for (uint32_t i = 0; i < c->row_count; i++) {
    if (c->rows[i].offset == offset) {
      row = &c->rows[i];
    }
  }
  if (row == NULL) {
    if (c->row_count == c->row_capacity) {
      uint32_t capacity = c->row_capacity != 0 ? c->row_capacity * 2u : 8u;
      PatchRow * grown = gcu_allocator_realloc(agent->allocator, c->rows, capacity * sizeof(*grown));
      if (grown == NULL) {
        if (c->row_count == 0) { /* the copy was made for this patch: take it back */
          gcu_allocator_free(agent->allocator, c->copy);
          glecma_unit_release(c->unit);
          *c = seam->copies[--seam->copy_count];
        }
        return refused_memory(agent, failure);
      }
      c->rows = grown;
      c->row_capacity = capacity;
    }
    row = &c->rows[c->row_count++];
    row->offset = offset;
    row->kinds = 0;
    row->hits = 0;
  }
  row->kinds |= (uint32_t)kind;
  c->copy[offset] = (uint8_t)GLECMA_OP_Break;
  return GLECMA_OK;
}

GLECMA_Result glecma_patch_clear(GLECMA_Agent * agent, GLECMA_Handle record, uint32_t offset, GLECMA_PatchKind kind,
    GLECMA_Failure * failure) {
  GLECMA_Unit * unit = unit_of(agent, record);
  UnitCopy * c = unit == NULL ? NULL : copy_of(agent->seam, unit);
  if (c == NULL) {
    return invalid(failure, "No patch of the unit's stream");
  }
  for (uint32_t i = 0; i < c->row_count; i++) {
    PatchRow * row = &c->rows[i];
    if (row->offset != offset || (row->kinds & (uint32_t)kind) == 0) {
      continue;
    }
    row->kinds &= ~(uint32_t)kind;
    if (row->kinds == 0) {
      c->copy[offset] = unit->bytes[offset];
      c->rows[i] = c->rows[--c->row_count];
    }
    if (c->row_count == 0) {
      GLECMA_Seam * seam = agent->seam;
      gcu_allocator_free(agent->allocator, c->copy);
      gcu_allocator_free(agent->allocator, c->rows);
      glecma_unit_release(c->unit);
      *c = seam->copies[--seam->copy_count];
    }
    return GLECMA_OK;
  }
  return invalid(failure, "No patch of that kind at the offset");
}

uint32_t glecma_patch_count(const GLECMA_Agent * agent, GLECMA_Handle record) {
  const UnitCopy * c = copy_of(agent->seam, unit_of(agent, record));
  return c == NULL ? 0 : c->row_count;
}

const uint8_t * glecma_patch_copy(const GLECMA_Agent * agent, GLECMA_Handle record) {
  const UnitCopy * c = copy_of(agent->seam, unit_of(agent, record));
  return c == NULL ? NULL : c->copy;
}

uint64_t glecma_patch_probe_hits(const GLECMA_Agent * agent, GLECMA_Handle record, uint32_t offset) {
  const UnitCopy * c = copy_of(agent->seam, unit_of(agent, record));
  for (uint32_t i = 0; c != NULL && i < c->row_count; i++) {
    if (c->rows[i].offset == offset) {
      return c->rows[i].hits;
    }
  }
  return 0;
}

const uint8_t * glecma_seam_stream(const GLECMA_Seam * seam, const GLECMA_Unit * unit) {
  const UnitCopy * c = copy_of(seam, unit);
  return c == NULL ? NULL : c->copy;
}

uint32_t glecma_seam_kinds(const GLECMA_Seam * seam, const GLECMA_Unit * unit, uint32_t offset) {
  const UnitCopy * c = copy_of(seam, unit);
  for (uint32_t i = 0; c != NULL && i < c->row_count; i++) {
    if (c->rows[i].offset == offset) {
      return c->rows[i].kinds;
    }
  }
  return 0;
}

void glecma_seam_probe_hit(GLECMA_Seam * seam, const GLECMA_Unit * unit, uint32_t offset) {
  UnitCopy * c = (UnitCopy *)copy_of(seam, unit);
  for (uint32_t i = 0; c != NULL && i < c->row_count; i++) {
    if (c->rows[i].offset == offset) {
      c->rows[i].hits++;
      return;
    }
  }
}

/* ---- The dispatch mode ---------------------------------------------------------------------- */

GLECMA_Result glecma_dispatch_set_actions(GLECMA_Agent * agent, uint32_t actions, GLECMA_Failure * failure) {
  if ((actions & ~(uint32_t)(GLECMA_ACTION_STEP_POLL | GLECMA_ACTION_COUNT)) != 0) {
    return invalid(failure, "Not a dispatch action");
  }
  GLECMA_Seam * seam = actions == 0 ? agent->seam : seam_of(agent);
  if (seam == NULL) {
    return actions == 0 ? GLECMA_OK : refused_memory(agent, failure);
  }
  seam->actions = actions;
  return GLECMA_OK;
}

uint32_t glecma_dispatch_actions(const GLECMA_Agent * agent) {
  return agent->seam == NULL ? 0 : agent->seam->actions;
}

uint32_t glecma_seam_actions(const GLECMA_Seam * seam) {
  return seam == NULL ? 0 : seam->actions;
}

uint64_t glecma_dispatch_block_count(const GLECMA_Agent * agent, uint32_t record, uint32_t offset) {
  const GLECMA_Seam * seam = agent->seam;
  for (uint32_t i = 0; seam != NULL && i < seam->count_rows; i++) {
    if (seam->counts[i].record == record && seam->counts[i].offset == offset) {
      return seam->counts[i].count;
    }
  }
  return 0;
}

bool glecma_seam_count_block(GLECMA_Agent * agent, uint32_t record, uint32_t offset) {
  GLECMA_Seam * seam = agent->seam;
  for (uint32_t i = 0; i < seam->count_rows; i++) {
    if (seam->counts[i].record == record && seam->counts[i].offset == offset) {
      seam->counts[i].count++;
      return true;
    }
  }
  if (seam->count_rows == seam->count_capacity) {
    uint32_t capacity = seam->count_capacity != 0 ? seam->count_capacity * 2u : 16u;
    CountRow * grown = gcu_allocator_realloc(agent->allocator, seam->counts, capacity * sizeof(*grown));
    if (grown == NULL) {
      return false;
    }
    seam->counts = grown;
    seam->count_capacity = capacity;
  }
  seam->counts[seam->count_rows++] = (CountRow){record, offset, 1};
  return true;
}

/* ---- The side stack ------------------------------------------------------------------------- */

GLECMA_Result glecma_sidestack_attach(GLECMA_Agent * agent, uint64_t budget_bytes, GLECMA_Failure * failure) {
  GLECMA_Seam * seam = seam_of(agent);
  if (seam == NULL) {
    return refused_memory(agent, failure);
  }
  if (!seam->root_registered) {
    if (grcore_context_add_root_source(agent->context, &side_root_source, seam) != GRCORE_OK) {
      return refused_memory(agent, failure);
    }
    seam->root_registered = true;
  }
  seam->attached = true;
  seam->budget = budget_bytes;
  seam->refused = 0;
  seam->copies_taken = 0;
  return GLECMA_OK;
}

void glecma_sidestack_detach(GLECMA_Agent * agent) {
  GLECMA_Seam * seam = agent->seam;
  if (seam == NULL) {
    return;
  }
  seam->attached = false;
  glecma_seam_side_truncate(seam, 0);
  for (uint32_t i = 0; i < seam->side_capacity; i++) {
    gcu_allocator_free(agent->allocator, seam->side[i].values);
    seam->side[i].values = NULL;
  }
}

bool glecma_sidestack_attached(const GLECMA_Agent * agent) {
  return agent->seam != NULL && agent->seam->attached;
}

bool glecma_seam_attached(const GLECMA_Seam * seam) {
  return seam != NULL && seam->attached;
}

uint64_t glecma_sidestack_bytes(const GLECMA_Agent * agent) {
  return agent->seam == NULL ? 0 : agent->seam->bytes;
}

uint64_t glecma_sidestack_refused(const GLECMA_Agent * agent) {
  return agent->seam == NULL ? 0 : agent->seam->refused;
}

uint64_t glecma_sidestack_copies(const GLECMA_Agent * agent) {
  return agent->seam == NULL ? 0 : agent->seam->copies_taken;
}

void glecma_seam_side_truncate(GLECMA_Seam * seam, uint32_t depth) {
  while (seam != NULL && seam->side_count != 0 && seam->side[seam->side_count - 1u].depth >= depth) {
    SideEntry * e = &seam->side[--seam->side_count];
    seam->bytes -= (uint64_t)e->count * sizeof(GLECMA_Value);
    e->count = 0; // the buffer stays for the next copy; detaching and the agent's end free it
  }
}

bool glecma_seam_side_push(GLECMA_Agent * agent, uint32_t depth, uint32_t record, const GLECMA_Value * values,
    uint32_t count) {
  GLECMA_Seam * seam = agent->seam;
  const uint64_t bytes = (uint64_t)count * sizeof(GLECMA_Value);
  if (seam == NULL || !seam->attached) {
    return false;
  }
  if (seam->bytes + bytes > seam->budget) {
    seam->refused++;
    return false;
  }
  if (seam->side_count == seam->side_capacity) {
    uint32_t capacity = seam->side_capacity != 0 ? seam->side_capacity * 2u : 16u;
    SideEntry * grown = gcu_allocator_realloc(agent->allocator, seam->side, capacity * sizeof(*grown));
    if (grown == NULL) {
      seam->refused++;
      return false;
    }
    memset(grown + seam->side_capacity, 0, (capacity - seam->side_capacity) * sizeof(*grown));
    seam->side = grown;
    seam->side_capacity = capacity;
  }
  SideEntry * e = &seam->side[seam->side_count];
  GLECMA_Value * copy = gcu_allocator_realloc(agent->allocator, e->values, (count == 0 ? 1u : count) * sizeof(*copy));
  if (copy == NULL) {
    seam->refused++;
    return false;
  }
  if (count != 0) {
    memcpy(copy, values, (size_t)count * sizeof(*copy));
  }
  e->values = copy;
  e->depth = depth;
  e->record = record;
  e->count = count;
  seam->side_count++;
  seam->bytes += bytes;
  seam->copies_taken++;
  return true;
}

bool glecma_seam_side_find(const GLECMA_Seam * seam, uint32_t depth, uint32_t record, const GLECMA_Value ** values,
    uint32_t * count) {
  for (uint32_t i = 0; seam != NULL && i < seam->side_count; i++) {
    if (seam->side[i].depth == depth && seam->side[i].record == record) {
      *values = seam->side[i].values;
      *count = seam->side[i].count;
      return true;
    }
  }
  return false;
}

/* ---- What the descriptor's debugger calls read ------------------------------------------------ */

// The array with room for one more element (the same pointer when it has room), or NULL when memory is refused.
static void * grown(GLECMA_Agent * agent, void * array, uint32_t * capacity, uint32_t count, size_t element) {
  if (count < *capacity) {
    return array;
  }
  uint32_t want = *capacity == 0 ? 4u : *capacity * 2u;
  void * bigger = gcu_allocator_realloc(agent->allocator, array, (size_t)want * element);
  if (bigger != NULL) {
    *capacity = want;
  }
  return bigger;
}

GLECMA_Result glecma_debug_source_add(GLECMA_Agent * agent, const char * name, GLECMA_Unit * unit,
    GLECMA_Failure * failure) {
  if (name == NULL || unit == NULL || unit->code == NULL) {
    return invalid(failure, "a source needs a name and a sealed unit");
  }
  GLECMA_Seam * seam = seam_of(agent);
  if (seam == NULL) {
    return refused_memory(agent, failure);
  }
  size_t length = strlen(name) + 1u;
  char * copy = gcu_allocator_calloc(agent->allocator, 1, length);
  if (copy == NULL) {
    return refused_memory(agent, failure);
  }
  memcpy(copy, name, length);
  for (uint32_t i = 0; i < seam->source_count; i++) {
    if (strcmp(seam->sources[i].name, name) == 0) { // the same name again replaces the unit
      glecma_unit_release(seam->sources[i].unit);
      seam->sources[i].unit = glecma_unit_retain(unit);
      gcu_allocator_free(agent->allocator, copy);
      return GLECMA_OK;
    }
  }
  DebugSource * sources = grown(agent, seam->sources, &seam->source_capacity, seam->source_count, sizeof(*sources));
  if (sources == NULL) {
    gcu_allocator_free(agent->allocator, copy);
    return refused_memory(agent, failure);
  }
  seam->sources = sources;
  seam->sources[seam->source_count].name = copy;
  seam->sources[seam->source_count].unit = glecma_unit_retain(unit);
  seam->source_count++;
  return GLECMA_OK;
}

const GLECMA_Unit * glecma_debug_source_find(const GLECMA_Agent * agent, const char * name) {
  const GLECMA_Seam * seam = agent->seam;
  for (uint32_t i = 0; seam != NULL && i < seam->source_count; i++) {
    if (strcmp(seam->sources[i].name, name) == 0) {
      return seam->sources[i].unit;
    }
  }
  return NULL;
}

GLECMA_Result glecma_debug_blackbox_set(GLECMA_Agent * agent, uint64_t record_number, bool on,
    GLECMA_Failure * failure) {
  GLECMA_Seam * seam = seam_of(agent);
  if (seam == NULL) {
    return refused_memory(agent, failure);
  }
  for (uint32_t i = 0; i < seam->blackbox_count; i++) {
    if (seam->blackbox[i] == record_number) {
      if (!on) {
        seam->blackbox[i] = seam->blackbox[--seam->blackbox_count];
      }
      return GLECMA_OK;
    }
  }
  if (!on) {
    return GLECMA_OK;
  }
  uint64_t * rows = grown(agent, seam->blackbox, &seam->blackbox_capacity, seam->blackbox_count, sizeof(*rows));
  if (rows == NULL) {
    return refused_memory(agent, failure);
  }
  seam->blackbox = rows;
  seam->blackbox[seam->blackbox_count++] = record_number;
  return GLECMA_OK;
}

bool glecma_debug_blackboxed(const GLECMA_Agent * agent, uint64_t record_number) {
  const GLECMA_Seam * seam = agent->seam;
  for (uint32_t i = 0; seam != NULL && i < seam->blackbox_count; i++) {
    if (seam->blackbox[i] == record_number) {
      return true;
    }
  }
  return false;
}

GLECMA_Result glecma_debug_evaluation_enter(GLECMA_Agent * agent, uint32_t frame_index, GLECMA_Failure * failure) {
  GLECMA_Seam * seam = seam_of(agent);
  if (seam == NULL) {
    return refused_memory(agent, failure);
  }
  uint32_t * rows = grown(agent, seam->marks, &seam->mark_capacity, seam->mark_count, sizeof(*rows));
  if (rows == NULL) {
    return refused_memory(agent, failure);
  }
  seam->marks = rows;
  seam->marks[seam->mark_count++] = frame_index;
  return GLECMA_OK;
}

void glecma_debug_evaluation_leave(GLECMA_Agent * agent) {
  if (agent->seam != NULL && agent->seam->mark_count != 0) {
    agent->seam->mark_count--;
  }
}

bool glecma_debug_evaluation_boundary(const GLECMA_Agent * agent, uint32_t frame_index) {
  const GLECMA_Seam * seam = agent->seam;
  for (uint32_t i = 0; seam != NULL && i < seam->mark_count; i++) {
    if (seam->marks[i] == frame_index) {
      return true;
    }
  }
  return false;
}
