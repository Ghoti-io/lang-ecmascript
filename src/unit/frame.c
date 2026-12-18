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

// Reading a poll identity back from a script frame.

#include <ghoti.io/lang-ecmascript/macros.h>

#include "unit/frame.h"
#include "unit/unit.h"

#include <ghoti.io/runtime-core/a/continuation.h>

#include <stddef.h>

bool glecma_frame_poll_identity(const GRCORE_Stack * stack, GRCORE_FrameRef frame, GLECMA_PollIdentity * out) {
  uint64_t operation, arguments;
  GRCORE_PollIdentity at;
  GRCORE_CallbackPosition callback;
  GRCORE_FrameKind kind;
  size_t slots;
  if (stack == NULL || out == NULL || grcore_stack_frame_kind(stack, frame, &kind) != GRCORE_OK) {
    return false;
  }
  if (kind == GRCORE_FRAME_BOUNDARY) {
    // A continuation record on top (its callee has no guest frame): core keeps
    // the whole identity, and the record's slots are not a header.
    if (grcore_stack_identity(stack, frame, &at) != GRCORE_OK ||
        grcore_stack_callback_position(stack, frame, &callback) != GRCORE_OK || callback.in_callback == 0) {
      return false;
    }
    out->record = at.function;
    out->offset = (uint32_t)at.offset;
    out->step = callback.step;
    out->poll_index = callback.poll_index;
    out->continuation = callback.continuation;
    return true;
  }
  if (grcore_stack_slot_count(stack, frame, &slots) != GRCORE_OK ||
      slots < GLECMA_FRAME_HEADER_SLOTS ||
      grcore_stack_slot_get(stack, frame, GLECMA_FRAME_ARGUMENTS, &arguments) != GRCORE_OK ||
      glecma_frame_kind(arguments) != GLECMA_FRAME_SCRIPT ||
      grcore_stack_slot_get(stack, frame, GLECMA_FRAME_OPERATION, &operation) != GRCORE_OK ||
      grcore_stack_identity(stack, frame, &at) != GRCORE_OK ||
      grcore_stack_callback_position(stack, frame, &callback) != GRCORE_OK ||
      at.offset != glecma_frame_operation_offset(operation)) {
    return false;
  }
  out->record = at.function;
  out->offset = glecma_frame_operation_offset(operation);
  out->step = callback.in_callback != 0 ? callback.step : glecma_frame_operation_step(operation);
  out->poll_index = callback.poll_index;
  out->continuation = callback.continuation;
  return true;
}

bool glecma_frame_describe(const GRCORE_Stack * stack, GRCORE_FrameRef frame, GLECMA_FrameDescription * out) {
  uint64_t arguments, operation, function, unit_word, number;
  if (stack == NULL || out == NULL || grcore_stack_slot_get(stack, frame, GLECMA_FRAME_ARGUMENTS, &arguments) != GRCORE_OK ||
      glecma_frame_kind(arguments) != GLECMA_FRAME_SCRIPT ||
      grcore_stack_slot_get(stack, frame, GLECMA_FRAME_OPERATION, &operation) != GRCORE_OK ||
      grcore_stack_slot_get(stack, frame, GLECMA_FRAME_FUNCTION, &function) != GRCORE_OK ||
      grcore_stack_slot_get(stack, frame, GLECMA_FRAME_NUMBER, &number) != GRCORE_OK ||
      grcore_stack_slot_get(stack, frame, GLECMA_FRAME_UNIT, &unit_word) != GRCORE_OK) {
    return false;
  }
  const GLECMA_Unit * unit = (const GLECMA_Unit *)(uintptr_t)unit_word;
  out->function = function;
  out->record = number;
  out->offset = glecma_frame_operation_offset(operation);
  const bool builtin = unit != NULL && unit->privileged != 0;
  out->shown = !(builtin && unit->visibility != GLECMA_VISIBILITY_PUBLIC_BUILTIN);
  out->native = builtin && unit->visibility == GLECMA_VISIBILITY_PUBLIC_BUILTIN;
  out->has_location = !builtin;
  out->breakable = !builtin;
  return true;
}
