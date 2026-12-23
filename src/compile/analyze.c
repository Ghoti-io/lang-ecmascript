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
 * Scope analysis from builder events. See analyze.h.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "compile/analyze.h"

#include "compile/vec.h"
#include "parse/builder.h"

#include <ghoti.io/cutil/allocator.h>

#include <stdlib.h>
#include <string.h>

typedef struct Ref {
  uint32_t scope;
  uint32_t symbol;
  uint32_t what;
} Ref;

typedef struct Pair {
  uint32_t scope;
  uint32_t symbol;
} Pair;

typedef struct Use {
  uint32_t scope;
  uint32_t what;
} Use;

/* An open-addressing table of 64-bit keys to 32-bit values. Key 0 is empty, so keys are stored plus one. */
typedef struct Table {
  uint64_t * keys;
  uint32_t * values;
  uint32_t capacity; /* a power of two, or 0 */
  uint32_t count;
} Table;

typedef struct State {
  const GLECMA_Allocator * allocator;
  GLECMA_Analysis * a;
  Table symbols;  /* content hash -> symbol, probed by comparing content */
  Table decl_map; /* (scope, symbol) -> decl */
  uint32_t scope_capacity;
  uint32_t decl_capacity;
  uint32_t symbol_capacity;
  Ref * refs;
  uint32_t ref_count, ref_capacity;
  Use * uses;
  uint32_t use_count, use_capacity;
  Pair * pairs;
  uint32_t pair_count, pair_capacity;
  uint32_t * stack;
  uint32_t stack_count, stack_capacity;
  uint32_t arguments_symbol;
  uint32_t this_symbol;      /* the name of a derived constructor's binding for `this`: no program can write it */
  uint32_t * this_scopes;    /* the scopes of each `this` and `super()` of the program */
  uint32_t this_count, this_capacity;
  bool failed;
} State;

bool glecma_scope_is_function_like(uint32_t kind) {
  switch (kind) {
  case GLECMA_BSCOPE_SCRIPT:
  case GLECMA_BSCOPE_MODULE:
  case GLECMA_BSCOPE_FUNCTION:
  case GLECMA_BSCOPE_ARROW:
  case GLECMA_BSCOPE_STATIC_BLOCK:
  case GLECMA_BSCOPE_FIELD_INIT:
    return true;
  default:
    return false;
  }
}

/* A scope that holds var declarations and top-level functions: a function-like scope or a body scope. */
static bool is_var_scope_kind(uint32_t kind) {
  return glecma_scope_is_function_like(kind) || kind == GLECMA_BSCOPE_BODY;
}

static bool is_arrow(uint32_t kind) {
  return kind == GLECMA_BSCOPE_ARROW;
}

static uint64_t hash_units(const uint16_t * units, size_t length) {
  uint64_t h = 1469598103934665603ull;
  for (size_t i = 0; i < length; i++) {
    h ^= units[i];
    h *= 1099511628211ull;
  }
  return h;
}

static uint64_t mix(uint64_t x) {
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdull;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ull;
  x ^= x >> 33;
  return x;
}

static bool table_grow(State * s, Table * t) {
  uint32_t capacity = t->capacity == 0 ? 64u : t->capacity * 2u;
  uint64_t * keys = gcu_allocator_calloc(s->allocator, capacity, sizeof(uint64_t));
  uint32_t * values = gcu_allocator_calloc(s->allocator, capacity, sizeof(uint32_t));
  if (keys == NULL || values == NULL) {
    gcu_allocator_free(s->allocator, keys);
    gcu_allocator_free(s->allocator, values);
    return false;
  }
  for (uint32_t i = 0; i < t->capacity; i++) {
    if (t->keys[i] != 0) {
      uint32_t at = (uint32_t)(mix(t->keys[i]) & (capacity - 1u));
      while (keys[at] != 0) {
        at = (at + 1u) & (capacity - 1u);
      }
      keys[at] = t->keys[i];
      values[at] = t->values[i];
    }
  }
  gcu_allocator_free(s->allocator, t->keys);
  gcu_allocator_free(s->allocator, t->values);
  t->keys = keys;
  t->values = values;
  t->capacity = capacity;
  return true;
}

