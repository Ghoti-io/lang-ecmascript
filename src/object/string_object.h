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
 * String exotic objects (clause 10.4.3): an object that holds a string in its [[StringData]] internal slot (islots.h)
 * and answers for its code units as integer-indexed, read-only properties; its own `length` is an ordinary data
 * property. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_STRING_OBJECT_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_STRING_OBJECT_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "object/methods.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Registers the string object type (the agent's attach calls it, after the array type). */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_object_type_register(GLECMA_Agent * agent, GLECMA_Failure * failure);

/** @brief StringCreate (clause 10.4.3.4): a String exotic object holding the string in `value`, whose prototype is
 *  `proto` (no handle: null), with its `length`. A GC point. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_object_create(GLECMA_Agent * agent, GLECMA_Handle value,
    GLECMA_Handle proto, GLECMA_Handle * out, GLECMA_Failure * failure);

/** @brief The own property keys of a String exotic object (clause 10.4.3.3), in parts that report their work. */
GLECMA_INTERNAL_API GLECMA_Result glecma_string_object_own_keys_polled(GLECMA_Agent * agent, GLECMA_Handle object,
    GLECMA_Handle * out_keys, GLECMA_WorkPoll * poll, GLECMA_Failure * failure);

/** @brief How many keys ::glecma_string_object_own_keys_polled lists. */
GLECMA_INTERNAL_API uint32_t glecma_string_object_own_key_count(const GLECMA_Agent * agent, GLECMA_Value object);

/** @brief Whether the value is a String exotic object. */
GLECMA_INTERNAL_API bool glecma_value_is_string_object(const GLECMA_Agent * agent, GLECMA_Value v);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_STRING_OBJECT_H */
