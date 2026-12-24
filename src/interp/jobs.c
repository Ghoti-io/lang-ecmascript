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
 * The agent's job queue and the kept objects (see interp/jobs.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/jobs.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"

/* The slots of the queue. */
#define QUEUE_HEAD 0u
#define QUEUE_TAIL 1u
#define QUEUE_SLOTS 2u

static void put(GLECMA_Agent * agent, GLECMA_Value array, uint32_t slot, GLECMA_Value v) {
  uint32_t n = 0;
  GLECMA_Value * words = glecma_slots_value_words(array, &n);
  glecma_store(agent, glecma_value_cell(array), &words[slot], v);
}

static GLECMA_Value at(GLECMA_Value array, uint32_t slot) {
  uint32_t n = 0;
  return glecma_slots_value_words(array, &n)[slot];
}

void glecma_job_queue_push(GLECMA_Agent * agent, GLECMA_Value job) {
  const GLECMA_Value queue = agent->roots[GLECMA_ROOT_JOB_QUEUE];
  const GLECMA_Value tail = at(queue, QUEUE_TAIL);
  put(agent, job, GLECMA_JOB_NEXT, GLECMA_UNDEFINED);
  if (glecma_value_is_undefined(tail)) {
    put(agent, queue, QUEUE_HEAD, job);
  } else {
    put(agent, tail, GLECMA_JOB_NEXT, job);
  }
  put(agent, queue, QUEUE_TAIL, job);
}

bool glecma_job_queue_empty(const GLECMA_Agent * agent) {
  const GLECMA_Value queue = agent->roots[GLECMA_ROOT_JOB_QUEUE];
  return glecma_value_is_undefined(queue) || glecma_value_is_undefined(at(queue, QUEUE_HEAD));
}

GLECMA_Value glecma_job_queue_take(GLECMA_Agent * agent) {
  if (glecma_job_queue_empty(agent)) {
    return GLECMA_UNDEFINED;
  }
  const GLECMA_Value queue = agent->roots[GLECMA_ROOT_JOB_QUEUE];
  const GLECMA_Value job = at(queue, QUEUE_HEAD), next = at(job, GLECMA_JOB_NEXT);
  put(agent, queue, QUEUE_HEAD, next);
  if (glecma_value_is_undefined(next)) {
    put(agent, queue, QUEUE_TAIL, GLECMA_UNDEFINED);
  }
  put(agent, job, GLECMA_JOB_NEXT, GLECMA_UNDEFINED);
  return job;
}

void glecma_job_queue_put_back(GLECMA_Agent * agent, GLECMA_Value job) {
  const GLECMA_Value queue = agent->roots[GLECMA_ROOT_JOB_QUEUE];
  const GLECMA_Value head = at(queue, QUEUE_HEAD);
  put(agent, job, GLECMA_JOB_NEXT, head);
  put(agent, queue, QUEUE_HEAD, job);
  if (glecma_value_is_undefined(head)) {
    put(agent, queue, QUEUE_TAIL, job);
  }
}

GLECMA_Result glecma_job_new(GLECMA_Agent * agent, GLECMA_Handle callback, GLECMA_Handle arguments, GLECMA_Handle realm,
    GLECMA_Handle * out_job) {
  GLECMA_Result r = GLECMA_OK;
  if (glecma_value_is_undefined(agent->roots[GLECMA_ROOT_JOB_QUEUE])) {
    GLECMA_Handle queue = GLECMA_NO_HANDLE;
    r = glecma_slots_new(agent, QUEUE_SLOTS, &queue, NULL);
    if (r == GLECMA_OK) {
      GLECMA_Value q = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, queue, &q);
      r = glecma_agent_set_root(agent, GLECMA_ROOT_JOB_QUEUE, q);
    }
  }
  GLECMA_Handle job = GLECMA_NO_HANDLE;
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, GLECMA_JOB_SLOTS, &job, NULL);
  }
  const GLECMA_Handle parts[3] = {callback, arguments, realm};
  static const uint32_t slots[3] = {GLECMA_JOB_CALLBACK, GLECMA_JOB_ARGUMENTS, GLECMA_JOB_REALM};
  GLECMA_Value v = GLECMA_UNDEFINED;
  for (uint32_t i = 0; r == GLECMA_OK && i < 3; i++) {
    (void)glecma_handle_get(agent, parts[i], &v);
    r = glecma_slots_set(agent, job, slots[i], v);
  }
  *out_job = job;
  return r;
}

/* The two host operations that take a job. */
typedef void (*EnqueueHook)(void * user, GLECMA_Agent * agent, GLECMA_Value job, GLECMA_Value realm);

static GLECMA_Result enqueue(GLECMA_Agent * agent, GLECMA_Handle callback, GLECMA_Handle arguments, GLECMA_Handle realm,
    EnqueueHook hook, void * user) {
  GLECMA_Handle job = GLECMA_NO_HANDLE;
  const GLECMA_Result r = glecma_job_new(agent, callback, arguments, realm, &job);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, job, &v);
  if (hook != NULL) {
    hook(user, agent, v, at(v, GLECMA_JOB_REALM));
  } else {
    glecma_job_queue_push(agent, v);
  }
  return GLECMA_OK;
}

GLECMA_Result glecma_job_enqueue(GLECMA_Agent * agent, GLECMA_Handle callback, GLECMA_Handle arguments,
    GLECMA_Handle realm) {
  return enqueue(agent, callback, arguments, realm, agent->hooks.enqueue_promise_job, agent->hooks.enqueue_promise_job_user);
}

GLECMA_Result glecma_cleanup_job_enqueue(GLECMA_Agent * agent, GLECMA_Handle callback, GLECMA_Handle arguments,
    GLECMA_Handle realm) {
  return enqueue(agent, callback, arguments, realm, agent->hooks.enqueue_cleanup_job, agent->hooks.enqueue_cleanup_job_user);
}

void glecma_clear_kept_objects(GLECMA_Agent * agent) {
  agent->kept_turn++;
  if (!glecma_value_is_undefined(agent->roots[GLECMA_ROOT_KEPT_ALIVE])) {
    (void)glecma_agent_set_root(agent, GLECMA_ROOT_KEPT_ALIVE, GLECMA_UNDEFINED);
  }
}