static uint32_t table_find(const Table * t, uint64_t key) {
  if (t->capacity == 0) {
    return UINT32_MAX;
  }
  uint64_t stored = key + 1u;
  uint32_t at = (uint32_t)(mix(stored) & (t->capacity - 1u));
  while (t->keys[at] != 0) {
    if (t->keys[at] == stored) {
      return t->values[at];
    }
    at = (at + 1u) & (t->capacity - 1u);
  }
  return UINT32_MAX;
}

static bool table_put(State * s, Table * t, uint64_t key, uint32_t value) {
  if ((uint64_t)(t->count + 1u) * 2u > t->capacity && !table_grow(s, t)) {
    return false;
  }
  uint64_t stored = key + 1u;
  uint32_t at = (uint32_t)(mix(stored) & (t->capacity - 1u));
  while (t->keys[at] != 0 && t->keys[at] != stored) {
    at = (at + 1u) & (t->capacity - 1u);
  }
  if (t->keys[at] == 0) {
    t->count++;
  }
  t->keys[at] = stored;
  t->values[at] = value;
  return true;
}

/* Symbols: the table is keyed by content hash and collisions are resolved by comparing content. */
static uint32_t symbol_lookup(const GLECMA_Analysis * a, const Table * t, const uint16_t * units, size_t length) {
  if (t->capacity == 0) {
    return GLECMA_NO_SYMBOL;
  }
  uint64_t h = hash_units(units, length) | 1u;
  uint32_t at = (uint32_t)(mix(h + 1u) & (t->capacity - 1u));
  while (t->keys[at] != 0) {
    uint32_t id = t->values[at];
    if (t->keys[at] == h + 1u && a->symbol_lengths[id] == length &&
        (length == 0 || memcmp(a->symbol_units[id], units, length * sizeof(uint16_t)) == 0)) {
      return id;
    }
    at = (at + 1u) & (t->capacity - 1u);
  }
  return GLECMA_NO_SYMBOL;
}

static uint32_t symbol_intern(State * s, const uint16_t * units, size_t length) {
  GLECMA_Analysis * a = s->a;
  uint32_t found = symbol_lookup(a, &s->symbols, units, length);
  if (found != GLECMA_NO_SYMBOL) {
    return found;
  }
  if ((uint64_t)(s->symbols.count + 1u) * 2u > s->symbols.capacity && !table_grow(s, &s->symbols)) {
    s->failed = true;
    return GLECMA_NO_SYMBOL;
  }
  if (!glecma_vec_reserve(s->allocator, &a->symbol_units, &s->symbol_capacity, a->symbol_count, 1u,
          sizeof(*a->symbol_units))) {
    s->failed = true;
    return GLECMA_NO_SYMBOL;
  }
  uint32_t * lengths = gcu_allocator_realloc(s->allocator, a->symbol_lengths, (size_t)s->symbol_capacity * sizeof(uint32_t));
  if (lengths == NULL) {
    s->failed = true;
    return GLECMA_NO_SYMBOL;
  }
  a->symbol_lengths = lengths;
  uint32_t id = a->symbol_count++;
  a->symbol_units[id] = units;
  a->symbol_lengths[id] = (uint32_t)length;
  uint64_t h = hash_units(units, length) | 1u;
  uint32_t at = (uint32_t)(mix(h + 1u) & (s->symbols.capacity - 1u));
  while (s->symbols.keys[at] != 0) {
    at = (at + 1u) & (s->symbols.capacity - 1u);
  }
  s->symbols.keys[at] = h + 1u;
  s->symbols.values[at] = id;
  s->symbols.count++;
  return id;
}

uint32_t glecma_analysis_symbol(const GLECMA_Analysis * analysis, const uint16_t * units, size_t length) {
  const State * s = analysis->private_state;
  return symbol_lookup(analysis, &s->symbols, units, length);
}

static uint64_t decl_key(uint32_t scope, uint32_t symbol) {
  return ((uint64_t)scope << 32) | symbol;
}

uint32_t glecma_analysis_find(const GLECMA_Analysis * analysis, uint32_t scope, uint32_t symbol) {
  const State * s = analysis->private_state;
  uint32_t d = table_find(&s->decl_map, decl_key(scope, symbol));
  return d == UINT32_MAX ? GLECMA_NO_DECL : d;
}

static bool is_lexical(uint32_t kind, uint32_t flags) {
  return kind == GLECMA_BDECL_LET || kind == GLECMA_BDECL_CONST || kind == GLECMA_BDECL_CLASS || kind == GLECMA_BDECL_IMPORT ||
      (flags & GLECMA_DF_BLOCK_FUNCTION) != 0;
}

