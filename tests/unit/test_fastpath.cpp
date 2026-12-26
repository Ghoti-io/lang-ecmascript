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

// The fast paths of [[Get]], [[Set]] and [[HasProperty]] against the slow
// ones. Every case is built twice from nothing, once with the fast paths on
// and once with them declining everything, and what each operation answers
// and leaves behind must be the same: the value, the getter or setter, the
// refusal, the property's form, the watch hook's calls, the global cell, and
// how often an overridden method of the object's type was asked. Each case
// also says whether each fast path takes it, so a path that stops taking
// anything, or takes what it must decline, fails here by name.

#include "../driver.h"
#include "../script_machine.h"

#include "agent/agent_internal.h"
#include "object/elements.h"

#include <functional>
#include <sstream>
#include <thread>

using namespace glecma_test;

namespace {

/* ---- Object types with one method overridden -------------------------------------- */

int asked[6];
enum { ASK_GOP, ASK_DEFINE, ASK_GET, ASK_HAS, ASK_GPO, ASK_SET };

GLECMA_Result o_gop(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, GLECMA_PropertyDescriptor * d,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  asked[ASK_GOP]++;
  return glecma_ordinary_get_own_property(a, o, k, d, out, f);
}
GLECMA_Result o_define(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, const GLECMA_PropertyDescriptor * d,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  asked[ASK_DEFINE]++;
  return glecma_ordinary_define_own_property(a, o, k, d, out, f);
}
GLECMA_Result o_get(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle r, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  asked[ASK_GET]++;
  return glecma_ordinary_get(a, o, k, r, out, f);
}
GLECMA_Result o_has(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Outcome * out, GLECMA_Failure * f) {
  asked[ASK_HAS]++;
  return glecma_ordinary_has_property(a, o, k, out, f);
}
GLECMA_Result o_gpo(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Outcome * out, GLECMA_Failure * f) {
  asked[ASK_GPO]++;
  return glecma_ordinary_get_prototype_of(a, o, out, f);
}

GLECMA_Result o_set(GLECMA_Agent * a, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle v, GLECMA_Handle r,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  asked[ASK_SET]++;
  return glecma_ordinary_set(a, o, k, v, r, out, f);
}

enum Kind_ { T_NONE, T_GOP, T_DEFINE, T_GET, T_HAS, T_GPO, T_SET, T_COUNT };

uint32_t type_of_kind(GLECMA_Agent * a, int kind) {
  static GLECMA_ObjectMethods tables[T_COUNT];
  static const char * const names[T_COUNT] = {"lang-ecmascript test fast plain", "lang-ecmascript test fast gop",
      "lang-ecmascript test fast define", "lang-ecmascript test fast get", "lang-ecmascript test fast has",
      "lang-ecmascript test fast gpo", "lang-ecmascript test fast set"};
  GLECMA_ObjectMethods & t = tables[kind];
  t = GLECMA_ObjectMethods{};
  t.size = sizeof(t);
  t.get_own_property = kind == T_GOP ? o_gop : nullptr;
  t.define_own_property = kind == T_DEFINE ? o_define : nullptr;
  t.get = kind == T_GET ? o_get : nullptr;
  t.has_property = kind == T_HAS ? o_has : nullptr;
  t.get_prototype_of = kind == T_GPO ? o_gpo : nullptr;
  t.set = kind == T_SET ? o_set : nullptr;
  EXPECT_EQ(glecma_methods_fill(&t), GLECMA_OK);
  GLECMA_ObjectTypeIdentity identity{0, 0, names[kind], 1};
  uint32_t type = 0;
  EXPECT_EQ(glecma_object_type_register_methods(a, &identity, &t, &type, nullptr), GLECMA_OK);
  return type;
}

/* ---- The cases ----------------------------------------------------------------------- */

struct Built {
  GLECMA_Handle object = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE;
  GLECMA_Handle receiver = GLECMA_NO_HANDLE; // the object itself when not set
  GLECMA_Handle env = GLECMA_NO_HANDLE, cell = GLECMA_NO_HANDLE;
};

struct Make {
  GLECMA_Agent * a;
  GLECMA_Handle object(GLECMA_Handle proto = GLECMA_NO_HANDLE) {
    return new_object(a, proto);
  }
  GLECMA_Handle typed(int kind, GLECMA_Handle proto = GLECMA_NO_HANDLE) {
    return new_object(a, proto, type_of_kind(a, kind));
  }
  GLECMA_Handle name(const char * s = "x") {
    return name_key(a, s);
  }
  GLECMA_Handle native() {
    static const GLECMA_Native entry = {sizeof(GLECMA_Native), 1, "counting", counting_native};
    GLECMA_Handle f = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &f, nullptr), GLECMA_OK);
    return f;
  }
  void data(GLECMA_Handle o, GLECMA_Handle k, int32_t v, bool writable = true) {
    ASSERT_TRUE(define(a, o, k, data_desc(num(a, v), writable)));
  }
  void accessor(GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle get, GLECMA_Handle set) {
    ASSERT_TRUE(define(a, o, k, accessor_desc(get, set)));
  }
  void lazy(GLECMA_Handle o, GLECMA_Handle k) {
    bool ok = false;
    ASSERT_EQ(glecma_object_define_lazy(a, o, k, GLECMA_ATTR_ALL, GLECMA_MATERIALIZER_TEST_DIGITS,
                  glecma_number_from_int32(5), &ok, nullptr),
        GLECMA_OK);
    ASSERT_TRUE(ok);
  }
  void watch(GLECMA_Handle o, GLECMA_Handle k, uint32_t access) {
    bool found = false;
    ASSERT_EQ(glecma_watch_set(a, o, k, access, &found, nullptr), GLECMA_OK);
    ASSERT_TRUE(found);
  }
};

