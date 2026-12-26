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
 * Realms (clause 9.3) and the intrinsics table. Never installed.
 *
 * **The realm** is a heap object. It owns its global object, its global
 * environment, its intrinsics (a slot array with one slot per row of
 * `intrinsics.def`), its unit-record table (a heap object the module story
 * fills) and the validity cell of the no-indexed-property fact, bound to its
 * `%Object.prototype%` here and, when the array story populates the slot, to
 * its `%Array.prototype%` too. It also carries an ordinal, drawn from a 64-bit
 * agent counter that only rises and is never reused (a realm dropped and
 * another made never share one), and a copy of the feature set it was made
 * with.
 *
 * **Two kinds.** A *host-held* realm is rooted through the realm table until
 * the host drops it; once dropped it is collectable. A *collectable* realm
 * is held only weakly by the agent: it lives while something reachable
 * names it (an object that reaches its realm, a handle) and is collected
 * with its intrinsics and its unit-record table otherwise. The realm table is
 * the heap object in the agent's `realm_table` root slot, so the agent
 * reports the same root slots whether it holds one realm or a thousand: it
 * has a strong list of the host-held realms and a weak array of the others.
 *
 * **The `realms` option** caps the realms live now, host-held and collectable
 * together; the ordinals drawn are not what it counts. Creating one past
 * the cap is ::GLECMA_ERR_LIMIT naming `realms`, with nothing changed.
 *
 * **The intrinsics.** The list is `tools/ecma262/intrinsics.tsv`, taken from
 * the 17th edition's two tables, and `intrinsics.def` is generated from it
 * (`make gen-intrinsics`); `make check-intrinsics` gates the list, the
 * enum and the specification against one another. A row names a feature of
 * `features.def` when the slot is installed only for a realm whose feature
 * set has it. A row is populated by realm creation when the list gives no story
 * for it, and is otherwise pending: its slot holds undefined until the story
 * the ledger names fills it, and the ledger only shrinks. A realm's intrinsics are
 * allocated with the heap's lifetime hint for what lives as long as the agent.
 */

#ifndef GHOTI_IO_GLECMA_SRC_REALM_REALM_H
#define GHOTI_IO_GLECMA_SRC_REALM_REALM_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/function.h"
#include "object/methods.h"
#include "date/date.h"

#include <ghoti.io/lang-ecmascript/options.h>
#include <ghoti.io/chron/clock.h>
#include <ghoti.io/chron/zone.h>
#include <ghoti.io/runtime-heap/type.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The intrinsics, in the list's order. */
typedef enum {
#define GLECMA_INTRINSIC(id, name, feature, filled_by) GLECMA_INTRINSIC_##id,
#include "realm/intrinsics.def"
#undef GLECMA_INTRINSIC
  GLECMA_INTRINSIC_COUNT
} GLECMA_Intrinsic;

/** @brief An intrinsic's name ("%Object.prototype%"); NULL outside the list. */
GLECMA_INTERNAL_API const char * glecma_intrinsic_name(GLECMA_Intrinsic which);
/** @brief The feature a row is conditioned on, or NULL for none. */
GLECMA_INTERNAL_API const char * glecma_intrinsic_feature(GLECMA_Intrinsic which);
/** @brief The story that fills a row ("M4 s2"), or NULL for a row realm
 *  creation populates. */
GLECMA_INTERNAL_API const char * glecma_intrinsic_filled_by(GLECMA_Intrinsic which);

/** @brief The extensions: behavior beyond the edition, each with a realm option that turns it off
 *  (src/realm/extensions.def). A realm has every extension on unless its creation options say otherwise. */
typedef enum {
#define GLECMA_EXTENSION(id, name, filled_by) GLECMA_EXTENSION_##id,
#include "realm/extensions.def"
#undef GLECMA_EXTENSION
  GLECMA_EXTENSION_COUNT
} GLECMA_Extension;

/** @brief An extension's name ("stack"); NULL outside the list. */
GLECMA_INTERNAL_API const char * glecma_extension_name(GLECMA_Extension which);

