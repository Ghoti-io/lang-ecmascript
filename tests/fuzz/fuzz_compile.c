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
 * The compiler's fuzz harness: a source that the parser accepts is compiled, and what the compiler makes is what every
 * other reader of a unit takes.
 *
 * The first byte chooses what the rest is read as and how:
 *
 *   bit 0       the rest is UTF-16 code units in host order (else UTF-8)
 *   bit 1       strict code
 *   bit 2       the source is made from the library's input stream, read in short pieces, instead of from a buffer
 *   bit 3       the built-in dialect: parsed with its entry and compiled as the image is, so that `%Name(...)` with
 *               any arguments reaches the compiler (the seeds of this arm are the image's routines)
 *   bit 4       every function is compiled with the script (else the script's alone, and then each function from its
 *               constant, as a first call does it)
 *   bits 5-6    the limits: 0 the defaults; 1 tiny nesting and node caps; 2 a small native stack grant and a huge
 *               nesting cap; 3 a small token cap
 *
 * An accepted compile is verified (the compiler seals every unit), dumped, serialized, read back by the reader (which
 * verifies again), and written to the same bytes; compiling the tree again gives the same bytes. A refusal is one of
 * the compiler's own results, with no unit made. An invariant that does not hold aborts.
 *
 * Built twice: by `make fuzz-compile` under libFuzzer, and by `make fuzz-replay` as a plain program over the seed
 * corpus.
 */

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "fuzz_common.h"
#include "compile/compile.h"
#include "parse/parse_internal.h"
#include "unit/unit.h"

#include <ghoti.io/cutil/allocator.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void require(int condition) {
  if (!condition) {
    abort();
  }
}

static int refusal(GLECMA_Result r, int dialect) {
  return r == GLECMA_ERR_LIMIT || r == GLECMA_ERR_OOM || (dialect && r == GLECMA_ERR_INVALID);
}

// The unit and those nested in it: dumped, and written, read back and written again to the same bytes. Returns the
// written bytes, the caller's to free.
static uint8_t * round_trip(const GLECMA_Unit * unit, int dialect, size_t * out_size) {
  const GLECMA_Allocator * allocator = glecma_allocator_default();
  char * text = NULL;
  size_t text_size = 0;
  require(glecma_unit_dump(unit, allocator, &text, &text_size) == GLECMA_OK);
  gcu_allocator_free(allocator, text);
  const GLECMA_SerialPurpose purpose = dialect ? GLECMA_SERIAL_IMAGE : GLECMA_SERIAL_CACHE;
  uint8_t * bytes = NULL;
  size_t size = 0;
  require(glecma_unit_serialize(unit, purpose, allocator, &bytes, &size, NULL) == GLECMA_OK);
  GLECMA_Unit * read = NULL;
  GLECMA_VerifyError verify;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  const GLECMA_Result r = glecma_unit_deserialize(bytes, size, dialect ? GLECMA_ORIGIN_IMAGE : GLECMA_ORIGIN_COMPILER,
      NULL, allocator, &read, &verify, &failure);
  if (r == GLECMA_OK) {
    uint8_t * again = NULL;
    size_t again_size = 0;
    require(glecma_unit_serialize(read, purpose, allocator, &again, &again_size, NULL) == GLECMA_OK);
    require(again_size == size && memcmp(again, bytes, size) == 0);
    gcu_allocator_free(allocator, again);
    glecma_unit_release(read);
  } else {
    // The reader has caps of its own on what it reads, which a unit of a very large source may pass.
    require(r == GLECMA_ERR_LIMIT || r == GLECMA_ERR_OOM);
  }
  *out_size = size;
  return bytes;
}

// Each function of a lazily compiled unit, from its constant, and theirs, as far as the budget of functions goes.
static void compile_functions(const GLECMA_Unit * unit, unsigned * budget) {
  for (uint32_t i = 0; i < unit->constant_count && *budget != 0; i++) {
    if (unit->constants[i].type != GLECMA_CONSTANT_UNCOMPILED) {
      continue;
    }
    (*budget)--;
    GLECMA_Unit * function = NULL;
    GLECMA_Failure failure = GLECMA_FAILURE_INIT;
    const GLECMA_Result r = glecma_compile_function(unit, &unit->constants[i].u.uncompiled, NULL, NULL, &failure,
        &function);
    if (r != GLECMA_OK) {
      require(refusal(r, 0) && function == NULL);
      continue;
    }
    size_t size = 0;
    uint8_t * bytes = round_trip(function, 0, &size);
    gcu_allocator_free(glecma_allocator_default(), bytes);
    compile_functions(function, budget);
    glecma_unit_release(function);
  }
}

static GLECMA_Result compile(const GLECMA_Tree * tree, int dialect, int eager, const GLECMA_Limits * limits,
    GLECMA_Failure * failure, GLECMA_Unit ** out) {
  return dialect ? glecma_compile_builtin(tree, NULL, limits, failure, out)
                 : glecma_compile_mode(tree, eager ? GLECMA_COMPILE_EAGER : GLECMA_COMPILE_LAZY, NULL, NULL, limits,
                       failure, out);
}

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  if (size == 0) {
    return 0;
  }
  const uint8_t options_byte = data[0];
  data++;
  size--;
  const int wide = options_byte & 1;
  const int strict = (options_byte & 2) != 0;
  const int stream = (options_byte & 4) != 0;
  const int dialect = (options_byte & 8) != 0;
  const int eager = (options_byte & 16) != 0;
  const int limit_choice = (options_byte >> 5) & 3;

  GLECMA_Limits limits = GLECMA_LIMITS_INIT;
  switch (limit_choice) {
    case 1: limits.nesting = 6; limits.nodes = 64; break;
    case 2: limits.nesting = 1000000; limits.native_stack_bytes = 40 * 1024; break;
    case 3: limits.tokens = 24; break;
    default: break;
  }
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  options.limits = &limits;
  options.context = strict ? GLECMA_CONTEXT_STRICT : 0u;

  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Source * source = NULL;
  if (fuzz_make_source(wide, stream, data, size, &limits, &failure, &source) != GLECMA_OK) {
    return 0;
  }
  GLECMA_Tree * tree = NULL;
  if (glecma_parse_internal(source, &options, NULL, dialect ? GLECMA_PARSE_INTERNAL_BUILTIN : 0u, &failure, &tree) !=
      GLECMA_OK) {
    glecma_source_release(source);
    return 0;
  }

  GLECMA_Unit * unit = NULL;
  const GLECMA_Result r = compile(tree, dialect, eager, &limits, &failure, &unit);
  if (r != GLECMA_OK) {
    require(refusal(r, dialect) && unit == NULL);
  }
  else {
    size_t written = 0;
    uint8_t * bytes = round_trip(unit, dialect, &written);
    GLECMA_Unit * second = NULL;
    require(compile(tree, dialect, eager, &limits, &failure, &second) == GLECMA_OK);
    size_t again_size = 0;
    uint8_t * again = round_trip(second, dialect, &again_size);
    require(again_size == written && memcmp(again, bytes, written) == 0);
    glecma_unit_release(second);
    gcu_allocator_free(glecma_allocator_default(), again);
    gcu_allocator_free(glecma_allocator_default(), bytes);
    if (!dialect && !eager) {
      unsigned budget = 64;
      compile_functions(unit, &budget);
    }
    glecma_unit_release(unit);
  }
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  return 0;
}
