// SPDX-License-Identifier: LGPL-3.0-only
//
// The fixture that stands for the host: it makes the group, the context and
// the heap, and the engine attaches. The heap's instruments are left to the
// environment, as `make test-torture` and `make test-mark-torture` set them
// (GRHEAP_TORTURE, GRHEAP_VERIFY, GRHEAP_RELOCATE, GRHEAP_MARK_TORTURE), and
// the page provider's granule to GLECMA_TEST_PAGE_GRANULE, so every suite
// that uses it runs under each mode and each granule unchanged.
//
// When GLECMA_TEST_GC_REPORT names a file, every world appends the GC points
// its heap saw and acted on, by kind, when it is destroyed; the torture gates
// read it (tools/check-gc-points.py). A world that turns a torture mode on
// itself appends nothing: what it acted on says nothing about the mode the
// arm set.

#ifndef GHOTI_IO_GLECMA_TESTS_AGENT_FIXTURE_H
#define GHOTI_IO_GLECMA_TESTS_AGENT_FIXTURE_H

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "test_helpers.h"

#include "agent/agent.h"
#include "heap/heap.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/options.h>
#include <ghoti.io/runtime-core/b/page.h>
#include <ghoti.io/runtime-core/b/seeds.h>
#include <ghoti.io/runtime-heap/image.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/options.h>

#include <gtest/gtest.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

#if !defined(_WIN32)
#include <dlfcn.h>
#endif

namespace glecma_test {

// The granule the page provider reports: GLECMA_TEST_PAGE_GRANULE, or the
// system's. A mapping that is not whole granules is counted and fails the
// world, which is the geometry gate under a 16 KiB and a 64 KiB granule.
inline size_t test_page_granule() {
  const char * g = std::getenv("GLECMA_TEST_PAGE_GRANULE");
  if (g != nullptr && *g != '\0') {
    return static_cast<size_t>(std::strtoull(g, nullptr, 10));
  }
  return grcore_page_provider_default()->page_size;
}

// A page provider over the system's that reports a granule of its own (a
// multiple of the system's page, so every mapping it hands out is still the
// system's), counts its live mappings, and can refuse every map.
struct TestPages {
  GRCORE_PageProvider vtable = GRCORE_PAGE_PROVIDER_INIT(nullptr, 0, nullptr, nullptr, nullptr);
  size_t granule = 0;
  bool fail = false;
  size_t fail_at = SIZE_MAX; // refuse the map request with this index (calls counts them all)
  // Atomic, because the contexts of one group may be on several threads.
  std::atomic<size_t> calls{0};          // requests made, refused ones included
  std::atomic<long> live{0};
  std::atomic<long> misaligned{0};
  std::atomic<long> maps{0};

  TestPages(const TestPages &) = delete;
  TestPages & operator=(const TestPages &) = delete;
  explicit TestPages(size_t g) : granule(g) {
    vtable.ctx = this;
    vtable.page_size = g;
    vtable.map = [](void * c, size_t n) -> void * {
      auto * self = static_cast<TestPages *>(c);
      if (n % self->granule != 0) {
        self->misaligned++;
      }
      size_t index = self->calls++;
      if (self->fail || index == self->fail_at) {
        return nullptr;
      }
      const GRCORE_PageProvider * d = grcore_page_provider_default();
      void * p = d->map(d->ctx, n);
      if (p != nullptr) {
        self->live++;
        self->maps++;
      }
      return p;
    };
    vtable.unmap = [](void * c, void * p, size_t n) {
      const GRCORE_PageProvider * d = grcore_page_provider_default();
      d->unmap(d->ctx, p, n);
      static_cast<TestPages *>(c)->live--;
    };
  }
};

// What a test wants of its world. -1 leaves an instrument to the environment.
struct WorldConfig {
  bool create_heap = true;
  bool attach = true;
  GRHEAP_Mode mode = GRHEAP_MODE_COLLECTED;
  unsigned address_bits = 0; // 0: the heap's default
  uint64_t memory = GRCORE_UNLIMITED;
  uint64_t reserve = GRCORE_DEFAULT_MEMORY_RESERVE;
  int torture = -1;
  int verify = -1;   // 0 off, 1 count, 2 abort
  int relocate = -1;
  int mark_torture = -1;
  int weak_poison = -1; // 0 off, 1 on
  bool master_seeded = false; // supply `master_seed` as the group's
  uint64_t master_seed = 0;
  GRCORE_Capabilities capabilities = 0; // what the context is granted
  GRCORE_Group * group = nullptr;       // the group of another world, which outlives this one; or this makes its own
  std::function<void(GRCORE_Options *)> engine_options;
};

// A world in which nothing collects behind a test's back: for a test that
// asserts exactly when a collection happens.
inline WorldConfig steady(WorldConfig c = WorldConfig()) {
  c.torture = 0;
  c.relocate = 0;
  c.mark_torture = 0;
  return c;
}

inline bool env_on(const char * name) {
  const char * v = std::getenv(name);
  return v != nullptr && *v != '\0' && std::strcmp(v, "0") != 0;
}

struct World {
  CountingAllocator allocator;
  TestPages pages;
  GRCORE_Group * group = nullptr;
  GRCORE_Context * ctx = nullptr;
  GRHEAP_Heap * heap = nullptr;
  GLECMA_Agent * agent = nullptr;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Result attached = GLECMA_ERR_INTERNAL;
  bool forced_torture = false; // the config turned a torture mode on
  bool owns_group = true;

