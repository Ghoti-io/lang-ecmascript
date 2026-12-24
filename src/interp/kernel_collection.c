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
 * The kernels of the keyed collections (clauses 24.1 to 24.4; documentation/design.md, "Collections"). A collection is an ordinary
 * object with its table in an internal slot. A kernel holds the table in a handle; where an operation answers with
 * another table, storing it in the slot is the kernel's one effect, and nothing after it can be refused.
 *
 * `which`, a number the units and the kernels agree on, is 0 for a Map, 1 for a Set, 2 for a WeakMap and 3 for a WeakSet.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "builtins/builtins.h"
#include "collection/table.h"
#include "collection/weak_table.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/array.h"
#include "object/islots.h"
#include "object/methods.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "realm/realm.h"
#include "value/value.h"

/* What the collections differ in. The first two are ordered: they alone are walked and copied. */
typedef struct {
  uint32_t slot, iterator_slot, stride;
  GLECMA_Intrinsic prototype;
} Collection;

enum { MAP = 0, SET = 1, ORDERED, WEAK_MAP = ORDERED, WEAK_SET, COLLECTIONS };

static const Collection collections[COLLECTIONS] = {
  {GLECMA_ISLOT_MAP_DATA, GLECMA_ISLOT_MAP_ITERATOR, 2, GLECMA_INTRINSIC_MAP_PROTOTYPE},
  {GLECMA_ISLOT_SET_DATA, GLECMA_ISLOT_SET_ITERATOR, 1, GLECMA_INTRINSIC_SET_PROTOTYPE},
  {GLECMA_ISLOT_WEAK_MAP_DATA, 0, 0, GLECMA_INTRINSIC_WEAK_MAP_PROTOTYPE},
  {GLECMA_ISLOT_WEAK_SET_DATA, 0, 0, GLECMA_INTRINSIC_WEAK_SET_PROTOTYPE},
};

/* The words of a cursor's slot array. The last two are only there in one the engine walks itself with. */
enum { CURSOR_COLLECTION, CURSOR_WHICH, CURSOR_KIND, CURSOR_SEQUENCE, CURSOR_GENERATION, CURSOR_INDEX, CURSOR_WORDS,
  CURSOR_KEY = CURSOR_WORDS, CURSOR_VALUE, CURSOR_WALK_WORDS };

/* What a cursor is for: an iterator's keys, values or entries, or a walk of the engine's own. */
enum { KIND_KEYS, KIND_VALUES, KIND_ENTRIES, KIND_WALK, KINDS };

static bool collection_work(void * context, uint64_t units) {
  return glecma_kernel_work(context, units);
}

static GLECMA_Value word_of(const GLECMA_KernelCall * call, GLECMA_Handle handle) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_handle_get(call->agent, handle, &v);
  return v;
}

static GLECMA_Value operand(const GLECMA_KernelCall * call, uint32_t i) {
  return i < call->argc ? word_of(call, call->args[i]) : GLECMA_UNDEFINED;
}

/* An operand that is a number below `count`. */
static bool small(const GLECMA_KernelCall * call, uint32_t i, uint32_t count, uint32_t * out) {
  const GLECMA_Value v = operand(call, i);
  if (!glecma_value_is_number(v) || !(glecma_number_value(v) >= 0.0 && glecma_number_value(v) < (double)count)) {
    return false;
  }
  *out = (uint32_t)glecma_number_value(v);
  return true;
}

