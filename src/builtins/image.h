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
 * The built-in image: the engine's own routines and built-ins, written in the internal dialect
 * (src/builtins/routines.js), compiled ahead of time by tools/mkimage.c into the canonical serialized form of
 * their units, and embedded as C. Nothing here is a public name: the units it holds are privileged, and the
 * only origin that may seal one is the image's (documentation/design.md, "The internal dialect").
 */

#ifndef GHOTI_IO_GLECMA_SRC_BUILTINS_IMAGE_H
#define GHOTI_IO_GLECMA_SRC_BUILTINS_IMAGE_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief One top-level function of the image: its name, and its unit's place in the image's units (the root
 *  is 0, and a function's unit follows it in the order of the source). */
typedef struct GLECMA_ImageName {
  const char * name;
  uint32_t ordinal;
  uint32_t is_public; ///< A public built-in: its name does not begin with an underscore.
} GLECMA_ImageName;

/* What tools/mkimage.c writes (and defines empty for itself, which is how it links without an image). */
extern const unsigned char glecma_image_bytes[];
extern const size_t glecma_image_size;
extern const GLECMA_ImageName glecma_image_names[];
extern const size_t glecma_image_name_count;

/** @brief The name every delegate's routine has in the image: this prefix and the delegate's name in
 *  object/delegates.def. */
#define GLECMA_IMAGE_ROUTINE_PREFIX "_routine_"

/**
 * @brief Reads the image into the agent: every function named for a delegate is registered as that delegate's
 *   routine, its unit bound in `realm`.
 *
 * The image is read for each agent that delegates (an agent holds its own units: a unit is retained, never shared
 * across agents). An image of size zero registers nothing.
 *
 * @return ::GLECMA_OK; ::GLECMA_ERR_CORRUPT for an image the verifier refuses (a build defect: the image is
 *   verified again at every load); ::GLECMA_ERR_OOM.
 */
GLECMA_INTERNAL_API GLECMA_Result glecma_builtin_image_register(GLECMA_Agent * agent, GLECMA_Handle realm,
    GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GLECMA_SRC_BUILTINS_IMAGE_H
