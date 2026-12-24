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
 * The kernels of Uint8Array's base64 and hexadecimal methods (clause 23.3; documentation/design.md, "Base64 and
 * hexadecimal"). The alphabets and the rules of the last group are `cutil`'s, whose resumable decoder is the edition's
 * FromBase64 and FromHex. Each is an incremental kernel: one call examines at most GLECMA_KERNEL_INCREMENT_UNITS
 * characters or bytes, and the rest waits in a progress object. Options and the brand of the receiver are the unit's.
 *
 * Between two calls a pause may run a debugger's code, or a host's, so each looks at the view again. A decode whose target
 * became shorter ends as if it were full; an encode whose source did is the TypeError of a view out of bounds.
 *
 * What is decoded and what is to be encoded pass through the stack, so the element layer alone touches a buffer.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "bigint/progress.h"
#include "buffer/block.h"
#include "buffer/element.h"
#include "heap/heap.h"
#include "object/buffer_object.h"
#include "object/function.h"
#include "object/view_object.h"
#include "string/str.h"
#include "value/value.h"

#include <ghoti.io/cutil/base64.h>
#include <ghoti.io/cutil/hex.h>

/* The characters one call examines. */
#define BUDGET GLECMA_KERNEL_INCREMENT_UNITS

/* The bytes one call encodes: whole groups of three, so the pieces one after another are the encoding of the whole, and no
 * fewer than a poll's interval: a call's work below that is neither polled nor charged. */
#define SLICE ((BUDGET + 2u) / 3u * 3u)
_Static_assert(SLICE >= GLECMA_KERNEL_POLL_INTERVAL, "a step that encodes polls");

/* The marks of these kernels' progresses (`kernel`), apart from the other files'. */
enum { PROGRESS_DECODE = 32, PROGRESS_ENCODE };

/* What a decode is doing (`phase`): storing, or counting the bytes of a result that is made once their number is known. */
enum { PHASE_STORE = 0, PHASE_COUNT };

static GLECMA_Value word_of(const GLECMA_KernelCall * call, GLECMA_Handle handle) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, handle, &v);
  return v;
}

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  return i < call->argc ? word_of(call, call->args[i]) : GLECMA_UNDEFINED;
}

