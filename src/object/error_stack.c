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

/*
 * The structured stack trace and the `stack` string (documentation/design.md, "Stack traces").
 */

#include "object/error_stack.h"

#include <inttypes.h>
#include <ghoti.io/runtime-core/runtime-core.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "agent/agent_internal.h"
#include "builtins/builtins.h"
#include "key/key.h"
#include "object/function.h"
#include "object/methods.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "realm/realm.h"
#include "string/str.h"
#include "unit/frame.h"
#include "unit/script.h"
#include "unit/unit.h"
#include "value/value.h"

/* The most prototypes a property read for the header walks: a longer chain reads as not having the property. */
#define PROTOTYPE_WALK_MAX 10000u

/*
 * The own or inherited data property `name` of an object, read without running script: an accessor, or an object whose
 * own-property reading is not the ordinary one, is as if the property were not there. `*out` holds it when found.
 */
static GLECMA_Result peek(GLECMA_Agent * agent, GLECMA_Handle object, const char * name, bool inherited, bool * found,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  *found = false;
  GLECMA_Handle key, cur;
  GLECMA_Value cv = GLECMA_UNDEFINED;
  GLECMA_Result r = glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &key, failure);
  if (r == GLECMA_OK) {
    (void)glecma_handle_get(agent, object, &cv);
    r = glecma_handle_new(agent, cv, &cur, failure);
  }
  for (uint32_t depth = 0; r == GLECMA_OK && depth < PROTOTYPE_WALK_MAX; depth++) {
    (void)glecma_handle_get(agent, cur, &cv);
    if (!glecma_value_is_ordinary_object(agent, cv)) {
      return GLECMA_OK;
    }
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    GLECMA_PropertyDescriptor d = {0}; // prepare reuses a handle a field already names
    r = glecma_outcome_prepare(agent, &o, failure);
    if (r == GLECMA_OK) {
      r = glecma_desc_prepare(agent, &d, failure);
    }
    if (r == GLECMA_OK) {
      r = glecma_ordinary_get_own_property(agent, cur, key, &d, &o, failure);
    }
    if (r != GLECMA_OK || o.completion != GLECMA_DONE) {
      return r;
    }
    if (o.boolean) {
      if (!glecma_desc_is_accessor(&d)) {
        *found = true;
        *out = d.value;
      }
      return GLECMA_OK;
    }
    if (!inherited) {
      return GLECMA_OK;
    }
    GLECMA_Outcome po = GLECMA_OUTCOME_INIT;
    r = glecma_outcome_prepare(agent, &po, failure);
    if (r == GLECMA_OK) {
      r = glecma_ordinary_get_prototype_of(agent, cur, &po, failure);
    }
    if (r == GLECMA_OK) {
      (void)glecma_handle_get(agent, po.value, &cv);
      (void)glecma_handle_set(agent, cur, cv);
    }
  }
  return r;
}

/* Whether the string property `name` of an object is there; `*out` is it, or the string `absent`. */
static GLECMA_Result peek_string(GLECMA_Agent * agent, GLECMA_Handle object, const char * name, bool inherited,
    const char * absent, GLECMA_Handle * out, GLECMA_Failure * failure) {
  bool found = false;
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Result r = peek(agent, object, name, inherited, &found, &h, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (found) {
    (void)glecma_handle_get(agent, h, &v);
  }
  if (found && glecma_value_is_string(v)) {
    *out = h;
    return GLECMA_OK;
  }
  return glecma_string_from_latin1(agent, (const uint8_t *)absent, strlen(absent), out, failure);
}

/* The realm's `Error.stackTraceLimit` as a count of frames; false when it is not there or is no number. */
static GLECMA_Result trace_limit(GLECMA_Agent * agent, GLECMA_Handle realm, bool * out_has, uint32_t * out_limit,
    GLECMA_Failure * failure) {
  *out_has = false;
  *out_limit = 0;
  GLECMA_Handle error = GLECMA_NO_HANDLE, h = GLECMA_NO_HANDLE;
  bool populated = false, found = false;
  GLECMA_Result r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_ERROR, &error, &populated, failure);
  if (r != GLECMA_OK || !populated) {
    return r;
  }
  r = peek(agent, error, "stackTraceLimit", false, &found, &h, failure);
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (r == GLECMA_OK && found) {
    (void)glecma_handle_get(agent, h, &v);
  }
  if (r == GLECMA_OK && found && glecma_value_is_number(v)) {
    const double d = glecma_number_value(v);
    *out_has = true;
    *out_limit = __builtin_isnan(d) || d < 1.0 ? 0u : d >= (double)UINT32_MAX ? UINT32_MAX : (uint32_t)d;
  }
  return r;
}

