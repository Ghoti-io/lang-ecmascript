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
 * The engine options: an opaque object stored as bytes under the engine's key
 * in a context's options (`grcore_options_set_keyed`), with a setter and a
 * getter per option, read once at attach.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/engine.h>

#include "agent/agent_internal.h"
#include "core/core_internal.h"

#include <string.h>

typedef struct {
  const char * name;
  uint64_t def;
  uint64_t max;
} OptionRow;

static const OptionRow option_rows[GLECMA_OPTION_COUNT] = {
#define GLECMA_OPTION(id, name, def, max) [GLECMA_OPTION_##id] = {name, def, max},
#include "agent/options.def"
#undef GLECMA_OPTION
};

const char * glecma_option_name(GLECMA_Option option) {
  return (unsigned)option < GLECMA_OPTION_COUNT ? option_rows[option].name : NULL;
}

uint64_t glecma_option_default(GLECMA_Option option) {
  return (unsigned)option < GLECMA_OPTION_COUNT ? option_rows[option].def : 0;
}

uint64_t glecma_option_max(GLECMA_Option option) {
  return (unsigned)option < GLECMA_OPTION_COUNT ? option_rows[option].max : 0;
}

// Reads the bytes under the key: absent is every member unset; bytes of
// another size are another layout's, which nothing here reads.
static bool read_bytes(const GRCORE_Options * options, GLECMA_OptionsBytes * out) {
  memset(out, 0, sizeof(*out));
  out->size = (uint32_t)sizeof(*out);
  if (options == NULL) {
    return true;
  }
  const void * bytes = NULL;
  size_t size = 0;
  if (grcore_options_get_keyed(options, glecma_agent_key(), &bytes, &size) != GRCORE_OK) {
    return false;
  }
  if (size == 0) {
    return true;
  }
  if (size != sizeof(*out)) {
    return false;
  }
  memcpy(out, bytes, sizeof(*out));
  return out->size == sizeof(*out);
}

bool glecma_options_read(const GRCORE_Options * options, uint64_t out[GLECMA_OPTION_COUNT]) {
  GLECMA_OptionsBytes bytes;
  if (!read_bytes(options, &bytes)) {
    return false;
  }
  for (unsigned i = 0; i < GLECMA_OPTION_COUNT; i++) {
    out[i] = bytes.values[i] != 0 ? bytes.values[i] : option_rows[i].def;
  }
  return true;
}

GLECMA_Result glecma_options_set(GRCORE_Options * options, GLECMA_Option option, uint64_t value) {
  if (options == NULL || (unsigned)option >= GLECMA_OPTION_COUNT || value == 0 ||
      value > option_rows[option].max) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_OptionsBytes bytes;
  if (!read_bytes(options, &bytes)) {
    return GLECMA_ERR_INVALID;
  }
  bytes.values[option] = value;
  GRCORE_Result r = grcore_options_set_keyed(options, glecma_agent_key(), &bytes, sizeof(bytes));
  if (r == GRCORE_ERR_OOM) {
    return GLECMA_ERR_OOM;
  }
  return r == GRCORE_OK ? GLECMA_OK : GLECMA_ERR_INVALID;
}

GLECMA_Result glecma_options_set_hash_seed(GRCORE_Options * options, uint64_t seed) {
  if (options == NULL) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_OptionsBytes bytes;
  if (!read_bytes(options, &bytes)) {
    return GLECMA_ERR_INVALID;
  }
  bytes.flags |= GLECMA_OPTIONS_HASH_SEED_SET;
  bytes.hash_seed = seed;
  GRCORE_Result r = grcore_options_set_keyed(options, glecma_agent_key(), &bytes, sizeof(bytes));
  if (r == GRCORE_ERR_OOM) {
    return GLECMA_ERR_OOM;
  }
  return r == GRCORE_OK ? GLECMA_OK : GLECMA_ERR_INVALID;
}

GLECMA_Result glecma_engine_set_run_time_limits(GRCORE_Options * options, const GLECMA_Limits * limits) {
  if (options == NULL) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_OptionsBytes bytes;
  if (!read_bytes(options, &bytes)) {
    return GLECMA_ERR_INVALID;
  }
  if (limits == NULL) {
    bytes.flags &= ~GLECMA_OPTIONS_RUN_LIMITS_SET;
    memset(&bytes.run_limits, 0, sizeof(bytes.run_limits));
  } else {
    if (!glecma_limits_resolve(limits, &bytes.run_limits)) {
      return GLECMA_ERR_INVALID;
    }
    bytes.flags |= GLECMA_OPTIONS_RUN_LIMITS_SET;
  }
  GRCORE_Result r = grcore_options_set_keyed(options, glecma_agent_key(), &bytes, sizeof(bytes));
  if (r == GRCORE_ERR_OOM) {
    return GLECMA_ERR_OOM;
  }
  return r == GRCORE_OK ? GLECMA_OK : GLECMA_ERR_INVALID;
}

bool glecma_options_read_run_limits(const GRCORE_Options * options, GLECMA_Limits * out) {
  GLECMA_OptionsBytes bytes;
  if (!read_bytes(options, &bytes) || (bytes.flags & GLECMA_OPTIONS_RUN_LIMITS_SET) == 0) {
    return false;
  }
  *out = bytes.run_limits;
  return true;
}

bool glecma_options_read_hash_seed(const GRCORE_Options * options, uint64_t * out_seed) {
  GLECMA_OptionsBytes bytes;
  if (!read_bytes(options, &bytes) || (bytes.flags & GLECMA_OPTIONS_HASH_SEED_SET) == 0) {
    return false;
  }
  if (out_seed != NULL) {
    *out_seed = bytes.hash_seed;
  }
  return true;
}

bool glecma_options_get_hash_seed(const GRCORE_Options * options, uint64_t * out_seed) {
  return glecma_options_read_hash_seed(options, out_seed);
}

uint64_t glecma_options_get(const GRCORE_Options * options, GLECMA_Option option) {
  if ((unsigned)option >= GLECMA_OPTION_COUNT) {
    return 0;
  }
  uint64_t values[GLECMA_OPTION_COUNT];
  if (!glecma_options_read(options, values)) {
    return option_rows[option].def;
  }
  return values[option];
}
