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
 * The table of FinalizationRegistry and the agent's registries (collection/registry.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "collection/registry.h"

#include "agent/agent_internal.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "heap/weak_list.h"
#include "interp/jobs.h"
#include "key/key_internal.h"
#include "object/islots.h"
#include "value/equal.h"

#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/weak.h>

#include <string.h>

static GRHEAP_Result no_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GLECMA_Value word_in(const GLECMA_Agent * agent, GLECMA_Handle handle) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(agent, handle, &v);
  return v;
}

/* ---- The registry's table: its layout ------------------------------------------------------------------------------ */

_Static_assert(sizeof(GLECMA_Registry) == 56, "what follows the header is 8-aligned");

/* The arrays of 32 bits. A capacity is even, so whatever their number is, what follows them is 8-aligned. */
enum { STATES, HASHES, NEXTS, BEFORES, BUCKETS, ARRAYS };

static GLECMA_Value * held_at(GLECMA_Registry * t, uint32_t i) {
  unsigned char * tail = (unsigned char *)t + sizeof(*t);
  return (GLECMA_Value *)(void *)tail + i;
}

static uint32_t * array_of(GLECMA_Registry * t, uint32_t array) {
  unsigned char * tail = (unsigned char *)t + sizeof(*t) + (size_t)t->capacity * sizeof(GLECMA_Value);
  return (uint32_t *)(void *)tail + (size_t)array * t->capacity;
}

static uint64_t weak_offset(uint32_t capacity) {
  return sizeof(GLECMA_Registry) + (uint64_t)capacity * (sizeof(GLECMA_Value) + ARRAYS * sizeof(uint32_t));
}

static uint64_t bytes_of(uint32_t capacity) {
  return weak_offset(capacity) + (uint64_t)capacity * 2u * sizeof(GLECMA_Value);
}

/* The weak slots of a record. Never read but by the heap's weak read. */
static GLECMA_Value * weak_at(GLECMA_Registry * t, uint32_t i) {
  unsigned char * tail = (unsigned char *)t + (size_t)weak_offset(t->capacity);
  return (GLECMA_Value *)(void *)tail + (size_t)i * 2u;
}

static GLECMA_Value target_at(const GLECMA_Agent * agent, GLECMA_Registry * t, uint32_t i) {
  return grheap_weak_read_word(agent->heap, t, &weak_at(t, i)[0]);
}

static GLECMA_Value token_at(const GLECMA_Agent * agent, GLECMA_Registry * t, uint32_t i) {
  return grheap_weak_read_word(agent->heap, t, &weak_at(t, i)[1]);
}

/* ---- The registry's table: its heap type --------------------------------------------------------------------------- */

static void registry_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Registry * t = payload;
  grheap_trace_word(tracer, &t->job);
  grheap_trace_word(tracer, &t->realm);
  for (uint32_t i = 0; i < t->used; i++) {
    grheap_trace_word(tracer, held_at(t, i));
  }
}

/* A new object is all zeros: no slots. One out of an image whose capacity is not its size's is refused by registry_restore, and until then
 * the heap takes a range outside the payload for none. */
static void registry_range(const void * payload, size_t bytes, size_t * out_first_offset, size_t * out_count) {
  const uint32_t capacity = ((const GLECMA_Registry *)payload)->capacity;
  const bool fits = capacity != 0 && bytes_of(capacity) == bytes;
  *out_first_offset = fits ? (size_t)weak_offset(capacity) : 0u;
  *out_count = fits ? (size_t)capacity * 2u : 0u;
}

/* The heap's report: plain C, with the heap busy. A target that died makes its record DEAD; a token that died changes nothing, since no
 * program can name it again. No link is followed: the chains may be out of an image. */
static void registry_cleared(GRHEAP_Heap * heap, void * payload) {
  GLECMA_Registry * t = payload;
  uint32_t * states = array_of(t, STATES);
  size_t cursor = 0, index = 0;
  while (grheap_weak_cleared_next(heap, payload, &cursor, &index)) {
    const uint32_t i = (uint32_t)(index / 2u);
    if (index % 2u == 0 && (states[i] & GLECMA_RECORD_STATE) == GLECMA_RECORD_LIVE) {
      states[i] = (states[i] & GLECMA_RECORD_LINKED) | GLECMA_RECORD_DEAD;
      t->dead++;
      t->scan = i < t->scan ? i : t->scan;
    }
  }
}