/* The script frames of the running stack, innermost first; frames of the host and of continuations are passed by. */
typedef struct {
  const GRCORE_Stack * stack;
  GRCORE_FrameRef frame;
} Walk;

static bool walk_next(Walk * w, GLECMA_FrameDescription * out, GRCORE_FrameRef * out_frame) {
  while (w->frame.offset != 0) {
    const GRCORE_FrameRef at = w->frame;
    w->frame = grcore_stack_caller(w->stack, at);
    if (glecma_frame_describe(w->stack, at, out)) {
      *out_frame = at;
      return true;
    }
  }
  return false;
}

static Walk walk_start(const GLECMA_Agent * agent) {
  const GRCORE_Stack * stack = grcore_context_stack(agent->context);
  Walk w = {stack, {0}};
  if (stack != NULL && grcore_stack_frame_count(stack) != 0) {
    w.frame = grcore_stack_top(stack);
  }
  return w;
}

/* The built-in function running as C with no frame of its own (a kernel bound as the function), or undefined: a
 * trace taken from inside it has a frame for it, the innermost. */
static GLECMA_Value running_native(const GLECMA_Agent * agent) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (agent->running_native != GLECMA_NO_HANDLE) {
    (void)glecma_handle_get(agent, agent->running_native, &v);
  }
  return v;
}

/* The frames of a trace to take, innermost first: the running built-in's, which has no stack frame (`at.offset` is 0),
 * then the script frames. */
typedef struct {
  Walk walk;
  bool native;
} Frames;

static Frames frames_start(const GLECMA_Agent * agent) {
  Frames f = {walk_start(agent), glecma_value_is_object(running_native(agent))};
  return f;
}

static bool frames_next(const GLECMA_Agent * agent, Frames * f, GLECMA_FrameDescription * d, GRCORE_FrameRef * at) {
  if (f->native) {
    f->native = false;
    memset(d, 0, sizeof(*d));
    d->function = running_native(agent);
    d->shown = true;
    d->native = true;
    at->offset = 0;
    return true;
  }
  return walk_next(&f->walk, d, at);
}

/* The frames to leave out: those through the first one running `skip`; every one when none runs it. */
static uint32_t frames_skipped(GLECMA_Agent * agent, GLECMA_Handle skip) {
  if (skip == GLECMA_NO_HANDLE) {
    return 0;
  }
  GLECMA_Value want = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, skip, &want);
  Frames f = frames_start(agent);
  GLECMA_FrameDescription d;
  GRCORE_FrameRef at;
  uint32_t i = 0;
  while (frames_next(agent, &f, &d, &at)) {
    i++;
    if ((GLECMA_Value)d.function == want) {
      return i;
    }
  }
  return UINT32_MAX;
}

static GLECMA_Result store(GLECMA_Agent * agent, GLECMA_Handle trace, uint32_t frame, GLECMA_TraceField field,
    GLECMA_Value v) {
  return glecma_slots_set(agent, trace, 1u + frame * GLECMA_TRACE_FIELD_COUNT + (uint32_t)field, v);
}

static GLECMA_Result store_number(GLECMA_Agent * agent, GLECMA_Handle trace, uint32_t frame, GLECMA_TraceField field,
    uint64_t n) {
  return store(agent, trace, frame, field, glecma_number((double)n));
}

/* Fills frame `frame` of the trace from the stack frame `at`, or from the running built-in when `at.offset` is 0. The
 * values are read again after each allocation, which may have moved what they name. */
