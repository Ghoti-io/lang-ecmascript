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

#include "env/env.h"

#include "agent/agent_internal.h"
#include "bigint/bigint.h"
#include "core/core_internal.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/function.h"
#include "object/host.h"
#include "object/object_internal.h"
#include "object/private.h"
#include "string/str.h"

#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/store.h>

#include <stddef.h>
#include <string.h>

/* ---- The cell --------------------------------------------------------------------------- */

// The words of an environment's cell, all traced. Which a kind uses:
//   declarative: outer, table, index.
//   function:    those, and A = this value, B = function object, C = new
//                target (undefined for none), D = home object (undefined for
//                none).
//   module:      those; an indirect binding keeps its target environment in
//                its value word.
//   object:      outer, A = the binding object.
//   global:      outer (always null), A = the object record, B = the
//                declarative record, C = the global this value.
enum { W_OUTER = 0, W_TABLE, W_INDEX, W_A, W_B, W_C, W_D, ENV_WORDS };

typedef struct {
  uint32_t kind;        ///< ::GLECMA_EnvKind.
  uint32_t this_status; ///< ::GLECMA_ThisStatus of a function record.
  uint32_t with_flag;   ///< An object record made for a `with` statement.
  uint32_t cap;         ///< Entries the table holds; a power of two, or zero.
  uint32_t used;        ///< Entries ever handed out, free ones included.
  uint32_t live;        ///< Entries in use.
  int32_t free_head;    ///< The first free entry, or -1.
  uint32_t marks;       ///< GLECMA_ENV_MARK_ bits.
  GLECMA_Value w[ENV_WORDS];
} EnvCell;

// An entry is four words of the table: the name (an atom, or the hole for a
// free entry), the value, the meta word and the cell.
enum { E_NAME = 0, E_VALUE, E_META, E_CELL, E_WORDS };

#define META_FLAGS_MASK 0xFFu
#define META_TARGET_SHIFT 8u

static GLECMA_Value num(int64_t i) {
  return glecma_number_from_int32((int32_t)i);
}

static int32_t unum(GLECMA_Value v) {
  return (int32_t)glecma_number_value(v);
}

static void env_trace(GRHEAP_Tracer * tracer, void * payload) {
  EnvCell * c = payload;
  for (unsigned i = 0; i < ENV_WORDS; i++) {
    grheap_trace_word(tracer, &c->w[i]);
  }
}

// A record holds value words and plain counters and no host pointer, so an
// image needs nothing named: the hooks write and read nothing. The words are
// re-traced by the heap's codec on restore like any other.
static GRHEAP_Result no_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result no_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

#define ENV_TYPE(var, name)                                                                                 \
  static const GRHEAP_Type var = GRHEAP_TYPE_INIT_CODEC(name, sizeof(EnvCell), env_trace, NULL, NULL,       \
      no_snapshot, no_restore, &glecma_value_codec)

ENV_TYPE(declarative_type, "lang-ecmascript declarative environment");
ENV_TYPE(function_type, "lang-ecmascript function environment");
ENV_TYPE(module_type, "lang-ecmascript module environment");
ENV_TYPE(object_type, "lang-ecmascript object environment");
ENV_TYPE(global_type, "lang-ecmascript global environment");

static const GRHEAP_Type * const kind_types[GLECMA_ENV_KIND_COUNT] = {
    [GLECMA_ENV_DECLARATIVE] = &declarative_type,
    [GLECMA_ENV_FUNCTION] = &function_type,
    [GLECMA_ENV_MODULE] = &module_type,
    [GLECMA_ENV_OBJECT] = &object_type,
    [GLECMA_ENV_GLOBAL] = &global_type,
};

static const char * const kind_names[GLECMA_ENV_KIND_COUNT] = {
    [GLECMA_ENV_DECLARATIVE] = "declarative",
    [GLECMA_ENV_FUNCTION] = "function",
    [GLECMA_ENV_MODULE] = "module",
    [GLECMA_ENV_OBJECT] = "object",
    [GLECMA_ENV_GLOBAL] = "global",
};

const char * glecma_env_kind_name(GLECMA_EnvKind kind) {
  return (unsigned)kind < GLECMA_ENV_KIND_COUNT ? kind_names[kind] : NULL;
}

const GRHEAP_Type * glecma_env_type(GLECMA_EnvKind kind) {
  return (unsigned)kind < GLECMA_ENV_KIND_COUNT ? kind_types[kind] : NULL;
}

/* ---- The private environment ----------------------------------------------------------- */

typedef struct {
  uint32_t count;
  uint32_t reserved;
  GLECMA_Value outer;
  GLECMA_Value names; ///< A slot array of private names, undefined-padded, or undefined.
} PrivateEnvCell;

static void private_trace(GRHEAP_Tracer * tracer, void * payload) {
  PrivateEnvCell * c = payload;
  grheap_trace_word(tracer, &c->outer);
  grheap_trace_word(tracer, &c->names);
}

static const GRHEAP_Type private_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript private environment",
    sizeof(PrivateEnvCell), private_trace, NULL, NULL, no_snapshot, no_restore, &glecma_value_codec);

const GRHEAP_Type * glecma_private_env_type(void) {
  return &private_type;
}

/* ---- Finding a cell ---------------------------------------------------------------------- */

static EnvCell * env_ptr(const GLECMA_Agent * agent, GLECMA_Value v, GLECMA_EnvKind * out_kind) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  const GRHEAP_Type * t = glecma_type_of(agent, cell);
  for (unsigned k = 0; k < GLECMA_ENV_KIND_COUNT; k++) {
    if (t == kind_types[k]) {
      if (out_kind != NULL) {
        *out_kind = (GLECMA_EnvKind)k;
      }
      return cell;
    }
  }
  return NULL;
}

static EnvCell * env_h(const GLECMA_Agent * agent, GLECMA_Handle h, GLECMA_EnvKind * out_kind) {
  GLECMA_Value v;
  if (glecma_handle_get(agent, h, &v) != GLECMA_OK) {
    return NULL;
  }
  return env_ptr(agent, v, out_kind);
}

bool glecma_value_is_env(const GLECMA_Agent * agent, GLECMA_Value v, GLECMA_EnvKind * out_kind) {
  return env_ptr(agent, v, out_kind) != NULL;
}

static PrivateEnvCell * private_ptr(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (!glecma_value_is_object(v)) {
    return NULL;
  }
  void * cell = glecma_value_cell(v);
  return glecma_type_of(agent, cell) == &private_type ? cell : NULL;
}

bool glecma_value_is_private_env(const GLECMA_Agent * agent, GLECMA_Value v) {
  return private_ptr(agent, v) != NULL;
}

/* ---- Refusals ------------------------------------------------------------------------------ */

static GLECMA_Result invalid(GLECMA_Failure * failure, const char * message) {
  return glecma_object_invalid(failure, message);
}

static GLECMA_Result limit_bindings(GLECMA_Failure * failure) {
  glecma_failure_set(failure, GLECMA_ERR_LIMIT,
      "The environment would have more bindings than the environment_bindings cap", NULL, "environment_bindings", 0,
      NULL);
  return GLECMA_ERR_LIMIT;
}

static GLECMA_Result begin(GLECMA_Agent * agent, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  if (agent == NULL || out == NULL) {
    return invalid(failure, "A NULL agent or outcome");
  }
  return glecma_outcome_prepare(agent, out, failure);
}

/* ---- Names and the table -------------------------------------------------------------------- */

// The atom of a name, in a new handle of the top scope.
static GLECMA_Result name_atom(GLECMA_Agent * agent, GLECMA_Handle name, GLECMA_Handle * out, GLECMA_Failure * failure) {
  GLECMA_Value v;
  if (glecma_handle_get(agent, name, &v) != GLECMA_OK || !glecma_value_is_string(v)) {
    return invalid(failure, "A binding name that is not a String");
  }
  return glecma_atom_from_string(agent, name, out, failure);
}

static void tstore(GLECMA_Agent * agent, GLECMA_Value array, uint32_t i, GLECMA_Value v) {
  uint32_t n = 0;
  GLECMA_Value * words = glecma_slots_value_words(array, &n);
  glecma_store(agent, glecma_value_cell(array), &words[i], v);
}

// The entry of the atom in the cell's table, or -1.
static int64_t find_entry(const GLECMA_Agent * agent, const EnvCell * c, GLECMA_Value atom) {
  if (c->cap == 0 || c->live == 0) {
    return -1;
  }
  uint32_t nt = 0, ni = 0;
  GLECMA_Value * t = glecma_slots_value_words(c->w[W_TABLE], &nt);
  GLECMA_Value * idx = glecma_slots_value_words(c->w[W_INDEX], &ni);
  uint32_t mask = ni - 1u;
  uint32_t h = glecma_key_hash(agent, atom);
  for (uint32_t i = 0; i <= mask; i++) {
    GLECMA_Value b = idx[(h + i) & mask];
    if (b == GLECMA_UNDEFINED) {
      return -1;
    }
    int32_t n = unum(b);
    if (n > 0 && t[(uint32_t)(n - 1) * E_WORDS + E_NAME] == atom) {
      return n - 1;
    }
  }
  return -1;
}

// Puts entry `e` (whose name is in the table) into the index.
static void index_insert(GLECMA_Agent * agent, EnvCell * c, uint32_t e) {
  uint32_t nt = 0, ni = 0;
  GLECMA_Value * t = glecma_slots_value_words(c->w[W_TABLE], &nt);
  glecma_slots_value_words(c->w[W_INDEX], &ni);
  uint32_t mask = ni - 1u;
  uint32_t h = glecma_key_hash(agent, t[e * E_WORDS + E_NAME]);
  GLECMA_Value * idx = glecma_slots_value_words(c->w[W_INDEX], &ni);
  for (uint32_t i = 0; i <= mask; i++) {
    uint32_t at = (h + i) & mask;
    if (idx[at] == GLECMA_UNDEFINED || unum(idx[at]) < 0) {
      tstore(agent, c->w[W_INDEX], at, num((int64_t)e + 1));
      return;
    }
  }
}

