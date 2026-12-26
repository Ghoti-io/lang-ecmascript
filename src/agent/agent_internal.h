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
 * The agent's layout, shared by the files of src/agent. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_AGENT_AGENT_INTERNAL_H
#define GHOTI_IO_GLECMA_SRC_AGENT_AGENT_INTERNAL_H

#include <ghoti.io/chron/clock.h>
#include <ghoti.io/chron/zone.h>
#include <ghoti.io/lang-ecmascript/limits.h>
#include <ghoti.io/lang-ecmascript/macros.h>

#include <stdint.h> // defines __GLIBC__ where it is glibc

#include "agent/agent.h"
#include "object/object.h"

#include <ghoti.io/runtime-core/allocator.h>
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-heap/inline.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One open scope: its serial and its run of the handle stack. */
typedef struct {
  uint64_t serial;
  uint32_t base;  ///< Its first slot in the handle stack.
  uint32_t count; ///< How many handles it holds.
} GLECMA_Scope;

/**
 * @brief The engine options as bytes under the key: size-first, so a build
 *   that reads bytes another layout wrote refuses them. A zero member is
 *   unset and reads as its default.
 */
typedef struct {
  uint32_t size;
  uint32_t flags;      ///< GLECMA_OPTIONS_HASH_SEED_SET, GLECMA_OPTIONS_RUN_LIMITS_SET.
  uint64_t values[GLECMA_OPTION_COUNT];
  uint64_t hash_seed;  ///< The host's hash seed, when the flag says so.
  GLECMA_Limits run_limits; ///< The host's caps on text compiled at run time, resolved, when the flag says so.
} GLECMA_OptionsBytes;

/** @brief The flag of ::GLECMA_OptionsBytes that says the host supplied the
 *  hash seed (any value, zero included). */
#define GLECMA_OPTIONS_HASH_SEED_SET 0x1u
/** @brief The flag that says the host set the caps on text compiled at run time. */
#define GLECMA_OPTIONS_RUN_LIMITS_SET 0x2u

struct GLECMA_ObjectMethods;
struct GRCORE_HostType;
struct GLECMA_Native;

/** @brief A registered native entry: the id a heap image names it by. */
typedef struct {
  uint32_t id;
  const struct GLECMA_Native * entry;
} GLECMA_NativeRow;

/** @brief What the realm table's restore hook read of the agent's counters,
 *  written by the image's take and applied by the settle (see
 *  glecma_agent_settle_restored): the seed and epoch the image's indexes were
 *  taken under, the symbol serial and the realm ordinals drawn. */
typedef struct {
  bool valid;
  uint64_t hash_seed;
  uint32_t hash_epoch;
  uint64_t symbol_serial;
  uint64_t realm_ordinals_drawn;
  uint64_t unit_records_drawn;
} GLECMA_RestoredCounters;

/** @brief A registered object type: its identity, its method table and, for
 *  a host-defined type, its descriptor. */
typedef struct {
  GLECMA_ObjectTypeIdentity identity;
  const struct GLECMA_ObjectMethods * methods;
  const struct GRCORE_HostType * host;
} GLECMA_ObjectTypeEntry;

struct GLECMA_Agent {
  GRCORE_Context * context;
  GRHEAP_Heap * heap;
  const GRCORE_Allocator * allocator; ///< The context's counting allocator.

  /** The front-end caps of the text `eval` and a dynamic function compile: the defaults. A test lowers them. */
  GLECMA_Limits run_limits;
  bool run_limits_set; ///< The host set them (else the defaults).

  /** The stack formatter (object/error_stack.h) and its data; NULL for the default layout. */
  GLECMA_Result (*stack_formatter)(GLECMA_Agent * agent, void * user, GLECMA_Handle realm, GLECMA_Handle header,
      GLECMA_Handle trace, GLECMA_Handle * out_string, GLECMA_Failure * failure);
  void * stack_formatter_user;
  bool formatting_stack; ///< The formatter is running: a run is refused.
  /** The built-in function running as C, which has no stack frame; ::GLECMA_NO_HANDLE with none (the agent's zero). */
  GLECMA_Handle running_native;

  /** The agent root slots, reported first by the root source. */
  GLECMA_Value roots[GLECMA_ROOT_COUNT];

