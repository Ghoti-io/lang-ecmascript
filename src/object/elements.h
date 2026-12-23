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
 * The element layer (internal): the one place that touches an object's
 * element store. An object's array-index keys (0 to 2^32 - 2) are its
 * elements; every other key, the integer indices 2^32 - 1 to 2^53 - 1
 * among them, is a named property.
 *
 * Every function here other than the element helpers is reached through
 * them: nothing outside `src/object/elements.c` reads or writes the
 * object's `elements` word or a store's fields, which `tools/check-elements.sh`
 * (`make check-elements`, one of `TEST_GATES`) enforces. That is what makes
 * "the helpers mask" a rule (every bounds-checked access to a vector masks its
 * index under the context's policy, runtime-core's `RC-20`), and what lets the
 * unboxed element kinds arrive with one reader to change.
 *
 * **Forms.** An object has no store (none), a vector of value words (packed:
 * every index below the length present; holey: some are the hole sentinel,
 * which is absent), or a map from index to value and entry info (sparse). The
 * form is the first 32-bit word of either store, at the same offset, so a
 * guard reads it in one load. Every element in a vector is a plain data
 * property (writable, enumerable, configurable, no watch bit, not lazy); any
 * other element is in a map.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_ELEMENTS_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_ELEMENTS_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/object_internal.h"

#include <ghoti.io/runtime-heap/heap.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief An element store's form: the first 32-bit word of every store. */
typedef enum {
  GLECMA_ELEMENTS_NONE = 0,   ///< No store: the object has no element.
  GLECMA_ELEMENTS_PACKED = 1, ///< A vector with every index below its length present.
  GLECMA_ELEMENTS_HOLEY = 2,  ///< A vector with holes. Never packed again.
  GLECMA_ELEMENTS_SPARSE = 3, ///< A map from index to value and entry info.
  GLECMA_ELEMENTS_FORM_COUNT = 4,
  /** 4 to 7 are reserved for the unboxed kinds (packed and holey int32,
   *  packed and holey double): nothing makes them, a static assertion keeps
   *  them out of the forms above, and the field holds them. */
  GLECMA_ELEMENTS_RESERVED_FIRST = 4,
  GLECMA_ELEMENTS_RESERVED_LAST = 7,
} GLECMA_ElementsForm;

/** @brief The offset of the form in every store, and of a vector's words. */
#define GLECMA_ELEMENTS_FORM_OFFSET 0u
#define GLECMA_ELEMENT_VECTOR_WORDS 16u

/** @brief The helpers that check a bound, each masking the index it checked
 *  through a slot function of its own. */
typedef enum {
  GLECMA_ELEMENT_HELPER_GET = 0, ///< Find: an index against a vector's length.
  GLECMA_ELEMENT_HELPER_WRITE,   ///< A write to a present element against the length.
  GLECMA_ELEMENT_HELPER_ADD,     ///< An add in place against the vector's capacity.
  GLECMA_ELEMENT_HELPER_REMOVE,  ///< A delete against the length.
  GLECMA_ELEMENT_HELPER_TRUNCATE, ///< The truncate primitive's new length against the length.
  GLECMA_ELEMENT_HELPER_SPARSE,  ///< A map entry against the entries in use.
  GLECMA_ELEMENT_HELPER_COUNT,
} GLECMA_ElementHelper;

/** @brief The element an index names, found by ::glecma_elements_find. Valid
 *  until the next GC point or change to the object's elements. */
typedef struct {
  bool found;
  bool sparse;    ///< In a map: `entry` is its entry; else its slot in the vector.
  uint32_t entry; ///< The slot or entry, masked.
  uint32_t info;  ///< The entry info (a vector's is always the plain data info).
} GLECMA_ElementFound;

/** @brief The entry info of every element in a vector. */
#define GLECMA_ELEMENT_PLAIN_INFO (GLECMA_ATTR_ALL | ((uint32_t)GLECMA_PROP_DATA << GLECMA_INFO_KIND_SHIFT))

/* ---- The object's word ---------------------------------------------------------- */

/** @brief A new object's elements: none. */
GLECMA_INTERNAL_API void glecma_elements_init(GLECMA_Agent * agent, void * object);
/** @brief Traces the object's elements word (the trace function of the
 *  object type calls it). */
GLECMA_INTERNAL_API void glecma_elements_trace(GRHEAP_Tracer * tracer, void * object);

/* ---- Reading --------------------------------------------------------------------- */

