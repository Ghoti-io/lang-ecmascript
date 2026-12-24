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
 * The ordered table of Map and Set (documentation/design.md, "Collections"): entries in the order they were added,
 * found by a hash under SameValueZero, and the cursor that walks them while a program adds and removes. Never installed.
 *
 * An operation takes the table in a handle. One that puts another table in its place (growth, a shrink) leaves the new one in the handle,
 * and its caller stores that word where the collection keeps it, with nothing that can be refused between.
 * What reports its work may collect at each report, so no address of a table is kept across one.
 */

#ifndef GHOTI_IO_GLECMA_SRC_COLLECTION_TABLE_H
#define GHOTI_IO_GLECMA_SRC_COLLECTION_TABLE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "core/work.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/type.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The entries a table has room for when it is made. */
#define GLECMA_MAP_TABLE_LEAST 4u

/** @brief No index of any entry. */
#define GLECMA_MAP_TABLE_NONE UINT32_MAX

/** @brief Flags of a table. */
enum {
  GLECMA_MAP_TABLE_SEQUENCES = 1u, ///< The entries' numbers are written down, since they are not consecutive.
  GLECMA_MAP_TABLE_STALE = 2u,     ///< The hashes and the chains are not to be read: the table came out of an image.
};

/**
 * @brief The table's header. Behind it come `capacity` entries of `stride` words (a key, and in a Map its value), then the
 *   hash of each, the next of each in its chain and the heads of the chains (an entry is its index plus one there, and 0 is
 *   none), then the sequence number of each where SEQUENCES is set.
 *
 * An entry's index is its place in the order. A removed one keeps its place, with the sentinel HOLE for its key: a zero word says
 * nothing, since that is the Number +0.
 */
typedef struct GLECMA_MapTable {
  uint32_t capacity;       ///< Entries there is room for: a power of two.
  uint32_t used;           ///< Entries added since the table was made, the removed ones among them.
  uint32_t live;           ///< Entries not removed: the collection's size.
  uint32_t first;          ///< No entry below it is live.
  uint32_t open_cursors;   ///< Cursors opened and not at their end. It may be too high, never too low, and stays at its maximum.
  uint32_t hash_epoch;     ///< The agent's when the hashes were taken.
  uint32_t stride;         ///< Words of an entry: 1 or 2.
  uint32_t flags;          ///< GLECMA_MAP_TABLE_*.
  uint64_t first_sequence; ///< The number of entry 0, where SEQUENCES is not set.
  uint64_t next_sequence;  ///< The number of the next entry added. The last entry may be removed, so it is not derived.
  uint64_t generation;     ///< One more in each table that takes another's place.
} GLECMA_MapTable;

/** @brief Where a key is, or that it is nowhere: valid until the table is changed. */
typedef struct GLECMA_MapPlace {
  uint32_t hash;
  uint32_t index;    ///< The entry, or ::GLECMA_MAP_TABLE_NONE.
  uint32_t previous; ///< The entry before it in its chain, or ::GLECMA_MAP_TABLE_NONE.
} GLECMA_MapPlace;

/** @brief A place in the order that the entries' removal and the table's replacement do not move. Plain numbers. */
typedef struct GLECMA_MapCursor {
  uint64_t sequence;   ///< The next entry is the first whose number is not below it.
  uint64_t generation; ///< The table `index` is of.
  uint32_t index;      ///< The next entry's index in that table.
} GLECMA_MapCursor;

/** @brief The table's heap type. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_map_table_type(void);

/** @brief The table a word names, or NULL for any other value. */
GLECMA_INTERNAL_API GLECMA_MapTable * glecma_map_table_of(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief The words of an entry: its key, or HOLE, and with two words its value. */
static inline GLECMA_Value * glecma_map_table_entry(GLECMA_MapTable * t, uint32_t index) {
  unsigned char * tail = (unsigned char *)t + sizeof(*t);
  return (GLECMA_Value *)(void *)tail + (size_t)index * t->stride;
}

/** @brief A new, empty table of entries of `stride` words. */
GLECMA_INTERNAL_API GLECMA_Result glecma_map_table_new(GLECMA_Agent * agent, uint32_t stride, GLECMA_Handle * out_table,
    GLECMA_Failure * failure);

/**
 * @brief Looks a key up. A table whose chains cannot be read is given new ones first.
 * @return ::GLECMA_OK with the place; a refusal for memory (of the key's stable ID, or of a handle), or
 *   ::GLECMA_ERR_LIMIT with `poll->aborted` set, the collection as it was.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_map_table_find(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle key,
    GLECMA_MapPlace * out_place, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/**
 * @brief Makes room for one entry more, in another table if need be.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `collection_entries` when the collection has as many as the option lets it;
 *   or as ::glecma_map_table_find. The table is in every case whole, with the entries it had.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_map_table_reserve(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure);

/** @brief Adds an entry that is not there, after ::glecma_map_table_reserve made room. `value` is left out with one word
 *  an entry. -0 is added as +0. Cannot fail, and is no GC point. */
GLECMA_INTERNAL_API void glecma_map_table_append(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle key,
    GLECMA_Handle value, uint32_t hash);

/** @brief Writes an entry's value. Cannot fail, and is no GC point. */
GLECMA_INTERNAL_API void glecma_map_table_set_value(GLECMA_Agent * agent, GLECMA_Handle table, uint32_t index,
    GLECMA_Handle value);

/**
 * @brief Removes the entry at a place just found. When few are left in a large table the rest move to a smaller one, if
 *   the memory for it is to be had.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT with `poll->aborted` set, nothing removed. Nothing else.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_map_table_remove(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapPlace place,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/** @brief Removes every entry: an empty table takes the place of one that has any. A refusal for memory changes nothing. */
GLECMA_INTERNAL_API GLECMA_Result glecma_map_table_clear(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Failure * failure);

/** @brief A new table with the entries of `source`, for another collection: it has no cursor.
 *  @return As ::glecma_map_table_find. */
GLECMA_INTERNAL_API GLECMA_Result glecma_map_table_copy(GLECMA_Agent * agent, GLECMA_Handle source, GLECMA_Handle * out_table,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/** @brief Opens a cursor at the first entry. Cannot fail, and is no GC point. */
GLECMA_INTERNAL_API void glecma_map_table_open(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapCursor * out_cursor);

/**
 * @brief The next entry of a cursor, which moves past it. At the end `*out_index` is ::GLECMA_MAP_TABLE_NONE, and the cursor
 *   is over: it is not to be used again.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT with `poll->aborted` set, the cursor where it was. Nothing else, so what a caller needs memory
 *   for it has before the call.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_map_table_next(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_MapCursor * cursor,
    uint32_t * out_index, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_COLLECTION_TABLE_H */
