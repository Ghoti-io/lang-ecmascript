/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2024-2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 *
 * Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License version
 * 3 as published by the Free Software Foundation.
 *
 * Ghoti.io Lang-ecmascript is distributed in the hope that it will be
 * useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
 * General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * The benchmark harness.
 *
 * A way to check "performant" from the first commit. It holds a calibration
 * case, the decoder-throughput cases (creating a source from UTF-8 and from
 * UTF-16 text, which decodes every code point and indexes its lines), the
 * tokenizer-throughput cases (reading a source to the end, token by token)
 * the parser cases (parsing a source into a tree, with each builder, and
 * destroying a tree), and from M2 on the value-operation cases (making a
 * Number, testing a word's class, a handle scope with handles in it, a store
 * into a slot array through the heap's store entry, and making a slot array)
 * the string cases (concatenating two strings, and growing one by repeated
 * appends) and the atom cases (interning names that are atoms already, and
 * names that are not), which run in an agent attached to a context and heap made as the test
 * fixture makes them, with the heap's instruments off.
 *
 * The calibration case is a fixed amount of integer work that touches no
 * library code, run the same way every real case is, so a figure from a real
 * case can be read against the machine it was taken on. A figure recorded
 * without the calibration beside it cannot be compared across hosts or
 * compilers.
 *
 * The cases run over the seed files in bench/seeds (named in
 * documentation/benchmarks.md). Each seed is repeated up to a fixed size at
 * setup, so a unit of work is long enough to time and the seed set stays
 * small. The decoder cases use the first three seeds and the tokenizer and
 * parser cases all five, so that adding a seed for one does not change the
 * other's workload. The decoder clock covers the creation and release of the
 * source and not the setup; the tokenizer clock covers reading the tokens of
 * sources already made; the parser clock covers a parse and not the release
 * of its tree, and the destruction case's covers only the release, which is
 * the whole of what it measures.
 *
 * Usage:
 *   bench                 run every case: several repeats, report best, median
 *                         and spread
 *   bench --smoke         run every case once on a tiny workload (what `make
 *                         test` does): proves the harness builds, links and
 *                         runs
 *   bench --only PREFIX   run the cases whose name begins with PREFIX
 *   bench --seeds DIR     the seed directory (default bench/seeds)
 *
 * No numeric budget is asserted here: a budget needs a first measurement of
 * its case, and the figures are recorded in documentation/benchmarks.md.
 */

/* clock_gettime(CLOCK_MONOTONIC) is POSIX, and -std=c17 hides it. */
#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "agent/agent.h"
#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "lex/lexer.h"
#include "unit/identity.h"
#include "key/key.h"
#include "object/methods.h"
#include "object/object.h"
#include "string/str.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/options.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define REPEATS 9
#define SEED_TARGET_BYTES (256u * 1024u)
#define MAX_SEEDS 16

typedef struct {
  const char * name;
  /** Performs @p iterations units of work; returns a value derived from all
   *  of it so the compiler cannot discard the loop, and stores in @p elapsed
   *  the nanoseconds the measured part took (setup is not in it). */
  uint64_t (*run)(uint64_t iterations, double * elapsed);
  /** Bytes of input one unit processes; 0 when not a throughput case. */
  uint64_t (*bytes_per_iter)(void);
  /** Tokens one unit processes; NULL when the case does not tokenize. */
  uint64_t (*tokens_per_iter)(void);
  uint64_t iterations;       /* per repeat, full run */
  uint64_t smoke_iterations; /* per repeat, --smoke */
} Case;

/* A case that cannot set itself up must not report a short, fast run as a
 * measurement. */
static _Noreturn void setup_failed(const char * what) {
  fprintf(stderr, "bench: setup failed: %s\n", what);
  abort();
}

static double now_ns(void) {
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
    return 0.0;
  }
  return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* xorshift64: one dependent chain of shifts and xors per step. The chain is
 * serial on purpose, so the figure is latency-bound and does not move with
 * how wide the host's execution units are. */
static uint64_t calibration_run(uint64_t iterations, double * elapsed) {
  uint64_t x = 0x9E3779B97F4A7C15ull;
  double start = now_ns();
  for (uint64_t i = 0; i < iterations; i++) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
  }
  *elapsed = now_ns() - start;
  return x;
}

/* ---- The seed set ------------------------------------------------------- */

static const char * seed_dir = "bench/seeds";

typedef struct {
  char name[64];
  char * utf8;        /* the seed repeated to about SEED_TARGET_BYTES */
  size_t utf8_bytes;
  uint16_t * utf16;   /* the same text, transcoded */
  size_t utf16_units;
  GLECMA_Source * source8;  /* made at setup, for the tokenizer cases */
  GLECMA_Source * source16;
  uint64_t tokens;    /* tokens in one reading of the text */
} Seed;

static Seed seeds[MAX_SEEDS];
static size_t seed_count = 0;
static bool seeds_loaded = false;

/* The first DECODE_SEEDS are the decoder cases' workload; every one is the
 * tokenizer cases'. */
#define DECODE_SEEDS 3
static const char * const seed_names[] = {"ascii.js", "multibyte.js", "terminators.js", "tokens.js", "minified.js"};

