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
 * The agent: this engine's per-context state, registered on a runtime-core
 * context under the engine's one static key, and attached to the heap the
 * context's configurer made. Never installed; the host API, when it is
 * built, publishes the host's calls on it.
 *
 * In this form the agent holds the one root source, the agent root slots
 * it reports with the handle-scope stack, the scope stack and its handles, and
 * the engine options read at attach. The agent record proper (atoms,
 * symbols, realms) is built on it.
 *
 * Threads: an agent belongs to its context's owning thread, as the heap does.
 */

#ifndef GHOTI_IO_GLECMA_SRC_AGENT_AGENT_H
#define GHOTI_IO_GLECMA_SRC_AGENT_AGENT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <ghoti.io/lang-ecmascript/core.h>
#include <ghoti.io/chron/clock.h>
#include <ghoti.io/chron/zone.h>
#include <ghoti.io/lang-ecmascript/limits.h>
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/key.h>
#include <ghoti.io/runtime-core/b/options.h>
#include <ghoti.io/runtime-heap/heap.h>

#include "value/value.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief An agent. Opaque outside src/agent. */
typedef struct GLECMA_Agent GLECMA_Agent;

/* ---- The key ------------------------------------------------------------ */

/**
 * @brief The family part of the key's name: every build of this engine names
 *   its key with this, then the build's symbol namespace token. Attach refuses
 *   a context whose registrations include a key of the family, of this build
 *   or another.
 */
#define GLECMA_AGENT_KEY_FAMILY "lang-ecmascript agent "

/** @brief The engine's one static key (cardinality one, no poll phase). */
GLECMA_INTERNAL_API const GRCORE_Key * glecma_agent_key(void);

/* ---- The agent root slots ------------------------------------------------ */

/**
 * @brief The agent root slots, the fixed list the root source reports
 *   with the handle-scope stack. Each is a precise 64-bit slot the collector
 *   may rewrite, empty (undefined) until a caller fills it (the engine fills
 *   two; the host's run fills the rest). Every table
 *   that grows is a heap object reached from one of them; nothing adds a slot.
 */
typedef enum {
  GLECMA_ROOT_REALM_TABLE = 0,       ///< Filled when realms exist.
  GLECMA_ROOT_WELL_KNOWN_SYMBOLS,    ///< Filled when symbols exist (also holds the
                                     ///< registered-symbol table, the atom
                                     ///< table and the per-type root shapes).
  GLECMA_ROOT_JOB_QUEUE,             ///< Filled when jobs exist.
  GLECMA_ROOT_PENDING_EXCEPTION,     ///< Filled when a thrown value exists.
  GLECMA_ROOT_RUN_RESULT,            ///< Filled when runs exist.
  GLECMA_ROOT_PERSISTENT_TABLE,      ///< Filled when persistent handles exist.
  GLECMA_ROOT_ENTRY_REALM,           ///< The realm current when the outermost run was prepared.
  GLECMA_ROOT_KEPT_ALIVE,            ///< [[KeptAlive]] (clause 9.10): filled when weak references exist, emptied by the
                                     ///< drain (interp/jobs.h).
  GLECMA_ROOT_SCRIPT_EXCEPTION,      ///< The uncaught exception of a run's script while the run drains the jobs.
  GLECMA_ROOT_JOINING,               ///< The objects Array.prototype.join is in the middle of, innermost first
                                     ///< (array_join_enter): undefined outside every join.
  GLECMA_ROOT_ASYNC_WAITS,           ///< The jobs and the promises of the asynchronous waits (interp/async_waits.h).
  GLECMA_ROOT_COUNT
} GLECMA_RootSlot;

/** @brief The stable name of a root slot, for a report; "" for none. */
GLECMA_INTERNAL_API const char * glecma_root_slot_name(GLECMA_RootSlot slot);

/** @brief Reads a root slot. */
GLECMA_INTERNAL_API GLECMA_Value glecma_agent_root(const GLECMA_Agent * agent,
    GLECMA_RootSlot slot);

/** @brief Writes a root slot through the heap's store entry (holder NULL: the
 *  slot is not in a heap object). */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_set_root(GLECMA_Agent * agent,
    GLECMA_RootSlot slot, GLECMA_Value value);