  /** The scope stack. */
  GLECMA_Scope * scopes;
  uint32_t depth;
  uint32_t scope_capacity;

  /** The handle stack: every open scope's handles, in order. Its slots are
   *  precise roots the collector may rewrite; it may move when it grows,
   *  which is why a handle is an index and never an address. */
  GLECMA_Value * slots;
  size_t slot_top;
  size_t slot_capacity;

  /** The serials this agent may hand out next: [next, limit), drawn in blocks
   *  from the process-wide sequence. */
  uint64_t serial_next;
  uint64_t serial_limit;

  /** The hash seed: draw 0 of the context's seed (runtime-core's seed
   *  sequence), read at attach, or the host's when it supplied one. Every
   *  hash of the agent's tables is under it. A rehash replaces it. */
  uint64_t hash_seed;
  /** Which seed a string's cached hash was taken under: it rises at every
   *  rehash, so a hash cached before one is taken again. */
  uint32_t hash_epoch;
  /** Whether the agent record exists with every well-known symbol in it. */
  bool record_ready;
  /** The next symbol serial: a symbol's identity for its hash, never reused
   *  in the agent. */
  uint64_t symbol_serial;

  /** The options, read at attach. */
  uint64_t options[GLECMA_OPTION_COUNT];

  /** The storage thresholds of the object model (measured defaults; a test
   *  sets them so that every sequence runs in both forms). */
  GLECMA_ShapeThresholds thresholds;
  GLECMA_ElementThresholds element_thresholds;
  /** The context's index-masking policy (runtime-core's `RC-20`), fixed for
   *  the context's life and read once at attach: every element helper that
   *  checks a bound masks the index under it. */
  bool index_masking;
  /** The internal hooks: the invalidation report, the watch hook and the
   *  private-element check. */
  GLECMA_InternalHooks hooks;
  /** Set by ::glecma_agent_set_slow_paths_only: the fast paths of the object
   *  model decline everything, so a test runs the same operations both ways. */
  bool slow_paths_only;
  /** The turn of the kept objects (clause 9.10): 1 at first, and one more each time they are cleared. */
  uint64_t kept_turn;
  /** What the scan for cleanup jobs goes by (glecma_registry_scan): the heap's count of cleared slots when it last looked, and whether it is
   *  to look whatever the count is. */
  uint64_t cleared_seen;
  bool cleanup_due;
  /** How many built-in calls a layer-1 fast path (the `fast` column of src/builtins/builtins.def) completed: what a test
   *  reads to prove the fast path engaged or, with ::glecma_agent_set_slow_paths_only, did not. */
  uint64_t builtin_fast_taken;
  /** The root locale's collation, opened by the agent's first localeCompare (interp/kernel_unicode.c), or NULL; the
   *  agent's to free. */
  struct GLECMA_Collation * collation;
  /** The object types registered past the ordinary one: ordinal i + 1 is
   *  `types[i]`, its name owned by the agent. */
  GLECMA_ObjectTypeEntry * types;
  uint32_t type_count;
  uint32_t type_capacity;
  /** The ordinals of the engine's own types, 0 until first registered: the
   *  native function and the error. */
  uint32_t native_function_type;
  uint32_t native_constructor_type; ///< A native function with [[Construct]]: the built-in constructors (src/builtins/).
  uint32_t array_type;              ///< An Array exotic object (clause 10.4.2).
  uint32_t proxy_type;              ///< Proxy exotic objects (object/proxy.h).
  uint32_t callable_proxy_type;
  uint32_t constructor_proxy_type;
  uint32_t string_object_type;      ///< A String exotic object (clause 10.4.3).
  uint32_t namespace_type;          ///< A module namespace exotic object (clause 10.4.6).
  struct {
    const struct GLECMA_BindingResolver * resolver;
    void * context;
  } binding_resolvers[8]; ///< What namespace objects read bindings through (object/namespace.h).
  uint32_t binding_resolver_count;
  uint32_t array_buffer_type;       ///< An ArrayBuffer object (object/buffer_object.h).
  uint32_t shared_buffer_type;      ///< A SharedArrayBuffer object (object/buffer_object.h).
  uint32_t typed_array_type;        ///< A TypedArray exotic object (clause 10.4.5; object/view_object.h).
  uint32_t data_view_type;          ///< A DataView object (object/view_object.h).
  uint32_t script_function_type;
  uint32_t arguments_type;
  uint32_t error_type;
  /** The registered native entries (see glecma_native_register). */
  GLECMA_NativeRow * natives;
  /** The interpreter's state (interp/interp.c); NULL until the first run is prepared. */
  struct GLECMA_Interp * interp;
  /** What a tool keeps in this context (interp/seam.h): patched streams, the dispatch mode, the side stack; NULL until used. */
  struct GLECMA_Seam * seam;
  uint32_t native_count;
  uint32_t native_capacity;
  /** The counters of the last image restored into this agent, until settled. */
  GLECMA_RestoredCounters restored;
  /** The database a settle finds the zones of restored realms in, and the clock it gives to those that had one
   *  (glecma_agent_set_zone_db, glecma_agent_set_restore_clock); both the host's. */
  GCHRON_ZoneDb * zone_db;
  const GCHRON_Clock * restore_clock;
  char unrestored_zone[GCHRON_ZONE_ID_MAX + 1u]; ///< The zone the last settle could not find, else empty.
  /** The allocation fault a test arms (glecma_agent_set_alloc_fault): the
   *  countdown to the allocation it refuses, 0 when none is armed. */
  struct {
    uint64_t countdown;
    int kind;
    uint64_t handles;     ///< How many handles and scopes from the one refused (glecma_agent_set_handle_fault); 0: none is.
    uint64_t handles_cap; ///< The options the armed fault stands in for.
    uint64_t scopes_cap;
    int handles_kind;
    bool hit_block; ///< The fault that fired refused a data block's bytes, which is an answer script can catch.
  } fault;
  /** The agent is in the queue of an Atomics.wait that a request interrupted, or blocked in one. False when no run is under
   *  way: the end of a run takes its place in the queue back. */
  bool waiting;
  /** The asynchronous waits (interp/async_waits.h). */
  struct {
    struct GLECMA_AsyncWait * rows;
    size_t count;
    size_t capacity;
    size_t live;           ///< Rows that are not free.
    size_t own;            ///< Rows a notify under way has set aside.
    size_t own_at;         ///< Where the first of them may be.
    int64_t next_deadline; ///< Not after the earliest one's; means nothing with no row live.
    bool due;              ///< A notify has ended one, or a notify of the agent's own was not finished.
    GRCORE_RequestKind kind; ///< What runtime-core posts when a notify ends one.
  } async;
  /** A poll has met a request since the pump began, inside a job or not: the host may have mail, and the pump does not wait. */
  bool polled;
  /** The clock a test put in place of the machine's (glecma_agent_set_clock). */
  struct {
    int64_t (*read)(void * user);
    void * user;
  } clock;
  /** What an access to a buffer with no room for it addresses (buffer/element.h). */
  uint64_t buffer_pad;
  /** External memory and the collector (buffer/block.h). */
  struct {
    uint64_t collections;    ///< The heap's count when `since_gc` last started again.
    uint64_t since_gc;       ///< External bytes taken since.
    uint64_t survived;       ///< External bytes in use then.
    uint64_t pressed;        ///< Collections external memory brought on.
    uint64_t blocks_refused; ///< Data blocks whose bytes were refused.
  } external;
  /** The blocks of the shared regions this agent's buffers have met, one for a region (buffer/block.h). */
  struct {
    struct GLECMA_DataBlock ** blocks; ///< Each with one reference of the table's.
    size_t count;
    size_t capacity;
    uint64_t swept; ///< The heap's count of collections when it was last swept.
  } shared;
  /** What the object model has made: for the measurements and the tests. */
  uint64_t shapes_made;
  uint64_t dictionaries_made;