/**
 * @brief The options a realm is created with besides its feature set. Zero-initialise, set `size`, then the fields.
 *
 * A `size` from that of the first version (through `extensions_off`) up is taken: a field the record does not reach is
 * read as zero or NULL, and a record longer than this one is taken only when every byte past it is zero.
 */
typedef struct {
  uint32_t size;           /**< sizeof(GLECMA_RealmOptions). */
  uint32_t extensions_off; /**< Bit i set: extension i is off in the realm. Bits past the list are refused. */
  /** The zone local time means; NULL is UTC. **Borrowed:** the database that owns it outlives the realm. */
  const GCHRON_Zone * zone;
  /** Where the current time comes from; NULL means the realm does not know it (`Date.now()` is NaN). Borrowed, and
   *  called while the engine runs, so it may not call the engine. */
  const GCHRON_Clock * clock;
} GLECMA_RealmOptions;

#define GLECMA_REALM_OPTIONS_INIT {sizeof(GLECMA_RealmOptions), 0u, NULL, NULL}

/**
 * @brief The current time of a realm, in milliseconds since the epoch: its clock's instant rounded down. NaN when the
 *   realm has no clock, when the clock fails, when the instant is outside the range of time values, or for a handle that
 *   is no realm. The only place the engine reads a wall clock.
 */
GLECMA_INTERNAL_API double glecma_realm_now(GLECMA_Agent * agent, GLECMA_Handle realm);

/** @brief The zone the realm's local time is read in; NULL for UTC, for a restored realm not yet settled, and for a
 *  handle that is no realm. */
GLECMA_INTERNAL_API const GCHRON_Zone * glecma_realm_zone(const GLECMA_Agent * agent, GLECMA_Handle realm);

/** @brief The local time of a realm: its zone and the cache of that zone. UTC for a handle that is no realm. The cache is
 *  in the realm, so the answer is good until the next point at which the heap may move or collect the realm. */
GLECMA_INTERNAL_API GLECMA_LocalZone glecma_realm_local_zone(const GLECMA_Agent * agent, GLECMA_Handle realm);

/** @brief ::glecma_realm_local_zone of the current realm. */
GLECMA_INTERNAL_API GLECMA_LocalZone glecma_realm_current_local_zone(const GLECMA_Agent * agent);

/** @brief Turns the zone identifier each realm of a restored image holds into a zone of the agent's database
 *  (::glecma_agent_set_zone_db), and gives back the clock (::glecma_agent_set_restore_clock) to each realm that had one.
 *  ::GLECMA_ERR_INVALID with no database for a realm with a zone, ::GLECMA_ERR_UNSUPPORTED for a name the database does
 *  not have (::glecma_agent_unrestored_zone says which); it may be called again. The settle calls it. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_settle_zones(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief How a realm is held. */
typedef enum {
  GLECMA_REALM_HOST_HELD = 0, ///< Rooted through the realm table until dropped.
  GLECMA_REALM_COLLECTABLE = 1 ///< Held weakly; collected with what it owns.
} GLECMA_RealmKind;

