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
 * The seeded mix every hashed table of the agent uses for a value that is
 * not a string: a 64-bit word (a symbol's serial, an index, a Number's bits,
 * a BigInt's limbs folded) mixed with the agent's hash seed, so that which
 * keys collide changes with the seed. Never installed.
 */

#ifndef GHOTI_IO_GLECMA_SRC_VALUE_HASH_H
#define GHOTI_IO_GLECMA_SRC_VALUE_HASH_H

#include <ghoti.io/lang-ecmascript/macros.h>

#include <stdint.h>

/** @brief The splitmix64 finalizer: a bijection of 64-bit words. */
static inline uint64_t glecma_hash_finish(uint64_t x) {
  x ^= x >> 30;
  x *= UINT64_C(0xBF58476D1CE4E5B9);
  x ^= x >> 27;
  x *= UINT64_C(0x94D049BB133111EB);
  return x ^ (x >> 31);
}

/** @brief One 64-bit word folded into a running 64-bit hash under a seed. */
static inline uint64_t glecma_hash_step(uint64_t h, uint64_t seed, uint64_t word) {
  return glecma_hash_finish(h ^ glecma_hash_finish(word ^ seed));
}

/** @brief A 32-bit hash of one 64-bit word under a seed. The seed enters
 *  before the bijection, so two words that collide under one seed are not
 *  made to collide under another. */
static inline uint32_t glecma_hash_word(uint64_t seed, uint64_t word) {
  return (uint32_t)(glecma_hash_finish(word ^ glecma_hash_finish(seed)) >> 32);
}

#endif /* GHOTI_IO_GLECMA_SRC_VALUE_HASH_H */
