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

// The object model's reference model and the engine's side of a generated
// sequence, shared by the differential (tests/unit/test_objdiff.cpp), the
// refusal sweeps (test_sweeps.cpp) and the heap-image round trip
// (test_image.cpp). The model is an ordered list of properties per object
// written straight from the clauses of 10.1; a Run draws operations from a
// seeded generator and applies each to both, and compares the whole state.

#ifndef GHOTI_IO_GLECMA_TESTS_OBJDIFF_H
#define GHOTI_IO_GLECMA_TESTS_OBJDIFF_H

#include "agent_fixture.h"
#include "object_helpers.h"

#include "object/elements.h"

#include <algorithm>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace glecma_objdiff {

using namespace glecma_test;

/* ---- The model -------------------------------------------------------------------------- */

// A value: a Number, undefined, a Boolean, an object of the pool, or a
// string (only a lazy value makes one).
struct MV {
  enum Kind { NUM, UNDEF, TRUE_, FALSE_, OBJ, STR } kind = UNDEF;
  int32_t n = 0;
  int obj = -1;
  std::string s;
  bool operator==(const MV & o) const {
    return kind == o.kind && n == o.n && obj == o.obj && s == o.s;
  }
};

MV num_v(int32_t n) {
  MV v;
  v.kind = MV::NUM;
  v.n = n;
  return v;
}
MV obj_v(int i) {
  MV v;
  v.kind = MV::OBJ;
  v.obj = i;
  return v;
}
MV undef_v() {
  return MV{};
}

struct MProp {
  int key;
  bool accessor = false;
  bool lazy = false;
  bool w = false, e = false, c = false;
  MV value, get, set;
  int32_t arg = 0;
  uint32_t watch = 0;
};

struct MObj {
  int proto = -1;
  bool ext = true;
  std::vector<MProp> props; // in creation order
  MProp * find(int key) {
    for (MProp & p : props) {
      if (p.key == key) {
        return &p;
      }
    }
    return nullptr;
  }
};

// A descriptor as the model reads it.
struct MDesc {
  bool hv = false, hw = false, he = false, hc = false, hg = false, hs = false;
  MV value, get, set;
  bool w = false, e = false, c = false;
  bool accessor() const { return hg || hs; }
  bool data() const { return hv || hw; }
};

// The keys: six names, seven array indices (the last at the edge of the
// range), the integer indices 2^32 - 1 and 2^53 - 1 (named properties), a
// symbol.
const int KEYS = 16;
const int FIRST_INDEX = 6, INDICES = 7;
const uint64_t key_indices[INDICES] = {0, 1, 2, 3, 7, 100, UINT64_C(4294967294)};

bool is_element(int key) {
  return key >= FIRST_INDEX && key < FIRST_INDEX + INDICES;
}

struct Model {
  std::vector<MObj> objs;

  // The truncate primitive: every element at `length` or above goes, from
  // the highest down, stopping at the first not configurable; the length it
  // stopped at.
  uint64_t truncate(int o, uint64_t length) {
    uint64_t stop = length;
    for (const MProp & p : objs[o].props) {
      if (is_element(p.key) && key_indices[p.key - FIRST_INDEX] >= length && !p.c) {
        stop = std::max(stop, key_indices[p.key - FIRST_INDEX] + 1u);
      }
    }
    auto & ps = objs[o].props;
    ps.erase(std::remove_if(ps.begin(), ps.end(),
                 [&](const MProp & p) { return is_element(p.key) && key_indices[p.key - FIRST_INDEX] >= stop; }),
        ps.end());
    return stop;
  }

  void materialize(int o, int key) {
    MProp * p = objs[o].find(key);
    if (p != nullptr && p->lazy) {
      p->lazy = false;
      p->value.kind = MV::STR;
      p->value.s = std::to_string(p->arg);
    }
  }

  // ValidateAndApplyPropertyDescriptor, clause 10.1.6.3.
  bool define(int o, int key, const MDesc & d) {
    materialize(o, key);
    MObj & obj = objs[o];
    MProp * cur = obj.find(key);
    if (cur == nullptr) {
      if (!obj.ext) {
        return false;
      }
      MProp p;
      p.key = key;
      if (d.accessor()) {
        p.accessor = true;
        p.get = d.hg ? d.get : undef_v();
        p.set = d.hs ? d.set : undef_v();
      } else {
        p.value = d.hv ? d.value : undef_v();
        p.w = d.hw && d.w;
      }
      p.e = d.he && d.e;
      p.c = d.hc && d.c;
      obj.props.push_back(p);
      return true;
    }
    if (!d.hv && !d.hw && !d.he && !d.hc && !d.hg && !d.hs) {
      return true;
    }
    if (!cur->c) {
      if (d.hc && d.c) {
        return false;
      }
      if (d.he && d.e != cur->e) {
        return false;
      }
      bool generic = !d.accessor() && !d.data();
      if (!generic && d.accessor() != cur->accessor) {
        return false;
      }
      if (cur->accessor) {
        if (d.hg && !(d.get == cur->get)) {
          return false;
        }
        if (d.hs && !(d.set == cur->set)) {
          return false;
        }
      } else if (!cur->w) {
        if (d.hw && d.w) {
          return false;
        }
        if (d.hv && !(d.value == cur->value)) {
          return false;
        }
      }
    }
    if (cur->accessor && d.data()) {
      cur->accessor = false;
      cur->get = cur->set = undef_v();
      cur->value = d.hv ? d.value : undef_v();
      cur->w = d.hw && d.w;
    } else if (!cur->accessor && d.accessor()) {
      cur->accessor = true;
      cur->value = undef_v();
      cur->w = false;
      cur->get = d.hg ? d.get : undef_v();
      cur->set = d.hs ? d.set : undef_v();
    } else if (cur->accessor) {
      if (d.hg) {
        cur->get = d.get;
      }
      if (d.hs) {
        cur->set = d.set;
      }
    } else {
      if (d.hv) {
        cur->value = d.value;
      }
      if (d.hw) {
        cur->w = d.w;
      }
    }
    if (d.he) {
      cur->e = d.e;
    }
    if (d.hc) {
      cur->c = d.c;
    }
    return true;
  }

