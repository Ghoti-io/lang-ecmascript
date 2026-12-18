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

/*
 * The control of the result-mixing gate (tools/check-result-mixing.sh): a wrapper that converts a runtime-core result
 * to this library's the right way, by name, case by case. It must compile clean under every compiler's enum-conversion
 * diagnostics as errors, or the gate would be measuring nothing. The planted wrappers (planted_*.c) convert implicitly
 * and must each fail.
 */

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <stdint.h>

GLECMA_Result glecma_mixing_clean(GRCORE_Result result);
GLECMA_Result glecma_mixing_clean(GRCORE_Result result) {
  switch (result) {
    case GRCORE_OK: return GLECMA_OK;
    case GRCORE_ERR_LIMIT: return GLECMA_ERR_LIMIT;
    case GRCORE_ERR_OOM: return GLECMA_ERR_OOM;
    case GRCORE_ERR_INVALID: return GLECMA_ERR_INVALID;
    default: return GLECMA_ERR_INTERNAL; /* GRCORE_ERR_GUEST is never GLECMA_ERR_SYNTAX */
  }
}

/* The numbers are compared as numbers only where a record carries them (a failure record's `result` is a uint32_t). */
uint32_t glecma_mixing_number(GRCORE_Result result);
uint32_t glecma_mixing_number(GRCORE_Result result) {
  return (uint32_t)result;
}
