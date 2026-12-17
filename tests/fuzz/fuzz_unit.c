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
 * The code unit's fuzz harness: the input is read as the serialized form, by
 * each of the two origins.
 *
 * What the reader accepts has passed the verifier, so everything that reads a
 * unit must take it: it is dumped, the live set of every instruction and the
 * position that covers it are read, and it is written back, to the same bytes
 * (one unit has one form). What it refuses is refused with no unit made, and
 * as corrupt, unsupported, a limit or no memory.
 *
 * Built twice: by `make fuzz-unit` under libFuzzer, and by `make fuzz-replay`
 * as a plain program over the seed corpus.
 */

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "unit/unit.h"

#include <ghoti.io/cutil/allocator.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void require(int condition) {
  if (!condition) {
    abort();
  }
}

// Every unit of an accepted tree, read as the dispatch and a debugger will.
static void walk(const GLECMA_Unit * root) {
  const GLECMA_Unit ** units = NULL;
  uint32_t count = 0;
  require(glecma_unit_list(root, NULL, &units, &count) == GLECMA_OK);
  for (uint32_t i = 0; i < count; i++) {
    const GLECMA_Unit * u = units[i];
    uint64_t * live = (uint64_t *)calloc(u->live_words != 0 ? u->live_words : 1u, sizeof(uint64_t));
    require(live != NULL);
    uint32_t offset = 0;
    while (offset < u->code_size) {
      GLECMA_Instruction in;
      require(glecma_decode(u->bytes, u->code_size, offset, &in));
      require(glecma_unit_live_at(u, offset, live));
      require(glecma_unit_position(u, offset) != NULL);
      require(glecma_unit_resume_point_valid(u, offset, 0));
      (void)glecma_unit_handler(u, offset);
      offset += in.length;
    }
    free(live);
  }
  gcu_allocator_free(glecma_allocator_default(), (void *)units);
}

static void read_as(const uint8_t * data, size_t size, GLECMA_UnitOrigin origin) {
  GLECMA_Unit * unit = NULL;
  GLECMA_VerifyError verify;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Result r = glecma_unit_deserialize(data, size, origin, NULL, NULL, &unit, &verify, &failure);
  if (r != GLECMA_OK) {
    require(unit == NULL);
    require(r == GLECMA_ERR_CORRUPT || r == GLECMA_ERR_UNSUPPORTED || r == GLECMA_ERR_LIMIT ||
        r == GLECMA_ERR_OOM);
    return;
  }
  require(origin == GLECMA_ORIGIN_IMAGE || !unit->privileged);
  walk(unit);
  const GLECMA_Allocator * allocator = glecma_allocator_default();
  char * text = NULL;
  size_t text_size = 0;
  require(glecma_unit_dump(unit, allocator, &text, &text_size) == GLECMA_OK);
  gcu_allocator_free(allocator, text);
  uint8_t * bytes = NULL;
  size_t written = 0;
  require(glecma_unit_serialize(unit, origin == GLECMA_ORIGIN_IMAGE ? GLECMA_SERIAL_IMAGE : GLECMA_SERIAL_CACHE,
      allocator, &bytes, &written, NULL) == GLECMA_OK);
  require(written == size && memcmp(bytes, data, size) == 0);
  gcu_allocator_free(allocator, bytes);
  glecma_unit_release(unit);
}

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  read_as(data, size, GLECMA_ORIGIN_COMPILER);
  read_as(data, size, GLECMA_ORIGIN_IMAGE);
  return 0;
}
