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
 * The kernels of String that read the Unicode Character Database: normalization, case mapping and the order of
 * localeCompare (clauses 22.1.3.13, 22.1.3.15, 22.1.3.26 to 22.1.3.29; documentation/design.md, "String"). The work is
 * the `unicode` library's, a bounded amount at a time, so each is an incremental kernel whose progress is an object of
 * the heap. The collation table is the root locale's, which the `locale` library holds.
 *
 * The library reads UTF-16 that lies in one piece, so a string held in eight bits a unit is first widened, on the stack
 * when it is short and to a cell of the heap otherwise.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "bigint/progress.h"
#include "object/function.h"
#include "string/str.h"

#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/locale/collation.h>
#include <ghoti.io/unicode/case.h>
#include <ghoti.io/unicode/collation.h>
#include <ghoti.io/unicode/core.h>
#include <ghoti.io/unicode/norm.h>

#include <string.h>

/* The work, in code units, one call asks for. */
#define BUDGET GLECMA_KERNEL_INCREMENT_UNITS

_Static_assert(GLECMA_KERNEL_INCREMENT_UNITS + GUNI_COLLATION_MAX_OVERRUN == GLECMA_KERNEL_INCREMENT_UNITS_BOUND &&
        GUNI_STREAM_MAX_OVERRUN <= GUNI_COLLATION_MAX_OVERRUN,
    "the bound the design document states is the increment and what the library may do past it");

/* The longest text that is mapped or compared on the stack, and the room for a mapping of it. */
#define SMALL_TEXT 128u
#define SMALL_OUT 384u
/* The characters the library may hold at once there, which serve nearly all text. */
#define SMALL_WORK 64u
#define SMALL_COLLATION_WORK 512u
/* The most units one step writes. */
#define PIECE 1024u

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (i < call->argc) {
    (void)glecma_handle_get(call->agent, call->args[i], &v);
  }
  return v;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, GLECMA_Value v) {
  call->failure = glecma_handle_new(call->agent, v, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus refused(GLECMA_KernelCall * call, GLECMA_Result r) {
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus too_long(GLECMA_KernelCall * call) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (glecma_outcome_prepare(call->agent, &o, NULL) == GLECMA_OK &&
      glecma_throw_code(call->agent, &o, GLECMA_ERROR_CODE_STRING_LENGTH, NULL, NULL) == GLECMA_OK) {
    return GLECMA_KSTATUS_THREW;
  }
  return refused(call, GLECMA_ERR_OOM);
}

/* ---- The progress ----------------------------------------------------------------------------------------------- */

/* The marks of these kernels' progresses (`kernel`), apart from the BigInt kernels'. */
enum { PROGRESS_MAP = 16, PROGRESS_COLLATE };

/* The stretches of the operations (`phase`). */
enum { PHASE_SCAN = 0, PHASE_ASCII, PHASE_WIDEN, PHASE_RUN, PHASE_GROW, PHASE_WRITE };

/* What a measured result is (`radix`). */
#define RESULT_CHANGED 1u
#define RESULT_WIDE 2u

/* The library's own state, which holds no pointer: the first bytes of a progress's tail. What the library works in
 * follows it. */
typedef union Stream {
  GUNI_NormStream norm;
  GUNI_CaseStream cased;
  GUNI_CollationStream order;
} Stream;

static Stream * stream_of(GLECMA_Progress * p) {
  return (Stream *)(void *)glecma_progress_bytes(p);
}

static uint32_t * work_of(GLECMA_Progress * p) {
  return (uint32_t *)(void *)(glecma_progress_bytes(p) + sizeof(Stream));
}

static size_t work_cap(const GLECMA_Progress * p) {
  return ((size_t)p->bytes - sizeof(Stream)) / sizeof(uint32_t);
}

static GLECMA_Progress * progress_at(const GLECMA_KernelCall * call, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, h, &v);
  return glecma_progress_of(call->agent, v);
}

/* A new progress as the kernel's result, with room for `cap` characters of work. */
static GLECMA_Result progress_begin(GLECMA_KernelCall * call, uint32_t kernel, uint32_t phase, uint64_t cap) {
  GLECMA_Handle h;
  const GLECMA_Result r = glecma_progress_new(call->agent, false, 0, sizeof(Stream) + cap * sizeof(uint32_t), &h, NULL);
  if (r == GLECMA_OK) {
    call->result = h;
    GLECMA_Progress * p = progress_at(call, h);
    p->kernel = kernel;
    p->phase = phase;
  }
  return r;
}

/* Replaces the progress by one with room for `needed` characters, the state the same; the characters are copied a
 * stretch at a time (PHASE_GROW) from the old one, which `out` names meanwhile. A refusal has changed nothing. */
static GLECMA_Result progress_grow(GLECMA_KernelCall * call, size_t needed) {
  const GLECMA_Handle old = call->result;
  const size_t cap = work_cap(progress_at(call, old));
  const GLECMA_Result r = progress_begin(call, progress_at(call, old)->kernel, PHASE_GROW,
      needed > 2u * (uint64_t)cap ? needed : 2u * (uint64_t)cap);
  if (r != GLECMA_OK) {
    call->result = old;
    return r;
  }
  GLECMA_Progress * p = progress_at(call, old);
  GLECMA_Progress * q = progress_at(call, call->result);
  q->radix = p->radix;
  q->count = p->count;
  q->at = 0;
  q->end = cap;
  *stream_of(q) = *stream_of(p);
  glecma_progress_set_source(call->agent, q, p->source);
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, old, &v);
  glecma_progress_set_out(call->agent, q, v);
  return GLECMA_OK;
}