struct Case {
  const char * name;
  bool get, set, has; // whether each fast path takes it
  std::function<Built(Make &)> build;
};

#define BUILD [](Make & m) -> Built

std::vector<Case> cases() {
  return {
      {"own data", true, true, true, BUILD {
         Built b{m.object(), m.name()};
         m.data(b.object, b.key, 1);
         return b;
       }},
      {"own data of a dictionary", true, true, true, BUILD {
         GLECMA_ShapeThresholds t = {0u, GLECMA_SHAPE_TRANSITION_FANOUT, GLECMA_OBJECT_INLINE_SLOTS};
         EXPECT_EQ(glecma_agent_set_shape_thresholds(m.a, &t), GLECMA_OK);
         Built b{m.object(), m.name()};
         m.data(b.object, m.name("y"), 2);
         m.data(b.object, b.key, 1);
         EXPECT_TRUE(glecma_object_is_dictionary(get(m.a, b.object)));
         return b;
       }},
      {"a packed element", true, true, true, BUILD {
         Built b{m.object(), index_key(m.a, 0)};
         m.data(b.object, b.key, 1);
         return b;
       }},
      {"a sparse element", true, true, true, BUILD {
         Built b{m.object(), index_key(m.a, 100000)};
         m.data(b.object, b.key, 1);
         return b;
       }},
      {"a hole found on the prototype", true, false, true, BUILD {
         GLECMA_Handle p = m.object();
         Built b{m.object(p), index_key(m.a, 1)};
         m.data(p, b.key, 7);
         m.data(b.object, index_key(m.a, 0), 1);
         return b;
       }},
      {"a symbol key", true, true, true, BUILD {
         Built b{m.object(), symbol_key(m.a, "s")};
         m.data(b.object, b.key, 1);
         return b;
       }},
      {"inherited from four up", true, false, true, BUILD {
         GLECMA_Handle top = m.object(), p = top;
         Built b;
         b.key = m.name();
         m.data(top, b.key, 4);
         for (int i = 0; i < 4; i++) {
           p = m.object(p);
         }
         b.object = p;
         return b;
       }},
      {"absent", true, false, true, BUILD { return Built{m.object(), m.name()}; }},
      {"absent up a chain", true, false, true, BUILD { return Built{m.object(m.object()), m.name()}; }},
      {"an accessor", false, false, true, BUILD {
         Built b{m.object(), m.name()};
         m.accessor(b.object, b.key, m.native(), m.native());
         return b;
       }},
      {"an accessor with neither function", false, false, true, BUILD {
         Built b{m.object(), m.name()};
         m.accessor(b.object, b.key, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE);
         return b;
       }},
      {"an inherited accessor", false, false, true, BUILD {
         GLECMA_Handle p = m.object();
         Built b{m.object(p), m.name()};
         m.accessor(p, b.key, m.native(), m.native());
         return b;
       }},
      {"not writable", true, false, true, BUILD {
         Built b{m.object(), m.name()};
         m.data(b.object, b.key, 1, false);
         return b;
       }},
      {"an element not writable", true, false, true, BUILD {
         Built b{m.object(), index_key(m.a, 0)};
         m.data(b.object, b.key, 1, false);
         return b;
       }},
      {"writable on an object not extensible", true, true, true, BUILD {
         Built b{m.object(), m.name()};
         m.data(b.object, b.key, 1);
         EXPECT_EQ(glecma_object_prevent_extensions(m.a, b.object, nullptr), GLECMA_OK);
         return b;
       }},
      {"a lazy slot", false, false, true, BUILD {
         Built b{m.object(), m.name()};
         m.lazy(b.object, b.key);
         return b;
       }},
      {"an inherited lazy slot", false, false, true, BUILD {
         GLECMA_Handle p = m.object();
         Built b{m.object(p), m.name()};
         m.lazy(p, b.key);
         return b;
       }},
      {"a read watch on the key", false, false, false, BUILD {
         Built b{m.object(), m.name()};
         m.data(b.object, b.key, 1);
         m.watch(b.object, b.key, GLECMA_WATCH_READ);
         return b;
       }},
      {"a write watch on the key", false, false, false, BUILD {
         Built b{m.object(), m.name()};
         m.data(b.object, b.key, 1);
         m.watch(b.object, b.key, GLECMA_WATCH_WRITE);
         return b;
       }},
      {"a read watch on another key", false, false, false, BUILD {
         Built b{m.object(), m.name()};
         m.data(b.object, b.key, 1);
         m.data(b.object, m.name("y"), 2);
         m.watch(b.object, m.name("y"), GLECMA_WATCH_READ);
         return b;
       }},
      {"a write watch on another key", false, false, false, BUILD {
         Built b{m.object(), m.name()};
         m.data(b.object, b.key, 1);
         m.data(b.object, m.name("y"), 2);
         m.watch(b.object, m.name("y"), GLECMA_WATCH_WRITE);
         return b;
       }},
      {"a watched prototype", false, false, false, BUILD {
         GLECMA_Handle p = m.object();
         Built b{m.object(p), m.name()};
         m.data(p, b.key, 1);
         m.watch(p, b.key, GLECMA_WATCH_READ);
         return b;
       }},
      {"a read-watched element", false, false, false, BUILD {
         Built b{m.object(), index_key(m.a, 0)};
         m.data(b.object, b.key, 1);
         m.watch(b.object, b.key, GLECMA_WATCH_READ);
         return b;
       }},
      {"a write-watched element", false, false, false, BUILD {
         Built b{m.object(), index_key(m.a, 0)};
         m.data(b.object, b.key, 1);
         m.watch(b.object, b.key, GLECMA_WATCH_WRITE);
         return b;
       }},
      // An element's watch is its own entry's: the shape carries none.
      {"beside a watched element", true, true, true, BUILD {
         Built b{m.object(), index_key(m.a, 1)};
         m.data(b.object, index_key(m.a, 0), 1);
         m.data(b.object, b.key, 2);
         m.watch(b.object, index_key(m.a, 0), GLECMA_WATCH_READ);
         return b;
       }},
      {"an own [[GetOwnProperty]]", false, false, false, BUILD {
         Built b{m.typed(T_GOP), m.name()};
         m.data(b.object, b.key, 1);
         return b;
       }},
      {"a parent's own [[GetOwnProperty]]", false, false, false, BUILD {
         GLECMA_Handle p = m.typed(T_GOP);
         Built b{m.object(p), m.name()};
         m.data(p, b.key, 1);
         return b;
       }},
      {"an own [[DefineOwnProperty]]", true, false, true, BUILD {
         Built b{m.typed(T_DEFINE), m.name()};
         m.data(b.object, b.key, 1);
         return b;
       }},
      {"a parent's own [[Get]]", false, false, true, BUILD {
         GLECMA_Handle p = m.typed(T_GET);
         Built b{m.object(p), m.name()};
         m.data(p, b.key, 1);
         return b;
       }},
      {"a parent's own [[HasProperty]]", true, false, false, BUILD {
         GLECMA_Handle p = m.typed(T_HAS);
         Built b{m.object(p), m.name()};
         m.data(p, b.key, 1);
         return b;
       }},
      {"an own [[GetPrototypeOf]] on a miss", false, false, false, BUILD {
         GLECMA_Handle p = m.object();
         Built b{m.typed(T_GPO, p), m.name()};
         m.data(p, b.key, 1);
         return b;
       }},
      {"an own [[GetPrototypeOf]] on a hit", true, true, true, BUILD {
         Built b{m.typed(T_GPO), m.name()};
         m.data(b.object, b.key, 1);
         return b;
       }},
      {"a type with the Ordinary methods", true, true, true, BUILD {
         Built b{m.typed(T_NONE), m.name()};
         m.data(b.object, b.key, 1);
         return b;
       }},
      // An object's own [[Get]], [[Set]] and [[HasProperty]] are not the
      // Ordinary method's business, which the storage walk stands for; the
      // dispatchers ask them.
      {"an own [[Get]]", true, true, true, BUILD {
         Built b{m.typed(T_GET), m.name()};
         m.data(b.object, b.key, 1);
         return b;
       }},
      {"an own [[Set]]", true, true, true, BUILD {
         Built b{m.typed(T_SET), m.name()};
         m.data(b.object, b.key, 1);
         return b;
       }},
      {"an own [[HasProperty]]", true, true, true, BUILD {
         Built b{m.typed(T_HAS), m.name()};
         m.data(b.object, b.key, 1);
         return b;
       }},
      {"another receiver", true, false, true, BUILD {
         Built b{m.object(), m.name()};
         m.data(b.object, b.key, 1);
         b.receiver = m.object();
         return b;
       }},
      {"a receiver that is no object", true, false, true, BUILD {
         Built b{m.object(), m.name()};
         m.data(b.object, b.key, 1);
         b.receiver = num(m.a, 3);
         return b;
       }},
      {"a global object's binding property", true, true, true, BUILD {
         Built b{m.object(), m.name()};
         EXPECT_EQ(glecma_env_new_global(m.a, b.object, b.object, &b.env, nullptr), GLECMA_OK);
         m.data(b.object, b.key, 1);
         EXPECT_EQ(glecma_global_binding_cell(m.a, b.env, b.key, &b.cell, nullptr), GLECMA_OK);
         EXPECT_NE(b.cell, GLECMA_NO_HANDLE);
         return b;
       }},
  };
}