static GRHEAP_Result registry_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)reader;
  (void)user;
  GLECMA_Registry * t = payload;
  size_t size = 0;
  if (t->capacity < GLECMA_REGISTRY_LEAST || (t->capacity & (t->capacity - 1u)) != 0 || t->used > t->capacity ||
      grheap_size_of(grheap_heap_get(context), payload, &size) != GRHEAP_OK || bytes_of(t->capacity) != size) {
    return GRHEAP_ERR_INVALID;
  }
  // A target the image has not is a slot of 0 that nothing reported, so the records are looked at before any is trusted.
  t->flags = GLECMA_REGISTRY_STALE;
  t->dead = 1;
  t->scan = t->first = 0;
  return GRHEAP_OK;
}

static const GRHEAP_WeakSpec registry_weak = {GRHEAP_WEAK_RANGE, 0, 0, 0, true, registry_cleared};

static const GRHEAP_Type registry_type = GRHEAP_TYPE_INIT_ALL("lang-ecmascript finalization registry", sizeof(GLECMA_Registry),
    registry_trace, NULL, &registry_weak, no_snapshot, registry_restore, &glecma_value_codec, NULL, registry_range, NULL);

const GRHEAP_Type * glecma_registry_type(void) {
  return &registry_type;
}

GLECMA_Registry * glecma_registry_of(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return grheap_type_of(agent->heap, cell) == &registry_type ? cell : NULL;
}

static GLECMA_Registry * at(const GLECMA_Agent * agent, GLECMA_Handle table) {
  return glecma_value_cell(word_in(agent, table));
}

static GLECMA_Result unwinding(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The run is unwinding", NULL, NULL, 0, NULL);
  return GLECMA_ERR_LIMIT;
}

/* ---- Making a table ------------------------------------------------------------------------------------------------ */

static GLECMA_Result make(GLECMA_Agent * agent, uint32_t capacity, GLECMA_Handle * out_table, GLECMA_Failure * failure) {
  const uint64_t bytes = bytes_of(capacity);
  if (bytes > SIZE_MAX / 2u) {
    glecma_failure_set(failure, GLECMA_ERR_OOM, "The table needs more memory than the target addresses", NULL, NULL, 0, NULL);
    return GLECMA_ERR_OOM;
  }
  GLECMA_Handle made;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &made, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * cell = NULL;
  r = glecma_alloc(agent, &registry_type, (size_t)bytes, &cell, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent);
    return r;
  }
  GLECMA_Registry * t = cell; // zeroed: no record, and every chain empty
  t->capacity = capacity;
  t->hash_epoch = agent->hash_epoch;
  (void)glecma_handle_set(agent, made, glecma_value_from_cell(GLECMA_TAG_OBJECT, t));
  *out_table = made;
  return GLECMA_OK;
}

GLECMA_Result glecma_registry_new(GLECMA_Agent * agent, GLECMA_Handle job, GLECMA_Handle realm, GLECMA_Handle * out_table,
    GLECMA_Failure * failure) {
  const GLECMA_Result r = make(agent, GLECMA_REGISTRY_LEAST, out_table, failure);
  if (r == GLECMA_OK) {
    GLECMA_Registry * t = at(agent, *out_table);
    glecma_store(agent, t, &t->job, word_in(agent, job));
    glecma_store(agent, t, &t->realm, word_in(agent, realm));
  }
  return r;
}

static void link(GLECMA_Registry * t, uint32_t i, uint32_t hash) {
  uint32_t * head = &array_of(t, BUCKETS)[hash & (t->capacity - 1u)];
  array_of(t, HASHES)[i] = hash;
  array_of(t, NEXTS)[i] = *head;
  array_of(t, BEFORES)[i] = 0;
  if (*head != 0) {
    array_of(t, BEFORES)[*head - 1u] = i + 1u;
  }
  *head = i + 1u;
  array_of(t, STATES)[i] |= GLECMA_RECORD_LINKED;
}

