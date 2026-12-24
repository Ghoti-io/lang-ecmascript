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
 * Data blocks (clause 6.2.9): the bytes under an ArrayBuffer, a SharedArrayBuffer and every view of one. Never installed.
 *
 * A block is memory outside the heap with a count of references. It may outlive the buffer object, the agent and the
 * context that made it, and the last reference may be dropped on a thread that made nothing, so its storage and its
 * header come from the group's uncounted base allocator, and what they cost is carried beside them, as a charge with
 * exactly one payer at every instant:
 *
 *   CONTEXT    a context's external charge. Only that context's owner thread reads or changes the payer then.
 *   IN_FLIGHT  the group's in-flight total, with a hold on the group: the block is between two contexts.
 *   REGION     nobody here: a shared region charges its cluster by itself.
 *   HOST       nobody here: the block's operation table is a host's, which charges what it likes.
 *
 * **The payer rule.** While a buffer object refers to a block, its payer is that object's context. When the object lets go
 * (::glecma_block_let_go) and others still hold the block, the charge moves to flight first and the reference is dropped
 * second. So whoever drops the last reference finds CONTEXT only on the owner thread, or IN_FLIGHT, which any thread may
 * settle.
 *
 * **The release thread.** A block only buffer objects hold is freed on the owner thread, during a sweep. Any other is
 * freed by the thread that drops the last reference. A host's `release` must be safe on any thread and calls nothing of
 * the engine.
 *
 * **A block someone else retains never moves.** A holder on another thread may be reading `base`, so while there is more
 * than one reference no engine block's storage is reallocated or freed: a resize that would do so makes a new block, and
 * the holder keeps the bytes it retained and stops seeing the script's writes, as after a detach. `length` and `capacity`
 * belong to the owner thread: a holder is given the base and the length when it retains. Script may still write the
 * elements of a buffer it has not lost, so a holder on another thread that must not race with it reads after the buffer
 * is detached, or arranges it with the agent. A host's own `resize` may move its base; that is for the host to order.
 *
 * **The slack is zero.** Every byte of an engine block from `length` to `capacity` is zero, always, and there are at
 * least ::GLECMA_BLOCK_PAD of them: a masked position is readable at any element width, `base` is never NULL, and a
 * growth cannot show what a shrink gave up.
 *
 * **What a refusal is.** The bytes of a block that the budget or the allocator refuses, after a collection and a second
 * try, are ::GLECMA_BLOCK_IMPOSSIBLE, which script sees as a RangeError it can catch (clause 6.2.9.1). A block never uses
 * the budget's reserve, which would stop the program where a larger block only throws. The block's header is an ordinary
 * small allocation, and its refusal is memory exhaustion.
 */

#ifndef GHOTI_IO_GLECMA_SRC_BUFFER_BLOCK_H
#define GHOTI_IO_GLECMA_SRC_BUFFER_BLOCK_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent.h"
#include "core/work.h"
#include "object/function.h"

#include <ghoti.io/cutil/atomic.h>
#include <ghoti.io/runtime-core/allocator.h>
#include <ghoti.io/runtime-core/b/charge.h>
#include <ghoti.io/runtime-core/b/region.h>
#include <ghoti.io/runtime-heap/image.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief The bytes of zero an engine block has past its length: the widest element. */
#define GLECMA_BLOCK_PAD 8u

/** @brief The largest value the `buffer_bytes` option accepts, and its default: ToIndex's bound, 2^53 - 1. */
#define GLECMA_BUFFER_BYTES_MAX UINT64_C(0x1FFFFFFFFFFFFF)

/** @brief The first length no block can have here, whatever the machine has free: 2^47 on a 64-bit target and 2^31 on a
 *  32-bit one. A constant of the target, so that a program behaves alike on two hosts. */
#define GLECMA_BLOCK_IMPOSSIBLE_BYTES (sizeof(size_t) >= 8 ? UINT64_C(1) << 47 : UINT64_C(1) << 31)