/** @brief The form of an object's elements. */
GLECMA_INTERNAL_API GLECMA_ElementsForm glecma_elements_form(GLECMA_Value object);
/** @brief The elements present. */
GLECMA_INTERNAL_API uint32_t glecma_elements_count(GLECMA_Value object);
/** @brief The element at an array index. Not a GC point (a map's stale hash
 *  index is rebuilt in place). */
GLECMA_INTERNAL_API GLECMA_ElementFound glecma_elements_find(const GLECMA_Agent * agent, GLECMA_Value object,
    uint32_t index);
/** @brief The value word of an element found: the value, an accessor pair,
 *  or a lazy slot's argument. */
GLECMA_INTERNAL_API GLECMA_Value glecma_elements_value(GLECMA_Value object, const GLECMA_ElementFound * found);
/** @brief The present indices, ascending: `count` of them, which is ::glecma_elements_count. `room` has places for twice
 *  as many, the second half for sorting a map's; the answer is one of the halves, or NULL when `poll` stopped the walk.
 *  Not a GC point but in a report to `poll`, which may be NULL. */
GLECMA_INTERNAL_API uint32_t * glecma_elements_indices(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t * room,
    uint32_t count, GLECMA_WorkPoll * poll);
/**
 * @brief The present index nearest the start of a walk, in `from` to `to`, both included: the lowest, or the highest with
 *   `backward`. The work is in proportion to the elements, whatever the indices are.
 * @param walk A slot array of three words, undefined at first and the layer's own, or no handle. A map's order is kept in
 *   it, so that a whole walk of a map reads the map once; the ranges of one walk each lie in the one before. A walk that
 *   finds elements added ahead of it reads the map again. Without one, every call reads all of a map.
 * @return ::GLECMA_OK, a stop by `poll` included (`poll->aborted`; nothing is found then); or the refusal of the
 *   list's allocation, with nothing changed. A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_elements_seek(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle walk,
    uint32_t from, uint32_t to, bool backward, uint32_t * out, bool * out_found, GLECMA_WorkPoll * poll,
    GLECMA_Failure * failure);
/** @brief The union of the elements' watch bits. */
GLECMA_INTERNAL_API uint32_t glecma_elements_watch_bits(GLECMA_Value object);

/* ---- Changing --------------------------------------------------------------------- */

/** @brief Writes the value word of an element found. Not a GC point. */
GLECMA_INTERNAL_API void glecma_elements_write(GLECMA_Agent * agent, GLECMA_Value object,
    const GLECMA_ElementFound * found, GLECMA_Value value);

/**
 * @brief Adds an element the object does not have: entry `info`, value word
 *   the one `value` holds. A plain element goes in the vector while the
 *   vector stays within the going-sparse rule; any other goes in the map.
 *   A GC point; every allocation is made before anything changes, so a
 *   refusal changes nothing.
 * @return ::GLECMA_OK; ::GLECMA_ERR_LIMIT naming `elements_length` (the
 *   vector would be longer than the cap) or `sparse_elements` (the map would
 *   have more entries than the cap), or `memory`; ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_elements_add(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t index,
    uint32_t info, GLECMA_Handle value, GLECMA_Failure * failure);

/**
 * @brief Changes an element the object has: its entry info becomes `info`
 *   and, when `value` is a handle, its value word the one it holds. An
 *   element that stops being plain moves its vector to a map first. A GC
 *   point; a refusal changes nothing.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_elements_change(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t index,
    uint32_t info, GLECMA_Handle value, GLECMA_Failure * failure);

/** @brief Removes an element found. Its slot is cleared through the heap's
 *  range-clear entry before any count or length falls; a vector's trailing
 *  holes go with it; an object left with no element has no store. Not a GC
 *  point, and it cannot fail. */
GLECMA_INTERNAL_API void glecma_elements_remove(GLECMA_Agent * agent, GLECMA_Value object,
    const GLECMA_ElementFound * found);

/**
 * @brief The truncate-from-index primitive that Array's `length` is built on:
 *   removes every element at `length` or above, from the highest down,
 *   stopping at the first that is not configurable. The vacated slots are
 *   cleared through the heap's range-clear entry before the length changes.
 *   Not a GC point but in a report to `poll`, which may be NULL.
 * @param length The new length: 0 to 2^32 - 1.
 * @param out_length `length`, or one past the element it stopped at.
 * @return false when `poll` stopped it part way: the highest elements are gone, and `out_length` means nothing.
 */
GLECMA_INTERNAL_API bool glecma_elements_truncate(GLECMA_Agent * agent, GLECMA_Handle object, uint64_t length,
    uint64_t * out_length, GLECMA_WorkPoll * poll);