static GLECMA_Result fill(GLECMA_Agent * agent, GLECMA_Handle trace, uint32_t frame, GRCORE_FrameRef at,
    GLECMA_Handle realm, GLECMA_Handle empty, GLECMA_Failure * failure) {
  const GRCORE_Stack * stack = grcore_context_stack(agent->context);
  GLECMA_FrameDescription d;
  uint64_t word = 0, new_target = GLECMA_UNDEFINED;
  if (at.offset == 0) {
    memset(&d, 0, sizeof(d));
    d.function = running_native(agent);
    d.native = true;
  } else if (!glecma_frame_describe(stack, at, &d) ||
             grcore_stack_slot_get(stack, at, GLECMA_FRAME_UNIT, &word) != GRCORE_OK ||
             grcore_stack_slot_get(stack, at, GLECMA_FRAME_NEW_TARGET, &new_target) != GRCORE_OK) {
    return GLECMA_ERR_INTERNAL;
  }
  const GLECMA_Unit * unit = (const GLECMA_Unit *)(uintptr_t)word;
  uint32_t flags = 0, line = 0, column = 0;
  uint64_t offset = 0, start = 0, script_id = 0;
  if (d.native) {
    flags |= GLECMA_TRACE_NATIVE | GLECMA_TRACE_BUILTIN;
  } else {
    const GLECMA_Position * p = glecma_unit_position(unit, d.offset);
    if (p != NULL) {
      line = p->line;
      column = p->column + 1u;
      offset = p->source_offset;
    }
    start = unit->source_start;
    script_id = unit->script != NULL ? glecma_script_id(unit->script) : 0u;
  }
  if (!d.native) {
    if (unit->kind == GLECMA_UNITKIND_SCRIPT || unit->kind == GLECMA_UNITKIND_MODULE) {
      flags |= GLECMA_TRACE_TOP_LEVEL;
    }
    if (unit->kind == GLECMA_UNITKIND_EVAL || (unit->script != NULL && glecma_script_from_eval(unit->script))) {
      flags |= GLECMA_TRACE_EVAL;
    }
    if ((unit->flags & GLECMA_UNIT_ASYNC) != 0) {
      flags |= GLECMA_TRACE_ASYNC;
    }
    if (!glecma_value_is_undefined((GLECMA_Value)new_target)) {
      flags |= GLECMA_TRACE_CONSTRUCTOR;
    }
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle name = empty;
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_value_is_object((GLECMA_Value)d.function)) {
    GLECMA_Handle function;
    r = glecma_handle_new(agent, (GLECMA_Value)d.function, &function, failure);
    char qualified[128];
    if (r == GLECMA_OK && d.native &&
        glecma_builtin_qualified_name(agent, (GLECMA_Value)d.function, qualified, sizeof(qualified))) {
      r = glecma_string_from_latin1(agent, (const uint8_t *)qualified, strlen(qualified), &name, failure);
    } else if (r == GLECMA_OK) {
      r = peek_string(agent, function, "name", false, "", &name, failure);
    }
  }
  if (r == GLECMA_OK) {
    (void)glecma_handle_get(agent, name, &v);
    r = store(agent, trace, frame, GLECMA_TRACE_FUNCTION_NAME, v);
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    return r;
  }
  (void)glecma_handle_get(agent, empty, &v);
  r = store(agent, trace, frame, GLECMA_TRACE_SCRIPT_URL, v);
  if (r == GLECMA_OK) {
    r = store(agent, trace, frame, GLECMA_TRACE_SOURCE_MAP_URL, v);
  }
  if (r == GLECMA_OK) {
    v = GLECMA_UNDEFINED;
    if (realm != GLECMA_NO_HANDLE) {
      (void)glecma_handle_get(agent, realm, &v);
    }
    r = store(agent, trace, frame, GLECMA_TRACE_REALM, v);
  }
  if (r == GLECMA_OK) {
    r = store_number(agent, trace, frame, GLECMA_TRACE_SCRIPT_ID, script_id);
  }
  if (r == GLECMA_OK) {
    r = store_number(agent, trace, frame, GLECMA_TRACE_LINE, line);
  }
  if (r == GLECMA_OK) {
    r = store_number(agent, trace, frame, GLECMA_TRACE_COLUMN, column);
  }
  if (r == GLECMA_OK) {
    r = store_number(agent, trace, frame, GLECMA_TRACE_SOURCE_OFFSET, offset);
  }
  if (r == GLECMA_OK) {
    r = store_number(agent, trace, frame, GLECMA_TRACE_FUNCTION_START, start);
  }
  if (r == GLECMA_OK) {
    r = store_number(agent, trace, frame, GLECMA_TRACE_FLAGS, flags);
  }
  return r;
}