  explicit World(const WorldConfig & config = WorldConfig()) : pages(test_page_granule()) {
    forced_torture = config.torture > 0 || config.mark_torture > 0;
    owns_group = config.group == nullptr;
    if (owns_group) {
      EXPECT_EQ(grcore_group_create(allocator.get(), &pages.vtable, &group), GRCORE_OK);
    } else {
      group = config.group;
    }
    if (config.master_seeded) {
      EXPECT_EQ(grcore_group_seed(group, config.master_seed), GRCORE_OK);
    }
    GRCORE_Options * o = nullptr;
    EXPECT_EQ(grcore_options_create(nullptr, &o), GRCORE_OK);
    EXPECT_EQ(grcore_options_set_memory_bytes(o, config.memory), GRCORE_OK);
    EXPECT_EQ(grcore_options_set_memory_reserve(o, config.reserve), GRCORE_OK);
    EXPECT_EQ(grcore_options_set_capabilities(o, config.capabilities), GRCORE_OK);
    if (config.engine_options) {
      config.engine_options(o);
    }
    EXPECT_EQ(grcore_context_create(group, o, &ctx), GRCORE_OK);
    grcore_options_destroy(o);
    if (config.create_heap) {
      GRHEAP_Options * h = nullptr;
      EXPECT_EQ(grheap_options_create(nullptr, &h), GRHEAP_OK);
      EXPECT_EQ(grheap_options_set_mode(h, config.mode), GRHEAP_OK);
      if (config.address_bits != 0) {
        EXPECT_EQ(grheap_options_set_address_bits(h, config.address_bits), GRHEAP_OK);
      }
      if (config.torture >= 0) {
        grheap_options_set_torture(h, config.torture != 0);
      }
      if (config.verify >= 0) {
        grheap_options_set_verify(h, config.verify == 0   ? GRHEAP_VERIFY_OFF
                                     : config.verify == 1 ? GRHEAP_VERIFY_COUNT
                                                          : GRHEAP_VERIFY_ABORT);
      }
      if (config.weak_poison >= 0) {
        EXPECT_EQ(grheap_options_set_weak_poison(h, config.weak_poison != 0), GRHEAP_OK);
      }
      if (config.mark_torture >= 0) {
        grheap_options_set_mark_torture(h, static_cast<GRHEAP_MarkTorture>(config.mark_torture));
      }
      if (env_on("GRHEAP_RELOCATE")) {
        // A run that asked for relocation must have a heap that relocates,
        // or it passes for the wrong reason.
        EXPECT_TRUE(grheap_relocation_available())
            << "GRHEAP_RELOCATE is set and the runtime-heap loaded was not built with RELOCATE=yes";
      }
      if (config.relocate == 0) {
        set_relocate(h, false);
      }
      EXPECT_EQ(grheap_heap_create(ctx, h, &heap), GRHEAP_OK);
      grheap_options_destroy(h);
    }
    if (config.attach) {
      attached = glecma_agent_attach(ctx, &failure, &agent);
      EXPECT_EQ(attached, GLECMA_OK) << (failure.reason ? failure.reason : "");
    }
  }

