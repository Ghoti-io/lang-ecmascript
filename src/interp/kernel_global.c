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
 * The kernels of the global object's string functions (clauses 19.2.6 and B.2.1): the URI encoders and decoders,
 * escape and unescape. Each reads its string once, polling every ::GLECMA_KERNEL_POLL_INTERVAL code units, into a
 * scratch buffer of the agent's allocator, and makes the result at the end; a string too long is the RangeError of
 * any other string. Total over operands: the string is the first, the second says which of a pair.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "object/function.h"
#include "string/str.h"

#include <ghoti.io/cutil/allocator.h>

#include <string.h>

/** A growing run of UTF-16 code units. */
typedef struct Units {
  GLECMA_Agent * agent;
  uint16_t * data;
  size_t length, capacity;
  bool refused;
} Units;

static void push(Units * u, uint16_t c) {
  if (u->length == u->capacity) {
    size_t capacity = u->capacity != 0 ? u->capacity * 2u : 64u;
    uint16_t * data = gcu_allocator_realloc(u->agent->allocator, u->data, capacity * sizeof(uint16_t));
    if (data == NULL) {
      u->refused = true;
      return;
    }
    u->data = data;
    u->capacity = capacity;
  }
  u->data[u->length++] = c;
}

static void push_hex(Units * u, uint32_t value, int digits) {
  static const char hex[] = "0123456789ABCDEF";
  for (int shift = (digits - 1) * 4; shift >= 0; shift -= 4) {
    push(u, (uint16_t)hex[(value >> shift) & 0xFu]);
  }
}

static int hex_value(uint16_t c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  return -1;
}

/* The value of `digits` hexadecimal digits at `at`, or -1. */
static long hex_at(const uint16_t * s, size_t at, int digits) {
  long value = 0;
  for (int i = 0; i < digits; i++) {
    int d = hex_value(s[at + (size_t)i]);
    if (d < 0) {
      return -1;
    }
    value = value * 16 + d;
  }
  return value;
}

