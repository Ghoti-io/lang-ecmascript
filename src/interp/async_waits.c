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

#include "interp/async_waits.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "interp/jobs.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/wait.h>
#include <ghoti.io/runtime-heap/store.h>

/* The states of a row. */
enum {
  FREE = 0, ///< Settled: its token stays, so that the rows stay in order.
  QUEUED,   ///< runtime-core has it.
  OWN       ///< The agent's own notify ended it, and its promise is to be resolved inside that notify.
};

enum { JOB = 0, PROMISE, BUFFER, WORDS };
enum { FIRST_CAPACITY = 8 };

static GLECMA_Value * words_of(GLECMA_Value array) {
  uint32_t n = 0;
  return glecma_slots_value_words(array, &n);
}

static GLECMA_Value word_at(const GLECMA_Agent * agent, size_t row, uint32_t which) {
  return words_of(agent->roots[GLECMA_ROOT_ASYNC_WAITS])[row * WORDS + which];
}

static void put(GLECMA_Agent * agent, GLECMA_Value array, size_t slot, GLECMA_Value v) {
  glecma_store(agent, glecma_value_cell(array), &words_of(array)[slot], v);
}

static void put_at(GLECMA_Agent * agent, size_t row, uint32_t which, GLECMA_Value v) {
  put(agent, agent->roots[GLECMA_ROOT_ASYNC_WAITS], row * WORDS + which, v);
}

static void free_row(GLECMA_Agent * agent, size_t row) {
  agent->async.rows[row].state = FREE;
  for (uint32_t word = 0; word < WORDS; word++) {
    put_at(agent, row, word, GLECMA_UNDEFINED);
  }
  agent->async.live--;
}

/* Closes the gaps. The caller does it when half of the rows are free, so each row that is moved is paid for by one freed. */
static void compact(GLECMA_Agent * agent) {
  size_t to = 0;
  for (size_t from = 0; from < agent->async.count; from++) {
    if (agent->async.rows[from].state == FREE) {
      continue;
    }
    if (to != from) {
      agent->async.rows[to] = agent->async.rows[from];
      agent->async.rows[from].state = FREE;
      for (uint32_t word = 0; word < WORDS; word++) {
        put_at(agent, to, word, word_at(agent, from, word));
        put_at(agent, from, word, GLECMA_UNDEFINED);
      }
    }
    to++;
  }
  agent->async.count = to;
  agent->async.own_at = 0;
}

GLECMA_Result glecma_async_waits_reserve(GLECMA_Agent * agent) {
  if (agent->async.count < agent->async.capacity) {
    return GLECMA_OK;
  }
  if (agent->async.live <= agent->async.count / 2u && agent->async.count != 0) {
    compact(agent);
    return GLECMA_OK;
  }
  const size_t capacity = agent->async.capacity == 0 ? FIRST_CAPACITY : agent->async.capacity * 2u;
  if (capacity > UINT32_MAX / WORDS || capacity > SIZE_MAX / sizeof(GLECMA_AsyncWait)) {
    return GLECMA_ERR_OOM;
  }
  GLECMA_Handle slots = GLECMA_NO_HANDLE;
  const GLECMA_Result r = glecma_slots_new(agent, (uint32_t)(capacity * WORDS), &slots, NULL);
  if (r != GLECMA_OK) {
    return r;
  }
  const uint64_t refusals = grcore_context_memory_refusals(agent->context);
  GLECMA_AsyncWait * rows = gcu_allocator_realloc(agent->allocator, agent->async.rows, capacity * sizeof(*rows));
  if (rows == NULL) {
    return glecma_agent_alloc_failed(agent->context, refusals, NULL);
  }
  agent->async.rows = rows; // larger than the capacity says, until the slots are in place too
  GLECMA_Value fresh = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, slots, &fresh);
  for (size_t i = 0; i < agent->async.count * WORDS; i++) {
    put(agent, fresh, i, words_of(agent->roots[GLECMA_ROOT_ASYNC_WAITS])[i]);
  }
  const GLECMA_Result set = glecma_agent_set_root(agent, GLECMA_ROOT_ASYNC_WAITS, fresh);
  agent->async.capacity = set == GLECMA_OK ? capacity : agent->async.capacity;
  return set;
}

void glecma_async_waits_add(GLECMA_Agent * agent, uint64_t token, int64_t deadline, GLECMA_Value job, GLECMA_Value promise,
    GLECMA_Value buffer) {
  const size_t row = agent->async.count++;
  agent->async.rows[row] = (GLECMA_AsyncWait){token, deadline, QUEUED};
  put_at(agent, row, JOB, job);
  put_at(agent, row, PROMISE, promise);
  put_at(agent, row, BUFFER, buffer);
  if (agent->async.live++ == 0 || deadline < agent->async.next_deadline) {
    agent->async.next_deadline = deadline;
  }
}