  /** The realm ordinals drawn: a 64-bit counter that only rises, so that an
   *  ordinal is never reused in the agent; the next realm's is one more. */
  /** The unit records numbered (unit/records.h): a number is never reused. */
  uint64_t unit_records_drawn;
  uint64_t realm_ordinals_drawn;
  /** The lifetime hint of ::glecma_alloc: the default, except while a realm
   *  is being created, when what it makes lives as long as the agent. */
  GRHEAP_Lifetime alloc_lifetime;

  /** What the last enumeration of the root source reported. */
  uint64_t reported_agent_slots;
  uint64_t reported_handle_slots;
};

/**
 * The agent whose run this thread is inside, or NULL. The run entries (::glecma_agent_entry, ::glecma_agent_pump) set it,
 * once they have seen that the calling thread owns the context, and put the previous value back as they return. A
 * context cannot be released or acquired while it runs, so for this agent the question "does this thread own it" is
 * answered for the length of the run: an operation inside it compares two words where it would call into runtime-core.
 * Outside a run, on another thread, or for another agent, every operation asks the context as before.
 */
/* The initial-exec model reads the pointer at a fixed offset from the thread pointer. glibc keeps room for it in a
 * library loaded by dlopen; other C libraries may refuse to load such a library, so they take the default model. */
