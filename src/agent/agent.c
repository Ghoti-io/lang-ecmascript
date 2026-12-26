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
 * The engine's key, attach and its refusals, and the one root source.
 */

#include <ghoti.io/lang-ecmascript/macros.h>
#include <ghoti.io/lang-ecmascript/libver.h>

#include "agent/agent_internal.h"
#include "buffer/block.h"
#include "object/function.h"
#include "realm/realm.h"
#include "core/core_internal.h"
#include "engine/engine.h"
#include "interp/async_waits.h"
#include "interp/interp.h"
#include "interp/seam.h"

#include <ghoti.io/cutil/clock.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/masking.h>
#include <ghoti.io/runtime-core/b/roots.h>
#include <ghoti.io/runtime-core/b/seeds.h>
#include <ghoti.io/runtime-heap/options.h>
#include <ghoti.io/runtime-heap/store.h>

#include <string.h>

#define GLECMA_STRINGIFY_INNER(x) #x
#define GLECMA_STRINGIFY(x) GLECMA_STRINGIFY_INNER(x)

/* ---- The key ------------------------------------------------------------ */

static void agent_destroy(GRCORE_Context * context, void * value);

// The name carries the symbol namespace token, so two builds of the engine in
// one process have two keys of one family, and attach finds the other by name.
//
// The agent's state belongs in a context snapshot, so the key has a snapshot
// identity. It has no snapshot hooks yet, so runtime-core refuses a snapshot
// of a context that holds it, naming the key, rather than leaving the agent
// behind. The identity becomes the engine's build identity when the hooks
// exist.
static const GRCORE_Key agent_key = GRCORE_KEY_INIT(
    GLECMA_AGENT_KEY_FAMILY GLECMA_STRINGIFY(GHOTIIO_LANG_ECMASCRIPT_NAME),
    GRCORE_CARDINALITY_ONE, GRCORE_PHASE_NONE, agent_destroy, NULL, NULL, NULL, NULL,
    GLECMA_AGENT_KEY_FAMILY GLECMA_STRINGIFY(GHOTIIO_LANG_ECMASCRIPT_NAME) " "
    GLECMA_VERSION_STRING);

const GRCORE_Key * glecma_agent_key(void) {
  return &agent_key;
}

/* ---- Root slots --------------------------------------------------------- */

static const char * const root_slot_names[GLECMA_ROOT_COUNT] = {
    [GLECMA_ROOT_REALM_TABLE] = "realm_table",
    [GLECMA_ROOT_WELL_KNOWN_SYMBOLS] = "well_known_symbols",
    [GLECMA_ROOT_JOB_QUEUE] = "job_queue",
    [GLECMA_ROOT_PENDING_EXCEPTION] = "pending_exception",
    [GLECMA_ROOT_RUN_RESULT] = "run_result",
    [GLECMA_ROOT_PERSISTENT_TABLE] = "persistent_table",
    [GLECMA_ROOT_ENTRY_REALM] = "entry_realm",
    [GLECMA_ROOT_KEPT_ALIVE] = "kept_alive",
    [GLECMA_ROOT_SCRIPT_EXCEPTION] = "script_exception",
    [GLECMA_ROOT_JOINING] = "joining",
    [GLECMA_ROOT_ASYNC_WAITS] = "async_waits",
};

const char * glecma_root_slot_name(GLECMA_RootSlot slot) {
  if ((unsigned)slot >= GLECMA_ROOT_COUNT) {
    return "";
  }
  return root_slot_names[slot];
}

GLECMA_Value glecma_agent_root(const GLECMA_Agent * agent, GLECMA_RootSlot slot) {
  if (agent == NULL || (unsigned)slot >= GLECMA_ROOT_COUNT) {
    return GLECMA_UNDEFINED;
  }
  return agent->roots[slot];
}

void glecma_agent_set_zone_db(GLECMA_Agent * agent, GCHRON_ZoneDb * db) {
  agent->zone_db = db;
}

void glecma_agent_set_restore_clock(GLECMA_Agent * agent, const GCHRON_Clock * clock) {
  agent->restore_clock = clock;
}