  bool del(int o, int key) {
    auto & ps = objs[o].props;
    for (size_t i = 0; i < ps.size(); i++) {
      if (ps[i].key == key) {
        if (!ps[i].c) {
          return false;
        }
        ps.erase(ps.begin() + static_cast<long>(i));
        return true;
      }
    }
    return true;
  }

  // OrdinaryGet: the value, or the getter (getter true).
  MV get(int o, int key, bool * getter) {
    *getter = false;
    for (int x = o; x >= 0; x = objs[x].proto) {
      materialize(x, key);
      MProp * p = objs[x].find(key);
      if (p != nullptr) {
        if (p->accessor) {
          *getter = !(p->get == undef_v());
          return p->get;
        }
        return p->value;
      }
    }
    return undef_v();
  }

  bool has(int o, int key) {
    for (int x = o; x >= 0; x = objs[x].proto) {
      if (objs[x].find(key) != nullptr) {
        return true;
      }
    }
    return false;
  }

  // OrdinarySet with OrdinarySetWithOwnDescriptor; `receiver` -1 for a
  // receiver that is not an object.
  bool set(int o, int key, const MV & v, int receiver, bool * setter) {
    *setter = false;
    MProp own;
    bool found = false;
    for (int x = o; x >= 0; x = objs[x].proto) {
      materialize(x, key);
      MProp * p = objs[x].find(key);
      if (p != nullptr) {
        own = *p;
        found = true;
        break;
      }
    }
    if (!found) {
      own.w = true;
    }
    if (found && own.accessor) {
      *setter = !(own.set == undef_v());
      return *setter;
    }
    if (!own.w || receiver < 0) {
      return false;
    }
    materialize(receiver, key);
    MProp * existing = objs[receiver].find(key);
    if (existing != nullptr) {
      if (existing->accessor || !existing->w) {
        return false;
      }
      existing->value = v;
      return true;
    }
    MDesc d;
    d.hv = d.hw = d.he = d.hc = true;
    d.value = v;
    d.w = d.e = d.c = true;
    return define(receiver, key, d);
  }

  bool set_proto(int o, int p) {
    if (objs[o].proto == p) {
      return true;
    }
    if (!objs[o].ext) {
      return false;
    }
    for (int x = p; x >= 0; x = objs[x].proto) {
      if (x == o) {
        return false;
      }
    }
    objs[o].proto = p;
    return true;
  }

  void integrity(int o, bool frozen) {
    objs[o].ext = false;
    for (MProp & p : objs[o].props) {
      p.c = false;
      if (frozen && !p.accessor) {
        p.w = false;
      }
    }
  }

  bool test_integrity(int o, bool frozen) {
    if (objs[o].ext) {
      return false;
    }
    for (MProp & p : objs[o].props) {
      if (p.c || (frozen && !p.accessor && p.w)) {
        return false;
      }
    }
    return true;
  }
};

/* ---- The engine side ---------------------------------------------------------------------- */

struct Engine {
  World & w;
  GLECMA_Agent * agent;
  GLECMA_Handle keys;  // a slot array: the key words, by model key
  GLECMA_Handle pool;  // a slot array: the objects, by model index
  std::vector<int> kind_of_key; // 0 array index, 1 string, 2 symbol
  explicit Engine(World & world) : w(world), agent(world.agent) {}