#if defined(__GLIBC__)
#define GLECMA_THREAD_LOCAL __thread __attribute__((tls_model("initial-exec")))
#else
#define GLECMA_THREAD_LOCAL __thread
#endif
extern GLECMA_THREAD_LOCAL const GLECMA_Agent * glecma_running_agent;

/** @brief Whether this thread is inside a run of `agent`. @param agent An agent, not NULL. */
static inline bool glecma_on_run_thread(const GLECMA_Agent * agent) {
  return glecma_running_agent == agent;
}

/** @brief Whether the calling thread may use `agent`: false for NULL. */
static inline bool glecma_owner_ok(const GLECMA_Agent * agent) {
  return agent != NULL && (glecma_on_run_thread(agent) || grcore_context_is_owner(agent->context));
}

/**
 * The heap type of a cell, or NULL for NULL. Inside the agent's run, with no instrument of the heap on, the header is
 * read: the engine holds a cell pointer only for a live object, taken from a value of the object, string, symbol or
 * BigInt tag. Anywhere else, and under any instrument, grheap_type_of searches the heap for it, so that a stale
 * reference is refused under torture and another thread is refused as before.
 */
static inline const GRHEAP_Type * glecma_type_of(const GLECMA_Agent * agent, const void * cell) {
  if (cell != NULL && glecma_on_run_thread(agent) && !grheap_instrumented(agent->heap)) {
    return grheap_live_type(cell);
  }
  return grheap_type_of(agent->heap, cell);
}

/** @brief Takes back the handle just made at the top of the top scope, so
 *  that a refusal after it leaves the scope as it was. */
GLECMA_INTERNAL_API void glecma_handle_drop_last(GLECMA_Agent * agent);

/** @brief Counts one allocation of the engine against the armed fault: the kind when this is the one it refuses, else
 *  ::GLECMA_FAULT_NONE. For an allocation that does not go through ::glecma_alloc. */
GLECMA_INTERNAL_API GLECMA_FaultKind glecma_alloc_fault_take(GLECMA_Agent * agent);

/** @brief The refusal a fault stands for, of an allocation through the context's allocator. */
GLECMA_INTERNAL_API GLECMA_Result glecma_alloc_fault_refuse(GLECMA_Agent * agent, GLECMA_FaultKind kind,
    GLECMA_Failure * failure);

/** @brief Frees the object type table (the key's destructor). */
GLECMA_INTERNAL_API void glecma_agent_types_release(GLECMA_Agent * agent);

/** @brief Frees what the handle machinery holds (the key's destructor). */
GLECMA_INTERNAL_API void glecma_agent_handles_release(GLECMA_Agent * agent);

/** @brief Reads the options under the key into `out`; false when the bytes are
 *  not this build's. Absent bytes read as every default. */
GLECMA_INTERNAL_API bool glecma_options_read(const GRCORE_Options * options,
    uint64_t out[GLECMA_OPTION_COUNT]);

/** @brief Reads the host's hash seed under the key: true with the seed when
 *  the host supplied one; false when it did not or the bytes are not this
 *  build's. */
GLECMA_INTERNAL_API bool glecma_options_read_hash_seed(const GRCORE_Options * options, uint64_t * out_seed);

/** @brief The result of an allocation through the context's allocator that
 *  returned NULL: the budget's refusal (the context's refusal count rose
 *  since `refusals_before`) is ::GLECMA_ERR_LIMIT naming `memory`, anything
 *  else ::GLECMA_ERR_OOM. Writes the record. */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_alloc_failed(GRCORE_Context * context,
    uint64_t refusals_before, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_AGENT_AGENT_INTERNAL_H */
