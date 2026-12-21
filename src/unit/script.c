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
 * The script record (unit/script.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "unit/script.h"

#include "core/core_internal.h"

#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/cutil/atomic.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// As the source's own count: the release to zero is a happens-before edge cutil's atomics do not show TSan.
#if defined(__SANITIZE_THREAD__)
void __tsan_acquire(void * addr);
void __tsan_release(void * addr);
#define GLECMA_TSAN_RELEASE(addr) __tsan_release(addr)
#define GLECMA_TSAN_ACQUIRE(addr) __tsan_acquire(addr)
#else
#define GLECMA_TSAN_RELEASE(addr) ((void)0)
#define GLECMA_TSAN_ACQUIRE(addr) ((void)0)
#endif

struct GLECMA_Script {
  GCU_Atomic_Size refs;
  const GLECMA_Allocator * allocator;
  GLECMA_Source * source;
  GLECMA_Limits limits;
  GLECMA_FeatureSet features;
  uint8_t identity[GLECMA_IDENTITY_SIZE];
  uint64_t id;
  bool from_eval;
};

/* The ids scripts have been given: never reused, so an id names one script for the life of the process. */
static GCU_Atomic_Size script_ids;

GLECMA_Result glecma_script_new(const GLECMA_Source * source, const GLECMA_Limits * limits,
    const GLECMA_FeatureSet * features, const uint8_t identity[GLECMA_IDENTITY_SIZE],
    const GLECMA_Allocator * allocator, GLECMA_Script ** out, GLECMA_Failure * failure) {
  if (source == NULL || identity == NULL || out == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A NULL source, identity or output", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  if (allocator == NULL) {
    allocator = glecma_allocator_default();
  }
  GLECMA_Script * script = gcu_allocator_calloc(allocator, 1, sizeof(*script));
  if (script == NULL) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "No memory for a script record", NULL, NULL, 0, NULL);
    return GLECMA_ERR_OOM;
  }
  if (!glecma_limits_resolve(limits, &script->limits)) {
    gcu_allocator_free(allocator, script);
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "limits smaller than their header", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  gcu_atomic_size_init(&script->refs, 1);
  script->id = (uint64_t)gcu_atomic_size_fetch_add(&script_ids, 1) + 1u;
  script->allocator = allocator;
  union {
    const GLECMA_Source * held;
    GLECMA_Source * counted;
  } holder = {source}; // a source is immutable: only its count changes
  script->source = glecma_source_retain(holder.counted);
  script->features.size = (uint32_t)sizeof(script->features);
  if (features != NULL && features->size >= sizeof(uint32_t) * 2u) {
    uint32_t count = features->count;
    if (count > 16u) {
      count = 16u;
    }
    script->features.count = count;
    memcpy(script->features.names, features->names, (size_t)count * sizeof(features->names[0]));
  }
  memcpy(script->identity, identity, GLECMA_IDENTITY_SIZE);
  *out = script;
  return GLECMA_OK;
}

GLECMA_Script * glecma_script_retain(GLECMA_Script * script) {
  if (script == NULL) {
    return NULL;
  }
  size_t before = gcu_atomic_size_fetch_add(&script->refs, 1);
  if (before == 0 || before > SIZE_MAX / 2) {
    abort(); // a record released to nothing, or about 2^63 holders: a defect, and carrying on would use freed memory
  }
  return script;
}

void glecma_script_release(GLECMA_Script * script) {
  if (script == NULL) {
    return;
  }
  GLECMA_TSAN_RELEASE(&script->refs);
  size_t before = gcu_atomic_size_fetch_sub(&script->refs, 1);
  if (before == 0) {
    abort(); // released more often than it was held
  }
  if (before == 1) {
    GLECMA_TSAN_ACQUIRE(&script->refs);
    const GLECMA_Allocator * allocator = script->allocator;
    glecma_source_release(script->source);
    gcu_allocator_free(allocator, script);
  }
}

size_t glecma_script_refcount(const GLECMA_Script * script) {
  return script == NULL ? 0 : gcu_atomic_size_load(&script->refs);
}

GLECMA_Source * glecma_script_source(const GLECMA_Script * script) {
  return script != NULL ? script->source : NULL;
}

const GLECMA_Limits * glecma_script_limits(const GLECMA_Script * script) {
  return script != NULL ? &script->limits : NULL;
}

const GLECMA_FeatureSet * glecma_script_features(const GLECMA_Script * script) {
  return script != NULL ? &script->features : NULL;
}

uint64_t glecma_script_id(const GLECMA_Script * script) {
  return script->id;
}

void glecma_script_set_from_eval(GLECMA_Script * script) {
  script->from_eval = true;
}

bool glecma_script_from_eval(const GLECMA_Script * script) {
  return script->from_eval;
}

const uint8_t * glecma_script_identity(const GLECMA_Script * script) {
  return script != NULL ? script->identity : NULL;
}