  GLECMA_Value key_word(int k) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    EXPECT_EQ(glecma_slots_get(agent, keys, static_cast<uint32_t>(k), &v), GLECMA_OK);
    return v;
  }
  GLECMA_Handle key(int k) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    EXPECT_EQ(glecma_slots_get(agent, keys, static_cast<uint32_t>(k), &v), GLECMA_OK);
    return hold(agent, v);
  }
  GLECMA_Value obj_word(int i) {
    GLECMA_Value v = GLECMA_UNDEFINED;
    EXPECT_EQ(glecma_slots_get(agent, pool, static_cast<uint32_t>(i), &v), GLECMA_OK);
    return v;
  }
  GLECMA_Handle obj(int i) { return hold(agent, obj_word(i)); }
  GLECMA_Handle value(const MV & v) {
    switch (v.kind) {
      case MV::NUM: return num(agent, v.n);
      case MV::TRUE_: return hold(agent, GLECMA_TRUE);
      case MV::FALSE_: return hold(agent, GLECMA_FALSE);
      case MV::OBJ: return obj(v.obj);
      default: return hold(agent, GLECMA_UNDEFINED);
    }
  }
  // Whether an engine word is the model's value.
  bool same(GLECMA_Value e, const MV & v) {
    switch (v.kind) {
      case MV::NUM: return e == glecma_number_from_int32(v.n);
      case MV::UNDEF: return e == GLECMA_UNDEFINED;
      case MV::TRUE_: return e == GLECMA_TRUE;
      case MV::FALSE_: return e == GLECMA_FALSE;
      case MV::OBJ: return e == obj_word(v.obj);
      case MV::STR: return glecma_value_is_string(e) && string_of(e) == v.s;
    }
    return false;
  }
};


/* ---- Refusals the sweeps inject ------------------------------------------------------------ */

// What a sweep makes the engine refuse, around exactly one engine call (the
// handles and values a step makes for the call are made outside it).
struct Injector {
  enum Kind { NONE, ALLOCATOR, PAGES, OBJECT_OOM, OBJECT_BUDGET, HEADROOM };
  World * w = nullptr;
  Kind kind = NONE;
  size_t n = 0;           // the allocation to refuse, 1-based; the headroom in bytes for HEADROOM
  uint64_t limit_before = 0;
  void arm() {
    switch (kind) {
      case ALLOCATOR:
        w->allocator.fail_at(w->allocator.calls() + n - 1u);
        break;
      case PAGES:
        w->pages.fail_at = w->pages.calls + n - 1u;
        break;
      case OBJECT_OOM:
        glecma_agent_set_alloc_fault(w->agent, GLECMA_FAULT_OOM, n);
        break;
      case OBJECT_BUDGET:
        glecma_agent_set_alloc_fault(w->agent, GLECMA_FAULT_BUDGET, n);
        break;
      case HEADROOM:
        limit_before = grcore_context_memory_limit(w->ctx);
        grcore_context_set_memory_bytes(w->ctx, grcore_context_memory_in_use(w->ctx) + n);
        break;
      case NONE:
        break;
    }
  }
  void disarm() {
    w->allocator.fail_at(SIZE_MAX);
    w->pages.fail_at = SIZE_MAX;
    glecma_agent_set_alloc_fault(w->agent, GLECMA_FAULT_NONE, 0);
    if (kind == HEADROOM) {
      grcore_context_set_memory_bytes(w->ctx, limit_before);
    }
  }
};

// A copyable stream of text, for the trace a failure prints.
struct Trace {
  std::string s;
  template <class T>
  Trace & operator<<(const T & v) {
    std::ostringstream o;
    o << v;
    s += o.str();
    return *this;
  }
  const std::string & str() const { return s; }
};

/* ---- One sequence ------------------------------------------------------------------------ */

struct Run {
  std::mt19937 rng;
  Model m;
  Engine & e;
  Trace trace;
  int objects;

  uint32_t forms_seen = 0; // a bit per element form compare_all saw
  uint64_t materialized_seen = 0; // lazy slots found materialized under a refused step

  Injector * inject = nullptr;     // armed around each engine call when set
  GLECMA_Result refused = GLECMA_OK; // the last refusal an injected step met
  GLECMA_Failure last = GLECMA_FAILURE_INIT;

  Run(Engine & engine, uint32_t seed, int n) : rng(seed), e(engine), objects(n) {}

  // What a step changes of the run itself, so that a step refused by an
  // injected failure can be tried again from where it began.
  struct Saved {
    std::mt19937 rng;
    Model m;
    Trace trace;
  };
  Saved save() const { return Saved{rng, m, trace}; }
  void restore(const Saved & saved) {
    rng = saved.rng;
    m = saved.m;
    trace = saved.trace;
  }

  int pick(int n) { return static_cast<int>(rng() % static_cast<uint32_t>(n)); }
  bool coin() { return (rng() & 1u) != 0; }

  MV random_value() {
    switch (pick(5)) {
      case 0: return undef_v();
      case 1: { MV v; v.kind = coin() ? MV::TRUE_ : MV::FALSE_; return v; }
      case 2: return obj_v(pick(objects));
      default: return num_v(pick(1000) - 100);
    }
  }

  MDesc random_desc() {
    MDesc d;
    bool accessor = pick(4) == 0;
    if (accessor) {
      d.hg = coin();
      d.hs = coin() || !d.hg;
      d.get = coin() ? obj_v(pick(objects)) : undef_v();
      d.set = coin() ? obj_v(pick(objects)) : undef_v();
    } else if (pick(6) != 0) {
      d.hv = coin() || pick(3) != 0;
      d.hw = coin();
      d.value = random_value();
      d.w = pick(4) != 0;
    }
    d.he = coin();
    d.e = coin();
    d.hc = coin();
    d.c = pick(4) != 0;
    return d;
  }