static GLECMA_KernelStatus refused(GLECMA_KernelCall * call, GLECMA_Result r) {
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

static GLECMA_KernelStatus done(GLECMA_KernelCall * call, GLECMA_Value v) {
  const GLECMA_Result r = glecma_handle_new(call->agent, v, &call->result, NULL);
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* What a table's answer other than ::GLECMA_OK comes to: the run's end, a RangeError for the cap, or a refusal. */
static GLECMA_KernelStatus not_done(GLECMA_KernelCall * call, GLECMA_Result r, const GLECMA_WorkPoll * poll,
    const GLECMA_Failure * f) {
  if (poll->aborted) {
    return GLECMA_KSTATUS_UNWIND;
  }
  return glecma_kernel_cap(r, f) ? glecma_kernel_throw(call, GLECMA_ERROR_CODE_COLLECTION_SIZE, NULL) : refused(call, r);
}

static GLECMA_KernelStatus incompatible(GLECMA_KernelCall * call) {
  return glecma_kernel_throw(call, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL);
}

/* The table of a collection, or undefined for any other value (RequireInternalSlot). */
static GLECMA_Value table_word(const GLECMA_KernelCall * call, GLECMA_Value v, uint32_t which) {
  GLECMA_Value table = GLECMA_UNDEFINED;
  return glecma_islot_get(call->agent, v, collections[which].slot, &table) ? table : GLECMA_UNDEFINED;
}

/* Puts the table in the handle in the collection's slot, when it is another one. */
static void keep_table(GLECMA_KernelCall * call, GLECMA_Handle collection, uint32_t which, GLECMA_Handle table) {
  if (word_of(call, table) != table_word(call, word_of(call, collection), which)) {
    glecma_islot_replace(call->agent, word_of(call, collection), collections[which].slot, word_of(call, table));
  }
}

static GLECMA_Result intrinsic(GLECMA_Agent * agent, GLECMA_Intrinsic which, GLECMA_Handle * out) {
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  const GLECMA_Result r = glecma_realm_current(agent, &realm, NULL);
  return r == GLECMA_OK ? glecma_realm_intrinsic(agent, realm, which, out, NULL, NULL) : r;
}

/* ---- Lookup, insertion, removal (clauses 24.1.3 and 24.2.4) -------------------------------------------------------- */

typedef enum { FIND_VALUE, FIND_WHETHER, INSERT_SET, INSERT_IF_ABSENT, REMOVE } Operation;

/*
 * One operation on one key: this, key and for an insertion in a Map the value. The answer's handle is made first, so that after
 * the change of the table there is nothing left to refuse.
 */
static GLECMA_KernelStatus keyed(GLECMA_KernelCall * call, uint32_t which, Operation operation) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Handle table = GLECMA_NO_HANDLE;
  const GLECMA_Value word = table_word(call, operand(call, 0), which);
  if (glecma_value_is_undefined(word)) {
    return incompatible(call);
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_WorkPoll poll = {collection_work, call, false};
  GLECMA_MapPlace place;
  GLECMA_Result r = glecma_handle_new(agent, word, &table, &f);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &call->result, &f);
  }
  if (r == GLECMA_OK) {
    r = glecma_map_table_find(agent, table, call->args[1], &place, &poll, &f);
  }
  if (r != GLECMA_OK) {
    return not_done(call, r, &poll, &f);
  }
  const bool found = place.index != GLECMA_MAP_TABLE_NONE;
  GLECMA_Value answer = glecma_value_from_bool(found);
  if (operation == INSERT_SET) {
    answer = operand(call, 0);
  } else if (found && (operation == FIND_VALUE || operation == INSERT_IF_ABSENT)) {
    answer = glecma_map_table_entry(glecma_map_table_of(agent, word_of(call, table)), place.index)[1];
  } else if (operation == FIND_VALUE) {
    answer = GLECMA_UNDEFINED;
  } else if (operation == INSERT_IF_ABSENT) {
    answer = operand(call, 2);
  }
  (void)glecma_handle_set(agent, call->result, answer);
  if (found && operation == INSERT_SET && which == MAP) {
    glecma_map_table_set_value(agent, table, place.index, call->args[2]);
  } else if (found && operation == REMOVE) {
    r = glecma_map_table_remove(agent, table, place, &poll, &f);
  } else if (!found && (operation == INSERT_SET || operation == INSERT_IF_ABSENT)) {
    r = glecma_map_table_reserve(agent, table, &poll, &f);
    if (r == GLECMA_OK) {
      glecma_map_table_append(agent, table, call->args[1], which == MAP ? call->args[2] : GLECMA_NO_HANDLE, place.hash);
    }
  }
  if (r != GLECMA_OK) {
    return not_done(call, r, &poll, &f);
  }
  keep_table(call, call->args[0], which, table);
  return GLECMA_KSTATUS_DONE;
}

