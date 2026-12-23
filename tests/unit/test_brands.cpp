/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */


// The list of object brands (src/object/brands.def) against the engine: every
// row's heap type exists and is an object type, every object heap type of the
// engine has a row, and a type that is no object brand is not taken for one.
// `make check-brands` reads the sources for the same; this reads the built
// engine.

#include "../agent_fixture.h"

#include "agent/agent.h"
#include "object/host.h"
#include "object/object_internal.h"

#include <cstring>
#include <string>
#include <vector>

using namespace glecma_test;

namespace {

struct Row {
  const char * id;
  const char * type;
  int story;
};

const Row rows[] = {
#define GLECMA_BRAND(id, type, story) {#id, type, story},
#include "object/brands.def"
#undef GLECMA_BRAND
};

const char * const foreign = "(named by the host: GLECMA_FOREIGN_REF_TYPE)";

}  // namespace

TEST(Brands, EveryRowNamesAnObjectHeapTypeOfTheEngineAndEveryObjectTypeHasARow) {
  size_t object_types = 0;
  for (size_t i = 0; i < glecma_heap_type_count(); i++) {
    const GRHEAP_Type * t = glecma_heap_type_at(i);
    if (!glecma_heap_type_is_object(t)) {
      continue;
    }
    object_types++;
    bool listed = false;
    for (const Row & r : rows) {
      listed = listed || std::strcmp(r.type, t->name) == 0;
    }
    EXPECT_TRUE(listed) << "the object heap type '" << t->name << "' has no row in brands.def";
  }
  size_t engine_rows = 0;
  for (const Row & r : rows) {
    EXPECT_GE(r.story, 1) << r.id;
    EXPECT_LE(r.story, 11) << r.id;
    if (std::strcmp(r.type, foreign) == 0) {
      continue;  // the host's type: only the macro that makes it is ours
    }
    engine_rows++;
    const GRHEAP_Type * t = glecma_heap_type_by_name(r.type);
    ASSERT_NE(t, nullptr) << r.id << ": the engine has no heap type '" << r.type << "'";
    EXPECT_TRUE(glecma_heap_type_is_object(t)) << r.id << " is not an object heap type";
  }
  EXPECT_EQ(engine_rows, object_types);
  // The control: a type that carries no brand is not taken for one.
  const GRHEAP_Type * shape = glecma_heap_type_by_name("lang-ecmascript shape");
  ASSERT_NE(shape, nullptr);
  EXPECT_FALSE(glecma_heap_type_is_object(shape));
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