/** @brief The `max_length` of a block whose length is fixed. */
#define GLECMA_BLOCK_FIXED UINT64_MAX

/** @brief The bytes of external memory that bring on a collection, when no more than this survived the last one. */
#define GLECMA_EXTERNAL_PRESSURE_BYTES (UINT64_C(32) << 20)

typedef struct GLECMA_DataBlock GLECMA_DataBlock;

/** @brief What became of a request about a block. */
typedef enum {
  GLECMA_BLOCK_DONE = 0,
  GLECMA_BLOCK_REFUSED,    ///< The block's own table, or its want of one, refuses: a RangeError, `BUFFER_RESIZE_REFUSED`.
  GLECMA_BLOCK_IMPOSSIBLE, ///< The bytes cannot be had: a RangeError, `BUFFER_IMPOSSIBLE`.
  GLECMA_BLOCK_OVER_CAP,   ///< More than the `buffer_bytes` option: a RangeError, `BUFFER_BYTES`.
  GLECMA_BLOCK_LIMIT,      ///< The budget refused a small allocation beside the bytes: ::GLECMA_ERR_LIMIT, never catchable.
  GLECMA_BLOCK_OOM,        ///< The allocator refused a small allocation beside the bytes: ::GLECMA_ERR_OOM.
  GLECMA_BLOCK_STOPPED     ///< The caller's poll said to stop: the run is unwinding, and nothing changed.
} GLECMA_BlockAnswer;

/** @brief Who carries a block's charge. */
typedef enum {
  GLECMA_PAYER_CONTEXT = 0,
  GLECMA_PAYER_IN_FLIGHT,
  GLECMA_PAYER_REGION,
  GLECMA_PAYER_HOST
} GLECMA_BlockPayer;

/** @brief Whether a block is one agent's or shared between agents. */
typedef enum { GLECMA_BLOCK_ORDINARY = 0, GLECMA_BLOCK_SHARED } GLECMA_BlockKind;

/** @brief The order of a read of a length. The edition names one at every read; it matters only for a shared block that
 *  another agent may be growing. */
typedef enum { GLECMA_LENGTH_UNORDERED = 0, GLECMA_LENGTH_SEQ_CST } GLECMA_LengthOrder;

/**
 * @brief What a host's block does in its own way. Size first, members only ever appended: one past the caller's
 *   `struct_size` is absent. An absent `resize` or `grow` refuses.
 */
typedef struct GLECMA_DataBlockOps {
  size_t struct_size;
  /** Frees the storage. Any thread; calls nothing of the engine. */
  void (*release)(void * user, void * base, size_t capacity);
  /** Changes an ordinary block's length, on the owner thread; it reports storage that moved with
   *  ::glecma_block_set_storage. */
  GLECMA_BlockAnswer (*resize)(void * user, GLECMA_DataBlock * block, size_t length);
  /** Grows a shared block, on any member's thread. */
  GLECMA_BlockAnswer (*grow)(void * user, GLECMA_DataBlock * block, size_t length);
  /** What a detach must present, compared by address; NULL is undefined (clause 25.1.3.5). */
  const void * detach_key;
} GLECMA_DataBlockOps;

/** @brief A data block. Its members are read by the element layer and by this file. */
struct GLECMA_DataBlock {
  GCU_Atomic_Size refs;
  uint8_t kind;                    ///< ::GLECMA_BlockKind.
  uint8_t payer;                   ///< ::GLECMA_BlockPayer.
  const GLECMA_DataBlockOps * ops; ///< A host's table; NULL for the engine's own block.
  void * user;                     ///< The host's.
  uint8_t * base;                  ///< Never NULL, and readable for ::GLECMA_BLOCK_PAD bytes unless shared.
  size_t length;                   ///< An ordinary block's. A shared one's is asked of the region.
  size_t capacity;
  GRCORE_Region * region;          ///< A shared block's, with one reference.
  const GRCORE_Allocator * memory; ///< The group's base allocator, which outlives the group.
  GRCORE_Group * group;
  GRCORE_Context * context;        ///< When the payer is CONTEXT.
  GRCORE_InFlightCharge flight;    ///< When the payer is IN_FLIGHT.
  size_t charged;                  ///< What the payer carries: the capacity and this header; 0 when nobody here pays.
  /** A test's: told of the order of each length read of a shared block, after the read; NULL otherwise. */
  void (*length_watch)(void * context, GLECMA_LengthOrder order);
  void * length_watch_context;
};