/* ---- What an operation did ------------------------------------------------------------- */

struct Events {
  std::ostringstream log;
  static void hook(void * user, GLECMA_Agent *, const GLECMA_WatchAccess * a) {
    static_cast<Events *>(user)->log << " watch(" << a->access << "," << a->before << "," << a->after << ")";
  }
  void install(GLECMA_Agent * agent) {
    GLECMA_InternalHooks h{};
    h.size = sizeof(h);
    h.watch = &Events::hook;
    h.watch_user = this;
    ASSERT_EQ(glecma_agent_set_internal_hooks(agent, &h), GLECMA_OK);
  }
};

void word_of(std::ostringstream & s, GLECMA_Agent * a, GLECMA_Value v) {
  if (glecma_value_is_ordinary_object(a, v)) {
    s << (glecma_is_callable(a, v) ? "function" : "object");
  } else {
    s << v;
  }
}

// The property as storage holds it, on the object and on the receiver, and
// the global cell's state.
void state_of(std::ostringstream & s, GLECMA_Agent * a, const Built & b) {
  for (GLECMA_Handle h : {b.object, b.receiver}) {
    if (!glecma_value_is_ordinary_object(a, get(a, h))) {
      continue;
    }
    GLECMA_Value v = GLECMA_UNDEFINED;
    GLECMA_OwnPeek p = glecma_object_peek(a, get(a, h), get(a, b.key), &v);
    s << " [" << p.found << "," << p.kind << "," << p.attributes << "," << p.watch << ",";
    if (p.found && p.kind == GLECMA_PROP_DATA) {
      word_of(s, a, v);
    }
    s << "]";
  }
  if (b.cell != GLECMA_NO_HANDLE) {
    s << " cell=" << glecma_cell_value_valid(a, get(a, b.cell));
  }
}