/* One stretch of the copy; the work it did. */
static uint32_t grow_stretch(GLECMA_KernelCall * call, GLECMA_Progress * p) {
  const uint32_t n = p->end - p->at > BUDGET ? BUDGET : (uint32_t)(p->end - p->at);
  memcpy(work_of(p) + p->at, work_of(glecma_progress_of(call->agent, p->out)) + p->at, (size_t)n * sizeof(uint32_t));
  p->at += n;
  if (p->at == p->end) {
    glecma_progress_set_out(call->agent, p, GLECMA_UNDEFINED);
    p->phase = PHASE_RUN;
  }
  return n;
}

/* Takes up the progress operand `i` is, when it is one of this kernel's. False when no handle can be made. */
static bool progress_resume(GLECMA_KernelCall * call, uint32_t i, uint32_t kernel, bool * resumed) {
  const GLECMA_Progress * p = glecma_progress_of(call->agent, operand(call, i));
  *resumed = p != NULL && p->kernel == kernel;
  if (*resumed) {
    call->failure = glecma_handle_new(call->agent, operand(call, i), &call->result, NULL);
    return call->failure == GLECMA_OK;
  }
  return true;
}

/* A cell of plain bytes: `n` code units, for texts that are widened. */
static GLECMA_Result units_cell(GLECMA_KernelCall * call, uint64_t n) {
  GLECMA_Handle h;
  const GLECMA_Result r = glecma_progress_new(call->agent, false, 0, n * sizeof(uint16_t), &h, NULL);
  if (r == GLECMA_OK) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(call->agent, h, &v);
    glecma_progress_set_source(call->agent, progress_at(call, call->result), v);
  }
  return r;
}

static uint16_t * widened(const GLECMA_KernelCall * call, const GLECMA_Progress * p) {
  return (uint16_t *)(void *)glecma_progress_bytes(glecma_progress_of(call->agent, p->source));
}

static void widen(uint16_t * out, const uint8_t * bytes, size_t n) {
  for (size_t i = 0; i < n; i++) {
    out[i] = bytes[i];
  }
}

/* Copies a short string's units to the stack. */
static void small_units(GLECMA_Value s, uint16_t * out) {
  const uint32_t n = glecma_string_value_length(s);
  if (glecma_string_value_latin1(s) != NULL) {
    widen(out, glecma_string_value_latin1(s), n);
  } else if (n > 0) {
    memcpy(out, glecma_string_value_utf16(s), n * sizeof(uint16_t));
  }
}

static GUNI_Limits no_limits(void) {
  GUNI_Limits limits;
  guni_limits_default(&limits);
  limits.max_text_bytes = SIZE_MAX; // the engine's string_units is the cap
  return limits;
}

/* The body of the incremental entries: one increment, then its work to the poll. A refusal and a throw report none. */
typedef GLECMA_KernelStatus (*Increment)(GLECMA_KernelCall * call, uint64_t * spent);