/* ---- Making, retaining and releasing ------------------------------------------------------------------------------ */

/**
 * @brief A zeroed block of `length` bytes, one reference, paid by the agent's context.
 *
 * A GC point: the caller holds handles, not raw values. `max_length` is ::GLECMA_BLOCK_FIXED, or the most the block may
 * be resized to; it is checked, and it is not reserved.
 *
 * @return ::GLECMA_BLOCK_DONE; `OVER_CAP`, `IMPOSSIBLE` or `OOM` with nothing made. `failure` is written for `OOM` and
 *   `OVER_CAP`.
 */
GLECMA_INTERNAL_API GLECMA_BlockAnswer glecma_block_new(GLECMA_Agent * agent, uint64_t length, uint64_t max_length,
    GLECMA_DataBlock ** out_block, GLECMA_Failure * failure);

/**
 * @brief A block over a host's storage, which `ops` releases; one reference. Nobody's budget is charged.
 *
 * `base` must be readable for ::GLECMA_BLOCK_PAD bytes, whatever the length, and `capacity` say so.
 *
 * @return ::GLECMA_BLOCK_DONE; `REFUSED` for storage or a table that breaks the rule above; `OOM`. The storage stays the
 *   caller's unless the answer is DONE.
 */
GLECMA_INTERNAL_API GLECMA_BlockAnswer glecma_block_new_host(GLECMA_Agent * agent, const GLECMA_DataBlockOps * ops,
    void * user, void * base, size_t length, size_t capacity, GLECMA_DataBlock ** out_block, GLECMA_Failure * failure);

/* ---- Shared blocks -------------------------------------------------------------------------------------------------- */

/**
 * @brief A zeroed shared block of `length` bytes over a new region, which the agent's context attaches; one reference.
 *
 * `max_length` is ::GLECMA_BLOCK_FIXED, or the most the block may grow to: that much address space is reserved, and the
 * pages of `length` are committed and charged to the cluster. A region cannot have a maximum of 0, so one byte is asked
 * for then, and the buffer object keeps the 0.
 *
 * **An agent has at most one block for a region**, so two buffers of it share memory exactly when their blocks are the
 * same pointer. The agent's table of them holds a reference of its own to each, and lets go of those no buffer object
 * refers to at a safe point after a collection (::glecma_shared_blocks_sweep). A GC point.
 *
 * @return ::GLECMA_BLOCK_DONE; `OVER_CAP`; `IMPOSSIBLE` when the reservation, the pages or the cluster's limit is refused
 *   twice, with a collection between; `LIMIT` or `OOM` for a small allocation beside them. Nothing is made unless DONE.
 */
GLECMA_INTERNAL_API GLECMA_BlockAnswer glecma_shared_block_new(GLECMA_Agent * agent, uint64_t length,
    uint64_t max_length, GLECMA_DataBlock ** out_block, GLECMA_Failure * failure);

/**
 * @brief The agent's block for a region of its cluster, made and attached at the first request; with one more reference.
 *
 * This is how a buffer another agent made arrives. The region's bytes count towards this agent's collections too
 * (::glecma_external_pressure), or an agent that only receives buffers and drops them would keep each of them until its
 * few small cells brought on a collection. A GC point. The caller holds a reference to the region.
 *
 * @return ::GLECMA_BLOCK_DONE; `REFUSED` when the context may not attach the region (another cluster's, or shared with a
 *   context that was not granted shared memory); `LIMIT` or `OOM`.
 */