/* A complete seed is whole code points, so repeating it keeps the text valid. */
static void load_seed(Seed * s, const char * name) {
  char path[512];
  if (snprintf(path, sizeof(path), "%s/%s", seed_dir, name) >= (int)sizeof(path)) {
    setup_failed("seed path too long");
  }
  FILE * f = fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "bench: cannot open seed %s (run from the library root or pass --seeds)\n", path);
    setup_failed("seed missing");
  }
  char raw[4096];
  size_t n = fread(raw, 1, sizeof(raw), f);
  if (ferror(f) || n == 0 || !feof(f)) {
    setup_failed("seed unreadable, empty or larger than 4 KiB");
  }
  fclose(f);

  /* Each copy is a block of its own: a seed that declares a let, a const, a
   * class or (in strict code) a function would otherwise declare it again in
   * every copy, which is an early error. */
  static const char open_block[] = "{\n";
  static const char close_block[] = "\n}\n";
  const size_t unit = n + (sizeof(open_block) - 1) + (sizeof(close_block) - 1);
  size_t copies = (SEED_TARGET_BYTES + unit - 1) / unit;
  s->utf8_bytes = copies * unit;
  s->utf8 = malloc(s->utf8_bytes);
  if (!s->utf8) {
    setup_failed("out of memory");
  }
  for (size_t i = 0; i < copies; i++) {
    char * at = s->utf8 + i * unit;
    memcpy(at, open_block, sizeof(open_block) - 1);
    memcpy(at + sizeof(open_block) - 1, raw, n);
    memcpy(at + sizeof(open_block) - 1 + n, close_block, sizeof(close_block) - 1);
  }

  /* Transcode, so the UTF-16 case measures the same text. */
  s->utf16 = malloc(s->utf8_bytes * sizeof(uint16_t));
  if (!s->utf16) {
    setup_failed("out of memory");
  }
  size_t out = 0;
  for (size_t i = 0; i < s->utf8_bytes;) {
    unsigned char c = (unsigned char)s->utf8[i];
    uint32_t cp;
    size_t len;
    if (c < 0x80) { cp = c; len = 1; }
    else if ((c & 0xE0) == 0xC0) { cp = c & 0x1Fu; len = 2; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0Fu; len = 3; }
    else { cp = c & 0x07u; len = 4; }
    if (i + len > s->utf8_bytes) {
      setup_failed("seed is not whole UTF-8");
    }
    for (size_t k = 1; k < len; k++) {
      cp = (cp << 6) | ((unsigned char)s->utf8[i + k] & 0x3Fu);
    }
    if (cp >= 0x10000u) {
      cp -= 0x10000u;
      s->utf16[out++] = (uint16_t)(0xD800u + (cp >> 10));
      s->utf16[out++] = (uint16_t)(0xDC00u + (cp & 0x3FFu));
    }
    else {
      s->utf16[out++] = (uint16_t)cp;
    }
    i += len;
  }
  s->utf16_units = out;
  snprintf(s->name, sizeof(s->name), "%s", name);

  /* The tokenizer cases read sources that already exist. */
  if (glecma_source_create_utf8(s->utf8, s->utf8_bytes, NULL, NULL, NULL, &s->source8) != GLECMA_OK ||
      glecma_source_create_utf16(s->utf16, s->utf16_units, NULL, NULL, NULL, &s->source16) != GLECMA_OK) {
    setup_failed("a seed was refused by the library");
  }
}

static void load_seeds(void) {
  if (seeds_loaded) {
    return;
  }
  for (size_t i = 0; i < sizeof(seed_names) / sizeof(seed_names[0]); i++) {
    load_seed(&seeds[seed_count++], seed_names[i]);
  }
  seeds_loaded = true;
}

/* One unit of work is one source created from every seed, then released. */
static uint64_t decode_run(uint64_t iterations, double * elapsed, bool utf16) {
  load_seeds();
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t i = 0; i < iterations; i++) {
    for (size_t s = 0; s < DECODE_SEEDS; s++) {
      GLECMA_Source * src = NULL;
      GLECMA_Result r = utf16
          ? glecma_source_create_utf16(seeds[s].utf16, seeds[s].utf16_units, NULL, NULL, NULL, &src)
          : glecma_source_create_utf8(seeds[s].utf8, seeds[s].utf8_bytes, NULL, NULL, NULL, &src);
      if (r != GLECMA_OK) {
        setup_failed("a seed was refused by the library");
      }
      sink += glecma_source_code_points(src) + glecma_source_lines(src);
      glecma_source_release(src);
    }
  }
  *elapsed = now_ns() - start;
  return sink;
}

static uint64_t decode_utf8_run(uint64_t iterations, double * elapsed) {
  return decode_run(iterations, elapsed, false);
}

static uint64_t decode_utf16_run(uint64_t iterations, double * elapsed) {
  return decode_run(iterations, elapsed, true);
}

static uint64_t decode_utf8_bytes(void) {
  load_seeds();
  uint64_t total = 0;
  for (size_t s = 0; s < DECODE_SEEDS; s++) {
    total += seeds[s].utf8_bytes;
  }
  return total;
}

static uint64_t decode_utf16_bytes(void) {
  load_seeds();
  uint64_t total = 0;
  for (size_t s = 0; s < DECODE_SEEDS; s++) {
    total += seeds[s].utf16_units * sizeof(uint16_t);
  }
  return total;
}


/* ---- The tokenizer ------------------------------------------------------- */

static bool count_token(void * context, const GLECMA_Token * token) {
  (void)token;
  ++*(uint64_t *)context;
  return true;
}

/* One reading of a source to its end, in the division goal after names and
 * the regular expression goal elsewhere (the library's test driver). Returns
 * the number of tokens. */
static uint64_t read_tokens(const GLECMA_Source * source) {
  GLECMA_Lexer lexer;
  if (glecma_lexer_open(&lexer, source, NULL, 0, NULL) != GLECMA_OK) {
    setup_failed("the tokenizer would not open");
  }
  uint64_t tokens = 0;
  if (glecma_lexer_run(&lexer, count_token, &tokens) != GLECMA_OK) {
    setup_failed("a seed was refused by the tokenizer");
  }
  return tokens;
}

