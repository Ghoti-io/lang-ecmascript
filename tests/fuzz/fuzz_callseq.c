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
 * The call-sequence harness: an input chooses a sequence of calls of the built-ins (the function rows of the property
 * tables, src/builtins/builtins.def) over a pool of hostile values (tests/adversarial_operands.h), each call's result or
 * error replacing its receiver in the pool, so that a later call meets what an earlier one made or damaged. The run has a
 * fuel budget and a memory limit, both small, and the heap verifies and aborts. What it holds to needs no reference
 * model: the run finishes, or ends at a limit (the fuel unwind, the memory pause), never for an internal reason; under
 * the sanitizers nothing is out of bounds, freed early or left behind.
 *
 * The first byte picks the fuel budget and the memory limit; each call is then five bytes: the row (two, low first), and
 * the slots of the receiver and the two arguments.
 *
 * Built twice: by `make fuzz-callseq` under libFuzzer, and by `make fuzz-replay` as a plain program over the seed corpus
 * (tests/fuzz/make-callseq-seeds.py).
 */

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "../adversarial_operands.h"
#include "agent/agent.h"
#include "builtins/builtins.h"
#include "compile/compile.h"
#include "fuzz_common.h"
#include "interp/interp.h"
#include "key/key.h"
#include "object/object.h"
#include "realm/realm.h"
#include "unit/records.h"

#include <ghoti.io/runtime-core/b/run.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/options.h>

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CALLS 24u

typedef struct {
  char * text;
  size_t length, capacity;
} Text;

static void append(Text * t, const char * format, ...) {
  for (;;) {
    va_list args;
    va_start(args, format);
    int n = vsnprintf(t->text + t->length, t->capacity - t->length, format, args);
    va_end(args);
    check(n >= 0);
    if ((size_t)n < t->capacity - t->length) {
      t->length += (size_t)n;
      return;
    }
    t->capacity = (t->capacity + (size_t)n) * 2u;
    t->text = (char *)realloc(t->text, t->capacity);
    check(t->text != NULL);
  }
}

// The function rows that a program can reach, in table order.
static size_t function_rows(const GLECMA_PropertyRow ** out, size_t capacity) {
  size_t n = 0;
  for (size_t i = 0; i < glecma_builtin_row_count && n < capacity; i++) {
    const GLECMA_PropertyRow * r = &glecma_builtin_rows[i];
    if (r->type == GLECMA_ROW_FUNCTION && r->owner <= (uint16_t)GLECMA_INTRINSIC_COUNT) {
      out[n++] = r;
    }
  }
  return n;
}

// Defines the global `__h<owner>` for the holder of every row's property; false in `held` for one the realm lacks.
static void define_holders(GLECMA_Agent * agent, GLECMA_Handle realm, const GLECMA_PropertyRow ** rows, size_t count,
    bool * held) {
  GLECMA_Handle global = GLECMA_NO_HANDLE;
  check(glecma_realm_global_object(agent, realm, &global, NULL) == GLECMA_OK);
  for (size_t i = 0; i < count; i++) {
    uint16_t owner = rows[i]->owner;
    if (held[owner]) {
      continue;
    }
    GLECMA_Handle holder = global;
    if (owner != (uint16_t)GLECMA_INTRINSIC_COUNT) {
      bool populated = false;
      check(glecma_realm_intrinsic(agent, realm, (GLECMA_Intrinsic)owner, &holder, &populated, NULL) == GLECMA_OK);
      if (!populated) {
        continue;
      }
    }
    char name[16];
    int length = snprintf(name, sizeof name, "__h%u", (unsigned)owner);
    GLECMA_Handle key = GLECMA_NO_HANDLE;
    check(glecma_key_from_latin1(agent, (const uint8_t *)name, (size_t)length, &key, NULL) == GLECMA_OK);
    GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
    d.fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_CONFIGURABLE;
    d.writable = d.configurable = true;
    d.value = holder;
    bool ok = false;
    check(glecma_object_define_own_property(agent, global, key, &d, &ok, NULL) == GLECMA_OK);
    check(ok);
    held[owner] = true;
  }
}

static void program(Text * t, const uint8_t * data, size_t size, const GLECMA_PropertyRow ** rows, size_t count,
    const bool * held) {
  append(t, "var P = [");
  for (size_t i = 0; i < GLECMA_ADVERSARIAL_OPERANDS; i++) {
    append(t, "%s%s", i == 0 ? "" : ", ", glecma_adversarial_operands[i]);
  }
  append(t, "];\nvar go = Function.prototype.call.bind(Function.prototype.call);\nvar F = [];\n");
  // The functions are taken before the first call, which may replace any of them.
  for (size_t at = 1, n = 0; at + 5u <= size && n < MAX_CALLS; at += 5u, n++) {
    const GLECMA_PropertyRow * row = rows[((size_t)data[at] | ((size_t)data[at + 1u] << 8)) % count];
    if (!held[row->owner]) {
      append(t, "F.push(undefined);\n");
      continue;
    }
    const int symbol = row->key[0] == '@' && row->key[1] == '@';
    const char * open = symbol ? "Symbol." : "\"";
    const char * close = symbol ? "" : "\"";
    const char * key = symbol ? row->key + 2 : row->key;
    if (row->role == GLECMA_ROLE_DATA) {
      append(t, "F.push(__h%u[%s%s%s]);\n", (unsigned)row->owner, open, key, close);
    } else {
      append(t, "F.push(Object.getOwnPropertyDescriptor(__h%u, %s%s%s).%s);\n", (unsigned)row->owner, open, key, close,
          row->role == GLECMA_ROLE_GETTER ? "get" : "set");
    }
  }
  for (size_t at = 1, n = 0; at + 5u <= size && n < MAX_CALLS; at += 5u, n++) {
    const unsigned receiver = data[at + 2u] % (unsigned)GLECMA_ADVERSARIAL_OPERANDS;
    append(t, "try { P[%u] = go(F[%u], P[%u], P[%u], P[%u]); } catch (e) { P[%u] = e; }\n", receiver, (unsigned)n,
        receiver, data[at + 3u] % (unsigned)GLECMA_ADVERSARIAL_OPERANDS,
        data[at + 4u] % (unsigned)GLECMA_ADVERSARIAL_OPERANDS, receiver);
  }
  append(t, "0;\n");
}