enum Op { HAS, GET_C, GET_DISPATCH, SET_C, SET_DISPATCH, OPS };

std::string observe(const Case & c, Op op, bool slow) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  Events events;
  events.install(a);
  glecma_agent_set_slow_paths_only(a, slow);
  Make m{a};
  Built b = c.build(m);
  if (b.receiver == GLECMA_NO_HANDLE) {
    b.receiver = b.object;
  }
  std::fill(std::begin(asked), std::end(asked), 0);
  events.log.str("");
  uint64_t stores = glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_SET);
  std::ostringstream s;
  GLECMA_Handle v = num(a, 9);
  switch (op) {
    case HAS: {
      bool has = false;
      EXPECT_EQ(glecma_object_has_property(a, b.object, b.key, &has, nullptr), GLECMA_OK);
      s << "has=" << has;
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      EXPECT_EQ(glecma_obj_has_property(a, b.object, b.key, &o, nullptr), GLECMA_OK);
      s << " dispatched=" << o.completion << "," << o.boolean;
      break;
    }
    case GET_C: {
      GLECMA_GetResult r{};
      EXPECT_EQ(glecma_object_get(a, b.object, b.key, b.receiver, &r, nullptr), GLECMA_OK);
      s << "getter=" << r.getter << " value=";
      word_of(s, a, get(a, r.handle));
      break;
    }
    case GET_DISPATCH: {
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      EXPECT_EQ(glecma_obj_get(a, b.object, b.key, b.receiver, &o, nullptr), GLECMA_OK);
      s << "completion=" << o.completion << "," << o.routine << " value=";
      word_of(s, a, get(a, o.value));
      break;
    }
    case SET_C: {
      GLECMA_SetResult r{};
      EXPECT_EQ(glecma_object_set(a, b.object, b.key, v, b.receiver, &r, nullptr), GLECMA_OK);
      s << "setter=" << r.setter << " ok=" << r.ok << " handle=" << (r.handle != GLECMA_NO_HANDLE);
      break;
    }
    case SET_DISPATCH: {
      GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
      EXPECT_EQ(glecma_obj_set(a, b.object, b.key, v, b.receiver, &o, nullptr), GLECMA_OK);
      s << "completion=" << o.completion << "," << o.routine << " ok=" << o.boolean;
      break;
    }
    default:
      break;
  }
  for (int i = 0; i < 6; i++) {
    s << " asked" << i << "=" << asked[i];
  }
  s << events.log.str();
  s << " stores=" << glecma_cell_store_count(GLECMA_CELL_STORE_GLOBAL_BINDING_PROPERTY_SET) - stores;
  state_of(s, a, b);
  return s.str();
}

}  // namespace

