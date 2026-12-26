/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Math.
 *
 * Ghoti.io Math is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Math is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 * @stability free
 *
 * Atoms, symbols and property keys: the agent record's first part. Never
 * installed.
 *
 * **The agent record.** The heap object the agent's `well_known_symbols` root
 * slot names holds the well-known symbols, the atom table, the
 * registered-symbol table and, as the object model grows, the per-type root
 * shapes. It is made on first use; no root slot is added for any of it.
 *
 * **Atoms.** An atom is the one string of its code units in the agent's atom
 * table, so two atoms are the same name exactly when their words are equal.
 * The table is a weak array of the heap: it holds its atoms weakly, an atom
 * nothing else reaches is collected and its slot cleared, and every read of a
 * slot goes through the heap's weak-read entry, never a plain load. Its hash
 * index is a separate leaf of the hashes and slot numbers, so a probe reads
 * an atom only when the hashes agree. Both are allocated with the heap's
 * long-lifetime hint.
 *
 * **Symbols.** A symbol is a heap cell with identity, an optional
 * description, and a serial, the agent's own and never reused, from which its
 * hash is made (so hashing a symbol needs no stable ID and cannot fail).
 * Registered symbols (`Symbol.for`) are held strongly by the registry, keyed
 * by their description's code units; well-known symbols are made once per
 * agent and shared by its realms. Only a symbol that is not registered can be
 * held weakly.
 *
 * **Keys.** A property key is one word: an atom, a symbol, or an integer
 * index, canonicalized once, when the key is made. An integer index (the
 * canonical decimal form of an integer from 0 to 2^53 - 1) is held as the
 * bits of that integer as a double, so key equality is word equality and,
 * because non-negative doubles order as their bits, an array index (0 to
 * 2^32 - 2) is a word compare. Any other string is an atom.
 *
 * **The seed.** Every hash in the agent's tables is under its hash seed (draw
 * 0 of the context's seed, or the host's). No table's order depends on it:
 * each keeps insertion order apart from its hash index, so a rehash under a
 * new seed (::glecma_agent_rehash) changes no lookup and no order.
 */

#ifndef GHOTI_IO_GLECMA_SRC_KEY_KEY_H
#define GHOTI_IO_GLECMA_SRC_KEY_KEY_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "string/str.h"
#include "value/value.h"

#include <ghoti.io/runtime-heap/type.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- The agent record ------------------------------------------------------ */

/** @brief The agent record's heap type. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_record_type(void);

/**
 * @brief Makes the agent record when it does not exist yet, with the
 *   well-known symbols, and fills the `well_known_symbols` root slot with it.
 *   Opens and closes a handle scope of its own.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `handle_scope_depth`,
 *   `handles` or `memory`; ::GLECMA_ERR_OOM. A refusal leaves every atom and
 *   symbol as it was (a record half made is finished by the next call).
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_record_ensure(GLECMA_Agent * agent, GLECMA_Failure * failure);

/* ---- Atoms ------------------------------------------------------------------ */

/** @brief The atom table's heap type: a weak array of the heap. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_atom_table_type(void);

/** @brief The hash index's heap type: a leaf of hashes and slot numbers,
 *  used by the atom table and the registered-symbol table. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_hash_index_type(void);

/**
 * @brief The atom of `n` code units, one per byte (each byte the unit of its
 *   value), and a handle to it in the top scope: the existing atom when the
 *   table has one, otherwise a new string, made an atom.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `string_units` (nothing of
 *   `units` is read), `handle_scope_depth`, `handles` or `memory`;
 *   ::GLECMA_ERR_OOM; ::GLECMA_ERR_INVALID for a NULL agent or output, NULL
 *   `units` with `n` above zero, or no open scope. A refusal leaves every
 *   atom as it was.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_atom_from_latin1(GLECMA_Agent * agent, const uint8_t * units, size_t n,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The atom of `n` UTF-16 code units. As ::glecma_atom_from_latin1. */
/** @brief The atom of `n` bytes if there is one, else undefined: nothing is made, so there is nothing to refuse and no GC
 *  point. */