  GLECMA_PropertyDescriptor engine_desc(const MDesc & d) {
    GLECMA_PropertyDescriptor out{};
    out.fields = (d.hv ? GLECMA_DESC_VALUE : 0u) | (d.hw ? GLECMA_DESC_WRITABLE : 0u) |
                 (d.hg ? GLECMA_DESC_GET : 0u) | (d.hs ? GLECMA_DESC_SET : 0u) |
                 (d.he ? GLECMA_DESC_ENUMERABLE : 0u) | (d.hc ? GLECMA_DESC_CONFIGURABLE : 0u);
    out.writable = d.w;
    out.enumerable = d.e;
    out.configurable = d.c;
    out.value = d.hv ? e.value(d.value) : GLECMA_NO_HANDLE;
    out.get = d.hg ? e.value(d.get) : GLECMA_NO_HANDLE;
    out.set = d.hs ? e.value(d.set) : GLECMA_NO_HANDLE;
    return out;
  }

  // One engine call. With an injector set, an allocation the call makes may
  // be refused; what it may answer then is out of memory, or a limit that
  // names `memory` (a cap is never reached by these sequences), and the step
  // ends with the model untouched, so that the caller can compare the whole
  // state with it. Without one, anything but OK is a failure.
  template <class F>
  bool answered(F call) {
    last = GLECMA_FAILURE_INIT;
    refused = GLECMA_OK;
    if (inject != nullptr) {
      inject->arm();
    }
    GLECMA_Result r = call(&last);
    if (inject != nullptr) {
      inject->disarm();
    }
    if (r == GLECMA_OK) {
      return true;
    }
    refused = r;
    if (inject == nullptr) {
      ADD_FAILURE() << "result " << r << " with no refusal injected; " << trace.str();
    } else if (r == GLECMA_ERR_LIMIT) {
      EXPECT_STREQ(last.limit, "memory") << trace.str();
    } else {
      EXPECT_EQ(r, GLECMA_ERR_OOM) << trace.str();
      EXPECT_EQ(last.limit, nullptr) << trace.str();
    }
    return false;
  }