const char * glecma_agent_unrestored_zone(const GLECMA_Agent * agent) {
  return agent->unrestored_zone;
}

GLECMA_Result glecma_agent_set_root(GLECMA_Agent * agent, GLECMA_RootSlot slot,
    GLECMA_Value value) {
  if (agent == NULL || (unsigned)slot >= GLECMA_ROOT_COUNT) {
    return GLECMA_ERR_INVALID;
  }
  if (grheap_store_word(agent->heap, NULL, &agent->roots[slot], value) != GRHEAP_OK) {
    return GLECMA_ERR_INVALID;
  }
  return GLECMA_OK;
}

// Reports the agent root slots and then every slot of the handle stack,
// and nothing else: a bounded set, whatever the program holds (every table
// that grows is a heap object reached from one of these).
static void agent_enumerate(GRCORE_Context * context, void * value,
    const GRCORE_RootVisitor * visitor) {
  (void)context;
  GLECMA_Agent * agent = value;
  if (visitor->slot == NULL) {
    return;
  }
  for (unsigned i = 0; i < GLECMA_ROOT_COUNT; i++) {
    visitor->slot(visitor->user, &agent->roots[i]);
  }
  for (size_t i = 0; i < agent->slot_top; i++) {
    visitor->slot(visitor->user, &agent->slots[i]);
  }
  agent->reported_agent_slots = GLECMA_ROOT_COUNT;
  agent->reported_handle_slots = agent->slot_top;
}

static const GRCORE_RootSource agent_root_source = GRCORE_ROOT_SOURCE_INIT_CODEC(
    "lang-ecmascript agent", agent_enumerate, &glecma_value_codec);

void glecma_agent_root_counts(const GLECMA_Agent * agent, uint64_t * out_agent_slots,
    uint64_t * out_handle_slots) {
  if (out_agent_slots != NULL) {
    *out_agent_slots = agent == NULL ? 0 : agent->reported_agent_slots;
  }
  if (out_handle_slots != NULL) {
    *out_handle_slots = agent == NULL ? 0 : agent->reported_handle_slots;
  }
}

/* ---- Refusals ----------------------------------------------------------- */

static const char * const attach_reason_names[GLECMA_ATTACH_REASON_COUNT] = {
    [GLECMA_ATTACH_OK] = NULL,
    [GLECMA_ATTACH_ARGUMENT] = "argument",
    [GLECMA_ATTACH_CONTEXT_STATE] = "context_state",
    [GLECMA_ATTACH_NO_HEAP] = "no_heap",
    [GLECMA_ATTACH_ALREADY_ATTACHED] = "already_attached",
    [GLECMA_ATTACH_ANOTHER_BUILD] = "another_build",
    [GLECMA_ATTACH_HEAP_MODE] = "heap_mode",
    [GLECMA_ATTACH_ADDRESS_RANGE] = "address_range",
    [GLECMA_ATTACH_DEPENDENCY_VERSION] = "dependency_version",
    [GLECMA_ATTACH_OPTIONS] = "options",
};

const char * glecma_attach_reason_name(GLECMA_AttachReason reason) {
  if ((unsigned)reason >= GLECMA_ATTACH_REASON_COUNT) {
    return NULL;
  }
  return attach_reason_names[reason];
}

static GLECMA_Result refuse(GLECMA_Failure * failure, GLECMA_Result result,
    GLECMA_AttachReason reason, const char * message) {
  glecma_failure_set(failure, result, message, NULL, NULL, 0, NULL);
  glecma_failure_set_reason(failure, glecma_attach_reason_name(reason));
  return result;
}

GLECMA_Result glecma_agent_alloc_failed(GRCORE_Context * context, uint64_t refusals_before,
    GLECMA_Failure * failure) {
  if (grcore_context_memory_refusals(context) != refusals_before) {
    glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The context's memory budget refused the allocation",
        NULL, "memory", 0, NULL);
    return GLECMA_ERR_LIMIT;
  }
  glecma_failure_set(failure, GLECMA_ERR_OOM, "The allocator returned NULL", NULL, NULL, 0, NULL);
  return GLECMA_ERR_OOM;
}