static GLECMA_KernelStatus refused(GLECMA_KernelCall * call, GLECMA_Result r) {
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

/* The body of the entries: one increment, then its work to the poll. A refusal and a throw report none. */
typedef GLECMA_KernelStatus (*Increment)(GLECMA_KernelCall * call, uint64_t * spent);

static GLECMA_KernelStatus incremental(GLECMA_KernelCall * call, Increment increment) {
  uint64_t spent = 0;
  const GLECMA_KernelStatus status = increment(call, &spent);
  if ((status == GLECMA_KSTATUS_DONE || status == GLECMA_KSTATUS_MORE) && !glecma_kernel_work(call, spent)) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return status;
}

/* The progress the last operand is, when it is one of `kernel`; NULL for a first call. */
static GLECMA_Progress * progress_operand(const GLECMA_KernelCall * call, uint32_t kernel) {
  GLECMA_Progress * p = glecma_progress_of(call->agent, operand(call, call->argc - 1u));
  return p != NULL && p->kernel == kernel ? p : NULL;
}

/* ---- Decoding --------------------------------------------------------------------------------------------------- */

/* The library's state, which holds no pointer: the bytes of a progress's tail. */
typedef union Decoder {
  GCU_Base64_Decoder base64;
  GCU_Hex_Decoder hex;
} Decoder;

/* What is decoded: hexadecimal, or base64 of an alphabet with a rule for the last group. */
typedef struct Text {
  bool hex;
  GCU_Base64_Alphabet alphabet;
  GCU_Base64_Last_Chunk last;
  uint32_t view; ///< The operand that is the target, or undefined for a new buffer.
} Text;

typedef enum Stepped { STEP_MORE, STEP_ENDED, STEP_BAD } Stepped;

static bool decoder_begin(Decoder * d, const Text * t, size_t length, size_t capacity) {
  return t->hex ? gcu_hex_decoder_init(&d->hex, length, capacity) == GCU_HEX_OK
                : gcu_base64_decoder_init(&d->base64, length, capacity, t->alphabet, t->last) == GCU_BASE64_OK;
}

static uint64_t decoder_written(const Decoder * d, const Text * t) {
  return t->hex ? d->hex.written : d->base64.written;
}

static uint64_t decoder_read(const Decoder * d, const Text * t) {
  return t->hex ? d->hex.read : d->base64.read;
}

/* One stretch of the string into `out`, which has room for BUDGET + 2 bytes, or is NULL to count. */
static Stepped decoder_step(Decoder * d, const Text * t, GLECMA_Value s, uint8_t * out, uint64_t * spent) {
  const char * narrow = (const char *)glecma_string_value_latin1(s);
  const uint16_t * wide = glecma_string_value_utf16(s);
  if (t->hex) {
    const GCU_Hex_Status r = narrow != NULL ? gcu_hex_decoder_step(&d->hex, narrow, out, BUDGET)
                                            : gcu_hex_decoder_step_utf16(&d->hex, wide, out, BUDGET);
    *spent = d->hex.work;
    return r == GCU_HEX_MORE ? STEP_MORE : r == GCU_HEX_OK ? STEP_ENDED : STEP_BAD;
  }
  const GCU_Base64_Status r = narrow != NULL ? gcu_base64_decoder_step(&d->base64, narrow, out, BUDGET)
                                             : gcu_base64_decoder_step_utf16(&d->base64, wide, out, BUDGET);
  *spent = d->base64.work;
  return r == GCU_BASE64_MORE ? STEP_MORE : r == GCU_BASE64_OK ? STEP_ENDED : STEP_BAD;
}

/* The order in which a call reads the length of its view: the edition's one read is the first entry's (clauses 23.3.2.1 and
 * 23.3.3.2), and a later entry only looks whether its range is still there. */
static GLECMA_LengthOrder entry_order(const GLECMA_Progress * p) {
  return p == NULL ? GLECMA_LENGTH_SEQ_CST : GLECMA_LENGTH_UNORDERED;
}

/* A target now: a view, or the buffer of a result. */
static GLECMA_Witness target_look(const GLECMA_KernelCall * call, GLECMA_Value target) {
  return glecma_value_is_typed_array(call->agent, target)
      ? glecma_witness_of_view(call->agent, target, GLECMA_LENGTH_UNORDERED)
      : glecma_witness_of_block(glecma_buffer_block(call->agent, target), GLECMA_LENGTH_UNORDERED);
}

/* How many of `n` bytes from `at` a target has room for. */
static size_t target_room(const GLECMA_Witness * w, uint64_t at, size_t n) {
  if (w->out_of_bounds || at >= w->length) {
    return 0;
  }
  return w->length - at < n ? (size_t)(w->length - at) : n;
}

static void target_put(const GLECMA_KernelCall * call, GLECMA_Value target, uint64_t at, const uint8_t * bytes, size_t n) {
  const GLECMA_Witness w = target_look(call, target);
  glecma_raw_write(call->agent, &w, w.start + (size_t)at, bytes, target_room(&w, at, n));
}

/* A fixed-length buffer for a result, not yet seen by script, with operand `view + 1` for its prototype. */
static GLECMA_Result result_buffer(GLECMA_KernelCall * call, const Text * t, uint64_t bytes, GLECMA_Handle * out,
    GLECMA_BlockAnswer * answer) {
  return glecma_array_buffer_create(call->agent, call->args[t->view + 1u], bytes, GLECMA_BLOCK_FIXED, out, answer, NULL);
}

/* DONE with the list of the characters read and the bytes written. */
static GLECMA_KernelStatus counts(GLECMA_KernelCall * call, uint64_t read, uint64_t written) {
  const GLECMA_Result r = glecma_slots_new(call->agent, 2, &call->result, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  (void)glecma_slots_set(call->agent, call->result, 0, glecma_number((double)read));
  (void)glecma_slots_set(call->agent, call->result, 1, glecma_number((double)written));
  return GLECMA_KSTATUS_DONE;
}

static GLECMA_KernelStatus block_not_had(GLECMA_KernelCall * call, GLECMA_BlockAnswer answer) {
  return answer == GLECMA_BLOCK_OOM ? refused(call, GLECMA_ERR_OOM)
      : answer == GLECMA_BLOCK_LIMIT ? refused(call, GLECMA_ERR_LIMIT)
                                     : glecma_kernel_throw(call, (uint32_t)glecma_block_error_code(answer), NULL);
}

/* The step into a view. Nothing is written before all that can be refused has been had. */
static GLECMA_KernelStatus decode_into(GLECMA_KernelCall * call, const Text * t, uint64_t * spent) {
  uint8_t piece[BUDGET + 2u];
  Decoder d;
  const GLECMA_Value view = operand(call, t->view);
  GLECMA_Progress * p = progress_operand(call, PROGRESS_DECODE);
  const GLECMA_Witness w = glecma_witness_of_view(call->agent, view, entry_order(p));
  if (p != NULL) {
    d = *(const Decoder *)(const void *)glecma_progress_bytes(p);
  } else if (w.out_of_bounds) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_VIEW_OUT_OF_BOUNDS, NULL);
  } else if (!decoder_begin(&d, t, glecma_string_value_length(operand(call, 0)), w.length)) {
    return refused(call, GLECMA_ERR_INTERNAL);
  }
  const uint64_t at = decoder_written(&d, t);
  const Stepped stepped = decoder_step(&d, t, operand(call, 0), piece, spent);
  const size_t had = (size_t)(decoder_written(&d, t) - at);
  const size_t room = target_room(&w, at, had);
  GLECMA_KernelStatus status = GLECMA_KSTATUS_MORE;
  if (room < had) {
    status = counts(call, decoder_read(&d, t), at + room); // the target became shorter, and is full
  } else if (stepped == STEP_BAD) {
    status = glecma_kernel_throw(call, t->hex ? GLECMA_ERROR_CODE_HEX_SYNTAX : GLECMA_ERROR_CODE_BASE64_SYNTAX, NULL);
  } else if (stepped == STEP_ENDED) {
    status = counts(call, decoder_read(&d, t), at + had);
  } else {
    const GLECMA_Result r = p != NULL
        ? glecma_handle_new(call->agent, operand(call, call->argc - 1u), &call->result, NULL)
        : glecma_progress_new(call->agent, false, 0, sizeof(Decoder), &call->result, NULL);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    p = glecma_progress_of(call->agent, word_of(call, call->result));
    p->kernel = PROGRESS_DECODE;
    *(Decoder *)(void *)glecma_progress_bytes(p) = d;
  }
  if (status != GLECMA_KSTATUS_RETRY_MEMORY) {
    target_put(call, operand(call, t->view), at, piece, room); // before an error too (clause 23.3.2.1)
  }
  return status;
}

