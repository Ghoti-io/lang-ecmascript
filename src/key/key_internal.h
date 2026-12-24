/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Math.
 *
 * Ghoti.io Math is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Math is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 * @stability free
 *
 * The layouts src/key/ shares: the agent record, the atom table and the hash
 * index. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_KEY_KEY_INTERNAL_H
#define GHOTI_IO_GLECMA_SRC_KEY_KEY_INTERNAL_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "key/key.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The agent record: every word traced. The atom table and its index,
 *   the registry (a slot array of the registered symbols in the order they
 *   were registered) and its index, and the root shapes are undefined until
 *   first made, and so are the table of watches and the list of registries.
 */
typedef struct {
  GLECMA_Value well_known[GLECMA_WELL_KNOWN_COUNT];
  GLECMA_Value atoms;
  GLECMA_Value atom_index;
  GLECMA_Value registry;
  GLECMA_Value registry_index;
  GLECMA_Value root_shapes; ///< A slot array: the root shape of each object type, by ordinal.
  GLECMA_Value watches; ///< A slot array of the watches set, three words a row (src/object/watch.c).
  GLECMA_Value registries; ///< The FinalizationRegistry objects, a weak list in the order they were made (src/collection/registry.c).
  uint64_t registry_used; ///< Plain data: registered symbols in `registry`.
  uint64_t watches_used;  ///< Plain data: rows of `watches` in use, the watches set.
} GLECMA_AgentRecord;

/** @brief The traced words at the start of the record. */
#define GLECMA_RECORD_WORDS (GLECMA_WELL_KNOWN_COUNT + 7u)

/** @brief Where the atom table's slots begin in its payload. */
#define GLECMA_ATOM_TABLE_SLOTS 16u

// The two variable-length layouts are C's: C++ (the tests) has no flexible
// array member, and reaches the slots by GLECMA_ATOM_TABLE_SLOTS.
typedef struct GLECMA_AtomTable GLECMA_AtomTable;
typedef struct GLECMA_HashIndex GLECMA_HashIndex;

#ifndef __cplusplus
/** @brief The atom table: a weak array of the heap whose slots begin at
 *  `slots` and run to the end of the payload. A slot holds an atom's word, or
 *  0 when it was never filled or a collection cleared it. Only the heap's
 *  weak-read entry reads a slot. */
struct GLECMA_AtomTable {
  uint32_t capacity; ///< Slots.
  uint32_t used;     ///< Slots filled since the table was built, in order.
  uint32_t live;     ///< Slots holding an atom: raised by an insert, lowered by the heap's cleared report.
  uint32_t reserved; ///< Zero.
  uint64_t slots[];  ///< Weak, encoded with the engine's codec.
};
#endif

/** @brief One bucket of a hash index: a slot number plus one (0 is empty)
 *  and the hash of what that slot holds. */
typedef struct {
  uint32_t entry;
  uint32_t hash;
} GLECMA_Bucket;

#ifndef __cplusplus
/** @brief A hash index: twice as many buckets as the table it indexes has
 *  slots, so at most half full; probed linearly from the bucket the hash's
 *  high bits choose (::glecma_hash_index_first). Plain data. */
struct GLECMA_HashIndex {
  uint32_t buckets;
  uint32_t reserved;
  GLECMA_Bucket bucket[];
};
#endif

/** @brief The bucket a probe for `hash` starts at: the hash scaled to the
 *  bucket count (its high bits choose), so the count need not be a power of
 *  two. */
static inline uint32_t glecma_hash_index_first(uint32_t buckets, uint32_t hash) {
  return (uint32_t)(((uint64_t)hash * buckets) >> 32);
}

/** @brief The bucket after `i`, wrapping. */
static inline uint32_t glecma_hash_index_next(uint32_t buckets, uint32_t i) {
  return i + 1u == buckets ? 0u : i + 1u;
}

/** @brief The agent record, or NULL before it is made. */
GLECMA_INTERNAL_API GLECMA_AgentRecord * glecma_agent_record(const GLECMA_Agent * agent);

/** @brief Allocates a hash index of `buckets` empty buckets
 *  with the long-lifetime hint. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_hash_index_new(GLECMA_Agent * agent, uint32_t buckets,
    GLECMA_HashIndex ** out_index, GLECMA_Failure * failure);

/** @brief Puts slot `entry` with `hash` into an index (not a GC point). */
GLECMA_INTERNAL_API void glecma_hash_index_put(GLECMA_HashIndex * index, uint32_t entry, uint32_t hash);

/** @brief Fills the registry's new index under the agent's current seed: the
 *  rehash's step for the registry (symbol.c). */
GLECMA_INTERNAL_API void glecma_registry_fill(GLECMA_Agent * agent, GLECMA_AgentRecord * record,
    GLECMA_HashIndex * index);

/** @brief Makes a well-known symbol whose description is the atom in `desc`
 *  (symbol.c), and stores it into the record. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_symbol_make_well_known(GLECMA_Agent * agent, GLECMA_WellKnown which,
    GLECMA_Handle desc, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_KEY_KEY_INTERNAL_H */