GLECMA_Result glecma_agent_heap_result(GLECMA_Agent * agent, GRHEAP_Result result,
    GLECMA_Failure * failure) {
  (void)agent;
  switch (result) {
    case GRHEAP_OK:
      glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
      return GLECMA_OK;
    case GRHEAP_ERR_LIMIT:
      // The heap answers LIMIT only when the context's refusal count rose
      // during the attempt: the budget and the reserve refused it.
      glecma_failure_set(failure, GLECMA_ERR_LIMIT, "The context's memory budget refused the allocation",
          NULL, "memory", 0, NULL);
      return GLECMA_ERR_LIMIT;
    case GRHEAP_ERR_OOM:
      glecma_failure_set(failure, GLECMA_ERR_OOM, "The allocator returned NULL", NULL, NULL, 0, NULL);
      return GLECMA_ERR_OOM;
    default:
      // The engine never calls the heap in a way the heap calls invalid.
      glecma_failure_set(failure, GLECMA_ERR_INTERNAL, "The heap refused a call the engine made", NULL,
          NULL, 0, NULL);
      return GLECMA_ERR_INTERNAL;
  }
}

/* ---- Attach ------------------------------------------------------------- */

// Whether a key belongs to this engine's family: every build names its key
// with the family and then its own namespace token.
static bool key_of_family(const GRCORE_Key * key) {
  size_t n = sizeof(GLECMA_AGENT_KEY_FAMILY) - 1;
  return key != NULL && key->name != NULL && strncmp(key->name, GLECMA_AGENT_KEY_FAMILY, n) == 0;
}

static GLECMA_Result attach(GRCORE_Context * context, GLECMA_Failure * failure, GLECMA_Agent ** out_agent,
    bool restoring);

GLECMA_Result glecma_agent_attach(GRCORE_Context * context, GLECMA_Failure * failure,
    GLECMA_Agent ** out_agent) {
  return attach(context, failure, out_agent, false);
}

GLECMA_Result glecma_agent_attach_for_restore(GRCORE_Context * context, GLECMA_Failure * failure,
    GLECMA_Agent ** out_agent) {
  return attach(context, failure, out_agent, true);
}