/* Adds a declaration, or merges it into the one of the same name in the same scope. */
static uint32_t declare(State * s, uint32_t scope, uint32_t symbol, uint32_t kind, uint32_t flags, size_t start) {
  GLECMA_Analysis * a = s->a;
  uint32_t existing = table_find(&s->decl_map, decl_key(scope, symbol));
  if (existing != UINT32_MAX) {
    GLECMA_Decl * d = &a->decls[existing];
    if (d->kind == GLECMA_BDECL_FUNCTION_NAME && kind != GLECMA_BDECL_FUNCTION_NAME) {
      d->kind = kind;
      d->flags = flags;
      d->start = start;
    } else if (kind != GLECMA_BDECL_FUNCTION_NAME) {
      d->flags |= flags | GLECMA_DF_ASSIGNED;
      if (kind == GLECMA_BDECL_FUNCTION) {
        d->kind = GLECMA_BDECL_FUNCTION;
      }
    }
    return existing;
  }
  if (!glecma_vec_reserve(s->allocator, &a->decls, &s->decl_capacity, a->decl_count, 1u, sizeof(*a->decls))) {
    s->failed = true;
    return GLECMA_NO_DECL;
  }
  uint32_t id = a->decl_count;
  if (!table_put(s, &s->decl_map, decl_key(scope, symbol), id)) {
    s->failed = true;
    return GLECMA_NO_DECL;
  }
  a->decl_count++;
  a->decls[id].symbol = symbol;
  a->decls[id].kind = kind;
  a->decls[id].scope = scope;
  a->decls[id].flags = flags;
  a->decls[id].start = start;
  return id;
}

static void mark_use(State * s, uint32_t scope, uint32_t what) {
  GLECMA_Analysis * a = s->a;
  uint32_t flag;
  switch (what) {
  case GLECMA_BUSE_THIS: flag = GLECMA_SF_THIS; break;
  case GLECMA_BUSE_SUPER_PROPERTY: flag = GLECMA_SF_SUPER; break;
  case GLECMA_BUSE_SUPER_CALL: flag = GLECMA_SF_SUPER | GLECMA_SF_SUPER_CALL; break;
  case GLECMA_BUSE_NEW_TARGET: flag = GLECMA_SF_NEW_TARGET; break;
  case GLECMA_BUSE_IMPORT_META: flag = GLECMA_SF_IMPORT_META; break;
  default: return;
  }
  /* The use belongs to the nearest function that is not an arrow, and to every arrow between. */
  uint32_t f = a->scopes[scope].function;
  while (f != GLECMA_NO_SCOPE) {
    a->scopes[f].flags |= flag;
    if (!is_arrow(a->scopes[f].kind)) {
      break;
    }
    uint32_t parent = a->scopes[f].parent;
    f = parent == GLECMA_NO_SCOPE ? GLECMA_NO_SCOPE : a->scopes[parent].function;
  }
}

static void mark_chain(State * s, uint32_t scope, uint32_t flag) {
  GLECMA_Analysis * a = s->a;
  for (uint32_t t = scope; t != GLECMA_NO_SCOPE; t = a->scopes[t].parent) {
    if (glecma_scope_is_function_like(a->scopes[t].kind)) {
      a->scopes[t].flags |= flag;
    }
  }
}

static bool add_pair(State * s, uint32_t scope, uint32_t symbol) {
  if (!glecma_vec_reserve(s->allocator, &s->pairs, &s->pair_capacity, s->pair_count, 1u, sizeof(Pair))) {
    s->failed = true;
    return false;
  }
  s->pairs[s->pair_count].scope = scope;
  s->pairs[s->pair_count].symbol = symbol;
  s->pair_count++;
  return true;
}

static void capture(State * s, uint32_t decl) {
  s->a->decls[decl].flags |= GLECMA_DF_CAPTURED;
}