/* ---- Attach ------------------------------------------------------------- */

/**
 * @brief The reasons an attach is refused, a fixed list. The failure record's
 *   `reason` is the name of one (::glecma_attach_reason_name).
 */
typedef enum {
  GLECMA_ATTACH_OK = 0,
  /** A NULL context or output. ::GLECMA_ERR_INVALID. */
  GLECMA_ATTACH_ARGUMENT,
  /** The caller does not own the context, or it is running or tearing down.
   *  ::GLECMA_ERR_INVALID. */
  GLECMA_ATTACH_CONTEXT_STATE,
  /** The context has no heap. ::GLECMA_ERR_INVALID. */
  GLECMA_ATTACH_NO_HEAP,
  /** The context already has an agent of this build. ::GLECMA_ERR_INVALID. */
  GLECMA_ATTACH_ALREADY_ATTACHED,
  /** The context already has an agent of another build of this engine (a key
   *  of the family with another namespace token). ::GLECMA_ERR_INVALID. */
  GLECMA_ATTACH_ANOTHER_BUILD,
  /** The heap's mode is not one the engine runs in (the engine runs in the
   *  collected mode only). ::GLECMA_ERR_UNSUPPORTED. */
  GLECMA_ATTACH_HEAP_MODE,
  /** The heap's address range is wider than the value word encodes
   *  (::GLECMA_VALUE_ADDRESS_BITS). ::GLECMA_ERR_UNSUPPORTED. */
  GLECMA_ATTACH_ADDRESS_RANGE,
  /** A `free` dependency (runtime-core's engine-facing interface, runtime-heap,
   *  the collector formats they share) is another version than the one built
   *  against; the failure record's message names the library. The engine's
   *  registration with a context makes the same check (engine/engine.h).
   *  ::GLECMA_ERR_UNSUPPORTED. */
  GLECMA_ATTACH_DEPENDENCY_VERSION,
  /** The engine options stored under the key are not this build's.
   *  ::GLECMA_ERR_INVALID. */
  GLECMA_ATTACH_OPTIONS,
  GLECMA_ATTACH_REASON_COUNT
} GLECMA_AttachReason;

/** @brief The stable name of a reason ("no_heap", ...); NULL for OK or a
 *  value outside the list. */
GLECMA_INTERNAL_API const char * glecma_attach_reason_name(GLECMA_AttachReason reason);

/**
 * @brief Attaches the engine to a context and its heap.
 *
 * The context stands for the host: whoever configured it made its heap, and
 * the engine never creates or destroys one. Attach registers the agent under
 * the engine's key, its one root source, and reads the engine options stored
 * under the key in the context's options. A refusal is not repaired and
 * changes nothing; the failure record names the reason.
 *
 * @param context The context. The caller must own it.
 * @param failure Written on every return when not NULL.
 * @param out_agent Receives the agent, owned by the context. Written only on
 *   success.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID or ::GLECMA_ERR_UNSUPPORTED for a
 *   refusal (the record's `reason` says which); ::GLECMA_ERR_LIMIT with the
 *   limit name `memory` when the context's budget refused the agent's
 *   memory; ::GLECMA_ERR_OOM when the allocator returned NULL.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_attach(GRCORE_Context * context,
    GLECMA_Failure * failure, GLECMA_Agent ** out_agent);

/**
 * @brief Attaches an agent to a context whose heap a heap image is about to be
 *   restored into (runtime-heap's `grheap_image_instantiate`), which refuses
 *   a heap that holds an object. It is ::glecma_agent_attach without the one
 *   heap allocation attach makes: the root slots stay undefined, the
 *   restore writes them, and ::glecma_agent_settle_restored then makes the
 *   agent's own state agree with what was restored. Nothing but the restore
 *   and the settle may be done with it before.
 *
 *   The destination registers its object types, the host types and the natives
 *   its objects use before the restore, in the order the source did (see
 *   "Images" in documentation/design.md); an image whose types the
 *   destination does not have in that order is refused by the restore.
 *
 * @return As ::glecma_agent_attach.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_attach_for_restore(GRCORE_Context * context,
    GLECMA_Failure * failure, GLECMA_Agent ** out_agent);

/** @brief What a restore does with the hash seed. */
typedef enum {
  GLECMA_SEED_KEEP = 0, ///< The agent takes the seed the image's indexes were taken under.
  GLECMA_SEED_REDRAW,   ///< The agent keeps the seed it drew at attach and rehashes every index under it.
} GLECMA_RestoreSeed;