TEST(FastPaths, EveryCaseIsTakenOrDeclinedAsItSays) {
  for (const Case & c : cases()) {
    SCOPED_TRACE(c.name);
    for (int op = 0; op < 3; op++) {
      World w;
      Scope scope(w.agent);
      GLECMA_Agent * a = w.agent;
      Events events;
      events.install(a);
      Make m{a};
      Built b = c.build(m);
      if (b.receiver == GLECMA_NO_HANDLE) {
        b.receiver = b.object;
      }
      GLECMA_Value o = get(a, b.object), k = get(a, b.key), r = get(a, b.receiver);
      std::fill(std::begin(asked), std::end(asked), 0);
      events.log.str("");
      GLECMA_Value v = GLECMA_UNDEFINED;
      bool has = false;
      std::ostringstream before, after;
      state_of(before, a, b);
      if (op == 0) {
        EXPECT_EQ(glecma_object_fast_get(a, o, k, &v), c.get) << "[[Get]]";
      } else if (op == 1) {
        EXPECT_EQ(glecma_object_fast_has(a, o, k, &has), c.has) << "[[HasProperty]]";
      } else {
        bool took = glecma_object_fast_set(a, o, k, glecma_number_from_int32(9), r);
        EXPECT_EQ(took, c.set) << "[[Set]]";
        if (!took) {
          state_of(after, a, b);
          EXPECT_EQ(after.str(), before.str()) << "a declined store changed something";
        }
      }
      EXPECT_EQ(events.log.str(), "") << "a fast path reached the watch hook";
      for (int i = 0; i < 6; i++) {
        EXPECT_EQ(asked[i], 0) << "a fast path asked an overridden method " << i;
      }
      glecma_agent_set_slow_paths_only(a, true);
      EXPECT_FALSE(glecma_object_fast_get(a, o, k, &v));
      EXPECT_FALSE(glecma_object_fast_has(a, o, k, &has));
      EXPECT_FALSE(glecma_object_fast_set(a, o, k, glecma_number_from_int32(9), r));
    }
  }
}

