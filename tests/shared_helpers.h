// SPDX-License-Identifier: LGPL-3.0-only
//
// What the suites of shared memory have in common: a buffer handed from one machine to another, and machines on threads of
// their own in one group.

#ifndef GHOTI_IO_GLECMA_TESTS_SHARED_HELPERS_H
#define GHOTI_IO_GLECMA_TESTS_SHARED_HELPERS_H

#include "agent_fixture.h"
#include "object_helpers.h"
#include "script_machine.h"

#include "buffer/block.h"
#include "object/buffer_object.h"

#include <ghoti.io/runtime-core/b/region.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace glecma_test {

// Ends the program with a message when a test of waiting never ends, so that a lost wakeup is a failure that names its test.
class Watchdog {
 public:
  explicit Watchdog(int seconds = 600) {
    thread = std::thread([this, seconds] {
      std::unique_lock<std::mutex> lock(mutex);
      if (!over.wait_for(lock, std::chrono::seconds(seconds), [this] { return done; })) {
        const ::testing::TestInfo * test = ::testing::UnitTest::GetInstance()->current_test_info();
        std::printf("[  FAILED  ] %s.%s hangs: not over in %d seconds\n", test->test_suite_name(), test->name(), seconds);
        std::fflush(stdout);
        std::_Exit(1);
      }
    });
  }
  ~Watchdog() {
    {
      std::lock_guard<std::mutex> lock(mutex);
      done = true;
    }
    over.notify_one();
    thread.join();
  }

 private:
  std::mutex mutex;
  std::condition_variable over;
  bool done = false;
  std::thread thread;
};

inline WorldConfig sharing_config(GRCORE_Capabilities granted = GRCORE_CAPABILITIES_ALL) {
  WorldConfig c;
  c.capabilities = granted;
  return c;
}

inline GLECMA_Value global_value(Machine & m, const std::string & name) {
  Scope inner(m.w.agent);
  GLECMA_Handle global = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
  return get_value(m.w.agent, global, name_key(m.w.agent, name));
}

// The block of the buffer that a global names.
inline GLECMA_DataBlock * block_named(Machine & m, const std::string & name) {
  return glecma_buffer_block(m.w.agent, global_value(m, name));
}

// What travels from one agent to another: a reference to the region, and the maximum of the buffer it was taken from.
struct Token {
  GRCORE_Region * region = nullptr;
  uint64_t max = GLECMA_BLOCK_FIXED;
  std::string name;
};

inline Token token_of(Machine & m, const std::string & name) {
  const GLECMA_Value v = global_value(m, name);
  Token t{glecma_buffer_block(m.w.agent, v)->region, glecma_buffer_max_length(m.w.agent, v), name};
  grcore_region_retain(t.region);
  return t;
}

// Makes the buffer a global of `m`, as another object of the same memory.
inline void receive(Machine & m, const Token & t, const std::string & name) {
  Scope inner(m.w.agent);
  GLECMA_DataBlock * block = nullptr;
  ASSERT_EQ(glecma_shared_block_of(m.w.agent, t.region, &block, nullptr), GLECMA_BLOCK_DONE);
  GLECMA_Handle global = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE, object = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_global_object(m.w.agent, m.realm, &global, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_intrinsic(m.w.agent, m.realm, GLECMA_INTRINSIC_SHARED_ARRAY_BUFFER_PROTOTYPE, &proto, nullptr, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_shared_buffer_of_block(m.w.agent, proto, block, t.max, &object, nullptr), GLECMA_OK);
  ASSERT_TRUE(set_value(m.w.agent, global, name_key(m.w.agent, name), object));
}

// Runs `body` for 1, 2, ... in a machine and on a thread of its own each, in the group of `m` and with its buffers named
// `names`; and for 0 in `m`, on this thread. Returns when every one has ended.
inline void together(Machine & m, const std::vector<std::string> & names, int others, const std::function<void(Machine &, int)> & body) {
  std::vector<Token> tokens;
  for (const std::string & name : names) {
    tokens.push_back(token_of(m, name));
  }
  std::vector<std::thread> threads;
  for (int i = 1; i <= others; i++) {
    threads.emplace_back([&, i] {
      WorldConfig c = sharing_config();
      c.group = m.w.group;
      Machine peer(c);
      for (const Token & t : tokens) {
        receive(peer, t, t.name);
      }
      body(peer, i);
    });
  }
  body(m, 0);
  for (std::thread & t : threads) {
    t.join();
  }
  for (Token & t : tokens) {
    grcore_region_release(t.region);
  }
}

}  // namespace glecma_test

#endif /* GHOTI_IO_GLECMA_TESTS_SHARED_HELPERS_H */