static void run(const uint8_t * data, size_t size) {
  if (size < 6u) {
    return;
  }
  static const GLECMA_PropertyRow * rows[2048];
  static size_t count = 0;
  if (count == 0) {
    count = function_rows(rows, sizeof rows / sizeof rows[0]);
    check(count != 0);
  }

  GRCORE_Group * group = NULL;
  GRCORE_Context * ctx = NULL;
  GRHEAP_Heap * heap = NULL;
  GRCORE_Options * options = NULL;
  GRHEAP_Options * hoptions = NULL;
  check(grcore_group_create(NULL, NULL, &group) == GRCORE_OK);
  check(grcore_options_create(NULL, &options) == GRCORE_OK);
  check(grcore_options_set_memory_bytes(options, (data[0] & 1u) != 0 ? 4u << 20 : 32u << 20) == GRCORE_OK);
  check(grcore_options_set_capabilities(options, GRCORE_CAPABILITIES_ALL) == GRCORE_OK);
  check(grcore_group_set_memory_limit(group, 128u << 20) == GRCORE_OK); // the budget does not pay for shared memory
  check(grcore_context_create(group, options, &ctx) == GRCORE_OK);
  grcore_options_destroy(options);
  check(grheap_options_create(NULL, &hoptions) == GRHEAP_OK);
  check(grheap_options_set_mode(hoptions, GRHEAP_MODE_COLLECTED) == GRHEAP_OK);
  grheap_options_set_verify(hoptions, GRHEAP_VERIFY_ABORT);
  check(grheap_heap_create(ctx, hoptions, &heap) == GRHEAP_OK);
  grheap_options_destroy(hoptions);
  GLECMA_Agent * agent = NULL;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  check(glecma_agent_attach(ctx, &failure, &agent) == GLECMA_OK);
  check(glecma_scope_open(agent, NULL) == GLECMA_OK);
  GLECMA_Handle realm = GLECMA_NO_HANDLE, record = GLECMA_NO_HANDLE;
  check(glecma_realm_create(agent, GLECMA_REALM_HOST_HELD, NULL, &realm, NULL) == GLECMA_OK);
  check(glecma_realm_set_current(agent, realm, NULL) == GLECMA_OK);
  static bool held[2048];
  memset(held, 0, sizeof held);
  define_holders(agent, realm, rows, count, held);

  Text text = {(char *)malloc(4096), 0, 4096};
  check(text.text != NULL);
  program(&text, data, size, rows, count, held);

  GLECMA_Source * source = NULL;
  GLECMA_Tree * tree = NULL;
  GLECMA_Unit * unit = NULL;
  GLECMA_ParseOptions parse = GLECMA_PARSE_OPTIONS_INIT;
  check(glecma_source_create_utf8(text.text, text.length, NULL, NULL, NULL, &source) == GLECMA_OK);
  check(glecma_parse(source, &parse, NULL, NULL, &tree) == GLECMA_OK);
  check(glecma_compile(tree, NULL, NULL, NULL, NULL, &unit) == GLECMA_OK);
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  check(glecma_unit_record_bind(agent, realm, unit->identity, unit->ordinal, &record, NULL) == GLECMA_OK);
  check(glecma_unit_record_install(agent, record, unit, NULL) == GLECMA_OK);
  check(glecma_run_prepare_script(agent, record, GLECMA_NO_HANDLE, NULL) == GLECMA_OK);

  uint64_t scope = 0;
  check(grcore_context_fuel_scope_open(ctx, (data[0] & 2u) != 0 ? 20000u : 400000u, GRCORE_SCOPE_POLICY_UNWIND,
            &scope) == GRCORE_OK);
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  GRCORE_Result result = grcore_run(ctx, glecma_agent_entry, agent, &outcome);
  // Every call is in a try, so what ends the run is its end or a limit.
  check(result == GRCORE_OK || result == GRCORE_ERR_LIMIT);
  check(glecma_interp_reason(agent) != GLECMA_REASON_INTERNAL);
  (void)grcore_context_fuel_scope_close(ctx, scope);

  check(grcore_context_destroy(ctx) == GRCORE_OK);
  check(grcore_group_destroy(group) == GRCORE_OK);
  glecma_unit_release(unit);
  free(text.text);
}

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  run(data, size);
  return 0;
}