/** @brief The most indices ::glecma_elements_truncate_few asks a map for. */
#define GLECMA_TRUNCATE_FEW 16u
/** @brief ::glecma_elements_truncate of a map whose object has no element at or past `old_length`, by asking for each index
 *  that goes, where that is at most ::GLECMA_TRUNCATE_FEW: the time does not depend on the map's size. False, with
 *  nothing done, for a vector or for more indices. Not a GC point. */
GLECMA_INTERNAL_API bool glecma_elements_truncate_few(GLECMA_Agent * agent, GLECMA_Value object, uint32_t old_length,
    uint32_t length, uint32_t * out_length);
/** @brief The words ::glecma_elements_truncate would read or clear, at most. */
GLECMA_INTERNAL_API uint32_t glecma_elements_truncate_work(GLECMA_Value object, uint64_t length);

/**
 * @brief Writes a run of plain elements over elements a vector has: `target[to + i] = source[from + i]` for i from 0, or
 *   from `count` - 1 down with `backward`, one at a time in that order; with a `source` that is no object, `value` each
 *   time. Ends at the first source element that is absent, or place that is, and at once unless both are vectors.
 * @return How many were written. The caller answers for the objects' shapes; not a GC point.
 */
GLECMA_INTERNAL_API uint32_t glecma_elements_overwrite_run(GLECMA_Agent * agent, GLECMA_Value target, uint32_t to,
    GLECMA_Value source, uint32_t from, GLECMA_Value value, uint32_t count, bool backward);
/**
 * @brief Adds a run of plain elements at the end of a vector: `count` of the source's from index `from` on, or `count`
 *   times the word in `value` when `source` is no handle, with room made at once for `want`. Ends at the first source
 *   element that is absent. Nothing is done unless both are vectors and the longer one is within the caps.
 * @return ::GLECMA_OK with `*out_done` the elements added, or the refusal of the allocation, with nothing changed. The
 *   target has an element already, so no no-indexed-property cell can hold for it. A GC point.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_elements_append_run(GLECMA_Agent * agent, GLECMA_Handle target, GLECMA_Handle source,
    uint32_t from, GLECMA_Handle value, uint32_t count, uint32_t want, uint32_t * out_done, GLECMA_Failure * failure);

/* ---- Integrity levels --------------------------------------------------------------- */

/** @brief Whether sealing or freezing would change any element's attributes. */
GLECMA_INTERNAL_API bool glecma_elements_integrity_changes(GLECMA_Value object, GLECMA_IntegrityLevel level);
/**
 * @brief What sealing or freezing the elements needs allocated: a vector
 *   becomes a map, made here in a new handle with the level applied
 *   (::GLECMA_NO_HANDLE for a map, changed in place by the apply step). A GC
 *   point; nothing of the object changes.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_elements_integrity_prepare(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_IntegrityLevel level, GLECMA_Handle * out_prepared, GLECMA_Failure * failure);
/** @brief Applies the level: installs the prepared map, or changes the map
 *  in place. Not a GC point. */
GLECMA_INTERNAL_API void glecma_elements_integrity_apply(GLECMA_Agent * agent, GLECMA_Value object,
    GLECMA_IntegrityLevel level, GLECMA_Handle prepared);

/* ---- The thresholds and what a test reads ----------------------------------------------- */

/** @brief The heap types of the stores. */
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_element_vector_type(void);
GLECMA_INTERNAL_API const GRHEAP_Type * glecma_element_map_type(void);

/** @brief The name of a helper that checks a bound. */
GLECMA_INTERNAL_API const char * glecma_element_helper_name(GLECMA_ElementHelper helper);

/**
 * @brief The slot a helper's own slot function gives for `index` against the
 *   bound that helper checks (a vector's length, or its capacity for an add;
 *   a map's entries in use), without the check and without an access: what a
 *   mispredicted check would touch. With the context's masking policy on,
 *   an index past the bound gives 0; off, the index itself.
 * @return false when the object has no store the helper checks.
 */
GLECMA_INTERNAL_API bool glecma_elements_probe(const GLECMA_Agent * agent, GLECMA_Value object,
    GLECMA_ElementHelper helper, uint32_t index, uint64_t * out_slot);

/** @brief A store's sizes, for a test and the measurements: the vector's
 *  length and capacity, or the map's entries and capacity. */
typedef struct {
  GLECMA_ElementsForm form;
  uint32_t count;    ///< Elements present.
  uint32_t length;   ///< A vector's length (one past its highest present index); a map's entries in use.
  uint32_t capacity; ///< Slots or entries.
} GLECMA_ElementStats;
GLECMA_INTERNAL_API GLECMA_ElementStats glecma_elements_stats(GLECMA_Value object);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_ELEMENTS_H */
