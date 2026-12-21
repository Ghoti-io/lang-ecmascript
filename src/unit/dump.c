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
 * A sealed unit as text. The same on every target: numbers print as their
 * bits, offsets as integers, and nothing depends on a locale or an address.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "core/core_internal.h"
#include "unit/unit.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  const GLECMA_Allocator * a;
  char * text;
  size_t size;
  size_t capacity;
  bool failed;
} Out;

static void put(Out * o, const char * s, size_t n) {
  if (o->failed) {
    return;
  }
  if (o->capacity - o->size < n + 1u) {
    size_t next = o->capacity == 0 ? 1024u : o->capacity;
    while (next - o->size < n + 1u) {
      next *= 2u;
    }
    char * p = o->a->realloc_fn(o->a->ctx, o->text, next);
    if (p == NULL) {
      o->failed = true;
      return;
    }
    o->text = p;
    o->capacity = next;
  }
  memcpy(o->text + o->size, s, n);
  o->size += n;
  o->text[o->size] = '\0';
}

static void say(Out * o, const char * format, ...) {
  char line[256];
  va_list args;
  va_start(args, format);
  int n = vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  if (n > 0) {
    put(o, line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1u);
  }
}

static void text(Out * o, const char * s) {
  put(o, s, strlen(s));
}

/* A string in quotes: printable ASCII as itself, every other code unit escaped. */
static void quoted(Out * o, const GLECMA_UString * s) {
  text(o, "\"");
  for (uint32_t i = 0; i < s->length; i++) {
    uint16_t c = s->units[i];
    if (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') {
      char b = (char)c;
      put(o, &b, 1);
    }
    else {
      say(o, "\\u%04X", c);
    }
  }
  text(o, "\"");
}

static const char * const unit_kinds[] = {
    [GLECMA_FNKIND_FUNCTION] = "function",
    [GLECMA_FNKIND_GENERATOR] = "generator",
    [GLECMA_FNKIND_ASYNC_FUNCTION] = "async-function",
    [GLECMA_FNKIND_ASYNC_GENERATOR] = "async-generator",
    [GLECMA_FNKIND_ARROW] = "arrow",
    [GLECMA_FNKIND_ASYNC_ARROW] = "async-arrow",
    [GLECMA_FNKIND_METHOD] = "method",
    [GLECMA_FNKIND_GETTER] = "getter",
    [GLECMA_FNKIND_SETTER] = "setter",
    [GLECMA_FNKIND_CONSTRUCTOR] = "constructor",
    [GLECMA_FNKIND_DERIVED_CONSTRUCTOR] = "derived-constructor",
    [GLECMA_FNKIND_FIELD_INITIALIZER] = "field-initializer",
    [GLECMA_FNKIND_STATIC_BLOCK] = "static-block",
};

static const char * kind_name(uint32_t kind) {
  switch (kind) {
    case GLECMA_UNITKIND_SCRIPT:
      return "script";
    case GLECMA_UNITKIND_MODULE:
      return "module";
    case GLECMA_UNITKIND_EVAL:
      return "eval";
    default:
      return kind < sizeof(unit_kinds) / sizeof(unit_kinds[0]) && unit_kinds[kind] != NULL ? unit_kinds[kind]
                                                                                           : "?";
  }
}

typedef struct {
  uint32_t bit;
  const char * name;
} Bit;

static void bits(Out * o, uint32_t value, const Bit * names, size_t count) {
  if (value == 0) {
    text(o, " none");
    return;
  }
  for (size_t i = 0; i < count; i++) {
    if ((value & names[i].bit) != 0) {
      say(o, " %s", names[i].name);
    }
  }
}

static const Bit unit_flags[] = {
    {GLECMA_UNIT_STRICT, "strict"},
    {GLECMA_UNIT_USES_ARGUMENTS, "uses-arguments"},
    {GLECMA_UNIT_DIRECT_EVAL, "direct-eval"},
    {GLECMA_UNIT_HAS_WITH, "with"},
    {GLECMA_UNIT_NEEDS_THIS, "needs-this"},
    {GLECMA_UNIT_NEEDS_HOME_OBJECT, "needs-home-object"},
    {GLECMA_UNIT_NEEDS_NEW_TARGET, "needs-new-target"},
    {GLECMA_UNIT_GENERATOR, "generator"},
    {GLECMA_UNIT_ASYNC, "async"},
    {GLECMA_UNIT_MODULE_CODE, "module-code"},
    {GLECMA_UNIT_KEEPS_ARGUMENTS, "keeps-arguments"},
};