GLECMA_INTERNAL_API GLECMA_BlockAnswer glecma_shared_block_of(GLECMA_Agent * agent, GRCORE_Region * region,
    GLECMA_DataBlock ** out_block, GLECMA_Failure * failure);

/** @brief Lets go of the shared blocks no buffer object refers to, if a collection has run since the last time: detaches
 *  the region and drops the table's reference. Cheap when none has. A region an interrupted wait is queued on stays. The
 *  owner thread; allocates nothing. */
GLECMA_INTERNAL_API void glecma_shared_blocks_sweep(GLECMA_Agent * agent);

/** @brief Drops the table's references when the agent ends. The context gives its attachments back by itself, and the
 *  buffer objects that are left drop theirs when the heap goes. */
GLECMA_INTERNAL_API void glecma_shared_blocks_release(GLECMA_Agent * agent);

/** @brief Adds a reference. Any thread that holds one, or the owner thread while a buffer object holds one. */
GLECMA_INTERNAL_API void glecma_block_retain(GLECMA_DataBlock * block);

/** @brief Drops a reference; the last frees the block. Any thread; NULL does nothing. A buffer object uses
 *  ::glecma_block_let_go. */
GLECMA_INTERNAL_API void glecma_block_release(GLECMA_DataBlock * block);

/** @brief Drops the reference of a buffer object, by the payer rule. The owner thread, a `destroy` hook included. */
GLECMA_INTERNAL_API void glecma_block_let_go(GLECMA_DataBlock * block);

/* ---- The payer ---------------------------------------------------------------------------------------------------- */

/** @brief Moves the charge from the context to flight, with a hold on the group. The owner thread. Nothing for a block
 *  no context pays for. */
GLECMA_INTERNAL_API void glecma_block_to_flight(GLECMA_DataBlock * block);

/**
 * @brief Charges a block in flight to the agent's context, and gives its hold back.
 *
 * The owner thread of the agent, which must hold **the only right to adopt the block**: two that adopt one block race on
 * its payer. A GC point.
 *
 * @return ::GLECMA_BLOCK_DONE, also for a block no context pays for; `IMPOSSIBLE` when the budget refuses it after a
 *   collection, the block staying in flight and unchanged; `REFUSED` for a block a context already pays for, or one of
 *   another group.
 */
GLECMA_INTERNAL_API GLECMA_BlockAnswer glecma_block_adopt(GLECMA_Agent * agent, GLECMA_DataBlock * block);

/* ---- The length --------------------------------------------------------------------------------------------------- */

/** @brief The block's length now, read once. */
GLECMA_INTERNAL_API size_t glecma_block_length(const GLECMA_DataBlock * block, GLECMA_LengthOrder order);

/**
 * @brief Changes an ordinary block's length, which `max_length` bounds. The owner thread. A GC point.
 *
 * `*out_fresh` is NULL when the block itself changed. When others hold the block and its storage would have to move, the
 * block stays as it was and `*out_fresh` is a new one with the bytes copied; `poll` is told of those bytes, and may stop
 * it. A poll may run a host's handler, which may detach the buffer, so the caller is also given **a reference to the old
 * block**: it looks whether its buffer still has that one, puts the new one there and lets the old one go if so, releases
 * the new one if not, and then releases the reference.
 *
 * A host's block is resized by its own table, or not at all.
 *
 * @return ::GLECMA_BLOCK_DONE, or any other answer with the block as it was and `*out_fresh` NULL.
 */
GLECMA_INTERNAL_API GLECMA_BlockAnswer glecma_block_resize(GLECMA_Agent * agent, GLECMA_DataBlock * block,
    uint64_t length, uint64_t max_length, GLECMA_WorkPoll * poll, GLECMA_DataBlock ** out_fresh,
    GLECMA_Failure * failure);

