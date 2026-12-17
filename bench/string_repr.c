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
 * The string-representation measurement: the two flat candidates of
 * documentation/design.md, "Strings", each encoded here as a heap type and a
 * few functions, measured by one harness over the same populations:
 *
 *   F  flat UTF-16: every string is a length and that many 16-bit code units
 *   D  Latin-1 / UTF-16 dual: a string whose code units all fit in eight bits
 *      is held as bytes, any other as 16-bit units; every operation has an
 *      arm per form, and equality and the hash agree across forms
 *
 * Both carry the same sixteen-byte header (a length, a kind, flags and a
 * cached hash) and the same hash over code units, so the figures differ by
 * the representation alone. The populations:
 *
 *   - the real-world corpus's identifier names and string values (string
 *     literals and template parts' cooked values), read with the engine's own
 *     tokenizer from every file tools/corpus/CORPUS.tsv names, distinct and as
 *     occurrences;
 *   - generated strings: ASCII of 8, 64 and 1024 units, and the same lengths
 *     holding one unit above U+00FF, for concatenation, indexing, equality,
 *     ordering and the hash.
 *
 * It records, per candidate: the heap bytes the populations take (the heap's
 * own cell bytes, headers and rounding included); the time to make a string
 * from UTF-16 and from UTF-8 (through cutil's length-delimited conversion);
 * concatenation of each pair of forms; code-unit access; equality of equal
 * strings in distinct cells and the code-unit ordering of distinct ones; and
 * the hash. Every figure is the best of nine repeats beside the calibration
 * of the same run.
 *
 *   string_repr           every measurement, the full workload
 *   string_repr --smoke   every measurement once, on the smallest corpus file
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "lex/lexer.h"

#include <ghoti.io/cutil/utf.h>
#include <ghoti.io/runtime-heap/roots.h>
#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/type.h>

#include <stddef.h>

static bool smoke = false;

/* ---- The candidates -------------------------------------------------------- */

enum { KIND_LATIN1 = 0, KIND_UTF16 = 1 };

typedef struct {
  uint32_t length;
  uint8_t kind;
  uint8_t flags;
  uint16_t reserved;
  uint32_t hash;
  uint32_t reserved2;
  unsigned char text[]; /* at offset 16 */
} Str;

static const GRHEAP_Type str_type = GRHEAP_TYPE_INIT("bench string", sizeof(Str), NULL, NULL, NULL, NULL, NULL);

static const uint16_t * u16(const Str * s) {
  return (const uint16_t *)(const void *)s->text;
}
static const uint8_t * l1(const Str * s) {
  return (const uint8_t *)s->text;
}

static MeasureWorld world;

static Str * alloc_str(uint32_t length, int kind) {
  size_t bytes = offsetof(Str, text) + (size_t)length * (kind == KIND_LATIN1 ? 1u : 2u);
  void * cell = NULL;
  if (grheap_alloc_sized(world.heap, &str_type, bytes, &cell) != GRHEAP_OK) {
    measure_setup_failed("a string");
  }
  Str * s = cell;
  s->length = length;
  s->kind = (uint8_t)kind;
  s->flags = 0;
  s->hash = 0;
  return s;
}

/* The hash over code units, four to a 64-bit chunk built by shifts, so a
 * string hashes the same in either form on every target. */
static uint64_t hash_mix(uint64_t x) {
  x ^= x >> 30;
  x *= 0xBF58476D1CE4E5B9ull;
  x ^= x >> 27;
  x *= 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}
#define HASH_SEED 0x243F6A8885A308D3ull
static uint32_t hash_chunks_u16(const uint16_t * u, uint32_t n) {
  uint64_t h = HASH_SEED ^ ((uint64_t)n * 0x9E3779B97F4A7C15ull);
  uint32_t i = 0;
  for (; i + 4 <= n; i += 4) {
    uint64_t c = (uint64_t)u[i] | (uint64_t)u[i + 1] << 16 | (uint64_t)u[i + 2] << 32 | (uint64_t)u[i + 3] << 48;
    h = (h ^ c) * 0x9FB21C651E98DF25ull;
    h ^= h >> 29;
  }
  uint64_t c = 0;
  for (unsigned k = 0; i < n; i++, k++) {
    c |= (uint64_t)u[i] << (16 * k);
  }
  return (uint32_t)(hash_mix(h ^ c) >> 32);
}
static uint32_t hash_chunks_l1(const uint8_t * u, uint32_t n) {
  uint64_t h = HASH_SEED ^ ((uint64_t)n * 0x9E3779B97F4A7C15ull);
  uint32_t i = 0;
  for (; i + 4 <= n; i += 4) {
    uint64_t c = (uint64_t)u[i] | (uint64_t)u[i + 1] << 16 | (uint64_t)u[i + 2] << 32 | (uint64_t)u[i + 3] << 48;
    h = (h ^ c) * 0x9FB21C651E98DF25ull;
    h ^= h >> 29;
  }
  uint64_t c = 0;
  for (unsigned k = 0; i < n; i++, k++) {
    c |= (uint64_t)u[i] << (16 * k);
  }
  return (uint32_t)(hash_mix(h ^ c) >> 32);
}

typedef struct {
  const char * id;
  const char * name;
  Str * (*from_utf16)(const uint16_t * u, uint32_t n);
  Str * (*from_utf8)(const char * b, size_t n);
  Str * (*concat)(const Str * a, const Str * b);
  uint16_t (*unit_at)(const Str * s, uint32_t i);
  bool (*equal)(const Str * a, const Str * b);
  int (*compare)(const Str * a, const Str * b);
  uint32_t (*hash)(const Str * s);
} Candidate;

/* F: flat UTF-16. */
static Str * f_from_utf16(const uint16_t * u, uint32_t n) {
  Str * s = alloc_str(n, KIND_UTF16);
  memcpy(s->text, u, (size_t)n * 2u);
  return s;
}
static Str * f_from_utf8(const char * b, size_t n) {
  size_t units = 0;
  if (gcu_utf8_to_utf16_n(b, n, NULL, 0, GCU_UTF_CARRY, &units, NULL) != GCU_UTF_OK) {
    measure_setup_failed("a population string is not WTF-8");
  }
  Str * s = alloc_str((uint32_t)units, KIND_UTF16);
  if (gcu_utf8_to_utf16_n(b, n, (uint16_t *)(void *)s->text, units, GCU_UTF_CARRY, &units, NULL) != GCU_UTF_OK) {
    measure_setup_failed("converting a population string");
  }
  return s;
}
static Str * f_concat(const Str * a, const Str * b) {
  Str * s = alloc_str(a->length + b->length, KIND_UTF16);
  memcpy(s->text, a->text, (size_t)a->length * 2u);
  memcpy(s->text + (size_t)a->length * 2u, b->text, (size_t)b->length * 2u);
  return s;
}
static uint16_t f_unit_at(const Str * s, uint32_t i) {
  return u16(s)[i];
}
static bool f_equal(const Str * a, const Str * b) {
  return a->length == b->length && memcmp(a->text, b->text, (size_t)a->length * 2u) == 0;
}
static int f_compare(const Str * a, const Str * b) {
  uint32_t n = a->length < b->length ? a->length : b->length;
  const uint16_t * x = u16(a);
  const uint16_t * y = u16(b);
  for (uint32_t i = 0; i < n; i++) {
    if (x[i] != y[i]) {
      return x[i] < y[i] ? -1 : 1;
    }
  }
  return a->length < b->length ? -1 : a->length > b->length;
}
static uint32_t f_hash(const Str * s) {
  return hash_chunks_u16(u16(s), s->length);
}

/* D: Latin-1 / UTF-16 dual. */
static Str * d_from_utf16(const uint16_t * u, uint32_t n) {
  uint16_t any = 0;
  for (uint32_t i = 0; i < n; i++) {
    any |= u[i];
  }
  if (any <= 0xFF) {
    Str * s = alloc_str(n, KIND_LATIN1);
    for (uint32_t i = 0; i < n; i++) {
      s->text[i] = (unsigned char)u[i];
    }
    return s;
  }
  Str * s = alloc_str(n, KIND_UTF16);
  memcpy(s->text, u, (size_t)n * 2u);
  return s;
}
static Str * d_from_utf8(const char * b, size_t n) {
  unsigned char any = 0;
  for (size_t i = 0; i < n; i++) {
    any |= (unsigned char)b[i];
  }
  if (any < 0x80) {
    /* ASCII is well-formed UTF-8 under every rule, one unit a byte. */
    Str * s = alloc_str((uint32_t)n, KIND_LATIN1);
    memcpy(s->text, b, n);
    return s;
  }
  size_t units = 0;
  if (gcu_utf8_to_utf16_n(b, n, NULL, 0, GCU_UTF_CARRY, &units, NULL) != GCU_UTF_OK) {
    measure_setup_failed("a population string is not WTF-8");
  }
  uint16_t small[256];
  uint16_t * tmp = units <= 256 ? small : malloc(units * 2u);
  if (tmp == NULL || gcu_utf8_to_utf16_n(b, n, tmp, units, GCU_UTF_CARRY, &units, NULL) != GCU_UTF_OK) {
    measure_setup_failed("converting a population string");
  }
  Str * s = d_from_utf16(tmp, (uint32_t)units);
  if (tmp != small) {
    free(tmp);
  }
  return s;
}
static Str * d_concat(const Str * a, const Str * b) {
  uint32_t n = a->length + b->length;
  if (a->kind == KIND_LATIN1 && b->kind == KIND_LATIN1) {
    Str * s = alloc_str(n, KIND_LATIN1);
    memcpy(s->text, a->text, a->length);
    memcpy(s->text + a->length, b->text, b->length);
    return s;
  }
  Str * s = alloc_str(n, KIND_UTF16);
  uint16_t * out = (uint16_t *)(void *)s->text;
  const Str * parts[2] = {a, b};
  for (int p = 0; p < 2; p++) {
    const Str * x = parts[p];
    if (x->kind == KIND_UTF16) {
      memcpy(out, x->text, (size_t)x->length * 2u);
    } else {
      for (uint32_t i = 0; i < x->length; i++) {
        out[i] = x->text[i];
      }
    }
    out += x->length;
  }
  return s;
}
static uint16_t d_unit_at(const Str * s, uint32_t i) {
  return s->kind == KIND_LATIN1 ? l1(s)[i] : u16(s)[i];
}
static bool d_equal(const Str * a, const Str * b) {
  if (a->length != b->length) {
    return false;
  }
  if (a->kind == b->kind) {
    return memcmp(a->text, b->text, (size_t)a->length * (a->kind == KIND_LATIN1 ? 1u : 2u)) == 0;
  }
  const Str * n8 = a->kind == KIND_LATIN1 ? a : b;
  const Str * n16 = a->kind == KIND_LATIN1 ? b : a;
  for (uint32_t i = 0; i < a->length; i++) {
    if (l1(n8)[i] != u16(n16)[i]) {
      return false;
    }
  }
  return true;
}
static int d_compare(const Str * a, const Str * b) {
  uint32_t n = a->length < b->length ? a->length : b->length;
  if (a->kind == KIND_LATIN1 && b->kind == KIND_LATIN1) {
    int c = memcmp(a->text, b->text, n);
    if (c != 0) {
      return c < 0 ? -1 : 1;
    }
  } else {
    for (uint32_t i = 0; i < n; i++) {
      uint16_t x = d_unit_at(a, i);
      uint16_t y = d_unit_at(b, i);
      if (x != y) {
        return x < y ? -1 : 1;
      }
    }
  }
  return a->length < b->length ? -1 : a->length > b->length;
}
static uint32_t d_hash(const Str * s) {
  return s->kind == KIND_LATIN1 ? hash_chunks_l1(l1(s), s->length) : hash_chunks_u16(u16(s), s->length);
}

static const Candidate candidates[] = {
  {"F", "flat UTF-16", f_from_utf16, f_from_utf8, f_concat, f_unit_at, f_equal, f_compare, f_hash},
  {"D", "Latin-1/UTF-16 dual", d_from_utf16, d_from_utf8, d_concat, d_unit_at, d_equal, d_compare, d_hash},
};
#define CANDIDATES (sizeof(candidates) / sizeof(candidates[0]))

/* ---- Populations ----------------------------------------------------------- */

/* A population: strings as UTF-16 (and WTF-8) in one pool each. */
typedef struct {
  uint16_t * units;
  size_t used, capacity;
  size_t * offset; /* count + 1 entries */
  size_t count, slots;
  char * utf8;
  size_t * offset8;
  size_t bytes;
} Pop;

static void pop_add(Pop * p, const uint16_t * u, size_t n) {
  if (p->units == NULL || p->used + n > p->capacity) {
    p->capacity = (p->used + n) * 2 + 1024;
    p->units = realloc(p->units, p->capacity * 2u);
  }
  if (p->count + 2 > p->slots) {
    p->slots = p->slots * 2 + 1024;
    p->offset = realloc(p->offset, p->slots * sizeof(size_t));
  }
  if (p->units == NULL || p->offset == NULL) {
    measure_setup_failed("out of memory for a population");
  }
  if (p->count == 0) {
    p->offset[0] = 0;
  }
  memcpy(p->units + p->used, u, n * 2u);
  p->used += n;
  p->offset[++p->count] = p->used;
}

static const uint16_t * pop_str(const Pop * p, size_t i, uint32_t * n) {
  *n = (uint32_t)(p->offset[i + 1] - p->offset[i]);
  return p->units + p->offset[i];
}

/* The WTF-8 form of every string, for the from-UTF-8 measurement. */
static void pop_make_utf8(Pop * p) {
  size_t room = p->used * 3u + 1u;
  p->utf8 = malloc(room);
  p->offset8 = malloc((p->count + 1) * sizeof(size_t));
  if (p->utf8 == NULL || p->offset8 == NULL) {
    measure_setup_failed("out of memory for a population");
  }
  p->offset8[0] = 0;
  size_t at = 0;
  for (size_t i = 0; i < p->count; i++) {
    uint32_t n;
    const uint16_t * u = pop_str(p, i, &n);
    size_t w = 0;
    if (gcu_utf16_to_utf8_n(u, n, p->utf8 + at, room - at, GCU_UTF_CARRY, &w, NULL) != GCU_UTF_OK) {
      measure_setup_failed("a population string to WTF-8");
    }
    at += w;
    p->offset8[i + 1] = at;
  }
  p->bytes = at;
}

/* Distinct strings, by an open-addressing set over the pool. */
typedef struct {
  size_t * slot;
  size_t mask;
} Set;

static bool set_insert(Set * s, Pop * into, const uint16_t * u, size_t n) {
  uint32_t h = hash_chunks_u16(u, (uint32_t)n);
  for (size_t i = h & s->mask;; i = (i + 1) & s->mask) {
    if (s->slot[i] == 0) {
      pop_add(into, u, n);
      s->slot[i] = into->count; /* index + 1 */
      return true;
    }
    uint32_t m;
    const uint16_t * v = pop_str(into, s->slot[i] - 1, &m);
    if (m == n && memcmp(u, v, n * 2u) == 0) {
      return false;
    }
  }
}

static Pop names_all, literals_all, names, literals;
static Set names_set, literals_set;
static uint64_t latin1_count[2], ascii_count[2], longest[2];

typedef struct {
  const GLECMA_Source * source;
  uint16_t * buffer;
  size_t capacity;
} Collect;

static bool collect_token(void * context, const GLECMA_Token * token) {
  Collect * c = context;
  bool is_name = token->kind == GLECMA_TOK_NAME || token->kind == GLECMA_TOK_PRIVATE_NAME;
  bool is_literal = token->kind == GLECMA_TOK_STRING ||
      (token->kind == GLECMA_TOK_TEMPLATE && (token->flags & GLECMA_TOKF_COOKED_UNDEFINED) == 0);
  if (!is_name && !is_literal) {
    return true;
  }
  size_t span = token->end.offset - token->start.offset + 1;
  if (span > c->capacity) {
    c->capacity = span * 2;
    c->buffer = realloc(c->buffer, c->capacity * 2u);
    if (c->buffer == NULL) {
      measure_setup_failed("out of memory for a token value");
    }
  }
  size_t n = 0;
  if (glecma_token_value_into(c->source, token, GLECMA_VALUE_COOKED, c->buffer, c->capacity, &n) != GLECMA_OK) {
    measure_setup_failed("a token's value");
  }
  pop_add(is_name ? &names_all : &literals_all, c->buffer, n);
  return true;
}

static char * read_file(const char * path, size_t * length) {
  FILE * f = fopen(path, "rb");
  if (f == NULL) {
    return NULL;
  }
  size_t capacity = 1u << 20, used = 0;
  char * buffer = malloc(capacity);
  while (buffer != NULL) {
    if (used == capacity) {
      capacity *= 2;
      char * grown = realloc(buffer, capacity);
      if (grown == NULL) {
        free(buffer);
        buffer = NULL;
        break;
      }
      buffer = grown;
    }
    size_t got = fread(buffer + used, 1, capacity - used, f);
    used += got;
    if (got == 0) {
      break;
    }
  }
  fclose(f);
  *length = used;
  return buffer;
}

static size_t corpus_files = 0, corpus_bytes = 0;

/* Every file CORPUS.tsv names, tokenized; in a smoke run, the smallest. */
static void load_corpus(void) {
  FILE * table = fopen("tools/corpus/CORPUS.tsv", "r");
  if (table == NULL) {
    measure_setup_failed("tools/corpus/CORPUS.tsv (run from the library root)");
  }
  char line[2048];
  char paths[64][512];
  size_t sizes[64];
  size_t n = 0;
  while (fgets(line, sizeof line, table) != NULL && n < 64) {
    if (line[0] == '#' || line[0] == '\n') {
      continue;
    }
    char * fields[10];
    size_t k = 0;
    for (char * c = line; k < 10;) {
      fields[k++] = c;
      char * tab = strchr(c, '\t');
      if (tab == NULL) {
        break;
      }
      *tab = '\0';
      c = tab + 1;
    }
    if (k < 6) {
      measure_setup_failed("a row of the corpus table has too few fields");
    }
    char directory[160];
    snprintf(directory, sizeof directory, "%s-%s", fields[0], fields[1]);
    for (char * c = directory; *c != '\0'; c++) {
      if (*c == '/') {
        *c = '_';
      }
    }
    snprintf(paths[n], sizeof paths[n], "third_party/corpus/%s/%s", directory, fields[3]);
    FILE * probe = fopen(paths[n], "rb");
    if (probe == NULL) {
      fprintf(stderr, "string_repr: cannot read %s: fetch the corpus with `make fetch-corpus`\n", paths[n]);
      exit(1);
    }
    fseek(probe, 0, SEEK_END);
    sizes[n] = (size_t)ftell(probe);
    fclose(probe);
    n++;
  }
  fclose(table);
  if (n == 0) {
    measure_setup_failed("the corpus table names no file");
  }
  size_t smallest = 0;
  for (size_t i = 1; i < n; i++) {
    if (sizes[i] < sizes[smallest]) {
      smallest = i;
    }
  }
  Collect c = {NULL, NULL, 0};
  for (size_t i = 0; i < n; i++) {
    if (smoke && i != smallest) {
      continue;
    }
    size_t bytes = 0;
    char * text = read_file(paths[i], &bytes);
    GLECMA_Source * source = NULL;
    if (text == NULL || glecma_source_create_utf8(text, bytes, NULL, NULL, NULL, &source) != GLECMA_OK) {
      measure_setup_failed("a corpus file as a source");
    }
    GLECMA_Lexer lexer;
    c.source = source;
    if (glecma_lexer_open(&lexer, source, NULL, 0, NULL) != GLECMA_OK ||
        glecma_lexer_run(&lexer, collect_token, &c) != GLECMA_OK) {
      measure_setup_failed("a corpus file was refused by the tokenizer");
    }
    glecma_source_release(source);
    free(text);
    corpus_files++;
    corpus_bytes += bytes;
  }
  free(c.buffer);
  Pop * all[2] = {&names_all, &literals_all};
  Pop * distinct[2] = {&names, &literals};
  Set * sets[2] = {&names_set, &literals_set};
  for (int g = 0; g < 2; g++) {
    size_t cap = 1;
    while (cap < all[g]->count * 2 + 2) {
      cap <<= 1;
    }
    sets[g]->slot = calloc(cap, sizeof(size_t));
    sets[g]->mask = cap - 1;
    if (sets[g]->slot == NULL) {
      measure_setup_failed("out of memory for a set");
    }
    for (size_t i = 0; i < all[g]->count; i++) {
      uint32_t len;
      const uint16_t * u = pop_str(all[g], i, &len);
      if (set_insert(sets[g], distinct[g], u, len)) {
        uint16_t any = 0;
        for (uint32_t k = 0; k < len; k++) {
          any |= u[k];
        }
        latin1_count[g] += any <= 0xFF;
        ascii_count[g] += any < 0x80;
        if (len > longest[g]) {
          longest[g] = len;
        }
      }
    }
    pop_make_utf8(distinct[g]);
  }
}

/* Generated strings: `count` of each length, ASCII letters, and the same with
 * one unit (U+4E2D) above Latin-1 at a random place. */
#define GEN_LENGTHS 3
static const uint32_t gen_length[GEN_LENGTHS] = {8, 64, 1024};
static Pop generated[GEN_LENGTHS][2]; /* [length][0 ascii, 1 wide] */

static void load_generated(void) {
  uint64_t state = 0x5EED0002ull;
  uint16_t buffer[1024];
  for (int l = 0; l < GEN_LENGTHS; l++) {
    /* A smoke repeat has to outlast a tick of the coarsest clock it runs on
     * (100 ns on Windows), or it measures no time and the run fails. */
    size_t count = smoke ? 64 : (l == 2 ? 512 : 4096);
    for (int w = 0; w < 2; w++) {
      for (size_t i = 0; i < count; i++) {
        for (uint32_t k = 0; k < gen_length[l]; k++) {
          buffer[k] = (uint16_t)('a' + measure_next(&state) % 26u);
        }
        if (w == 1) {
          buffer[(size_t)(measure_unit(&state) * gen_length[l])] = 0x4E2D;
        }
        pop_add(&generated[l][w], buffer, gen_length[l]);
      }
    }
  }
}

/* ---- Holding the strings ----------------------------------------------------- */

/* A rooted heap array of raw string pointers, so a collection between repeats
 * frees what a repeat made and keeps the population. */
typedef struct {
  uint64_t length;
  void * refs[];
} Refs;

static void refs_trace(GRHEAP_Tracer * tracer, void * payload) {
  Refs * r = payload;
  for (uint64_t i = 0; i < r->length; i++) {
    grheap_trace_slot(tracer, &r->refs[i]);
  }
}

static const GRHEAP_Type refs_type = GRHEAP_TYPE_INIT("bench refs", sizeof(Refs), refs_trace, NULL, NULL, NULL, NULL);

static void * refs_root[8];
static int refs_roots = 0;

static Refs * new_refs(size_t n) {
  void * cell = NULL;
  if (grheap_alloc_sized(world.heap, &refs_type, sizeof(Refs) + n * sizeof(void *), &cell) != GRHEAP_OK) {
    measure_setup_failed("a refs array");
  }
  Refs * r = cell;
  r->length = n;
  for (size_t i = 0; i < n; i++) {
    grheap_store(world.heap, r, &r->refs[i], NULL);
  }
  refs_root[refs_roots] = r;
  if (grheap_root_add(world.heap, &refs_root[refs_roots]) != GRHEAP_OK) {
    measure_setup_failed("rooting a refs array");
  }
  refs_roots++;
  return r;
}

static void drop_refs(void) {
  for (int i = 0; i < refs_roots; i++) {
    grheap_root_remove(world.heap, &refs_root[i]);
  }
  refs_roots = 0;
  grheap_collect(world.heap);
}

/* A population made in a candidate's form and held. */
static Refs * make_pop(const Candidate * c, const Pop * p) {
  Refs * r = new_refs(p->count);
  for (size_t i = 0; i < p->count; i++) {
    uint32_t n;
    const uint16_t * u = pop_str(p, i, &n);
    Str * s = c->from_utf16(u, n);
    grheap_store(world.heap, r, &r->refs[i], s);
  }
  return r;
}

/* ---- Measurements ---------------------------------------------------------------- */

static int repeats(void) {
  return smoke ? 1 : MEASURE_REPEATS;
}

static uint64_t live_bytes(void) {
  return measure_stats(&world).live_bytes;
}

typedef uint64_t (*Unit)(const Candidate * c, void * arg, double * ns, double * units);

/* Runs `unit` for each repeat, collecting what it made between repeats. */
static MeasureFigure measure(const Candidate * c, Unit unit, void * arg, double * per, uint64_t * sink) {
  double ns[MEASURE_REPEATS];
  double units = 1;
  int r = repeats();
  for (int i = 0; i < r; i++) {
    double t = 0;
    *sink += unit(c, arg, &t, &units);
    ns[i] = t;
    grheap_collect(world.heap);
  }
  MeasureFigure f = measure_figure(ns, r, units);
  *per = units;
  return f;
}

static uint64_t create16_unit(const Candidate * c, void * arg, double * ns, double * units) {
  const Pop * p = arg;
  uint64_t sink = 0;
  double start = measure_now_ns();
  for (size_t i = 0; i < p->count; i++) {
    uint32_t n;
    const uint16_t * u = pop_str(p, i, &n);
    sink += c->from_utf16(u, n)->length;
  }
  *ns = measure_now_ns() - start;
  *units = (double)p->count;
  return sink;
}

static uint64_t create8_unit(const Candidate * c, void * arg, double * ns, double * units) {
  const Pop * p = arg;
  uint64_t sink = 0;
  double start = measure_now_ns();
  for (size_t i = 0; i < p->count; i++) {
    sink += c->from_utf8(p->utf8 + p->offset8[i], p->offset8[i + 1] - p->offset8[i])->length;
  }
  *ns = measure_now_ns() - start;
  *units = (double)p->count;
  return sink;
}

typedef struct {
  Refs * a;
  Refs * b;
} Pair;

static uint64_t concat_unit(const Candidate * c, void * arg, double * ns, double * units) {
  Pair * p = arg;
  uint64_t sink = 0;
  size_t n = p->a->length < p->b->length ? p->a->length : p->b->length;
  double start = measure_now_ns();
  for (size_t i = 0; i < n; i++) {
    /* The operands are read from the rooted arrays at each step: an
     * allocation may collect, and nothing here holds a string across one. */
    sink += c->concat(p->a->refs[i], p->b->refs[(i * 7u + 1u) % n])->length;
  }
  *ns = measure_now_ns() - start;
  *units = (double)n;
  return sink;
}

static uint64_t index_unit(const Candidate * c, void * arg, double * ns, double * units) {
  Refs * r = arg;
  uint64_t sink = 0;
  double total = 0;
  double start = measure_now_ns();
  for (size_t i = 0; i < r->length; i++) {
    const Str * s = r->refs[i];
    for (uint32_t k = 0; k < s->length; k++) {
      sink += c->unit_at(s, k);
    }
    total += s->length;
  }
  *ns = measure_now_ns() - start;
  *units = total;
  return sink;
}

static uint64_t equal_unit(const Candidate * c, void * arg, double * ns, double * units) {
  Pair * p = arg;
  uint64_t sink = 0;
  double start = measure_now_ns();
  for (size_t i = 0; i < p->a->length; i++) {
    sink += c->equal(p->a->refs[i], p->b->refs[i]);
  }
  *ns = measure_now_ns() - start;
  *units = (double)p->a->length;
  if (!smoke && sink != p->a->length) {
    measure_setup_failed("equal strings compared unequal");
  }
  return sink;
}

static uint64_t compare_unit(const Candidate * c, void * arg, double * ns, double * units) {
  Pair * p = arg;
  uint64_t sink = 0;
  size_t n = p->a->length;
  double start = measure_now_ns();
  for (size_t i = 0; i < n; i++) {
    sink += (uint64_t)(c->compare(p->a->refs[i], p->b->refs[(i * 7u + 3u) % p->b->length]) + 1);
  }
  *ns = measure_now_ns() - start;
  *units = (double)n;
  return sink;
}

static uint64_t hash_unit(const Candidate * c, void * arg, double * ns, double * units) {
  Refs * r = arg;
  uint64_t sink = 0;
  double total = 0;
  double start = measure_now_ns();
  for (size_t i = 0; i < r->length; i++) {
    const Str * s = r->refs[i];
    sink += c->hash(s);
    total += s->length;
  }
  *ns = measure_now_ns() - start;
  *units = total;
  return sink;
}

static void report(const char * what, const Candidate * c, MeasureFigure f, const char * per) {
  printf("  %-44s %s  best %9.2f ns/%s  median %9.2f  spread %5.1f%%\n", what, c->id, f.best, per, f.median,
      f.spread);
}

/* Every candidate's figures for one population and workload. */
static void run_all(uint64_t * sink) {
  const Pop * groups[2] = {&names, &literals};
  const char * group_name[2] = {"identifier names", "string values"};

  printf("corpus: %zu files, %zu bytes\n", corpus_files, corpus_bytes);
  for (int g = 0; g < 2; g++) {
    const Pop * all = g == 0 ? &names_all : &literals_all;
    printf("  %s: %zu occurrences, %zu distinct, %zu distinct units; distinct Latin-1 %.2f%%, ASCII %.2f%%, longest %llu\n",
        group_name[g], all->count, groups[g]->count, groups[g]->used,
        100.0 * (double)latin1_count[g] / (double)groups[g]->count,
        100.0 * (double)ascii_count[g] / (double)groups[g]->count, (unsigned long long)longest[g]);
  }

  printf("memory (heap cell bytes, headers and rounding included):\n");
  for (size_t ci = 0; ci < CANDIDATES; ci++) {
    const Candidate * c = &candidates[ci];
    const Pop * sets[3] = {&names, &literals, &literals_all};
    const char * set_name[3] = {"distinct identifier names", "distinct string values", "string value occurrences"};
    for (int s = 0; s < 3; s++) {
      uint64_t before = live_bytes();
      make_pop(c, sets[s]);
      uint64_t refs = sizeof(Refs) + sets[s]->count * sizeof(void *);
      uint64_t bytes = live_bytes() - before;
      printf("  %-44s %s  %12llu bytes  %7.2f bytes/string\n", set_name[s], c->id,
          (unsigned long long)(bytes - refs), (double)(bytes - refs) / (double)sets[s]->count);
      drop_refs();
    }
    for (int l = 0; l < GEN_LENGTHS; l++) {
      uint64_t before = live_bytes();
      make_pop(c, &generated[l][0]);
      uint64_t bytes = live_bytes() - before - (sizeof(Refs) + generated[l][0].count * sizeof(void *));
      printf("  generated ASCII, %4u units                   %s  %7.2f bytes/string\n", gen_length[l], c->id,
          (double)bytes / (double)generated[l][0].count);
      drop_refs();
    }
  }

  printf("time:\n");
  for (int g = 0; g < 2; g++) {
    for (size_t ci = 0; ci < CANDIDATES; ci++) {
      double per;
      char what[96];
      snprintf(what, sizeof what, "make from UTF-16, %s", group_name[g]);
      report(what, &candidates[ci], measure(&candidates[ci], create16_unit, (void *)groups[g], &per, sink), "string");
      snprintf(what, sizeof what, "make from UTF-8, %s", group_name[g]);
      report(what, &candidates[ci], measure(&candidates[ci], create8_unit, (void *)groups[g], &per, sink), "string");
    }
  }
  for (size_t ci = 0; ci < CANDIDATES; ci++) {
    const Candidate * c = &candidates[ci];
    double per;
    for (int g = 0; g < 2; g++) {
      Refs * r = make_pop(c, groups[g]);
      char what[96];
      snprintf(what, sizeof what, "code unit at index, %s", group_name[g]);
      report(what, c, measure(c, index_unit, r, &per, sink), "unit");
      snprintf(what, sizeof what, "hash, %s", group_name[g]);
      report(what, c, measure(c, hash_unit, r, &per, sink), "unit");
      Pair same = {r, make_pop(c, groups[g])};
      snprintf(what, sizeof what, "equal, distinct cells, %s", group_name[g]);
      report(what, c, measure(c, equal_unit, &same, &per, sink), "pair");
      Pair order = {r, r};
      snprintf(what, sizeof what, "code-unit order, %s", group_name[g]);
      report(what, c, measure(c, compare_unit, &order, &per, sink), "pair");
      drop_refs();
    }
    for (int l = 0; l < GEN_LENGTHS; l++) {
      for (int combo = 0; combo < 3; combo++) {
        /* 0: ASCII + ASCII, 1: ASCII + wide, 2: wide + wide */
        Pair p = {make_pop(c, &generated[l][combo == 2]), make_pop(c, &generated[l][combo >= 1])};
        static const char * combo_name[3] = {"ASCII+ASCII", "ASCII+wide", "wide+wide"};
        char what[96];
        snprintf(what, sizeof what, "concat, %4u units each, %s", gen_length[l], combo_name[combo]);
        report(what, c, measure(c, concat_unit, &p, &per, sink), "concat");
        if (combo != 1) {
          snprintf(what, sizeof what, "index, %4u units, %s", gen_length[l], combo == 0 ? "ASCII" : "wide");
          report(what, c, measure(c, index_unit, p.a, &per, sink), "unit");
          Pair same = {p.a, make_pop(c, &generated[l][combo == 2])};
          snprintf(what, sizeof what, "equal, %4u units, %s", gen_length[l], combo == 0 ? "ASCII" : "wide");
          report(what, c, measure(c, equal_unit, &same, &per, sink), "pair");
          snprintf(what, sizeof what, "order, %4u units, %s", gen_length[l], combo == 0 ? "ASCII" : "wide");
          report(what, c, measure(c, compare_unit, &p, &per, sink), "pair");
        } else {
          snprintf(what, sizeof what, "order, %4u units, ASCII vs wide", gen_length[l]);
          report(what, c, measure(c, compare_unit, &p, &per, sink), "pair");
        }
        drop_refs();
      }
    }
  }
}

int main(int argc, char ** argv) {
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") == 0) {
      smoke = true;
    } else {
      fprintf(stderr, "string_repr: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  printf("lang-ecmascript %s, string representation measurement, %s run\n", glecma_version_string(),
      smoke ? "smoke" : "full");
  double cal[MEASURE_REPEATS];
  uint64_t sink = 0;
  uint64_t steps = smoke ? 1000000ull : 200000000ull;
  for (int r = 0; r < repeats(); r++) {
    sink ^= measure_calibration(steps, &cal[r]);
  }
  MeasureFigure fc = measure_figure(cal, repeats(), (double)steps);
  printf("calibration-xorshift best %.2f ns/step  median %.2f  spread %.1f%%\n", fc.best, fc.median, fc.spread);

  load_corpus();
  load_generated();
  measure_world_open(&world, UINT64_C(1) << 40); /* nothing collects but the harness, between repeats */
  run_all(&sink);
  measure_world_close(&world);
  printf("(sink %llx)\n", (unsigned long long)sink);
  return 0;
}
