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
 * glecma-mkimage: the host tool that compiles the internal dialect into the built-in image.
 *
 *   glecma-mkimage --dialect routines.js --manifest image.manifest --out image_data.c [--enable OPTION]...
 *
 * It parses the dialect in the built-in mode, compiles it, writes the canonical serialized form of the units and
 * the names of the functions as a C source with the license notice, and nothing that depends on the machine or
 * the run: two runs give the same bytes, which is the image's reproducibility gate (tools/check-image.sh).
 *
 * The manifest has one line per function that is conditional: `<function name> build_option=<OPTION>`; the
 * function is part of the image only when `--enable OPTION` was given, and is cut from the source before the
 * source is compiled otherwise, so the image of a build without the option has no trace of it. A line may be
 * blank or begin with `#`. A manifest line that names no function of the dialect is an error.
 *
 * The tool links the library's objects without the generated image, so it defines the image's symbols itself,
 * empty.
 */

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "builtins/image.h"
#include "compile/compile.h"
#include "parse/parse_internal.h"
#include "unit/unit.h"

#include <ghoti.io/cutil/allocator.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const unsigned char glecma_image_bytes[1] = {0};
const size_t glecma_image_size = 0;
const GLECMA_ImageName glecma_image_names[1] = {{NULL, 0, 0}};
const size_t glecma_image_name_count = 0;

typedef struct Function {
  char name[96];
  size_t start, end;     /* the source range of the declaration, in bytes (the dialect is ASCII) */
  char option[64];       /* "" when the function is unconditional */
  int keep;
} Function;

static char * read_file(const char * path, size_t * size) {
  FILE * f = fopen(path, "rb");
  if (f == NULL) {
    fprintf(stderr, "glecma-mkimage: cannot read %s\n", path);
    return NULL;
  }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  char * text = malloc((size_t)n + 1u);
  if (text == NULL || fread(text, 1, (size_t)n, f) != (size_t)n) {
    fprintf(stderr, "glecma-mkimage: cannot read %s\n", path);
    fclose(f);
    free(text);
    return NULL;
  }
  fclose(f);
  text[n] = 0;
  *size = (size_t)n;
  return text;
}

static int compile_source(const char * text, size_t size, GLECMA_Tree ** tree_out, GLECMA_Source ** source_out,
    GLECMA_Unit ** unit_out) {
  GLECMA_Failure failure = {0};
  failure.size = sizeof(failure);
  GLECMA_Source * source = NULL;
  if (glecma_source_create_utf8(text, size, NULL, NULL, &failure, &source) != GLECMA_OK) {
    fprintf(stderr, "glecma-mkimage: the dialect is not text: %s\n", failure.message != NULL ? failure.message : "");
    return 0;
  }
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  options.goal = GLECMA_PARSE_SCRIPT;
  GLECMA_Tree * tree = NULL;
  GLECMA_Result r = glecma_parse_internal(source, &options, NULL, GLECMA_PARSE_INTERNAL_BUILTIN, &failure, &tree);
  if (r != GLECMA_OK) {
    fprintf(stderr, "glecma-mkimage: the dialect does not parse: %s (offset %zu)\n",
        failure.message != NULL ? failure.message : "", (size_t)failure.location.offset);
    glecma_source_release(source);
    return 0;
  }
  if (unit_out != NULL) {
    r = glecma_compile_builtin(tree, NULL, NULL, &failure, unit_out);
    if (r != GLECMA_OK) {
      fprintf(stderr, "glecma-mkimage: the dialect does not compile: %s\n", failure.message != NULL ? failure.message : "");
      glecma_tree_destroy(tree);
      glecma_source_release(source);
      return 0;
    }
  }
  *tree_out = tree;
  *source_out = source;
  return 1;
}