/**
 * @brief Grows a shared block of the agent's to `length`: a host's by its table, a region's by the region. A GC point.
 *
 * Other agents may be growing it at the same time; the region puts them in an order. The growth counts towards this
 * agent's collections.
 *
 * @return ::GLECMA_BLOCK_DONE, also for the present length; `REFUSED` for a length below the present one or above the
 *   region's maximum, or with no way to grow; `OVER_CAP`; `IMPOSSIBLE` when the cluster's limit or the host refuses the
 *   pages twice, with a collection between.
 */
GLECMA_INTERNAL_API GLECMA_BlockAnswer glecma_block_grow(GLECMA_Agent * agent, GLECMA_DataBlock * block, uint64_t length,
    GLECMA_Failure * failure);

/** @brief From inside a table's `resize`: the storage the host's block has now. False, changing nothing, for storage
 *  ::glecma_block_new_host would refuse. */
GLECMA_INTERNAL_API bool glecma_block_set_storage(GLECMA_DataBlock * block, void * base, size_t length, size_t capacity);

/** @brief What a detach of the block must present; NULL is undefined. */
GLECMA_INTERNAL_API const void * glecma_block_detach_key(const GLECMA_DataBlock * block);

/* ---- Heap images --------------------------------------------------------------------------------------------------- */

/** @brief Writes an engine block's length and bytes. ::GRHEAP_ERR_INVALID for a block that bytes cannot make again: one
 *  with a table of its own (and so a detach key), and a shared one. */
GLECMA_INTERNAL_API GRHEAP_Result glecma_block_to_image(const GLECMA_DataBlock * block, GRHEAP_ImageWriter * writer);

/** @brief Makes the block those bytes are, paid by the agent's context; for a `restore` hook, so nothing collects.
 *  `*out_block` is written only on success. */
GLECMA_INTERNAL_API GRHEAP_Result glecma_block_from_image(GLECMA_Agent * agent, uint64_t max_length,
    GRHEAP_ImageReader * reader, GLECMA_DataBlock ** out_block);

/** @brief The stable code of the RangeError an answer is: of `REFUSED`, `IMPOSSIBLE` or `OVER_CAP`. */
GLECMA_INTERNAL_API GLECMA_ErrorCode glecma_block_error_code(GLECMA_BlockAnswer answer);

/* ---- External memory and the collector ------------------------------------------------------------------------------ */

/**
 * @brief Collects when the external memory taken since the last collection and `bytes` more pass the threshold.
 *
 * The heap sees a buffer of a gigabyte as one small cell, so whoever takes external memory that a heap object keeps says
 * so: this before the memory is taken, ::glecma_external_added once it is had. A GC point.
 *
 * The threshold is ::GLECMA_EXTERNAL_PRESSURE_BYTES or, if more, the external bytes that survived the last collection,
 * those of the shared blocks among them; in
 * a deterministic context it is the constant, and only a collection that decides weak references starts the count again,
 * so that when one runs depends on what the program allocated and on nothing else.
 */
GLECMA_INTERNAL_API void glecma_external_pressure(GLECMA_Agent * agent, uint64_t bytes);

/** @brief Counts external bytes the agent has just taken. */
GLECMA_INTERNAL_API void glecma_external_added(GLECMA_Agent * agent, uint64_t bytes);

/** @brief What the funnel has done, for a host's statistics and the tests. */
typedef struct {
  uint64_t blocks_refused; ///< Blocks whose bytes the budget or the allocator refused: the budget's own count does not
                           ///< rise for them.
  uint64_t since_gc;       ///< External bytes taken since the last collection that counts.
  uint64_t pressed;        ///< Collections external memory brought on.
} GLECMA_ExternalStats;

/** @brief Those counts now. */
GLECMA_INTERNAL_API GLECMA_ExternalStats glecma_external_stats(GLECMA_Agent * agent);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GLECMA_SRC_BUFFER_BLOCK_H */