static const Bit context_flags[] = {
    {GLECMA_CONTEXT_STRICT, "strict"},
    {GLECMA_CONTEXT_NEW_TARGET, "new-target"},
    {GLECMA_CONTEXT_SUPER_PROPERTY, "super-property"},
    {GLECMA_CONTEXT_SUPER_CALL, "super-call"},
    {GLECMA_CONTEXT_FIELD_INITIALIZER, "field-initializer"},
    {GLECMA_CONTEXT_STATIC_BLOCK, "static-block"},
    {GLECMA_CONTEXT_YIELD, "yield"},
    {GLECMA_CONTEXT_AWAIT, "await"},
    {GLECMA_CONTEXT_MODULE, "module"},
    {GLECMA_FNCTX_DECLARATION, "declaration"},
    {GLECMA_UNCOMPILED_DYNAMIC, "dynamic"},
};

static const Bit summary_flags[] = {
    {GLECMA_SUMMARY_EVAL, "eval"},
    {GLECMA_SUMMARY_WITH, "with"},
    {GLECMA_SUMMARY_ARGUMENTS, "arguments"},
    {GLECMA_SUMMARY_SUPER, "super"},
};

static const char * const scope_kinds[] = {"?", "block", "function", "catch", "with", "global", "eval", "module",
    "class", "disposable"};
static const char * const handler_kinds[] = {"?", "catch", "finally", "iterator-close", "disposal"};
static const char * const location_kinds[GLECMA_LOCATION_KIND_COUNT] = {"", "statement", "call", "return",
    "resumption", "loop-test", "loop-update", "arrow-body", "debugger-statement"};
static const char * const site_kinds[GLECMA_SITE_KIND_COUNT] = {"none", "arithmetic", "comparison", "unary",
    "conversion", "call", "construct", "named", "keyed", "literal", "branch"};
static const char * const slot_kinds[] = {"none", "operand", "call-target", "element", "allocation", "branch"};
static const char * const roles[GLECMA_OPERAND_KIND_COUNT] = {"", "r", "w", "rw", "rawr", "raww", "range", "n",
    "imm", "flags", "id", "error", "depth", "env-r", "env-w", "env-rw", "name", "private", "scope", "site",
    "const", "string", "closure", "unit", "table", "fb", "to"};

static void number_constant(Out * o, uint64_t bits_value) {
  say(o, "number 0x%016" PRIx64, bits_value);
}

