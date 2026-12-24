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
 * @stability free
 *
 * The internal slots of the built-in objects that need no layout of their own (islots.def): each is a private
 * element of its object, keyed by a private name the agent made for the slot, so a script can neither see nor
 * copy one. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_ISLOTS_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_ISLOTS_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
#define GLECMA_ISLOT(id, number, description) GLECMA_ISLOT_##id = number,
#include "object/islots.def"
#undef GLECMA_ISLOT
  GLECMA_ISLOT_COUNT
} GLECMA_InternalSlot;

/** @brief The brand number of the instruction pair GetSlot and SetSlot that names these slots (brands.def). */
#define GLECMA_ISLOT_BRAND 7u

/** @brief The slot's value on an object; false for a value that is no object or has not set it. No GC point. */
GLECMA_INTERNAL_API bool glecma_islot_get(const GLECMA_Agent * agent, GLECMA_Value object, uint32_t slot,
    GLECMA_Value * out);

/** @brief Sets a slot (making the private names the first time). A GC point; refused, nothing changed. */
GLECMA_INTERNAL_API GLECMA_Result glecma_islot_set(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t slot,
    GLECMA_Handle value, GLECMA_Failure * failure);

/** @brief Writes a slot the object has already. Cannot be refused, and is no GC point: what a kernel ends with once its effect is
 *  decided. */
GLECMA_INTERNAL_API void glecma_islot_replace(GLECMA_Agent * agent, GLECMA_Value object, uint32_t slot, GLECMA_Value value);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_ISLOTS_H */