/* The last step of a decode to a new buffer: `p` is NULL when it is the first as well. */
static GLECMA_KernelStatus decode_ended(GLECMA_KernelCall * call, const Text * t, GLECMA_Progress * p, const Decoder * d,
    uint64_t at, const uint8_t * piece) {
  const uint64_t total = decoder_written(d, t);
  GLECMA_BlockAnswer answer = GLECMA_BLOCK_DONE;
  if (p == NULL || p->phase == PHASE_COUNT) {
    GLECMA_Handle buffer = GLECMA_NO_HANDLE;
    const GLECMA_Result r = result_buffer(call, t, total, &buffer, &answer);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    if (answer != GLECMA_BLOCK_DONE) {
      return block_not_had(call, answer);
    }
    if (p == NULL) {
      call->result = buffer;
      target_put(call, word_of(call, buffer), 0, piece, (size_t)total);
      return GLECMA_KSTATUS_DONE;
    }
    // Counted: the text is gone over again, now to be stored.
    const GLECMA_Result h = glecma_handle_new(call->agent, operand(call, call->argc - 1u), &call->result, NULL);
    if (h != GLECMA_OK) {
      return refused(call, h);
    }
    p = glecma_progress_of(call->agent, word_of(call, call->result));
    if (!decoder_begin((Decoder *)(void *)glecma_progress_bytes(p), t, glecma_string_value_length(operand(call, 0)), SIZE_MAX)) {
      return refused(call, GLECMA_ERR_INTERNAL);
    }
    p->phase = PHASE_STORE;
    glecma_progress_set_out(call->agent, p, word_of(call, buffer));
    return GLECMA_KSTATUS_MORE;
  }
  const GLECMA_Result r = glecma_handle_new(call->agent, p->out, &call->result, NULL);
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  target_put(call, word_of(call, call->result), at, piece, (size_t)(total - at));
  if (target_look(call, word_of(call, call->result)).length != total) {
    answer = glecma_buffer_resize(call->agent, call->result, total, NULL, NULL); // nobody else has the block: no copy
  }
  return answer == GLECMA_BLOCK_DONE ? GLECMA_KSTATUS_DONE : block_not_had(call, answer);
}