/* Frees a record. It is taken out of its chain by its place, since its token may have died. */
static void set_free(GLECMA_Agent * agent, GLECMA_Registry * t, uint32_t i) {
  uint32_t * states = array_of(t, STATES);
  if ((states[i] & GLECMA_RECORD_LINKED) != 0) {
    const uint32_t next = array_of(t, NEXTS)[i], before = array_of(t, BEFORES)[i];
    if (before != 0) {
      array_of(t, NEXTS)[before - 1u] = next;
    } else {
      array_of(t, BUCKETS)[array_of(t, HASHES)[i] & (t->capacity - 1u)] = next;
    }
    if (next != 0) {
      array_of(t, BEFORES)[next - 1u] = before;
    }
  }
  if ((states[i] & GLECMA_RECORD_STATE) == GLECMA_RECORD_DEAD && t->dead != 0) {
    t->dead--;
  }
  states[i] = GLECMA_RECORD_FREE;
  glecma_store(agent, t, held_at(t, i), GLECMA_UNDEFINED);
  (void)grheap_clear_range(agent->heap, t, weak_at(t, i), 2u * sizeof(GLECMA_Value));
  t->count--;
  if (i == t->first) {
    t->first++;
  }
}

/* The smallest capacity that is at least twice `count`. */
static uint32_t capacity_for(uint32_t count) {
  uint32_t capacity = GLECMA_REGISTRY_LEAST;
  while (capacity < 2u * (uint64_t)count) {
    capacity *= 2u;
  }
  return capacity;
}

/*
 * Copies the records that are not free, in their order, to a new table and leaves that in the handle. Until then the old one is the registry's and is
 * not touched. A LIVE record whose target reads 0 is DEAD in the new table: a collection reports a slot once, and it was not
 * this one. A target that dies after it was copied is reported to the new table too.
 */