static void constant(Out * o, const GLECMA_Unit * u, uint32_t i, const uint32_t * child_number) {
  const GLECMA_Constant * k = &u->constants[i];
  switch (k->type) {
    case GLECMA_CONSTANT_NUMBER:
      number_constant(o, k->u.number_bits);
      break;
    case GLECMA_CONSTANT_BIGINT:
      say(o, "bigint %s0x", k->u.bigint.negative != 0 ? "-" : "");
      if (k->u.bigint.count == 0) {
        text(o, "0");
      }
      for (uint32_t w = k->u.bigint.count; w > 0; w--) {
        say(o, w == k->u.bigint.count ? "%" PRIx32 : "%08" PRIx32, k->u.bigint.words[w - 1u]);
      }
      break;
    case GLECMA_CONSTANT_STRING:
      text(o, "string ");
      quoted(o, &k->u.string);
      break;
    case GLECMA_CONSTANT_UNIT:
      say(o, "unit u%" PRIu32, child_number[i]);
      if (k->text_end != 0) {
        say(o, " text %" PRIu64 "..%" PRIu64, k->text_start, k->text_end);
      }
      break;
    case GLECMA_CONSTANT_TABLE:
      text(o, "table");
      for (uint32_t t = 0; t < k->u.table.count; t++) {
        say(o, " @%" PRIu32, k->u.table.targets[t]);
      }
      break;
    case GLECMA_CONSTANT_UNCOMPILED: {
      const GLECMA_Uncompiled * f = &k->u.uncompiled;
      say(o, "uncompiled range %" PRIu64 "..%" PRIu64, f->start, f->end);
      if (k->text_end != 0) {
        say(o, " text %" PRIu64 "..%" PRIu64, k->text_start, k->text_end);
      }
      say(o, " kind %s context", kind_name(f->kind));
      bits(o, f->flags, context_flags, sizeof(context_flags) / sizeof(context_flags[0]));
      text(o, "\n      private");
      for (uint32_t p = 0; p < f->private_name_count; p++) {
        text(o, " ");
        quoted(o, &u->names[f->private_names[p]]);
      }
      if (f->suspends != 0) {
        text(o, "\n      suspends");
        bits(o, f->suspends, unit_flags, sizeof(unit_flags) / sizeof(unit_flags[0]));
      }
      text(o, "\n      summary");
      bits(o, f->summary, summary_flags, sizeof(summary_flags) / sizeof(summary_flags[0]));
      text(o, " free");
      for (uint32_t p = 0; p < f->free_count; p++) {
        const GLECMA_FreeBinding * b = &f->free[p];
        text(o, " ");
        quoted(o, &u->names[b->name]);
        if (b->home == GLECMA_FREE_GLOBAL) {
          say(o, "=global kind %" PRIu32 "%s", (uint32_t)b->kind, b->check != 0 ? " check" : "");
        } else {
          say(o, "=env %" PRIu32 ":%" PRIu32 " kind %" PRIu32 "%s", b->hops, b->index, (uint32_t)b->kind,
              b->check != 0 ? " check" : "");
        }
      }
      say(o, "\n      ordinal %" PRIu32 " level %" PRIu32 " length %" PRIu32 " features %" PRIu32 " compiler-cap %" PRIu32,
          f->ordinal, f->level, f->formal_length, u->features.count, f->compiler_cap);
      break;
    }
    default:
      text(o, "?");
      break;
  }
}

static void operand(Out * o, const GLECMA_Unit * u, const GLECMA_Instruction * in, uint32_t i,
    const uint32_t * child_number) {
  int64_t x = in->operands[i];
  GLECMA_OperandKind kind = in->info->operands[i];
  say(o, "%s%s:", i == 0 ? " " : ", ", roles[kind]);
  switch (kind) {
    case GLECMA_OPERAND_R:
    case GLECMA_OPERAND_W:
    case GLECMA_OPERAND_RW:
      say(o, "r%" PRId64, x);
      break;
    case GLECMA_OPERAND_RAW_R:
    case GLECMA_OPERAND_RAW_W:
      say(o, "x%" PRId64, x);
      break;
    case GLECMA_OPERAND_RANGE:
      say(o, "r%" PRId64, x);
      break;
    case GLECMA_OPERAND_JUMP:
      say(o, "@%" PRId64, (int64_t)in->offset + x);
      break;
    case GLECMA_OPERAND_NAME:
    case GLECMA_OPERAND_PRIVNAME:
      quoted(o, &u->names[x]);
      break;
    case GLECMA_OPERAND_KVALUE:
    case GLECMA_OPERAND_KSTRING:
    case GLECMA_OPERAND_KCLOSURE:
    case GLECMA_OPERAND_KUNIT:
    case GLECMA_OPERAND_KTABLE:
      say(o, "k%" PRId64 " (", x);
      if (u->constants[x].type == GLECMA_CONSTANT_UNCOMPILED) {
        text(o, "uncompiled");
      }
      else {
        constant(o, u, (uint32_t)x, child_number);
      }
      text(o, ")");
      break;
    case GLECMA_OPERAND_FB:
      say(o, "%" PRId64 " (%s)", x, slot_kinds[glecma_site_slot_kind((GLECMA_SiteKind)u->feedback[x])]);
      break;
    default:
      say(o, "%" PRId64, x);
      break;
  }
}