/* Resolves a name used in `scope`: marks what it captures and records the free names it adds. */
static void resolve(State * s, uint32_t scope, uint32_t symbol, uint32_t what) {
  GLECMA_Analysis * a = s->a;
  bool crossed = false;
  uint32_t t = scope;
  /* The annex B var binding of an enclosing function is also a candidate; it is captured like the real one. */
  while (t != GLECMA_NO_SCOPE) {
    uint32_t d = glecma_analysis_find(a, t, symbol);
    if (d == GLECMA_NO_DECL && symbol == s->arguments_symbol && a->scopes[t].kind == GLECMA_BSCOPE_FUNCTION) {
      d = declare(s, t, symbol, GLECMA_ADECL_ARGUMENTS, GLECMA_DF_VAR_SCOPED, a->scopes[t].start);
      if (d == GLECMA_NO_DECL) {
        return;
      }
      a->scopes[t].flags |= GLECMA_SF_ARGUMENTS;
    }
    if (d != GLECMA_NO_DECL) {
      if (what & GLECMA_BREF_WRITE) {
        a->decls[d].flags |= GLECMA_DF_ASSIGNED;
      }
      if (crossed) {
        capture(s, d);
      }
      if ((a->decls[d].flags & GLECMA_DF_ANNEX_B_VAR) == 0) {
        return;
      }
      /* An annex B var is absent in strict code: keep resolving outward too. */
    }
    if (glecma_scope_is_function_like(a->scopes[t].kind) || a->scopes[t].kind == GLECMA_BSCOPE_WITH) {
      crossed = true;
      if (glecma_scope_is_function_like(a->scopes[t].kind) && !add_pair(s, t, symbol)) {
        return;
      }
    }
    t = a->scopes[t].parent;
  }
}

static int compare_pairs(const void * x, const void * y) {
  const Pair * p = x;
  const Pair * q = y;
  if (p->scope != q->scope) {
    return p->scope < q->scope ? -1 : 1;
  }
  return p->symbol < q->symbol ? -1 : (p->symbol > q->symbol ? 1 : 0);
}

static void destroy_state(State * s) {
  const GLECMA_Allocator * al = s->allocator;
  gcu_allocator_free(al, s->symbols.keys);
  gcu_allocator_free(al, s->symbols.values);
  gcu_allocator_free(al, s->decl_map.keys);
  gcu_allocator_free(al, s->decl_map.values);
  gcu_allocator_free(al, s->refs);
  gcu_allocator_free(al, s->uses);
  gcu_allocator_free(al, s->this_scopes);
  gcu_allocator_free(al, s->pairs);
  gcu_allocator_free(al, s->stack);
}

void glecma_analysis_destroy(GLECMA_Analysis * a) {
  if (a == NULL) {
    return;
  }
  const GLECMA_Allocator * al = a->allocator;
  State * s = a->private_state;
  if (s != NULL) {
    destroy_state(s);
    gcu_allocator_free(al, s);
  }
  gcu_allocator_free(al, a->scopes);
  gcu_allocator_free(al, a->decls);
  gcu_allocator_free(al, a->decl_order);
  gcu_allocator_free(al, a->free_names);
  gcu_allocator_free(al, a->symbol_units);
  gcu_allocator_free(al, a->symbol_lengths);
  gcu_allocator_free(al, a);
}