static bool is_alphanumeric(uint16_t c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

static bool is_one_of(uint16_t c, const char * set) {
  return c != 0 && c < 128u && strchr(set, (int)c) != NULL;
}

/* What a transformation of one string answered. */
typedef enum Answer {
  ANSWER_OK,
  ANSWER_MALFORMED, ///< A URIError.
  ANSWER_UNWIND,
} Answer;

/* Reports the code units read since the last report once a poll interval of them has gone by, or at the end. */
static bool transform_work(GLECMA_KernelCall * call, size_t at, size_t * reported, bool last) {
  if (!last && at - *reported < GLECMA_KERNEL_POLL_INTERVAL) {
    return true;
  }
  uint64_t n = (uint64_t)(at - *reported);
  *reported = at;
  return glecma_kernel_work(call, n);
}

#define URI_MARKS "-_.!~*'()"
#define URI_RESERVED ";/?:@&=+$,#"

/* Encode (clause 19.2.6.5); `whole` is encodeURI, which also keeps the reserved characters and '#'. */
static Answer uri_encode(GLECMA_KernelCall * call, const uint16_t * s, size_t n, bool whole, Units * out,
    size_t * reported) {
  for (size_t k = 0; k < n && !out->refused; k++) {
    if (!transform_work(call, k, reported, false)) {
      return ANSWER_UNWIND;
    }
    uint16_t c = s[k];
    if (is_alphanumeric(c) || is_one_of(c, URI_MARKS) || (whole && is_one_of(c, URI_RESERVED))) {
      push(out, c);
      continue;
    }
    uint32_t cp = c;
    if (c >= 0xDC00u && c <= 0xDFFFu) {
      return ANSWER_MALFORMED;
    }
    if (c >= 0xD800u && c <= 0xDBFFu) {
      if (k + 1 >= n || s[k + 1] < 0xDC00u || s[k + 1] > 0xDFFFu) {
        return ANSWER_MALFORMED;
      }
      cp = 0x10000u + (((uint32_t)c - 0xD800u) << 10) + ((uint32_t)s[++k] - 0xDC00u);
    }
    uint8_t octets[4];
    int count;
    if (cp < 0x80u) {
      octets[0] = (uint8_t)cp;
      count = 1;
    } else if (cp < 0x800u) {
      octets[0] = (uint8_t)(0xC0u | (cp >> 6));
      octets[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
      count = 2;
    } else if (cp < 0x10000u) {
      octets[0] = (uint8_t)(0xE0u | (cp >> 12));
      octets[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
      octets[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
      count = 3;
    } else {
      octets[0] = (uint8_t)(0xF0u | (cp >> 18));
      octets[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
      octets[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
      octets[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
      count = 4;
    }
    for (int i = 0; i < count; i++) {
      push(out, '%');
      push_hex(out, octets[i], 2);
    }
  }
  return ANSWER_OK;
}

/* Decode (clause 19.2.6.6); `whole` is decodeURI, which leaves the escape of a reserved character or '#' as it is. */
static Answer uri_decode(GLECMA_KernelCall * call, const uint16_t * s, size_t n, bool whole, Units * out,
    size_t * reported) {
  for (size_t k = 0; k < n && !out->refused; k++) {
    if (!transform_work(call, k, reported, false)) {
      return ANSWER_UNWIND;
    }
    if (s[k] != '%') {
      push(out, s[k]);
      continue;
    }
    long first = k + 3 <= n ? hex_at(s, k + 1, 2) : -1;
    if (first < 0) {
      return ANSWER_MALFORMED;
    }
    size_t start = k;
    k += 2;
    if (first < 0x80) {
      if (whole && is_one_of((uint16_t)first, URI_RESERVED)) {
        for (size_t i = start; i <= k; i++) {
          push(out, s[i]);
        }
      } else {
        push(out, (uint16_t)first);
      }
      continue;
    }
    // The first octet says how many there are and the least code point that needs them.
    int count;
    uint32_t cp, least;
    if (first >= 0xC2 && first <= 0xDF) {
      count = 2;
      cp = (uint32_t)first & 0x1Fu;
      least = 0x80u;
    } else if (first >= 0xE0 && first <= 0xEF) {
      count = 3;
      cp = (uint32_t)first & 0x0Fu;
      least = 0x800u;
    } else if (first >= 0xF0 && first <= 0xF4) {
      count = 4;
      cp = (uint32_t)first & 0x07u;
      least = 0x10000u;
    } else {
      return ANSWER_MALFORMED;
    }
    for (int j = 1; j < count; j++) {
      k++;
      long next = k + 3 <= n && s[k] == '%' ? hex_at(s, k + 1, 2) : -1;
      if (next < 0x80 || next > 0xBF) {
        return ANSWER_MALFORMED;
      }
      cp = (cp << 6) | ((uint32_t)next & 0x3Fu);
      k += 2;
    }
    if (cp < least || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
      return ANSWER_MALFORMED;
    }
    if (cp >= 0x10000u) {
      cp -= 0x10000u;
      push(out, (uint16_t)(0xD800u + (cp >> 10)));
      push(out, (uint16_t)(0xDC00u + (cp & 0x3FFu)));
    } else {
      push(out, (uint16_t)cp);
    }
  }
  return ANSWER_OK;
}

/* escape (clause B.2.1.1). */
static Answer escape(GLECMA_KernelCall * call, const uint16_t * s, size_t n, bool unused, Units * out,
    size_t * reported) {
  (void)unused;
  for (size_t k = 0; k < n && !out->refused; k++) {
    if (!transform_work(call, k, reported, false)) {
      return ANSWER_UNWIND;
    }
    uint16_t c = s[k];
    if (is_alphanumeric(c) || is_one_of(c, "@*_+-./")) {
      push(out, c);
    } else if (c < 256u) {
      push(out, '%');
      push_hex(out, c, 2);
    } else {
      push(out, '%');
      push(out, 'u');
      push_hex(out, c, 4);
    }
  }
  return ANSWER_OK;
}

/* unescape (clause B.2.1.2). */
static Answer unescape(GLECMA_KernelCall * call, const uint16_t * s, size_t n, bool unused, Units * out,
    size_t * reported) {
  (void)unused;
  for (size_t k = 0; k < n && !out->refused; k++) {
    if (!transform_work(call, k, reported, false)) {
      return ANSWER_UNWIND;
    }
    uint16_t c = s[k];
    if (c == '%') {
      long value;
      if (k + 6 <= n && s[k + 1] == 'u' && (value = hex_at(s, k + 2, 4)) >= 0) {
        c = (uint16_t)value;
        k += 5;
      } else if (k + 3 <= n && (value = hex_at(s, k + 1, 2)) >= 0) {
        c = (uint16_t)value;
        k += 2;
      }
    }
    push(out, c);
  }
  return ANSWER_OK;
}

typedef Answer (*Transform)(GLECMA_KernelCall *, const uint16_t *, size_t, bool, Units *, size_t *);

/* The shared body: the string's units, the transformation, the result string or what it threw. Anything but a string
 * answers undefined. */
static GLECMA_KernelStatus transform(GLECMA_KernelCall * call, Transform run) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Value v = GLECMA_UNDEFINED, mode = GLECMA_UNDEFINED;
  if (call->argc < 1 || call->argc > 2 || glecma_handle_get(agent, call->args[0], &v) != GLECMA_OK ||
      (call->argc == 2 && glecma_handle_get(agent, call->args[1], &mode) != GLECMA_OK)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_string(v)) {
    call->failure = glecma_handle_new(agent, GLECMA_UNDEFINED, &call->result, NULL);
    return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
  }
  bool whole = glecma_value_is_number(mode) && glecma_number_value(mode) != 0.0;
  // The units are copied before the first poll, after which the string's cell may have moved.
  size_t n = glecma_string_value_length(v);
  uint16_t * units = gcu_allocator_malloc(agent->allocator, (n != 0 ? n : 1u) * sizeof(uint16_t));
  if (units == NULL) {
    call->failure = GLECMA_ERR_OOM;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  for (size_t i = 0; i < n; i++) {
    units[i] = glecma_string_value_unit_at(v, (uint32_t)i);
  }
  Units out = {agent, NULL, 0, 0, false};
  size_t reported = 0;
  Answer answer = run(call, units, n, whole, &out, &reported);
  gcu_allocator_free(agent->allocator, units);
  GLECMA_KernelStatus status = GLECMA_KSTATUS_RETRY_MEMORY;
  if (answer == ANSWER_UNWIND || (answer == ANSWER_OK && !transform_work(call, n, &reported, true))) {
    status = GLECMA_KSTATUS_UNWIND;
  } else if (answer == ANSWER_MALFORMED) {
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    if (glecma_outcome_prepare(agent, &o, NULL) == GLECMA_OK &&
        glecma_throw_code(agent, &o, GLECMA_ERROR_CODE_URI_MALFORMED, NULL, NULL) == GLECMA_OK) {
      status = GLECMA_KSTATUS_THREW;
    } else {
      call->failure = GLECMA_ERR_OOM;
    }
  } else if (out.refused) {
    call->failure = GLECMA_ERR_OOM;
  } else {
    static const uint16_t none[1] = {0};
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    GLECMA_Result r = glecma_string_from_utf16(agent, out.data != NULL ? out.data : none, out.length, &call->result, &f);
    if (r == GLECMA_OK) {
      status = GLECMA_KSTATUS_DONE;
    } else if (r == GLECMA_ERR_LIMIT && f.limit != NULL) {
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      if (glecma_outcome_prepare(agent, &o, NULL) == GLECMA_OK &&
          glecma_throw_code(agent, &o, GLECMA_ERROR_CODE_STRING_LENGTH, NULL, NULL) == GLECMA_OK) {
        status = GLECMA_KSTATUS_THREW;
      } else {
        call->failure = r;
      }
    } else {
      call->failure = r;
    }
  }
  if (out.data != NULL) {
    gcu_allocator_free(agent->allocator, out.data);
  }
  return status;
}

/* uri_encode(string, whole) and uri_decode(string, whole): clause 19.2.6. */
GLECMA_KernelStatus glecma_kernel_uri_encode(GLECMA_KernelCall * call) {
  return transform(call, uri_encode);
}

GLECMA_KernelStatus glecma_kernel_uri_decode(GLECMA_KernelCall * call) {
  return transform(call, uri_decode);
}

/* global_escape(string) and global_unescape(string): clause B.2.1. */
GLECMA_KernelStatus glecma_kernel_global_escape(GLECMA_KernelCall * call) {
  return transform(call, escape);
}

GLECMA_KernelStatus glecma_kernel_global_unescape(GLECMA_KernelCall * call) {
  return transform(call, unescape);
}