static void code(Out * o, const GLECMA_Unit * u, const uint32_t * child_number) {
  GLECMA_Instruction in;
  uint32_t p = 0;
  for (uint32_t at = 0; at < u->code_size; at += in.length) {
    (void)glecma_decode(u->bytes, u->code_size, at, &in);
    say(o, "  @%-5" PRIu32 " %s%s", at, in.scale == 2 ? "wide " : in.scale == 4 ? "extra-wide " : "",
        in.info->name);
    for (uint32_t i = 0; i < in.info->operand_count; i++) {
      operand(o, u, &in, i, child_number);
    }
    while (p + 1u < u->position_count && u->positions[p + 1u].offset <= at) {
      p++;
    }
    const GLECMA_Position * pos = &u->positions[p];
    say(o, "  ; %" PRIu32 ":%" PRIu32 " (%" PRIu64 ")", pos->line, pos->column, pos->source_offset);
    if (pos->offset == at && pos->kind != GLECMA_LOCATION_NONE) {
      say(o, " %s", location_kinds[pos->kind]);
    }
    text(o, "\n");
  }
}

static void unit_text(Out * o, const GLECMA_Unit * u, uint32_t number, const uint32_t * child_number) {
  say(o, "unit u%" PRIu32 " %s ordinal %" PRIu32 " source %" PRIu64 "..%" PRIu64 "\n", number, kind_name(u->kind),
      u->ordinal, u->source_start, u->source_end);
  say(o, "core %" PRIu32 " sets", u->core_version);
  for (uint32_t i = 0; i < u->set_count; i++) {
    static const char * const set_names[] = {"?", "core", "privileged", "coverage", "disposal"};
    say(o, " %s@%" PRIu32, set_names[u->sets[i].id <= GLECMA_SET_DISPOSAL ? u->sets[i].id : 0],
        u->sets[i].version);
  }
  text(o, u->set_count == 0 ? " none\nflags" : "\nflags");
  bits(o, u->flags, unit_flags, sizeof(unit_flags) / sizeof(unit_flags[0]));
  text(o, "\nfeatures");
  for (uint32_t i = 0; i < u->features.count; i++) {
    say(o, " %s", u->features.names[i]);
  }
  static const char * const visibility[] = {"none", "public-builtin", "private-helper"};
  say(o, "%s\nprivileged %" PRIu32 " visibility %s\nidentity ", u->features.count == 0 ? " none" : "",
      u->privileged, visibility[u->visibility]);
  for (uint32_t i = 0; i < GLECMA_IDENTITY_SIZE; i++) {
    say(o, "%02x", u->identity[i]);
  }
  say(o, "\nslots %" PRIu32 " params %" PRIu32 " formal-length %" PRIu32 " raw", u->slot_count, u->param_count,
      u->formal_length);
  for (uint32_t i = 0; i < u->slot_count; i++) {
    if (u->slot_types[i] == GLECMA_SLOT_RAW) {
      say(o, " %" PRIu32, i);
    }
  }
  if (u->kind == GLECMA_UNITKIND_MODULE) {
    static const char * const kinds[] = {"import", "import-namespace", "export", "export-from", "export-namespace",
        "export-star"};
    text(o, "\nmodule");
    for (uint32_t i = 0; i < u->module_request_count; i++) {
      const GLECMA_ModuleRequest * m = &u->module_requests[i];
      say(o, "\n  request %" PRIu32 " n%" PRIu32, i, m->specifier);
      for (uint32_t j = 0; j < m->attribute_count; j++) {
        const GLECMA_ModuleAttribute * a = &u->module_attributes[m->attribute_first + j];
        say(o, " n%" PRIu32 "=n%" PRIu32, a->key, a->value);
      }
    }
    for (uint32_t i = 0; i < u->module_entry_count; i++) {
      const GLECMA_ModuleEntry * e = &u->module_entries[i];
      say(o, "\n  %s", e->kind < GLECMA_MODULE_ENTRY_COUNT ? kinds[e->kind] : "?");
      if (e->request != GLECMA_NO_INDEX) {
        say(o, " request %" PRIu32, e->request);
      }
      if (e->name != GLECMA_NO_INDEX) {
        say(o, " name n%" PRIu32, e->name);
      }
      if (e->local != GLECMA_NO_INDEX) {
        say(o, " local n%" PRIu32, e->local);
      }
    }
  }
  text(o, "\nwritten-params");
  for (uint32_t i = 0; i < u->written_param_count; i++) {
    say(o, " %" PRIu32, u->written_params[i]);
  }
  text(o, "\ncode\n");
  code(o, u, child_number);
  text(o, "constants\n");
  for (uint32_t i = 0; i < u->constant_count; i++) {
    say(o, "  k%" PRIu32 " ", i);
    constant(o, u, i, child_number);
    text(o, "\n");
  }
  text(o, "names\n");
  for (uint32_t i = 0; i < u->name_count; i++) {
    say(o, "  n%" PRIu32 " ", i);
    quoted(o, &u->names[i]);
    text(o, "\n");
  }
  text(o, "template-sites\n");
  for (uint32_t i = 0; i < u->site_count; i++) {
    const GLECMA_TemplateSite * s = &u->sites[i];
    say(o, "  s%" PRIu32, i);
    for (uint32_t j = 0; j < s->count; j++) {
      text(o, " raw ");
      quoted(o, &s->raw[j]);
      text(o, " cooked ");
      if (s->cooked_present[j] != 0) {
        quoted(o, &s->cooked[j]);
      }
      else {
        text(o, "undefined");
      }
    }
    text(o, "\n");
  }
  text(o, "scopes\n");
  for (uint32_t i = 0; i < u->scope_count; i++) {
    const GLECMA_UnitScope * s = &u->scopes[i];
    say(o, "  c%" PRIu32 " %s @%" PRIu32 "..@%" PRIu32, i, scope_kinds[s->kind], s->start, s->end);
    if (s->parent != GLECMA_NO_INDEX) {
      say(o, " parent c%" PRIu32, s->parent);
    }
    for (uint32_t j = 0; j < s->binding_count; j++) {
      const GLECMA_Binding * b = &s->bindings[j];
      text(o, "\n    ");
      quoted(o, &u->names[b->name]);
      static const char * const kinds[GLECMA_BKIND_COUNT] = {"var", "function", "let", "const", "class", "param",
          "function-name", "catch", "arguments", "annex-b"};
      say(o, " %s %" PRIu32 " %s%s", b->home == GLECMA_HOME_SLOT ? "slot" : "env", b->index,
          b->kind < GLECMA_BKIND_COUNT ? kinds[b->kind] : "?", b->tdz != 0 ? " tdz" : "");
    }
    text(o, "\n");
  }
  text(o, "handlers\n");
  for (uint32_t i = 0; i < u->handler_count; i++) {
    const GLECMA_Handler * h = &u->handlers[i];
    say(o, "  %s @%" PRIu32 "..@%" PRIu32 " to @%" PRIu32 " in r%" PRIu32 " flags %u\n", handler_kinds[h->kind],
        h->start, h->end, h->target, h->slot, h->flags);
  }
  text(o, "polls");
  for (uint32_t i = 0; i < u->poll_count; i++) {
    say(o, " @%" PRIu32, u->polls[i]);
  }
  text(o, "\npositions\n");
  for (uint32_t i = 0; i < u->position_count; i++) {
    const GLECMA_Position * pos = &u->positions[i];
    say(o, "  @%" PRIu32 " -> %" PRIu32 ":%" PRIu32 " (%" PRIu64 ") %s\n", pos->offset, pos->line, pos->column,
        pos->source_offset, pos->kind == GLECMA_LOCATION_NONE ? "none" : location_kinds[pos->kind]);
  }
  say(o, "block-ranges %" PRIu32 " counters %" PRIu32 "\n", u->block_count, u->counter_count);
  for (uint32_t i = 0; i < u->block_count; i++) {
    const GLECMA_BlockRange * b = &u->blocks[i];
    say(o, "  @%" PRIu32 " %" PRIu64 "..%" PRIu64 " counter %" PRIu32 "\n", b->offset, b->start, b->end,
        b->counter);
  }
  say(o, "feedback %" PRIu32 "\n", u->feedback_count);
  for (uint32_t i = 0; i < u->feedback_count; i++) {
    say(o, "  f%" PRIu32 " %s %s\n", i, site_kinds[u->feedback[i]],
        slot_kinds[glecma_site_slot_kind((GLECMA_SiteKind)u->feedback[i])]);
  }
}

