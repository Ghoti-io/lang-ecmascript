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
 * The engine descriptor and its registration with a runtime-core context.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/engine.h>

#include "core/core_internal.h"
#include "engine/engine.h"
#include "interp/coroutine.h"
#include "interp/interp.h"
#include "unit/frame.h"
#include "unit/unit.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/a/collector.h>
#include <ghoti.io/runtime-core/a/continuation.h>
#include <ghoti.io/runtime-core/a/frame.h>
#include <ghoti.io/runtime-core/a/stack.h>
#include <ghoti.io/runtime-core/libver.h>
#include <ghoti.io/runtime-heap/core.h>
#include <ghoti.io/runtime-heap/libver.h>

#include <stddef.h>
#include <stdint.h>

// The frame callbacks. A script frame's header is documented in unit/frame.h:
// the first six slots are values, then the raw operation, argument, record
// number and unit-pointer words, then the unit's own slots, each a value or
// raw as the unit's slot table says. A frame of any other kind (a boundary
// record) is runtime-core's, and its slots are raw to this engine.
static GRCORE_SlotKind glecma_slot_kind(const GRCORE_AbstractFrame * frame, size_t index) {
  if (frame == NULL || frame->context == NULL) {
    return GRCORE_SLOT_RAW;
  }
  const GRCORE_Stack * stack = grcore_context_stack(frame->context);
  GRCORE_FrameKind kind;
  if (grcore_stack_frame_kind(stack, frame->frame, &kind) != GRCORE_OK || kind != GRCORE_FRAME_GUEST ||
      frame->slot_count < GLECMA_FRAME_HEADER_SLOTS) {
    return GRCORE_SLOT_RAW;
  }
  if (index < GLECMA_FRAME_OPERATION) {
    return GRCORE_SLOT_VALUE;
  }
  if (index < GLECMA_FRAME_HEADER_SLOTS) {
    return GRCORE_SLOT_RAW;
  }
  uint64_t word = 0;
  if (grcore_stack_slot_get(stack, frame->frame, GLECMA_FRAME_UNIT, &word) != GRCORE_OK || word == 0) {
    return GRCORE_SLOT_RAW;
  }
  const GLECMA_Unit * unit = (const GLECMA_Unit *)(uintptr_t)word;
  size_t i = index - GLECMA_FRAME_HEADER_SLOTS;
  return i < unit->slot_count && unit->slot_types[i] == GLECMA_SLOT_VALUE ? GRCORE_SLOT_VALUE : GRCORE_SLOT_RAW;
}

// The unwinder pops a frame it abandons: the frame's counted hold on its unit
// goes with it. The word is cleared so a second release cannot happen.
static void glecma_frame_unwind(GRCORE_Context * context, const GRCORE_AbstractFrame * frame) {
  GRCORE_Stack * stack = grcore_context_stack(context);
  GRCORE_FrameKind kind;
  if (grcore_stack_frame_kind(stack, frame->frame, &kind) != GRCORE_OK || kind != GRCORE_FRAME_GUEST ||
      frame->slot_count < GLECMA_FRAME_HEADER_SLOTS) {
    return;
  }
  uint64_t * slots = grcore_stack_slots(stack, frame->frame);
  // A generator or async function whose frame is abandoned is over: nothing resumes it.
  if (slots != NULL && glecma_value_is_object((GLECMA_Value)slots[GLECMA_FRAME_COROUTINE])) {
    glecma_coroutine_finish(grheap_heap_get(context), glecma_value_cell((GLECMA_Value)slots[GLECMA_FRAME_COROUTINE]));
  }
  if (slots != NULL && slots[GLECMA_FRAME_UNIT] != 0) {
    GLECMA_Unit * unit = (GLECMA_Unit *)(uintptr_t)slots[GLECMA_FRAME_UNIT];
    slots[GLECMA_FRAME_UNIT] = 0;
    glecma_unit_release(unit);
  }
}

// A frame of code with no name of its own (a script, an eval, a module body,
// an arrow with no name) is shown as the placeholder in interp/interp.h.
static const char * glecma_function_name(const GRCORE_Context * context, uint64_t function) {
  (void)context;
  (void)function;
  return GLECMA_ANONYMOUS_CODE_NAME;
}

static const GRCORE_EngineDescriptor glecma_descriptor = {
    .size = sizeof(GRCORE_EngineDescriptor),
    .name = GLECMA_ENGINE_NAME,
    .slot_kind = glecma_slot_kind,
    .decoder = {GLECMA_VALUE_ADDRESS_MASK, 0, 0},
    .unwind = glecma_frame_unwind,
    .function_name = glecma_function_name,
    // Frame slots are read and rewritten with the engine's own value codec, whatever
    // the heap's default is; without it a moving collector never updates a slot.
    .codec = &glecma_value_codec,
    .debug = &glecma_engine_debug,
};