/**
 * @brief Makes the agent's own state agree with a heap image just restored
 *   into it: the symbol serial and realm ordinals drawn go on from the image's
 *   (neither is ever reused), the hash epoch goes on from it (an index of the
 *   image carries the epoch it was taken under), the agent record is found
 *   ready when it holds every well-known symbol, and the seed is the image's
 *   (::GLECMA_SEED_KEEP) or the agent's own, under which every index is built
 *   again (::GLECMA_SEED_REDRAW, by ::glecma_agent_rehash, which raises the
 *   epoch past every epoch the image carried).
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a NULL agent or an agent no
 *   image was restored into; ::GLECMA_ERR_LIMIT naming `memory` or
 *   ::GLECMA_ERR_OOM from the rehash, with the agent as it was (the settle may
 *   be repeated).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_settle_restored(GLECMA_Agent * agent, GLECMA_RestoreSeed seed,
    GLECMA_Failure * failure);

/** @brief The zone database a settle finds the time zones of restored realms in (realm/realm.h). The host owns it and
 *  keeps it for as long as the agent's realms live. */
GLECMA_INTERNAL_API void glecma_agent_set_zone_db(GLECMA_Agent * agent, GCHRON_ZoneDb * db);

/** @brief The clock a settle gives to each restored realm that had one. An image holds no form of a clock; a realm whose
 *  host gives none here does not know the time. */
GLECMA_INTERNAL_API void glecma_agent_set_restore_clock(GLECMA_Agent * agent, const GCHRON_Clock * clock);

/** @brief The name of the time zone the last settle could not find; empty when it found every one. */
GLECMA_INTERNAL_API const char * glecma_agent_unrestored_zone(const GLECMA_Agent * agent);

/** @brief The heap types of the engine, every one an object of this engine's
 *  heap can have: their number, and the type at an index (NULL past the end).
 *  The type gate and the image's type resolver read this one list. */