/* The units of a tree in pre-order, without recursion: a unit's nested units
 * follow it, in constant order. */
GLECMA_Result glecma_unit_list(const GLECMA_Unit * root, const GLECMA_Allocator * allocator,
    const GLECMA_Unit *** out, uint32_t * out_count) {
  if (allocator == NULL) {
    allocator = glecma_allocator_default();
  }
  const GLECMA_Unit ** list = NULL;
  const GLECMA_Unit ** stack = NULL;
  size_t n = 0, capacity = 0, depth = 0, stack_capacity = 0;
  GLECMA_Result result = GLECMA_OK;
  const GLECMA_Unit * next = root;
  for (;;) {
    if (n == capacity) {
      capacity = capacity == 0 ? 8u : capacity * 2u;
      const GLECMA_Unit ** p = allocator->realloc_fn(allocator->ctx, list, capacity * sizeof(*p));
      if (p == NULL) {
        result = GLECMA_ERR_OOM;
        break;
      }
      list = p;
    }
    list[n++] = next;
    /* Push the children last first, so they come off in order. */
    bool ok = true;
    for (uint32_t i = next->constant_count; ok && i > 0; i--) {
      if (next->constants[i - 1u].type != GLECMA_CONSTANT_UNIT) {
        continue;
      }
      if (depth == stack_capacity) {
        stack_capacity = stack_capacity == 0 ? 8u : stack_capacity * 2u;
        const GLECMA_Unit ** p = allocator->realloc_fn(allocator->ctx, stack, stack_capacity * sizeof(*p));
        if (p == NULL) {
          ok = false;
          break;
        }
        stack = p;
      }
      stack[depth++] = next->constants[i - 1u].u.unit;
    }
    if (!ok || n >= UINT32_MAX) {
      result = GLECMA_ERR_OOM;
      break;
    }
    if (depth == 0) {
      break;
    }
    next = stack[--depth];
  }
  allocator->free_fn(allocator->ctx, stack);
  if (result != GLECMA_OK) {
    allocator->free_fn(allocator->ctx, list);
    return result;
  }
  *out = list;
  *out_count = (uint32_t)n;
  return GLECMA_OK;
}

