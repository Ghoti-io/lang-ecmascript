// SPDX-License-Identifier: LGPL-3.0-only
//
// A second, test-only engine that shares the context's heap with this one
// under a different value encoding: low-bit tagging, a
// reference being the cell's address with the low bit set, an integer
// shifted up three bits with tag 2. Its one heap type, a pair, holds one of
// its own words and one of this engine's, which its trace reports with this
// engine's codec (the codec per slot kind); its root source names its
// own codec. Nothing here is part of the library.

#ifndef GHOTI_IO_GLECMA_TESTS_SECOND_ENGINE_H
#define GHOTI_IO_GLECMA_TESTS_SECOND_ENGINE_H

#include "agent_fixture.h"

#include <ghoti.io/runtime-core/b/roots.h>
#include <ghoti.io/runtime-heap/store.h>
#include <ghoti.io/runtime-heap/type.h>

#include <cstdint>
#include <vector>

namespace glecma_test {

inline const GRCORE_ValueCodec kSecondCodec = {
    /*tag_mask*/ 0x7, /*tag_value*/ 0x1, /*mask*/ ~UINT64_C(0x7), /*shift*/ 0, /*base*/ 0};

inline uint64_t second_ref(const void * cell) {
  return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cell)) | 1u;
}
inline void * second_cell(uint64_t w) {
  return reinterpret_cast<void *>(static_cast<uintptr_t>(w & ~UINT64_C(7)));
}
inline uint64_t second_int(int64_t i) {
  return (static_cast<uint64_t>(i) << 3) | 2u;
}

struct SecondPair {
  uint64_t own;     // a word of the second engine
  uint64_t foreign; // a word of lang-ecmascript, held directly
  uint64_t id;      // plain data
};

inline void second_pair_trace(GRHEAP_Tracer * t, void * payload) {
  auto * p = static_cast<SecondPair *>(payload);
  grheap_trace_word(t, &p->own);
  grheap_trace_word_with(t, &p->foreign, &glecma_value_codec);
}

inline const GRHEAP_Type kSecondPair = GRHEAP_TYPE_INIT_CODEC("test second-engine pair", sizeof(SecondPair),
    second_pair_trace, nullptr, nullptr, nullptr, nullptr, &kSecondCodec);

// Its roots: a vector of its own words, reported as precise slots.
struct SecondRoots {
  std::vector<uint64_t> slots;
};

inline void second_enumerate(GRCORE_Context *, void * value, const GRCORE_RootVisitor * visitor) {
  auto * r = static_cast<SecondRoots *>(value);
  if (visitor->slot == nullptr) {
    return;
  }
  for (uint64_t & s : r->slots) {
    visitor->slot(visitor->user, &s);
  }
}

inline const GRCORE_RootSource kSecondRootSource =
    GRCORE_ROOT_SOURCE_INIT_CODEC("test second engine", second_enumerate, &kSecondCodec);

// The second engine attached to a world: its root source registered, removed
// again when it goes.
struct SecondEngine {
  World & w;
  SecondRoots roots;
  explicit SecondEngine(World & world, size_t slots) : w(world) {
    roots.slots.assign(slots, second_int(0));
    EXPECT_EQ(grcore_context_add_root_source(w.ctx, &kSecondRootSource, &roots), GRCORE_OK);
  }
  ~SecondEngine() { EXPECT_EQ(grcore_context_remove_root_source(w.ctx, &kSecondRootSource, &roots), GRCORE_OK); }
  SecondEngine(const SecondEngine &) = delete;
  SecondEngine & operator=(const SecondEngine &) = delete;

  // A new pair in root slot `slot`; a GC point.
  SecondPair * make(size_t slot, uint64_t id) {
    void * cell = nullptr;
    EXPECT_EQ(grheap_alloc(w.heap, &kSecondPair, &cell), GRHEAP_OK);
    auto * p = static_cast<SecondPair *>(cell);
    grheap_store_word(w.heap, p, &p->own, second_int(0));
    grheap_store_word(w.heap, p, &p->foreign, GLECMA_UNDEFINED);
    p->id = id;
    EXPECT_EQ(grheap_store_word(w.heap, nullptr, &roots.slots[slot], second_ref(p)), GRHEAP_OK);
    return p;
  }
  SecondPair * at(size_t slot) const {
    uint64_t v = roots.slots[slot];
    return (v & 7u) == 1u ? static_cast<SecondPair *>(second_cell(v)) : nullptr;
  }
};

}  // namespace glecma_test

#endif  // GHOTI_IO_GLECMA_TESTS_SECOND_ENGINE_H