/* B.3.2.1, B.3.2.2: a function declared in a block also assigns a var of its name where that is not an early error. */
static void annex_b(State * s) {
  GLECMA_Analysis * a = s->a;
  uint32_t count = a->decl_count; /* declarations made here are var bindings, never block functions */
  for (uint32_t i = 0; i < count; i++) {
    GLECMA_Decl d = a->decls[i];
    if ((d.flags & GLECMA_DF_BLOCK_FUNCTION) == 0 || (d.flags & GLECMA_DF_BLOCK_ONLY) != 0) {
      continue;
    }
    uint32_t fs = a->scopes[d.scope].var_scope;
    if (a->scopes[d.scope].kind == GLECMA_BSCOPE_CLASS) {
      continue;
    }
    bool ok = true;
    uint32_t top = glecma_analysis_find(a, fs, d.symbol);
    if (a->scopes[fs].kind == GLECMA_BSCOPE_BODY) {
      /* The parameters are in the function's own scope: the name must not be one (B.3.2.1). */
      uint32_t fn_scope = a->scopes[fs].function;
      uint32_t p = glecma_analysis_find(a, fn_scope, d.symbol);
      if (p != GLECMA_NO_DECL && ((a->decls[p].flags & GLECMA_DF_PARAM) != 0 || a->decls[p].kind == GLECMA_ADECL_ARGUMENTS)) {
        ok = false;
      }
    }
    if (top != GLECMA_NO_DECL) {
      const GLECMA_Decl * t = &a->decls[top];
      if ((t->flags & GLECMA_DF_PARAM) != 0 || is_lexical(t->kind, t->flags) || t->kind == GLECMA_ADECL_ARGUMENTS) {
        ok = false;
      }
    } else if (d.symbol == s->arguments_symbol) {
      ok = false;
    }
    for (uint32_t t = a->scopes[d.scope].parent; ok && t != GLECMA_NO_SCOPE && t != fs; t = a->scopes[t].parent) {
      uint32_t other = glecma_analysis_find(a, t, d.symbol);
      if (other != GLECMA_NO_DECL && (a->decls[other].kind != GLECMA_BDECL_CATCH_PARAM ||
              (a->decls[other].flags & GLECMA_DF_CATCH_PATTERN) != 0)) {
        ok = false;
      }
    }
    if (!ok) {
      continue;
    }
    a->decls[i].flags |= GLECMA_DF_ANNEX_B;
    if (top == GLECMA_NO_DECL) {
      (void)declare(s, fs, d.symbol, GLECMA_BDECL_VAR, GLECMA_DF_VAR_SCOPED | GLECMA_DF_ANNEX_B_VAR, d.start);
    } else if ((a->decls[top].flags & GLECMA_DF_ANNEX_B_VAR) == 0 && a->decls[top].kind == GLECMA_BDECL_FUNCTION_NAME) {
      /* The function expression's own name: the var shadows it. */
      a->decls[top].kind = GLECMA_BDECL_VAR;
      a->decls[top].flags = GLECMA_DF_VAR_SCOPED | GLECMA_DF_ANNEX_B_VAR;
    }
  }
}

/* Clause 10.2.11 steps 15 to 22: a `var arguments` does not stop the arguments object being made, and the var takes the
 * object as its first value, as it does a parameter's value (steps 27.f.i, 28). So a function whose var scope holds a
 * plain `var arguments` uses the arguments object; when the body has its own scope the object lives in the function's
 * scope and the body's var starts from it. A function declaration or a lexical declaration of the name replaces it
 * (it is then made only where the parameter list holds an expression, and read only there). */
static void arguments_vars(State * s) {
  GLECMA_Analysis * a = s->a;
  const uint32_t count = a->scope_count;
  for (uint32_t i = 0; i < count; i++) {
    const GLECMA_ScopeInfo * sc = &a->scopes[i];
    if (sc->kind == GLECMA_BSCOPE_FUNCTION) {
      uint32_t d = glecma_analysis_find(a, i, s->arguments_symbol);
      if (d != GLECMA_NO_DECL && a->decls[d].kind == GLECMA_BDECL_VAR && (a->decls[d].flags & GLECMA_DF_PARAM) == 0) {
        a->scopes[i].flags |= GLECMA_SF_ARGUMENTS;
      }
    } else if (sc->kind == GLECMA_BSCOPE_BODY && sc->parent != GLECMA_NO_SCOPE &&
        a->scopes[sc->parent].kind == GLECMA_BSCOPE_FUNCTION) {
      uint32_t d = glecma_analysis_find(a, i, s->arguments_symbol);
      if (d != GLECMA_NO_DECL && a->decls[d].kind == GLECMA_BDECL_VAR &&
          glecma_analysis_find(a, sc->parent, s->arguments_symbol) == GLECMA_NO_DECL) {
        if (declare(s, sc->parent, s->arguments_symbol, GLECMA_ADECL_ARGUMENTS, GLECMA_DF_VAR_SCOPED,
                a->scopes[sc->parent].start) == GLECMA_NO_DECL) {
          return;
        }
        a->scopes[sc->parent].flags |= GLECMA_SF_ARGUMENTS;
      }
    }
  }
}

/* Declares a binding of the code around the function in the first scope, replacing what the read declared there. */
static void declare_outer(State * s, const GLECMA_OuterDecl * o) {
  GLECMA_Analysis * a = s->a;
  uint32_t symbol = symbol_intern(s, o->units, o->length);
  if (symbol == GLECMA_NO_SYMBOL) {
    return;
  }
  uint32_t existing = table_find(&s->decl_map, decl_key(0, symbol));
  if (existing != UINT32_MAX) {
    a->decls[existing].kind = o->kind;
    a->decls[existing].flags = o->flags;
    return;
  }
  (void)declare(s, 0, symbol, o->kind, o->flags, 0);
}