GLECMA_Result glecma_stack_capture(GLECMA_Agent * agent, GLECMA_Handle skip,
    GLECMA_Handle * out_trace, GLECMA_Failure * failure) {
  *out_trace = GLECMA_NO_HANDLE;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, out = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_realm_current(agent, &realm, failure);
  if (r != GLECMA_OK || realm == GLECMA_NO_HANDLE ||
      !glecma_realm_extension_enabled(agent, realm, GLECMA_EXTENSION_STACK)) {
    return r;
  }
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &out, failure);
  if (r == GLECMA_OK) {
    r = glecma_scope_open(agent, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  bool has = false;
  uint32_t limit = 0;
  r = trace_limit(agent, realm, &has, &limit, failure);

  uint32_t skipped = 0, count = 0;
  GLECMA_FrameDescription d;
  GRCORE_FrameRef at;
  if (r == GLECMA_OK && has) {
    skipped = frames_skipped(agent, skip);
    Frames f = frames_start(agent);
    for (uint32_t i = 0; count < limit && frames_next(agent, &f, &d, &at); i++) {
      if (i >= skipped && d.shown) {
        count++;
      }
    }
    if (count > (GLECMA_SLOTS_MAX - 1u) / GLECMA_TRACE_FIELD_COUNT) {
      count = (uint32_t)((GLECMA_SLOTS_MAX - 1u) / GLECMA_TRACE_FIELD_COUNT);
    }
  }
  GLECMA_Handle trace = GLECMA_NO_HANDLE, empty = GLECMA_NO_HANDLE;
  if (r == GLECMA_OK) {
    // A trace of length 0 is the absence of one: `Error.stackTraceLimit` was not a number.
    r = glecma_slots_new(agent, has ? 1u + count * GLECMA_TRACE_FIELD_COUNT : 0u, &trace, failure);
  }
  if (r == GLECMA_OK && count != 0) {
    r = glecma_string_from_latin1(agent, (const uint8_t *)"", 0, &empty, failure);
    Frames f = frames_start(agent);
    uint32_t filled = 0;
    for (uint32_t i = 0; r == GLECMA_OK && filled < count && frames_next(agent, &f, &d, &at); i++) {
      if (i >= skipped && d.shown) {
        r = fill(agent, trace, filled, at, realm, empty, failure);
        filled++;
      }
    }
  }
  if (r == GLECMA_OK) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, trace, &v);
    (void)glecma_handle_set(agent, out, v);
    *out_trace = out;
  }
  (void)glecma_scope_close(agent);
  return r;
}

uint32_t glecma_trace_frame_count(const GLECMA_Agent * agent, GLECMA_Handle trace) {
  uint32_t n = 0;
  if (trace == GLECMA_NO_HANDLE || glecma_slots_length(agent, trace, &n) != GLECMA_OK || n == 0) {
    return 0;
  }
  return (n - 1u) / GLECMA_TRACE_FIELD_COUNT;
}

