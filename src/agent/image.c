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
 * What a heap image needs of the engine (documentation/design.md, "Images"):
 * the list of the engine's heap types, the lookup by name an image's restore
 * resolves a type with, the attach for a restore and the settle that follows
 * it. The hooks themselves are each type's own, in the file of the type.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "bigint/progress.h"
#include "collection/table.h"
#include "collection/registry.h"
#include "collection/weak_ref.h"
#include "regexp/program.h"
#include "collection/weak_table.h"
#include "env/env.h"
#include "heap/heap.h"
#include "json/reader.h"
#include "interp/coroutine.h"
#include "key/key.h"
#include "key/key_internal.h"
#include "object/buffer_object.h"
#include "object/view_object.h"
#include "object/elements.h"
#include "object/host.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "object/namespace.h"
#include "object/private.h"
#include "object/proxy.h"
#include "realm/realm.h"
#include "unit/records.h"
#include "string/str.h"

#include <ghoti.io/runtime-heap/type.h>

#include <string.h>

/* ---- The list of heap types ------------------------------------------------------------------ */

static const GRHEAP_Type * env_declarative(void) {
  return glecma_env_type(GLECMA_ENV_DECLARATIVE);
}
static const GRHEAP_Type * env_function(void) {
  return glecma_env_type(GLECMA_ENV_FUNCTION);
}
static const GRHEAP_Type * env_module(void) {
  return glecma_env_type(GLECMA_ENV_MODULE);
}
static const GRHEAP_Type * env_object(void) {
  return glecma_env_type(GLECMA_ENV_OBJECT);
}
static const GRHEAP_Type * env_global(void) {
  return glecma_env_type(GLECMA_ENV_GLOBAL);
}
static const GRHEAP_Type * host_instance(void) {
  return glecma_host_instance_heap_type(false);
}
static const GRHEAP_Type * host_instance_finalized(void) {
  return glecma_host_instance_heap_type(true);
}

typedef const GRHEAP_Type * (*TypeFn)(void);

// One row for every GRHEAP_TYPE_INIT in src/ that this engine's heap can hold
// (tools/check-heap-types.py fails a type of src/ this list lacks, and a row
// that names none). The foreign reference is not one: its heap type belongs
// to the other engine, and only the macro that makes it is ours.
static const TypeFn type_fns[] = {
    glecma_slots_type,
    glecma_string_type,
    glecma_string_view_type,
    glecma_string_buffer_type,
    glecma_symbol_type,
    glecma_bigint_type,
    glecma_progress_type,
    glecma_object_type,
    glecma_named_store_type,
    glecma_accessor_pair_type,
    glecma_shape_type,
    glecma_property_table_type,
    glecma_transition_table_type,
    glecma_cell_dependents_type,
    glecma_dictionary_type,
    glecma_element_vector_type,
    glecma_element_map_type,
    glecma_proto_info_type,
    glecma_validity_cell_type,
    glecma_native_function_heap_type,
    glecma_error_heap_type,
    glecma_host_object_heap_type,
    host_instance,
    host_instance_finalized,
    glecma_private_name_heap_type,
    glecma_record_type,
    glecma_atom_table_type,
    glecma_hash_index_type,
    env_declarative,
    env_function,
    env_module,
    env_object,
    env_global,
    glecma_private_env_type,
    glecma_realm_type,
    glecma_unit_table_type,
    glecma_unit_record_type,
    glecma_feedback_type,
    glecma_evaluation_type,
    glecma_script_function_heap_type,
    glecma_coroutine_heap_type,
    glecma_realm_table_type,
    glecma_arguments_heap_type,
    glecma_proxy_heap_type,
    glecma_namespace_heap_type,
    glecma_array_buffer_heap_type,
    glecma_shared_buffer_heap_type,
    glecma_typed_array_heap_type,
    glecma_data_view_heap_type,
    glecma_map_table_type,
    glecma_weak_table_type,
    glecma_weak_index_type,
    glecma_weak_ref_type,
    glecma_regexp_program_type,
    glecma_regexp_match_type,
    glecma_registry_type,
    glecma_registry_list_type,
    glecma_json_reader_type,
};

size_t glecma_heap_type_count(void) {
  return sizeof(type_fns) / sizeof(type_fns[0]);
}

const GRHEAP_Type * glecma_heap_type_at(size_t index) {
  return index < glecma_heap_type_count() ? type_fns[index]() : NULL;
}

const GRHEAP_Type * glecma_heap_type_by_name(const char * name) {
  if (name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < glecma_heap_type_count(); i++) {
    const GRHEAP_Type * t = type_fns[i]();
    if (t != NULL && t->name != NULL && strcmp(t->name, name) == 0) {
      return t;
    }
  }
  return NULL;
}

/* ---- The settle ------------------------------------------------------------------------------- */

static bool record_complete(const GLECMA_Agent * agent) {
  const GLECMA_AgentRecord * record = glecma_agent_record(agent);
  if (record == NULL) {
    return false;
  }
  for (unsigned i = 0; i < GLECMA_WELL_KNOWN_COUNT; i++) {
    if (!glecma_value_is_symbol(record->well_known[i])) {
      return false;
    }
  }
  return true;
}

GLECMA_Result glecma_agent_settle_restored(GLECMA_Agent * agent, GLECMA_RestoreSeed seed, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  if (agent == NULL || !agent->restored.valid || (seed != GLECMA_SEED_KEEP && seed != GLECMA_SEED_REDRAW)) {
    glecma_failure_set(failure, GLECMA_ERR_INVALID, "A NULL agent, an agent no image was restored into, or a seed policy that is not one",
        NULL, NULL, 0, NULL);
    return GLECMA_ERR_INVALID;
  }
  // The realms' zones before the counters: it can fail and be retried, and changes nothing a second settle redoes.
  const GLECMA_Result zones = glecma_realm_settle_zones(agent, failure);
  if (zones != GLECMA_OK) {
    return zones;
  }
  const GLECMA_RestoredCounters c = agent->restored;
  // The state that cannot fail first, so that a refused rehash leaves an
  // agent a second settle can finish: the counters only rise past what the
  // image carried, and the epoch is the image's, under the seed it was taken
  // under, until the rehash moves both.
  uint64_t own_seed = agent->hash_seed;
  agent->symbol_serial = c.symbol_serial;
  agent->realm_ordinals_drawn = c.realm_ordinals_drawn;
  agent->unit_records_drawn = c.unit_records_drawn;
  agent->hash_seed = c.hash_seed;
  agent->hash_epoch = c.hash_epoch;
  agent->record_ready = record_complete(agent);
  agent->cleanup_due = true; // a target the image left out is one nothing reported
  glecma_realm_recount(agent);
  if (seed == GLECMA_SEED_REDRAW) {
    GLECMA_Result r = glecma_agent_rehash(agent, own_seed, failure);
    if (r != GLECMA_OK) {
      agent->hash_seed = own_seed; // the seed the retry rehashes under
      return r;
    }
  }
  agent->restored.valid = false;
  glecma_failure_set(failure, GLECMA_OK, NULL, NULL, NULL, 0, NULL);
  return GLECMA_OK;
}