TEST(FastPaths, TheFastAndSlowPathsAgree) {
  for (const Case & c : cases()) {
    SCOPED_TRACE(c.name);
    for (int op = 0; op < OPS; op++) {
      SCOPED_TRACE(op);
      EXPECT_EQ(observe(c, static_cast<Op>(op), false), observe(c, static_cast<Op>(op), true));
    }
  }
}

// A thread that does not own the agent is refused whether or not the
// operation could have been answered without a handle.
TEST(FastPaths, AnotherThreadIsRefused) {
  World w;
  Scope scope(w.agent);
  GLECMA_Agent * a = w.agent;
  GLECMA_Handle o = new_object(a), k = name_key(a, "x"), v = num(a, 2);
  ASSERT_TRUE(put(a, o, k, 1));
  GLECMA_Result got = GLECMA_OK, set = GLECMA_OK, has = GLECMA_OK;
  std::thread other([&] {
    GLECMA_GetResult g{};
    GLECMA_SetResult s{};
    bool h = false;
    got = glecma_object_get(a, o, k, o, &g, nullptr);
    set = glecma_object_set(a, o, k, v, o, &s, nullptr);
    has = glecma_object_has_property(a, o, k, &h, nullptr);
  });
  other.join();
  EXPECT_EQ(got, GLECMA_ERR_INVALID);
  EXPECT_EQ(set, GLECMA_ERR_INVALID);
  EXPECT_EQ(has, GLECMA_ERR_INVALID);
}

// The unary operators over a value that needs no conversion are answered on the
// registers. Every operand at an edge of int32 and of the doubles gives the same
// text, the same fuel and the same number of instructions with the fast paths on
// and off (the script calls no built-in, whose two paths run different code), and the values that need a double are the ones ECMA-262 names.
TEST(FastPaths, UnaryOperatorsAgreeAtTheEdges) {
  const char * source =
      "function show(x) { return x === 0 && 1 / x < 0 ? '-0' : '' + x; }\n"
      "function f(v) { var a = v; a++; var b = v; b--;\n"
      "  return show(-v) + ' ' + show(~v) + ' ' + show(+v) + ' ' + show(a) + ' ' + show(b) + ' ' + !v + ' ' + !!v; }\n"
      "var all = [0, -0, 1, -1, 2147483646, 2147483647, -2147483647, -2147483647 - 1, 2147483648, -2147483649,\n"
      "  4294967295, 0.5, -0.5, NaN, Infinity, -Infinity, true, false, undefined, null, '', ' 12 ', 'x', {}];\n"
      "var out = ''; for (var i = 0; i < all.length; i++) out += f(all[i]) + '\\n';\n"
      "var big = 10n; big++; out += '' + big + ' ' + -big + ' ' + ~big + ' ' + !big + '\\n';\n"
      "out;\n";
  std::string text[2];
  uint64_t fuel[2], instructions[2];
  for (int slow = 0; slow < 2; slow++) {
    Machine m;
    glecma_agent_set_slow_paths_only(m.w.agent, slow != 0);
    text[slow] = Eval(m, source);
    fuel[slow] = glecma_interp_stats(m.w.agent).fuel_charged;
    instructions[slow] = glecma_interp_stats(m.w.agent).instructions;
  }
  EXPECT_EQ(text[0], text[1]);
  EXPECT_EQ(fuel[0], fuel[1]);
  EXPECT_EQ(instructions[0], instructions[1]);
  std::vector<std::string> lines;
  std::istringstream in(text[0]);
  for (std::string line; std::getline(in, line);) {
    lines.push_back(line);
  }
  ASSERT_EQ(lines.size(), 25u) << text[0];
  EXPECT_EQ(lines[0], "-0 -1 0 1 -1 true false");                                    // 0
  EXPECT_EQ(lines[1], "0 -1 -0 1 -1 true false");                                    // -0
  EXPECT_EQ(lines[5], "-2147483647 -2147483648 2147483647 2147483648 2147483646 false true");   // INT32_MAX
  EXPECT_EQ(lines[7], "2147483648 2147483647 -2147483648 -2147483647 -2147483649 false true");  // INT32_MIN
  EXPECT_EQ(lines[24], "11 -11 -12 false");
}

