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
 * Regular expression literals (clause 13.2.7.1): the pattern and the flags of
 * a literal are an early error unless `regex`'s ECMAScript front end accepts
 * them, so the two libraries never disagree about what a literal means.
 *
 * Only the front end runs: the pattern is parsed and released, never
 * compiled, so a literal costs what reading it costs and nothing at run time
 * depends on this check. The pattern is handed over as its UTF-16 code units,
 * which is what ECMA-262 reads: the source's own when it is UTF-16, and a copy
 * made from its bytes when it is UTF-8. The flags are checked by the function
 * a compile at run time uses (regexp/program.h).
 *
 * The check does not read a node (builder.h): the pattern comes from the
 * source, so a literal inside a function body that the checking builder did
 * not build is validated exactly as a built one is.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "parse/parser.h"
#include "regexp/program.h"

#include <ghoti.io/regex/regex.h>

#include <string.h>

// The code points of the source between two offsets, as code units. `out` is
// NULL to count. The walk ends before the code point that would pass `stop`
// units; `*at` is its source offset.
static size_t units_of(Parser * p, size_t from, size_t to, uint16_t * out, size_t stop, size_t * at) {
  size_t length = 0;
  size_t offset = from;
  while (offset < to) {
    size_t step = 0;
    const uint32_t cp = glecma_lex_cp(&p->text, offset, &step);
    if (cp == GLECMA_LEX_NONE || cp == GLECMA_LEX_BAD) {
      parser_fail_result(p, GLECMA_ERR_INTERNAL);
    }
    const size_t width = cp >= 0x10000u ? 2u : 1u;
    if (length + width > stop) {
      break;
    }
    if (out != NULL) {
      if (width == 2u) {
        out[length] = (uint16_t)(0xD800u + ((cp - 0x10000u) >> 10));
        out[length + 1u] = (uint16_t)(0xDC00u + ((cp - 0x10000u) & 0x3FFu));
      } else {
        out[length] = (uint16_t)cp;
      }
    }
    length += width;
    offset += step;
  }
  if (at != NULL) {
    *at = offset;
  }
  return length;
}

// An upper bound on the levels of nesting a pattern can have: its opening
// parentheses and brackets, which is what regex's recursion is made of.
static size_t nesting_bound(Parser * p, size_t from, size_t to) {
  size_t count = 0;
  for (size_t offset = from; offset < to; offset++) {
    uint32_t unit = glecma_lex_unit(&p->text, offset);
    if (unit == '(' || unit == '[') {
      count++;
    }
  }
  return count < GLECMA_REGEXP_NESTING ? count : GLECMA_REGEXP_NESTING;
}

static GLECMA_NORETURN void fail_at_offset(Parser * p, uint32_t rule, size_t offset) {
  GLECMA_Location at = {0, 0, 0};
  (void)glecma_source_location(p->source, offset, &at);
  parser_fail(p, rule, &at);
}

// An allocator that passes every request to the parse's own and remembers
// whether it was ever refused.
typedef struct {
  GLECMA_Allocator allocator;
  const GLECMA_Allocator * inner;
  bool refused;
} WatchedAllocator;

static void * watch_malloc(void * ctx, size_t size) {
  WatchedAllocator * w = (WatchedAllocator *)ctx;
  void * p = w->inner->malloc_fn(w->inner->ctx, size);
  w->refused = w->refused || p == NULL;
  return p;
}

static void * watch_calloc(void * ctx, size_t count, size_t size) {
  WatchedAllocator * w = (WatchedAllocator *)ctx;
  void * p = w->inner->calloc_fn(w->inner->ctx, count, size);
  w->refused = w->refused || p == NULL;
  return p;
}

static void * watch_realloc(void * ctx, void * old, size_t size) {
  WatchedAllocator * w = (WatchedAllocator *)ctx;
  void * p = w->inner->realloc_fn(w->inner->ctx, old, size);
  w->refused = w->refused || p == NULL;
  return p;
}

static void watch_free(void * ctx, void * p) {
  WatchedAllocator * w = (WatchedAllocator *)ctx;
  w->inner->free_fn(w->inner->ctx, p);
}

static void watch_init(WatchedAllocator * w, const GLECMA_Allocator * inner) {
  w->allocator.ctx = w;
  w->allocator.malloc_fn = watch_malloc;
  w->allocator.calloc_fn = watch_calloc;
  w->allocator.realloc_fn = watch_realloc;
  w->allocator.free_fn = watch_free;
  w->inner = inner;
  w->refused = false;
}