int main(int argc, char ** argv) {
  const char * dialect = NULL, * manifest = NULL, * out = NULL;
  const char * enabled[32];
  int enabled_count = 0;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--dialect") == 0 && i + 1 < argc) {
      dialect = argv[++i];
    } else if (strcmp(argv[i], "--manifest") == 0 && i + 1 < argc) {
      manifest = argv[++i];
    } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
      out = argv[++i];
    } else if (strcmp(argv[i], "--enable") == 0 && i + 1 < argc && enabled_count < 32) {
      enabled[enabled_count++] = argv[++i];
    } else {
      fprintf(stderr, "usage: glecma-mkimage --dialect FILE --manifest FILE --out FILE [--enable OPTION]...\n");
      return 2;
    }
  }
  if (dialect == NULL || manifest == NULL || out == NULL) {
    fprintf(stderr, "usage: glecma-mkimage --dialect FILE --manifest FILE --out FILE [--enable OPTION]...\n");
    return 2;
  }
  size_t size = 0, manifest_size = 0;
  char * text = read_file(dialect, &size);
  char * manifest_text = read_file(manifest, &manifest_size);
  if (text == NULL || manifest_text == NULL) {
    return 1;
  }
  for (size_t i = 0; i < size; i++) {
    if ((unsigned char)text[i] > 126u) {
      fprintf(stderr, "glecma-mkimage: the dialect source is ASCII (byte %zu)\n", i);
      return 1;
    }
  }
  /* The functions of the dialect, in order, with their ranges. */
  GLECMA_Tree * tree = NULL;
  GLECMA_Source * source = NULL;
  if (!compile_source(text, size, &tree, &source, NULL)) {
    return 1;
  }
  const GLECMA_Node * root = glecma_tree_root(tree);
  Function * fns = calloc(glecma_node_child_count(root) + 1u, sizeof(Function));
  size_t fn_count = 0;
  for (size_t i = 0; fns != NULL && i < glecma_node_child_count(root); i++) {
    const GLECMA_Node * n = glecma_node_child(root, i);
    if (glecma_node_kind(n) != GLECMA_NODE_FUNCTION_DECLARATION) {
      continue;
    }
    const uint16_t * units;
    size_t length;
    const GLECMA_Node * id = glecma_node_child(n, 0);
    if (id == NULL || !glecma_node_text(id, 0, &units, &length) || length >= sizeof(fns[0].name)) {
      fprintf(stderr, "glecma-mkimage: a function with no name, or too long a one\n");
      return 1;
    }
    for (size_t k = 0; k < length; k++) {
      fns[fn_count].name[k] = (char)units[k];
    }
    fns[fn_count].start = glecma_node_start(n);
    fns[fn_count].end = glecma_node_end(n);
    fns[fn_count].keep = 1;
    fn_count++;
  }
  /* The manifest's conditions. */
  for (char * line = manifest_text; *line != 0;) {
    char * eol = strchr(line, '\n');
    if (eol != NULL) {
      *eol = 0;
    }
    char name[96], option[64];
    if (line[0] != '#' && sscanf(line, "%95s build_option=%63s", name, option) == 2) {
      int found = 0;
      for (size_t i = 0; i < fn_count; i++) {
        if (strcmp(fns[i].name, name) == 0) {
          found = 1;
          snprintf(fns[i].option, sizeof(fns[i].option), "%s", option);
          fns[i].keep = 0;
          for (int k = 0; k < enabled_count; k++) {
            if (strcmp(enabled[k], option) == 0) {
              fns[i].keep = 1;
            }
          }
        }
      }
      if (!found) {
        fprintf(stderr, "glecma-mkimage: the manifest names %s, which is no function of the dialect\n", name);
        return 1;
      }
    } else if (line[0] != '#' && line[0] != 0 && sscanf(line, "%95s", name) == 1) {
      fprintf(stderr, "glecma-mkimage: a manifest line this tool does not read: %s\n", line);
      return 1;
    }
    if (eol == NULL) {
      break;
    }
    line = eol + 1;
  }
  /* The source without the functions a build leaves out, compiled. */
  char * filtered = malloc(size + 1u);
  size_t at = 0, pos = 0;
  for (size_t i = 0; i < fn_count; i++) {
    if (!fns[i].keep) {
      memcpy(filtered + at, text + pos, fns[i].start - pos);
      at += fns[i].start - pos;
      pos = fns[i].end;
    }
  }
  memcpy(filtered + at, text + pos, size - pos);
  at += size - pos;
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  GLECMA_Unit * unit = NULL;
  if (!compile_source(filtered, at, &tree, &source, &unit)) {
    return 1;
  }
  const GLECMA_Unit ** list = NULL;
  uint32_t count = 0;
  size_t kept = 0;
  for (size_t i = 0; i < fn_count; i++) {
    kept += fns[i].keep ? 1u : 0u;
  }
  if (glecma_unit_list(unit, glecma_allocator_default(), &list, &count) != GLECMA_OK || count != kept + 1u) {
    fprintf(stderr, "glecma-mkimage: the units are not the functions (%u units, %zu functions)\n", count, kept);
    return 1;
  }
  uint8_t * bytes = NULL;
  size_t byte_count = 0;
  GLECMA_Failure failure = {0};
  failure.size = sizeof(failure);
  if (glecma_unit_serialize(unit, GLECMA_SERIAL_IMAGE, glecma_allocator_default(), &bytes, &byte_count, &failure) !=
      GLECMA_OK) {
    fprintf(stderr, "glecma-mkimage: the image does not serialize: %s\n", failure.message != NULL ? failure.message : "");
    return 1;
  }
  FILE * f = fopen(out, "wb");
  if (f == NULL) {
    fprintf(stderr, "glecma-mkimage: cannot write %s\n", out);
    return 1;
  }
  fputs(
      "/*\n"
      " * SPDX-License-Identifier: LGPL-3.0-only\n"
      " *\n"
      " * Copyright (C) 2026 Corey Pennycuff\n"
      " *\n"
      " * This file is part of Ghoti.io Lang-ecmascript.\n"
      " *\n"
      " * Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or\n"
      " * modify it under the terms of the GNU Lesser General Public License version 3\n"
      " * as published by the Free Software Foundation.\n"
      " *\n"
      " * Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,\n"
      " * but WITHOUT ANY WARRANTY; without even the implied warranty of\n"
      " * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser\n"
      " * General Public License for more details.\n"
      " *\n"
      " * You should have received a copy of the GNU Lesser General Public License\n"
      " * along with this program.  If not, see <https://www.gnu.org/licenses/>.\n"
      " */\n"
      "\n"
      "/* The built-in image: generated by glecma-mkimage (tools/mkimage.c) from src/builtins/routines.js.\n"
      " * Do not edit; the same dialect gives the same bytes on every build and every target. */\n"
      "\n"
      "#include \"builtins/image.h\"\n"
      "\n",
      f);
  fprintf(f, "const unsigned char glecma_image_bytes[%zu] = {", byte_count == 0 ? 1u : byte_count);
  for (size_t i = 0; i < byte_count; i++) {
    fprintf(f, "%s%u,", i % 24u == 0 ? "\n  " : "", bytes[i]);
  }
  fprintf(f, "%s};\nconst size_t glecma_image_size = %zu;\n\n", byte_count == 0 ? "0" : "\n", byte_count);
  fprintf(f, "const GLECMA_ImageName glecma_image_names[%zu] = {\n", kept == 0 ? 1u : kept);
  uint32_t ordinal = 1;
  for (size_t i = 0; i < fn_count; i++) {
    if (fns[i].keep) {
      fprintf(f, "  {\"%s\", %u, %d},\n", fns[i].name, ordinal++, fns[i].name[0] != '_');
    }
  }
  if (kept == 0) {
    fputs("  {0, 0, 0},\n", f);
  }
  fprintf(f, "};\nconst size_t glecma_image_name_count = %zu;\n", kept);
  if (fclose(f) != 0) {
    fprintf(stderr, "glecma-mkimage: cannot write %s\n", out);
    return 1;
  }
  return 0;
}
