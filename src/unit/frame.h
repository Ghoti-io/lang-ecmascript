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
 * @stability free
 *
 * The layout of a script frame on runtime-core's guest stack, the kinds of
 * frame, and the poll identity read back from one. Never installed.
 *
 * A script frame is the header's slots followed by the unit's slots. A native
 * frame is an opaque host function's. A boundary frame is runtime-core's
 * continuation record (a/continuation.h), which this library does not define.
 */

#ifndef GHOTI_IO_GLECMA_SRC_UNIT_FRAME_H
#define GHOTI_IO_GLECMA_SRC_UNIT_FRAME_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/runtime-core/a/stack.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  GLECMA_FRAME_SCRIPT = 1, ///< A frame of a code unit.
  GLECMA_FRAME_NATIVE,     ///< An opaque host function.
  GLECMA_FRAME_BOUNDARY,   ///< runtime-core's continuation record.
} GLECMA_FrameKind;

/**
 * @brief The header of a script frame: the frame's first slots. A unit's slot
 *   0 is the frame's slot ::GLECMA_FRAME_HEADER_SLOTS.
 */
typedef enum {
  GLECMA_FRAME_FUNCTION,    ///< Value: the function object; undefined for a script or module.
  GLECMA_FRAME_THIS,        ///< Value: `this`.
  GLECMA_FRAME_NEW_TARGET,  ///< Value: `new.target`.
  GLECMA_FRAME_ENVIRONMENT, ///< Value: the running lexical environment.
  GLECMA_FRAME_EVALUATION,  ///< Value: the evaluation record.
  GLECMA_FRAME_UNIT_RECORD, ///< Value: the unit record.
  GLECMA_FRAME_COROUTINE,   ///< Value: the suspended-frame cell of a generator or async function, or undefined.
  GLECMA_FRAME_OPERATION,   ///< Raw: the offset of the operation in progress, and its dispatch step.
  GLECMA_FRAME_ARGUMENTS,   ///< Raw: the argument count, the frame's kind and the count of frames elided under it.
  GLECMA_FRAME_NUMBER,      ///< Raw: the unit record's number, the `function` of every poll identity.
  GLECMA_FRAME_UNIT,        ///< Raw: the frame's own counted reference to its code unit (a pointer).
  GLECMA_FRAME_HEADER_SLOTS
} GLECMA_FrameSlot;

/** @brief Whether a header slot holds a value the collector traces. */
static inline bool glecma_frame_slot_is_value(uint32_t slot) {
  return slot < GLECMA_FRAME_OPERATION;
}

static inline uint64_t glecma_frame_operation(uint32_t offset, uint32_t step) {
  return (uint64_t)offset | ((uint64_t)step << 32);
}
static inline uint32_t glecma_frame_operation_offset(uint64_t word) {
  return (uint32_t)word;
}
static inline uint32_t glecma_frame_operation_step(uint64_t word) {
  return (uint32_t)(word >> 32);
}
static inline uint64_t glecma_frame_arguments(GLECMA_FrameKind kind, uint32_t count) {
  return (uint64_t)count | ((uint64_t)kind << 32);
}
static inline uint32_t glecma_frame_argument_count(uint64_t word) {
  return (uint32_t)word;
}
static inline GLECMA_FrameKind glecma_frame_kind(uint64_t word) {
  return (GLECMA_FrameKind)((word >> 32) & 0x7fu);
}
/* The frame took the place of a frame of user code, which only strict code leaves by a tail call: a read of the
 * function's `caller` must answer null and never name the frame below. */
#define GLECMA_FRAME_TAILED_BY_STRICT ((uint64_t)1 << 39)
/* The frames a proper tail call dropped from under this one (clause 15.10), counted up to the limit of the field. */
#define GLECMA_FRAME_ELIDED_MAX 0xffffffu
static inline uint32_t glecma_frame_elided(uint64_t word) {
  return (uint32_t)(word >> 40);
}
static inline uint64_t glecma_frame_with_elided(uint64_t word, uint32_t elided) {
  return word | ((uint64_t)elided << 40);
}

/** @brief Where a poll is, the same on every tier. */
typedef struct GLECMA_PollIdentity {
  uint64_t record;       ///< The unit record's number.
  uint32_t offset;       ///< The bytecode offset of the operation.
  uint32_t step;         ///< The dispatch step.
  uint32_t poll_index;   ///< The poll index inside a host callback or kernel, else 0.
  uint32_t continuation; ///< 0 in a callback's first body; c + 1 in its continuation c.
} GLECMA_PollIdentity;

/**
 * @brief The poll identity of a script frame or a boundary frame.
 *
 * Of a script frame: the record number and offset the frame's poll recorded,
 * with the step of the header, or inside a host callback the step, index and
 * continuation runtime-core keeps. Of a boundary frame (a poll with the
 * continuation record on top): all of it as runtime-core keeps it.
 *
 * @return false, writing nothing, for any other frame, and for a script frame
 *   whose recorded offset is not the header's.
 */
GLECMA_INTERNAL_API bool glecma_frame_poll_identity(const GRCORE_Stack * stack, GRCORE_FrameRef frame,
    GLECMA_PollIdentity * out);

/**
 * @brief How a frame is shown to a stack trace, an error's stack or a debugger. A frame of a user unit shows its
 *   function and its location. A frame of a public built-in shows as one frame with the function's name, native
 *   true and no location, and the offset inside it is never reported. A frame of a private helper is not shown at
 *   all: the frame that called it is the frame the reader sees.
 */
typedef struct GLECMA_FrameDescription {
  bool shown;        ///< False for a private helper (and for a frame that is no script frame).
  bool native;       ///< True for a public built-in: it is reported as a native function.
  bool has_location; ///< False for every built-in: a location of the image's text is never reported.
  bool breakable;    ///< Whether a location of the frame may be a breakpoint: false in every built-in unit.
  uint64_t function; ///< The frame's function value (the name is that object's own `name`), or undefined's word.
  uint64_t record;   ///< The frame's unit record number, for the location of a shown frame with one.
  uint32_t offset;   ///< The offset of the operation in progress, meaningful when `has_location`.
} GLECMA_FrameDescription;

/** @brief Describes a script frame; false, writing nothing, for any other frame. */
GLECMA_INTERNAL_API bool glecma_frame_describe(const GRCORE_Stack * stack, GRCORE_FrameRef frame,
    GLECMA_FrameDescription * out);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_UNIT_FRAME_H */