static GLECMA_KernelStatus incremental(GLECMA_KernelCall * call, Increment increment) {
  uint64_t spent = 0;
  const GLECMA_KernelStatus status = increment(call, &spent);
  if ((status == GLECMA_KSTATUS_DONE || status == GLECMA_KSTATUS_MORE) && !glecma_kernel_work(call, spent)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return status;
}

/* ---- Normalization and case mapping -------------------------------------------------------------------------------- */

/* What a mapping is: a normalization form, or a case. */
typedef struct Mapping {
  bool normalize;
  GUNI_NormForm form;
  GUNI_CaseOp op;
} Mapping;

static GUNI_Result map_begin(Stream * stream, const Mapping * m, size_t n) {
  const GUNI_Limits limits = no_limits();
  return m->normalize ? guni_norm_stream_init(&stream->norm, m->form, n, &limits)
                      : guni_case_stream_init(&stream->cased, m->op, GUNI_LANG_NONE, n, &limits);
}

static GUNI_Result map_step(Stream * stream, const Mapping * m, const uint16_t * text, uint32_t * work, size_t cap,
    size_t budget, uint16_t * out, size_t out_cap, size_t * out_len, uint64_t * spent) {
  const GUNI_Result r = m->normalize
      ? guni_norm_stream_step(&stream->norm, text, work, cap, budget, out, out_cap, out_len)
      : guni_case_stream_step(&stream->cased, text, budget, out, out_cap, out_len);
  *spent += (m->normalize ? stream->norm.work : stream->cased.work) + 1u;
  return r;
}

static bool map_ended(const Stream * stream, const Mapping * m) {
  return m->normalize ? stream->norm.done : stream->cased.done;
}

/* The mapping of a letter of ASCII. */
static uint8_t ascii_mapped(const Mapping * m, uint8_t c) {
  const uint8_t first = m->op == GUNI_CASE_OP_UPPER ? 'a' : 'A';
  return (uint8_t)(c - first) < 26u ? (uint8_t)(c ^ 0x20u) : c;
}

/* What a stretch of bytes says of a text's mapping: whether one is no ASCII, and whether one would change. */
static void ascii_scan(const Mapping * m, const uint8_t * bytes, size_t n, bool * other, bool * changes) {
  uint8_t any = 0;
  bool letters = false;
  const uint8_t first = m->op == GUNI_CASE_OP_UPPER ? 'a' : 'A';
  for (size_t i = 0; i < n; i++) {
    any |= bytes[i];
    letters |= (uint8_t)(bytes[i] - first) < 26u;
  }
  *other = *other || any >= 0x80u;
  *changes = *changes || (letters && !m->normalize);
}

/* Writes the mapping of units `at` to `at + n` of an ASCII string in the string `out`. */
static void ascii_write(const GLECMA_KernelCall * call, const Mapping * m, GLECMA_Value out, uint32_t at, uint32_t n) {
  uint8_t piece[256];
  const uint8_t * bytes = glecma_string_value_latin1(operand(call, 0));
  while (n > 0) {
    const uint32_t k = n > sizeof(piece) ? (uint32_t)sizeof(piece) : n;
    for (uint32_t i = 0; i < k; i++) {
      piece[i] = ascii_mapped(m, bytes[at + i]);
    }
    glecma_string_write_latin1(out, at, piece, k);
    at += k;
    n -= k;
  }
}

/* A short text, mapped on the stack. `*mapped` is false when it needs more room than that has. */
static GLECMA_KernelStatus map_small(GLECMA_KernelCall * call, const Mapping * m, bool * mapped, uint64_t * spent) {
  uint16_t text[SMALL_TEXT], out[SMALL_OUT];
  uint32_t work[SMALL_WORK];
  Stream stream;
  const uint32_t n = glecma_string_value_length(operand(call, 0));
  small_units(operand(call, 0), text);
  if (map_begin(&stream, m, n) != GUNI_OK) {
    return refused(call, GLECMA_ERR_INTERNAL);
  }
  size_t length = 0;
  while (!map_ended(&stream, m)) {
    size_t wrote = 0;
    if (SMALL_OUT - length < GUNI_CASE_STREAM_MIN_CAP ||
        map_step(&stream, m, text, work, SMALL_WORK, BUDGET, out + length, SMALL_OUT - length, &wrote, spent) !=
            GUNI_OK) {
      return GLECMA_KSTATUS_MORE;
    }
    length += wrote;
  }
  *mapped = true;
  if (length == n && (n == 0 || memcmp(text, out, n * sizeof(uint16_t)) == 0)) {
    return done(call, operand(call, 0));
  }
  if (length > call->agent->options[GLECMA_OPTION_STRING_UNITS]) {
    return too_long(call);
  }
  const GLECMA_Result r = glecma_string_from_utf16(call->agent, out, length, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* One step of the library over a long text: its output is compared with the text and counted (PHASE_RUN), or written
 * (PHASE_WRITE). */
static GUNI_Result map_piece(GLECMA_KernelCall * call, const Mapping * m, GLECMA_Progress * p, uint64_t * spent) {
  uint16_t piece[PIECE];
  size_t wrote = 0;
  const uint16_t * text = glecma_value_is_undefined(p->source) ? glecma_string_value_utf16(operand(call, 0))
                                                               : widened(call, p);
  const uint32_t n = glecma_string_value_length(operand(call, 0));
  const GUNI_Result r = map_step(stream_of(p), m, text, work_of(p), work_cap(p), BUDGET - (size_t)*spent, piece, PIECE,
      &wrote, spent);
  if (r != GUNI_OK && r != GUNI_ERR_LIMIT) {
    return r;
  }
  if (p->phase == PHASE_WRITE) {
    glecma_string_write_utf16(p->out, (uint32_t)p->at, piece, wrote);
    p->at += wrote;
    return r;
  }
  if (p->count + wrote > n || memcmp(piece, text + p->count, wrote * sizeof(uint16_t)) != 0) {
    p->radix |= RESULT_CHANGED;
  }
  for (size_t i = 0; i < wrote; i++) {
    p->radix |= piece[i] > 0xFFu ? RESULT_WIDE : 0u;
  }
  p->count += wrote;
  return r;
}

/* Makes the string of a measured result and turns to writing it; the string itself when nothing changes. The phase says
 * which it was. */
static GLECMA_KernelStatus map_measured(GLECMA_KernelCall * call, const Mapping * m) {
  GLECMA_Progress * p = progress_at(call, call->result);
  const uint32_t n = glecma_string_value_length(operand(call, 0));
  if (p->count == n && (p->radix & RESULT_CHANGED) == 0) {
    (void)glecma_handle_set(call->agent, call->result, operand(call, 0));
    return GLECMA_KSTATUS_DONE;
  }
  if (p->count > call->agent->options[GLECMA_OPTION_STRING_UNITS]) {
    return too_long(call);
  }
  GLECMA_Handle out;
  const GLECMA_Result r = glecma_string_new_space(call->agent, (size_t)p->count, (p->radix & RESULT_WIDE) != 0, &out, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, out, &v);
  p = progress_at(call, call->result);
  if (map_begin(stream_of(p), m, n) != GUNI_OK) {
    return refused(call, GLECMA_ERR_INTERNAL);
  }
  glecma_progress_set_out(call->agent, p, v);
  p->phase = PHASE_WRITE;
  p->at = 0;
  return GLECMA_KSTATUS_MORE;
}

/* The stretches before the library is asked: whether a string of bytes is ASCII, which is mapped here, and the widening
 * of one that is not. */
static GLECMA_KernelStatus map_bytes(GLECMA_KernelCall * call, const Mapping * m, uint64_t * spent) {
  GLECMA_Progress * p = progress_at(call, call->result);
  const uint32_t n = glecma_string_value_length(operand(call, 0));
  const uint32_t left = BUDGET - (uint32_t)*spent;
  const uint32_t stretch = n - p->at > left ? left : (uint32_t)(n - p->at);
  *spent += stretch;
  if (p->phase == PHASE_SCAN) {
    bool other = false, changes = (p->radix & RESULT_CHANGED) != 0;
    ascii_scan(m, glecma_string_value_latin1(operand(call, 0)) + p->at, stretch, &other, &changes);
    p->radix = changes ? RESULT_CHANGED : 0u;
    if (other) {
      const GLECMA_Result r = units_cell(call, n);
      if (r != GLECMA_OK) {
        return refused(call, r);
      }
      p = progress_at(call, call->result);
      p->phase = PHASE_WIDEN;
      p->radix = 0;
      p->at = 0;
      return GLECMA_KSTATUS_MORE;
    }
    if (p->at + stretch < n) {
      p->at += stretch;
      return GLECMA_KSTATUS_MORE;
    }
    if (!changes) {
      (void)glecma_handle_set(call->agent, call->result, operand(call, 0));
      return GLECMA_KSTATUS_DONE;
    }
    GLECMA_Handle out;
    const GLECMA_Result r = glecma_string_new_space(call->agent, n, false, &out, NULL);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    GLECMA_Value v = GLECMA_UNDEFINED;
    (void)glecma_handle_get(call->agent, out, &v);
    p = progress_at(call, call->result);
    glecma_progress_set_out(call->agent, p, v);
    p->phase = PHASE_ASCII;
    p->at = 0;
    return GLECMA_KSTATUS_MORE;
  }
  if (p->phase == PHASE_ASCII) {
    ascii_write(call, m, p->out, (uint32_t)p->at, stretch);
    p->at += stretch;
    if (p->at < n) {
      return GLECMA_KSTATUS_MORE;
    }
    (void)glecma_handle_set(call->agent, call->result, p->out);
    return GLECMA_KSTATUS_DONE;
  }
  widen(widened(call, p) + p->at, glecma_string_value_latin1(operand(call, 0)) + p->at, stretch);
  p->at += stretch;
  if (p->at == n) {
    p->phase = PHASE_RUN;
  }
  return GLECMA_KSTATUS_MORE;
}

/* One increment of a mapping of the first operand, whose progress is the last. */
static GLECMA_KernelStatus map_increment(GLECMA_KernelCall * call, const Mapping * m, uint64_t * spent) {
  const GLECMA_Value s = operand(call, 0);
  const uint32_t n = glecma_string_value_length(s);
  bool resumed = false;
  if (!progress_resume(call, 2, PROGRESS_MAP, &resumed)) {
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  if (!resumed) {
    const uint8_t * bytes = glecma_string_value_latin1(s);
    // Every character below U+0100 is its own composed form.
    if (n == 0 || (bytes != NULL && m->normalize && m->form == GUNI_NFC)) {
      return done(call, s);
    }
    bool other = bytes == NULL, changes = false;
    if (bytes != NULL && n <= BUDGET) {
      ascii_scan(m, bytes, n, &other, &changes);
      *spent = n;
      if (!other && !changes) {
        return done(call, s);
      }
      if (!other) {
        const GLECMA_Result r = glecma_string_new_space(call->agent, n, false, &call->result, NULL);
        if (r != GLECMA_OK) {
          return refused(call, r);
        }
        GLECMA_Value out = GLECMA_UNDEFINED;
        (void)glecma_handle_get(call->agent, call->result, &out);
        ascii_write(call, m, out, 0, n);
        return GLECMA_KSTATUS_DONE;
      }
    }
    if (n <= SMALL_TEXT) {
      bool mapped = false;
      const GLECMA_KernelStatus status = map_small(call, m, &mapped, spent);
      if (mapped || status != GLECMA_KSTATUS_MORE) {
        return status;
      }
    }
    *spent = 0;
    const GLECMA_Result r = progress_begin(call, PROGRESS_MAP, bytes != NULL ? PHASE_SCAN : PHASE_RUN, SMALL_WORK);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    if (map_begin(stream_of(progress_at(call, call->result)), m, n) != GUNI_OK) {
      return refused(call, GLECMA_ERR_INTERNAL);
    }
  }
  while (*spent < BUDGET) {
    GLECMA_Progress * p = progress_at(call, call->result);
    GLECMA_KernelStatus status = GLECMA_KSTATUS_MORE;
    if (p->phase < PHASE_RUN) {
      status = map_bytes(call, m, spent);
    } else if (p->phase == PHASE_GROW) {
      *spent += grow_stretch(call, p);
    } else if (map_ended(stream_of(p), m)) {
      if (p->phase == PHASE_WRITE) {
        (void)glecma_handle_set(call->agent, call->result, p->out);
        return GLECMA_KSTATUS_DONE;
      }
      status = map_measured(call, m);
    } else if (m->normalize && p->phase == PHASE_RUN && stream_of(p)->norm.work_needed > work_cap(p)) {
      const GLECMA_Result r = progress_grow(call, stream_of(p)->norm.work_needed);
      if (r != GLECMA_OK) {
        return refused(call, r);
      }
    } else {
      const GUNI_Result r = map_piece(call, m, p, spent);
      // The writing needs what the measuring did, so only the measuring can ask for more.
      if (r != GUNI_OK && !(r == GUNI_ERR_LIMIT && p->phase == PHASE_RUN)) {
        return refused(call, GLECMA_ERR_INTERNAL);
      }
    }
    if (status != GLECMA_KSTATUS_MORE) {
      return status;
    }
  }
  return GLECMA_KSTATUS_MORE;
}

static GLECMA_KernelStatus normalize_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  static const GUNI_NormForm forms[4] = {GUNI_NFC, GUNI_NFD, GUNI_NFKC, GUNI_NFKD};
  const double form = glecma_number_value(operand(call, 1));
  const Mapping m = {true, forms[form >= 1.0 && form < 4.0 ? (unsigned)form : 0u], GUNI_CASE_OP_UPPER};
  return map_increment(call, &m, spent);
}

static GLECMA_KernelStatus case_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  const Mapping m = {false, GUNI_NFC, operand(call, 1) == GLECMA_TRUE ? GUNI_CASE_OP_UPPER : GUNI_CASE_OP_LOWER};
  return map_increment(call, &m, spent);
}

/* string_normalize(string, form, progress): the string in the normalization form 0 NFC, 1 NFD, 2 NFKC or 3 NFKD (clause
 * 22.1.3.15). A string that is in the form already is the result itself. */
GLECMA_KernelStatus glecma_kernel_string_normalize(GLECMA_KernelCall * call) {
  if (call->argc != 3 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_number(operand(call, 1))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return incremental(call, normalize_increment);
}

/* string_case_map(string, upper, progress): the string in upper case, or in lower case when `upper` is not true: the full
 * mappings of SpecialCasing.txt that depend on no language (clauses 22.1.3.28 and 22.1.3.30). */
GLECMA_KernelStatus glecma_kernel_string_case_map(GLECMA_KernelCall * call) {
  if (call->argc != 3 || !glecma_value_is_string(operand(call, 0))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return incremental(call, case_increment);
}

/* ---- The order of localeCompare ------------------------------------------------------------------------------------ */

/* The root locale's table and the collator over it, opened by an agent's first comparison and kept: opening one checks
 * the whole table. */
struct GLECMA_Collation {
  GUNI_CollationTable table;
  GUNI_Collator collator;
};

static GLECMA_Result agent_collator(GLECMA_Agent * agent, const GUNI_Collator ** out) {
  if (agent->collation == NULL) {
    const GLOC_CollationData * data = gloc_root_collation();
    struct GLECMA_Collation * c = gcu_allocator_malloc(agent->allocator, sizeof(*c));
    if (c == NULL) {
      return GLECMA_ERR_OOM;
    }
    if (guni_collation_table_open(&c->table, data->bytes, data->size, NULL) != GUNI_OK ||
        guni_collator_init(&c->collator, &c->table, NULL) != GUNI_OK) {
      gcu_allocator_free(agent->allocator, c);
      return GLECMA_ERR_INTERNAL;
    }
    agent->collation = c;
  }
  *out = &agent->collation->collator;
  return GLECMA_OK;
}

static GLECMA_KernelStatus ordered(GLECMA_KernelCall * call, int order) {
  return done(call, glecma_number_from_int32(order < 0 ? -1 : order > 0 ? 1 : 0));
}

/* Where the text of operand `i` is as UTF-16: in the string, or after the other's in the cell of widened texts. */
static const uint16_t * collated_text(const GLECMA_KernelCall * call, const GLECMA_Progress * p, uint32_t i) {
  const uint16_t * wide = glecma_string_value_utf16(operand(call, i));
  if (wide != NULL) {
    return wide;
  }
  const bool second = i == 1u && glecma_string_value_latin1(operand(call, 0)) != NULL;
  return widened(call, p) + (second ? glecma_string_value_length(operand(call, 0)) : 0u);
}

static GLECMA_KernelStatus collate_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  const uint32_t lengths[2] = {glecma_string_value_length(operand(call, 0)), glecma_string_value_length(operand(call, 1))};
  const GUNI_Limits limits = no_limits();
  const GUNI_Collator * collator = NULL;
  bool resumed = false;
  GLECMA_Result r = agent_collator(call->agent, &collator);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  if (!progress_resume(call, 2, PROGRESS_COLLATE, &resumed)) {
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  if (!resumed) {
    if (lengths[0] <= SMALL_TEXT && lengths[1] <= SMALL_TEXT) {
      uint16_t a[SMALL_TEXT], b[SMALL_TEXT];
      uint32_t work[SMALL_COLLATION_WORK];
      GUNI_CollationStream stream;
      small_units(operand(call, 0), a);
      small_units(operand(call, 1), b);
      GUNI_Result g = guni_collation_stream_init(&stream, lengths[0], lengths[1], &limits);
      while (g == GUNI_OK && !stream.done && *spent < BUDGET) {
        g = guni_collation_stream_step(&stream, collator, a, b, work, SMALL_COLLATION_WORK, BUDGET - (size_t)*spent);
        *spent += stream.work + 1u;
      }
      if (g == GUNI_OK && stream.done) {
        return ordered(call, stream.order);
      }
      *spent = 0;
    }
    const uint64_t narrow = (glecma_string_value_latin1(operand(call, 0)) != NULL ? lengths[0] : (uint64_t)0) +
        (glecma_string_value_latin1(operand(call, 1)) != NULL ? lengths[1] : 0u);
    r = progress_begin(call, PROGRESS_COLLATE, PHASE_WIDEN, SMALL_COLLATION_WORK);
    if (r == GLECMA_OK) {
      r = units_cell(call, narrow);
    }
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    GLECMA_Progress * p = progress_at(call, call->result);
    p->end = narrow;
    if (guni_collation_stream_init(&stream_of(p)->order, lengths[0], lengths[1], &limits) != GUNI_OK) {
      return refused(call, GLECMA_ERR_INTERNAL);
    }
  }
  while (*spent < BUDGET) {
    GLECMA_Progress * p = progress_at(call, call->result);
    GUNI_CollationStream * stream = &stream_of(p)->order;
    if (p->phase == PHASE_WIDEN) {
      // `at` counts through the widened texts, the first operand's before the second's.
      const uint8_t * first = glecma_string_value_latin1(operand(call, 0));
      const bool second = first == NULL || p->at >= lengths[0];
      const uint32_t before = first != NULL && second ? lengths[0] : 0u;
      const uint64_t end = second ? p->end : lengths[0];
      if (p->at == p->end) {
        p->phase = PHASE_RUN;
        continue;
      }
      const uint64_t left = BUDGET - *spent;
      const uint32_t n = (uint32_t)(end - p->at > left ? left : end - p->at);
      widen(widened(call, p) + p->at, (second ? glecma_string_value_latin1(operand(call, 1)) : first) + (p->at - before), n);
      p->at += n;
      *spent += n;
    } else if (p->phase == PHASE_GROW) {
      *spent += grow_stretch(call, p);
    } else if (stream->done) {
      return ordered(call, stream->order);
    } else if (stream->work_needed > work_cap(p)) {
      r = progress_grow(call, stream->work_needed);
      if (r != GLECMA_OK) {
        return refused(call, r);
      }
    } else {
      const GUNI_Result g = guni_collation_stream_step(stream, collator, collated_text(call, p, 0),
          collated_text(call, p, 1), work_of(p), work_cap(p), BUDGET - (size_t)*spent);
      *spent += stream->work + 1u;
      if (g != GUNI_OK && g != GUNI_ERR_LIMIT) {
        return refused(call, GLECMA_ERR_INTERNAL);
      }
    }
  }
  return GLECMA_KSTATUS_MORE;
}

/* string_collate(a, b, progress): -1, 0 or 1 as `a` is before, equal to or after `b` in the order of the root locale's
 * collation at its default settings, which is what localeCompare answers (clause 22.1.3.12). */
GLECMA_KernelStatus glecma_kernel_string_collate(GLECMA_KernelCall * call) {
  if (call->argc != 3 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_string(operand(call, 1))) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return incremental(call, collate_increment);
}