static void index_remove(GLECMA_Agent * agent, EnvCell * c, uint32_t e) {
  uint32_t nt = 0, ni = 0;
  GLECMA_Value * t = glecma_slots_value_words(c->w[W_TABLE], &nt);
  GLECMA_Value * idx = glecma_slots_value_words(c->w[W_INDEX], &ni);
  uint32_t mask = ni - 1u;
  uint32_t h = glecma_key_hash(agent, t[e * E_WORDS + E_NAME]);
  for (uint32_t i = 0; i <= mask; i++) {
    uint32_t at = (h + i) & mask;
    if (idx[at] == GLECMA_UNDEFINED) {
      return;
    }
    if (unum(idx[at]) == (int32_t)e + 1) {
      tstore(agent, c->w[W_INDEX], at, num(-1));
      return;
    }
  }
}

// Makes room: a table of twice the entries (eight at first), the old entries
// copied in order so every index stays what it was, and the index built
// again. A GC point; a refusal leaves the record as it was.
static GLECMA_Result table_grow(GLECMA_Agent * agent, GLECMA_Handle eh, GLECMA_Failure * failure) {
  EnvCell * c = env_h(agent, eh, NULL);
  uint32_t newcap = c->cap == 0 ? 8u : c->cap * 2u;
  if (newcap > (UINT32_C(1) << 24)) {
    return limit_bindings(failure);
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle nt = GLECMA_NO_HANDLE, ni = GLECMA_NO_HANDLE;
  if (c->cap == 0) {
    r = glecma_slots_new(agent, newcap * E_WORDS, &nt, failure);
  } else {
    GLECMA_Handle old;
    r = glecma_handle_new(agent, c->w[W_TABLE], &old, failure);
    if (r == GLECMA_OK) {
      r = glecma_slots_resize(agent, old, newcap * E_WORDS, &nt, failure);
    }
  }
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, newcap * 2u, &ni, failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  c = env_h(agent, eh, NULL);
  glecma_store(agent, c, &c->w[W_TABLE], glecma_hv(agent, nt));
  glecma_store(agent, c, &c->w[W_INDEX], glecma_hv(agent, ni));
  c->cap = newcap;
  uint32_t n = 0;
  GLECMA_Value * t = glecma_slots_value_words(c->w[W_TABLE], &n);
  for (uint32_t e = 0; e < c->used; e++) {
    if (t[e * E_WORDS + E_NAME] != GLECMA_HOLE) {
      index_insert(agent, c, e);
    }
  }
  (void)glecma_scope_close(agent);
  return GLECMA_OK;
}

// Adds a binding for the atom in `ah` with `meta` and the value in `vh` (no
// handle: the uninitialized sentinel). Nothing of the name may exist.
static GLECMA_Result add_binding(GLECMA_Agent * agent, GLECMA_Handle eh, GLECMA_Handle ah, uint32_t meta,
    GLECMA_Handle vh, uint32_t * out_entry, GLECMA_Failure * failure) {
  EnvCell * c = env_h(agent, eh, NULL);
  if ((uint64_t)c->live + 1u > agent->options[GLECMA_OPTION_ENVIRONMENT_BINDINGS]) {
    return limit_bindings(failure);
  }
  if (c->free_head < 0 && c->used == c->cap) {
    GLECMA_Result r = table_grow(agent, eh, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    c = env_h(agent, eh, NULL);
  }
  uint32_t e;
  uint32_t n = 0;
  GLECMA_Value * t = glecma_slots_value_words(c->w[W_TABLE], &n);
  if (c->free_head >= 0) {
    e = (uint32_t)c->free_head;
    c->free_head = unum(t[e * E_WORDS + E_VALUE]);
  } else {
    e = c->used++;
  }
  c->live++;
  tstore(agent, c->w[W_TABLE], e * E_WORDS + E_NAME, glecma_hv(agent, ah));
  tstore(agent, c->w[W_TABLE], e * E_WORDS + E_VALUE, vh == GLECMA_NO_HANDLE ? GLECMA_UNINITIALIZED : glecma_hv(agent, vh));
  tstore(agent, c->w[W_TABLE], e * E_WORDS + E_META, num(meta));
  tstore(agent, c->w[W_TABLE], e * E_WORDS + E_CELL, GLECMA_UNDEFINED);
  index_insert(agent, c, e);
  if (out_entry != NULL) {
    *out_entry = e;
  }
  return GLECMA_OK;
}

static void remove_binding(GLECMA_Agent * agent, EnvCell * c, uint32_t e) {
  index_remove(agent, c, e);
  tstore(agent, c->w[W_TABLE], e * E_WORDS + E_NAME, GLECMA_HOLE);
  tstore(agent, c->w[W_TABLE], e * E_WORDS + E_VALUE, num(c->free_head));
  tstore(agent, c->w[W_TABLE], e * E_WORDS + E_META, num(0));
  tstore(agent, c->w[W_TABLE], e * E_WORDS + E_CELL, GLECMA_UNDEFINED);
  c->free_head = (int32_t)e;
  c->live--;
}

static GLECMA_Value * entry_words(const EnvCell * c, uint32_t e) {
  uint32_t n = 0;
  return glecma_slots_value_words(c->w[W_TABLE], &n) + (size_t)e * E_WORDS;
}

static uint32_t entry_meta(const EnvCell * c, uint32_t e) {
  return (uint32_t)unum(entry_words(c, e)[E_META]);
}

/* ---- Making records -------------------------------------------------------------------- */

// Allocates a record of `kind` and fills its words from the handles (no
// handle: undefined; `outer` no handle: null).
static GLECMA_Result env_make(GLECMA_Agent * agent, GLECMA_EnvKind kind, GLECMA_Handle outer, GLECMA_Handle a,
    GLECMA_Handle b, GLECMA_Handle c3, GLECMA_Handle d, GLECMA_Handle * out_env, GLECMA_Failure * failure) {
  if (agent == NULL || out_env == NULL) {
    return invalid(failure, "A NULL agent or output");
  }
  GLECMA_Value ov;
  if (outer == GLECMA_NO_HANDLE) {
    ov = GLECMA_NULL;
  } else if (glecma_handle_get(agent, outer, &ov) != GLECMA_OK ||
             (ov != GLECMA_NULL && env_ptr(agent, ov, NULL) == NULL)) {
    return invalid(failure, "An outer that is neither an environment nor null");
  }
  GLECMA_Handle handle;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * raw = NULL;
  r = glecma_alloc(agent, kind_types[kind], sizeof(EnvCell), &raw, failure);
  if (r != GLECMA_OK) {
    glecma_handle_drop_last(agent); // the handle just made is the top of the top scope
    return r;
  }
  EnvCell * c = raw;
  c->kind = (uint32_t)kind;
  c->this_status = GLECMA_THIS_LEXICAL;
  c->with_flag = 0;
  c->cap = 0;
  c->used = 0;
  c->live = 0;
  c->free_head = -1;
  c->marks = 0;
  for (unsigned i = 0; i < ENV_WORDS; i++) {
    glecma_store(agent, c, &c->w[i], GLECMA_UNDEFINED);
  }
  // Every word is read after the allocation, which was the only GC point.
  glecma_store(agent, c, &c->w[W_OUTER], outer == GLECMA_NO_HANDLE ? GLECMA_NULL : glecma_hv(agent, outer));
  if (a != GLECMA_NO_HANDLE) {
    glecma_store(agent, c, &c->w[W_A], glecma_hv(agent, a));
  }
  if (b != GLECMA_NO_HANDLE) {
    glecma_store(agent, c, &c->w[W_B], glecma_hv(agent, b));
  }
  if (c3 != GLECMA_NO_HANDLE) {
    glecma_store(agent, c, &c->w[W_C], glecma_hv(agent, c3));
  }
  if (d != GLECMA_NO_HANDLE) {
    glecma_store(agent, c, &c->w[W_D], glecma_hv(agent, d));
  }
  (void)glecma_handle_set(agent, handle, glecma_value_from_cell(GLECMA_TAG_OBJECT, c));
  *out_env = handle;
  return GLECMA_OK;
}

GLECMA_Result glecma_env_new_declarative(GLECMA_Agent * agent, GLECMA_Handle outer, GLECMA_Handle * out_env,
    GLECMA_Failure * failure) {
  return env_make(agent, GLECMA_ENV_DECLARATIVE, outer, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE,
      GLECMA_NO_HANDLE, out_env, failure);
}

GLECMA_Result glecma_env_new_module(GLECMA_Agent * agent, GLECMA_Handle outer, GLECMA_Handle * out_env,
    GLECMA_Failure * failure) {
  return env_make(agent, GLECMA_ENV_MODULE, outer, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE,
      GLECMA_NO_HANDLE, out_env, failure);
}

GLECMA_Result glecma_env_new_function(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle new_target,
    bool lexical_this, GLECMA_Handle home, GLECMA_Handle outer, GLECMA_Handle * out_env, GLECMA_Failure * failure) {
  if (agent == NULL || out_env == NULL) {
    return invalid(failure, "A NULL agent or output");
  }
  GLECMA_Value f;
  if (glecma_handle_get(agent, function, &f) != GLECMA_OK || !glecma_value_is_object(f)) {
    return invalid(failure, "A function environment's function is not an object");
  }
  GLECMA_Result r = env_make(agent, GLECMA_ENV_FUNCTION, outer, GLECMA_NO_HANDLE, function, new_target, home,
      out_env, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  EnvCell * c = env_h(agent, *out_env, NULL);
  c->this_status = lexical_this ? GLECMA_THIS_LEXICAL : GLECMA_THIS_UNINITIALIZED;
  return GLECMA_OK;
}

GLECMA_Result glecma_env_new_object(GLECMA_Agent * agent, GLECMA_Handle binding_object, bool is_with, GLECMA_Handle outer,
    GLECMA_Handle * out_env, GLECMA_Failure * failure) {
  if (agent == NULL || out_env == NULL) {
    return invalid(failure, "A NULL agent or output");
  }
  GLECMA_Value b;
  if (glecma_handle_get(agent, binding_object, &b) != GLECMA_OK || !glecma_value_is_object(b)) {
    return invalid(failure, "An object environment's binding object is not an object");
  }
  GLECMA_Result r = env_make(agent, GLECMA_ENV_OBJECT, outer, binding_object, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE,
      GLECMA_NO_HANDLE, out_env, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  env_h(agent, *out_env, NULL)->with_flag = is_with ? 1u : 0u;
  return GLECMA_OK;
}

GLECMA_Result glecma_env_new_global(GLECMA_Agent * agent, GLECMA_Handle global_object, GLECMA_Handle this_value,
    GLECMA_Handle * out_env, GLECMA_Failure * failure) {
  if (agent == NULL || out_env == NULL) {
    return invalid(failure, "A NULL agent or output");
  }
  GLECMA_Value t;
  if (glecma_handle_get(agent, this_value, &t) != GLECMA_OK || !glecma_value_is_object(t)) {
    return invalid(failure, "A global this value that is not an object");
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle orec, drec, genv;
  r = glecma_env_new_object(agent, global_object, false, GLECMA_NO_HANDLE, &orec, failure);
  if (r == GLECMA_OK) {
    r = glecma_env_new_declarative(agent, GLECMA_NO_HANDLE, &drec, failure);
  }
  if (r == GLECMA_OK) {
    r = env_make(agent, GLECMA_ENV_GLOBAL, GLECMA_NO_HANDLE, orec, drec, this_value, GLECMA_NO_HANDLE, &genv,
        failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  r = glecma_scope_close_escape(agent, genv, out_env, failure);
  return r;
}

GLECMA_Value glecma_env_outer_word(const GLECMA_Agent * agent, GLECMA_Value env) {
  const EnvCell * c = env_ptr(agent, env, NULL);
  return c == NULL ? GLECMA_UNDEFINED : c->w[W_OUTER];
}

GLECMA_Result glecma_env_outer(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out_outer,
    GLECMA_Failure * failure) {
  const EnvCell * c = env_h(agent, env, NULL);
  if (c == NULL || out_outer == NULL) {
    return invalid(failure, "Not an environment, or a NULL output");
  }
  return glecma_handle_new(agent, c->w[W_OUTER], out_outer, failure);
}

/* ---- The declarative part ---------------------------------------------------------------- */

// The record that holds the bindings of `c`: itself, or a global record's
// declarative one. `*out` is a handle to it in the top scope.
static GLECMA_Result decl_handle(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out, GLECMA_EnvKind * kind,
    GLECMA_Failure * failure) {
  EnvCell * c = env_h(agent, env, kind);
  if (c == NULL) {
    return invalid(failure, "Not an environment");
  }
  if (*kind == GLECMA_ENV_GLOBAL) {
    return glecma_handle_new(agent, c->w[W_B], out, failure);
  }
  if (*kind == GLECMA_ENV_OBJECT) {
    return invalid(failure, "An object environment holds no bindings of its own");
  }
  *out = env;
  return GLECMA_OK;
}

static GLECMA_Result throw_reference_code(GLECMA_Agent * agent, GLECMA_Outcome * out, uint32_t code,
    GLECMA_Failure * failure) {
  return glecma_throw_code(agent, out, code, NULL, failure);
}

static void cell_hit(GLECMA_Agent * agent, EnvCell * c, uint32_t e, GLECMA_CellStore store) {
  GLECMA_Value * w = entry_words(c, e);
  if (glecma_value_is_object(w[E_CELL])) {
    glecma_cell_invalidate(agent, w[E_CELL], store);
    tstore(agent, c->w[W_TABLE], e * E_WORDS + E_CELL, GLECMA_UNDEFINED);
  }
}

// The entry of the atom in `ah` in the record in `dh`, or -1.
static int64_t decl_find(GLECMA_Agent * agent, GLECMA_Handle dh, GLECMA_Handle ah) {
  const EnvCell * c = env_h(agent, dh, NULL);
  return find_entry(agent, c, glecma_hv(agent, ah));
}

static GLECMA_Result decl_create(GLECMA_Agent * agent, GLECMA_Handle dh, GLECMA_Handle ah, uint32_t meta,
    GLECMA_Failure * failure) {
  if (decl_find(agent, dh, ah) >= 0) {
    return invalid(failure, "A binding the record already has");
  }
  return add_binding(agent, dh, ah, meta, GLECMA_NO_HANDLE, NULL, failure);
}

// Follows an indirect binding to the target's live slot: the environment and
// entry that hold the value. Returns false for a target not given yet.
static bool follow(const GLECMA_Agent * agent, EnvCell * c, uint32_t e, EnvCell ** out_c, uint32_t * out_e) {
  for (unsigned hops = 0; hops < 64; hops++) {
    uint32_t meta = entry_meta(c, e);
    if ((meta & GLECMA_BINDING_INDIRECT) == 0) {
      *out_c = c;
      *out_e = e;
      return true;
    }
    GLECMA_Value target = entry_words(c, e)[E_VALUE];
    EnvCell * tc = env_ptr(agent, target, NULL);
    if (tc == NULL) {
      return false;
    }
    c = tc;
    e = meta >> META_TARGET_SHIFT;
  }
  return false;
}

/* The two records a global environment is made of, or false for a word that is none. */
static bool global_records(const GLECMA_Agent * agent, GLECMA_Value env, EnvCell ** out_declarative,
    GLECMA_Value * out_binding_object) {
  GLECMA_EnvKind kind, inner;
  EnvCell * c = env_ptr(agent, env, &kind);
  if (c == NULL || kind != GLECMA_ENV_GLOBAL) {
    return false;
  }
  const EnvCell * object_record = env_ptr(agent, c->w[W_A], &inner);
  *out_declarative = env_ptr(agent, c->w[W_B], NULL);
  if (object_record == NULL || inner != GLECMA_ENV_OBJECT || *out_declarative == NULL) {
    return false;
  }
  *out_binding_object = object_record->w[W_A];
  return true;
}

bool glecma_env_fast_global_load(const GLECMA_Agent * agent, GLECMA_Value env, GLECMA_Value atom,
    GLECMA_Value * out_value) {
  EnvCell * d = NULL;
  GLECMA_Value object = GLECMA_UNDEFINED;
  if (agent->slow_paths_only || !global_records(agent, env, &d, &object)) {
    return false;
  }
  const int64_t e = find_entry(agent, d, atom);
  if (e >= 0) {
    const GLECMA_Value v = entry_words(d, (uint32_t)e)[E_VALUE];
    if ((entry_meta(d, (uint32_t)e) & GLECMA_BINDING_INDIRECT) != 0 || v == GLECMA_UNINITIALIZED) {
      return false;
    }
    *out_value = v;
    return true;
  }
  // A name no object on the global object's chain has is a ReferenceError or `undefined` to `typeof`: the general path's.
  bool found = false;
  return glecma_value_is_ordinary_object(agent, object) &&
      glecma_object_fast_lookup(agent, object, atom, out_value, &found) && found;
}

bool glecma_env_fast_global_store(GLECMA_Agent * agent, GLECMA_Value env, GLECMA_Value atom, GLECMA_Value value) {
  EnvCell * d = NULL;
  GLECMA_Value object = GLECMA_UNDEFINED;
  if (agent->slow_paths_only || !global_records(agent, env, &d, &object)) {
    return false;
  }
  const int64_t e = find_entry(agent, d, atom);
  if (e >= 0) {
    const uint32_t meta = entry_meta(d, (uint32_t)e);
    if ((meta & GLECMA_BINDING_INDIRECT) != 0 || (meta & GLECMA_BINDING_MUTABLE) == 0 ||
        entry_words(d, (uint32_t)e)[E_VALUE] == GLECMA_UNINITIALIZED) {
      return false;
    }
    cell_hit(agent, d, (uint32_t)e, GLECMA_CELL_STORE_GLOBAL_BINDING_BINDING_SET);
    tstore(agent, d->w[W_TABLE], (uint32_t)e * E_WORDS + E_VALUE, value);
    return true;
  }
  // The object record: an own writable data property of the global object, whose [[HasProperty]] is then true.
  return glecma_value_is_ordinary_object(agent, object) &&
      glecma_object_fast_set(agent, object, atom, value, object);
}

static GLECMA_Result decl_get(GLECMA_Agent * agent, GLECMA_Handle dh, GLECMA_Handle ah, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  EnvCell * c = env_h(agent, dh, NULL);
  int64_t e = find_entry(agent, c, glecma_hv(agent, ah));
  if (e < 0) {
    return invalid(failure, "A binding the record does not have");
  }
  EnvCell * vc = c;
  uint32_t ve = (uint32_t)e;
  if (!follow(agent, c, (uint32_t)e, &vc, &ve)) {
    return throw_reference_code(agent, out, GLECMA_ERROR_CODE_IMPORT_NOT_LINKED, failure);
  }
  GLECMA_Value v = entry_words(vc, ve)[E_VALUE];
  if (v == GLECMA_UNINITIALIZED) {
    return throw_reference_code(agent, out, GLECMA_ERROR_CODE_BINDING_NOT_INITIALIZED, failure);
  }
  return glecma_done_value(agent, out, v, failure);
}

static GLECMA_Result decl_set(GLECMA_Agent * agent, GLECMA_Handle dh, GLECMA_Handle ah, GLECMA_Handle vh, bool strict,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  EnvCell * c = env_h(agent, dh, NULL);
  int64_t e = find_entry(agent, c, glecma_hv(agent, ah));
  if (e < 0) {
    // Step 1: a binding that is missing.
    if (strict) {
      return throw_reference_code(agent, out, GLECMA_ERROR_CODE_ASSIGN_NO_BINDING, failure);
    }
    GLECMA_Result r = add_binding(agent, dh, ah, GLECMA_BINDING_MUTABLE | GLECMA_BINDING_DELETABLE, vh, NULL, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    return glecma_done_boolean(out, true, failure);
  }
  uint32_t meta = entry_meta(c, (uint32_t)e);
  GLECMA_Value * w = entry_words(c, (uint32_t)e);
  if ((meta & GLECMA_BINDING_STRICT) != 0) {
    strict = true;
  }
  if (w[E_VALUE] == GLECMA_UNINITIALIZED && (meta & GLECMA_BINDING_INDIRECT) == 0) {
    return throw_reference_code(agent, out, GLECMA_ERROR_CODE_ASSIGN_NOT_INITIALIZED, failure);
  }
  if ((meta & GLECMA_BINDING_MUTABLE) != 0) {
    cell_hit(agent, c, (uint32_t)e, GLECMA_CELL_STORE_GLOBAL_BINDING_BINDING_SET);
    tstore(agent, c->w[W_TABLE], (uint32_t)e * E_WORDS + E_VALUE, glecma_hv(agent, vh));
  } else if (strict) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_CONSTANT_ASSIGNMENT_ANONYMOUS, NULL, failure);
  }
  return glecma_done_boolean(out, true, failure);
}

static GLECMA_Result decl_delete(GLECMA_Agent * agent, GLECMA_Handle dh, GLECMA_Handle ah, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  EnvCell * c = env_h(agent, dh, NULL);
  int64_t e = find_entry(agent, c, glecma_hv(agent, ah));
  if (e < 0) {
    return invalid(failure, "A binding the record does not have");
  }
  if ((entry_meta(c, (uint32_t)e) & GLECMA_BINDING_DELETABLE) == 0) {
    return glecma_done_boolean(out, false, failure);
  }
  cell_hit(agent, c, (uint32_t)e, GLECMA_CELL_STORE_GLOBAL_BINDING_BINDING_DELETED);
  remove_binding(agent, c, (uint32_t)e);
  return glecma_done_boolean(out, true, failure);
}

/* ---- The object part: stage machines ------------------------------------------------------ */



// An operation's sub-step that did not complete in C becomes the operation's
// THREW, or the routine that resumes it at `stage` with `carry`.
static GLECMA_Result resume_at(GLECMA_Agent * agent, const GLECMA_Outcome * sub, GLECMA_Outcome * out, GLECMA_Handle env,
    GLECMA_EnvOp op, GLECMA_Handle name, GLECMA_Handle value, bool flag, uint32_t stage, GLECMA_Handle carry,
    GLECMA_Failure * failure) {
  if (sub->completion == GLECMA_THREW) {
    out->completion = GLECMA_THREW;
    out->routine = GLECMA_ROUTINE_NONE;
    return GLECMA_OK;
  }
  GLECMA_Handle hs[7] = {env, GLECMA_NO_HANDLE, name, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, carry};
  GLECMA_Value im[7] = {GLECMA_UNDEFINED, num(op), GLECMA_UNDEFINED, GLECMA_UNDEFINED, glecma_value_from_bool(flag),
      num(stage), GLECMA_UNDEFINED};
  return glecma_delegate_routine(agent, out, GLECMA_ROUTINE_ENV_OP, 7, hs, im, failure);
}

static bool truthy(const GLECMA_Agent * agent, GLECMA_Value v) {
  if (v == GLECMA_UNDEFINED || v == GLECMA_NULL || v == GLECMA_FALSE) {
    return false;
  }
  if (glecma_value_is_number(v)) {
    double d = glecma_number_value(v);
    return d != 0.0 && d == d;
  }
  if (glecma_value_is_string(v)) {
    return glecma_string_value_length(v) != 0;
  }
  if (glecma_value_is_bigint(v)) {
    return glecma_bigint_value_sign(v) != 0;
  }
  return !glecma_value_is_htmldda(agent, v); // Annex B.3.6
}

static GLECMA_Outcome fresh(void) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  return o;
}

// The binding object of the object record `env` (itself, or a global
// record's object record), in a new handle.
static GLECMA_Result binding_object(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out_bo, bool * out_with,
    GLECMA_Failure * failure) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL) {
    return invalid(failure, "Not an environment");
  }
  if (kind == GLECMA_ENV_GLOBAL) {
    c = env_ptr(agent, c->w[W_A], &kind);
  }
  if (c == NULL || kind != GLECMA_ENV_OBJECT) {
    return invalid(failure, "Not an object or global environment");
  }
  *out_with = c->with_flag != 0;
  return glecma_handle_new(agent, c->w[W_A], out_bo, failure);
}

#define UNUSED_ARGS (void)0

// Runs the operation `op` of the object record or global record `env`, one
// object operation after another, each in its own block. The first
// sub-operation that delegates makes the rest of the operation a
// ::GLECMA_ROUTINE_ENV_OP naming the stage it stopped at: the routine's
// performer (the interpreter) runs the remainder from that stage, so no stage
// is entered here but the first. Every stage before the delegating one was a
// read with no effect or an effect already made, and `carry` of the routine
// holds the one value a later stage needs. The caller opened a scope.
static GLECMA_Result run_op(GLECMA_Agent * agent, GLECMA_EnvOp op, GLECMA_Handle env, GLECMA_Handle name, GLECMA_Handle value,
    bool flag, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Handle bo;
  bool with;
  GLECMA_Result r = binding_object(agent, env, &bo, &with, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Outcome sub = fresh();
#define DELEGATED(st, cr) return resume_at(agent, &sub, out, env, op, name, value, flag, (st), (cr), failure)
  switch (op) {
    case GLECMA_ENV_OP_OBJ_HAS: {
      {
        r = glecma_op_has_property(agent, bo, name, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(0, GLECMA_NO_HANDLE);
        }
        if (!sub.boolean) {
          return glecma_done_boolean(out, false, failure);
        }
        if (!with) {
          return glecma_done_boolean(out, true, failure);
        }
      }
      GLECMA_Handle unscopables_key, unscopables;
      {
        r = glecma_symbol_well_known(agent, GLECMA_WELL_KNOWN_UNSCOPABLES, &unscopables_key, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        sub = fresh();
        r = glecma_op_get(agent, bo, unscopables_key, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(1, GLECMA_NO_HANDLE);
        }
        unscopables = sub.value;
      }
      if (!glecma_value_is_object(glecma_hv(agent, unscopables))) {
        return glecma_done_boolean(out, true, failure);
      }
      sub = fresh();
      r = glecma_op_get(agent, unscopables, name, &sub, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      if (sub.completion != GLECMA_DONE) {
        DELEGATED(2, unscopables);
      }
      return glecma_done_boolean(out, !truthy(agent, glecma_hv(agent, sub.value)), failure);
    }
    case GLECMA_ENV_OP_OBJ_SET: {
      {
        r = glecma_op_has_property(agent, bo, name, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(0, GLECMA_NO_HANDLE);
        }
        if (!sub.boolean && flag) {
          return throw_reference_code(agent, out, GLECMA_ERROR_CODE_ASSIGN_NO_BINDING, failure);
        }
        sub = fresh();
      }
      r = glecma_op_set(agent, bo, name, value, flag, &sub, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      if (sub.completion != GLECMA_DONE) {
        DELEGATED(1, GLECMA_NO_HANDLE);
      }
      return glecma_done_boolean(out, true, failure);
    }
    case GLECMA_ENV_OP_OBJ_GET: {
      {
        r = glecma_op_has_property(agent, bo, name, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(0, GLECMA_NO_HANDLE);
        }
        if (!sub.boolean) {
          if (!flag) {
            return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
          }
          return throw_reference_code(agent, out, GLECMA_ERROR_CODE_BINDING_MISSING, failure);
        }
        sub = fresh();
      }
      r = glecma_op_get(agent, bo, name, &sub, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      if (sub.completion != GLECMA_DONE) {
        DELEGATED(1, GLECMA_NO_HANDLE);
      }
      return glecma_done_value(agent, out, glecma_hv(agent, sub.value), failure);
    }
    case GLECMA_ENV_OP_OBJ_DELETE: {
      r = glecma_obj_delete(agent, bo, name, &sub, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      if (sub.completion != GLECMA_DONE) {
        DELEGATED(0, GLECMA_NO_HANDLE);
      }
      return glecma_done_boolean(out, sub.boolean, failure);
    }
    case GLECMA_ENV_OP_OBJ_CREATE_MUTABLE: {
      GLECMA_Handle undef;
      r = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                         GLECMA_DESC_CONFIGURABLE,
          true, true, flag, undef, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
      r = glecma_op_define_property_or_throw(agent, bo, name, &d, &sub, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      if (sub.completion != GLECMA_DONE) {
        DELEGATED(0, GLECMA_NO_HANDLE);
      }
      return glecma_done_boolean(out, true, failure);
    }
    case GLECMA_ENV_OP_GLOBAL_DELETE: {
      {
        r = glecma_op_has_own_property(agent, bo, name, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(0, GLECMA_NO_HANDLE);
        }
        if (!sub.boolean) {
          return glecma_done_boolean(out, true, failure);
        }
        sub = fresh();
      }
      r = glecma_obj_delete(agent, bo, name, &sub, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      if (sub.completion != GLECMA_DONE) {
        DELEGATED(1, GLECMA_NO_HANDLE);
      }
      return glecma_done_boolean(out, sub.boolean, failure);
    }
    case GLECMA_ENV_OP_GLOBAL_HAS_RESTRICTED:
    case GLECMA_ENV_OP_GLOBAL_CAN_FUNCTION: {
      GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
      {
        r = glecma_desc_prepare(agent, &d, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        r = glecma_obj_get_own_property(agent, bo, name, &d, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(0, GLECMA_NO_HANDLE);
        }
        if (op == GLECMA_ENV_OP_GLOBAL_HAS_RESTRICTED) {
          return glecma_done_boolean(out, sub.boolean && !d.configurable, failure);
        }
        if (sub.boolean) {
          bool ok = d.configurable ||
                    ((d.fields & (GLECMA_DESC_GET | GLECMA_DESC_SET)) == 0 && d.writable && d.enumerable);
          return glecma_done_boolean(out, ok, failure);
        }
      }
      sub = fresh();
      r = glecma_obj_is_extensible(agent, bo, &sub, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      if (sub.completion != GLECMA_DONE) {
        DELEGATED(1, GLECMA_NO_HANDLE);
      }
      return glecma_done_boolean(out, sub.boolean, failure);
    }
    case GLECMA_ENV_OP_GLOBAL_CAN_VAR: {
      {
        r = glecma_op_has_own_property(agent, bo, name, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(0, GLECMA_NO_HANDLE);
        }
        if (sub.boolean) {
          return glecma_done_boolean(out, true, failure);
        }
        sub = fresh();
      }
      r = glecma_obj_is_extensible(agent, bo, &sub, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      if (sub.completion != GLECMA_DONE) {
        DELEGATED(1, GLECMA_NO_HANDLE);
      }
      return glecma_done_boolean(out, sub.boolean, failure);
    }
    case GLECMA_ENV_OP_GLOBAL_CREATE_VAR: {
      bool has = false;
      {
        r = glecma_op_has_own_property(agent, bo, name, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(0, GLECMA_NO_HANDLE);
        }
        has = sub.boolean;
        sub = fresh();
      }
      {
        r = glecma_obj_is_extensible(agent, bo, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          GLECMA_Handle hc;
          r = glecma_handle_new(agent, glecma_value_from_bool(has), &hc, failure);
          if (r != GLECMA_OK) {
            return r;
          }
          DELEGATED(1, hc);
        }
        if (has || !sub.boolean) {
          return glecma_done_boolean(out, true, failure);
        }
        sub = fresh();
      }
      {
        GLECMA_Handle undef;
        r = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                           GLECMA_DESC_CONFIGURABLE,
            true, true, flag, undef, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
        r = glecma_op_define_property_or_throw(agent, bo, name, &d, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(2, GLECMA_NO_HANDLE);
        }
        sub = fresh();
      }
      {
        // ObjRec.InitializeBinding(N, undefined): SetMutableBinding(N, undefined, false).
        r = glecma_op_has_property(agent, bo, name, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(3, GLECMA_NO_HANDLE);
        }
        sub = fresh();
      }
      GLECMA_Handle undef2;
      r = glecma_handle_new(agent, GLECMA_UNDEFINED, &undef2, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      r = glecma_op_set(agent, bo, name, undef2, false, &sub, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      if (sub.completion != GLECMA_DONE) {
        DELEGATED(4, GLECMA_NO_HANDLE);
      }
      return glecma_done_boolean(out, true, failure);
    }
    case GLECMA_ENV_OP_GLOBAL_CREATE_FUNCTION: {
      bool full = false;
      {
        GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
        r = glecma_desc_prepare(agent, &d, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        r = glecma_obj_get_own_property(agent, bo, name, &d, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          DELEGATED(0, GLECMA_NO_HANDLE);
        }
        full = !sub.boolean || d.configurable;
        sub = fresh();
      }
      {
        GLECMA_PropertyDescriptor d = {full ? (GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                                  GLECMA_DESC_CONFIGURABLE)
                                            : GLECMA_DESC_VALUE,
            true, true, flag, value, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
        r = glecma_op_define_property_or_throw(agent, bo, name, &d, &sub, failure);
        if (r != GLECMA_OK) {
          return r;
        }
        if (sub.completion != GLECMA_DONE) {
          GLECMA_Handle fc;
          r = glecma_handle_new(agent, glecma_value_from_bool(full), &fc, failure);
          if (r != GLECMA_OK) {
            return r;
          }
          DELEGATED(1, fc);
        }
        sub = fresh();
      }
      r = glecma_op_set(agent, bo, name, value, false, &sub, failure);
      if (r != GLECMA_OK) {
        return r;
      }
      if (sub.completion != GLECMA_DONE) {
        DELEGATED(2, GLECMA_NO_HANDLE);
      }
      return glecma_done_boolean(out, true, failure);
    }
    default:
      return invalid(failure, "An unknown environment operation");
  }
#undef DELEGATED
}

// Opens a scope around run_op and closes it; the outcome's handles were made
// before it, in the caller's.
static GLECMA_Result run_scoped(GLECMA_Agent * agent, GLECMA_EnvOp op, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Handle value, bool flag, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    r = run_op(agent, op, env, an, value, flag, out, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_env_binding_object(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out_object, bool * out_with,
    GLECMA_Failure * failure) {
  bool with = false;
  if (out_object == NULL) {
    return invalid(failure, "A NULL output");
  }
  GLECMA_Result r = binding_object(agent, env, out_object, out_with == NULL ? &with : out_with, failure);
  return r;
}

/* ---- The operations ---------------------------------------------------------------------- */

// The kind of the record an operation names: the global record's operations
// choose the declarative record for a name it has.
static GLECMA_Result kind_of(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_EnvKind * kind, GLECMA_Failure * failure) {
  if (env_h(agent, env, kind) == NULL) {
    return invalid(failure, "Not an environment");
  }
  return GLECMA_OK;
}

GLECMA_Result glecma_env_has_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  r = kind_of(agent, env, &kind, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (kind == GLECMA_ENV_OBJECT) {
    return run_scoped(agent, GLECMA_ENV_OP_OBJ_HAS, env, name, GLECMA_NO_HANDLE, false, out, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an, dh;
  GLECMA_EnvKind k2;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    r = decl_handle(agent, env, &dh, &k2, failure);
  }
  if (r == GLECMA_OK) {
    bool has = decl_find(agent, dh, an) >= 0;
    if (has || kind != GLECMA_ENV_GLOBAL) {
      r = glecma_done_boolean(out, has, failure);
    } else {
      GLECMA_Handle orec;
      r = glecma_handle_new(agent, env_h(agent, env, NULL)->w[W_A], &orec, failure);
      if (r == GLECMA_OK) {
        r = run_op(agent, GLECMA_ENV_OP_OBJ_HAS, orec, an, GLECMA_NO_HANDLE, false, out, failure);
      }
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

// The shared body of the operations that act on a declarative-like record or
// forward to an object record: picks the part and calls `decl` or `forward`.
typedef GLECMA_Result (*DeclFn)(GLECMA_Agent *, GLECMA_Handle dh, GLECMA_Handle ah, GLECMA_Handle vh, bool flag,
    GLECMA_Outcome *, GLECMA_Failure *);

static GLECMA_Result op_create_mutable(GLECMA_Agent * agent, GLECMA_Handle dh, GLECMA_Handle ah, GLECMA_Handle vh,
    bool flag, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)vh;
  GLECMA_Result r = decl_create(agent, dh, ah, GLECMA_BINDING_MUTABLE | (flag ? GLECMA_BINDING_DELETABLE : 0u), failure);
  return r != GLECMA_OK ? r : glecma_done_boolean(out, true, failure);
}

GLECMA_Result glecma_env_create_mutable_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    bool deletable, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  r = kind_of(agent, env, &kind, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (kind == GLECMA_ENV_OBJECT) {
    return run_scoped(agent, GLECMA_ENV_OP_OBJ_CREATE_MUTABLE, env, name, GLECMA_NO_HANDLE, deletable, out, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an, dh;
  GLECMA_EnvKind k2;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    r = decl_handle(agent, env, &dh, &k2, failure);
  }
  if (r == GLECMA_OK) {
    if (kind == GLECMA_ENV_GLOBAL && decl_find(agent, dh, an) >= 0) {
      r = glecma_throw_code(agent, out, GLECMA_ERROR_CODE_ALREADY_DECLARED, NULL, failure);
    } else {
      r = op_create_mutable(agent, dh, an, GLECMA_NO_HANDLE, deletable, out, failure);
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_env_create_lexical_bindings(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle names,
    GLECMA_Failure * failure) {
  uint32_t n = 0;
  GLECMA_Result r = glecma_slots_length(agent, names, &n);
  if (r != GLECMA_OK) {
    return invalid(failure, "The names are no slot array");
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle dh, name;
  GLECMA_EnvKind kind;
  r = decl_handle(agent, env, &dh, &kind, failure);
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &name, failure);
  }
  // Room for them all first: from there on nothing can be refused.
  if (r == GLECMA_OK && (uint64_t)env_h(agent, dh, NULL)->live + n / 2u > agent->options[GLECMA_OPTION_ENVIRONMENT_BINDINGS]) {
    r = limit_bindings(failure);
  }
  while (r == GLECMA_OK && env_h(agent, dh, NULL)->cap - env_h(agent, dh, NULL)->used < n / 2u) {
    r = table_grow(agent, dh, failure);
  }
  for (uint32_t i = 0; r == GLECMA_OK && i + 1u < n; i += 2u) {
    GLECMA_Value atom = GLECMA_UNDEFINED, constant = GLECMA_UNDEFINED;
    (void)glecma_slots_get(agent, names, i, &atom);
    (void)glecma_slots_get(agent, names, i + 1u, &constant);
    (void)glecma_handle_set(agent, name, atom);
    r = decl_create(agent, dh, name, constant == GLECMA_TRUE ? GLECMA_BINDING_STRICT : GLECMA_BINDING_MUTABLE, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_env_create_immutable_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    bool strict, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  r = kind_of(agent, env, &kind, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (kind == GLECMA_ENV_OBJECT) {
    return invalid(failure, "CreateImmutableBinding of an object environment is never used");
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an, dh;
  GLECMA_EnvKind k2;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    r = decl_handle(agent, env, &dh, &k2, failure);
  }
  if (r == GLECMA_OK) {
    if (kind == GLECMA_ENV_GLOBAL && decl_find(agent, dh, an) >= 0) {
      r = glecma_throw_code(agent, out, GLECMA_ERROR_CODE_ALREADY_DECLARED, NULL, failure);
    } else {
      r = decl_create(agent, dh, an, strict ? GLECMA_BINDING_STRICT : 0u, failure);
      if (r == GLECMA_OK) {
        r = glecma_done_boolean(out, true, failure);
      }
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_env_initialize_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Handle value, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  r = kind_of(agent, env, &kind, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (kind == GLECMA_ENV_OBJECT) {
    return run_scoped(agent, GLECMA_ENV_OP_OBJ_SET, env, name, value, false, out, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an, dh;
  GLECMA_EnvKind k2;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    r = decl_handle(agent, env, &dh, &k2, failure);
  }
  if (r == GLECMA_OK) {
    EnvCell * c = env_h(agent, dh, NULL);
    int64_t e = find_entry(agent, c, glecma_hv(agent, an));
    if (e >= 0) {
      if (entry_words(c, (uint32_t)e)[E_VALUE] != GLECMA_UNINITIALIZED ||
          (entry_meta(c, (uint32_t)e) & GLECMA_BINDING_INDIRECT) != 0) {
        r = invalid(failure, "A binding that is not uninitialized");
      } else {
        tstore(agent, c->w[W_TABLE], (uint32_t)e * E_WORDS + E_VALUE, glecma_hv(agent, value));
        r = glecma_done_boolean(out, true, failure);
      }
    } else if (kind == GLECMA_ENV_GLOBAL) {
      GLECMA_Handle orec;
      r = glecma_handle_new(agent, env_h(agent, env, NULL)->w[W_A], &orec, failure);
      if (r == GLECMA_OK) {
        r = run_op(agent, GLECMA_ENV_OP_OBJ_SET, orec, an, value, false, out, failure);
      }
    } else {
      r = invalid(failure, "A binding the record does not have");
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_env_set_mutable_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Handle value, bool strict, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  r = kind_of(agent, env, &kind, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (kind == GLECMA_ENV_OBJECT) {
    return run_scoped(agent, GLECMA_ENV_OP_OBJ_SET, env, name, value, strict, out, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an, dh;
  GLECMA_EnvKind k2;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    r = decl_handle(agent, env, &dh, &k2, failure);
  }
  if (r == GLECMA_OK) {
    if (kind == GLECMA_ENV_GLOBAL && decl_find(agent, dh, an) < 0) {
      GLECMA_Handle orec;
      r = glecma_handle_new(agent, env_h(agent, env, NULL)->w[W_A], &orec, failure);
      if (r == GLECMA_OK) {
        r = run_op(agent, GLECMA_ENV_OP_OBJ_SET, orec, an, value, strict, out, failure);
      }
    } else {
      r = decl_set(agent, dh, an, value, strict, out, failure);
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_env_get_binding_value(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name, bool strict,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  r = kind_of(agent, env, &kind, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (kind == GLECMA_ENV_OBJECT) {
    return run_scoped(agent, GLECMA_ENV_OP_OBJ_GET, env, name, GLECMA_NO_HANDLE, strict, out, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an, dh;
  GLECMA_EnvKind k2;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    r = decl_handle(agent, env, &dh, &k2, failure);
  }
  if (r == GLECMA_OK) {
    if (kind == GLECMA_ENV_GLOBAL && decl_find(agent, dh, an) < 0) {
      GLECMA_Handle orec;
      r = glecma_handle_new(agent, env_h(agent, env, NULL)->w[W_A], &orec, failure);
      if (r == GLECMA_OK) {
        r = run_op(agent, GLECMA_ENV_OP_OBJ_GET, orec, an, GLECMA_NO_HANDLE, strict, out, failure);
      }
    } else {
      r = decl_get(agent, dh, an, out, failure);
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_env_delete_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  r = kind_of(agent, env, &kind, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (kind == GLECMA_ENV_MODULE) {
    return invalid(failure, "DeleteBinding of a module environment is never used");
  }
  if (kind == GLECMA_ENV_OBJECT) {
    return run_scoped(agent, GLECMA_ENV_OP_OBJ_DELETE, env, name, GLECMA_NO_HANDLE, false, out, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an, dh;
  GLECMA_EnvKind k2;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    r = decl_handle(agent, env, &dh, &k2, failure);
  }
  if (r == GLECMA_OK) {
    if (kind == GLECMA_ENV_GLOBAL && decl_find(agent, dh, an) < 0) {
      r = run_op(agent, GLECMA_ENV_OP_GLOBAL_DELETE, env, an, GLECMA_NO_HANDLE, false, out, failure);
    } else {
      r = decl_delete(agent, dh, an, out, failure);
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_env_has_this_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL) {
    return invalid(failure, "Not an environment");
  }
  bool has = kind == GLECMA_ENV_GLOBAL || kind == GLECMA_ENV_MODULE ||
             (kind == GLECMA_ENV_FUNCTION && c->this_status != GLECMA_THIS_LEXICAL);
  return glecma_done_boolean(out, has, failure);
}

GLECMA_Result glecma_env_has_super_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL) {
    return invalid(failure, "Not an environment");
  }
  bool has = kind == GLECMA_ENV_FUNCTION && c->this_status != GLECMA_THIS_LEXICAL && c->w[W_D] != GLECMA_UNDEFINED;
  return glecma_done_boolean(out, has, failure);
}

GLECMA_Result glecma_env_with_base_object(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL) {
    return invalid(failure, "Not an environment");
  }
  GLECMA_Value v = kind == GLECMA_ENV_OBJECT && c->with_flag != 0 ? c->w[W_A] : GLECMA_UNDEFINED;
  return glecma_done_value(agent, out, v, failure);
}

GLECMA_Result glecma_env_get_this_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL) {
    return invalid(failure, "Not an environment");
  }
  switch (kind) {
    case GLECMA_ENV_GLOBAL:
      return glecma_done_value(agent, out, c->w[W_C], failure);
    case GLECMA_ENV_MODULE:
      return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
    case GLECMA_ENV_FUNCTION:
      if (c->this_status == GLECMA_THIS_LEXICAL) {
        return invalid(failure, "GetThisBinding of a function environment whose this is lexical");
      }
      if (c->this_status == GLECMA_THIS_UNINITIALIZED) {
        return throw_reference_code(agent, out, GLECMA_ERROR_CODE_THIS_BEFORE_SUPER, failure);
      }
      return glecma_done_value(agent, out, c->w[W_A], failure);
    default:
      return invalid(failure, "GetThisBinding of this kind is never used");
  }
}

/* ---- Function environments ------------------------------------------------------------- */

GLECMA_Result glecma_env_bind_this_value(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle value,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL || kind != GLECMA_ENV_FUNCTION || c->this_status == GLECMA_THIS_LEXICAL) {
    return invalid(failure, "BindThisValue of a record that is not a function environment with its own this");
  }
  if (c->this_status == GLECMA_THIS_INITIALIZED) {
    return throw_reference_code(agent, out, GLECMA_ERROR_CODE_SUPER_CALLED_TWICE, failure);
  }
  glecma_store(agent, c, &c->w[W_A], glecma_hv(agent, value));
  c->this_status = GLECMA_THIS_INITIALIZED;
  return glecma_done_boolean(out, true, failure);
}

GLECMA_Result glecma_env_get_super_base(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL || kind != GLECMA_ENV_FUNCTION) {
    return invalid(failure, "GetSuperBase of a record that is not a function environment");
  }
  if (c->w[W_D] == GLECMA_UNDEFINED) {
    return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle home;
  r = glecma_handle_new(agent, c->w[W_D], &home, failure);
  if (r == GLECMA_OK) {
    // ! home.[[GetPrototypeOf]](): a tail, passed up unchanged.
    r = glecma_obj_get_prototype_of(agent, home, out, failure);
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_env_function_object(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out_function,
    GLECMA_Failure * failure) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL || kind != GLECMA_ENV_FUNCTION || out_function == NULL) {
    return invalid(failure, "Not a function environment, or a NULL output");
  }
  return glecma_handle_new(agent, c->w[W_B], out_function, failure);
}

GLECMA_Result glecma_env_new_target(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out_new_target,
    GLECMA_Failure * failure) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL || kind != GLECMA_ENV_FUNCTION || out_new_target == NULL) {
    return invalid(failure, "Not a function environment, or a NULL output");
  }
  return glecma_handle_new(agent, c->w[W_C], out_new_target, failure);
}

GLECMA_ThisStatus glecma_env_this_status(const GLECMA_Agent * agent, GLECMA_Handle env) {
  GLECMA_EnvKind kind;
  const EnvCell * c = env_h(agent, env, &kind);
  return c != NULL && kind == GLECMA_ENV_FUNCTION ? (GLECMA_ThisStatus)c->this_status : GLECMA_THIS_LEXICAL;
}

/* ---- Module environments --------------------------------------------------------------- */

static GLECMA_Result set_import(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t entry, GLECMA_Handle target,
    GLECMA_Handle target_name, GLECMA_Failure * failure) {
  GLECMA_EnvKind tk;
  EnvCell * tc = env_h(agent, target, &tk);
  if (tc == NULL || tk != GLECMA_ENV_MODULE) {
    return invalid(failure, "An import target that is not a module environment");
  }
  int64_t te = find_entry(agent, tc, glecma_hv(agent, target_name));
  if (te < 0) {
    return invalid(failure, "An import target without a direct binding of that name");
  }
  EnvCell * c = env_h(agent, env, NULL);
  uint32_t meta = GLECMA_BINDING_INDIRECT | GLECMA_BINDING_STRICT | ((uint32_t)te << META_TARGET_SHIFT);
  tstore(agent, c->w[W_TABLE], entry * E_WORDS + E_VALUE, glecma_hv(agent, target));
  tstore(agent, c->w[W_TABLE], entry * E_WORDS + E_META, num(meta));
  return GLECMA_OK;
}

GLECMA_Result glecma_env_create_import_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Handle target, GLECMA_Handle target_name, GLECMA_Failure * failure) {
  GLECMA_EnvKind kind;
  if (agent == NULL || env_h(agent, env, &kind) == NULL || kind != GLECMA_ENV_MODULE) {
    return invalid(failure, "Not a module environment");
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an, tn = GLECMA_NO_HANDLE;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK && target != GLECMA_NO_HANDLE) {
    r = name_atom(agent, target_name, &tn, failure);
  }
  if (r == GLECMA_OK && decl_find(agent, env, an) >= 0) {
    r = invalid(failure, "A binding the record already has");
  }
  uint32_t e = 0;
  if (r == GLECMA_OK) {
    r = add_binding(agent, env, an, GLECMA_BINDING_INDIRECT | GLECMA_BINDING_STRICT, GLECMA_NO_HANDLE, &e, failure);
  }
  if (r == GLECMA_OK) {
    // An import is initialized: its value word is the target, or undefined
    // until one is given.
    EnvCell * c = env_h(agent, env, NULL);
    tstore(agent, c->w[W_TABLE], e * E_WORDS + E_VALUE, GLECMA_UNDEFINED);
    if (target != GLECMA_NO_HANDLE) {
      r = set_import(agent, env, e, target, tn, failure);
      if (r != GLECMA_OK) {
        remove_binding(agent, env_h(agent, env, NULL), e);
      }
    }
  }
  (void)glecma_scope_close(agent);
  return r;
}

/* ---- Global environments ---------------------------------------------------------------- */

GLECMA_Result glecma_env_global_object_record(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out_record,
    GLECMA_Failure * failure) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL || kind != GLECMA_ENV_GLOBAL || out_record == NULL) {
    return invalid(failure, "Not a global environment, or a NULL output");
  }
  return glecma_handle_new(agent, c->w[W_A], out_record, failure);
}

GLECMA_Result glecma_env_global_declarative_record(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out_record,
    GLECMA_Failure * failure) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL || kind != GLECMA_ENV_GLOBAL || out_record == NULL) {
    return invalid(failure, "Not a global environment, or a NULL output");
  }
  return glecma_handle_new(agent, c->w[W_B], out_record, failure);
}

GLECMA_Result glecma_env_global_this_value(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out_this,
    GLECMA_Failure * failure) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL || kind != GLECMA_ENV_GLOBAL || out_this == NULL) {
    return invalid(failure, "Not a global environment, or a NULL output");
  }
  return glecma_handle_new(agent, c->w[W_C], out_this, failure);
}

GLECMA_Result glecma_env_has_lexical_declaration(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    bool * out_has, GLECMA_Failure * failure) {
  GLECMA_EnvKind kind;
  if (agent == NULL || out_has == NULL || env_h(agent, env, &kind) == NULL || kind != GLECMA_ENV_GLOBAL) {
    return invalid(failure, "Not a global environment, or a NULL output");
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an, dh;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    r = glecma_env_global_declarative_record(agent, env, &dh, failure);
  }
  if (r == GLECMA_OK) {
    *out_has = decl_find(agent, dh, an) >= 0;
  }
  (void)glecma_scope_close(agent);
  return r;
}

static GLECMA_Result global_op(GLECMA_Agent * agent, GLECMA_EnvOp op, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Handle value, bool flag, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_EnvKind kind;
  if (env_h(agent, env, &kind) == NULL || kind != GLECMA_ENV_GLOBAL) {
    return invalid(failure, "Not a global environment");
  }
  return run_scoped(agent, op, env, name, value, flag, out, failure);
}

GLECMA_Result glecma_env_has_restricted_global_property(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return global_op(agent, GLECMA_ENV_OP_GLOBAL_HAS_RESTRICTED, env, name, GLECMA_NO_HANDLE, false, out, failure);
}

GLECMA_Result glecma_env_can_declare_global_var(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return global_op(agent, GLECMA_ENV_OP_GLOBAL_CAN_VAR, env, name, GLECMA_NO_HANDLE, false, out, failure);
}

GLECMA_Result glecma_env_can_declare_global_function(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return global_op(agent, GLECMA_ENV_OP_GLOBAL_CAN_FUNCTION, env, name, GLECMA_NO_HANDLE, false, out, failure);
}

GLECMA_Result glecma_env_create_global_var_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    bool deletable, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return global_op(agent, GLECMA_ENV_OP_GLOBAL_CREATE_VAR, env, name, GLECMA_NO_HANDLE, deletable, out, failure);
}

GLECMA_Result glecma_env_create_global_function_binding(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Handle value, bool deletable, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  return global_op(agent, GLECMA_ENV_OP_GLOBAL_CREATE_FUNCTION, env, name, value, deletable, out, failure);
}

/* ---- Slots ------------------------------------------------------------------------------- */

static EnvCell * slot_record(GLECMA_Agent * agent, GLECMA_Handle env) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL) {
    return NULL;
  }
  if (kind == GLECMA_ENV_GLOBAL) {
    return env_ptr(agent, c->w[W_B], NULL);
  }
  return kind == GLECMA_ENV_OBJECT ? NULL : c;
}

uint32_t glecma_env_binding_count(const GLECMA_Agent * agent, GLECMA_Handle env) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c != NULL && kind == GLECMA_ENV_GLOBAL) {
    c = env_ptr(agent, c->w[W_B], NULL);
  }
  return c == NULL || kind == GLECMA_ENV_OBJECT ? 0u : c->live;
}

uint32_t glecma_env_table_capacity(const GLECMA_Agent * agent, GLECMA_Handle env) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c != NULL && kind == GLECMA_ENV_GLOBAL) {
    c = env_ptr(agent, c->w[W_B], NULL);
  }
  return c == NULL ? 0u : c->cap;
}

GLECMA_Result glecma_env_find_slot(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name, bool * out_found,
    uint32_t * out_slot, GLECMA_Failure * failure) {
  if (out_found == NULL || out_slot == NULL || slot_record(agent, env) == NULL) {
    return invalid(failure, "Not a record that holds bindings, or a NULL output");
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    int64_t e = find_entry(agent, slot_record(agent, env), glecma_hv(agent, an));
    *out_found = e >= 0;
    *out_slot = e >= 0 ? (uint32_t)e : 0u;
  }
  (void)glecma_scope_close(agent);
  return r;
}

void glecma_env_set_marks(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t marks) {
  EnvCell * c = env_h(agent, env, NULL);
  if (c != NULL) {
    c->marks = marks;
  }
}

uint32_t glecma_env_marks(const GLECMA_Agent * agent, GLECMA_Value v) {
  const EnvCell * c = env_ptr(agent, v, NULL);
  return c != NULL ? c->marks : 0u;
}

void glecma_env_mark_lexical(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name) {
  EnvCell * c = slot_record(agent, env);
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (c == NULL || glecma_handle_get(agent, name, &v) != GLECMA_OK) {
    return;
  }
  int64_t e = find_entry(agent, c, v);
  if (e >= 0) {
    tstore(agent, c->w[W_TABLE], (uint32_t)e * E_WORDS + E_META,
        num(entry_meta(c, (uint32_t)e) | GLECMA_BINDING_LEXICAL));
  }
}

GLECMA_Result glecma_env_slot_name(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t slot, GLECMA_Handle * out_name,
    GLECMA_Failure * failure) {
  EnvCell * c = slot_record(agent, env);
  if (c == NULL || out_name == NULL || slot >= c->used || entry_words(c, slot)[E_NAME] == GLECMA_HOLE) {
    return invalid(failure, "An index that holds no binding");
  }
  return glecma_handle_new(agent, entry_words(c, slot)[E_NAME], out_name, failure);
}

static bool slot_live(const EnvCell * c, uint32_t slot) {
  return slot < c->used && entry_words(c, slot)[E_NAME] != GLECMA_HOLE;
}

GLECMA_Result glecma_env_slot_get(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t slot, GLECMA_Outcome * out,
    GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  EnvCell * c = slot_record(agent, env);
  if (c == NULL || !slot_live(c, slot)) {
    return invalid(failure, "An index that holds no binding");
  }
  EnvCell * vc = c;
  uint32_t ve = slot;
  if (!follow(agent, c, slot, &vc, &ve)) {
    return throw_reference_code(agent, out, GLECMA_ERROR_CODE_IMPORT_NOT_LINKED, failure);
  }
  GLECMA_Value v = entry_words(vc, ve)[E_VALUE];
  if (v == GLECMA_UNINITIALIZED) {
    return throw_reference_code(agent, out, GLECMA_ERROR_CODE_BINDING_NOT_INITIALIZED, failure);
  }
  return glecma_done_value(agent, out, v, failure);
}

GLECMA_Result glecma_env_slot_initialize(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t slot, GLECMA_Handle value,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  EnvCell * c = slot_record(agent, env);
  if (c == NULL || !slot_live(c, slot) || entry_words(c, slot)[E_VALUE] != GLECMA_UNINITIALIZED ||
      (entry_meta(c, slot) & GLECMA_BINDING_INDIRECT) != 0) {
    return invalid(failure, "An index that holds no uninitialized binding");
  }
  tstore(agent, c->w[W_TABLE], slot * E_WORDS + E_VALUE, glecma_hv(agent, value));
  return glecma_done_boolean(out, true, failure);
}

GLECMA_Result glecma_env_slot_set(GLECMA_Agent * agent, GLECMA_Handle env, uint32_t slot, GLECMA_Handle value,
    bool strict, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Result r = begin(agent, out, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  EnvCell * c = slot_record(agent, env);
  if (c == NULL || !slot_live(c, slot)) {
    return invalid(failure, "An index that holds no binding");
  }
  uint32_t meta = entry_meta(c, slot);
  if ((meta & GLECMA_BINDING_STRICT) != 0) {
    strict = true;
  }
  if (entry_words(c, slot)[E_VALUE] == GLECMA_UNINITIALIZED && (meta & GLECMA_BINDING_INDIRECT) == 0) {
    return throw_reference_code(agent, out, GLECMA_ERROR_CODE_ASSIGN_NOT_INITIALIZED, failure);
  }
  if ((meta & GLECMA_BINDING_MUTABLE) != 0) {
    cell_hit(agent, c, slot, GLECMA_CELL_STORE_GLOBAL_BINDING_BINDING_SET);
    tstore(agent, c->w[W_TABLE], slot * E_WORDS + E_VALUE, glecma_hv(agent, value));
  } else if (strict) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_CONSTANT_ASSIGNMENT_ANONYMOUS, NULL, failure);
  }
  return glecma_done_boolean(out, true, failure);
}

bool glecma_env_slot_info(const GLECMA_Agent * agent, GLECMA_Handle env, uint32_t slot, bool * out_initialized,
    uint32_t * out_flags) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c != NULL && kind == GLECMA_ENV_GLOBAL) {
    c = env_ptr(agent, c->w[W_B], NULL);
  }
  if (c == NULL || kind == GLECMA_ENV_OBJECT || !slot_live(c, slot)) {
    return false;
  }
  uint32_t meta = entry_meta(c, slot);
  if (out_initialized != NULL) {
    *out_initialized = entry_words(c, slot)[E_VALUE] != GLECMA_UNINITIALIZED || (meta & GLECMA_BINDING_INDIRECT) != 0;
  }
  if (out_flags != NULL) {
    *out_flags = meta & META_FLAGS_MASK;
  }
  return true;
}

/* ---- The cell of a global binding ---------------------------------------------------------- */

GLECMA_Result glecma_global_binding_cell(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Handle * out_cell, GLECMA_Failure * failure) {
  GLECMA_EnvKind kind;
  EnvCell * c = env_h(agent, env, &kind);
  if (c == NULL || kind != GLECMA_ENV_GLOBAL || out_cell == NULL) {
    return invalid(failure, "Not a global environment, or a NULL output");
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle an, dh, cell = GLECMA_NO_HANDLE;
  r = name_atom(agent, name, &an, failure);
  if (r == GLECMA_OK) {
    r = glecma_env_global_declarative_record(agent, env, &dh, failure);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  EnvCell * d = env_h(agent, dh, NULL);
  int64_t e = find_entry(agent, d, glecma_hv(agent, an));
  if (e >= 0) {
    uint32_t meta = entry_meta(d, (uint32_t)e);
    GLECMA_Value w = entry_words(d, (uint32_t)e)[E_CELL];
    if ((meta & GLECMA_BINDING_MUTABLE) == 0 && entry_words(d, (uint32_t)e)[E_VALUE] != GLECMA_UNINITIALIZED) {
      // An initialized immutable binding never changes; it still takes a
      // cell, valid until the binding is deleted (which it cannot be).
    }
    if (glecma_value_is_object(w) && glecma_cell_value_valid(agent, w)) {
      r = glecma_handle_new(agent, w, &cell, failure);
    } else {
      r = glecma_cell_new(agent, GLECMA_CELL_GLOBAL_BINDING, &cell, failure);
      if (r == GLECMA_OK) {
        d = env_h(agent, dh, NULL);
        tstore(agent, d->w[W_TABLE], (uint32_t)e * E_WORDS + E_CELL, glecma_hv(agent, cell));
      }
    }
  } else {
    // The object record: an own data property of the global object.
    EnvCell * g = env_h(agent, env, NULL);
    EnvCell * orec = env_ptr(agent, g->w[W_A], NULL);
    GLECMA_Handle bo;
    r = glecma_handle_new(agent, orec->w[W_A], &bo, failure);
    if (r == GLECMA_OK) {
      GLECMA_PropertyDescriptor desc = GLECMA_PROPERTY_DESCRIPTOR_INIT;
      GLECMA_Outcome sub = fresh();
      r = glecma_desc_prepare(agent, &desc, failure);
      if (r == GLECMA_OK) {
        r = glecma_obj_get_own_property(agent, bo, an, &desc, &sub, failure);
      }
      if (r == GLECMA_OK && sub.completion == GLECMA_DONE && sub.boolean && (desc.fields & (GLECMA_DESC_GET | GLECMA_DESC_SET)) == 0) {
        r = glecma_global_property_cell(agent, bo, an, &cell, failure);
      }
    }
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  if (cell == GLECMA_NO_HANDLE) {
    (void)glecma_scope_close(agent);
    *out_cell = GLECMA_NO_HANDLE;
    return GLECMA_OK;
  }
  return glecma_scope_close_escape(agent, cell, out_cell, failure);
}

/* ---- PrivateEnvironment Records ------------------------------------------------------------ */

GLECMA_Result glecma_private_env_new(GLECMA_Agent * agent, GLECMA_Handle outer, GLECMA_Handle * out_env,
    GLECMA_Failure * failure) {
  if (agent == NULL || out_env == NULL) {
    return invalid(failure, "A NULL agent or output");
  }
  if (outer != GLECMA_NO_HANDLE) {
    GLECMA_Value ov;
    if (glecma_handle_get(agent, outer, &ov) != GLECMA_OK || private_ptr(agent, ov) == NULL) {
      return invalid(failure, "An outer that is not a private environment");
    }
  }
  GLECMA_Handle handle;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_UNDEFINED, &handle, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  void * raw = NULL;
  r = glecma_alloc(agent, &private_type, sizeof(PrivateEnvCell), &raw, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  PrivateEnvCell * c = raw;
  c->count = 0;
  c->reserved = 0;
  glecma_store(agent, c, &c->outer, outer == GLECMA_NO_HANDLE ? GLECMA_NULL : glecma_hv(agent, outer));
  glecma_store(agent, c, &c->names, GLECMA_UNDEFINED);
  (void)glecma_handle_set(agent, handle, glecma_value_from_cell(GLECMA_TAG_OBJECT, c));
  *out_env = handle;
  return GLECMA_OK;
}

static bool names_equal(GLECMA_Value a, GLECMA_Value b) {
  // Descriptions compare by content; undefined descriptions are never equal
  // to anything but the same private name, which the caller tests by word.
  if (!glecma_value_is_string(a) || !glecma_value_is_string(b)) {
    return false;
  }
  return glecma_string_value_equal(a, b);
}

static GLECMA_Value find_private(const GLECMA_Agent * agent, const PrivateEnvCell * c, GLECMA_Value description) {
  if (!glecma_value_is_object(c->names)) {
    return GLECMA_UNDEFINED;
  }
  uint32_t n = 0;
  const GLECMA_Value * words = glecma_slots_value_words(c->names, &n);
  for (uint32_t i = 0; i < c->count; i++) {
    if (names_equal(glecma_private_name_description(agent, words[i]), description)) {
      return words[i];
    }
  }
  return GLECMA_UNDEFINED;
}

GLECMA_Result glecma_private_env_add(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle name,
    GLECMA_Failure * failure) {
  GLECMA_Value ev, nv;
  if (agent == NULL || glecma_handle_get(agent, env, &ev) != GLECMA_OK || private_ptr(agent, ev) == NULL ||
      glecma_handle_get(agent, name, &nv) != GLECMA_OK || !glecma_value_is_private_name(agent, nv)) {
    return invalid(failure, "Not a private environment and a private name");
  }
  PrivateEnvCell * c = private_ptr(agent, ev);
  if (find_private(agent, c, glecma_private_name_description(agent, nv)) != GLECMA_UNDEFINED) {
    return invalid(failure, "The record already has a private name of that description");
  }
  uint32_t len = 0;
  if (glecma_value_is_object(c->names)) {
    glecma_slots_value_words(c->names, &len);
  }
  if (c->count == len) {
    GLECMA_Result r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Handle grown;
    if (len == 0) {
      r = glecma_slots_new(agent, 4u, &grown, failure);
    } else {
      GLECMA_Handle old;
      r = glecma_handle_new(agent, c->names, &old, failure);
      if (r == GLECMA_OK) {
        r = glecma_slots_resize(agent, old, len * 2u, &grown, failure);
      }
    }
    if (r != GLECMA_OK) {
      (void)glecma_scope_close(agent);
      return r;
    }
    c = private_ptr(agent, glecma_hv(agent, env));
    glecma_store(agent, c, &c->names, glecma_hv(agent, grown));
    (void)glecma_scope_close(agent);
  }
  c = private_ptr(agent, glecma_hv(agent, env));
  tstore(agent, c->names, c->count, glecma_hv(agent, name));
  c->count++;
  return GLECMA_OK;
}

GLECMA_Result glecma_private_env_resolve(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle identifier,
    GLECMA_Handle * out_name, GLECMA_Failure * failure) {
  GLECMA_Value ev, iv;
  if (agent == NULL || out_name == NULL || glecma_handle_get(agent, env, &ev) != GLECMA_OK ||
      glecma_handle_get(agent, identifier, &iv) != GLECMA_OK || !glecma_value_is_string(iv)) {
    return invalid(failure, "Not a private environment and a String");
  }
  for (const PrivateEnvCell * c = private_ptr(agent, ev); c != NULL; c = private_ptr(agent, c->outer)) {
    GLECMA_Value found = find_private(agent, c, iv);
    if (found != GLECMA_UNDEFINED) {
      return glecma_handle_new(agent, found, out_name, failure);
    }
  }
  return invalid(failure, "No private name of that description");
}

GLECMA_Result glecma_private_env_outer(GLECMA_Agent * agent, GLECMA_Handle env, GLECMA_Handle * out_outer,
    GLECMA_Failure * failure) {
  GLECMA_Value ev;
  if (agent == NULL || out_outer == NULL || glecma_handle_get(agent, env, &ev) != GLECMA_OK ||
      private_ptr(agent, ev) == NULL) {
    return invalid(failure, "Not a private environment, or a NULL output");
  }
  return glecma_handle_new(agent, private_ptr(agent, ev)->outer, out_outer, failure);
}

uint32_t glecma_private_env_count(const GLECMA_Agent * agent, GLECMA_Handle env) {
  GLECMA_Value ev;
  if (glecma_handle_get(agent, env, &ev) != GLECMA_OK || private_ptr(agent, ev) == NULL) {
    return 0;
  }
  return private_ptr(agent, ev)->count;
}