GLECMA_Result glecma_unit_dump(const GLECMA_Unit * unit, const GLECMA_Allocator * allocator, char ** out,
    size_t * out_size) {
  if (allocator == NULL) {
    allocator = glecma_allocator_default();
  }
  if (unit == NULL || unit->code == NULL || out == NULL) {
    return GLECMA_ERR_INVALID;
  }
  if (allocator == NULL) {
    allocator = glecma_allocator_default();
  }
  *out = NULL;
  const GLECMA_Unit ** list = NULL;
  uint32_t count = 0;
  GLECMA_Result result = glecma_unit_list(unit, allocator, &list, &count);
  if (result != GLECMA_OK) {
    return result;
  }
  Out o = {allocator, NULL, 0, 0, false};
  /* The number in the list of the unit each unit constant names: pre-order
   * puts a unit's first nested unit just after it, and each next one after the
   * whole tree of the one before. */
  uint32_t * sizes = allocator->calloc_fn(allocator->ctx, count, sizeof(*sizes));
  if (sizes == NULL) {
    o.failed = true;
  }
  for (uint32_t n = count; !o.failed && n > 0; n--) {
    const GLECMA_Unit * u = list[n - 1u];
    uint32_t at = n;
    for (uint32_t i = 0; i < u->constant_count; i++) {
      if (u->constants[i].type == GLECMA_CONSTANT_UNIT) {
        at += sizes[at];
      }
    }
    sizes[n - 1u] = at - (n - 1u);
  }
  for (uint32_t n = 0; !o.failed && n < count; n++) {
    const GLECMA_Unit * u = list[n];
    uint32_t * numbers = allocator->calloc_fn(allocator->ctx, u->constant_count == 0 ? 1 : u->constant_count,
        sizeof(*numbers));
    if (numbers == NULL) {
      o.failed = true;
      break;
    }
    uint32_t at = n + 1u;
    for (uint32_t i = 0; i < u->constant_count; i++) {
      if (u->constants[i].type == GLECMA_CONSTANT_UNIT) {
        numbers[i] = at;
        at += sizes[at];
      }
    }
    unit_text(&o, u, n, numbers);
    allocator->free_fn(allocator->ctx, numbers);
  }
  allocator->free_fn(allocator->ctx, sizes);
  allocator->free_fn(allocator->ctx, list);
  if (o.failed) {
    allocator->free_fn(allocator->ctx, o.text);
    return GLECMA_ERR_OOM;
  }
  *out = o.text;
  if (out_size != NULL) {
    *out_size = o.size;
  }
  return GLECMA_OK;
}
