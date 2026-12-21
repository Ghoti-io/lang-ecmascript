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

// The delegate differential: every delegating path against the path that
// completes in C. The same random sequence of operations runs on a set of
// ordinary objects (every method in C, but for getter and setter calls) and
// on a mirror set of test exotic objects, whose methods named by the
// configuration's mask delegate their whole work to a native (which runs the
// Ordinary method and has what that delegates performed). Every answer is
// compared, mapped between the two sets, with the calls a getter or setter
// received; then the whole state of both sets; then the invariant checker
// runs over every object of both, with the exotic objects answering in C.

#include "../driver.h"

#include "object/proxy.h"

#include <functional>
#include <random>
#include <sstream>

using namespace glecma_test;

namespace {

constexpr int OBJECTS = 4;
constexpr int KEYS = 6;
constexpr int VALUES = 4;

struct Side {
  std::vector<GLECMA_Handle> objs;
};

struct Run {
  World & w;
  Driver & d;
  GLECMA_Agent * a;
  uint32_t mask;
  Side c, x; // in C, and exotic (or, when proxied, proxies with no trap)
  Side behind; // the targets of the proxies, when proxied
  std::vector<GLECMA_Handle> keys;
  std::vector<GLECMA_Handle> fns; // getters and setters: counting natives
  GLECMA_Handle record_c, record_x;
  std::ostringstream trace;
  uint32_t invariant_checks = 0;

  bool proxied;

  Run(World & world, Driver & driver, uint32_t m, bool p = false)
      : w(world), d(driver), a(world.agent), mask(m), proxied(p) {
    static const GLECMA_Native entry = {sizeof(GLECMA_Native), 1, "accessor", counting_native};
    for (int i = 0; i < 2; i++) {
      GLECMA_Handle f = GLECMA_NO_HANDLE;
      EXPECT_EQ(glecma_native_function_new(a, &entry, GLECMA_NO_HANDLE, &f, nullptr), GLECMA_OK);
      fns.push_back(f);
    }
    keys = {name_key(a, "a"), name_key(a, "b"), index_key(a, 0), index_key(a, 3), symbol_key(a, "s"),
        name_key(a, "length")};
    d.delegate_mask = 0;
    for (int i = 0; i < OBJECTS; i++) {
      c.objs.push_back(new_object(a, i == 0 ? GLECMA_NO_HANDLE : c.objs[0]));
      if (!proxied) {
        x.objs.push_back(d.new_exotic(i == 0 ? GLECMA_NO_HANDLE : x.objs[0]));
        continue;
      }
      // A proxy of an ordinary object whose prototype is the first proxy: a proxy in a prototype chain too.
      behind.objs.push_back(new_object(a, i == 0 ? GLECMA_NO_HANDLE : x.objs[0]));
      GLECMA_Handle proxy = GLECMA_NO_HANDLE, handler = new_object(a);
      EXPECT_EQ(glecma_proxy_create(a, behind.objs[i], handler, &proxy, nullptr), GLECMA_OK);
      x.objs.push_back(proxy);
    }
    record_c = hold(a, GLECMA_UNDEFINED);
    record_x = hold(a, GLECMA_UNDEFINED);
  }

  // A value word as the same thing on either side: an object by its index, a
  // key by its index. Never by its address, which a collection changes between
  // the answers of the two sides.
  std::string canon(GLECMA_Value v) {
    for (int i = 0; i < OBJECTS; i++) {
      if (v == get(a, c.objs[i]) || v == get(a, x.objs[i])) {
        return "obj" + std::to_string(i);
      }
    }
    for (size_t i = 0; i < fns.size(); i++) {
      if (v == get(a, fns[i])) {
        return "fn" + std::to_string(i);
      }
    }
    for (size_t i = 0; i < keys.size(); i++) {
      if (v == get(a, keys[i])) {
        return "key" + std::to_string(i);
      }
    }
    std::ostringstream s;
    s << std::hex << v;
    return s.str();
  }

  std::string canon_list(GLECMA_Handle list) {
    std::string s = "[";
    for (uint32_t i = 0, n = list_length(a, list); i < n; i++) {
      s += canon(get(a, arg(a, list, i))) + ",";
    }
    return s + "]";
  }

