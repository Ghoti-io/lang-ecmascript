// SPDX-License-Identifier: LGPL-3.0-only
//
// Copyright (C) 2026 Corey Pennycuff
#ifndef GHOTI_IO_GLECMA_TESTS_COMPILE_MODE_H
#define GHOTI_IO_GLECMA_TESTS_COMPILE_MODE_H

#include "compile/compile.h"

#include <cstdlib>
#include <cstring>

namespace glecma_test {

// The mode a test that runs a script compiles it in: lazy (the default) or, with GLECMA_TEST_COMPILE_MODE=eager, the
// eager test mode, so a whole suite can be run in either.
inline uint32_t test_compile_mode() {
  const char * m = std::getenv("GLECMA_TEST_COMPILE_MODE");
  return m != nullptr && std::strcmp(m, "eager") == 0 ? GLECMA_COMPILE_EAGER : GLECMA_COMPILE_LAZY;
}

}  // namespace glecma_test

// Compiles in the mode the environment names.
inline GLECMA_Result glecma_test_compile(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator,
    const GLECMA_FeatureSet * features, const GLECMA_Limits * limits, GLECMA_Failure * failure, GLECMA_Unit ** out) {
  return glecma_compile_mode(tree, glecma_test::test_compile_mode(), allocator, features, limits, failure, out);
}

// Compiles every function with the script: for a test that reads the nested units.
inline GLECMA_Result glecma_test_compile_eager(const GLECMA_Tree * tree, const GLECMA_Allocator * allocator,
    const GLECMA_FeatureSet * features, const GLECMA_Limits * limits, GLECMA_Failure * failure, GLECMA_Unit ** out) {
  return glecma_compile_mode(tree, GLECMA_COMPILE_EAGER, allocator, features, limits, failure, out);
}

#endif
