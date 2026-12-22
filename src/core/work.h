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
 * What an operation whose work grows with its data reports that work to, between the parts it does it in.
 */

#ifndef GHOTI_IO_GLECMA_SRC_CORE_WORK_H
#define GHOTI_IO_GLECMA_SRC_CORE_WORK_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** @brief The units a long operation does before it reports them, which is the kernels' poll interval. */
#define GLECMA_WORK_CHUNK 4096u

/** @brief A caller that wants to know how much work a long operation has done: `work` is called with each part's units,
 *  between parts, and answers false to stop (the run is unwinding). It is a GC point, and runs no script. */
typedef struct GLECMA_WorkPoll {
  bool (*work)(void * context, uint64_t units);
  void * context;
  bool aborted; ///< Set when `work` answered false; the operation then answered ::GLECMA_ERR_LIMIT.
} GLECMA_WorkPoll;

/** @brief Reports `units` to `poll`, which may be NULL; false when the operation is to stop. */
static inline bool glecma_work_report(GLECMA_WorkPoll * poll, uint64_t units) {
  if (poll == NULL || poll->work == NULL || units == 0) {
    return true;
  }
  if (!poll->work(poll->context, units)) {
    poll->aborted = true;
    return false;
  }
  return true;
}

#endif /* GHOTI_IO_GLECMA_SRC_CORE_WORK_H */