/* One unit of work is every seed read to its end. */
static uint64_t tokenize_run(uint64_t iterations, double * elapsed, bool utf16) {
  load_seeds();
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t i = 0; i < iterations; i++) {
    for (size_t s = 0; s < seed_count; s++) {
      sink += read_tokens(utf16 ? seeds[s].source16 : seeds[s].source8);
    }
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* One unit of work is the source identity of every seed: what a load path
 * computes to name a source, beside the decode and the parse of the same
 * bytes. */
static uint64_t identity_run(uint64_t iterations, double * elapsed, bool utf16) {
  load_seeds();
  uint64_t sink = 0;
  const GLECMA_IdentityOptions options = {GLECMA_PARSE_SCRIPT, 0, 0, 0, NULL, 0, NULL};
  double start = now_ns();
  for (uint64_t i = 0; i < iterations; i++) {
    for (size_t s = 0; s < seed_count; s++) {
      uint8_t identity[GLECMA_IDENTITY_SIZE];
      if (glecma_source_identity(utf16 ? seeds[s].source16 : seeds[s].source8, &options, identity) != GLECMA_OK) {
        setup_failed("a source identity was refused");
      }
      sink += identity[0];
    }
  }
  *elapsed = now_ns() - start;
  return sink;
}

static uint64_t identity_utf8_run(uint64_t iterations, double * elapsed) {
  return identity_run(iterations, elapsed, false);
}

static uint64_t identity_utf16_run(uint64_t iterations, double * elapsed) {
  return identity_run(iterations, elapsed, true);
}

static uint64_t tokenize_utf8_run(uint64_t iterations, double * elapsed) {
  return tokenize_run(iterations, elapsed, false);
}

static uint64_t tokenize_utf16_run(uint64_t iterations, double * elapsed) {
  return tokenize_run(iterations, elapsed, true);
}

static uint64_t tokenize_utf8_bytes(void) {
  load_seeds();
  uint64_t total = 0;
  for (size_t s = 0; s < seed_count; s++) {
    total += seeds[s].utf8_bytes;
  }
  return total;
}

static uint64_t tokenize_utf16_bytes(void) {
  load_seeds();
  uint64_t total = 0;
  for (size_t s = 0; s < seed_count; s++) {
    total += seeds[s].utf16_units * sizeof(uint16_t);
  }
  return total;
}

static uint64_t tokenize_tokens(void) {
  load_seeds();
  uint64_t total = 0;
  for (size_t s = 0; s < seed_count; s++) {
    total += read_tokens(seeds[s].source8);
  }
  return total;
}

/* ---- The parser ---------------------------------------------------------- */

#include "parse/parse_internal.h"

/* One unit of work is every seed parsed to a tree. The trees are released
 * after the clock stops; the destruction case is the other way round. */
static uint64_t parse_run(uint64_t iterations, double * elapsed, bool utf16,
    uint32_t internal) {
  load_seeds();
  uint64_t sink = 0;
  double total = 0.0;
  GLECMA_Tree * trees[MAX_SEEDS];
  for (uint64_t i = 0; i < iterations; i++) {
    double start = now_ns();
    for (size_t s = 0; s < seed_count; s++) {
      GLECMA_Source * source = utf16 ? seeds[s].source16 : seeds[s].source8;
      GLECMA_Failure failure = GLECMA_FAILURE_INIT;
      if (glecma_parse_internal(source, NULL, NULL, internal, &failure, &trees[s]) != GLECMA_OK) {
        setup_failed("a seed was refused by the parser");
      }
    }
    total += now_ns() - start;
    for (size_t s = 0; s < seed_count; s++) {
      sink += glecma_node_end(glecma_tree_root(trees[s]));
      glecma_tree_destroy(trees[s]);
    }
  }
  *elapsed = total;
  return sink;
}

static uint64_t parse_utf8_run(uint64_t iterations, double * elapsed) {
  return parse_run(iterations, elapsed, false, 0);
}

static uint64_t parse_utf16_run(uint64_t iterations, double * elapsed) {
  return parse_run(iterations, elapsed, true, 0);
}

static uint64_t parse_checking_utf8_run(uint64_t iterations, double * elapsed) {
  return parse_run(iterations, elapsed, false, GLECMA_PARSE_INTERNAL_CHECKING);
}

/* One unit of work is every seed's tree released; the parse that made it is
 * not in the clock. */
static uint64_t tree_destroy_run(uint64_t iterations, double * elapsed) {
  load_seeds();
  uint64_t sink = 0;
  double total = 0.0;
  GLECMA_Tree * trees[MAX_SEEDS];
  for (uint64_t i = 0; i < iterations; i++) {
    for (size_t s = 0; s < seed_count; s++) {
      if (glecma_parse(seeds[s].source8, NULL, NULL, NULL, &trees[s]) != GLECMA_OK) {
        setup_failed("a seed was refused by the parser");
      }
      sink += glecma_node_end(glecma_tree_root(trees[s]));
    }
    double start = now_ns();
    for (size_t s = 0; s < seed_count; s++) {
      glecma_tree_destroy(trees[s]);
    }
    total += now_ns() - start;
  }
  *elapsed = total;
  return sink;
}

/* ---- The Module goal and the function re-parse -------------------------- */

#include "../tests/reparse_support.h"

/* A module of about SEED_TARGET_BYTES: imports with attributes, exports of
 * each form, top-level await and import.meta, each copy with names of its own
 * (a module's declarations are unique). */
static GLECMA_Source * module_source = NULL;
static size_t module_bytes = 0;

/* Copies `text`, writing the number `index` where it has an `@`. */
static size_t expand(char * out, size_t room, const char * text, unsigned index) {
  size_t length = 0;
  for (; *text != '\0'; text++) {
    if (*text == '@') {
      int n = snprintf(out + length, room - length, "%u", index);
      if (n < 0 || (size_t)n >= room - length) {
        setup_failed("the module seed overflowed");
      }
      length += (size_t)n;
    } else {
      if (length + 1 >= room) {
        setup_failed("the module seed overflowed");
      }
      out[length++] = *text;
    }
  }
  out[length] = '\0';
  return length;
}

static void load_module(void) {
  if (module_source != NULL) {
    return;
  }
  static const char * const lines[] = {
    "import d@, {a@ as b@, 'str name' as c@} from 'm@.js' with {type: 'json', kind@: 'x'};\n",
    "import * as ns@ from 'n@.js';\n",
    "export function f@(x, y = b@) { return x + y + c@ + d@; }\n",
    "export const k@ = await ns@.load(import.meta.url, `t${f@(1)}`);\n",
    "export {b@ as e@, c@ as 'q r@'};\n",
    "export * as w@ from 'o@.js';\n",
    "export class K@ extends d@ { #p = 1; static { this.s = f@; } get p() { return this.#p; } }\n",
  };
  size_t capacity = SEED_TARGET_BYTES + 4096, length = 0;
  char * text = malloc(capacity);
  if (text == NULL) {
    setup_failed("out of memory");
  }
  for (unsigned i = 0; length + 1024 < capacity; i++) {
    for (size_t k = 0; k < sizeof(lines) / sizeof(lines[0]); k++) {
      length += expand(text + length, capacity - length, lines[k], i);
    }
  }
  /* A module exports `default` once. */
  length += expand(text + length, capacity - length, "export default class Z extends d0 {}\n", 0);
  module_bytes = length;
  if (glecma_source_create_utf8(text, length, NULL, NULL, NULL, &module_source) != GLECMA_OK) {
    setup_failed("the module was refused by the library");
  }
  free(text);
}

static uint64_t parse_module_run(uint64_t iterations, double * elapsed) {
  load_module();
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  options.goal = GLECMA_PARSE_MODULE;
  uint64_t sink = 0;
  double total = 0.0;
  for (uint64_t i = 0; i < iterations; i++) {
    GLECMA_Tree * tree = NULL;
    double start = now_ns();
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    if (glecma_parse(module_source, &options, NULL, &failure, &tree) != GLECMA_OK) {
      fprintf(stderr, "bench: %s at %zu\n", failure.message ? failure.message : "?", failure.location.offset);
      setup_failed("the module was refused by the parser");
    }
    total += now_ns() - start;
    sink += glecma_node_end(glecma_tree_root(tree));
    glecma_tree_destroy(tree);
  }
  *elapsed = total;
  return sink;
}

static uint64_t module_bytes_per_iter(void) {
  load_module();
  return module_bytes;
}

/* One unit of work is every function of every seed read again from its range, in the context it had.
 * The functions are found once, outside the clock, by the walk the re-parse gate uses. */
static RpJob * reparse_jobs[MAX_SEEDS];
static size_t reparse_counts[MAX_SEEDS];
static uint64_t reparse_total_bytes = 0;
static bool reparse_ready = false;

static void load_reparse(void) {
  if (reparse_ready) {
    return;
  }
  load_seeds();
  for (size_t s = 0; s < seed_count; s++) {
    GLECMA_Tree * tree = NULL;
    char message[200];
    if (glecma_parse(seeds[s].source8, NULL, NULL, NULL, &tree) != GLECMA_OK ||
        rp_collect(seeds[s].source8, tree, &reparse_jobs[s], &reparse_counts[s], message, sizeof message) != 0) {
      setup_failed("a seed's functions could not be found");
    }
    for (size_t j = 0; j < reparse_counts[s]; j++) {
      reparse_total_bytes += reparse_jobs[s][j].context.end - reparse_jobs[s][j].context.start;
    }
    /* The private names of a job point into this tree's texts: it lives as long as the process. */
    (void)tree;
  }
  uint64_t functions = 0;
  for (size_t s = 0; s < seed_count; s++) {
    functions += reparse_counts[s];
  }
  fprintf(stderr, "bench: the re-parse case reads %llu functions, %llu bytes of function text, per unit\n",
      (unsigned long long)functions, (unsigned long long)reparse_total_bytes);
  reparse_ready = true;
}

static uint64_t reparse_run(uint64_t iterations, double * elapsed) {
  load_reparse();
  uint64_t sink = 0;
  double total = 0.0;
  GLECMA_Tree ** trees = NULL;
  size_t room = 0;
  for (size_t s = 0; s < seed_count; s++) {
    room += reparse_counts[s];
  }
  trees = (GLECMA_Tree **)malloc((room == 0 ? 1 : room) * sizeof(*trees));
  if (trees == NULL || room == 0) {
    setup_failed("no function to read again, or out of memory");
  }
  for (uint64_t i = 0; i < iterations; i++) {
    size_t at = 0;
    double start = now_ns();
    for (size_t s = 0; s < seed_count; s++) {
      for (size_t j = 0; j < reparse_counts[s]; j++) {
        GLECMA_Failure failure = GLECMA_FAILURE_INIT;
        if (glecma_parse_function(seeds[s].source8, &reparse_jobs[s][j].context, NULL, NULL, &failure,
                &trees[at]) != GLECMA_OK) {
          fprintf(stderr, "bench: %s (kind %u, flags %x, [%llu,%llu)) in %s\n",
              failure.message ? failure.message : "?", (unsigned)reparse_jobs[s][j].context.kind,
              (unsigned)reparse_jobs[s][j].context.flags,
              (unsigned long long)reparse_jobs[s][j].context.start,
              (unsigned long long)reparse_jobs[s][j].context.end, seeds[s].name);
          setup_failed("a function was refused when read again");
        }
        at++;
      }
    }
    total += now_ns() - start;
    for (size_t k = 0; k < at; k++) {
      sink += glecma_node_end(glecma_tree_root(trees[k]));
      glecma_tree_destroy(trees[k]);
    }
  }
  free(trees);
  *elapsed = total;
  return sink;
}

static uint64_t reparse_bytes_per_iter(void) {
  load_reparse();
  return reparse_total_bytes;
}

/* ---- The value operations (M2 on) ---------------------------------------- */

static GRCORE_Group * value_group = NULL;
static GRCORE_Context * value_ctx = NULL;
static GLECMA_Agent * value_agent = NULL;

static void load_agent(void) {
  if (value_agent != NULL) {
    return;
  }
  GRHEAP_Options * h = NULL;
  GRHEAP_Heap * heap = NULL;
  if (grcore_group_create(NULL, NULL, &value_group) != GRCORE_OK ||
      grcore_context_create(value_group, NULL, &value_ctx) != GRCORE_OK ||
      grheap_options_create(NULL, &h) != GRHEAP_OK) {
    setup_failed("a context for the value cases");
  }
  grheap_options_set_torture(h, false);
  grheap_options_set_verify(h, GRHEAP_VERIFY_OFF);
  grheap_options_set_mark_torture(h, GRHEAP_MARK_TORTURE_OFF);
  if (grheap_heap_create(value_ctx, h, &heap) != GRHEAP_OK ||
      glecma_agent_attach(value_ctx, NULL, &value_agent) != GLECMA_OK) {
    setup_failed("a heap and an agent for the value cases");
  }
  grheap_options_destroy(h);
  if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
    setup_failed("a scope for the value cases");
  }
}