/* The step to a new buffer. A text of one step is decoded before anything is made. A longer one is given a buffer of the most
 * it can come to, cut at the end; where that cannot be had, or is past `buffer_bytes`, the bytes are counted first, so that
 * an error of the text comes before one of the length, and a text that is mostly space is not refused for it. */
static GLECMA_KernelStatus decode_new(GLECMA_KernelCall * call, const Text * t, uint64_t * spent) {
  uint8_t piece[BUDGET + 2u];
  Decoder d;
  const size_t n = glecma_string_value_length(operand(call, 0));
  GLECMA_Progress * p = progress_operand(call, PROGRESS_DECODE);
  if (p != NULL) {
    d = *(const Decoder *)(const void *)glecma_progress_bytes(p);
  } else if (!decoder_begin(&d, t, n, SIZE_MAX)) {
    return refused(call, GLECMA_ERR_INTERNAL);
  }
  const uint64_t at = decoder_written(&d, t);
  const bool counting = p != NULL && p->phase == PHASE_COUNT;
  const Stepped stepped = decoder_step(&d, t, operand(call, 0), counting ? NULL : piece, spent);
  if (stepped == STEP_BAD) {
    return glecma_kernel_throw(call, t->hex ? GLECMA_ERROR_CODE_HEX_SYNTAX : GLECMA_ERROR_CODE_BASE64_SYNTAX, NULL);
  }
  if (stepped == STEP_ENDED) {
    return decode_ended(call, t, p, &d, at, piece);
  }
  if (p != NULL) {
    const GLECMA_Result r = glecma_handle_new(call->agent, operand(call, call->argc - 1u), &call->result, NULL);
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
  } else {
    GLECMA_Handle buffer = GLECMA_NO_HANDLE;
    GLECMA_BlockAnswer answer = GLECMA_BLOCK_DONE;
    GLECMA_Result r = result_buffer(call, t, t->hex ? n / 2u : gcu_base64_decoded_size_max(n), &buffer, &answer);
    if (r == GLECMA_OK) {
      r = glecma_progress_new(call->agent, false, 0, sizeof(Decoder), &call->result, NULL);
    }
    if (r != GLECMA_OK) {
      return refused(call, r);
    }
    p = glecma_progress_of(call->agent, word_of(call, call->result));
    p->kernel = PROGRESS_DECODE;
    p->phase = answer == GLECMA_BLOCK_DONE ? PHASE_STORE : PHASE_COUNT;
    if (answer == GLECMA_BLOCK_DONE) {
      glecma_progress_set_out(call->agent, p, word_of(call, buffer));
    }
  }
  p = glecma_progress_of(call->agent, word_of(call, call->result));
  *(Decoder *)(void *)glecma_progress_bytes(p) = d;
  if (p->phase == PHASE_STORE) {
    target_put(call, p->out, at, piece, (size_t)(decoder_written(&d, t) - at));
  }
  return GLECMA_KSTATUS_MORE;
}

