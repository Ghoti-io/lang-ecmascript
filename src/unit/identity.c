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
 * The bytes hashed, each number little-endian and each list behind its count:
 * a tag, the goal, context, kind and tool flags, the feature names sorted, the
 * private names, the encoding, the number of source units and the units
 * themselves. A UTF-8 and a UTF-16 source of one text differ, as their
 * offsets do.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "source/source_internal.h"
#include "unit/identity.h"

#include <ghoti.io/security/sha256.h>

#include <string.h>

typedef struct {
  GSEC_Sha256 hash;
  bool failed;
} Hash;

static void add(Hash * h, const void * bytes, size_t n) {
  if (n != 0 && gsec_sha256_update(&h->hash, bytes, n) != GSEC_OK) {
    h->failed = true;
  }
}

static void add_u32(Hash * h, uint32_t v) {
  uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  add(h, b, sizeof(b));
}

static void add_units(Hash * h, const uint16_t * units, size_t n) {
  uint8_t chunk[1024];
  while (n != 0) {
    size_t take = n < sizeof(chunk) / 2u ? n : sizeof(chunk) / 2u;
    for (size_t i = 0; i < take; i++) {
      chunk[2u * i] = (uint8_t)units[i];
      chunk[2u * i + 1u] = (uint8_t)(units[i] >> 8);
    }
    add(h, chunk, 2u * take);
    units += take;
    n -= take;
  }
}

GLECMA_Result glecma_source_identity(const GLECMA_Source * source, const GLECMA_IdentityOptions * options,
    uint8_t out[GLECMA_IDENTITY_SIZE]) {
  if (source == NULL || options == NULL || out == NULL ||
      (options->private_name_count != 0 && options->private_names == NULL)) {
    return GLECMA_ERR_INVALID;
  }
  static const char tag[] = "glecma source identity 1";
  Hash h;
  h.failed = gsec_sha256_init(&h.hash) != GSEC_OK;
  add(&h, tag, sizeof(tag));
  add_u32(&h, options->goal);
  add_u32(&h, options->context);
  add_u32(&h, options->kind);
  add_u32(&h, options->tool_flags);
  uint32_t count = options->features == NULL ? 0 : options->features->count;
  if (count > sizeof(options->features->names) / sizeof(options->features->names[0])) {
    return GLECMA_ERR_INVALID;
  }
  add_u32(&h, count);
  /* In name order: the set is a set. */
  const char * last = NULL;
  for (uint32_t n = 0; n < count; n++) {
    const char * next = NULL;
    for (uint32_t i = 0; i < count; i++) {
      const char * name = options->features->names[i];
      if ((last == NULL || strncmp(name, last, GLECMA_FEATURE_NAME_MAX) > 0) &&
          (next == NULL || strncmp(name, next, GLECMA_FEATURE_NAME_MAX) < 0)) {
        next = name;
      }
    }
    if (next == NULL) {
      return GLECMA_ERR_INVALID;
    }
    const char * end = memchr(next, 0, GLECMA_FEATURE_NAME_MAX);
    add(&h, next, end != NULL ? (size_t)(end - next) : GLECMA_FEATURE_NAME_MAX - 1u);
    add(&h, "", 1);
    last = next;
  }
  add_u32(&h, options->private_name_count);
  for (uint32_t i = 0; i < options->private_name_count; i++) {
    add_u32(&h, options->private_names[i].length);
    add_units(&h, options->private_names[i].units, options->private_names[i].length);
  }
  add_u32(&h, (uint32_t)source->encoding);
  uint64_t units = source->units;
  add_u32(&h, (uint32_t)units);
  add_u32(&h, (uint32_t)(units >> 32));
  if (source->encoding == GLECMA_ENCODING_UTF8) {
    add(&h, source->text, source->units);
  }
  else {
    add_units(&h, source->text, source->units);
  }
  if (h.failed || gsec_sha256_final(&h.hash, out) != GSEC_OK) {
    return GLECMA_ERR_INTERNAL;
  }
  return GLECMA_OK;
}