GLECMA_INTERNAL_API GLECMA_Value glecma_atom_peek_latin1(const GLECMA_Agent * agent, const uint8_t * units, size_t n);
GLECMA_INTERNAL_API GLECMA_Result glecma_atom_from_utf16(GLECMA_Agent * agent, const uint16_t * units, size_t n,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/**
 * @brief The atom of a string's code units: the string itself when it is an
 *   atom, the table's atom when it has one, otherwise the string, made the
 *   atom of its units (strings are immutable, so nothing can tell).
 * @return As ::glecma_atom_from_latin1; ::GLECMA_ERR_INVALID when the handle
 *   does not hold a string.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_atom_from_string(GLECMA_Agent * agent, GLECMA_Handle s,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief ::glecma_atom_from_string in chunks that report their work: the string is hashed, and compared with the atom
 *  that has its hash and its length, a chunk at a time. Once it has answered, the atom's hash is known, so making a key
 *  of it or finding it in an object reads no unit. */
GLECMA_INTERNAL_API GLECMA_Result glecma_atom_from_string_polled(GLECMA_Agent * agent, GLECMA_Handle s,
    GLECMA_Handle * out_handle, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/** @brief Whether a word is an atom of the agent's heap. */
GLECMA_INTERNAL_API bool glecma_value_is_atom(const GLECMA_Agent * agent, GLECMA_Value v);

/** @brief The atoms the table holds now (each read through the weak-read
 *  entry; a cleared slot is not counted). */
GLECMA_INTERNAL_API uint64_t glecma_atom_count(const GLECMA_Agent * agent);

/**
 * @brief The table's atoms in its order (the order they were interned in),
 *   each read through the weak-read entry: `min(capacity, count)` words into
 *   `out`. Not a GC point.
 */
GLECMA_INTERNAL_API void glecma_atom_list(const GLECMA_Agent * agent, GLECMA_Value * out, size_t capacity,
    size_t * out_count);

/** @brief What the atom table costs now, for the measurement of its per-entry
 *  cost: slots (its capacity), slots ever filled since it was last built, and
 *  the bytes of its two heap objects. */
typedef struct {
  uint32_t capacity;
  uint32_t used;
  uint32_t buckets;
  uint32_t indexed;     ///< Buckets of the hash index that hold an entry, a cleared slot's included.
  uint64_t table_bytes; ///< The weak array's payload.
  uint64_t index_bytes; ///< The hash index's payload.
} GLECMA_AtomTableStats;

GLECMA_INTERNAL_API void glecma_atom_table_stats(const GLECMA_Agent * agent, GLECMA_AtomTableStats * out);

/**
 * @brief Rehashes every hashed table of the agent under `seed`: the hash
 *   seed is replaced and each table's hash index is built again, while every
 *   table keeps its order and every atom and symbol its identity. What a
 *   context restored from a snapshot does by default, under a fresh seed.
 *
 * Every allocation is made before anything changes, so a refusal changes
 * nothing.
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `hash_epochs` when the agent
 *   has rehashed as often as its epoch counts (2^32 - 2 times), or
 *   `handle_scope_depth`, `handles` or `memory`; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_agent_rehash(GLECMA_Agent * agent, uint64_t seed, GLECMA_Failure * failure);

/** @brief The agent's hash epoch, and the test instrument that sets it (so
 *  that the epoch's end can be reached without 2^32 rehashes). */
GLECMA_INTERNAL_API uint32_t glecma_agent_hash_epoch(const GLECMA_Agent * agent);
GLECMA_INTERNAL_API void glecma_agent_set_hash_epoch(GLECMA_Agent * agent, uint32_t epoch);

/* ---- Symbols ---------------------------------------------------------------- */

/** @brief The well-known symbols (clause 6.1.5.1), in the table's order. */
typedef enum {
#define GLECMA_WELL_KNOWN(id, description) GLECMA_WELL_KNOWN_##id,
#include "key/wellknown.def"
#undef GLECMA_WELL_KNOWN
  GLECMA_WELL_KNOWN_COUNT
} GLECMA_WellKnown;

/** @brief A well-known symbol's description ("Symbol.iterator"); NULL outside
 *  the list. */
GLECMA_INTERNAL_API const char * glecma_well_known_description(GLECMA_WellKnown which);

/** @brief The symbol's heap type. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_symbol_type(void);

/**
 * @brief A new symbol (`Symbol(description)`), and a handle to it.
 * @param description A handle holding a string, or ::GLECMA_NO_HANDLE for a
 *   symbol with no description.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `symbol_serials` when the
 *   agent has made as many symbols as a serial counts, `handles` or
 *   `memory`; ::GLECMA_ERR_OOM; ::GLECMA_ERR_INVALID for a description that
 *   is not a string, or no open scope. A refusal changes nothing.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_symbol_new(GLECMA_Agent * agent, GLECMA_Handle description,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/**
 * @brief The registered symbol of a key (`Symbol.for(key)`, clause 20.4.2.2):
 *   the registry's symbol whose description has the key's code units, or a
 *   new one, registered, whose description is the key.
 * @return As ::glecma_symbol_new; ::GLECMA_ERR_INVALID when the key is not a
 *   string.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_symbol_for(GLECMA_Agent * agent, GLECMA_Handle key,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief KeyForSymbol (clause 20.4.5.1): a handle to the registered symbol's
 *  key, or to undefined for a symbol that is not registered. */
GLECMA_INTERNAL_API GLECMA_Result glecma_symbol_key_for(GLECMA_Agent * agent, GLECMA_Handle symbol,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief A well-known symbol of the agent, and a handle to it. Makes the
 *  agent record on first use. */
GLECMA_INTERNAL_API GLECMA_Result glecma_symbol_well_known(GLECMA_Agent * agent, GLECMA_WellKnown which,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief A symbol's [[Description]]: a string, or undefined. */
GLECMA_INTERNAL_API GLECMA_Value glecma_symbol_value_description(GLECMA_Value symbol);

/** @brief Whether a symbol word is registered. */
GLECMA_INTERNAL_API bool glecma_symbol_value_is_registered(GLECMA_Value symbol);

/** @brief Whether a symbol word is one of the agent's well-known symbols. */
GLECMA_INTERNAL_API bool glecma_symbol_value_is_well_known(GLECMA_Value symbol);

/** @brief The hash of a symbol word under the agent's seed, from its serial. */
GLECMA_INTERNAL_API uint32_t glecma_symbol_value_hash(const GLECMA_Agent * agent, GLECMA_Value symbol);

/** @brief The cell a word names when it is a symbol of the agent's heap; NULL
 *  otherwise. */
GLECMA_INTERNAL_API void * glecma_symbol_cell(const GLECMA_Agent * agent, GLECMA_Value value);

/** @brief The registered symbols the registry holds. */
GLECMA_INTERNAL_API uint64_t glecma_symbol_registry_count(const GLECMA_Agent * agent);

/** @brief CanBeHeldWeakly (clause 9.13): an object, or a symbol that is not
 *  registered. */
GLECMA_INTERNAL_API bool glecma_value_can_be_held_weakly(GLECMA_Value v);

/** @brief The agent's next symbol serial, and the test instrument that sets
 *  it (so that the serials' end can be reached). */
GLECMA_INTERNAL_API uint64_t glecma_agent_symbol_serial(const GLECMA_Agent * agent);
GLECMA_INTERNAL_API void glecma_agent_set_symbol_serial(GLECMA_Agent * agent, uint64_t serial);

/* ---- Property keys ---------------------------------------------------------- */

/** @brief The largest integer index: 2^53 - 1. */
#define GLECMA_KEY_INDEX_MAX UINT64_C(0x1FFFFFFFFFFFFF)
/** @brief The largest array index: 2^32 - 2. */
#define GLECMA_KEY_ARRAY_INDEX_MAX UINT64_C(0xFFFFFFFE)

/**
 * @brief Whether `n` code units (bytes when `wide` is false) are the
 *   canonical decimal form of an integer index: "0", or a digit 1 to 9
 *   followed by digits, with a value at most 2^53 - 1. "-0", "01", "1.0",
 *   "1e3" and " 1" are not. When it is, `*out_index` receives the integer.
 */
GLECMA_INTERNAL_API bool glecma_key_canonical_index(const void * units, size_t n, bool wide,
    uint64_t * out_index);

/** @brief The key word of an integer index (at most ::GLECMA_KEY_INDEX_MAX). */
static inline GLECMA_Value glecma_key_of_index(uint64_t index) {
  return glecma_double_bits((double)index);
}

/** @brief Whether a key word is an integer index (an array index included). */
static inline bool glecma_key_is_index(GLECMA_Value key) {
  return key <= UINT64_C(0x433FFFFFFFFFFFFF); // the bits of 2^53 - 1
}

/** @brief Whether a key word is an array index (0 to 2^32 - 2). */
static inline bool glecma_key_is_array_index(GLECMA_Value key) {
  return key <= UINT64_C(0x41EFFFFFFFC00000); // the bits of 2^32 - 2
}

/** @brief The integer of an integer-index key word. */
static inline uint64_t glecma_key_index(GLECMA_Value key) {
  return (uint64_t)glecma_bits_double(key);
}

/** @brief Whether a key word is a symbol. */
static inline bool glecma_key_is_symbol(GLECMA_Value key) {
  return glecma_value_is_symbol(key);
}

/** @brief Whether a key word is an atom (a string key that is not an index). */
static inline bool glecma_key_is_atom(GLECMA_Value key) {
  return glecma_value_is_string(key);
}

/**
 * @brief The key of a string (ToPropertyKey of a String): its integer index
 *   when it is the canonical form of one, otherwise its atom; a handle to the
 *   key in the top scope.
 * @return As ::glecma_atom_from_string.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_key_from_string(GLECMA_Agent * agent, GLECMA_Handle s,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The key of `n` bytes of Latin-1 code units. As
 *  ::glecma_atom_from_latin1. */
GLECMA_INTERNAL_API GLECMA_Result glecma_key_from_latin1(GLECMA_Agent * agent, const uint8_t * units, size_t n,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The key of `n` UTF-16 code units. As ::glecma_atom_from_utf16. */
GLECMA_INTERNAL_API GLECMA_Result glecma_key_from_utf16(GLECMA_Agent * agent, const uint16_t * units, size_t n,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The key of an unsigned integer from C: the same key its canonical
 *  decimal string gives (an index up to 2^53 - 1, an atom past it). */
GLECMA_INTERNAL_API GLECMA_Result glecma_key_from_uint64(GLECMA_Agent * agent, uint64_t value,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The key of a signed integer from C: as ::glecma_key_from_uint64 for
 *  zero and above; the atom of "-" and its digits below. */
GLECMA_INTERNAL_API GLECMA_Result glecma_key_from_int64(GLECMA_Agent * agent, int64_t value,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The key of a symbol: the symbol. ::GLECMA_ERR_INVALID when the
 *  handle does not hold one. */
GLECMA_INTERNAL_API GLECMA_Result glecma_key_from_symbol(GLECMA_Agent * agent, GLECMA_Handle symbol,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief The String a string key names (an index's canonical decimal form, or
 *  the atom itself), and a handle to it. ::GLECMA_ERR_INVALID for a symbol
 *  key or a word that is not a key. */
GLECMA_INTERNAL_API GLECMA_Result glecma_key_to_string(GLECMA_Agent * agent, GLECMA_Handle key,
    GLECMA_Handle * out_handle, GLECMA_Failure * failure);

/** @brief A key's hash under the agent's seed: the atom's string hash, the
 *  symbol's, or the index's. Never fails. */
GLECMA_INTERNAL_API uint32_t glecma_key_hash(const GLECMA_Agent * agent, GLECMA_Value key);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_KEY_KEY_H */
