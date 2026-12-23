/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * This file is part of lang-ecmascript.
 *
 * lang-ecmascript is free software: you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 3 as published
 * by the Free Software Foundation.
 *
 * lang-ecmascript is distributed in the hope that it will be useful, but WITHOUT ANY
 * WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License for
 * more details.
 */

/**
 * @file
 * @stability free
 *
 * The structured stack trace an error captures, and the seam that turns it into the `stack` string
 * (documentation/design.md, "Stack traces"). Never installed.
 *
 * A trace is a slot array, so the collector keeps what it names: slot 0 is the point at which asynchronous parent frames
 * are appended (reserved, undefined), and each visible frame after it is ::GLECMA_TRACE_FIELD_COUNT slots, the innermost
 * first. Everything a later reader needs is in the slots: no frame is read again.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_ERROR_STACK_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_ERROR_STACK_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/core.h>

#include <stdbool.h>
#include <stdint.h>

#include "heap/heap.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The slot of a trace reserved for asynchronous parent frames. */
#define GLECMA_TRACE_ASYNC_PARENT 0u

/** @brief The slots of one frame of a trace, in order. */
typedef enum GLECMA_TraceField {
  GLECMA_TRACE_FUNCTION_NAME,  ///< A string; empty for an anonymous function and for script and module code.
  GLECMA_TRACE_SCRIPT_ID,      ///< A number: the script's id; 0 for a built-in.
  GLECMA_TRACE_SCRIPT_URL,     ///< A string; empty until a source has a name.
  GLECMA_TRACE_SOURCE_MAP_URL, ///< A string; empty until a source names a source map.
  GLECMA_TRACE_LINE,           ///< A number, 1-based; 0 for a built-in.
  GLECMA_TRACE_COLUMN,         ///< A number, 1-based, in UTF-16 code units; 0 for a built-in.
  GLECMA_TRACE_SOURCE_OFFSET,  ///< A number, in source units.
  GLECMA_TRACE_FUNCTION_START, ///< A number: where the function's source begins, in source units.
  GLECMA_TRACE_REALM,          ///< The realm the frame ran in.
  GLECMA_TRACE_FLAGS,          ///< A number of the GLECMA_FRAME_FLAG_* bits.
  GLECMA_TRACE_FIELD_COUNT,
} GLECMA_TraceField;

/** @name A frame's flags. */
///@{
#define GLECMA_TRACE_NATIVE 0x01u
#define GLECMA_TRACE_ASYNC 0x02u
#define GLECMA_TRACE_CONSTRUCTOR 0x04u
#define GLECMA_TRACE_TOP_LEVEL 0x08u
#define GLECMA_TRACE_EVAL 0x10u
#define GLECMA_TRACE_BUILTIN 0x20u
///@}

/** @brief The initial `Error.stackTraceLimit` of a realm. */
#define GLECMA_STACK_TRACE_LIMIT_DEFAULT 10u

/**
 * @brief A stack formatter: makes the `stack` string from the header line and the trace.
 *
 * A script-free callback: it may make only calls that cannot run script, and a run prepared from inside it is refused.
 * It may omit frames.
 *
 * It is asked again for the same error when it answers ::GLECMA_ERR_LIMIT for memory or ::GLECMA_ERR_OOM, and when anything
 * after it in the making of the error is refused memory: the step that makes the error then runs again from its start, if
 * the host raises the budget. So it must have no effect of its own that being asked twice would double.
 *
 * @param realm The realm in which the error was constructed.
 * @param header The string `name: message`.
 * @param trace The trace, read with glecma_trace_frame_count() and glecma_slots_get().
 * @param out_string A string, in the caller's scope.
 */
typedef GLECMA_Result (*GLECMA_StackFormatter)(GLECMA_Agent * agent, void * user, GLECMA_Handle realm,
    GLECMA_Handle header, GLECMA_Handle trace, GLECMA_Handle * out_string, GLECMA_Failure * failure);

/** @brief Installs the agent's stack formatter; NULL restores the default layout. */
GLECMA_INTERNAL_API void glecma_agent_set_stack_formatter(GLECMA_Agent * agent, GLECMA_StackFormatter formatter,
    void * user);

/**
 * @brief Captures the running synchronous frames.
 *
 * With a `skip` function, the frames from the innermost through the first one running it are left out, and all of them
 * when no frame runs it, as V8 does: it is the constructor that makes the error (its new target), or the function
 * `Error.captureStackTrace` was given. The frames kept are counted against the realm's `Error.stackTraceLimit`.
 *
 * @param skip A function, or ::GLECMA_NO_HANDLE to keep every frame.
 * @param out_trace The trace; ::GLECMA_NO_HANDLE when the realm's stack extension is off. A trace with no frame and no
 *   string for `Error.stackTraceLimit` not being a number has the length 0.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_stack_capture(GLECMA_Agent * agent, GLECMA_Handle skip,
    GLECMA_Handle * out_trace, GLECMA_Failure * failure);

/**
 * @brief The `stack` value of `target` for a trace: the header of the target's `name` and `message`, read without running
 *   script, and the frames, through the formatter. An error object keeps the trace.
 *
 * @param out_value A string, or undefined for a trace of length 0.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_stack_format(GLECMA_Agent * agent, GLECMA_Handle target, GLECMA_Handle trace,
    GLECMA_Handle * out_value, GLECMA_Failure * failure);

/** @brief Defines `stack` on an error object the engine made: writable, configurable, not enumerable. */
GLECMA_INTERNAL_API GLECMA_Result glecma_stack_define(GLECMA_Agent * agent, GLECMA_Handle error, GLECMA_Handle value,
    GLECMA_Failure * failure);

/** @brief The frames of a trace. */
GLECMA_INTERNAL_API uint32_t glecma_trace_frame_count(const GLECMA_Agent * agent, GLECMA_Handle trace);

/** @brief One field of frame `frame` (0 is the innermost) of a trace, in a new handle. */
GLECMA_INTERNAL_API GLECMA_Result glecma_trace_field(GLECMA_Agent * agent, GLECMA_Handle trace, uint32_t frame,
    GLECMA_TraceField field, GLECMA_Handle * out, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_ERROR_STACK_H */
