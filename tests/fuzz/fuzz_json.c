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
 * The harness of the JSON reader (src/json/reader.h): an input is a text, which is read whole, in parts of one unit of work and in parts of
 * a few; what the reader says of it is what a second one says (tests/json_model.h), the unit it is wrong at among it, and the values
 * are the same.
 *
 * The first byte: bit 0, the units are of sixteen bits, low byte first, else of eight; bit 1, only 8 containers may be open; bit 2, records are
 * kept; bits 3 to 7, the parts of a few are of that many units and 2.
 *
 * Built twice: by `make fuzz-json` under libFuzzer, and by `make fuzz-replay` as a plain program over the corpus (tests/fuzz/make-json-seeds.py).
 */

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "../json_model.h"
#include "fuzz_common.h"
#include "json/reader.h"
#include "realm/realm.h"

#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/options.h>

#define MAX_UNITS 4096u
/* With records, each record holds its value, so comparing two results walks the value under every record again: the
 * cost grows with the square of the nesting. This many units keeps the deepest text far inside a fuzzing run's limit
 * for one input. */
#define MAX_RECORD_UNITS 1024u

static bool no_work(void * context, uint64_t units) {
  (void)context;
  (void)units;
  return true;
}

static GLECMA_JsonStep read_in(GLECMA_Agent * agent, GLECMA_Handle text, bool records, uint64_t nesting, uint32_t units, GLECMA_Handle * out,
    uint32_t * out_at) {
  GLECMA_Handle reader = GLECMA_NO_HANDLE;
  GLECMA_WorkPoll poll = {no_work, NULL, false};
  check(glecma_handle_new(agent, GLECMA_UNDEFINED, out, NULL) == GLECMA_OK);
  check(glecma_json_reader_new(agent, records, nesting, &reader, NULL) == GLECMA_OK);
  GLECMA_JsonStep step = GLECMA_JSON_MORE;
  while (step == GLECMA_JSON_MORE) {
    uint64_t spent = 0;
    check(glecma_scope_open(agent, NULL) == GLECMA_OK);
    check(glecma_json_read(agent, reader, text, units, *out, &step, out_at, &spent, &poll, NULL) == GLECMA_OK);
    check(glecma_scope_close(agent) == GLECMA_OK);
    check(spent != 0 || step != GLECMA_JSON_MORE);
  }
  return step;
}

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  if (size < 1) {
    return 0;
  }
  static uint16_t units[MAX_UNITS];
  const uint8_t flags = data[0];
  const bool wide = (flags & 1u) != 0, records = (flags & 4u) != 0;
  size_t n = (size - 1u) / (wide ? 2u : 1u);
  const size_t most = records ? MAX_RECORD_UNITS : MAX_UNITS;
  n = n < most ? n : most;
  for (size_t i = 0; i < n; i++) {
    units[i] = wide ? (uint16_t)(data[1u + 2u * i] | (data[2u + 2u * i] << 8)) : data[1u + i];
  }
  const uint64_t nesting = (flags & 2u) != 0 ? 8u : UINT64_C(1) << 20;

  GRCORE_Group * group = NULL;
  GRCORE_Context * ctx = NULL;
  GRHEAP_Heap * heap = NULL;
  GRHEAP_Options * hoptions = NULL;
  check(grcore_group_create(NULL, NULL, &group) == GRCORE_OK);
  check(grcore_context_create(group, NULL, &ctx) == GRCORE_OK);
  check(grheap_options_create(NULL, &hoptions) == GRHEAP_OK);
  check(grheap_options_set_mode(hoptions, GRHEAP_MODE_COLLECTED) == GRHEAP_OK);
  grheap_options_set_verify(hoptions, GRHEAP_VERIFY_ABORT);
  check(grheap_heap_create(ctx, hoptions, &heap) == GRHEAP_OK);
  grheap_options_destroy(hoptions);
  GLECMA_Agent * agent = NULL;
  check(glecma_agent_attach(ctx, NULL, &agent) == GLECMA_OK);
  check(glecma_scope_open(agent, NULL) == GLECMA_OK);
  GLECMA_Handle realm = GLECMA_NO_HANDLE, text = GLECMA_NO_HANDLE, whole = GLECMA_NO_HANDLE, parts = GLECMA_NO_HANDLE;
  check(glecma_realm_create(agent, GLECMA_REALM_HOST_HELD, NULL, &realm, NULL) == GLECMA_OK);
  check(glecma_realm_set_current(agent, realm, NULL) == GLECMA_OK);
  check(glecma_string_from_utf16(agent, units, n, &text, NULL) == GLECMA_OK);

  size_t wrong = 0;
  uint32_t at = 0;
  const JsonVerdict verdict = json_model(units, n, (size_t)nesting, &wrong);
  const GLECMA_JsonStep want =
      verdict == JSON_MODEL_GOOD ? GLECMA_JSON_DONE : verdict == JSON_MODEL_SYNTAX ? GLECMA_JSON_SYNTAX : GLECMA_JSON_NESTING;
  check(read_in(agent, text, records, nesting, UINT32_MAX, &whole, &at) == want);
  check(at == wrong);
  const uint32_t steps[] = {1u, 2u + (flags >> 3)};
  for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
    check(read_in(agent, text, records, nesting, steps[i], &parts, &at) == want);
    check(at == wrong);
    check(json_same(agent, whole, parts));
  }
  check(glecma_scope_close(agent) == GLECMA_OK);
  check(grcore_context_destroy(ctx) == GRCORE_OK);
  check(grcore_group_destroy(group) == GRCORE_OK);
  return 0;
}