GLECMA_KernelStatus glecma_kernel_map_get(GLECMA_KernelCall * call) {
  return keyed(call, MAP, FIND_VALUE);
}

GLECMA_KernelStatus glecma_kernel_map_has(GLECMA_KernelCall * call) {
  return keyed(call, MAP, FIND_WHETHER);
}

GLECMA_KernelStatus glecma_kernel_map_set(GLECMA_KernelCall * call) {
  return keyed(call, MAP, INSERT_SET);
}

GLECMA_KernelStatus glecma_kernel_map_get_or_insert(GLECMA_KernelCall * call) {
  return keyed(call, MAP, INSERT_IF_ABSENT);
}

GLECMA_KernelStatus glecma_kernel_map_delete(GLECMA_KernelCall * call) {
  return keyed(call, MAP, REMOVE);
}

GLECMA_KernelStatus glecma_kernel_set_has(GLECMA_KernelCall * call) {
  return keyed(call, SET, FIND_WHETHER);
}

GLECMA_KernelStatus glecma_kernel_set_add(GLECMA_KernelCall * call) {
  return keyed(call, SET, INSERT_SET);
}

GLECMA_KernelStatus glecma_kernel_set_delete(GLECMA_KernelCall * call) {
  return keyed(call, SET, REMOVE);
}

static GLECMA_KernelStatus clear(GLECMA_KernelCall * call, uint32_t which) {
  const GLECMA_Value word = table_word(call, operand(call, 0), which);
  if (glecma_value_is_undefined(word)) {
    return incompatible(call);
  }
  GLECMA_Handle table;
  GLECMA_Result r = glecma_handle_new(call->agent, word, &table, NULL);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(call->agent, GLECMA_UNDEFINED, &call->result, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_map_table_clear(call->agent, table, NULL);
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  keep_table(call, call->args[0], which, table);
  return GLECMA_KSTATUS_DONE;
}

GLECMA_KernelStatus glecma_kernel_map_clear(GLECMA_KernelCall * call) {
  return clear(call, MAP);
}

GLECMA_KernelStatus glecma_kernel_set_clear(GLECMA_KernelCall * call) {
  return clear(call, SET);
}

static GLECMA_KernelStatus size(GLECMA_KernelCall * call, uint32_t which) {
  const GLECMA_Value word = table_word(call, operand(call, 0), which);
  if (glecma_value_is_undefined(word)) {
    return incompatible(call);
  }
  return done(call, glecma_number((double)glecma_map_table_of(call->agent, word)->live));
}

GLECMA_KernelStatus glecma_kernel_map_get_size(GLECMA_KernelCall * call) {
  return size(call, MAP);
}

GLECMA_KernelStatus glecma_kernel_set_get_size(GLECMA_KernelCall * call) {
  return size(call, SET);
}

/* ---- WeakMap and WeakSet (clauses 24.3 and 24.4) ------------------------------------------------------------------- */

/* CanBeHeldWeakly (clause 9.13). */
GLECMA_KernelStatus glecma_kernel_can_be_held_weakly(GLECMA_KernelCall * call) {
  return done(call, glecma_value_from_bool(glecma_value_can_be_held_weakly(operand(call, 0))));
}

/*
 * The same for a weak collection. A value that cannot be held weakly (clause 9.13) is in none: an operation that would add it throws,
 * and the rest do not find it. A WeakSet's values are `true`.
 */
static GLECMA_KernelStatus weak_keyed(GLECMA_KernelCall * call, uint32_t which, Operation operation) {
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Value word = table_word(call, operand(call, 0), which);
  if (glecma_value_is_undefined(word)) {
    return incompatible(call);
  }
  const bool inserts = operation == INSERT_SET || operation == INSERT_IF_ABSENT;
  if (!glecma_value_can_be_held_weakly(operand(call, 1))) {
    return inserts ? glecma_kernel_throw(call, GLECMA_ERROR_CODE_NOT_HELD_WEAKLY, NULL)
                   : done(call, operation == FIND_VALUE ? GLECMA_UNDEFINED : GLECMA_FALSE);
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_WorkPoll poll = {collection_work, call, false};
  GLECMA_MapPlace place;
  GLECMA_Handle table = GLECMA_NO_HANDLE, value = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_handle_new(agent, word, &table, &f);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, which == WEAK_SET ? GLECMA_TRUE : operand(call, 2), &value, &f);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &call->result, &f);
  }
  if (r == GLECMA_OK) {
    r = glecma_weak_table_find(agent, table, call->args[1], &place, &poll, &f);
  }
  if (r != GLECMA_OK) {
    return not_done(call, r, &poll, &f);
  }
  const bool found = place.index != GLECMA_MAP_TABLE_NONE;
  GLECMA_Value answer = glecma_value_from_bool(found);
  if (operation == INSERT_SET) {
    answer = operand(call, 0);
  } else if (operation == FIND_VALUE || operation == INSERT_IF_ABSENT) {
    answer = found ? glecma_weak_table_value(agent, table, place) : operation == FIND_VALUE ? GLECMA_UNDEFINED : word_of(call, value);
  }
  (void)glecma_handle_set(agent, call->result, answer);
  if (found && operation == INSERT_SET) {
    glecma_weak_table_set_value(agent, table, place, value);
  } else if (found && operation == REMOVE) {
    r = glecma_weak_table_remove(agent, table, place, &poll, &f);
  } else if (!found && inserts) {
    r = glecma_weak_table_reserve(agent, table, &poll, &f);
    if (r == GLECMA_OK) {
      glecma_weak_table_add(agent, table, call->args[1], value, place.hash);
    }
  }
  if (r != GLECMA_OK) {
    return not_done(call, r, &poll, &f);
  }
  keep_table(call, call->args[0], which, table);
  return GLECMA_KSTATUS_DONE;
}

