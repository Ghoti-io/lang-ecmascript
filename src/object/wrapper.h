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
 * ToObject (clause 7.1.18) of a primitive: the wrapper object of the primitive's kind, whose prototype is the current
 * realm's, holding the primitive in its internal slot (islots.h). Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_OBJECT_WRAPPER_H
#define GHOTI_IO_GLECMA_SRC_OBJECT_WRAPPER_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The wrapper object of the primitive in `value`; `out` is that object when it already is one. The value is
 *  never undefined or null (the caller throws for those). The unsupported result for a kind whose wrapper is not
 *  built (a String, until the string exotic object). */
GLECMA_INTERNAL_API GLECMA_Result glecma_to_object_value(GLECMA_Agent * agent, GLECMA_Handle value, GLECMA_Handle * out,
    GLECMA_Failure * failure);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_OBJECT_WRAPPER_H */