void parse_validate_regexp(Parser * p, const GLECMA_Token * literal) {
  // The front end recurses over the pattern's groups: the stack for it must
  // be there before anything is allocated.
  const size_t pattern_from = literal->start.offset + 1;
  const size_t pattern_to = literal->regexp_flags_offset - 1;
  parser_check_stack_for(p, (uint64_t)GRX_COMPILE_STACK_BASE +
          (uint64_t)GRX_COMPILE_STACK_PER_LEVEL * nesting_bound(p, pattern_from, pattern_to));
  const size_t flags_from = literal->regexp_flags_offset;
  const size_t flags_to = literal->end.offset;

  uint32_t flags = 0;
  for (size_t offset = flags_from; offset < flags_to; offset++) {
    if (!glecma_regexp_flag_add(&flags, glecma_lex_unit(&p->text, offset))) {
      fail_at_offset(p, GLECMA_RULE_REGEXP_FLAG_SET, flags_from);
    }
  }

  // The pattern's code units: the source's, or a copy made from its bytes.
  GRX_TextView view = {NULL, 0, GRX_TEXT_UTF16};
  uint16_t * copy = NULL;
  if (p->text.u16 != NULL) {
    view.data = p->text.u16 + pattern_from;
    view.length = pattern_to - pattern_from;
  } else {
    view.length = units_of(p, pattern_from, pattern_to, NULL, SIZE_MAX, NULL);
    copy = (uint16_t *)p->allocator->malloc_fn(p->allocator->ctx, (view.length + 1u) * sizeof(uint16_t));
    if (copy == NULL) {
      parser_fail_result(p, GLECMA_ERR_OOM);
    }
    (void)units_of(p, pattern_from, pattern_to, copy, SIZE_MAX, NULL);
    view.data = copy;
  }
  GRX_Limits limits;
  grx_limits_unlimited(&limits);
  // The literal's own nesting counts against the parse's (a cap of zero in regex
  // means none, so the least it is given is one level), and its nodes against
  // the parse's node cap.
  const uint64_t levels_left = p->max_nesting > p->depth ? p->max_nesting - p->depth : 1;
  limits.max_nesting_depth = levels_left < GLECMA_REGEXP_NESTING ? (size_t)levels_left
                                                          : GLECMA_REGEXP_NESTING;
  limits.max_pattern_length = view.length > 0 ? view.length : 1;
  limits.max_nodes = p->max_nodes > p->nodes ? (size_t)(p->max_nodes - p->nodes) : 1;
  GRX_Pattern * parsed = NULL;
  GRX_Error error;
  grx_error_clear(&error);
  const GRX_DialectOptions dialect = {GLECMA_REGEXP_EDITION, 0};
  // regex is given an allocator that notes a refusal, because regex answers
  // "out of memory" when a node cap of exactly the size a pattern needs less
  // one is met, with no allocation refused: that is the cap (`nodes`), and not
  // memory running out, and only a refusal the caller's allocator made is the
  // second.
  WatchedAllocator watch;
  watch_init(&watch, p->allocator);
  const GRX_Result r = grx_pattern_parse_polled(&view, GRX_SYNTAX_ECMASCRIPT, glecma_regexp_options(flags), &dialect,
      &limits, &watch.allocator, NULL, NULL, &error, &parsed);
  if (copy != NULL) {
    p->allocator->free_fn(p->allocator->ctx, copy);
  }
  if (r == GRX_OK) {
    const size_t built = grx_pattern_node_count(parsed);
    grx_pattern_free(parsed);
    // What the front end built is charged to the parse's node cap like any node.
    if (built > p->max_nodes - p->nodes) {
      parser_fail_limit(p, "nodes");
    }
    p->nodes += built;
    return;
  }
  switch (r) {
    case GRX_ERR_SYNTAX: {
      // regex answers where in the pattern, in code units.
      size_t at = pattern_from;
      if (error.offset != GRX_NPOS) {
        if (p->text.u16 != NULL) {
          at = pattern_from + error.offset;
        } else {
          (void)units_of(p, pattern_from, pattern_to, NULL, error.offset, &at);
        }
      }
      fail_at_offset(p, GLECMA_RULE_REGEXP_PATTERN, at);
    }
    case GRX_ERR_LIMIT:
      parser_fail_limit(p, error.diag == GRX_DIAG_LIMIT_NESTING_DEPTH ? "nesting"
          : error.diag == GRX_DIAG_LIMIT_NODES ? "nodes" : "literal_length");
    case GRX_ERR_OOM:
      if (!watch.refused) {
        parser_fail_limit(p, "nodes");
      }
      parser_fail_result(p, GLECMA_ERR_OOM);
    case GRX_ERR_UNSUPPORTED:
      // regex's ECMAScript dialect reads every pattern of the edition and
      // never answers this for a literal's pattern or flags (a pattern it
      // could not read would be a defect of the two libraries together, and
      // is neither a syntax error of the program nor "a feature the build does
      // not define", which is all ERR_UNSUPPORTED means here).
      parser_fail_result(p, GLECMA_ERR_INTERNAL);
    default:
      parser_fail_result(p, GLECMA_ERR_INTERNAL);
  }
}
