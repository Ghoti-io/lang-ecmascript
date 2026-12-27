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
 * The harness of Date.parse and the fixed forms (src/interp/kernel_date.c): a string is read the same in its eight-bit and
 * its sixteen-bit form, and a time it names is read back from toISOString, and to the second from toString and
 * toUTCString.
 *
 * The first byte: bit 0, the units of the string are of sixteen bits, low byte first, else of eight; bits 1 and 2, the
 * realm's zone.
 *
 * Built twice: by `make fuzz-date` under libFuzzer, and by `make fuzz-replay` as a plain program over the corpus.
 */

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "fuzz_common.h"
#include "interp/kernel.h"
#include "realm/realm.h"
#include "string/str.h"
#include "value/value.h"

#include <ghoti.io/chron/zone.h>
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/options.h>

#include <math.h>

#define MAX_UNITS 512u

static double number_of(GLECMA_Agent * agent, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  check(glecma_handle_get(agent, h, &v) == GLECMA_OK && glecma_value_is_number(v));
  return glecma_number_value(v);
}

static double parse(GLECMA_Agent * agent, GLECMA_Handle text) {
  GLECMA_Handle operands[1] = {text};
  GLECMA_KernelCall call = {agent, operands, 1, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
  check(glecma_kernel_date_parse(&call) == GLECMA_KSTATUS_DONE);
  return number_of(agent, call.result);
}

static GLECMA_Handle write_form(GLECMA_Agent * agent, double t, int form) {
  GLECMA_Handle operands[2];
  check(glecma_handle_new(agent, glecma_number(t), &operands[0], NULL) == GLECMA_OK);
  check(glecma_handle_new(agent, glecma_number((double)form), &operands[1], NULL) == GLECMA_OK);
  GLECMA_KernelCall call = {agent, operands, 2, GLECMA_NO_HANDLE, GLECMA_OK, 0, 0};
  check(glecma_kernel_date_write(&call) == GLECMA_KSTATUS_DONE);
  return call.result;
}

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  if (size < 1) {
    return 0;
  }
  static GCHRON_ZoneDb * zones = NULL;
  if (zones == NULL) {
    check(gchron_zonedb_embedded(NULL, NULL, &zones) == GCHRON_OK);
  }
  static const char * const ids[4] = {"UTC", "America/New_York", "Australia/Lord_Howe", "Europe/Dublin"};
  static uint16_t units[MAX_UNITS];
  const uint8_t flags = data[0];
  const bool wide = (flags & 1u) != 0;
  size_t n = (size - 1u) / (wide ? 2u : 1u);
  n = n < MAX_UNITS ? n : MAX_UNITS;
  for (size_t i = 0; i < n; i++) {
    units[i] = wide ? (uint16_t)(data[1u + 2u * i] | (data[2u + 2u * i] << 8)) : data[1u + i];
  }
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
  GLECMA_RealmOptions options = GLECMA_REALM_OPTIONS_INIT;
  check(gchron_zonedb_zone(zones, ids[(flags >> 1) & 3u], &options.zone) == GCHRON_OK);
  GLECMA_Handle realm = GLECMA_NO_HANDLE, narrow = GLECMA_NO_HANDLE, sixteen = GLECMA_NO_HANDLE;
  check(glecma_realm_create_with(agent, GLECMA_REALM_HOST_HELD, NULL, &options, &realm, NULL) == GLECMA_OK);
  check(glecma_realm_set_current(agent, realm, NULL) == GLECMA_OK);
  check(glecma_string_from_utf16(agent, units, n, &narrow, NULL) == GLECMA_OK);
  glecma_string_set_latin1_form(false);
  check(glecma_string_from_utf16(agent, units, n, &sixteen, NULL) == GLECMA_OK);
  glecma_string_set_latin1_form(true);
  const double t = parse(agent, narrow), other = parse(agent, sixteen);
  // The builtin, not the macro: mingw's isnan() converts to float.
  check(__builtin_isnan(t) ? __builtin_isnan(other) : t == other);
  if (!__builtin_isnan(t)) {
    const double second = floor(t / 1000.0) * 1000.0;
    check(parse(agent, write_form(agent, t, 4)) == t);      // toISOString
    check(parse(agent, write_form(agent, t, 0)) == second); // toString
    check(parse(agent, write_form(agent, t, 3)) == second); // toUTCString
  }
  check(glecma_scope_close(agent) == GLECMA_OK);
  check(grcore_context_destroy(ctx) == GRCORE_OK);
  check(grcore_group_destroy(group) == GRCORE_OK);
  return 0;
}