// Inside its own run a thread is taken for the owner without asking the context.
// That holds for that thread alone: another one, while the run goes on, is
// refused by every operation whose check the run shortens.
namespace {

struct Probe {
  GLECMA_Handle object, key, value;
  std::vector<GLECMA_Result> results;
  bool owner_accepted = false;
};
Probe * probe;

GLECMA_Result probing_native(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  std::thread other([&] {
    GLECMA_Handle made = GLECMA_NO_HANDLE;
    GLECMA_GetResult g{};
    GLECMA_SetResult s{};
    bool h = false;
    probe->results = {
        glecma_scope_open(a, nullptr),
        glecma_handle_new(a, GLECMA_UNDEFINED, &made, nullptr),
        glecma_handle_set(a, probe->value, GLECMA_UNDEFINED),
        glecma_object_get(a, probe->object, probe->key, probe->object, &g, nullptr),
        glecma_object_set(a, probe->object, probe->key, probe->value, probe->object, &s, nullptr),
        glecma_object_has_property(a, probe->object, probe->key, &h, nullptr),
    };
  });
  other.join();
  GLECMA_Handle made = GLECMA_NO_HANDLE;
  probe->owner_accepted = glecma_handle_new(a, GLECMA_UNDEFINED, &made, nullptr) == GLECMA_OK;
  return glecma_done_value(a, out, GLECMA_UNDEFINED, f);
}

}  // namespace

TEST(FastPaths, AnotherThreadIsRefusedWhileTheOwnerRuns) {
  Machine m;
  GLECMA_Agent * a = m.w.agent;
  Probe p;
  probe = &p;
  GLECMA_Handle global = GLECMA_NO_HANDLE, prototype = GLECMA_NO_HANDLE, native = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_global_object(a, m.realm, &global, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_intrinsic(a, m.realm, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &prototype, nullptr, nullptr),
      GLECMA_OK);
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "probe", probing_native};
  ASSERT_EQ(glecma_native_function_new(a, &entry, prototype, &native, nullptr), GLECMA_OK);
  p.object = new_object(a);
  p.key = name_key(a, "x");
  p.value = num(a, 2);
  ASSERT_TRUE(put(a, p.object, p.key, 1));
  ASSERT_TRUE(define(a, global, name_key(a, "probe"), data_desc(native)));
  (void)Eval(m, "probe();");
  EXPECT_TRUE(p.owner_accepted);
  ASSERT_EQ(p.results.size(), 6u);
  for (size_t i = 0; i < p.results.size(); i++) {
    EXPECT_EQ(p.results[i], GLECMA_ERR_INVALID) << i;
  }
}

// The header is read in place only while no instrument of the heap is on: under
// one, a pointer that is not the start of a live object is searched for and
// refused, as a stale reference has to be.
namespace {

const void * probed_cell;
const GRHEAP_Type * probed_type;
const GRHEAP_Type * probed_inside;

GLECMA_Result type_native(GLECMA_Agent * a, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  GLECMA_Handle o = new_object(a);
  probed_cell = glecma_value_cell(get(a, o));
  probed_type = glecma_type_of(a, probed_cell);
  probed_inside = glecma_type_of(a, static_cast<const char *>(probed_cell) + 16);
  return glecma_done_value(a, out, GLECMA_UNDEFINED, f);
}

}  // namespace

TEST(FastPaths, AnInstrumentedHeapSearchesForTheType) {
  WorldConfig config = steady();
  config.verify = 1;
  Machine m(config);
  GLECMA_Agent * a = m.w.agent;
  GLECMA_Handle global = GLECMA_NO_HANDLE, prototype = GLECMA_NO_HANDLE, native = GLECMA_NO_HANDLE;
  ASSERT_EQ(glecma_realm_global_object(a, m.realm, &global, nullptr), GLECMA_OK);
  ASSERT_EQ(glecma_realm_intrinsic(a, m.realm, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &prototype, nullptr, nullptr),
      GLECMA_OK);
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 0, "types", type_native};
  ASSERT_EQ(glecma_native_function_new(a, &entry, prototype, &native, nullptr), GLECMA_OK);
  ASSERT_TRUE(define(a, global, name_key(a, "types"), data_desc(native)));
  (void)Eval(m, "types();");
  EXPECT_NE(probed_type, nullptr);
  EXPECT_EQ(probed_inside, nullptr);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