GLECMA_KernelStatus glecma_kernel_weakmap_get(GLECMA_KernelCall * call) {
  return weak_keyed(call, WEAK_MAP, FIND_VALUE);
}

GLECMA_KernelStatus glecma_kernel_weakmap_has(GLECMA_KernelCall * call) {
  return weak_keyed(call, WEAK_MAP, FIND_WHETHER);
}

GLECMA_KernelStatus glecma_kernel_weakmap_set(GLECMA_KernelCall * call) {
  return weak_keyed(call, WEAK_MAP, INSERT_SET);
}

GLECMA_KernelStatus glecma_kernel_weakmap_get_or_insert(GLECMA_KernelCall * call) {
  return weak_keyed(call, WEAK_MAP, INSERT_IF_ABSENT);
}

GLECMA_KernelStatus glecma_kernel_weakmap_delete(GLECMA_KernelCall * call) {
  return weak_keyed(call, WEAK_MAP, REMOVE);
}

GLECMA_KernelStatus glecma_kernel_weakset_has(GLECMA_KernelCall * call) {
  return weak_keyed(call, WEAK_SET, FIND_WHETHER);
}

GLECMA_KernelStatus glecma_kernel_weakset_add(GLECMA_KernelCall * call) {
  return weak_keyed(call, WEAK_SET, INSERT_SET);
}

GLECMA_KernelStatus glecma_kernel_weakset_delete(GLECMA_KernelCall * call) {
  return weak_keyed(call, WEAK_SET, REMOVE);
}

/* ---- Making and copying a collection ------------------------------------------------------------------------------- */

