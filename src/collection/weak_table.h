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
 * The table of WeakMap and WeakSet (documentation/design.md, "Weak references"): pairs of a key held weakly and a value that lives while
 * the key does. Never installed.
 *
 * The heap takes a type's pairs from a constant offset to the end of the payload, so what depends on the capacity (hashes, links,
 * heads) is in a second cell, the index. A collection clears a dead pair and touches nothing of the index: the pair stays in its chain, where
 * it equals no key, until the room is needed.
 *
 * An operation takes the table in a handle; one that puts another in its place leaves that in the handle (collection/table.h).
 */

#ifndef GHOTI_IO_GLECMA_COLLECTION_WEAK_TABLE_H
#define GHOTI_IO_GLECMA_COLLECTION_WEAK_TABLE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "collection/table.h"
#include "core/work.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/type.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The pairs a table has room for when it is made. */
#define GLECMA_WEAK_TABLE_LEAST 4u

/** @brief The hashes and the chains are not to be read: the table came out of an image, or was left half way through being given new ones. */
#define GLECMA_WEAK_TABLE_STALE 1u

/** @brief The table's header. Behind it come `capacity` pairs of a key and a value, 0 and 0 where there is none. */
typedef struct GLECMA_WeakTable {
  uint32_t capacity;   ///< Pairs there is room for: a power of two.
  uint32_t hash_epoch; ///< The agent's when the hashes were taken.
  uint32_t flags;      ///< GLECMA_WEAK_TABLE_STALE.
  uint32_t reserved;   ///< 0.
  GLECMA_Value index;  ///< The ::GLECMA_WeakIndex.
} GLECMA_WeakTable;

/**
 * @brief The index: plain data. Behind it come, for each pair, its hash and the next pair of its chain or of the free ones, then the
 *   heads of the chains. A pair is its place plus one there, and 0 is none.
 */
typedef struct GLECMA_WeakIndex {
  uint32_t capacity;   ///< The table's.
  uint32_t used;       ///< Pairs ever used: from here on they are free, in no list.
  uint32_t first_free; ///< The first of the list of free pairs below `used`.
  uint32_t linked;     ///< Pairs in a chain: the live ones, and the dead whose room was not needed yet.
} GLECMA_WeakIndex;

/** @brief The table's heap type, and its index's. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_weak_table_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_weak_index_type(void);

/** @brief The table a word names, or NULL for any other value. */
GLECMA_INTERNAL_API GLECMA_WeakTable * glecma_weak_table_of(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief A new, empty table. */
GLECMA_INTERNAL_API GLECMA_Result glecma_weak_table_new(GLECMA_Agent * agent, GLECMA_Handle * out_table, GLECMA_Failure * failure);

/**
 * @brief Looks a key up, an object or a symbol. A table whose chains cannot be read is given new ones first.
 * @return ::GLECMA_OK with the place, valid until the table is changed; a refusal for memory (of the key's stable ID, or of the index
 *   of a table out of an image), or ::GLECMA_ERR_LIMIT with `poll->aborted` set, the collection as it was.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_weak_table_find(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle key,
    GLECMA_MapPlace * out_place, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/** @brief The value of the pair at a place just found. */
GLECMA_INTERNAL_API GLECMA_Value glecma_weak_table_value(const GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapPlace place);

/**
 * @brief Makes room for one pair more, of those that are dead or in another table.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `collection_entries` when as many keys are alive as the option lets it have; or as
 *   ::glecma_weak_table_find.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_weak_table_reserve(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure);

/** @brief Adds a pair that is not there, after ::glecma_weak_table_reserve made room. Cannot fail, and is no GC point. */
GLECMA_INTERNAL_API void glecma_weak_table_add(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle key, GLECMA_Handle value,
    uint32_t hash);

/** @brief Writes the value of a pair just found. Cannot fail, and is no GC point. */
GLECMA_INTERNAL_API void glecma_weak_table_set_value(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapPlace place,
    GLECMA_Handle value);

/** @brief Removes the pair at a place just found, as ::glecma_map_table_remove does an entry. */
GLECMA_INTERNAL_API GLECMA_Result glecma_weak_table_remove(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapPlace place,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_COLLECTION_WEAK_TABLE_H */