size_t glecma_async_waits_count(const GLECMA_Agent * agent) {
  return agent->async.live;
}

int64_t glecma_async_waits_deadline(const GLECMA_Agent * agent) {
  return agent->async.live == 0 ? INT64_MAX : agent->async.next_deadline;
}

bool glecma_async_waits_due(const GLECMA_Agent * agent) {
  const int64_t deadline = glecma_async_waits_deadline(agent);
  return agent->async.due || (deadline != INT64_MAX && glecma_agent_now(agent) >= deadline);
}

/* The row of a token: the rows are in order. */
static size_t find(const GLECMA_Agent * agent, uint64_t token) {
  size_t low = 0, high = agent->async.count;
  while (low < high) {
    const size_t middle = low + (high - low) / 2u;
    if (agent->async.rows[middle].token < token) {
      low = middle + 1u;
    } else {
      high = middle;
    }
  }
  return low < agent->async.count && agent->async.rows[low].token == token ? low : SIZE_MAX;
}

/* Queues a wait's job, which resolves its promise with "ok" or, when `timed_out`, "timed-out". It is not a promise job (the edition
 * has HostEnqueueGenericJob and HostEnqueueTimeoutJob for it), so the host's hook for those does not get it. */
static void queue_job(GLECMA_Agent * agent, size_t row, bool timed_out) {
  const GLECMA_Value job = word_at(agent, row, JOB);
  put(agent, words_of(job)[GLECMA_JOB_ARGUMENTS], 0, glecma_value_from_bool(timed_out));
  glecma_job_queue_push(agent, job);
  free_row(agent, row);
}

/* Takes every token that has been notified, whoever did it. */
static void take(GLECMA_Agent * agent, bool set_own_aside) {
  uint64_t token = 0;
  bool own = false;
  while (grcore_wait_async_take_from(agent->context, &token, &own)) {
    const size_t row = find(agent, token);
    if (row == SIZE_MAX) {
      continue;
    }
    if (own && set_own_aside) {
      agent->async.rows[row].state = OWN;
      agent->async.own++;
    } else {
      queue_job(agent, row, false);
    }
  }
}

/* The clock's part. False when a wait whose time is up had been notified first: then there is a token to take. */
static bool time_out(GLECMA_Agent * agent) {
  const int64_t now = glecma_agent_now(agent);
  int64_t next = INT64_MAX;
  bool settled = true;
  for (size_t i = 0; i < agent->async.count; i++) {
    const GLECMA_AsyncWait * w = &agent->async.rows[i];
    if (w->state != QUEUED || w->deadline == INT64_MAX) {
      continue;
    }
    bool notified = false;
    if (w->deadline > now) {
      next = w->deadline < next ? w->deadline : next;
    } else if (grcore_wait_async_cancel(agent->context, w->token, &notified) != GRCORE_OK || !notified) {
      queue_job(agent, i, true);
    } else {
      settled = false;
    }
  }
  agent->async.next_deadline = next;
  return settled;
}

void glecma_async_waits_settle(GLECMA_Agent * agent) {
  agent->async.due = false;
  do {
    take(agent, false);
  } while (glecma_async_waits_due(agent) && !time_out(agent));
  // What a notify had set aside, when its run was ended before it had resolved them all.
  for (size_t i = 0; agent->async.own != 0 && i < agent->async.count; i++) {
    if (agent->async.rows[i].state == OWN) {
      queue_job(agent, i, false);
      agent->async.own--;
    }
  }
  if (agent->async.live <= agent->async.count / 2u) {
    compact(agent);
  }
}

void glecma_async_waits_take_own(GLECMA_Agent * agent) {
  take(agent, true);
  agent->async.own_at = 0;
  agent->async.due = agent->async.due || agent->async.own != 0;
}

GLECMA_Value glecma_async_waits_own(GLECMA_Agent * agent) {
  if (agent->async.own == 0) {
    return GLECMA_UNDEFINED;
  }
  while (agent->async.rows[agent->async.own_at].state != OWN) {
    agent->async.own_at++;
  }
  return word_at(agent, agent->async.own_at, PROMISE);
}

void glecma_async_waits_drop_own(GLECMA_Agent * agent) {
  if (!glecma_value_is_undefined(glecma_async_waits_own(agent))) {
    free_row(agent, agent->async.own_at);
    agent->async.own--;
  }
}

void glecma_async_waits_release(GLECMA_Agent * agent) {
  gcu_allocator_free(agent->allocator, agent->async.rows);
  agent->async.rows = NULL;
}