GLECMA_Result glecma_analyze(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator, GLECMA_Analysis ** out) {
  return glecma_analyze_function(tree, allocator, NULL, 0, out);
}

GLECMA_Result glecma_analyze_function(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator,
    const GLECMA_OuterDecl * outer, uint32_t outer_count, GLECMA_Analysis ** out) {
  const GLECMA_Allocator * al = allocator != NULL ? allocator : glecma_allocator_default();
  GLECMA_Analysis * a = gcu_allocator_calloc(al, 1u, sizeof(*a));
  State * s = gcu_allocator_calloc(al, 1u, sizeof(*s));
  if (a == NULL || s == NULL) {
    gcu_allocator_free(al, a);
    gcu_allocator_free(al, s);
    return GLECMA_ERR_OOM;
  }
  a->allocator = al;
  a->private_state = s;
  s->allocator = al;
  s->a = a;
  static const uint16_t arguments_name[] = {'a', 'r', 'g', 'u', 'm', 'e', 'n', 't', 's'};
  s->arguments_symbol = GLECMA_NO_SYMBOL;

  const size_t events = glecma_tree_event_count(tree);
  /* The name `arguments` gets a symbol first so that the resolver can recognize it. */
  s->arguments_symbol = symbol_intern(s, arguments_name, 9u);
  static const uint16_t this_name[] = {'t', 'h', 'i', 's'};
  s->this_symbol = symbol_intern(s, this_name, 4u);

  for (size_t i = 0; i < events && !s->failed; i++) {
    const GLECMA_BEvent * e = glecma_tree_event(tree, i);
    switch (e->type) {
    case GLECMA_BEV_SCOPE_ENTER: {
      if (!glecma_vec_reserve(al, &a->scopes, &s->scope_capacity, a->scope_count, 1u, sizeof(*a->scopes)) ||
          !glecma_vec_reserve(al, &s->stack, &s->stack_capacity, s->stack_count, 1u, sizeof(uint32_t))) {
        s->failed = true;
        break;
      }
      uint32_t id = a->scope_count++;
      GLECMA_ScopeInfo * sc = &a->scopes[id];
      memset(sc, 0, sizeof(*sc));
      sc->kind = e->what;
      sc->parent = s->stack_count == 0 ? GLECMA_NO_SCOPE : s->stack[s->stack_count - 1u];
      sc->function = glecma_scope_is_function_like(e->what) ? id : (sc->parent == GLECMA_NO_SCOPE ? id : a->scopes[sc->parent].function);
      sc->var_scope = is_var_scope_kind(e->what) ? id : (sc->parent == GLECMA_NO_SCOPE ? id : a->scopes[sc->parent].var_scope);
      sc->start = e->start;
      sc->end = e->end;
      s->stack[s->stack_count++] = id;
      if (sc->parent != GLECMA_NO_SCOPE && glecma_scope_is_function_like(e->what)) {
        a->scopes[a->scopes[sc->parent].function].child_functions++;
      }
      if (e->what == GLECMA_BSCOPE_WITH) {
        mark_chain(s, id, GLECMA_SF_WITH);
      }
      break;
    }
    case GLECMA_BEV_SCOPE_LEAVE:
      if (s->stack_count == 0) {
        s->failed = true; /* unbalanced events: not reachable from a parser */
        break;
      }
      a->scopes[s->stack[--s->stack_count]].end = e->end;
      break;
    case GLECMA_BEV_DECLARE: {
      if (s->stack_count == 0) {
        break;
      }
      uint32_t cur = s->stack[s->stack_count - 1u];
      uint32_t symbol = symbol_intern(s, e->name.units, e->name.length);
      if (symbol == GLECMA_NO_SYMBOL) {
        break;
      }
      uint32_t target = cur;
      uint32_t flags = 0;
      uint32_t e_what = e->what;
      switch (e->what) {
      case GLECMA_BDECL_VAR:
        target = a->scopes[cur].var_scope;
        flags = GLECMA_DF_VAR_SCOPED;
        break;
      case GLECMA_BDECL_FUNCTION:
      case GLECMA_BDECL_FUNCTION_OTHER:
        e_what = GLECMA_BDECL_FUNCTION;
        if (is_var_scope_kind(a->scopes[cur].kind)) {
          flags = GLECMA_DF_VAR_SCOPED | GLECMA_DF_FUNCTION_VALUE;
        } else {
          flags = GLECMA_DF_BLOCK_FUNCTION | (e->what == GLECMA_BDECL_FUNCTION_OTHER ? GLECMA_DF_BLOCK_ONLY : 0u);
        }
        break;
      case GLECMA_BDECL_PARAM:
        flags = GLECMA_DF_VAR_SCOPED | GLECMA_DF_PARAM;
        break;
      case GLECMA_BDECL_CATCH_PATTERN_PARAM:
        e_what = GLECMA_BDECL_CATCH_PARAM;
        flags = GLECMA_DF_CATCH_PATTERN;
        break;
      default:
        break;
      }
      (void)declare(s, target, symbol, e_what, flags, e->start);
      break;
    }
    case GLECMA_BEV_REFERENCE: {
      if (s->stack_count == 0) {
        break;
      }
      uint32_t symbol = symbol_intern(s, e->name.units, e->name.length);
      if (symbol == GLECMA_NO_SYMBOL || !glecma_vec_reserve(al, &s->refs, &s->ref_capacity, s->ref_count, 1u, sizeof(Ref))) {
        s->failed = true;
        break;
      }
      s->refs[s->ref_count].scope = s->stack[s->stack_count - 1u];
      s->refs[s->ref_count].symbol = symbol;
      s->refs[s->ref_count].what = e->what;
      s->ref_count++;
      break;
    }
    case GLECMA_BEV_USE: {
      if (s->stack_count == 0) {
        break;
      }
      uint32_t cur = s->stack[s->stack_count - 1u];
      if (e->what == GLECMA_BUSE_DIRECT_EVAL) {
        if (!glecma_vec_reserve(al, &s->uses, &s->use_capacity, s->use_count, 1u, sizeof(Use))) {
          s->failed = true;
          break;
        }
        s->uses[s->use_count].scope = cur;
        s->uses[s->use_count].what = e->what;
        s->use_count++;
        mark_chain(s, cur, GLECMA_SF_EVAL);
        a->scopes[a->scopes[cur].var_scope].direct_eval = true;
      } else if (e->what == GLECMA_BUSE_DERIVED_CONSTRUCTOR) {
        a->scopes[cur].flags |= GLECMA_SF_DERIVED;
        (void)declare(s, cur, s->this_symbol, GLECMA_BDECL_LET, 0, e->start);
      } else {
        mark_use(s, cur, e->what);
        if ((e->what == GLECMA_BUSE_THIS || e->what == GLECMA_BUSE_SUPER_CALL) &&
            glecma_vec_reserve(al, &s->this_scopes, &s->this_capacity, s->this_count, 1u, sizeof(uint32_t))) {
          s->this_scopes[s->this_count++] = cur;
        } else if (e->what == GLECMA_BUSE_THIS || e->what == GLECMA_BUSE_SUPER_CALL) {
          s->failed = true;
        }
      }
      break;
    }
    default:
      break;
    }
  }
  if (s->failed || s->stack_count != 0) {
    glecma_analysis_destroy(a);
    return GLECMA_ERR_OOM;
  }

  for (uint32_t i = 0; i < outer_count && !s->failed && a->scope_count != 0; i++) {
    declare_outer(s, &outer[i]);
  }
  annex_b(s);
  arguments_vars(s);
  /* `this` and `super()` in a derived class's constructor, or in an arrow function inside one, read and bind the
   * constructor's binding of `this`: a reference to it from where they are, so that an arrow captures it. In a
   * function compiled alone (an arrow whose constructor is not in the program) the binding is a declared outer name. */
  for (uint32_t i = 0; i < s->this_count && !s->failed; i++) {
    uint32_t f = a->scopes[s->this_scopes[i]].function;
    while (f != GLECMA_NO_SCOPE && is_arrow(a->scopes[f].kind)) {
      uint32_t parent = a->scopes[f].parent;
      f = parent == GLECMA_NO_SCOPE ? GLECMA_NO_SCOPE : a->scopes[parent].function;
    }
    bool bound = false;
    if (f != GLECMA_NO_SCOPE) {
      bound = (a->scopes[f].flags & GLECMA_SF_DERIVED) != 0;
    } else {
      for (uint32_t t = s->this_scopes[i]; t != GLECMA_NO_SCOPE && !bound; t = a->scopes[t].parent) {
        bound = glecma_analysis_find(a, t, s->this_symbol) != GLECMA_NO_DECL;
      }
    }
    if (bound) {
      if (!glecma_vec_reserve(al, &s->refs, &s->ref_capacity, s->ref_count, 1u, sizeof(Ref))) {
        s->failed = true;
        break;
      }
      s->refs[s->ref_count].scope = s->this_scopes[i];
      s->refs[s->ref_count].symbol = s->this_symbol;
      s->refs[s->ref_count].what = GLECMA_BREF_READ;
      s->ref_count++;
    }
  }
  for (uint32_t i = 0; i < s->ref_count && !s->failed; i++) {
    resolve(s, s->refs[i].scope, s->refs[i].symbol, s->refs[i].what);
  }
  /* Direct eval: every binding it can see is captured, and `arguments` must exist in the functions it can see. */
  for (uint32_t i = 0; i < s->use_count && !s->failed; i++) {
    for (uint32_t t = s->uses[i].scope; t != GLECMA_NO_SCOPE; t = a->scopes[t].parent) {
      if (a->scopes[t].kind == GLECMA_BSCOPE_FUNCTION &&
          glecma_analysis_find(a, t, s->arguments_symbol) == GLECMA_NO_DECL) {
        if (declare(s, t, s->arguments_symbol, GLECMA_ADECL_ARGUMENTS, GLECMA_DF_VAR_SCOPED, a->scopes[t].start) == GLECMA_NO_DECL) {
          break;
        }
        a->scopes[t].flags |= GLECMA_SF_ARGUMENTS;
      }
    }
  }
  if (s->use_count != 0) {
    uint8_t * on_chain = gcu_allocator_calloc(al, a->scope_count != 0 ? a->scope_count : 1u, 1u);
    if (on_chain == NULL) {
      s->failed = true;
    } else {
      for (uint32_t i = 0; i < s->use_count; i++) {
        for (uint32_t t = s->uses[i].scope; t != GLECMA_NO_SCOPE; t = a->scopes[t].parent) {
          on_chain[t] = 1;
        }
      }
      for (uint32_t d = 0; d < a->decl_count; d++) {
        if (on_chain[a->decls[d].scope]) {
          capture(s, d);
        }
      }
      gcu_allocator_free(al, on_chain);
    }
  }
  if (s->failed) {
    glecma_analysis_destroy(a);
    return GLECMA_ERR_OOM;
  }

  /* Declarations grouped by scope, in the order they were made. */
  a->decl_order = gcu_allocator_malloc(al, (a->decl_count != 0 ? a->decl_count : 1u) * sizeof(uint32_t));
  if (a->decl_order == NULL) {
    glecma_analysis_destroy(a);
    return GLECMA_ERR_OOM;
  }
  for (uint32_t d = 0; d < a->decl_count; d++) {
    a->scopes[a->decls[d].scope].decl_count++;
  }
  uint32_t at = 0;
  for (uint32_t i = 0; i < a->scope_count; i++) {
    a->scopes[i].decl_first = at;
    at += a->scopes[i].decl_count;
    a->scopes[i].decl_count = 0;
  }
  for (uint32_t d = 0; d < a->decl_count; d++) {
    GLECMA_ScopeInfo * sc = &a->scopes[a->decls[d].scope];
    a->decl_order[sc->decl_first + sc->decl_count++] = d;
  }

  /* Free names of every function: sorted, without duplicates. */
  if (s->pair_count != 0) {
    qsort(s->pairs, s->pair_count, sizeof(Pair), compare_pairs);
  }
  a->free_names = gcu_allocator_malloc(al, (s->pair_count != 0 ? s->pair_count : 1u) * sizeof(uint32_t));
  if (a->free_names == NULL) {
    glecma_analysis_destroy(a);
    return GLECMA_ERR_OOM;
  }
  for (uint32_t i = 0; i < s->pair_count; i++) {
    if (i != 0 && s->pairs[i].scope == s->pairs[i - 1u].scope && s->pairs[i].symbol == s->pairs[i - 1u].symbol) {
      continue;
    }
    GLECMA_ScopeInfo * sc = &a->scopes[s->pairs[i].scope];
    if (sc->free_count == 0) {
      sc->free_first = a->free_total;
    }
    a->free_names[a->free_total++] = s->pairs[i].symbol;
    sc->free_count++;
  }
  *out = a;
  return GLECMA_OK;
}
