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

// Steps of a sweep, each on a machine as it was before the first step.
//
// A sweep that refuses the n-th allocation, or pauses at every n-th poll, needs a machine nothing has run on: a run
// leaves shapes, compiled functions and globals behind, and the next one then allocates less. Under the torture arms the
// making of a realm costs far more than the short program a step runs, and it is the same work at every step, before any
// fault is armed. So the machine is made once and each step runs on a copy of it: in a child process, which has the whole
// heap at the same addresses, runs the step, destroys the machine (with every check of its destructor) and hands back
// what the step returned. The making itself is refused, collected and moved by the suites that sweep it (test_realm,
// test_agent). Where there is no fork, each step makes a machine of its own.

#ifndef GHOTI_IO_GLECMA_TESTS_MACHINE_COPIES_H
#define GHOTI_IO_GLECMA_TESTS_MACHINE_COPIES_H

#include "script_machine.h"

#include <gtest/gtest.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#if !defined(_WIN32)
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace glecma_test {

// What a step hands back: numbers whose meaning is the sweep's, and a text.
struct StepResult {
  uint64_t n[8] = {};
  std::string text;
};

template <class M>
class Copies {
 public:
  explicit Copies(std::function<std::unique_ptr<M>()> make) : make_(std::move(make)) {}

  // The machine every step starts from. A step must not be run on it.
  M & original() {
    if (!machine_) {
      machine_ = make_();
    }
    return *machine_;
  }

  // Runs `body` on a copy. A failed expectation of the body, an abort and a crash each fail the calling test, which reads
  // zeros and an empty text then.
  template <class Body>
  StepResult step(Body body) {
    StepResult out;
#if defined(_WIN32)
    std::unique_ptr<M> own = make_();
    body(*own, out);
#else
    (void)original();
    int ends[2];
    if (pipe(ends) != 0) {
      ADD_FAILURE() << "pipe: " << std::strerror(errno);
      return out;
    }
    std::fflush(nullptr); // or the child would write what is buffered a second time
    const pid_t child = fork();
    if (child == 0) {
      close(ends[0]);
      const int before = failures();
      body(*machine_, out);
      machine_.reset();
      const bool failed = failures() > before;
      std::string wire(reinterpret_cast<const char *>(out.n), sizeof out.n);
      wire += out.text;
      put(ends[1], wire);
      close(ends[1]);
      std::exit(failed ? kStepFailed : 0); // not _exit: the coverage build writes its counts at exit
    }
    close(ends[1]);
    std::string wire;
    if (child > 0) {
      char block[4096];
      for (;;) {
        const ssize_t got = read(ends[0], block, sizeof block);
        if (got > 0) {
          wire.append(block, static_cast<size_t>(got));
        } else if (got == 0 || errno != EINTR) {
          break;
        }
      }
    }
    close(ends[0]);
    if (child < 0) {
      ADD_FAILURE() << "fork: " << std::strerror(errno);
      return out;
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    if (WIFSIGNALED(status)) {
      ADD_FAILURE() << "a step was ended by signal " << WTERMSIG(status);
    } else if (WEXITSTATUS(status) != 0) {
      ADD_FAILURE() << "a step ended with status " << WEXITSTATUS(status) << " (" << kStepFailed
                    << ": an expectation above failed)";
    }
    if (wire.size() >= sizeof out.n) {
      std::memcpy(out.n, wire.data(), sizeof out.n);
      out.text = wire.substr(sizeof out.n);
    } else if (status == 0) {
      ADD_FAILURE() << "a step handed nothing back";
    }
#endif
    return out;
  }

 private:
  static constexpr int kStepFailed = 97;

#if !defined(_WIN32)
  static int failures() {
    const ::testing::TestResult * r = ::testing::UnitTest::GetInstance()->current_test_info()->result();
    int count = 0;
    for (int i = 0; i < r->total_part_count(); i++) {
      count += r->GetTestPartResult(i).failed() ? 1 : 0;
    }
    return count;
  }

  static void put(int fd, const std::string & wire) {
    for (size_t done = 0; done < wire.size();) {
      const ssize_t wrote = write(fd, wire.data() + done, wire.size() - done);
      if (wrote > 0) {
        done += static_cast<size_t>(wrote);
      } else if (wrote < 0 && errno != EINTR) {
        std::_Exit(kStepFailed);
      }
    }
  }
#endif

  std::function<std::unique_ptr<M>()> make_;
  std::unique_ptr<M> machine_;
};

inline Copies<Machine> machine_copies(const WorldConfig & config = WorldConfig()) {
  return Copies<Machine>([config] { return std::make_unique<Machine>(config); });
}

}  // namespace glecma_test

#endif /* GHOTI_IO_GLECMA_TESTS_MACHINE_COPIES_H */