#define VALUE_POP 4096u
static double value_doubles[VALUE_POP];

static void load_value_population(void) {
  static bool ready = false;
  if (ready) {
    return;
  }
  uint64_t x = 0x9E3779B97F4A7C15ull;
  for (unsigned i = 0; i < VALUE_POP; i++) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    /* Half integral (the int32 form), half not. */
    value_doubles[i] = (i & 1u) ? (double)(int32_t)(x % 100000u) : (double)(x % 100000u) / 7.0;
  }
  ready = true;
}

/* One unit: a Number made from each double of the population. */
static uint64_t value_number_run(uint64_t iterations, double * elapsed) {
  load_value_population();
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    for (unsigned i = 0; i < VALUE_POP; i++) {
      sink += glecma_number(value_doubles[i]);
    }
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* One unit: every word of the population classed and read as its kind. */
static uint64_t value_classify_run(uint64_t iterations, double * elapsed) {
  load_value_population();
  static GLECMA_Value words[VALUE_POP];
  for (unsigned i = 0; i < VALUE_POP; i++) {
    words[i] = (i % 3u) == 0 ? glecma_number(value_doubles[i]) : (i % 3u) == 1 ? GLECMA_TRUE : GLECMA_UNDEFINED;
  }
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    double sum = 0.0;
    for (unsigned i = 0; i < VALUE_POP; i++) {
      GLECMA_Value v = words[i];
      if (glecma_value_is_number(v)) {
        sum += glecma_number_value(v);
      } else if (glecma_value_is_boolean(v)) {
        sink += v == GLECMA_TRUE;
      } else if (glecma_value_is_reference(v)) {
        sink += 3;
      }
    }
    sink += (uint64_t)sum;
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* One unit: a scope opened, eight handles made and read, the scope closed. */
static uint64_t handle_scope_run(uint64_t iterations, double * elapsed) {
  load_agent();
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
      setup_failed("a scope");
    }
    for (unsigned i = 0; i < 8; i++) {
      GLECMA_Handle h;
      GLECMA_Value v;
      if (glecma_handle_new(value_agent, GLECMA_TRUE, &h, NULL) != GLECMA_OK ||
          glecma_handle_get(value_agent, h, &v) != GLECMA_OK) {
        setup_failed("a handle");
      }
      sink += v;
    }
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* One unit: 256 words stored into a slot array through the store entry, half
 * of them references. */
static uint64_t slots_store_run(uint64_t iterations, double * elapsed) {
  load_agent();
  load_value_population();
  GLECMA_Handle a, b;
  if (glecma_scope_open(value_agent, NULL) != GLECMA_OK || glecma_slots_new(value_agent, 256, &a, NULL) != GLECMA_OK ||
      glecma_slots_new(value_agent, 1, &b, NULL) != GLECMA_OK) {
    setup_failed("the slot arrays");
  }
  GLECMA_Value ref;
  glecma_handle_get(value_agent, b, &ref);
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    for (uint32_t i = 0; i < 256; i++) {
      GLECMA_Value v = (i & 1u) ? ref : glecma_number(value_doubles[i]);
      if (glecma_slots_set(value_agent, a, i, v) != GLECMA_OK) {
        setup_failed("a store");
      }
    }
    GLECMA_Value v;
    glecma_slots_get(value_agent, a, (uint32_t)(it % 256u), &v);
    sink += v;
  }
  *elapsed = now_ns() - start;
  glecma_scope_close(value_agent);
  return sink;
}

/* One unit: a slot array of sixteen words made in a scope of its own (an
 * allocation, a GC point, and sixteen initializing stores). */
static uint64_t slots_new_run(uint64_t iterations, double * elapsed) {
  load_agent();
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    GLECMA_Handle a;
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK || glecma_slots_new(value_agent, 16, &a, NULL) != GLECMA_OK) {
      setup_failed("a slot array");
    }
    sink += a;
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* One unit: two strings of 64 Latin-1 units concatenated, in a scope of its
 * own (an allocation, a GC point, and the copy of both operands). */
static uint64_t string_concat_run(uint64_t iterations, double * elapsed) {
  load_agent();
  static const uint8_t text[65] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";
  GLECMA_Handle a, b;
  if (glecma_scope_open(value_agent, NULL) != GLECMA_OK ||
      glecma_string_from_latin1(value_agent, text, 64, &a, NULL) != GLECMA_OK ||
      glecma_string_from_latin1(value_agent, text, 64, &b, NULL) != GLECMA_OK) {
    setup_failed("the strings");
  }
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    GLECMA_Handle c;
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK || glecma_string_concat(value_agent, a, b, &c, NULL) != GLECMA_OK) {
      setup_failed("a concatenation");
    }
    sink += c;
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  glecma_scope_close(value_agent);
  return sink;
}