  std::string canon_desc(const Ans & r) {
    if (!r.found) {
      return "undefined";
    }
    std::ostringstream s;
    s << r.d.fields << (r.d.writable ? "w" : "") << (r.d.enumerable ? "e" : "") << (r.d.configurable ? "c" : "");
    if (r.d.fields & GLECMA_DESC_VALUE) {
      s << " v=" << canon(get(a, r.d.value));
    }
    if (r.d.fields & GLECMA_DESC_GET) {
      s << " g=" << canon(get(a, r.d.get)) << " s=" << canon(get(a, r.d.set));
    }
    return s.str();
  }

  std::string canon_ans(const Ans & r, Kind kind) {
    if (r.c == GLECMA_THREW) {
      GLECMA_ErrorKind ek = GLECMA_ERROR_PLAIN;
      bool err = glecma_error_kind(a, glecma_agent_root(a, GLECMA_ROOT_PENDING_EXCEPTION), &ek);
      return "threw " + std::to_string(err ? static_cast<int>(ek) : -1);
    }
    if (kind == Kind::Bool) {
      return r.b ? "true" : "false";
    }
    if (kind == Kind::Desc) {
      return canon_desc(r);
    }
    return canon(get(a, r.v));
  }

  GLECMA_Handle value(std::mt19937 & rng) {
    int v = static_cast<int>(rng() % (VALUES + 1));
    return v == VALUES ? hold(a, GLECMA_UNDEFINED) : num(a, v);
  }

  GLECMA_PropertyDescriptor desc(std::mt19937 & rng) {
    GLECMA_PropertyDescriptor dd{};
    uint32_t kind = rng() % 3;
    if (kind == 0) {
      dd.fields |= rng() % 2 ? GLECMA_DESC_VALUE : 0;
      dd.fields |= rng() % 2 ? GLECMA_DESC_WRITABLE : 0;
      dd.value = value(rng);
      dd.writable = rng() % 2;
    } else if (kind == 1) {
      dd.fields |= rng() % 2 ? GLECMA_DESC_GET : 0;
      dd.fields |= rng() % 2 ? GLECMA_DESC_SET : GLECMA_DESC_GET;
      dd.get = rng() % 3 ? fns[0] : hold(a, GLECMA_UNDEFINED);
      dd.set = rng() % 3 ? fns[1] : hold(a, GLECMA_UNDEFINED);
    }
    dd.fields |= rng() % 2 ? GLECMA_DESC_ENUMERABLE : 0;
    dd.fields |= rng() % 3 ? GLECMA_DESC_CONFIGURABLE : 0;
    dd.enumerable = rng() % 2;
    dd.configurable = rng() % 4 != 0;
    return dd;
  }