const GRCORE_EngineDescriptor * glecma_engine_descriptor(void) {
  return &glecma_descriptor;
}

GLECMA_Result glecma_engine_find(const GRCORE_Context * context,
    GRCORE_EngineId * out_id) {
  if (context == NULL || out_id == NULL) {
    return GLECMA_ERR_INVALID;
  }
  // Ids run from 1 to the count; runtime-core never reuses or removes one
  // while the context lives.
  size_t count = grcore_engine_count(context);
  for (size_t i = 1; i <= count && i <= (size_t)UINT32_MAX; i++) {
    GRCORE_EngineId id = (GRCORE_EngineId)i;
    if (grcore_engine_descriptor(context, id) == &glecma_descriptor) {
      *out_id = id;
      return GLECMA_OK;
    }
  }
  return GLECMA_ERR_INVALID;
}

GLECMA_BuiltAgainst glecma_built_against(void) {
  GLECMA_BuiltAgainst built = {GRCORE_VERSION_NUMBER, GRHEAP_VERSION_NUMBER, GRCORE_COLLECTOR_FORMAT_VERSION};
  return built;
}

GLECMA_Result glecma_engine_check_versions(const GRCORE_Context * context, const GLECMA_BuiltAgainst * claimed,
    GLECMA_Failure * failure) {
  const char * library = NULL;
  if (grcore_version_number() != claimed->core_version) {
    library = "runtime-core: the loaded version is not the one this engine was built against";
  } else if (grheap_version_number() != claimed->heap_version) {
    library = "runtime-heap: the loaded version is not the one this engine was built against";
  } else if (grcore_context_collector_stamp(context).format_version != claimed->collector_format) {
    // A context with no heap reports the stamp of no collector, whose format
    // is the one the loaded core writes; a heap reports the one it was filled
    // against, so a heap built against another format of these headers is
    // the difference this finds.
    library = "runtime-core and runtime-heap: the collector formats they share are not the ones this engine was built against";
  }
  if (library == NULL) {
    glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
    return GLECMA_OK;
  }
  glecma_failure_set(failure, GLECMA_ERR_UNSUPPORTED, library, NULL, NULL, 0, NULL);
  glecma_failure_set_reason(failure, "dependency_version");
  return GLECMA_ERR_UNSUPPORTED;
}

GLECMA_Result glecma_engine_register_against(GRCORE_Context * context, const GLECMA_BuiltAgainst * claimed,
    GLECMA_Failure * failure, GRCORE_EngineId * out_id) {
  if (context == NULL || out_id == NULL || claimed == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "a NULL argument", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  // The same conditions grcore_engine_register checks, applied before the
  // lookup too: reading the engine table is the owner's, and a second call
  // must refuse what the first would have refused rather than answer from a
  // table the caller had no right to read.
  if (!grcore_context_is_owner(context) ||
      grcore_context_state(context) == GRCORE_CONTEXT_RUNNING) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "the caller does not own the context or it is running", NULL, NULL,
        0, NULL);
    return GLECMA_ERR_INVALID;
  }
  GRCORE_EngineId id = 0;
  if (glecma_engine_find(context, &id) == GLECMA_OK) {
    *out_id = id;
    glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
    return GLECMA_OK;
  }
  // The check is made before anything is registered: a refusal leaves the
  // context's engines as they were, and no callback is installed.
  GLECMA_Result checked = glecma_engine_check_versions(context, claimed, failure);
  if (checked != GLECMA_OK) {
    return checked;
  }
  GLECMA_Result result = glecma_result_from_grcore(
      grcore_engine_register(context, &glecma_descriptor, &id));
  if (result != GLECMA_OK) {
    glecma_failure_set(failure, result, NULL, NULL, NULL, 0, NULL);
    return result;
  }
  if (id == 0) {
    glecma_failure_set(failure, GLECMA_ERR_INTERNAL, NULL, NULL, NULL, 0, NULL);
    return GLECMA_ERR_INTERNAL;
  }
  *out_id = id;
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}

GLECMA_Result glecma_engine_register_checked(GRCORE_Context * context, GLECMA_Failure * failure,
    GRCORE_EngineId * out_id) {
  GLECMA_BuiltAgainst built = glecma_built_against();
  return glecma_engine_register_against(context, &built, failure, out_id);
}

GLECMA_Result glecma_engine_register(GRCORE_Context * context,
    GRCORE_EngineId * out_id) {
  return glecma_engine_register_checked(context, NULL, out_id);
}