/* One unit: a string grown by appending an 8-unit piece 1024 times
 * (`s = s + piece`), each step a new flat string: the baseline the rope
 * decision is taken against. */
static uint64_t string_append_run(uint64_t iterations, double * elapsed) {
  load_agent();
  static const uint8_t piece[9] = "pieces, ";
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    GLECMA_Handle s, p;
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK ||
        glecma_string_from_latin1(value_agent, NULL, 0, &s, NULL) != GLECMA_OK ||
        glecma_string_from_latin1(value_agent, piece, 8, &p, NULL) != GLECMA_OK) {
      setup_failed("the strings");
    }
    for (unsigned i = 0; i < 1024; i++) {
      GLECMA_Handle grown;
      GLECMA_Value v;
      if (glecma_scope_open(value_agent, NULL) != GLECMA_OK ||
          glecma_string_concat(value_agent, s, p, &grown, NULL) != GLECMA_OK ||
          glecma_handle_get(value_agent, grown, &v) != GLECMA_OK || glecma_handle_set(value_agent, s, v) != GLECMA_OK) {
        setup_failed("an append");
      }
      glecma_scope_close(value_agent);
    }
    uint32_t n = 0;
    glecma_string_length(value_agent, s, &n);
    sink += n;
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* The 256 names the atom cases intern: eight Latin-1 bytes each, the
 * little-endian bytes of a counter (every byte value is a Latin-1 unit). */
static void atom_name(uint64_t counter, uint8_t name[8]) {
  for (unsigned b = 0; b < 8; b++) {
    name[b] = (uint8_t)(counter >> (8 * b));
  }
}

/* One unit: 256 names that are already atoms interned again from their
 * Latin-1 units (a hash, a probe and a comparison of the units, a handle):
 * the lookup a property access by name pays when its name is not yet a key. */
static uint64_t atom_hit_run(uint64_t iterations, double * elapsed) {
  load_agent();
  GLECMA_Handle keep;
  if (glecma_scope_open(value_agent, NULL) != GLECMA_OK || glecma_slots_new(value_agent, 256, &keep, NULL) != GLECMA_OK) {
    setup_failed("the slot array");
  }
  for (uint32_t i = 0; i < 256; i++) {
    uint8_t name[8];
    GLECMA_Handle a;
    GLECMA_Value v;
    atom_name(i, name);
    if (glecma_atom_from_latin1(value_agent, name, 8, &a, NULL) != GLECMA_OK ||
        glecma_handle_get(value_agent, a, &v) != GLECMA_OK || glecma_slots_set(value_agent, keep, i, v) != GLECMA_OK) {
      setup_failed("an atom");
    }
  }
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
      setup_failed("a scope");
    }
    for (uint32_t i = 0; i < 256; i++) {
      uint8_t name[8];
      GLECMA_Handle a;
      atom_name(i, name);
      if (glecma_atom_from_latin1(value_agent, name, 8, &a, NULL) != GLECMA_OK) {
        setup_failed("an intern");
      }
      sink += a;
    }
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  glecma_scope_close(value_agent);
  return sink;
}

