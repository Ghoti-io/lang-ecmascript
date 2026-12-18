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
 * The loader of the built-in image (src/builtins/image.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "builtins/image.h"

#include "builtins/builtins.h"

#include "interp/interp.h"
#include "object/methods.h"
#include "unit/unit.h"

#include <ghoti.io/cutil/allocator.h>

#include <stdlib.h>
#include <string.h>

GLECMA_Result glecma_builtin_image_register(GLECMA_Agent * agent, GLECMA_Handle realm, GLECMA_Failure * failure) {
  if (glecma_image_size == 0) {
    return GLECMA_OK;
  }
  GLECMA_Unit * root = NULL;
  GLECMA_VerifyError verify = {GLECMA_VERIFY_OK, 0};
  GLECMA_Result r = glecma_unit_deserialize(glecma_image_bytes, glecma_image_size, GLECMA_ORIGIN_IMAGE, NULL,
      glecma_allocator_default(), &root, &verify, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_Unit ** list = NULL;
  uint32_t count = 0;
  r = glecma_unit_list(root, glecma_allocator_default(), &list, &count);
  const size_t prefix = strlen(GLECMA_IMAGE_ROUTINE_PREFIX);
  for (size_t i = 0; r == GLECMA_OK && i < glecma_image_name_count; i++) {
    const GLECMA_ImageName * n = &glecma_image_names[i];
    if (strncmp(n->name, GLECMA_IMAGE_ROUTINE_PREFIX, prefix) != 0) {
      // A public function of the image is the unit of every builtins.def row that names it.
      for (uint32_t row = 0; r == GLECMA_OK && row < glecma_builtin_count(); row++) {
        const char * unit = glecma_builtin_unit_name(row);
        if (unit != NULL && strcmp(unit, n->name) == 0 && n->ordinal < count) {
          r = glecma_interp_register_routine(agent, realm, GLECMA_BUILTIN_ROUTINE_BASE + row,
              (GLECMA_Unit *)list[n->ordinal], failure);
        }
      }
      continue;
    }
    uint32_t routine = glecma_routine_by_name(n->name + prefix);
    if (routine == GLECMA_ROUTINE_NONE || n->ordinal >= count) {
      r = GLECMA_ERR_CORRUPT; // the delegate gate keeps a built image from reaching here
      continue;
    }
    r = glecma_interp_register_routine(agent, realm, routine, (GLECMA_Unit *)list[n->ordinal], failure);
  }
  free((void *)list);
  glecma_unit_release(root);
  return r;
}