  // One operation on both; the step ends early, with refused set, when the
  // engine refused it.
  void step() {
    refused = GLECMA_OK;
    Scope scope(e.agent);
    int o = pick(objects);
    int k = pick(KEYS);
    int op = pick(100);
    GLECMA_Agent * agent = e.agent;
    if (op < 22) {
      MDesc d = random_desc();
      trace << "define " << o << " k" << k << "; ";
      GLECMA_PropertyDescriptor ed = engine_desc(d);
      GLECMA_Handle ho = e.obj(o), hk = e.key(k);
      bool ok = false;
      if (!answered([&](GLECMA_Failure * f) { return glecma_object_define_own_property(agent, ho, hk, &ed, &ok, f); })) {
        return;
      }
      EXPECT_EQ(ok, m.define(o, k, d)) << trace.str();
    } else if (op < 27) {
      trace << "lazy " << o << " k" << k << "; ";
      int32_t arg = pick(100000);
      uint32_t attrs = static_cast<uint32_t>(pick(8));
      GLECMA_Handle ho = e.obj(o), hk = e.key(k);
      bool ok = false;
      if (!answered([&](GLECMA_Failure * f) {
            return glecma_object_define_lazy(agent, ho, hk, attrs, GLECMA_MATERIALIZER_TEST_DIGITS,
                glecma_number_from_int32(arg), &ok, f);
          })) {
        return;
      }
      bool want = m.objs[o].find(k) == nullptr && m.objs[o].ext;
      EXPECT_EQ(ok, want) << trace.str();
      if (want) {
        MProp p;
        p.key = k;
        p.lazy = true;
        p.arg = arg;
        p.w = attrs & GLECMA_ATTR_WRITABLE;
        p.e = attrs & GLECMA_ATTR_ENUMERABLE;
        p.c = attrs & GLECMA_ATTR_CONFIGURABLE;
        m.objs[o].props.push_back(p);
      }
    } else if (op < 37) {
      trace << "delete " << o << " k" << k << "; ";
      GLECMA_Handle ho = e.obj(o), hk = e.key(k);
      bool ok = false;
      if (!answered([&](GLECMA_Failure * f) { return glecma_object_delete(agent, ho, hk, &ok, f); })) {
        return;
      }
      EXPECT_EQ(ok, m.del(o, k)) << trace.str();
    } else if (op < 52) {
      int receiver = pick(4) == 0 ? pick(objects) : o;
      bool primitive = pick(20) == 0;
      MV v = random_value();
      trace << "set " << o << " k" << k << " r" << (primitive ? -1 : receiver) << "; ";
      GLECMA_SetResult r{};
      GLECMA_Handle rh = primitive ? num(agent, 1) : e.obj(receiver);
      GLECMA_Handle ho = e.obj(o), hk = e.key(k), hv = e.value(v);
      if (!answered([&](GLECMA_Failure * f) { return glecma_object_set(agent, ho, hk, hv, rh, &r, f); })) {
        return;
      }
      bool setter = false;
      bool ok = m.set(o, k, v, primitive ? -1 : receiver, &setter);
      EXPECT_EQ(r.setter, setter) << trace.str();
      if (!setter) {
        EXPECT_EQ(r.ok, ok) << trace.str();
      }
    } else if (op < 62) {
      trace << "get " << o << " k" << k << "; ";
      GLECMA_GetResult r{};
      GLECMA_Handle ho = e.obj(o), hk = e.key(k), hr = e.obj(o);
      if (!answered([&](GLECMA_Failure * f) { return glecma_object_get(agent, ho, hk, hr, &r, f); })) {
        return;
      }
      bool getter = false;
      MV v = m.get(o, k, &getter);
      EXPECT_EQ(r.getter, getter) << trace.str();
      EXPECT_TRUE(e.same(get(agent, r.handle), v)) << trace.str();
    } else if (op < 67) {
      trace << "has " << o << " k" << k << "; ";
      GLECMA_Handle ho = e.obj(o), hk = e.key(k);
      bool has = false;
      if (!answered([&](GLECMA_Failure * f) { return glecma_object_has_property(agent, ho, hk, &has, f); })) {
        return;
      }
      EXPECT_EQ(has, m.has(o, k)) << trace.str();
    } else if (op < 75) {
      trace << "own " << o << " k" << k << "; ";
      GLECMA_Handle ho = e.obj(o), hk = e.key(k);
      bool found = false;
      GLECMA_PropertyDescriptor d{};
      if (!answered([&](GLECMA_Failure * f) { return glecma_object_get_own_property(agent, ho, hk, &found, &d, f); })) {
        return;
      }
      m.materialize(o, k);
      MProp * p = m.objs[o].find(k);
      ASSERT_EQ(found, p != nullptr) << trace.str();
      if (p != nullptr) {
        EXPECT_EQ(d.enumerable, p->e) << trace.str();
        EXPECT_EQ(d.configurable, p->c) << trace.str();
        if (p->accessor) {
          EXPECT_EQ(d.fields & (GLECMA_DESC_GET | GLECMA_DESC_SET), GLECMA_DESC_GET | GLECMA_DESC_SET);
          EXPECT_TRUE(e.same(get(agent, d.get), p->get)) << trace.str();
          EXPECT_TRUE(e.same(get(agent, d.set), p->set)) << trace.str();
        } else {
          EXPECT_EQ(d.fields & (GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE), GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE);
          EXPECT_EQ(d.writable, p->w) << trace.str();
          EXPECT_TRUE(e.same(get(agent, d.value), p->value)) << trace.str();
        }
      }
    } else if (op < 81) {
      int p = pick(objects + 1) - 1;
      trace << "proto " << o << " " << p << "; ";
      bool ok = false;
      GLECMA_Handle ph = p < 0 ? hold(agent, GLECMA_NULL) : e.obj(p);
      GLECMA_Handle ho = e.obj(o);
      if (!answered([&](GLECMA_Failure * f) { return glecma_object_set_prototype(agent, ho, ph, &ok, f); })) {
        return;
      }
      EXPECT_EQ(ok, m.set_proto(o, p)) << trace.str();
    } else if (op < 83) {
      trace << "prevent " << o << "; ";
      GLECMA_Handle ho = e.obj(o);
      if (!answered([&](GLECMA_Failure * f) { return glecma_object_prevent_extensions(agent, ho, f); })) {
        return;
      }
      m.objs[o].ext = false;
    } else if (op < 85) {
      bool frozen = coin();
      trace << (frozen ? "freeze " : "seal ") << o << "; ";
      GLECMA_Handle ho = e.obj(o);
      if (!answered([&](GLECMA_Failure * f) {
            return glecma_object_set_integrity(agent, ho, frozen ? GLECMA_INTEGRITY_FROZEN : GLECMA_INTEGRITY_SEALED, f);
          })) {
        reconcile_integrity(o, frozen);
        return;
      }
      m.integrity(o, frozen);
    } else if (op < 89) {
      bool frozen = coin();
      trace << "test " << o << "; ";
      bool r = false;
      GLECMA_Handle ho = e.obj(o);
      if (!answered([&](GLECMA_Failure * f) {
            return glecma_object_test_integrity(agent, ho, frozen ? GLECMA_INTEGRITY_FROZEN : GLECMA_INTEGRITY_SEALED,
                &r, f);
          })) {
        return;
      }
      EXPECT_EQ(r, m.test_integrity(o, frozen)) << trace.str();
    } else if (op < 93) {
      uint32_t bits = static_cast<uint32_t>(pick(4));
      trace << "watch " << o << " k" << k << " " << bits << "; ";
      bool found = false;
      GLECMA_Handle ho = e.obj(o), hk = e.key(k);
      if (!answered([&](GLECMA_Failure * f) { return glecma_object_set_watch_bits(agent, ho, hk, bits, &found, f); })) {
        return;
      }
      MProp * p = m.objs[o].find(k);
      EXPECT_EQ(found, p != nullptr) << trace.str();
      if (p != nullptr) {
        p->watch = bits;
      }
    } else if (op < 95) {
      trace << "lookup " << o << " k" << k << "; ";
      GLECMA_PropertyLocation loc{};
      GLECMA_Handle ho = e.obj(o), hk = e.key(k);
      if (!answered([&](GLECMA_Failure * f) { return glecma_object_lookup(agent, ho, hk, &loc, f); })) {
        return;
      }
      int holder = -1;
      MProp * p = nullptr;
      for (int x = o; x >= 0 && p == nullptr; x = m.objs[x].proto) {
        p = m.objs[x].find(k);
        holder = x;
      }
      ASSERT_EQ(loc.found, p != nullptr) << trace.str();
      if (loc.issued) {
        EXPECT_FALSE(p->lazy) << "a record for a lazy slot; " << trace.str();
        EXPECT_FALSE(is_element(k)) << "a record for an element; " << trace.str();
        EXPECT_FALSE(glecma_object_is_dictionary(e.obj_word(holder))) << trace.str();
        for (const MProp & q : m.objs[holder].props) {
          if (!is_element(q.key)) {
            EXPECT_EQ(q.watch, 0u) << "a record for a watched shape; " << trace.str();
          }
        }
        EXPECT_EQ(get(agent, loc.holder), e.obj_word(holder));
        bool taken = false;
        GLECMA_Handle v;
        ASSERT_EQ(glecma_location_load(agent, &loc, &taken, &v, nullptr), GLECMA_OK);
        EXPECT_TRUE(taken);
        EXPECT_TRUE(e.same(get(agent, v), p->accessor ? p->get : p->value)) << trace.str();
      } else if (p != nullptr && !p->lazy && !is_element(k)) {
        // The shape's watch bits are the named properties'.
        bool watched = false;
        for (const MProp & q : m.objs[holder].props) {
          watched = watched || (q.watch != 0 && !is_element(q.key));
        }
        EXPECT_TRUE(watched || glecma_object_is_dictionary(e.obj_word(holder)))
            << "no record where one could be issued; " << trace.str();
      }
    } else if (op < 97) {
      trace << "keys " << o << "; ";
      compare_keys_answered(o);
    } else if (op < 99) {
      const uint64_t lengths[] = {0, 1, 2, 3, 5, 8, 101, UINT64_C(4294967294), UINT64_C(4294967295)};
      uint64_t length = lengths[pick(9)];
      trace << "truncate " << o << " " << length << "; ";
      uint64_t got = 0;
      glecma_elements_truncate(agent, e.obj(o), length, &got, nullptr);  // allocates nothing
      EXPECT_EQ(got, m.truncate(o, length)) << trace.str();
    } else {
      trace << "collect; ";
      collect(e.w);
    }
  }