static GLECMA_KernelStatus from_base64_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  const double last = glecma_number_value(operand(call, 2));
  const Text t = {false, operand(call, 1) == GLECMA_TRUE ? GCU_BASE64_ALPHABET_URL : GCU_BASE64_ALPHABET_STANDARD,
      last == 1.0       ? GCU_BASE64_LAST_CHUNK_STRICT
          : last == 2.0 ? GCU_BASE64_LAST_CHUNK_STOP_BEFORE_PARTIAL
                        : GCU_BASE64_LAST_CHUNK_LOOSE,
      3};
  return glecma_value_is_undefined(operand(call, 3)) ? decode_new(call, &t, spent) : decode_into(call, &t, spent);
}

static GLECMA_KernelStatus from_hex_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  const Text t = {true, GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_LAST_CHUNK_LOOSE, 1};
  return glecma_value_is_undefined(operand(call, 1)) ? decode_new(call, &t, spent) : decode_into(call, &t, spent);
}

/* Whether operand `i` is what a decode writes in: a Uint8Array, or undefined with the prototype of a buffer, or null, after it. */
static bool target_ok(const GLECMA_KernelCall * call, uint32_t i) {
  const GLECMA_Value v = operand(call, i);
  const GLECMA_Value proto = operand(call, i + 1u);
  return glecma_value_is_undefined(v) ? glecma_value_is_object(proto) || proto == GLECMA_NULL
                                      : glecma_typed_array_kind(call->agent, v) == GLECMA_KIND_UINT8;
}

/* uint8array_from_base64(string, url, last, view, proto, progress): FromBase64 (clause 23.3.3.7) into the view, the result
 * the list of the characters read and the bytes written; or, `view` undefined, to a new ArrayBuffer of that prototype.
 * `last` is 0 loose, 1 strict or 2 stop-before-partial. */