GLECMA_INTERNAL_API size_t glecma_heap_type_count(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_heap_type_at(size_t index);

/** @brief The engine's heap type of a name (the name an image records); NULL
 *  when the engine has none of that name. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_heap_type_by_name(const char * name);

/** @brief What an armed allocation fault does to the allocation it reaches. */
typedef enum {
  GLECMA_FAULT_NONE = 0,
  /** The heap's allocation answers out of memory, as when the allocator returns NULL. */
  GLECMA_FAULT_OOM,
  /** The context's memory budget refuses one probe allocation, larger than
   *  the whole of it (the context's refusal count rises), and the heap's
   *  allocation answers a limit naming `memory`: in a run, a pause, after
   *  which the step runs again. A run that has no budget ends as an internal
   *  error instead, for it has nothing to refuse by. */
  GLECMA_FAULT_BUDGET,
} GLECMA_FaultKind;

/**
 * @brief A test instrument: the `nth` (1-based) allocation from now is
 *   refused as `kind` says, once; every other allocation is as it was. It
 *   counts the heap allocations through the engine's one allocation entry,
 *   the growths of the handle stack and of the scope stack, and a data
 *   block's header (which no budget can refuse) and bytes.
 *   `GLECMA_FAULT_NONE` or an
 *   `nth` of zero disarms it. It costs one load and a compare in an
 *   allocation, and is how a sweep fails each allocation of an operation in
 *   turn without the allocator's help (the heap draws its blocks from pages,
 *   so most of its allocations never reach the allocator).
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for a NULL agent or an unknown kind.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_set_alloc_fault(GLECMA_Agent * agent, GLECMA_FaultKind kind,
    uint64_t nth);

/**
 * @brief A test instrument: the `nth` (1-based) handle or scope from now is
 *   refused as `kind` says, once, as if the handle stack or the scope stack
 *   had to grow for it. Any handle may be the one that does, so an operation
 *   must be right whichever it is; the growths alone are too few to show it.
 *   `GLECMA_FAULT_NONE` or an `nth` of zero disarms it. It costs an unarmed
 *   agent nothing. Owner thread only; the agent's caps on handles and scopes
 *   must not be read or set while it is armed.
 */
GLECMA_INTERNAL_API void glecma_agent_set_handle_fault(GLECMA_Agent * agent, GLECMA_FaultKind kind, uint64_t nth);

/** @brief Whether the last fault armed fired on a data block's bytes: then the
 *  operation ends in a RangeError and not in a refusal. */
GLECMA_INTERNAL_API bool glecma_agent_alloc_fault_hit_block(const GLECMA_Agent * agent);

/** @brief Nanoseconds on the agent's monotonic clock: what every deadline of the engine is measured by. */
GLECMA_INTERNAL_API int64_t glecma_agent_now(const GLECMA_Agent * agent);

/** @brief A test instrument: `read` answers ::glecma_agent_now from now on; NULL is the machine's clock again. */
GLECMA_INTERNAL_API void glecma_agent_set_clock(GLECMA_Agent * agent, int64_t (*read)(void * user), void * user);

/** @brief The agent attached to a context; NULL when none (owner only). */
GLECMA_INTERNAL_API GLECMA_Agent * glecma_agent_of(const GRCORE_Context * context);

GLECMA_INTERNAL_API GRCORE_Context * glecma_agent_context(const GLECMA_Agent * agent);
GLECMA_INTERNAL_API GRHEAP_Heap * glecma_agent_heap(const GLECMA_Agent * agent);

/** @brief How many precise slots the root source reported at its last
 *  enumeration that were agent root slots (always ::GLECMA_ROOT_COUNT), and
 *  how many were handle slots. For the test that the set is bounded. */
GLECMA_INTERNAL_API void glecma_agent_root_counts(const GLECMA_Agent * agent,
    uint64_t * out_agent_slots, uint64_t * out_handle_slots);

/* ---- The engine options -------------------------------------------------- */

/**
 * @brief The engine options, one row per option: its name (also the limit
 *   name a refusal reports), its default, and the largest value a setter
 *   accepts. Read once, at attach; changing them afterwards changes nothing
 *   in an agent already attached.
 */
typedef enum {
#define GLECMA_OPTION(id, name, def, max) GLECMA_OPTION_##id,
#include "agent/options.def"
#undef GLECMA_OPTION
  GLECMA_OPTION_COUNT
} GLECMA_Option;

/** @brief An option's name; NULL for a value outside the list. */
GLECMA_INTERNAL_API const char * glecma_option_name(GLECMA_Option option);
/** @brief An option's documented default. */
GLECMA_INTERNAL_API uint64_t glecma_option_default(GLECMA_Option option);
/** @brief The largest value an option's setter accepts. */
GLECMA_INTERNAL_API uint64_t glecma_option_max(GLECMA_Option option);

/**
 * @brief Sets an engine option on a context's options, before the context is
 *   made: stored under the engine's key with `grcore_options_set_keyed`.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for NULL options, an unknown
 *   option, zero, a value above the option's maximum, or bytes under the key
 *   that are not this build's (nothing changes); ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_options_set(GRCORE_Options * options,
    GLECMA_Option option, uint64_t value);

/** @brief The caps on run-time text as the options hold them; false, and `out` untouched, when the host set none. */
GLECMA_INTERNAL_API bool glecma_options_read_run_limits(const GRCORE_Options * options, GLECMA_Limits * out);

/** @brief An engine option as the options hold it: the default when unset. */
GLECMA_INTERNAL_API uint64_t glecma_options_get(const GRCORE_Options * options,
    GLECMA_Option option);

/**
 * @brief Supplies the agent's hash seed in place of draw 0 of the context's
 *   seed: the host's override, for a run that must be reproduced. Any value,
 *   zero included. Stored under the engine's key like the options, before
 *   the context is made, and read at attach.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for NULL options or bytes under
 *   the key that are not this build's (nothing changes); ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_options_set_hash_seed(GRCORE_Options * options, uint64_t seed);

/** @brief Whether the options carry the host's hash seed, and which. */
GLECMA_INTERNAL_API bool glecma_options_get_hash_seed(const GRCORE_Options * options, uint64_t * out_seed);

/** @brief The agent's hash seed: the host's when it supplied one, otherwise
 *  draw 0 of the context's seed; a rehash replaces it. */
GLECMA_INTERNAL_API uint64_t glecma_agent_hash_seed(const GLECMA_Agent * agent);

/** @brief The value an attached agent read for an option. */
GLECMA_INTERNAL_API uint64_t glecma_agent_option(const GLECMA_Agent * agent,
    GLECMA_Option option);

/* ---- Handle scopes ------------------------------------------------------- */

/**
 * @brief A handle: one 64-bit scalar holding a scope serial (bits 16 to 63)
 *   and an index in that scope (bits 0 to 15), passed and returned by value.
 *   Zero is no handle. The host API publishes this form as its handle.
 */
typedef uint64_t GLECMA_Handle;

/** @brief No handle. */
#define GLECMA_NO_HANDLE ((GLECMA_Handle)0)

/** @brief Bits of a handle that hold the index. */
#define GLECMA_HANDLE_INDEX_BITS 16u

/** @brief The largest serial a scope can have; the next scope open past it is
 *  refused with ::GLECMA_ERR_LIMIT naming `handle_serials`. */
#define GLECMA_HANDLE_SERIAL_MAX ((UINT64_C(1) << (64u - GLECMA_HANDLE_INDEX_BITS)) - 1u)

/**
 * @brief Opens a scope on top of the agent's scope stack.
 *
 * Serials are drawn from one process-wide sequence and never reused, so a
 * handle of a closed scope, or of another agent, never names an open one.
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `handle_scope_depth` when the
 *   stack is at the cap, `handle_serials` when the sequence is spent, or
 *   `memory` for the budget; ::GLECMA_ERR_OOM; ::GLECMA_ERR_INVALID for a
 *   NULL agent or a thread that does not own it. A refusal changes nothing.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_scope_open(GLECMA_Agent * agent,
    GLECMA_Failure * failure);

/** @brief Closes the top scope; every handle of it is refused afterwards.
 *  ::GLECMA_ERR_INVALID when no scope is open. */
GLECMA_INTERNAL_API GLECMA_Result glecma_scope_close(GLECMA_Agent * agent);

/**
 * @brief Closes the top scope and returns one of its values to the parent: an
 *   escaped handle.
 *
 * @param handle A handle of the top scope.
 * @param out_handle Receives the parent's handle. Written only on success.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID for no parent, or a handle that is
 *   not of the top scope (nothing is closed); ::GLECMA_ERR_LIMIT naming
 *   `handles` when the parent is full (nothing is closed).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_scope_close_escape(GLECMA_Agent * agent,
    GLECMA_Handle handle, GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief How many scopes are open. */
GLECMA_INTERNAL_API uint32_t glecma_scope_depth(const GLECMA_Agent * agent);

/**
 * @brief Makes a handle holding `value` in the top scope.
 * @return ::GLECMA_OK; ::GLECMA_ERR_INVALID with no scope open;
 *   ::GLECMA_ERR_LIMIT naming `handles` when the scope is at the cap, or
 *   `memory` for the budget; ::GLECMA_ERR_OOM. A refusal changes nothing.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_handle_new(GLECMA_Agent * agent,
    GLECMA_Value value, GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/**
 * @brief Reads the value a handle holds.
 *
 * The serial is checked on every use, in every build: a handle whose scope has
 * closed, of another agent, or zero is refused and never read.
 *
 * @return ::GLECMA_OK, or ::GLECMA_ERR_INVALID (`*out_value` unwritten).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_handle_get(const GLECMA_Agent * agent,
    GLECMA_Handle handle, GLECMA_Value * out_value);

/** @brief Points a handle at another value, checked as ::glecma_handle_get. */
GLECMA_INTERNAL_API GLECMA_Result glecma_handle_set(GLECMA_Agent * agent,
    GLECMA_Handle handle, GLECMA_Value value);

/* ---- Allocation outcomes ------------------------------------------------ */

/**
 * @brief Turns a heap result into this engine's, writing the record: the
 *   budget's refusal is ::GLECMA_ERR_LIMIT with the limit name `memory`, the
 *   allocator's NULL is ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_heap_result(GLECMA_Agent * agent,
    GRHEAP_Result result, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_AGENT_AGENT_H */