// `restoring` attaches the agent a heap image is to be restored into: it makes
// no heap object (the realm table the image carries is the one the agent
// will have, so the heap is as empty as a restore requires) and leaves every
// root slot undefined until the restore writes them.
static GLECMA_Result attach(GRCORE_Context * context, GLECMA_Failure * failure, GLECMA_Agent ** out_agent,
    bool restoring) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (context == NULL || out_agent == NULL) {
    return refuse(failure, GLECMA_ERR_INVALID, GLECMA_ATTACH_ARGUMENT, "A NULL context or output");
  }
  GRCORE_ContextState state = grcore_context_state(context);
  if (!grcore_context_is_owner(context) || state == GRCORE_CONTEXT_RUNNING) {
    return refuse(failure, GLECMA_ERR_INVALID, GLECMA_ATTACH_CONTEXT_STATE,
        "The caller does not own the context, or it is running");
  }
  GRHEAP_Heap * heap = grheap_heap_get(context);
  if (heap == NULL) {
    return refuse(failure, GLECMA_ERR_INVALID, GLECMA_ATTACH_NO_HEAP, "The context has no heap");
  }
  size_t registrations = grcore_context_registration_count(context);
  for (size_t i = 0; i < registrations; i++) {
    const GRCORE_Key * key = NULL;
    if (grcore_context_registration(context, i, &key, NULL) != GRCORE_OK) {
      continue;
    }
    if (key == &agent_key) {
      return refuse(failure, GLECMA_ERR_INVALID, GLECMA_ATTACH_ALREADY_ATTACHED,
          "The context already has an agent of this engine");
    }
    if (key_of_family(key)) {
      return refuse(failure, GLECMA_ERR_INVALID, GLECMA_ATTACH_ANOTHER_BUILD,
          "The context already has an agent of another build of this engine");
    }
  }
  // The engine runs in the collected mode only (an arena reset would free
  // the agent's tables under it), and every address must fit the word.
  const GRHEAP_Attach needs = GRHEAP_ATTACH_INIT("lang-ecmascript", GLECMA_VALUE_ADDRESS_BITS,
      GRHEAP_ATTACH_MODE_COLLECTED);
  GRHEAP_AttachReason why = GRHEAP_ATTACH_OK;
  GRHEAP_Result checked = grheap_attach_check(heap, &needs, &why);
  if (checked == GRHEAP_ERR_UNSUPPORTED) {
    if (why == GRHEAP_ATTACH_ADDRESS_RANGE) {
      return refuse(failure, GLECMA_ERR_UNSUPPORTED, GLECMA_ATTACH_ADDRESS_RANGE,
          "The heap's address range is wider than the value word encodes");
    }
    return refuse(failure, GLECMA_ERR_UNSUPPORTED, GLECMA_ATTACH_HEAP_MODE,
        "The heap's mode is not one the engine runs in");
  }
  if (checked != GRHEAP_OK) {
    glecma_failure_set(failure, GLECMA_ERR_INTERNAL, "The heap refused the attach description", NULL,
        NULL, 0, NULL);
    return GLECMA_ERR_INTERNAL;
  }
  // A `free` dependency (runtime-core's engine-facing interface, the formats
  // it shares with the heap) must be the version built against; the engine's
  // registration makes the same check.
  GLECMA_BuiltAgainst built = glecma_built_against();
  GLECMA_Failure named = GLECMA_FAILURE_INIT;
  if (glecma_engine_check_versions(context, &built, &named) != GLECMA_OK) {
    return refuse(failure, GLECMA_ERR_UNSUPPORTED, GLECMA_ATTACH_DEPENDENCY_VERSION, named.message);
  }
  uint64_t options[GLECMA_OPTION_COUNT];
  if (!glecma_options_read(grcore_context_options(context), options)) {
    return refuse(failure, GLECMA_ERR_INVALID, GLECMA_ATTACH_OPTIONS,
        "The engine options under the key are not this build's");
  }

  // Everything that can be refused has been; what is left can only run out
  // of memory, and undoes itself when it does.
  const GRCORE_Allocator * allocator = grcore_context_allocator(context);
  uint64_t refusals = grcore_context_memory_refusals(context);
  GLECMA_Agent * agent = gcu_allocator_calloc(allocator, 1, sizeof(*agent));
  if (agent == NULL) {
    return glecma_agent_alloc_failed(context, refusals, failure);
  }
  agent->context = context;
  agent->heap = heap;
  agent->allocator = allocator;
  agent->run_limits = (GLECMA_Limits)GLECMA_LIMITS_INIT;
  agent->run_limits_set = glecma_options_read_run_limits(grcore_context_options(context), &agent->run_limits);
  for (unsigned i = 0; i < GLECMA_ROOT_COUNT; i++) {
    agent->roots[i] = GLECMA_UNDEFINED;
  }
  memcpy(agent->options, options, sizeof(options));
  // The host's seed replaces draw 0 when it supplied one; nothing is seeded
  // from a clock.
  if (!glecma_options_read_hash_seed(grcore_context_options(context), &agent->hash_seed)) {
    agent->hash_seed = grcore_context_seed_draw(context, 0);
  }
  agent->hash_epoch = 1;
  agent->kept_turn = 1;
  agent->symbol_serial = 1;
  agent->thresholds.dictionary_properties = GLECMA_SHAPE_DICTIONARY_PROPERTIES;
  agent->thresholds.transition_fanout = GLECMA_SHAPE_TRANSITION_FANOUT;
  agent->thresholds.inline_slots = GLECMA_OBJECT_INLINE_SLOTS;
  agent->element_thresholds.dense_min = GLECMA_ELEMENTS_DENSE_MIN;
  agent->element_thresholds.sparse_ratio = GLECMA_ELEMENTS_SPARSE_RATIO;
  agent->index_masking = grcore_context_index_masking(context);
  agent->hooks.size = (uint32_t)sizeof(agent->hooks);

  refusals = grcore_context_memory_refusals(context);
  GRCORE_Result added = grcore_context_add_root_source(context, &agent_root_source, agent);
  if (added != GRCORE_OK) {
    gcu_allocator_free(allocator, agent);
    if (added == GRCORE_ERR_LIMIT || added == GRCORE_ERR_OOM) {
      return glecma_agent_alloc_failed(context, refusals, failure);
    }
    glecma_failure_set(failure, GLECMA_ERR_INTERNAL, "The context refused the root source", NULL, NULL,
        0, NULL);
    return GLECMA_ERR_INTERNAL;
  }
  // The realm table fills its root slot: the one heap allocation of attach,
  // made before the key so that a refusal here is undone with the root source.
  agent->alloc_lifetime = GRHEAP_LIFETIME_DEFAULT;
  GLECMA_Result table = glecma_realm_natives_register(agent, failure);
  if (table == GLECMA_OK) {
    table = glecma_function_types_register(agent, failure);
  }
  if (table == GLECMA_OK && !restoring) {
    table = glecma_realm_table_init(agent, failure);
  }
  if (table != GLECMA_OK) {
    (void)grcore_context_remove_root_source(context, &agent_root_source, agent);
    glecma_agent_types_release(agent);
    gcu_allocator_free(allocator, agent->natives);
    gcu_allocator_free(allocator, agent);
    return table;
  }
  // The key last: a registration cannot be taken back, so it is made only
  // when nothing after it can fail.
  refusals = grcore_context_memory_refusals(context);
  GRCORE_Result registered = grcore_context_register(context, &agent_key, agent);
  if (registered != GRCORE_OK) {
    (void)grcore_context_remove_root_source(context, &agent_root_source, agent);
    glecma_agent_types_release(agent);
    gcu_allocator_free(allocator, agent->natives);
    gcu_allocator_free(allocator, agent);
    if (registered == GRCORE_ERR_OOM || registered == GRCORE_ERR_LIMIT) {
      return glecma_agent_alloc_failed(context, refusals, failure);
    }
    glecma_failure_set(failure, GLECMA_ERR_INTERNAL, "The context refused the key", NULL, NULL, 0, NULL);
    return GLECMA_ERR_INTERNAL;
  }
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  *out_agent = agent;
  return GLECMA_OK;
}