/* One unit: 256 names that are not atoms interned in a scope of their own and
 * dropped (a miss, a string made with the long-lifetime hint, a slot filled,
 * and in time the table's builds and the collection of the dead atoms). */
static uint64_t atom_new_run(uint64_t iterations, double * elapsed) {
  load_agent();
  static uint64_t counter = UINT64_C(1) << 32; /* past the hit case's names */
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
      setup_failed("a scope");
    }
    for (uint32_t i = 0; i < 256; i++) {
      uint8_t name[8];
      GLECMA_Handle a;
      atom_name(counter++, name);
      if (glecma_atom_from_latin1(value_agent, name, 8, &a, NULL) != GLECMA_OK) {
        setup_failed("an intern");
      }
      sink += a;
    }
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* ---- Objects -------------------------------------------------------------------------- */

static GLECMA_Handle object_keys = GLECMA_NO_HANDLE;  /* p0..p7 as key words, in a slot array */
static GLECMA_Handle object_eight = GLECMA_NO_HANDLE; /* an object with p0..p7 */
static GLECMA_Handle object_deep = GLECMA_NO_HANDLE;  /* four levels below one with "deep" */
static GLECMA_Handle object_deep_key = GLECMA_NO_HANDLE;

static GLECMA_Handle object_key(uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  GLECMA_Handle h;
  if (glecma_slots_get(value_agent, object_keys, i, &v) != GLECMA_OK ||
      glecma_handle_new(value_agent, v, &h, NULL) != GLECMA_OK) {
    setup_failed("a key handle");
  }
  return h;
}

static void object_add(GLECMA_Handle o, GLECMA_Handle k, int32_t v) {
  GLECMA_Handle vh;
  bool ok = false;
  if (glecma_handle_new(value_agent, glecma_number_from_int32(v), &vh, NULL) != GLECMA_OK) {
    setup_failed("a value handle");
  }
  GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                     GLECMA_DESC_CONFIGURABLE,
      true, true, true, vh, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
  if (glecma_object_define_own_property(value_agent, o, k, &d, &ok, NULL) != GLECMA_OK || !ok) {
    setup_failed("a define");
  }
}

static void load_objects(void) {
  load_agent();
  if (object_keys != GLECMA_NO_HANDLE) {
    return;
  }
  if (glecma_slots_new(value_agent, 8, &object_keys, NULL) != GLECMA_OK) {
    setup_failed("the keys");
  }
  for (uint32_t i = 0; i < 8; i++) {
    uint8_t name[2] = {'p', (uint8_t)('0' + i)};
    GLECMA_Handle k;
    GLECMA_Value v;
    if (glecma_key_from_latin1(value_agent, name, 2, &k, NULL) != GLECMA_OK ||
        glecma_handle_get(value_agent, k, &v) != GLECMA_OK || glecma_slots_set(value_agent, object_keys, i, v) != GLECMA_OK) {
      setup_failed("a key");
    }
  }
  if (glecma_object_new(value_agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &object_eight, NULL) != GLECMA_OK) {
    setup_failed("an object");
  }
  for (uint32_t i = 0; i < 8; i++) {
    object_add(object_eight, object_key(i), (int32_t)i);
  }
  if (glecma_key_from_latin1(value_agent, (const uint8_t *)"deep", 4, &object_deep_key, NULL) != GLECMA_OK) {
    setup_failed("a key");
  }
  GLECMA_Handle top;
  if (glecma_object_new(value_agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &top, NULL) != GLECMA_OK) {
    setup_failed("an object");
  }
  object_add(top, object_deep_key, 4);
  object_deep = top;
  for (int i = 0; i < 4; i++) {
    GLECMA_Handle below;
    if (glecma_object_new(value_agent, GLECMA_OBJECT_TYPE_ORDINARY, object_deep, &below, NULL) != GLECMA_OK) {
      setup_failed("an object");
    }
    object_add(below, object_key(0), i);
    object_deep = below;
  }
}

/* One unit: an object made and given eight data properties, in a scope of
 * its own (after the first, every transition is found in the table). */
static uint64_t object_create_run(uint64_t iterations, double * elapsed) {
  load_objects();
  GLECMA_Handle keys[8];
  for (uint32_t i = 0; i < 8; i++) {
    keys[i] = object_key(i);
  }
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
      setup_failed("a scope");
    }
    GLECMA_Handle o;
    if (glecma_object_new(value_agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &o, NULL) != GLECMA_OK) {
      setup_failed("an object");
    }
    for (uint32_t i = 0; i < 8; i++) {
      object_add(o, keys[i], (int32_t)i);
    }
    sink += o;
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* One unit: 256 gets of own data properties of an eight-property object. */
static uint64_t object_get_own_run(uint64_t iterations, double * elapsed) {
  load_objects();
  GLECMA_Handle keys[8];
  for (uint32_t i = 0; i < 8; i++) {
    keys[i] = object_key(i);
  }
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
      setup_failed("a scope");
    }
    for (uint32_t i = 0; i < 256; i++) {
      GLECMA_GetResult r;
      if (glecma_object_get(value_agent, object_eight, keys[i & 7u], object_eight, &r, NULL) != GLECMA_OK) {
        setup_failed("a get");
      }
      sink += r.handle;
    }
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* One unit: 256 gets of a property four prototypes up. */
static uint64_t object_get_chain_run(uint64_t iterations, double * elapsed) {
  load_objects();
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
      setup_failed("a scope");
    }
    for (uint32_t i = 0; i < 256; i++) {
      GLECMA_GetResult r;
      if (glecma_object_get(value_agent, object_deep, object_deep_key, object_deep, &r, NULL) != GLECMA_OK) {
        setup_failed("a get");
      }
      sink += r.handle;
    }
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* One unit: 256 sets of existing writable data properties. */
static uint64_t object_set_run(uint64_t iterations, double * elapsed) {
  load_objects();
  GLECMA_Handle keys[8];
  for (uint32_t i = 0; i < 8; i++) {
    keys[i] = object_key(i);
  }
  GLECMA_Handle v;
  if (glecma_handle_new(value_agent, glecma_number_from_int32(9), &v, NULL) != GLECMA_OK) {
    setup_failed("a value");
  }
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
      setup_failed("a scope");
    }
    for (uint32_t i = 0; i < 256; i++) {
      GLECMA_SetResult r;
      if (glecma_object_set(value_agent, object_eight, keys[i & 7u], v, object_eight, &r, NULL) != GLECMA_OK || !r.ok) {
        setup_failed("a set");
      }
      sink += r.ok;
    }
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* One unit: 256 [[HasProperty]] of own properties, or of one four prototypes up. */
static uint64_t object_has_run(uint64_t iterations, double * elapsed, GLECMA_Handle object, const GLECMA_Handle * keys,
    uint32_t nkeys) {
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    for (uint32_t i = 0; i < 256; i++) {
      bool has = false;
      if (glecma_object_has_property(value_agent, object, keys[i % nkeys], &has, NULL) != GLECMA_OK || !has) {
        setup_failed("a has");
      }
      sink += has;
    }
  }
  *elapsed = now_ns() - start;
  return sink;
}