/** @brief The realm and unit-record table heap types, and the realm table's. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_realm_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_realm_table_type(void);

/** @brief Makes the empty realm table and puts it in the `realm_table` root
 *  slot (attach calls it, once the root source is in). */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_table_init(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief Recounts the live collectable realms from the table's weak slots;
 *  settling a restored agent does it, since a slot an image wrote cleared was
 *  never reported to the table. */
GLECMA_INTERNAL_API void glecma_realm_recount(GLECMA_Agent * agent);

/** @brief Registers the natives the realms make (each realm's %Function.prototype%)
 *  under the engine's own ids; the agent's attach does it, before and apart from
 *  the table. Idempotent. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_natives_register(GLECMA_Agent * agent, GLECMA_Failure * failure);

/**
 * @brief Creates a realm of `kind` with `features` (NULL for none), with the
 *   intrinsics the list says realm creation populates, its global object
 *   and its global environment. A handle in the top scope.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `realms` at the cap,
 *   `realm_ordinals` when the counter is spent, `handles` or `memory`;
 *   ::GLECMA_ERR_OOM; ::GLECMA_ERR_INVALID for a NULL output or no open scope.
 *   A refusal changes nothing: no ordinal is drawn and no realm counted.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_create(GLECMA_Agent * agent, GLECMA_RealmKind kind,
    const GLECMA_FeatureSet * features, GLECMA_Handle * out_realm, GLECMA_Failure * failure);

/** @brief As ::glecma_realm_create, with the realm's options (NULL: every extension on). ::GLECMA_ERR_INVALID for an
 *  options record of the wrong size or one that names an extension the build lacks. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_create_with(GLECMA_Agent * agent, GLECMA_RealmKind kind,
    const GLECMA_FeatureSet * features, const GLECMA_RealmOptions * options, GLECMA_Handle * out_realm,
    GLECMA_Failure * failure);

/** @brief Whether the extension is on in the realm. False for a handle that is no realm. */
GLECMA_INTERNAL_API bool glecma_realm_extension_enabled(const GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Extension which);

/**
 * @brief The host drops a host-held realm: it leaves the table's strong
 *   list, and is then collectable like any other (collected when nothing
 *   reachable names it). ::GLECMA_ERR_INVALID for a realm that is not
 *   host-held, or not a realm; the realm is unchanged.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_drop(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure);

/** @brief Whether a word is a realm of this agent. */
GLECMA_INTERNAL_API bool glecma_value_is_realm(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief The realm's feature set, which code compiled at run time in it is read and compiled under. An empty set for
 *  what is no realm. */
GLECMA_INTERNAL_API void glecma_realm_features(const GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_FeatureSet * out);

/** @brief A realm's ordinal, kind (how it is held now) and feature set. Zero,
 *  host-held and NULL for a handle that is not a realm. */
GLECMA_INTERNAL_API uint64_t glecma_realm_ordinal(const GLECMA_Agent * agent, GLECMA_Handle realm);
GLECMA_INTERNAL_API GLECMA_RealmKind glecma_realm_kind(const GLECMA_Agent * agent, GLECMA_Handle realm);
GLECMA_INTERNAL_API bool glecma_realm_has_feature(const GLECMA_Agent * agent, GLECMA_Handle realm, const char * name);

/** @brief The next draw of the current realm's `Math.random` generator (clause 21.3.2.28), uniform over the multiples of
 *  2^-53 in [0, 1). The generator is xoshiro256++, of the realm alone and seeded at the realm's first call from draw 1 +
 *  ordinal of its context's seed: the same master seed gives the same sequences, two realms give two, and no clock and no
 *  source of entropy is read. ::GLECMA_ERR_INVALID when no realm is current. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_random(GLECMA_Agent * agent, double * out);

/** @brief The legacy RegExp statics of the current realm: the match of its last successful RegExpBuiltinExec, which forgets
 *  what was assigned to `RegExp.input`; that assignment; and both, undefined where there is none. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_regexp_matched(GLECMA_Agent * agent, GLECMA_Value match);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_regexp_set_input(GLECMA_Agent * agent, GLECMA_Value input);
GLECMA_INTERNAL_API void glecma_realm_regexp_last(const GLECMA_Agent * agent, GLECMA_Value * match, GLECMA_Value * input);

/** @brief Realms live now (host-held, and collectable not yet collected), and the
 *  host-held among them. */
GLECMA_INTERNAL_API uint32_t glecma_realm_live_count(const GLECMA_Agent * agent);
GLECMA_INTERNAL_API uint32_t glecma_realm_held_count(const GLECMA_Agent * agent);
/** @brief The last ordinal a realm can carry. A realm's `Math.random` seed is
 *  draw 1 + ordinal of its context's seed, and draw 0 is the agent's hash
 *  seed, so the counter stops one short of the value whose draw would wrap to
 *  0. */
#define GLECMA_REALM_ORDINAL_LAST (UINT64_MAX - 1u)

/** @brief The ordinals drawn so far; the next realm's ordinal is one more. */
GLECMA_INTERNAL_API uint64_t glecma_realm_ordinals_drawn(const GLECMA_Agent * agent);
/** @brief Sets the counter, for the test of its end: a value below the drawn
 *  count, or past ::GLECMA_REALM_ORDINAL_LAST, is refused. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_ordinals_set(GLECMA_Agent * agent, uint64_t drawn);

/** @brief An intrinsic of the realm, in a new handle (undefined while the row
 *  is pending or conditioned on a feature the realm lacks), and whether it is
 *  populated. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_intrinsic(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Intrinsic which, GLECMA_Handle * out_handle, bool * out_populated, GLECMA_Failure * failure);

/** @brief Stores an intrinsic of the realm (a constructor the builtins install makes). */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_set_intrinsic(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Intrinsic which, GLECMA_Handle value);

/** @brief The realm's global object, global environment, unit-record table,
 *  no-indexed-property cell, iterator-prototypes cell and the two cells of
 *  the Promise group, each in a new handle. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_global_object(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_global_env(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_units(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_no_indexed_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_iterator_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_promise_prototype_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_promise_species_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_string_prototype_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_string_iterator_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_array_prototype_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_array_species_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_array_iterator_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_typedarray_prototype_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_typedarray_species_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_typedarray_iterator_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_map_iterator_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_set_iterator_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_regexp_prototype_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_regexp_species_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_regexp_string_iterator_cell(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);

/** @brief The realm's [[HostDefined]] word (undefined at first) and its
 *  store, through the heap's store entry. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_host_defined(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle * out, GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_set_host_defined(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Handle value, GLECMA_Failure * failure);


/** @brief The object `realm` has where the current realm has `object`: the same intrinsic of the other realm, or
 *  `object` itself when it is no intrinsic of the current one. Plain C (GetPrototypeFromConstructor's fallback,
 *  clause 10.1.14 step 4). */
GLECMA_INTERNAL_API GLECMA_Value glecma_realm_counterpart(const GLECMA_Agent * agent, GLECMA_Value object,
    GLECMA_Value realm);

/** @brief Whether more than one realm has ever been made: until then every function's realm is the current one. */
GLECMA_INTERNAL_API bool glecma_realm_several(const GLECMA_Agent * agent);

/** @brief A realm word's global environment, unit-record table and intrinsic, as words, or undefined for a word that is
 *  no realm (or an intrinsic not made yet). Plain C: no handle, no allocation, no GC point. */
GLECMA_INTERNAL_API GLECMA_Value glecma_realm_global_env_word(const GLECMA_Agent * agent, GLECMA_Value realm);
GLECMA_INTERNAL_API GLECMA_Value glecma_realm_units_word(const GLECMA_Agent * agent, GLECMA_Value realm);
GLECMA_INTERNAL_API GLECMA_Value glecma_realm_intrinsic_word(const GLECMA_Agent * agent, GLECMA_Value realm,
    GLECMA_Intrinsic which);

/** @brief The current realm as a word, or undefined. Plain C. */
GLECMA_INTERNAL_API GLECMA_Value glecma_realm_current_word(const GLECMA_Agent * agent);

/** @brief Makes `realm` (a realm's word, not undefined) current. No allocation. */
GLECMA_INTERNAL_API void glecma_realm_switch(GLECMA_Agent * agent, GLECMA_Value realm);

/** @brief The realm whose functions are running (the current Realm Record):
 *  makes the realm in `realm` the current one (no handle: none), and finds it.
 *  The table holds it strongly while it is current. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_set_current(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Failure * failure);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_current(GLECMA_Agent * agent, GLECMA_Handle * out_realm,
    GLECMA_Failure * failure);

/** @brief The agent-wide array of private names that key the internal slots (object/islots.h), or undefined
 *  until the first slot is set; and its store. */
GLECMA_INTERNAL_API GLECMA_Value glecma_realm_slot_names(const GLECMA_Agent * agent);
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_set_slot_names(GLECMA_Agent * agent, GLECMA_Handle names);

/** @brief The current realm's prototype for errors of `kind` (the intrinsic
 *  `%Error.prototype%` or a native error's), in a new handle; ::GLECMA_NO_HANDLE
 *  when there is no current realm or it has none. */
GLECMA_INTERNAL_API GLECMA_Result glecma_realm_error_prototype(GLECMA_Agent * agent, GLECMA_ErrorKind kind,
    GLECMA_Handle * out, GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_REALM_REALM_H */