// The key's destructor, in the context's teardown order (reverse registration,
// before the heap's own key is torn down when the heap was made first).
static void agent_destroy(GRCORE_Context * context, void * value) {
  GLECMA_Agent * agent = value;
  (void)grcore_context_remove_root_source(context, &agent_root_source, agent);
  glecma_seam_release(agent);
  glecma_interp_release(agent);
  glecma_agent_handles_release(agent);
  glecma_agent_types_release(agent);
  glecma_shared_blocks_release(agent);
  glecma_async_waits_release(agent);
  gcu_allocator_free(agent->allocator, agent->collation);
  gcu_allocator_free(agent->allocator, agent->natives);
  gcu_allocator_free(agent->allocator, agent);
}

GLECMA_Agent * glecma_agent_of(const GRCORE_Context * context) {
  if (context == NULL) {
    return NULL;
  }
  return grcore_context_slot(context, &agent_key);
}

GRCORE_Context * glecma_agent_context(const GLECMA_Agent * agent) {
  return agent == NULL ? NULL : agent->context;
}

GRHEAP_Heap * glecma_agent_heap(const GLECMA_Agent * agent) {
  return agent == NULL ? NULL : agent->heap;
}

uint64_t glecma_agent_hash_seed(const GLECMA_Agent * agent) {
  return agent == NULL ? 0 : agent->hash_seed;
}

uint64_t glecma_agent_option(const GLECMA_Agent * agent, GLECMA_Option option) {
  if (agent == NULL || (unsigned)option >= GLECMA_OPTION_COUNT) {
    return 0;
  }
  return agent->options[option];
}

int64_t glecma_agent_now(const GLECMA_Agent * agent) {
  return agent->clock.read != NULL ? agent->clock.read(agent->clock.user) : gcu_clock_monotonic_ns();
}

void glecma_agent_set_clock(GLECMA_Agent * agent, int64_t (*read)(void * user), void * user) {
  agent->clock.read = read;
  agent->clock.user = user;
}