  // One operation on both sides; the answers and the calls made compared.
  void step(std::mt19937 & rng) {
    int op = static_cast<int>(rng() % 17);
    int o = static_cast<int>(rng() % OBJECTS), o2 = static_cast<int>(rng() % OBJECTS);
    GLECMA_Handle k = keys[rng() % KEYS];
    GLECMA_Handle v = value(rng);
    GLECMA_PropertyDescriptor dd = desc(rng);
    GLECMA_IntegrityLevel level = rng() % 2 ? GLECMA_INTEGRITY_SEALED : GLECMA_INTEGRITY_FROZEN;
    bool proto_null = rng() % 3 == 0 || o2 >= o; // a prototype always of a lower index: no cycle
    bool prevent = rng() % 8 == 0;
    trace << op << ":" << o << "," << o2 << " ";
    std::string answers[2];
    uint64_t calls[2];
    for (int side = 0; side < 2; side++) {
      Side & s = side == 0 ? c : x;
      d.delegate_mask = side == 0 ? 0 : mask;
      uint64_t before = native_calls();
      Kind kind = Kind::Bool;
      Ans r;
      auto run = [&](std::function<GLECMA_Result(GLECMA_Outcome *)> f, Kind kk) {
        GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
        GLECMA_Failure fl = GLECMA_FAILURE_INIT;
        EXPECT_EQ(f(&out), GLECMA_OK) << (fl.message ? fl.message : "");
        kind = kk;
        return d.finish(out, kk);
      };
      GLECMA_Handle ob = s.objs[o], ob2 = s.objs[o2];
      switch (op) {
        case 0: r = d.define(ob, k, dd); break;
        case 1: r = d.del(ob, k); break;
        case 2: r = d.getp(ob, k, ob2); kind = Kind::Value; break;
        case 3: r = d.setp(ob, k, v, ob2); break;
        case 4: r = d.has(ob, k); break;
        case 5: r = d.gop(ob, k); kind = Kind::Desc; break;
        case 6: r = d.keys(ob); kind = Kind::Value; break;
        case 7: r = d.gpo(ob); kind = Kind::Value; break;
        case 8: r = d.spo(ob, proto_null ? hold(a, GLECMA_NULL) : ob2); break;
        case 9: r = prevent ? d.prevent(ob) : d.ext(ob); break;
        case 10:
          r = run([&](GLECMA_Outcome * out) { return glecma_op_set_integrity_level(a, ob, level, out, nullptr); },
              Kind::Bool);
          break;
        case 11:
          r = run([&](GLECMA_Outcome * out) { return glecma_op_test_integrity_level(a, ob, level, out, nullptr); },
              Kind::Bool);
          break;
        case 12:
          r = run([&](GLECMA_Outcome * out) { return glecma_op_has_own_property(a, ob, k, out, nullptr); },
              Kind::Bool);
          break;
        case 13:
          r = run([&](GLECMA_Outcome * out) { return glecma_op_set(a, ob, k, v, true, out, nullptr); }, Kind::Bool);
          break;
        case 14:
          r = run([&](GLECMA_Outcome * out) {
            return glecma_op_create_data_property_or_throw(a, ob, k, v, out, nullptr);
          }, Kind::Bool);
          break;
        case 15:
          r = run([&](GLECMA_Outcome * out) { return glecma_op_define_property_or_throw(a, ob, k, &dd, out, nullptr); },
              Kind::Bool);
          break;
        default:
          r = run([&](GLECMA_Outcome * out) { return glecma_op_delete_property_or_throw(a, ob, k, out, nullptr); },
              Kind::Bool);
          break;
      }
      answers[side] = op == 6 && r.c == GLECMA_DONE ? canon_list(r.v) : canon_ans(r, kind);
      calls[side] = native_calls() - before;
    }
    d.delegate_mask = 0;
    EXPECT_EQ(answers[0], answers[1]) << "op " << op << "; " << trace.str();
    EXPECT_EQ(calls[0], calls[1]) << "the getter and setter calls, op " << op << "; " << trace.str();
  }

  // The whole state of both sides, read in C.
  void compare_all() {
    d.delegate_mask = 0;
    for (int o = 0; o < OBJECTS; o++) {
      Scope each(a);
      EXPECT_EQ(canon(get(a, d.gpo(c.objs[o]).v)), canon(get(a, d.gpo(x.objs[o]).v))) << o << "; " << trace.str();
      EXPECT_EQ(d.ext(c.objs[o]).b, d.ext(x.objs[o]).b) << o << "; " << trace.str();
      EXPECT_EQ(canon_list(d.keys(c.objs[o]).v), canon_list(d.keys(x.objs[o]).v)) << o << "; " << trace.str();
      for (GLECMA_Handle k : keys) {
        EXPECT_EQ(canon_desc(d.gop(c.objs[o], k)), canon_desc(d.gop(x.objs[o], k))) << o << "; " << trace.str();
      }
    }
  }