/* collection_create(prototype, which): a new, empty collection. */
GLECMA_KernelStatus glecma_kernel_collection_create(GLECMA_KernelCall * call) {
  uint32_t which = 0;
  if (!glecma_value_is_object(operand(call, 0)) || !small(call, 1, COLLECTIONS, &which)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  GLECMA_Handle table;
  GLECMA_Result r = which < ORDERED ? glecma_map_table_new(call->agent, collections[which].stride, &table, NULL)
                                    : glecma_weak_table_new(call->agent, &table, NULL);
  if (r == GLECMA_OK) {
    r = glecma_object_new(call->agent, GLECMA_OBJECT_TYPE_ORDINARY, call->args[0], &call->result, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(call->agent, call->result, collections[which].slot, table, NULL);
  }
  return r == GLECMA_OK ? GLECMA_KSTATUS_DONE : refused(call, r);
}

/* collection_adder(value, which): whether the value is the built-in function that adds to such a collection, of any
 * realm: a call of it is then its kernel, and nothing a program could see. */
GLECMA_KernelStatus glecma_kernel_collection_adder(GLECMA_KernelCall * call) {
  uint32_t which = 0;
  return small(call, 1, COLLECTIONS, &which)
      ? done(call, glecma_value_from_bool(!call->agent->slow_paths_only &&
                       glecma_builtin_is_adder(call->agent, operand(call, 0), which)))
      : GLECMA_KSTATUS_NOT_APPLICABLE;
}

/*
 * collection_intact(value, which): whether iterating the value gives the entries of a collection, in their order, and runs nothing
 * of the program's: it is one, it has no property of its own that could be an @@iterator, its prototype is the running realm's, and
 * the cell of what that prototype and the iterators' have stands.
 */
GLECMA_KernelStatus glecma_kernel_collection_intact(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  uint32_t which = 0;
  if (!small(call, 1, ORDERED, &which)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_Value v = operand(call, 0);
  if (agent->slow_paths_only || glecma_value_is_undefined(table_word(call, v, which)) || glecma_object_own_key_count(v) != 0) {
    return done(call, GLECMA_FALSE);
  }
  GLECMA_Handle realm = GLECMA_NO_HANDLE, cell = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_realm_current(agent, &realm, NULL);
  if (r == GLECMA_OK) {
    r = which == MAP ? glecma_realm_map_iterator_cell(agent, realm, &cell, NULL)
                     : glecma_realm_set_iterator_cell(agent, realm, &cell, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, collections[which].prototype, &proto, NULL, NULL);
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  return done(call, glecma_value_from_bool(glecma_cell_value_valid(agent, word_of(call, cell)) &&
                        glecma_object_prototype_word(operand(call, 0)) == word_of(call, proto)));
}

/* collection_copy(target, source, which): gives a new, empty collection the entries of another. False, and nothing done, for one that
 * a program had already: an entry was added, or an iterator made. */
GLECMA_KernelStatus glecma_kernel_collection_copy(GLECMA_KernelCall * call) {
  uint32_t which = 0;
  if (!small(call, 2, ORDERED, &which)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_Value word = table_word(call, operand(call, 1), which);
  const GLECMA_MapTable * target = glecma_map_table_of(call->agent, table_word(call, operand(call, 0), which));
  if (glecma_value_is_undefined(word) || target == NULL) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (target->used != 0 || target->open_cursors != 0 || target->generation != 0) {
    return done(call, GLECMA_FALSE);
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_WorkPoll poll = {collection_work, call, false};
  GLECMA_Handle source, copy;
  GLECMA_Result r = glecma_handle_new(call->agent, word, &source, &f);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(call->agent, GLECMA_TRUE, &call->result, &f);
  }
  if (r == GLECMA_OK) {
    r = glecma_map_table_copy(call->agent, source, &copy, &poll, &f);
  }
  if (r != GLECMA_OK) {
    return not_done(call, r, &poll, &f);
  }
  keep_table(call, call->args[0], which, copy);
  return GLECMA_KSTATUS_DONE;
}

/* ---- Iteration (clauses 24.1.5 and 24.2.6) ------------------------------------------------------------------------- */

/*
 * cursor_open(collection, which, kind): a cursor at the first entry, a slot array. `kind` is what an iterator gives of an
 * entry, or 3 for a walk of the engine's own, whose cursor has two words more: cursor_next leaves the entry in them.
 */
GLECMA_KernelStatus glecma_kernel_cursor_open(GLECMA_KernelCall * call) {
  GLECMA_Agent * agent = call->agent;
  uint32_t which = 0, kind = 0;
  if (!small(call, 1, ORDERED, &which) || !small(call, 2, KINDS, &kind)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  const GLECMA_Value word = table_word(call, operand(call, 0), which);
  if (glecma_value_is_undefined(word)) {
    return incompatible(call);
  }
  GLECMA_Handle table;
  GLECMA_Result r = glecma_handle_new(agent, word, &table, NULL);
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, kind == KIND_WALK ? CURSOR_WALK_WORDS : CURSOR_WORDS, &call->result, NULL);
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  GLECMA_MapCursor cursor;
  glecma_map_table_open(agent, table, &cursor);
  (void)glecma_slots_set(agent, call->result, CURSOR_COLLECTION, operand(call, 0));
  (void)glecma_slots_set(agent, call->result, CURSOR_WHICH, glecma_number_from_int32((int32_t)which));
  (void)glecma_slots_set(agent, call->result, CURSOR_KIND, glecma_number_from_int32((int32_t)kind));
  (void)glecma_slots_set(agent, call->result, CURSOR_SEQUENCE, glecma_number((double)cursor.sequence));
  (void)glecma_slots_set(agent, call->result, CURSOR_GENERATION, glecma_number((double)cursor.generation));
  (void)glecma_slots_set(agent, call->result, CURSOR_INDEX, glecma_number((double)cursor.index));
  return GLECMA_KSTATUS_DONE;
}

static GLECMA_Value cursor_word(const GLECMA_KernelCall * call, GLECMA_Handle cursor, uint32_t i) {
  uint32_t n = 0;
  return glecma_slots_value_words(word_of(call, cursor), &n)[i];
}

/* A cursor being moved: where it is now, which its cell is told of only by ::cursor_keep. */
typedef struct {
  GLECMA_Handle cell, table;
  GLECMA_MapCursor at;
  uint32_t index; // the entry it came to, or ::GLECMA_MAP_TABLE_NONE
} Step;

/*
 * Finds the cursor's next entry. At the end the cell is told at once, and lets the collection go: it stays at its end, whatever is
 * added later. Anything else that the caller needs memory for may be refused after this, and it then starts again from the same place.
 */
static GLECMA_Result cursor_step(GLECMA_KernelCall * call, Step * s, GLECMA_WorkPoll * poll, GLECMA_Failure * f) {
  s->index = GLECMA_MAP_TABLE_NONE;
  if (!glecma_value_is_object(cursor_word(call, s->cell, CURSOR_COLLECTION))) {
    return GLECMA_OK; // at its end already
  }
  const uint32_t which = (uint32_t)glecma_number_value(cursor_word(call, s->cell, CURSOR_WHICH));
  GLECMA_Result r = glecma_handle_new(call->agent, table_word(call, cursor_word(call, s->cell, CURSOR_COLLECTION), which),
      &s->table, f);
  if (r != GLECMA_OK) {
    return r;
  }
  s->at = (GLECMA_MapCursor){(uint64_t)glecma_number_value(cursor_word(call, s->cell, CURSOR_SEQUENCE)),
    (uint64_t)glecma_number_value(cursor_word(call, s->cell, CURSOR_GENERATION)),
    (uint32_t)glecma_number_value(cursor_word(call, s->cell, CURSOR_INDEX))};
  r = glecma_map_table_next(call->agent, s->table, &s->at, &s->index, poll, f);
  if (r == GLECMA_OK && s->index == GLECMA_MAP_TABLE_NONE) {
    (void)glecma_slots_set(call->agent, s->cell, CURSOR_COLLECTION, GLECMA_NULL);
  }
  return r;
}

static void cursor_keep(GLECMA_KernelCall * call, const Step * s) {
  (void)glecma_slots_set(call->agent, s->cell, CURSOR_SEQUENCE, glecma_number((double)s->at.sequence));
  (void)glecma_slots_set(call->agent, s->cell, CURSOR_GENERATION, glecma_number((double)s->at.generation));
  (void)glecma_slots_set(call->agent, s->cell, CURSOR_INDEX, glecma_number((double)s->at.index));
}

/* The entry's word: its key, or its value, which in a Set is the key. */
static GLECMA_Value entry_word(const GLECMA_KernelCall * call, const Step * s, bool value) {
  GLECMA_MapTable * t = glecma_map_table_of(call->agent, word_of(call, s->table));
  return glecma_map_table_entry(t, s->index)[value ? t->stride - 1u : 0u];
}

/* cursor_next(cursor): moves a walk to its next entry and leaves the key and the value in its words 6 and 7, or answers false. */
GLECMA_KernelStatus glecma_kernel_cursor_next(GLECMA_KernelCall * call) {
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_WorkPoll poll = {collection_work, call, false};
  Step s = {call->args[0], GLECMA_NO_HANDLE, {0, 0, 0}, 0};
  GLECMA_Result r = glecma_handle_new(call->agent, GLECMA_FALSE, &call->result, &f);
  if (r == GLECMA_OK) {
    r = cursor_step(call, &s, &poll, &f);
  }
  if (r != GLECMA_OK) {
    return not_done(call, r, &poll, &f);
  }
  if (s.index != GLECMA_MAP_TABLE_NONE) {
    (void)glecma_slots_set(call->agent, s.cell, CURSOR_KEY, entry_word(call, &s, false));
    (void)glecma_slots_set(call->agent, s.cell, CURSOR_VALUE, entry_word(call, &s, true));
    cursor_keep(call, &s);
    (void)glecma_handle_set(call->agent, call->result, GLECMA_TRUE);
  }
  return GLECMA_KSTATUS_DONE;
}

/* CreateArrayFromList of a key and a value. */
static GLECMA_Result pair(GLECMA_Agent * agent, GLECMA_Handle key, GLECMA_Handle value, GLECMA_Handle * out) {
  GLECMA_Handle proto = GLECMA_NO_HANDLE;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Result r = intrinsic(agent, GLECMA_INTRINSIC_ARRAY_PROTOTYPE, &proto);
  if (r == GLECMA_OK) {
    r = glecma_array_create(agent, 0, proto, out, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &o, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_array_append(agent, *out, key, false, &o, NULL);
  }
  return r == GLECMA_OK ? glecma_array_append(agent, *out, value, false, &o, NULL) : r;
}

/* %MapIteratorPrototype%.next and %SetIteratorPrototype%.next: an iterator result object of the running realm. The iterator
 * moves once the object is made. */
static GLECMA_KernelStatus iterator_next(GLECMA_KernelCall * call, uint32_t which) {
  GLECMA_Agent * agent = call->agent;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  GLECMA_WorkPoll poll = {collection_work, call, false};
  GLECMA_Value cell = GLECMA_UNDEFINED;
  if (!glecma_islot_get(agent, operand(call, 0), collections[which].iterator_slot, &cell)) {
    return incompatible(call);
  }
  Step s = {GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, {0, 0, 0}, 0};
  GLECMA_Handle key = GLECMA_NO_HANDLE, value = GLECMA_NO_HANDLE, entry = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_handle_new(agent, cell, &s.cell, &f);
  if (r == GLECMA_OK) {
    r = cursor_step(call, &s, &poll, &f);
  }
  if (r != GLECMA_OK) {
    return not_done(call, r, &poll, &f);
  }
  const bool ended = s.index == GLECMA_MAP_TABLE_NONE;
  const uint32_t kind = (uint32_t)glecma_number_value(cursor_word(call, s.cell, CURSOR_KIND));
  r = glecma_handle_new(agent, ended ? GLECMA_UNDEFINED : entry_word(call, &s, kind == KIND_VALUES), &key, NULL);
  if (r == GLECMA_OK && !ended && kind == KIND_ENTRIES) {
    r = glecma_handle_new(agent, entry_word(call, &s, true), &value, NULL);
    if (r == GLECMA_OK) {
      r = pair(agent, key, value, &entry);
    }
    key = entry;
  }
  if (r == GLECMA_OK) {
    r = glecma_kernel_iterator_result(agent, key, ended, &call->result);
  }
  if (r != GLECMA_OK) {
    return refused(call, r);
  }
  if (!ended) {
    cursor_keep(call, &s);
  }
  return GLECMA_KSTATUS_DONE;
}

GLECMA_KernelStatus glecma_kernel_map_iterator_next(GLECMA_KernelCall * call) {
  return iterator_next(call, MAP);
}

GLECMA_KernelStatus glecma_kernel_set_iterator_next(GLECMA_KernelCall * call) {
  return iterator_next(call, SET);
}
