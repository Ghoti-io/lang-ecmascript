/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Lang-ecmascript.
 */

// Inspection runs no script: an object whose getters would throw is listed,
// its descriptors are read, its environments are walked by name, and no
// getter runs. The getters here are natives that count their calls; they
// stand for script a debugger must never run, and a count above zero is a
// reflection path that called one.

#include "../agent_fixture.h"
#include "../object_helpers.h"

#include "env/env.h"
#include "key/key.h"
#include "object/function.h"
#include "call/call.h"
#include "object/object.h"

#include <ghoti.io/runtime-heap/heap.h>

using namespace glecma_test;

namespace {

int getter_calls = 0;

GLECMA_Result throwing_getter(GLECMA_Agent *, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome *,
    GLECMA_Failure *) {
  getter_calls++;
  return GLECMA_ERR_INTERNAL;
}

const GLECMA_Native kThrowing = {sizeof(GLECMA_Native), 1, "throwing getter", throwing_getter};

}  // namespace

TEST(Inspection, AnObjectWhoseGettersWouldThrowIsListedAndDescribedAndNoGetterRuns) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  getter_calls = 0;
  GLECMA_Handle getter;
  ASSERT_EQ(glecma_native_function_new(a, &kThrowing, GLECMA_NO_HANDLE, &getter, nullptr), GLECMA_OK);
  GLECMA_Handle o = new_object(a);
  GLECMA_Handle child = new_object(a, o);
  EXPECT_TRUE(define(a, o, name_key(a, "bad"), accessor_desc(getter, getter)));
  EXPECT_TRUE(define(a, o, name_key(a, "data"), data_desc(num(a, 3))));
  EXPECT_TRUE(define(a, o, index_key(a, 1), accessor_desc(getter, GLECMA_NO_HANDLE)));
  EXPECT_TRUE(define(a, child, name_key(a, "own"), accessor_desc(getter, getter)));

  // The key list of each object, in the order the clause fixes.
  for (GLECMA_Handle x : {o, child}) {
    GLECMA_Handle keys;
    ASSERT_EQ(glecma_object_own_keys(a, x, &keys, nullptr), GLECMA_OK);
    uint32_t n = 0;
    ASSERT_EQ(glecma_slots_length(a, keys, &n), GLECMA_OK);
    EXPECT_EQ(n, x == o ? 3u : 1u);
  }
  // The descriptor of an accessor names its functions; the functions are not called.
  bool found = false;
  GLECMA_PropertyDescriptor d{};
  ASSERT_EQ(glecma_object_get_own_property(a, o, name_key(a, "bad"), &found, &d, nullptr), GLECMA_OK);
  ASSERT_TRUE(found);
  EXPECT_TRUE((d.fields & GLECMA_DESC_GET) != 0 && (d.fields & GLECMA_DESC_SET) != 0);
  EXPECT_EQ(get(a, d.get), get(a, getter));
  ASSERT_EQ(glecma_object_get_own_property(a, o, index_key(a, 1), &found, &d, nullptr), GLECMA_OK);
  ASSERT_TRUE(found);
  EXPECT_EQ(get(a, d.get), get(a, getter));
  // The prototype link, the extensibility and the property count are readable too.
  GLECMA_Handle proto;
  ASSERT_EQ(glecma_object_get_prototype(a, child, &proto, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, proto), get(a, o));
  bool ext = false;
  ASSERT_EQ(glecma_object_is_extensible(a, o, &ext, nullptr), GLECMA_OK);
  EXPECT_TRUE(ext);
  EXPECT_EQ(glecma_object_property_count(get(a, o)), 3u);
  // An environment is walked by name, binding by binding.
  GLECMA_Handle env;
  ASSERT_EQ(glecma_env_new_declarative(a, GLECMA_NO_HANDLE, &env, nullptr), GLECMA_OK);
  GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
  ASSERT_EQ(glecma_env_create_mutable_binding(a, env, name_key(a, "inner"), false, &out, nullptr), GLECMA_OK);
  bool bound = false;
  uint32_t slot = 0;
  ASSERT_EQ(glecma_env_find_slot(a, env, name_key(a, "inner"), &bound, &slot, nullptr), GLECMA_OK);
  ASSERT_TRUE(bound);
  GLECMA_Handle name;
  ASSERT_EQ(glecma_env_slot_name(a, env, slot, &name, nullptr), GLECMA_OK);
  EXPECT_EQ(get(a, name), get(a, name_key(a, "inner")));
  EXPECT_EQ(getter_calls, 0) << "an inspection path called a getter";

  // The control: the counting getter is a function a call reaches, so a count
  // of zero above says the paths did not call it, not that it cannot be counted.
  GLECMA_Outcome called = GLECMA_OUTCOME_INIT;
  GLECMA_Handle undefined, arguments;
  ASSERT_EQ(glecma_handle_new(a, GLECMA_UNDEFINED, &undefined, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_slots_new(a, 0, &arguments, nullptr), GLECMA_OK);
  GLECMA_Result r = glecma_call_native(a, getter, undefined, arguments, &called, nullptr);
  EXPECT_EQ(r, GLECMA_ERR_INTERNAL) << "the control's own result is the getter's";
  EXPECT_EQ(getter_calls, 1) << "the control: the getter counts its own call";
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