static GLECMA_Result rebuild(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_Handle made;
  const GLECMA_Result r = make(agent, capacity_for(at(agent, table)->count), &made, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Registry * from = at(agent, table);
  GLECMA_Registry * to = at(agent, made);
  glecma_store(agent, to, &to->job, from->job);
  glecma_store(agent, to, &to->realm, from->realm);
  to->queued = from->queued;
  const uint32_t used = from->used;
  for (uint32_t i = from->first; i < used;) {
    const uint32_t part = used - i < GLECMA_WORK_CHUNK ? used - i : GLECMA_WORK_CHUNK;
    from = at(agent, table);
    to = at(agent, made);
    for (uint32_t end = i + part; i < end; i++) {
      const uint32_t state = array_of(from, STATES)[i];
      if ((state & GLECMA_RECORD_STATE) == GLECMA_RECORD_FREE) {
        continue;
      }
      const uint32_t k = to->used++;
      const GLECMA_Value target = target_at(agent, from, i), token = token_at(agent, from, i);
      const bool live = (state & GLECMA_RECORD_STATE) == GLECMA_RECORD_LIVE && target != 0;
      to->count++;
      to->dead += live ? 0u : 1u;
      array_of(to, STATES)[k] = live ? GLECMA_RECORD_LIVE : GLECMA_RECORD_DEAD;
      glecma_store(agent, to, held_at(to, k), *held_at(from, i));
      if (live) {
        glecma_store(agent, to, &weak_at(to, k)[0], target);
      }
      if (token != 0) {
        glecma_store(agent, to, &weak_at(to, k)[1], token);
        link(to, k, array_of(from, HASHES)[i]);
      }
    }
    if (!glecma_work_report(poll, part)) {
      glecma_handle_drop_last(agent);
      return unwinding(failure);
    }
  }
  (void)glecma_handle_set(agent, table, word_in(agent, made));
  glecma_handle_drop_last(agent);
  return GLECMA_OK;
}

/*
 * Gives a table out of an image chains that can be read, and looks at every record again, in place. STALE is set before the first word is
 * written and falls at the end, so what stops this half way leaves a table that says so. `dead` is 0 before the walk: a collection
 * at one of its reports counts a record the walk has passed, and one it has not is at worst counted twice.
 */
static GLECMA_Result settle(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  GLECMA_Registry * t = at(agent, table);
  if ((t->flags & GLECMA_REGISTRY_STALE) == 0 && t->hash_epoch == agent->hash_epoch) {
    return GLECMA_OK;
  }
  GLECMA_Handle held;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &held, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  t = at(agent, table);
  t->flags |= GLECMA_REGISTRY_STALE;
  const uint32_t capacity = t->capacity, used = t->used;
  t->dead = t->count = t->scan = t->first = 0;
  for (uint32_t b = 0; b < capacity;) {
    const uint32_t part = capacity - b < GLECMA_WORK_CHUNK ? capacity - b : GLECMA_WORK_CHUNK;
    memset(array_of(at(agent, table), BUCKETS) + b, 0, part * sizeof(uint32_t));
    b += part;
    if (!glecma_work_report(poll, part)) {
      r = unwinding(failure);
      break;
    }
  }
  for (uint32_t i = 0; r == GLECMA_OK && i < used;) {
    const uint32_t part = used - i < GLECMA_WORK_CHUNK ? used - i : GLECMA_WORK_CHUNK;
    for (uint32_t end = i + part; r == GLECMA_OK && i < end; i++) {
      t = at(agent, table);
      uint32_t * state = &array_of(t, STATES)[i];
      if ((*state & GLECMA_RECORD_STATE) == GLECMA_RECORD_FREE) {
        *state = GLECMA_RECORD_FREE;
        continue;
      }
      const bool live = (*state & GLECMA_RECORD_STATE) == GLECMA_RECORD_LIVE && target_at(agent, t, i) != 0;
      *state = live ? GLECMA_RECORD_LIVE : GLECMA_RECORD_DEAD;
      t->count++;
      t->dead += live ? 0u : 1u;
      const GLECMA_Value token = token_at(agent, t, i);
      if (token != 0) {
        uint32_t hash = 0;
        (void)glecma_handle_set(agent, held, token); // nothing else may hold it while its ID is made
        r = glecma_value_hash(agent, token, &hash, failure);
        if (r == GLECMA_OK) {
          link(at(agent, table), i, hash);
        }
      }
    }
    if (r == GLECMA_OK) {
      (void)glecma_handle_set(agent, held, GLECMA_UNDEFINED);
      r = glecma_work_report(poll, part) ? r : unwinding(failure);
    }
  }
  glecma_handle_drop_last(agent);
  if (r == GLECMA_OK) {
    t = at(agent, table);
    t->hash_epoch = agent->hash_epoch;
    t->flags = 0;
  }
  return r;
}

/* ---- Registering, unregistering, taking ---------------------------------------------------------------------------- */

GLECMA_Result glecma_registry_add(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle target, GLECMA_Handle held,
    GLECMA_Handle token, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  const bool named = !glecma_value_is_undefined(word_in(agent, token));
  uint32_t hash = 0;
  GLECMA_Result r = named ? glecma_value_hash(agent, word_in(agent, token), &hash, failure) : GLECMA_OK;
  if (r == GLECMA_OK) {
    r = settle(agent, table, poll, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  if (at(agent, table)->count >= agent->options[GLECMA_OPTION_COLLECTION_ENTRIES]) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The registry has as many records as it may", NULL, "collection_entries", 0, NULL);
    return GLECMA_ERR_LIMIT;
  }
  if (at(agent, table)->used == at(agent, table)->capacity) {
    r = rebuild(agent, table, poll, failure);
    if (r != GLECMA_OK) {
      return r;
    }
  }
  GLECMA_Registry * t = at(agent, table);
  const uint32_t i = t->used++;
  t->count++;
  array_of(t, STATES)[i] = GLECMA_RECORD_LIVE;
  glecma_store(agent, t, held_at(t, i), word_in(agent, held));
  glecma_store(agent, t, &weak_at(t, i)[0], word_in(agent, target));
  if (named) {
    glecma_store(agent, t, &weak_at(t, i)[1], word_in(agent, token));
    link(t, i, hash);
  }
  return GLECMA_OK;
}

/* Makes a table smaller that has few records left, or goes on without: the program did not ask. Only the end of the run is passed on. */
static GLECMA_Result shrink(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  const GLECMA_Registry * t = at(agent, table);
  if (t->capacity <= 64u || t->count > t->capacity / 16u || (t->count & (t->count - 1u)) != 0) {
    return GLECMA_OK;
  }
  const GLECMA_Result r = rebuild(agent, table, poll, failure);
  return r != GLECMA_OK && poll != NULL && poll->aborted ? r : GLECMA_OK;
}

GLECMA_Result glecma_registry_remove(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle token, bool * out_removed,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  uint32_t hash = 0;
  *out_removed = false;
  GLECMA_Result r = glecma_value_hash(agent, word_in(agent, token), &hash, failure);
  if (r == GLECMA_OK) {
    r = settle(agent, table, poll, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Registry * t = at(agent, table);
  for (uint32_t next = array_of(t, BUCKETS)[hash & (t->capacity - 1u)]; next != 0;) {
    const uint32_t i = next - 1u;
    next = array_of(t, NEXTS)[i];
    if (array_of(t, HASHES)[i] == hash && token_at(agent, t, i) == word_in(agent, token)) {
      set_free(agent, t, i);
      *out_removed = true;
    }
    if (!glecma_work_report(poll, 1)) {
      return unwinding(failure);
    }
    t = at(agent, table);
  }
  return *out_removed ? shrink(agent, table, poll, failure) : GLECMA_OK;
}

GLECMA_Result glecma_registry_take(GLECMA_Agent * agent, GLECMA_Handle table, GLECMA_Handle out, bool * out_taken,
    GLECMA_WorkPoll * poll, GLECMA_Failure * failure) {
  *out_taken = false;
  GLECMA_Result r = settle(agent, table, poll, failure);
  if (r == GLECMA_OK) {
    r = shrink(agent, table, poll, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Registry * t = at(agent, table);
  for (uint32_t passed = 0; t->dead != 0 && t->scan < t->used;) {
    if ((array_of(t, STATES)[t->scan] & GLECMA_RECORD_STATE) == GLECMA_RECORD_DEAD) {
      (void)glecma_handle_set(agent, out, *held_at(t, t->scan));
      set_free(agent, t, t->scan);
      *out_taken = true;
      return GLECMA_OK;
    }
    t->scan++;
    if (++passed % GLECMA_WORK_CHUNK == 0) {
      if (!glecma_work_report(poll, GLECMA_WORK_CHUNK)) {
        return unwinding(failure);
      }
      t = at(agent, table); // a collection there may have lowered `scan`
    }
  }
  t->dead = 0;
  return GLECMA_OK;
}

/* ---- The agent's registries ---------------------------------------------------------------------------------------- */

static GRHEAP_Result list_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader, void * user) {
  (void)reader;
  (void)user;
  const GLECMA_WeakList * l = payload;
  size_t size = 0;
  return grheap_size_of(grheap_heap_get(context), payload, &size) == GRHEAP_OK && l->used <= l->capacity && l->live <= l->used &&
          GLECMA_WEAK_LIST_SLOTS + (uint64_t)l->capacity * sizeof(uint64_t) == size
      ? GRHEAP_OK
      : GRHEAP_ERR_INVALID;
}

static const GRHEAP_Type list_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript registry list", GLECMA_WEAK_LIST_SLOTS, NULL, NULL,
    &glecma_weak_list_spec, no_snapshot, list_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_registry_list_type(void) {
  return &list_type;
}

GLECMA_Result glecma_registry_enlist(GLECMA_Agent * agent, GLECMA_Handle registry, GLECMA_Failure * failure) {
  const GLECMA_Value list = glecma_agent_record(agent)->registries;
  const GLECMA_WeakList * l = glecma_value_is_object(list) ? glecma_value_cell(list) : NULL;
  if (l == NULL || l->used == l->capacity) {
    GLECMA_Handle grown;
    const uint32_t live = glecma_weak_list_live(agent, list);
    const GLECMA_Result r = glecma_weak_list_new(agent, &list_type, live < 4u ? 8u : live * 2u, &grown, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_AgentRecord * record = glecma_agent_record(agent);
    glecma_weak_list_copy(agent, record->registries, word_in(agent, grown));
    glecma_store(agent, record, &record->registries, word_in(agent, grown));
    glecma_handle_drop_last(agent);
  }
  glecma_weak_list_append(agent, glecma_agent_record(agent)->registries, word_in(agent, registry));
  return GLECMA_OK;
}

/* The table of a registry object. */
static GLECMA_Value table_of(const GLECMA_Agent * agent, GLECMA_Value registry) {
  GLECMA_Value table = GLECMA_UNDEFINED;
  return glecma_islot_get(agent, registry, GLECMA_ISLOT_FINALIZATION_DATA, &table) ? table : GLECMA_UNDEFINED;
}

/* One registry's cleanup job, in the caller's scope. That it has one is noted last, where nothing can be refused, so it has one at most. */
static GLECMA_Result enqueue_job(GLECMA_Agent * agent, GLECMA_Value registry) {
  GLECMA_Handle object, table, job, realm, arguments;
  GLECMA_Result r = glecma_handle_new(agent, registry, &object, NULL);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, table_of(agent, word_in(agent, object)), &table, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, at(agent, table)->job, &job, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, at(agent, table)->realm, &realm, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, 1, &arguments, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_slots_set(agent, arguments, 0, word_in(agent, object));
  }
  if (r == GLECMA_OK) {
    r = glecma_cleanup_job_enqueue(agent, job, arguments, realm);
  }
  if (r == GLECMA_OK) {
    at(agent, table)->queued = 1;
  }
  return r;
}

void glecma_registry_job_begun(GLECMA_Agent * agent, GLECMA_Value callback, GLECMA_Value arguments) {
  uint32_t count = 0;
  const GLECMA_Value * words = glecma_value_is_object(arguments) ? glecma_slots_value_words(arguments, &count) : NULL;
  GLECMA_Registry * t = words == NULL || count != 1 ? NULL : glecma_registry_of(agent, table_of(agent, words[0]));
  if (t != NULL && t->job == callback) {
    t->queued = 0;
    agent->cleanup_due = true;
  }
}

GLECMA_Result glecma_registry_scan(GLECMA_Agent * agent) {
  GRHEAP_Stats stats = {0};
  (void)grheap_stats(agent->heap, &stats);
  const uint64_t cleared = stats.weak_cleared;
  if (!agent->cleanup_due && cleared == agent->cleared_seen) {
    return GLECMA_OK;
  }
  agent->cleanup_due = false;
  agent->cleared_seen = cleared;
  const GLECMA_AgentRecord * record = glecma_agent_record(agent);
  if (record == NULL || !glecma_value_is_object(record->registries)) {
    return GLECMA_OK;
  }
  GLECMA_Result r = GLECMA_OK;
  for (uint32_t i = 0; r == GLECMA_OK; i++) {
    const GLECMA_Value list = glecma_agent_record(agent)->registries; // an allocation may have moved it; nothing replaces it here
    if (i >= ((const GLECMA_WeakList *)glecma_value_cell(list))->used) {
      break;
    }
    const GLECMA_Value registry = glecma_weak_list_read(agent, list, i);
    const GLECMA_Registry * t = registry == 0 ? NULL : glecma_registry_of(agent, table_of(agent, registry));
    if (t == NULL || t->dead == 0 || t->queued != 0) {
      continue;
    }
    r = glecma_scope_open(agent, NULL);
    if (r == GLECMA_OK) {
      r = enqueue_job(agent, registry);
      (void)glecma_scope_close(agent);
    }
  }
  if (r != GLECMA_OK) {
    agent->cleanup_due = true;
  }
  return r;
}