  // SetIntegrityLevel (clause 7.3.15) is a sequence of steps, and a refusal in
  // the middle of it leaves the steps done, as an abrupt completion does in
  // the specification: the object is non-extensible, and each property is as
  // it was or as the level makes it, never between. The model takes the engine's
  // answer for each (and for a lazy slot that was materialized on the way), so
  // that the comparison that follows is exact; and a retry finishes the work.
  void reconcile_integrity(int o, bool frozen) {
    MObj & obj = m.objs[o];
    bool ext = true;
    ASSERT_EQ(glecma_object_is_extensible(e.agent, e.obj(o), &ext, nullptr), GLECMA_OK);
    if (ext) {
      return;  // refused before anything was done
    }
    obj.ext = false;
    for (MProp & p : obj.props) {
      GLECMA_Value v = GLECMA_UNDEFINED;
      GLECMA_OwnPeek pk = glecma_object_peek(e.agent, e.obj_word(o), e.key_word(p.key), &v);
      ASSERT_TRUE(pk.found) << trace.str();
      if (p.lazy && pk.kind == GLECMA_PROP_DATA) {
        m.materialize(o, p.key);
      }
      bool configurable = (pk.attributes & GLECMA_ATTR_CONFIGURABLE) != 0;
      bool writable = (pk.attributes & GLECMA_ATTR_WRITABLE) != 0;
      if (p.c && !configurable) {
        p.c = false;
      }
      if (frozen && !p.accessor && !p.lazy && p.w && !writable) {
        p.w = false;
      }
    }
  }

  // own_keys with its one allocation refusable, then compared with the model.
  void compare_keys_answered(int o) {
    GLECMA_Handle ho = e.obj(o);
    GLECMA_Handle keys = GLECMA_NO_HANDLE;
    if (!answered([&](GLECMA_Failure * f) { return glecma_object_own_keys(e.agent, ho, &keys, f); })) {
      return;
    }
    check_keys(o, keys);
  }

  void compare_keys(int o) {
    GLECMA_Handle keys;
    ASSERT_EQ(glecma_object_own_keys(e.agent, e.obj(o), &keys, nullptr), GLECMA_OK);
    check_keys(o, keys);
  }