GLECMA_KernelStatus glecma_kernel_uint8array_from_base64(GLECMA_KernelCall * call) {
  if (call->argc != 6 || !glecma_value_is_string(operand(call, 0)) || !glecma_value_is_number(operand(call, 2)) || !target_ok(call, 3)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return incremental(call, from_base64_increment);
}

/* uint8array_from_hex(string, view, proto, progress): FromHex (clause 23.3.3.8), as above. */
GLECMA_KernelStatus glecma_kernel_uint8array_from_hex(GLECMA_KernelCall * call) {
  if (call->argc != 4 || !glecma_value_is_string(operand(call, 0)) || !target_ok(call, 1)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return incremental(call, from_hex_increment);
}

/* ---- Encoding --------------------------------------------------------------------------------------------------- */

/* What bytes are encoded as. */
typedef struct Encoding {
  bool hex;
  GCU_Base64_Alphabet alphabet;
  GCU_Base64_Encode_Padding padding;
} Encoding;

/* The characters `n` bytes come to. False for more than a size_t holds. */
static bool encoded_size(const Encoding * e, size_t n, size_t * out) {
  return e->hex ? gcu_hex_encoded_size(n, out) : gcu_base64_encoded_size(n, e->padding, out);
}

static GLECMA_KernelStatus encode_increment(GLECMA_KernelCall * call, const Encoding * e, uint64_t * spent) {
  GLECMA_Agent * agent = call->agent;
  uint8_t bytes[SLICE];
  char text[SLICE * 2u];
  GLECMA_Progress * p = progress_operand(call, PROGRESS_ENCODE);
  const GLECMA_Witness w = glecma_witness_of_view(agent, operand(call, 0), entry_order(p));
  const uint64_t at = p != NULL ? p->at : 0u;
  const uint64_t end = p != NULL ? p->end : w.length;
  if (w.out_of_bounds || w.length < end) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_VIEW_OUT_OF_BOUNDS, NULL);
  }
  const size_t n = end - at > SLICE ? (size_t)SLICE : (size_t)(end - at);
  size_t total = 0, before = 0, written = 0;
  if (!encoded_size(e, (size_t)end, &total) || total > agent->options[GLECMA_OPTION_STRING_UNITS]) {
    return glecma_kernel_throw(call, GLECMA_ERROR_CODE_STRING_LENGTH, NULL);
  }
  (void)encoded_size(e, (size_t)at, &before); // whole groups, so no padding
  glecma_raw_read(agent, &w, w.start + (size_t)at, bytes, n);
  const bool encoded = e->hex
      ? gcu_hex_encode(bytes, n, text, sizeof(text), &written) == GCU_HEX_OK
      : gcu_base64_encode(bytes, n, text, sizeof(text), e->alphabet, e->padding, &written) == GCU_BASE64_OK;
  if (!encoded) {
    return refused(call, GLECMA_ERR_INTERNAL);
  }
  GLECMA_Handle string = GLECMA_NO_HANDLE;
  GLECMA_Result r = p != NULL ? glecma_handle_new(agent, p->out, &string, NULL)
                              : glecma_string_new_space(agent, total, false, &string, NULL);
  const bool last = at + n == end;
  if (r == GLECMA_OK && !last) {
    r = p != NULL ? glecma_handle_new(agent, operand(call, call->argc - 1u), &call->result, NULL)
                  : glecma_progress_new(agent, false, 0, 0, &call->result, NULL);
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  glecma_string_write_latin1(word_of(call, string), (uint32_t)before, (const uint8_t *)text, written);
  *spent = n;
  if (last) {
    call->result = string;
    return GLECMA_KSTATUS_DONE;
  }
  p = glecma_progress_of(agent, word_of(call, call->result));
  p->kernel = PROGRESS_ENCODE;
  p->at = at + n;
  p->end = end;
  glecma_progress_set_out(agent, p, word_of(call, string));
  return GLECMA_KSTATUS_MORE;
}

static GLECMA_KernelStatus to_base64_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  const Encoding e = {false, operand(call, 1) == GLECMA_TRUE ? GCU_BASE64_ALPHABET_URL : GCU_BASE64_ALPHABET_STANDARD,
      operand(call, 2) == GLECMA_TRUE ? GCU_BASE64_ENCODE_PADDING_NONE : GCU_BASE64_ENCODE_PADDING_ALWAYS};
  return encode_increment(call, &e, spent);
}

static GLECMA_KernelStatus to_hex_increment(GLECMA_KernelCall * call, uint64_t * spent) {
  const Encoding e = {true, GCU_BASE64_ALPHABET_STANDARD, GCU_BASE64_ENCODE_PADDING_ALWAYS};
  return encode_increment(call, &e, spent);
}

/* uint8array_to_base64(view, url, omit, progress): the elements in base64 (clause 23.3.2.3 from its fifth step). */
GLECMA_KernelStatus glecma_kernel_uint8array_to_base64(GLECMA_KernelCall * call) {
  if (call->argc != 4 || glecma_typed_array_kind(call->agent, operand(call, 0)) != GLECMA_KIND_UINT8) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return incremental(call, to_base64_increment);
}

/* uint8array_to_hex(view, progress): the elements in hexadecimal (clause 23.3.2.4 from its third step). */
GLECMA_KernelStatus glecma_kernel_uint8array_to_hex(GLECMA_KernelCall * call) {
  if (call->argc != 2 || glecma_typed_array_kind(call->agent, operand(call, 0)) != GLECMA_KIND_UINT8) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  return incremental(call, to_hex_increment);
}
