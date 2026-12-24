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
 * The agent's job queue (clause 9.5) and the kept objects (clauses 9.10): what the interpreter's drain (`next_job`,
 * interp/interp.c) takes from and what the dialect's `%EnqueueJob` adds to (documentation/design.md, "Jobs and their
 * host operations").
 *
 * A job is a slot array: its function, its argument list, the realm it is to run for (undefined when clause 9.5.5 gives
 * it none) and the job after it. The queue is one [head, tail] pair in the agent's job-queue root, made with the first
 * job and kept, so adding a job that exists allocates nothing: the host operation HostEnqueuePromiseJob, which may not
 * allocate, is then a plain C function whose default is ::glecma_job_queue_push.
 */

#ifndef GHOTI_IO_GLECMA_SRC_INTERP_JOBS_H
#define GHOTI_IO_GLECMA_SRC_INTERP_JOBS_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "value/value.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The slots of a job. */
#define GLECMA_JOB_CALLBACK 0u
#define GLECMA_JOB_ARGUMENTS 1u
#define GLECMA_JOB_REALM 2u
#define GLECMA_JOB_NEXT 3u
#define GLECMA_JOB_SLOTS 4u

/** @brief Makes a job of a function, an argument list (a slot array) and a realm (or undefined), and hands it to the
 *   agent's `enqueue_promise_job` hook, or to the engine's queue when there is none.
 *  @return ::GLECMA_OK, or a refusal of the allocation, with nothing enqueued. */
GLECMA_INTERNAL_API GLECMA_Result glecma_job_enqueue(GLECMA_Agent * agent, GLECMA_Handle callback,
    GLECMA_Handle arguments, GLECMA_Handle realm);

/** @brief ::glecma_job_enqueue for the cleanup job of a FinalizationRegistry, which goes to the `enqueue_cleanup_job` hook. */
GLECMA_INTERNAL_API GLECMA_Result glecma_cleanup_job_enqueue(GLECMA_Agent * agent, GLECMA_Handle callback,
    GLECMA_Handle arguments, GLECMA_Handle realm);

/** @brief Makes a job, as ::glecma_job_enqueue does, and hands it to nobody: ::glecma_job_queue_push queues it later, which
 *   cannot be refused. */
GLECMA_INTERNAL_API GLECMA_Result glecma_job_new(GLECMA_Agent * agent, GLECMA_Handle callback, GLECMA_Handle arguments,
    GLECMA_Handle realm, GLECMA_Handle * out_job);

/** @brief Adds a job at the end of the engine's queue: the default of HostEnqueuePromiseJob, and how a host that held a
 *   job back gives it to the engine. Allocates nothing, runs no script, is no GC point. The job is one that a hook was
 *   given and that no queue holds. */
GLECMA_INTERNAL_API void glecma_job_queue_push(GLECMA_Agent * agent, GLECMA_Value job);

/** @brief Whether the engine's queue holds a job. */
GLECMA_INTERNAL_API bool glecma_job_queue_empty(const GLECMA_Agent * agent);

/** @brief Takes the oldest job off the engine's queue; undefined when it is empty. Allocates nothing. */
GLECMA_INTERNAL_API GLECMA_Value glecma_job_queue_take(GLECMA_Agent * agent);

/** @brief Puts a job just taken, and not begun, back at the head of the queue. Nothing is refused. */
GLECMA_INTERNAL_API void glecma_job_queue_put_back(GLECMA_Agent * agent, GLECMA_Value job);

/** @brief ClearKeptObjects (clause 9.10): the agent's [[KeptAlive]] list is emptied. The drain calls it wherever a
 *   sequence of synchronous executions ends: after the script of the run and after each job. */
GLECMA_INTERNAL_API void glecma_clear_kept_objects(GLECMA_Agent * agent);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLECMA_SRC_INTERP_JOBS_H