  void check_invariants() {
    d.delegate_mask = 0;
    for (int side = 0; side < 2; side++) {
      for (int o = 0; o < OBJECTS; o++) {
        const Side & checked = side == 0 ? c : proxied ? behind : x; // the checker reads in C
        uint32_t violations = 0;
        const char * message = nullptr;
        ASSERT_EQ(glecma_invariants_check(a, side == 0 ? record_c : record_x, checked.objs[o],
                      &violations, &message, nullptr),
            GLECMA_OK);
        EXPECT_EQ(violations, 0u) << (message ? message : "") << "; side " << side << " object " << o << "; "
                                  << trace.str();
        invariant_checks++;
      }
    }
  }
};

// The watch hook, counting: the differential sets no watch, so nothing it
// does may reach it.
uint64_t & watch_hook_calls() {
  static uint64_t calls = 0;
  return calls;
}
void count_watch(void *, GLECMA_Agent *, const GLECMA_WatchAccess *) {
  watch_hook_calls()++;
}

void run_sequences(uint32_t mask, int sequences, int steps, uint64_t & invariant_checks, bool image = false, bool proxied = false) {
  World w;
  Scope outer(w.agent);
  Driver d(w.agent);
  if (image) {
    d.use_image(w.ctx);
  }
  GLECMA_InternalHooks hooks{};
  hooks.size = sizeof(hooks);
  hooks.watch = count_watch;
  ASSERT_EQ(glecma_agent_set_internal_hooks(w.agent, &hooks), GLECMA_OK);
  watch_hook_calls() = 0;
  for (int seq = 0; seq < sequences; seq++) {
    Scope each(w.agent);
    Run run(w, d, mask, proxied);
    std::mt19937 rng(static_cast<uint32_t>(seq * 7919 + mask));
    for (int i = 0; i < steps && !::testing::Test::HasFatalFailure(); i++) {
      {
        Scope step(w.agent);
        run.step(rng);
      }
      {
        Scope step(w.agent);
        run.compare_all();
        run.check_invariants();
      }
      if (::testing::Test::HasFailure()) {
        return;
      }
    }
    // No watch set: the hook never reached, and no watched shape made.
    EXPECT_EQ(watch_hook_calls(), 0u);
    EXPECT_EQ(glecma_watch_count(w.agent), 0u);
    for (size_t o = 0; o < run.c.objs.size(); o++) {
      EXPECT_EQ(glecma_object_watch_bits(w.agent, run.c.objs[o]), 0u) << o;
      EXPECT_EQ(glecma_object_watch_bits(w.agent, run.x.objs[o]), 0u) << o;
    }
    invariant_checks += run.invariant_checks;
  }
}

}  // namespace

// Each essential method delegating alone, then all at once, then none (the
// exotic object answering in C through dispatch).
TEST(DelegateDifferential, EachDelegatingPathAgreesWithThePathInC) {
  int sequences = tortured() ? 1 : 6;
  int steps = tortured() ? 25 : 120;
  std::vector<uint32_t> masks = {0};
  for (int m = 0; m < X_CALL; m++) {
    masks.push_back(1u << m);
  }
  masks.push_back((1u << X_CALL) - 1u);
  uint64_t checks = 0;
  for (uint32_t mask : masks) {
    SCOPED_TRACE("mask " + std::to_string(mask));
    run_sequences(mask, sequences, steps, checks);
    if (HasFailure()) {
      return;
    }
  }
  EXPECT_GT(checks, 0u);
}

// The same sequences with every routine delegate performed by the image's routine, run in the interpreter: the
// routines written in the dialect agree with the ordinary algorithms in C.
TEST(DelegateDifferential, TheImagesRoutinesAgreeWithThePathInC) {
  int sequences = tortured() ? 1 : 4;
  int steps = tortured() ? 25 : 100;
  std::vector<uint32_t> masks;
  for (int m = 0; m < X_CALL; m++) {
    masks.push_back(1u << m);
  }
  masks.push_back((1u << X_CALL) - 1u);
  uint64_t checks = 0;
  for (uint32_t mask : masks) {
    SCOPED_TRACE("mask " + std::to_string(mask));
    run_sequences(mask, sequences, steps, checks, true);
    if (HasFailure()) {
      return;
    }
  }
  EXPECT_GT(checks, 0u);
}

// The same sequences with every object of one side a proxy with no trap: each of its internal methods delegates to
// the image's routine, which forwards to the target, and agrees with the ordinary object's method in C.
TEST(DelegateDifferential, AProxyWithNoTrapAgreesWithTheObjectItStandsFor) {
  uint64_t checks = 0;
  run_sequences(0, tortured() ? 1 : 8, tortured() ? 25 : 120, checks, true, true);
  EXPECT_GT(checks, 0u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