GLECMA_Result glecma_trace_field(GLECMA_Agent * agent, GLECMA_Handle trace, uint32_t frame, GLECMA_TraceField field,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  if (frame >= glecma_trace_frame_count(agent, trace) || (unsigned)field >= GLECMA_TRACE_FIELD_COUNT) {
    return glecma_object_invalid(failure, "A frame or a field the trace does not have");
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  GLECMA_Result r = glecma_slots_get(agent, trace, 1u + frame * GLECMA_TRACE_FIELD_COUNT + (uint32_t)field, &v);
  return r == GLECMA_OK ? glecma_handle_new(agent, v, out, failure) : r;
}

/* ---- The string ------------------------------------------------------------------------------------------------ */

static uint32_t length_of(const GLECMA_Agent * agent, GLECMA_Handle s) {
  uint32_t n = 0;
  return glecma_string_length(agent, s, &n) == GLECMA_OK ? n : 0u;
}

/* `*text` followed by the string `more`. A part that would make the text longer than the `string_units` cap is left out: a
 * program may make an error with the longest message there is, and what the engine adds to it is no failure of its own. */
static GLECMA_Result append_string(GLECMA_Agent * agent, GLECMA_Handle * text, GLECMA_Handle more,
    GLECMA_Failure * failure) {
  GLECMA_Handle joined;
  if ((uint64_t)length_of(agent, *text) + length_of(agent, more) > agent->options[GLECMA_OPTION_STRING_UNITS]) {
    return GLECMA_OK;
  }
  GLECMA_Result r = glecma_string_concat(agent, *text, more, &joined, failure);
  if (r == GLECMA_OK) {
    *text = joined;
  }
  return r;
}

static GLECMA_Result append(GLECMA_Agent * agent, GLECMA_Handle * text, const char * more, GLECMA_Failure * failure) {
  GLECMA_Handle h;
  GLECMA_Result r = glecma_string_from_latin1(agent, (const uint8_t *)more, strlen(more), &h, failure);
  return r == GLECMA_OK ? append_string(agent, text, h, failure) : r;
}

static double field_number(GLECMA_Agent * agent, GLECMA_Handle trace, uint32_t frame, GLECMA_TraceField field) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_slots_get(agent, trace, 1u + frame * GLECMA_TRACE_FIELD_COUNT + (uint32_t)field, &v);
  return glecma_value_is_number(v) ? glecma_number_value(v) : 0.0;
}

/* The default layout: the header, and one "    at function (source:line:column)" line a frame. */
static GLECMA_Result default_layout(GLECMA_Agent * agent, GLECMA_Handle header, GLECMA_Handle trace,
    GLECMA_Handle * out_string, GLECMA_Failure * failure) {
  // The text so far, in a handle of this scope: each frame's line is built in a scope of its own, for a host may ask
  // for more frames than one scope holds handles.
  GLECMA_Handle so_far = GLECMA_NO_HANDLE;
  GLECMA_Value word = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, header, &word);
  GLECMA_Result r = glecma_handle_new(agent, word, &so_far, failure);
  const uint32_t frames = glecma_trace_frame_count(agent, trace);
  for (uint32_t i = 0; r == GLECMA_OK && i < frames; i++) {
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    do {
      GLECMA_Handle text = so_far;
      const uint32_t flags = (uint32_t)field_number(agent, trace, i, GLECMA_TRACE_FLAGS);
      const bool native = (flags & GLECMA_TRACE_NATIVE) != 0;
      GLECMA_Handle name, url;
      r = glecma_trace_field(agent, trace, i, GLECMA_TRACE_FUNCTION_NAME, &name, failure);
      if (r == GLECMA_OK) {
        r = glecma_trace_field(agent, trace, i, GLECMA_TRACE_SCRIPT_URL, &url, failure);
      }
      if (r != GLECMA_OK) {
        break;
      }
      const bool named = length_of(agent, name) != 0;
      r = append(agent, &text, "\n    at ", failure);
      if (r == GLECMA_OK && named && (flags & GLECMA_TRACE_CONSTRUCTOR) != 0) {
        r = append(agent, &text, "new ", failure);
      }
      if (r == GLECMA_OK && named) {
        r = append_string(agent, &text, name, failure);
        if (r == GLECMA_OK) {
          r = append(agent, &text, " (", failure);
        }
      }
      if (r == GLECMA_OK && native) {
        r = append(agent, &text, "native", failure);
      } else if (r == GLECMA_OK) {
        r = length_of(agent, url) != 0 ? append_string(agent, &text, url, failure)
                                       : append(agent, &text, "<anonymous>", failure);
        char where[64];
        // A line and a column are 32-bit counts held as Numbers.
        snprintf(where, sizeof(where), ":%" PRIu32 ":%" PRIu32,
            (uint32_t)field_number(agent, trace, i, GLECMA_TRACE_LINE),
            (uint32_t)field_number(agent, trace, i, GLECMA_TRACE_COLUMN));
        if (r == GLECMA_OK) {
          r = append(agent, &text, where, failure);
        }
      }
      if (r == GLECMA_OK && named) {
        r = append(agent, &text, ")", failure);
      }
      if (r == GLECMA_OK) {
        (void)glecma_handle_get(agent, text, &word);
        r = glecma_handle_set(agent, so_far, word);
      }
    } while (0);
    (void)glecma_scope_close(agent);
  }
  if (r == GLECMA_OK) {
    *out_string = so_far;
  }
  return r;
}

