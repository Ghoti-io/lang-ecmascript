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
 * The agent's layout, shared by the files of src/agent. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_AGENT_AGENT_INTERNAL_H
#define GHOTI_IO_GLECMA_SRC_AGENT_AGENT_INTERNAL_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"

#include <ghoti.io/runtime-core/allocator.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One open scope: its serial and its run of the handle stack. */
typedef struct {
  uint64_t serial;
  uint32_t base;  ///< Its first slot in the handle stack.
  uint32_t count; ///< How many handles it holds.
} GLECMA_Scope;

/**
 * @brief The engine options as bytes under the key: size-first, so a build
 *   that reads bytes another layout wrote refuses them. A zero member is
 *   unset and reads as its default.
 */
typedef struct {
  uint32_t size;
  uint32_t reserved;
  uint64_t values[GLECMA_OPTION_COUNT];
} GLECMA_OptionsBytes;

struct GLECMA_Agent {
  GRCORE_Context * context;
  GRHEAP_Heap * heap;
  const GRCORE_Allocator * allocator; ///< The context's counting allocator.

  /** The six agent root slots, reported first by the root source. */
  GLECMA_Value roots[GLECMA_ROOT_COUNT];

  /** The scope stack. */
  GLECMA_Scope * scopes;
  uint32_t depth;
  uint32_t scope_capacity;

  /** The handle stack: every open scope's handles, in order. Its slots are
   *  precise roots the collector may rewrite; it may move when it grows,
   *  which is why a handle is an index and never an address. */
  GLECMA_Value * slots;
  size_t slot_top;
  size_t slot_capacity;

  /** The serials this agent may hand out next: [next, limit), drawn in blocks
   *  from the process-wide sequence. */
  uint64_t serial_next;
  uint64_t serial_limit;

  /** The hash seed: draw 0 of the context's seed (runtime-core's seed
   *  sequence), read at attach. Every string hash is under it. */
  uint64_t hash_seed;

  /** The options, read at attach. */
  uint64_t options[GLECMA_OPTION_COUNT];

  /** What the last enumeration of the root source reported. */
  uint64_t reported_agent_slots;
  uint64_t reported_handle_slots;
};

/** @brief Frees what the handle machinery holds (the key's destructor). */
GLECMA_INTERNAL_API void glecma_agent_handles_release(GLECMA_Agent * agent);

/** @brief Reads the options under the key into `out`; false when the bytes are
 *  not this build's. Absent bytes read as every default. */
GLECMA_INTERNAL_API bool glecma_options_read(const GRCORE_Options * options,
    uint64_t out[GLECMA_OPTION_COUNT]);

/** @brief The result of an allocation through the context's allocator that
 *  returned NULL: the budget's refusal (the context's refusal count rose
 *  since `refusals_before`) is ::GLECMA_ERR_LIMIT naming `memory`, anything
 *  else ::GLECMA_ERR_OOM. Writes the record. */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_alloc_failed(GRCORE_Context * context,
    uint64_t refusals_before, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_AGENT_AGENT_INTERNAL_H */