  void check_keys(int o, GLECMA_Handle keys) {
    std::vector<int> want;
    std::vector<const MProp *> ps;
    for (const MProp & p : m.objs[o].props) {
      ps.push_back(&p);
    }
    // Array indices ascending: model keys 6..12 are indices in that order of value.
    for (int pass = 0; pass < 3; pass++) {
      std::vector<int> group;
      for (const MProp * p : ps) {
        if (e.kind_of_key[p->key] == pass) {
          group.push_back(p->key);
        }
      }
      if (pass == 0) {
        std::sort(group.begin(), group.end());
      }
      want.insert(want.end(), group.begin(), group.end());
    }
    uint32_t n = 0;
    ASSERT_EQ(glecma_slots_length(e.agent, keys, &n), GLECMA_OK);
    ASSERT_EQ(n, want.size()) << trace.str();
    for (uint32_t i = 0; i < n; i++) {
      GLECMA_Value got = GLECMA_UNDEFINED;
      ASSERT_EQ(glecma_slots_get(e.agent, keys, i, &got), GLECMA_OK);
      GLECMA_Value wk = GLECMA_UNDEFINED;
      ASSERT_EQ(glecma_slots_get(e.agent, e.keys, static_cast<uint32_t>(want[i]), &wk), GLECMA_OK);
      EXPECT_EQ(got, wk) << "key " << i << " of " << o << "; " << trace.str();
    }
  }

  // The whole state, as storage holds it (no lazy value made).
  void compare_all() {
    for (int o = 0; o < objects; o++) {
      Scope each(e.agent);
      GLECMA_Value ow = e.obj_word(o);
      const MObj & mo = m.objs[o];
      GLECMA_Handle proto;
      ASSERT_EQ(glecma_object_get_prototype(e.agent, e.obj(o), &proto, nullptr), GLECMA_OK);
      EXPECT_EQ(get(e.agent, proto), mo.proto < 0 ? GLECMA_NULL : e.obj_word(mo.proto)) << o << "; " << trace.str();
      bool ext = false;
      ASSERT_EQ(glecma_object_is_extensible(e.agent, e.obj(o), &ext, nullptr), GLECMA_OK);
      EXPECT_EQ(ext, mo.ext) << o << "; " << trace.str();
      EXPECT_EQ(glecma_object_property_count(ow), mo.props.size()) << o << "; " << trace.str();
      // The element forms: none with no element, a map for any element that
      // is not plain, a vector's count its elements.
      uint32_t elements = 0;
      bool all_plain = true;
      for (const MProp & p : mo.props) {
        if (is_element(p.key)) {
          elements++;
          all_plain = all_plain && !p.lazy && !p.accessor && p.w && p.e && p.c && p.watch == 0;
        }
      }
      GLECMA_ElementStats st = glecma_elements_stats(ow);
      forms_seen |= 1u << st.form;
      EXPECT_EQ(st.count, elements) << o << "; " << trace.str();
      if (elements == 0) {
        EXPECT_EQ(st.form, GLECMA_ELEMENTS_NONE) << o << "; " << trace.str();
      } else if (!all_plain) {
        EXPECT_EQ(st.form, GLECMA_ELEMENTS_SPARSE) << o << "; " << trace.str();
      }
      if (st.form == GLECMA_ELEMENTS_PACKED) {
        EXPECT_EQ(st.length, st.count) << o << "; " << trace.str();
      }
      uint32_t watch = 0;
      for (int k = 0; k < KEYS; k++) {
        GLECMA_Value kw = GLECMA_UNDEFINED;
        ASSERT_EQ(glecma_slots_get(e.agent, e.keys, static_cast<uint32_t>(k), &kw), GLECMA_OK);
        GLECMA_Value v = GLECMA_UNDEFINED;
        GLECMA_OwnPeek pk = glecma_object_peek(e.agent, e.obj_word(o), kw, &v);
        const MProp * p = nullptr;
        for (const MProp & q : mo.props) {
          if (q.key == k) {
            p = &q;
          }
        }
        ASSERT_EQ(pk.found, p != nullptr) << o << " k" << k << "; " << trace.str();
        if (p != nullptr && p->lazy && pk.kind == GLECMA_PROP_DATA && glecma_value_is_string(v) &&
            string_of(v) == std::to_string(p->arg)) {
          // A lazy slot that an operation materialized on its way and then
          // was refused after: materializing is no change a script can see,
          // so the state agrees, and the model takes the slot as it is.
          m.materialize(o, k);
          p = nullptr;
          for (const MProp & q : mo.props) {
            if (q.key == k) {
              p = &q;
            }
          }
          materialized_seen++;
        }
        if (p == nullptr) {
          continue;
        }
        watch |= p->watch;
        uint32_t attrs = (p->w ? GLECMA_ATTR_WRITABLE : 0u) | (p->e ? GLECMA_ATTR_ENUMERABLE : 0u) |
                         (p->c ? GLECMA_ATTR_CONFIGURABLE : 0u);
        EXPECT_EQ(pk.attributes, attrs) << o << " k" << k << "; " << trace.str();
        EXPECT_EQ(pk.watch, p->watch) << o << " k" << k << "; " << trace.str();
        if (p->lazy) {
          EXPECT_EQ(pk.kind, GLECMA_PROP_LAZY) << o << " k" << k << "; " << trace.str();
          EXPECT_EQ(v, glecma_number_from_int32(p->arg)) << o << " k" << k << " kind " << pk.kind << "; " << trace.str();
        } else if (p->accessor) {
          EXPECT_EQ(pk.kind, GLECMA_PROP_ACCESSOR) << o << " k" << k << "; " << trace.str();
          EXPECT_TRUE(e.same(glecma_accessor_pair_get(v), p->get)) << o << " k" << k << "; " << trace.str();
          EXPECT_TRUE(e.same(glecma_accessor_pair_set(v), p->set)) << o << " k" << k << "; " << trace.str();
        } else {
          EXPECT_EQ(pk.kind, GLECMA_PROP_DATA) << o << " k" << k << "; " << trace.str();
          EXPECT_TRUE(e.same(v, p->value)) << o << " k" << k << "; " << trace.str();
        }
      }
      EXPECT_EQ(glecma_object_watch_bits(e.agent, e.obj(o)), watch) << o << "; " << trace.str();
    }
  }
};