static uint64_t object_has_own_run(uint64_t iterations, double * elapsed) {
  load_objects();
  GLECMA_Handle keys[8];
  for (uint32_t i = 0; i < 8; i++) {
    keys[i] = object_key(i);
  }
  return object_has_run(iterations, elapsed, object_eight, keys, 8);
}

static uint64_t object_has_chain_run(uint64_t iterations, double * elapsed) {
  load_objects();
  return object_has_run(iterations, elapsed, object_deep, &object_deep_key, 1);
}

/* One unit: 256 O.[[Get]] or O.[[Set]] through the object's method table, the
 * outcome's handles made once a unit, as a caller that keeps them would. */
static uint64_t object_dispatch_run(uint64_t iterations, double * elapsed, int set) {
  load_objects();
  GLECMA_Handle keys[8];
  for (uint32_t i = 0; i < 8; i++) {
    keys[i] = object_key(i);
  }
  GLECMA_Handle v;
  if (glecma_handle_new(value_agent, glecma_number_from_int32(9), &v, NULL) != GLECMA_OK) {
    setup_failed("a value");
  }
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
      setup_failed("a scope");
    }
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    for (uint32_t i = 0; i < 256; i++) {
      GLECMA_Result r = set ? glecma_obj_set(value_agent, object_eight, keys[i & 7u], v, object_eight, &o, NULL)
                            : glecma_obj_get(value_agent, object_eight, keys[i & 7u], object_eight, &o, NULL);
      if (r != GLECMA_OK || o.completion != GLECMA_DONE) {
        setup_failed("a dispatch");
      }
      sink += o.value;
    }
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  return sink;
}

static uint64_t object_dispatch_get_run(uint64_t iterations, double * elapsed) {
  return object_dispatch_run(iterations, elapsed, 0);
}

static uint64_t object_dispatch_set_run(uint64_t iterations, double * elapsed) {
  return object_dispatch_run(iterations, elapsed, 1);
}

/* One unit: 256 loads through one location record (lookup once per unit). */
static uint64_t object_location_run(uint64_t iterations, double * elapsed) {
  load_objects();
  GLECMA_Handle k = object_key(5);
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
      setup_failed("a scope");
    }
    GLECMA_PropertyLocation loc;
    if (glecma_object_lookup(value_agent, object_eight, k, &loc, NULL) != GLECMA_OK || !loc.issued) {
      setup_failed("a lookup");
    }
    for (uint32_t i = 0; i < 256; i++) {
      bool taken = false;
      GLECMA_Handle v;
      if (glecma_location_load(value_agent, &loc, &taken, &v, NULL) != GLECMA_OK || !taken) {
        setup_failed("a load");
      }
      sink += v;
      glecma_handle_drop_last(value_agent);
    }
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  return sink;
}

/* One unit: a dictionary object given 64 properties, each deleted again in
 * the order made (entries emptied from the front, then compacted). */
static uint64_t object_dictionary_run(uint64_t iterations, double * elapsed) {
  load_objects();
  GLECMA_ShapeThresholds saved, dict;
  glecma_agent_shape_thresholds(value_agent, &saved);
  dict = saved;
  dict.dictionary_properties = 0;
  glecma_agent_set_shape_thresholds(value_agent, &dict);
  GLECMA_Handle keys;
  if (glecma_slots_new(value_agent, 64, &keys, NULL) != GLECMA_OK) {
    setup_failed("the keys");
  }
  for (uint32_t i = 0; i < 64; i++) {
    GLECMA_Handle k;
    GLECMA_Value v;
    if (glecma_key_from_uint64(value_agent, 1000u + i, &k, NULL) != GLECMA_OK ||
        glecma_handle_get(value_agent, k, &v) != GLECMA_OK || glecma_slots_set(value_agent, keys, i, v) != GLECMA_OK) {
      setup_failed("a key");
    }
  }
  uint64_t sink = 0;
  double start = now_ns();
  for (uint64_t it = 0; it < iterations; it++) {
    if (glecma_scope_open(value_agent, NULL) != GLECMA_OK) {
      setup_failed("a scope");
    }
    GLECMA_Handle o;
    if (glecma_object_new(value_agent, GLECMA_OBJECT_TYPE_ORDINARY, GLECMA_NO_HANDLE, &o, NULL) != GLECMA_OK) {
      setup_failed("an object");
    }
    for (uint32_t i = 0; i < 64; i++) {
      GLECMA_Value v;
      GLECMA_Handle k;
      glecma_slots_get(value_agent, keys, i, &v);
      glecma_handle_new(value_agent, v, &k, NULL);
      object_add(o, k, (int32_t)i); /* the value's handle, then the key's, taken back */
      glecma_handle_drop_last(value_agent);
      glecma_handle_drop_last(value_agent);
    }
    for (uint32_t i = 0; i < 64; i++) {
      GLECMA_Value v;
      GLECMA_Handle k;
      bool ok = false;
      glecma_slots_get(value_agent, keys, i, &v);
      glecma_handle_new(value_agent, v, &k, NULL);
      if (glecma_object_delete(value_agent, o, k, &ok, NULL) != GLECMA_OK || !ok) {
        setup_failed("a delete");
      }
      glecma_handle_drop_last(value_agent);
      sink += ok;
    }
    glecma_scope_close(value_agent);
  }
  *elapsed = now_ns() - start;
  glecma_agent_set_shape_thresholds(value_agent, &saved);
  return sink;
}