  // relocate.h is installed only by a relocation build; the setter is looked
  // up so that one test source serves both builds.
  static void set_relocate(GRHEAP_Options * h, bool on);

  World(const World &) = delete;
  World & operator=(const World &) = delete;

  ~World() {
    report_gc_points();
    if (ctx != nullptr) {
      EXPECT_EQ(grcore_context_destroy(ctx), GRCORE_OK);
    }
    if (group != nullptr && owns_group) {
      EXPECT_EQ(grcore_group_destroy(group), GRCORE_OK);
    }
    EXPECT_EQ(allocator.live(), 0u) << "the context left an allocation behind";
    EXPECT_EQ(pages.live, 0) << "the context left a mapping behind";
    EXPECT_EQ(pages.misaligned, 0) << "a mapping that was not whole granules of " << pages.granule;
  }

  void report_gc_points() const {
    const char * path = std::getenv("GLECMA_TEST_GC_REPORT");
    if (path == nullptr || *path == '\0' || heap == nullptr || forced_torture) {
      return;
    }
    std::FILE * f = std::fopen(path, "a");
    if (f == nullptr) {
      ADD_FAILURE() << "cannot append to " << path;
      return;
    }
    // tools/check-gc-points.py names the kinds by these numbers.
    static_assert(GRHEAP_GC_POINT_KIND_COUNT == 6, "a GC-point kind was added: name it in tools/check-gc-points.py");
    std::fprintf(f, "granule %zu\n", pages.granule);
    std::fprintf(f, "relocation %d\n", grheap_relocation_available() ? 1 : 0);
    for (int k = 0; k < GRHEAP_GC_POINT_KIND_COUNT; k++) {
      uint64_t seen = 0, acted = 0;
      grheap_gc_point_counts(heap, static_cast<GRHEAP_GcPointKind>(k), &seen, &acted);
      std::fprintf(f, "%d %llu %llu\n", k, static_cast<unsigned long long>(seen),
          static_cast<unsigned long long>(acted));
    }
    GRHEAP_Stats s{};
    if (grheap_stats(heap, &s) == GRHEAP_OK) {
      std::fprintf(f, "stats %llu %llu %llu %llu\n", static_cast<unsigned long long>(s.collections),
          static_cast<unsigned long long>(s.mark_steps), static_cast<unsigned long long>(s.mark_cycles),
          static_cast<unsigned long long>(s.verify_violations));
    }
    std::fclose(f);
  }

  GRHEAP_Stats stats() const {
    GRHEAP_Stats s{};
    EXPECT_EQ(grheap_stats(heap, &s), GRHEAP_OK);
    return s;
  }
};

// One open scope for the length of a block.
struct Scope {
  GLECMA_Agent * agent;
  explicit Scope(GLECMA_Agent * a) : agent(a) { EXPECT_EQ(glecma_scope_open(agent, nullptr), GLECMA_OK); }
  ~Scope() { EXPECT_EQ(glecma_scope_close(agent), GLECMA_OK); }
  Scope(const Scope &) = delete;
  Scope & operator=(const Scope &) = delete;
};

#define GLECMA_TEST_STR_INNER(x) #x
#define GLECMA_TEST_STR(x) GLECMA_TEST_STR_INNER(x)

inline void World::set_relocate(GRHEAP_Options * h, bool on) {
#if !defined(_WIN32)
  using Setter = GRHEAP_Result (*)(GRHEAP_Options *, bool);
  void * sym = dlsym(RTLD_DEFAULT, GLECMA_TEST_STR(grheap_options_set_relocate));
  if (sym != nullptr) {
    Setter setter;
    std::memcpy(&setter, &sym, sizeof(setter));
    EXPECT_EQ(setter(h, on), GRHEAP_OK);
  }
#else
  (void)h;
  (void)on;
#endif
}

inline GLECMA_Value get(GLECMA_Agent * agent, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_ABSENT;
  EXPECT_EQ(glecma_handle_get(agent, h, &v), GLECMA_OK);
  return v;
}

}  // namespace glecma_test

#endif  // GHOTI_IO_GLECMA_TESTS_AGENT_FIXTURE_H
