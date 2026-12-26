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
 * Kernels: script-free C work with a row in `kernels.def` (documentation/design.md, "Kernels"). A kernel never
 * calls script and never calls an internal method that could dispatch to an accessor, a Proxy or a host override;
 * it holds values only in handles; a kernel refused for memory answers "refused, nothing changed". Its work is
 * counted in a target-independent unit, and it reports that work to the runtime poll at the engine's interval,
 * the figures this file fixes. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_INTERP_KERNEL_H
#define GHOTI_IO_GLECMA_SRC_INTERP_KERNEL_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief The poll interval, in work units: a kernel reports its work to the runtime poll once for every this many.
 *   Measured in `bench/kernels.c` and fixed in documentation/design.md ("The poll interval and the fuel per work
 *   unit"); the kernel gate asserts it.
 */
#define GLECMA_KERNEL_POLL_INTERVAL 4096u

/** @brief Work units a fuel unit pays for. A kernel pays at each poll only: a poll interval's work costs
 *  ::GLECMA_KERNEL_FUEL_PER_POLL, and the remainder below an interval is part of the instruction's own cost, so the
 *  fuel is the same on every target. */
#define GLECMA_KERNEL_UNITS_PER_FUEL 16u

/** @brief The fuel one poll interval charges. */
#define GLECMA_KERNEL_FUEL_PER_POLL (GLECMA_KERNEL_POLL_INTERVAL / GLECMA_KERNEL_UNITS_PER_FUEL)

/** @brief The work, in bits, an incremental kernel asks of the arithmetic in one call. `math` stops at the first of its
 *  quanta at or past it. */
#define GLECMA_KERNEL_INCREMENT_BITS 28672u

/** @brief The most work, in bits, one call of an incremental kernel does: the longest wait for a pause. The design
 *  document states it, and the kernel gate asserts it. */
#define GLECMA_KERNEL_INCREMENT_BOUND 65536u

/** @brief The work, in code units, an incremental kernel of strings asks of `unicode` in one call, and the most it does:
 *  the longest wait for a pause, which the design document states and the kernel gate asserts. */
#define GLECMA_KERNEL_INCREMENT_UNITS 4096u
#define GLECMA_KERNEL_INCREMENT_UNITS_BOUND 8192u

/** @brief What a kernel answers; the numbers are the raw slot's values in the instruction and are fixed. */
typedef enum GLECMA_KernelStatus {
  GLECMA_KSTATUS_DONE = 0,           ///< Completed: the result is in `result`.
  GLECMA_KSTATUS_THREW = 1,          ///< Threw: the exception is in the pending-exception slot.
  GLECMA_KSTATUS_RETRY_MEMORY = 2,   ///< Refused for memory with nothing changed: the instruction takes the allocation poll.
  GLECMA_KSTATUS_UNWIND = 3,         ///< The runtime poll voted to unwind: the run is ending.
  GLECMA_KSTATUS_MORE = 4,           ///< An incremental kernel has more to do: `result` is its progress.
  GLECMA_KSTATUS_NOT_APPLICABLE = 5, ///< A fast path declined before any effect.
  GLECMA_KSTATUS_COUNT
} GLECMA_KernelStatus;

/** @brief What a kernel is given and answers with. */
typedef struct GLECMA_KernelCall {
  GLECMA_Agent * agent;
  const GLECMA_Handle * args; ///< The operands, as handles.
  uint32_t argc;
  GLECMA_Handle result;       ///< DONE: the value; MORE: the progress.
  GLECMA_Result failure;      ///< RETRY_MEMORY: the result the refused allocation answered.
  uint64_t work_pending;      ///< Work units reported and not yet polled for (below an interval).
  uint64_t work_total;        ///< Work units this call has done.
} GLECMA_KernelCall;

typedef GLECMA_KernelStatus (*GLECMA_KernelFn)(GLECMA_KernelCall * call);

/** @brief The classes of a kernel. */
typedef enum GLECMA_KernelClass {
  GLECMA_KCLASS_BOUNDED = 0,
  GLECMA_KCLASS_POLLED,
  GLECMA_KCLASS_INCREMENTAL,
} GLECMA_KernelClass;

/** @brief The work units. */
typedef enum GLECMA_KernelUnit {
  GLECMA_KUNIT_NONE = 0,
  GLECMA_KUNIT_ELEMENTS,
  GLECMA_KUNIT_STRING_CODE_UNITS,
  GLECMA_KUNIT_BYTES,
  GLECMA_KUNIT_BITS,
  GLECMA_KUNIT_SOURCE_CODE_UNITS,
} GLECMA_KernelUnit;

/**
 * @brief The frame of the innermost join under way, as its offset in the guest stack, and the join it is inside
 *   (undefined for none). `joining` is what the root slot ::GLECMA_ROOT_JOINING or a previous answer holds, not undefined.
 */
GLECMA_INTERNAL_API size_t glecma_joining_frame(GLECMA_Value joining);
GLECMA_INTERNAL_API GLECMA_Value glecma_joining_outer(GLECMA_Value joining);

/** @brief One row of the kernel list. */
typedef struct GLECMA_KernelInfo {
  const char * id;
  GLECMA_KernelFn fn;
  const char * entry;
  GLECMA_KernelClass kind;
  GLECMA_KernelUnit unit;
  uint32_t arity;
  uint8_t effects, reads, writes;
} GLECMA_KernelInfo;

/** @brief The rows, `glecma_kernel_count()` of them; a kernel's number is its index here. */
GLECMA_INTERNAL_API const GLECMA_KernelInfo * glecma_kernel_info(uint32_t number);
GLECMA_INTERNAL_API uint32_t glecma_kernel_count(void);

/** @brief The number of the kernel named `id`, or UINT32_MAX. */
GLECMA_INTERNAL_API uint32_t glecma_kernel_find(const char * id);

/** @brief The numbers at and above this are kernels a test registers on an agent
 *  (::glecma_kernel_register_test): never part of the list a build has. */
#define GLECMA_KERNEL_TEST_BASE UINT32_C(0x8000)

/** @brief Registers a test kernel under `number` (at least ::GLECMA_KERNEL_TEST_BASE) on the agent. */
GLECMA_INTERNAL_API GLECMA_Result glecma_kernel_register_test(GLECMA_Agent * agent, uint32_t number,
    const GLECMA_KernelInfo * info, GLECMA_Failure * failure);

/** @brief The kernel of a number on an agent (the list's, or a test kernel), or NULL. */
GLECMA_INTERNAL_API const GLECMA_KernelInfo * glecma_kernel_lookup(const GLECMA_Agent * agent, uint32_t number);

/**
 * @brief Reports `units` of work: every ::GLECMA_KERNEL_POLL_INTERVAL of them the runtime poll is taken with the
 *   fuel they cost.
 * @return false when the poll voted to unwind; the kernel answers UNWIND at once.
 */
GLECMA_INTERNAL_API bool glecma_kernel_work(GLECMA_KernelCall * call, uint64_t units);

/** @brief The fuel `units` of work cost in all: one ::GLECMA_KERNEL_FUEL_PER_POLL for each whole interval. */
GLECMA_INTERNAL_API uint64_t glecma_kernel_fuel_for(uint64_t units);

#define GLECMA_KERNEL(id, entry, class, unit, arity, effects, reads, writes) \
  GLECMA_INTERNAL_API GLECMA_KernelStatus entry(GLECMA_KernelCall * call);
#include "interp/kernels.def"
#undef GLECMA_KERNEL

/** @brief CreateIteratorResultObject (clause 7.4.14), in the running realm. Refused, it leaves nothing. */
GLECMA_INTERNAL_API GLECMA_Result glecma_kernel_iterator_result(GLECMA_Agent * agent, GLECMA_Handle value, bool ended,
    GLECMA_Handle * out);

/** @brief Whether a failure is a cap of the engine's own, which a kernel answers with its RangeError. A refused budget is
 *  ::GLECMA_ERR_LIMIT too, naming `memory`: that is a refusal, retried or the end of the run, and never catchable. */
static inline bool glecma_kernel_cap(GLECMA_Result r, const GLECMA_Failure * f) {
  return r == GLECMA_ERR_LIMIT && f->limit != NULL && strcmp(f->limit, "memory") != 0;
}

/** @brief Makes the error of code `code` the agent's exception, `detail` as ::glecma_throw_code has it. */
GLECMA_INTERNAL_API GLECMA_Result glecma_kernel_raise(GLECMA_Agent * agent, uint32_t code, const char * detail);

/** @brief Throws error code `code` from a kernel. When the error itself cannot be made, the refusal is that call's own, so
 *  a budget's pauses the run and an allocator's ends it. */
static inline GLECMA_KernelStatus glecma_kernel_throw(GLECMA_KernelCall * call, uint32_t code, const char * detail) {
  const GLECMA_Result r = glecma_kernel_raise(call->agent, code, detail);
  if (r == GLECMA_OK) {
    return GLECMA_KSTATUS_THREW;
  }
  call->failure = r;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

/** @brief What the Math kernel `kernel` answers for `count` Numbers given as doubles, for a kernel that applies one
 *  function to them; false for any other. No handle, no allocation. */
GLECMA_INTERNAL_API bool glecma_math_on_doubles(GLECMA_KernelFn kernel, const double * x, uint32_t count, double * out);

/** @brief charCodeAt (`code_points` false) or codePointAt of a string at a Number, as the kernel string_unit_at answers
 *  it, for a string whose units are in one place; false for any other. No handle, no allocation. */
GLECMA_INTERNAL_API bool glecma_string_unit_value(GLECMA_Value text, double at, bool code_points, GLECMA_Value * out);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_INTERP_KERNEL_H */
