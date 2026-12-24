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
 * The asynchronous waits of an agent (Atomics.waitAsync, clause 25.4.16): which promise each token of runtime-core's stands for,
 * and when its time is up. Never installed.
 *
 * **Settling cannot be refused.** Everything a wait will need is made while it is made, the job that resolves its promise
 * included. A token that has been taken from runtime-core is nowhere but here, so losing it to a refusal would leave a
 * promise pending for ever.
 *
 * **Who resolves a promise.** A wait that this agent's own notify ended is resolved inside that notify, as the edition has it
 * (NotifyWaiter, clause 25.4.3.11). One that another agent's notify or the clock ended is resolved by a job.
 *
 * **A wait holds its buffer.** The memory it waits at belongs to a live cluster, and so does its place in the queue: an image could carry
 * neither, and a promise restored from one would never be settled. The buffer refuses an image (object/buffer_object.c), so as long as
 * a wait is pending the agent's heap has none.
 */

#ifndef GHOTI_IO_GLECMA_SRC_INTERP_ASYNC_WAITS_H
#define GHOTI_IO_GLECMA_SRC_INTERP_ASYNC_WAITS_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One asynchronous wait. Its job, its promise and its buffer are in the root ::GLECMA_ROOT_ASYNC_WAITS, at the same place. */
typedef struct GLECMA_AsyncWait {
  uint64_t token;   ///< runtime-core's. The rows are in the order of their tokens, which only rise.
  int64_t deadline; ///< On ::glecma_agent_now's clock; INT64_MAX for none.
  uint32_t state;   ///< What async_waits.c says.
} GLECMA_AsyncWait;

/** @brief Room for one more wait. A GC point. After it, and until ::glecma_async_waits_add, nothing may settle.
 *  @return ::GLECMA_OK; a refusal, nothing changed. */
GLECMA_INTERNAL_API GLECMA_Result glecma_async_waits_reserve(GLECMA_Agent * agent);

/** @brief Records a wait that runtime-core has queued, in the room reserved. Allocates nothing. */
GLECMA_INTERNAL_API void glecma_async_waits_add(GLECMA_Agent * agent, uint64_t token, int64_t deadline, GLECMA_Value job,
    GLECMA_Value promise, GLECMA_Value buffer);

/** @brief How many of the agent's asynchronous waits are not settled. */
GLECMA_INTERNAL_API size_t glecma_async_waits_count(const GLECMA_Agent * agent);

/** @brief Whether ::glecma_async_waits_settle may have something to do now. */
GLECMA_INTERNAL_API bool glecma_async_waits_due(const GLECMA_Agent * agent);

/** @brief When the next one may time out, or INT64_MAX. It may be early, and is never late. */
GLECMA_INTERNAL_API int64_t glecma_async_waits_deadline(const GLECMA_Agent * agent);

/** @brief Queues the job of each wait that a notify or the clock has ended. Allocates nothing, runs no script. In a run only. */
GLECMA_INTERNAL_API void glecma_async_waits_settle(GLECMA_Agent * agent);

/** @brief Straight after a notify of the agent's: takes what has been notified, sets aside the agent's own waits that its own
 *  notify ended, and queues the jobs of the others. */
GLECMA_INTERNAL_API void glecma_async_waits_take_own(GLECMA_Agent * agent);

/** @brief The promise of the oldest wait set aside, or undefined. It stays until ::glecma_async_waits_drop_own, and a run that
 *  ends in between leaves it to the next ::glecma_async_waits_settle. */
GLECMA_INTERNAL_API GLECMA_Value glecma_async_waits_own(GLECMA_Agent * agent);
GLECMA_INTERNAL_API void glecma_async_waits_drop_own(GLECMA_Agent * agent);

/** @brief Frees the rows (the agent's end; runtime-core drops the waits with the context). */
GLECMA_INTERNAL_API void glecma_async_waits_release(GLECMA_Agent * agent);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLECMA_SRC_INTERP_ASYNC_WAITS_H
