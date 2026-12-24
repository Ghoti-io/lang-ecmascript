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
 * What a FinalizationRegistry keeps in its internal slot (documentation/design.md, "Weak references"): the table of [[Cells]], whose
 * records say themselves which targets have died. Never installed.
 *
 * An operation takes the table in a handle; one that puts another in its place leaves that in the handle (collection/table.h).
 */

#ifndef GHOTI_IO_GLECMA_COLLECTION_REGISTRY_H
#define GHOTI_IO_GLECMA_COLLECTION_REGISTRY_H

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

/** @brief The records a table has room for when it is made. */
#define GLECMA_REGISTRY_LEAST 4u

/** @brief What a record is. */
enum {
  GLECMA_RECORD_FREE = 0u,   ///< Taken or unregistered: its place is not used again until the table is made anew.
  GLECMA_RECORD_LIVE = 1u,   ///< Its target was alive when the last collection ended.
  GLECMA_RECORD_DEAD = 2u,   ///< Its target has died and the callback is still to be called for it.
  GLECMA_RECORD_STATE = 3u,  ///< The bits of the three.
  GLECMA_RECORD_LINKED = 4u, ///< It is in the chain of its unregister token.
};

/** @brief The hashes and the chains are not to be read: the table came out of an image, or was left half way through being given new ones. */
#define GLECMA_REGISTRY_STALE 1u

/**
 * @brief The table's header. Behind it come, for each record in the order they were registered, its held value, then its state, the
 *   hash of its token, the next and the one before it in the token's chain, the heads of the chains (a record is its place plus one
 *   there, and 0 is none), and at the end the two weak slots, its target and its token.
 *
 * A collection tells the table which targets died: it marks their records DEAD, counts them, and follows no link.
 */
typedef struct GLECMA_Registry {
  uint32_t capacity;     ///< Records there is room for: a power of two.
  uint32_t used;         ///< Records ever registered in this table.
  uint32_t count;        ///< Those that are not FREE.
  uint32_t dead;         ///< Those that are DEAD, or more, never fewer.
  uint32_t scan;         ///< No record below it is DEAD.
  uint32_t first;        ///< Every record below it is FREE.
  uint32_t hash_epoch;   ///< The agent's when the hashes were taken.
  uint32_t flags;        ///< GLECMA_REGISTRY_STALE.
  GLECMA_Value job;      ///< The function of the cleanup job, which holds [[CleanupCallback]].
  GLECMA_Value realm;    ///< [[Realm]].
  uint64_t queued;       ///< Whether the cleanup job is in a queue.
} GLECMA_Registry;

/** @brief The table's heap type, and that of the agent's list of registries. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_registry_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_registry_list_type(void);

/** @brief The table a word names, or NULL for any other value. */
GLECMA_INTERNAL_API GLECMA_Registry * glecma_registry_of(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief A new, empty table. */
GLECMA_INTERNAL_API GLECMA_Result glecma_registry_new(GLECMA_Agent * agent, GLECMA_Handle job, GLECMA_Handle realm,
    GLECMA_Handle * out_table, GLECMA_Failure * failure);

/**
 * @brief Adds a record. `token` is undefined for a registration without one.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `collection_entries` when there are as many records as the option lets it have; a refusal
 *   for memory, or ::GLECMA_ERR_LIMIT with `poll->aborted` set. What is not ::GLECMA_OK added nothing.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_registry_add(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle target,
    GLECMA_Handle held, GLECMA_Handle token, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/**
 * @brief Removes every record of a token, one whose target has died among them.
 * @return As ::glecma_registry_add, without the cap. A refusal removed nothing; a run that ends half way may have removed some.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_registry_remove(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle token,
    bool * out_removed, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/**
 * @brief Removes the oldest record that is DEAD and puts its held value in `out`.
 * @return As ::glecma_registry_remove; what is not ::GLECMA_OK took nothing.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_registry_take(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle out, bool * out_taken,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/** @brief Adds a registry object to the end of the agent's list, which holds it weakly.
 *  @return ::GLECMA_OK, or a refusal for memory, with nothing added. */
GLECMA_INTERNAL_API GLECMA_Result glecma_registry_enlist(GLECMA_Agent * agent, GLECMA_Handle registry, GLECMA_Failure * failure);

/**
 * @brief Enqueues the cleanup job of each registry that has a dead record and no job queued, the oldest registry first, if anything died since the
 *   last time. Called where no job is left to run.
 * @return ::GLECMA_OK, or a refusal for memory: the next call looks again, and no registry is given two jobs.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_registry_scan(GLECMA_Agent * agent);

/**
 * @brief Tells the registry whose cleanup job this is, if it is one, that the job has begun, so it may be given another. The next scan looks at
 *   every registry: however the job ends, by an exception of the callback or with the run, what it leaves is found. Refuses nothing.
 */
GLECMA_INTERNAL_API void glecma_registry_job_begun(GLECMA_Agent * agent, GLECMA_Value callback, GLECMA_Value arguments);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_COLLECTION_REGISTRY_H */