struct Setting {
  const char * name;
  uint32_t dictionary, fanout, inline_slots;
  uint32_t dense_min = GLECMA_ELEMENTS_DENSE_MIN, sparse_ratio = GLECMA_ELEMENTS_SPARSE_RATIO;
};

const Setting settings[] = {
    {"defaults", GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT, GLECMA_OBJECT_INLINE_SLOTS},
    {"every object a dictionary", 0, GLECMA_SHAPE_TRANSITION_FANOUT, GLECMA_OBJECT_INLINE_SLOTS},
    {"a dictionary past three", 3, GLECMA_SHAPE_TRANSITION_FANOUT, GLECMA_OBJECT_INLINE_SLOTS},
    {"fan-out of one", GLECMA_SHAPE_DICTIONARY_PROPERTIES, 1, GLECMA_OBJECT_INLINE_SLOTS},
    {"no inline slots", GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT, 0},
    {"eight inline slots", GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT, 8},
    {"every element in a map", GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT,
        GLECMA_OBJECT_INLINE_SLOTS, 0, 0},
    {"vectors to 1024", GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT,
        GLECMA_OBJECT_INLINE_SLOTS, 1024, 64},
};


// A world in which every key and the pool of objects of a sequence exist, as
// the differential makes them: `keys` holds the model's sixteen keys and
// `pool` its objects (a slot array each).
inline void setup_world(World & w, const Setting & s, Engine & e, int objects, Run ** out_run, uint32_t seed) {
  (void)out_run;
  (void)seed;
  GLECMA_ShapeThresholds t{s.dictionary, s.fanout, s.inline_slots};
  ASSERT_EQ(glecma_agent_set_shape_thresholds(w.agent, &t), GLECMA_OK);
  GLECMA_ElementThresholds et{s.dense_min, s.sparse_ratio};
  ASSERT_EQ(glecma_agent_set_element_thresholds(w.agent, &et), GLECMA_OK);
  ASSERT_EQ(glecma_slots_new(w.agent, KEYS, &e.keys, nullptr), GLECMA_OK);
  const char * names[] = {"a", "b", "c", "constructor", "length", "x"};
  for (int i = 0; i < 6; i++) {
    Scope inner(w.agent);
    ASSERT_EQ(glecma_slots_set(w.agent, e.keys, static_cast<uint32_t>(i), get(w.agent, name_key(w.agent, names[i]))),
        GLECMA_OK);
    e.kind_of_key.push_back(1);
  }
  // Indices ascending by model key, so the model sorts by key number;
  // 2^32 - 1 and 2^53 - 1 are integer indices but no array indices:
  // string keys.
  for (int i = 0; i < INDICES; i++) {
    Scope inner(w.agent);
    ASSERT_EQ(glecma_slots_set(w.agent, e.keys, static_cast<uint32_t>(FIRST_INDEX + i),
                  get(w.agent, index_key(w.agent, key_indices[i]))),
        GLECMA_OK);
    e.kind_of_key.push_back(0);
  }
  {
    Scope inner(w.agent);
    ASSERT_EQ(glecma_slots_set(w.agent, e.keys, 13, get(w.agent, index_key(w.agent, UINT64_C(4294967295)))), GLECMA_OK);
    e.kind_of_key.push_back(1);
    ASSERT_EQ(glecma_slots_set(w.agent, e.keys, 14, get(w.agent, index_key(w.agent, UINT64_C(0x1FFFFFFFFFFFFF)))),
        GLECMA_OK);
    e.kind_of_key.push_back(1);
    ASSERT_EQ(glecma_slots_set(w.agent, e.keys, 15, get(w.agent, symbol_key(w.agent, "sym"))), GLECMA_OK);
    e.kind_of_key.push_back(2);
  }
  ASSERT_EQ(glecma_slots_new(w.agent, objects, &e.pool, nullptr), GLECMA_OK);
}

// The pool's objects, made as the differential makes them: each with a
// prototype among the ones made before it, or none.
inline void make_pool(World & w, Engine & e, Run & run, int objects) {
  for (int i = 0; i < objects; i++) {
    Scope inner(w.agent);
    int proto = i == 0 ? -1 : run.pick(i + 1) - 1;
    GLECMA_Handle o = new_object(w.agent, proto < 0 ? GLECMA_NO_HANDLE : e.obj(proto));
    ASSERT_EQ(glecma_slots_set(w.agent, e.pool, static_cast<uint32_t>(i), get(w.agent, o)), GLECMA_OK);
    MObj mo;
    mo.proto = proto;
    run.m.objs.push_back(mo);
  }
}

}  // namespace glecma_objdiff

#endif /* GHOTI_IO_GLECMA_TESTS_OBJDIFF_H */
