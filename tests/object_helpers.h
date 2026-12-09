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

// What the object-model suites share: making keys, values and objects, and
// the short forms of the operations a test calls many times.

#ifndef GHOTI_IO_GLECMA_TESTS_OBJECT_HELPERS_H
#define GHOTI_IO_GLECMA_TESTS_OBJECT_HELPERS_H

#include "agent_fixture.h"

#include "key/key.h"
#include "object/object.h"
#include "string/str.h"

#include <string>

namespace glecma_test {

inline bool tortured() {
  return env_on("GRHEAP_TORTURE") || env_on("GRHEAP_MARK_TORTURE");
}

inline GLECMA_Handle hold(GLECMA_Agent * agent, GLECMA_Value v) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_handle_new(agent, v, &h, nullptr), GLECMA_OK);
  return h;
}

inline GLECMA_Handle name_key(GLECMA_Agent * agent, const std::string & name) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_key_from_latin1(agent, reinterpret_cast<const uint8_t *>(name.data()), name.size(), &h, nullptr),
      GLECMA_OK);
  return h;
}

inline GLECMA_Handle index_key(GLECMA_Agent * agent, uint64_t index) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_key_from_uint64(agent, index, &h, nullptr), GLECMA_OK);
  return h;
}

inline GLECMA_Handle symbol_key(GLECMA_Agent * agent, const std::string & description) {
  GLECMA_Handle d = GLECMA_NO_HANDLE, s = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_string_from_latin1(agent, reinterpret_cast<const uint8_t *>(description.data()),
                description.size(), &d, nullptr),
      GLECMA_OK);
  EXPECT_EQ(glecma_symbol_new(agent, d, &s, nullptr), GLECMA_OK);
  return s;
}

inline GLECMA_Handle num(GLECMA_Agent * agent, int32_t i) {
  return hold(agent, glecma_number_from_int32(i));
}

inline GLECMA_Handle new_object(GLECMA_Agent * agent, GLECMA_Handle proto = GLECMA_NO_HANDLE,
    uint32_t type = GLECMA_OBJECT_TYPE_ORDINARY) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_object_new(agent, type, proto, &h, &f), GLECMA_OK) << (f.message ? f.message : "");
  return h;
}

inline GLECMA_PropertyDescriptor data_desc(GLECMA_Handle value, bool w = true, bool e = true, bool c = true) {
  GLECMA_PropertyDescriptor d{};
  d.fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
  d.writable = w;
  d.enumerable = e;
  d.configurable = c;
  d.value = value;
  d.get = GLECMA_NO_HANDLE;
  d.set = GLECMA_NO_HANDLE;
  return d;
}

inline GLECMA_PropertyDescriptor accessor_desc(GLECMA_Handle get, GLECMA_Handle set, bool e = true, bool c = true) {
  GLECMA_PropertyDescriptor d{};
  d.fields = GLECMA_DESC_GET | GLECMA_DESC_SET | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
  d.enumerable = e;
  d.configurable = c;
  d.value = GLECMA_NO_HANDLE;
  d.get = get;
  d.set = set;
  return d;
}

inline bool define(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k, const GLECMA_PropertyDescriptor & d) {
  bool ok = false;
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_object_define_own_property(agent, o, k, &d, &ok, &f), GLECMA_OK) << (f.message ? f.message : "");
  return ok;
}

inline bool put(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k, int32_t v) {
  return define(agent, o, k, data_desc(num(agent, v)));
}

inline bool del_prop(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k) {
  bool ok = false;
  EXPECT_EQ(glecma_object_delete(agent, o, k, &ok, nullptr), GLECMA_OK);
  return ok;
}

// The value a get finds (the getter, for an accessor with one).
inline GLECMA_Value get_value(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k) {
  GLECMA_GetResult r{};
  EXPECT_EQ(glecma_object_get(agent, o, k, o, &r, nullptr), GLECMA_OK);
  return get(agent, r.handle);
}

inline bool set_value(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle v) {
  GLECMA_SetResult r{};
  EXPECT_EQ(glecma_object_set(agent, o, k, v, o, &r, nullptr), GLECMA_OK);
  return r.setter || r.ok;
}

inline GLECMA_Value shape_of(GLECMA_Agent * agent, GLECMA_Handle o) {
  return glecma_object_shape_value(get(agent, o));
}

inline void collect(World & w) {
  ASSERT_EQ(grheap_collect(w.heap), GRHEAP_OK);
}

inline std::string string_of(GLECMA_Value s) {
  std::string out;
  for (uint32_t i = 0; i < glecma_string_value_length(s); i++) {
    out.push_back(static_cast<char>(glecma_string_value_unit_at(s, i)));
  }
  return out;
}

}  // namespace glecma_test

#endif /* GHOTI_IO_GLECMA_TESTS_OBJECT_HELPERS_H */