static const Case cases[] = {
  {"calibration-xorshift", calibration_run, NULL, NULL, 200000000ull, 1000000ull},
  {"source-decode-utf8", decode_utf8_run, decode_utf8_bytes, NULL, 200ull, 1ull},
  {"source-decode-utf16", decode_utf16_run, decode_utf16_bytes, NULL, 200ull, 1ull},
  {"tokenize-utf8", tokenize_utf8_run, tokenize_utf8_bytes, tokenize_tokens, 100ull, 1ull},
  {"tokenize-utf16", tokenize_utf16_run, tokenize_utf16_bytes, tokenize_tokens, 100ull, 1ull},
  {"parse-utf8", parse_utf8_run, tokenize_utf8_bytes, tokenize_tokens, 50ull, 1ull},
  {"parse-utf16", parse_utf16_run, tokenize_utf16_bytes, tokenize_tokens, 50ull, 1ull},
  {"parse-checking-utf8", parse_checking_utf8_run, tokenize_utf8_bytes, tokenize_tokens, 50ull, 1ull},
  {"source-identity-utf8", identity_utf8_run, tokenize_utf8_bytes, NULL, 100ull, 1ull},
  {"source-identity-utf16", identity_utf16_run, tokenize_utf16_bytes, NULL, 100ull, 1ull},
  {"tree-destroy", tree_destroy_run, tokenize_utf8_bytes, NULL, 50ull, 1ull},
  {"parse-module-utf8", parse_module_run, module_bytes_per_iter, NULL, 50ull, 1ull},
  {"reparse-functions-utf8", reparse_run, reparse_bytes_per_iter, NULL, 50ull, 1ull},
  {"value-number-make", value_number_run, NULL, NULL, 20000ull, 1ull},
  {"value-classify", value_classify_run, NULL, NULL, 20000ull, 1ull},
  {"handle-scope-8", handle_scope_run, NULL, NULL, 10000000ull, 10ull},
  {"slots-store-256", slots_store_run, NULL, NULL, 200000ull, 1ull},
  {"slots-new-16", slots_new_run, NULL, NULL, 2000000ull, 10ull},
  {"string-concat-64", string_concat_run, NULL, NULL, 2000000ull, 10ull},
  {"string-append-1024", string_append_run, NULL, NULL, 200ull, 1ull},
  {"atom-intern-hit-256", atom_hit_run, NULL, NULL, 200000ull, 10ull},
  {"atom-intern-new-256", atom_new_run, NULL, NULL, 20000ull, 10ull},
  {"object-create-add-8", object_create_run, NULL, NULL, 200000ull, 10ull},
  {"object-get-own-256", object_get_own_run, NULL, NULL, 50000ull, 10ull},
  {"object-get-chain4-256", object_get_chain_run, NULL, NULL, 50000ull, 10ull},
  {"object-set-existing-256", object_set_run, NULL, NULL, 50000ull, 10ull},
  {"object-has-own-256", object_has_own_run, NULL, NULL, 50000ull, 10ull},
  {"object-has-chain4-256", object_has_chain_run, NULL, NULL, 50000ull, 10ull},
  {"object-dispatch-get-own-256", object_dispatch_get_run, NULL, NULL, 50000ull, 10ull},
  {"object-dispatch-set-existing-256", object_dispatch_set_run, NULL, NULL, 50000ull, 10ull},
  {"object-location-load-256", object_location_run, NULL, NULL, 50000ull, 10ull},
  {"object-dictionary-add-delete-64", object_dictionary_run, NULL, NULL, 5000ull, 2ull},
};

static int compare_double(const void * a, const void * b) {
  double x = *(const double *)a;
  double y = *(const double *)b;
  return (x > y) - (x < y);
}

int main(int argc, char ** argv) {
  int smoke = 0;
  const char * only = NULL; /* run the cases whose name begins with this */
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--only") == 0 && i + 1 < argc) {
      only = argv[++i];
    }
    else if (strcmp(argv[i], "--seeds") == 0 && i + 1 < argc) {
      seed_dir = argv[++i];
    }
    else if (strcmp(argv[i], "--smoke") == 0) {
      smoke = 1;
    }
    else {
      fprintf(stderr, "bench: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }

  /* Naming the library's version proves the harness linked the library it
   * claims to measure, and ties every figure to the build that produced it. */
  printf("lang-ecmascript %s, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");

  int repeats = smoke ? 1 : REPEATS;
  int ran = 0;
  for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
    if (only && strncmp(cases[c].name, only, strlen(only)) != 0) {
      continue;
    }
    ran++;
    uint64_t n = smoke ? cases[c].smoke_iterations : cases[c].iterations;
    double ns[REPEATS];
    uint64_t sink = 0;
    for (int r = 0; r < repeats; r++) {
      sink ^= cases[c].run(n, &ns[r]);
    }
    qsort(ns, (size_t)repeats, sizeof(ns[0]), compare_double);
    double best = ns[0] / (double)n;
    double median = ns[repeats / 2] / (double)n;
    double spread = (ns[repeats - 1] - ns[0]) / ns[repeats / 2] * 100.0;
    if (!(best > 0.0)) {
      fprintf(stderr, "bench: %s measured no time; the clock is unusable\n", cases[c].name);
      return 1;
    }
    printf("%-24s best %14.2f ns/iter   median %14.2f ns/iter   spread %5.1f%%   (n=%llu, sink=%llx)\n",
        cases[c].name, best, median, spread, (unsigned long long)n, (unsigned long long)sink);
    if (cases[c].bytes_per_iter) {
      double bytes = (double)cases[c].bytes_per_iter();
      printf("  %-22s %.2f MiB/s at the best run   (%.0f bytes per iteration)\n", "",
          bytes / best * 1e9 / (1024.0 * 1024.0), bytes);
    }
    if (cases[c].tokens_per_iter) {
      double tokens = (double)cases[c].tokens_per_iter();
      printf("  %-22s %.2f Mtokens/s at the best run   (%.0f tokens per iteration, %.3f per byte)\n", "",
          tokens / best * 1e3, tokens, tokens / (double)cases[c].bytes_per_iter());
    }
  }
  if (ran == 0) {
    fprintf(stderr, "bench: no case matched\n");
    return 2;
  }
  if (value_ctx != NULL && (grcore_context_destroy(value_ctx) != GRCORE_OK || grcore_group_destroy(value_group) != GRCORE_OK)) {
    fprintf(stderr, "bench: the value cases' context did not tear down\n");
    return 1;
  }
  return 0;
}