void glecma_agent_set_stack_formatter(GLECMA_Agent * agent, GLECMA_StackFormatter formatter, void * user) {
  agent->stack_formatter = formatter;
  agent->stack_formatter_user = user;
}

/* The header line, "name: message" (clause 20.5.3.4's join), from what the object has without running script. */
static GLECMA_Result header_of(GLECMA_Agent * agent, GLECMA_Handle target, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  GLECMA_Handle name, message;
  GLECMA_Result r = peek_string(agent, target, "name", true, "Error", &name, failure);
  if (r == GLECMA_OK) {
    r = peek_string(agent, target, "message", true, "", &message, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  if (length_of(agent, name) == 0) {
    *out = message;
    return GLECMA_OK;
  }
  *out = name;
  if (length_of(agent, message) == 0) {
    return GLECMA_OK;
  }
  r = append(agent, out, ": ", failure);
  return r == GLECMA_OK ? append_string(agent, out, message, failure) : r;
}

GLECMA_Result glecma_stack_format(GLECMA_Agent * agent, GLECMA_Handle target, GLECMA_Handle trace,
    GLECMA_Handle * out_value, GLECMA_Failure * failure) {
  GLECMA_Handle out;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  *out_value = out;
  uint32_t n = 0;
  if (trace == GLECMA_NO_HANDLE || glecma_slots_length(agent, trace, &n) != GLECMA_OK || n == 0) {
    return GLECMA_OK;
  }
  glecma_error_set_trace(agent, target, trace);
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle header = GLECMA_NO_HANDLE, realm = GLECMA_NO_HANDLE, text = GLECMA_NO_HANDLE;
  r = header_of(agent, target, &header, failure);
  if (r == GLECMA_OK && agent->stack_formatter == NULL) {
    r = default_layout(agent, header, trace, &text, failure);
  } else if (r == GLECMA_OK) {
    r = glecma_realm_current(agent, &realm, failure);
    if (r == GLECMA_OK) {
      const bool outer = agent->formatting_stack;
      agent->formatting_stack = true;
      r = agent->stack_formatter(agent, agent->stack_formatter_user, realm, header, trace, &text, failure);
      agent->formatting_stack = outer;
    }
  }
  if (r == GLECMA_OK) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    if (glecma_handle_get(agent, text, &v) != GLECMA_OK || !glecma_value_is_string(v)) {
      r = glecma_object_invalid(failure, "A stack formatter that made no string");
    } else {
      (void)glecma_handle_set(agent, out, v);
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_stack_define(GLECMA_Agent * agent, GLECMA_Handle error, GLECMA_Handle value,
    GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle key;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_PropertyDescriptor d = {0}; // prepare reuses a handle a field already names
  r = glecma_key_from_latin1(agent, (const uint8_t *)"stack", 5, &key, failure);
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &o, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_desc_prepare(agent, &d, failure);
  }
  if (r == GLECMA_OK) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, value, &v);
    (void)glecma_handle_set(agent, d.value, v);
    d.fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
    d.writable = true;
    d.enumerable = false;
    d.configurable = true;
    r = glecma_ordinary_define_own_property(agent, error, key, &d, &o, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}
