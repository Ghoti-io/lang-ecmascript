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

// The test driver: it performs what the object model delegates. A native is
// registered under each routine id (the routine's steps, with the calls they
// make performed here) and under each method of the test exotic type, whose
// every entry answers in C, throws or delegates as the test sets it. The
// interpreter takes this role from M3 s2.

#ifndef GHOTI_IO_GLECMA_TESTS_DRIVER_H
#define GHOTI_IO_GLECMA_TESTS_DRIVER_H

#include "object_helpers.h"

#include "call/call.h"
#include "agent/agent_internal.h"
#include "compile/compile.h"
#include "interp/interp.h"
#include "realm/realm.h"
#include "unit/records.h"
#include "parse_test_support.h"
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/run.h>
#include "env/env.h"
#include "heap/heap.h"
#include "object/function.h"
#include "object/invariants.h"
#include "object/methods.h"

#include <string>
#include <vector>

namespace glecma_test {

/* ---- The routine table: id, name, arity, the C routines that may return it ---------------------- */

struct RoutineRow {
  uint32_t id;
  const char * name;
  uint32_t arity;
  const char * returned_by;
};

// The routines a C routine returns: delegates.def's rows, less the ones an instruction of the interpreter returns
// (those are tested with the interpreter).
// A routine a typed array's own internal methods return, which no other object does: the image's alone, with no stand-in in C.
// tests/unit/test_views.cpp (EveryRoutineOfATypedArrayIsReturnedAndPerformed) drives each one, and fails for one it does not.
inline bool from_a_typed_array(const std::string & producers) {
  return producers.rfind("typed_", 0) == 0;
}

// A routine a built-in function's C code returns, which no object operation does.
// The Proxy exotic object's routines are excluded too: they are the image's alone, with no stand-in in C to drive
// them against (tests/unit/test_proxy.cpp performs each one), and so are a typed array's.
inline bool from_a_builtin(const std::string & producers) {
  return producers.rfind("builtin_", 0) == 0 || producers.rfind("bound_", 0) == 0 || producers.rfind("proxy_", 0) == 0 ||
      from_a_typed_array(producers);
}

inline const std::vector<RoutineRow> & routine_table() {
  static const std::vector<RoutineRow> rows = {
#define GLECMA_DELEGATE(id, name, arity, producers) {GLECMA_ROUTINE_##id, name, arity, producers},
#include "object/delegates.def"
#undef GLECMA_DELEGATE
  };
  static std::vector<RoutineRow> c_rows;
  if (c_rows.empty()) {
    for (const RoutineRow & r : rows) {
      if (std::string(r.returned_by).rfind("interp:", 0) != 0 && std::string(r.returned_by).rfind("later:", 0) != 0 &&
          std::string(r.returned_by).rfind("image:", 0) != 0 && std::string(r.returned_by).rfind("array:", 0) != 0 &&
          !from_a_builtin(r.returned_by)) {
        c_rows.push_back(r);
      }
    }
  }
  return c_rows;
}

inline size_t interpreter_routine_count() {
  size_t n = 0;
#define GLECMA_DELEGATE(id, name, arity, producers) n += std::string(producers).rfind("interp:", 0) == 0 || std::string(producers).rfind("later:", 0) == 0 || std::string(producers).rfind("image:", 0) == 0 || std::string(producers).rfind("array:", 0) == 0 || from_a_builtin(producers) ? 1u : 0u;
#include "object/delegates.def"
#undef GLECMA_DELEGATE
  return n;
}

// Any routine's row, the image's alone included: a driver that performs with the image meets every one.
inline const RoutineRow * routine_row(uint32_t id) {
  static const RoutineRow all[] = {
#define GLECMA_DELEGATE(id, name, arity, producers) {GLECMA_ROUTINE_##id, name, arity, producers},
#include "object/delegates.def"
#undef GLECMA_DELEGATE
  };
  for (const RoutineRow & r : all) {
    if (r.id == id) {
      return &r;
    }
  }
  return nullptr;
}

/* ---- Answers -------------------------------------------------------------------------------------- */

// What a driven operation ended with. `c` is DELEGATE only when the driver
// stopped at a call-form callee that is not callable.
struct Ans {
  GLECMA_Completion c = GLECMA_DONE;
  bool b = false;
  GLECMA_Handle v = GLECMA_NO_HANDLE;
  bool found = false;
  GLECMA_PropertyDescriptor d{};
};

enum class Kind { Bool, Value, Desc };

// The exotic type's methods, by bit in the masks.
enum ExoticMethod {
  X_GPO,
  X_SPO,
  X_EXT,
  X_PREVENT,
  X_GOP,
  X_DEFINE,
  X_HAS,
  X_GET,
  X_SET,
  X_DELETE,
  X_KEYS,
  X_CALL,
  X_CONSTRUCT,
  X_COUNT
};

inline const char * exotic_name(int m) {
  static const char * const names[X_COUNT] = {"get_prototype_of", "set_prototype_of", "is_extensible",
      "prevent_extensions", "get_own_property", "define_own_property", "has_property", "get", "set",
      "delete_property", "own_property_keys", "call", "construct"};
  return m >= 0 && m < X_COUNT ? names[m] : "?";
}

struct Driver;
inline Driver *& current_driver() {
  static Driver * d = nullptr;
  return d;
}

inline GLECMA_Handle slots_of(GLECMA_Agent * agent, const std::vector<GLECMA_Handle> & items) {
  GLECMA_Handle a = GLECMA_NO_HANDLE;
  EXPECT_EQ(glecma_slots_new(agent, static_cast<uint32_t>(items.size()), &a, nullptr), GLECMA_OK);
  for (size_t i = 0; i < items.size(); i++) {
    EXPECT_EQ(glecma_slots_set(agent, a, static_cast<uint32_t>(i), get(agent, items[i])), GLECMA_OK);
  }
  return a;
}

inline GLECMA_Handle arg(GLECMA_Agent * agent, GLECMA_Handle args, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (get(agent, args) != GLECMA_UNDEFINED) {
    uint32_t n = 0;
    EXPECT_EQ(glecma_slots_length(agent, args, &n), GLECMA_OK);
    if (i < n) {
      EXPECT_EQ(glecma_slots_get(agent, args, i, &v), GLECMA_OK);
    }
  }
  return hold(agent, v);
}

inline uint32_t list_length(GLECMA_Agent * agent, GLECMA_Handle list) {
  uint32_t n = 0;
  if (get(agent, list) != GLECMA_UNDEFINED) {
    EXPECT_EQ(glecma_slots_length(agent, list, &n), GLECMA_OK);
  }
  return n;
}

inline GLECMA_Handle level_value(GLECMA_Agent * agent, GLECMA_IntegrityLevel level) {
  return num(agent, static_cast<int32_t>(level));
}

// A descriptor from an object FromPropertyDescriptor made (its own data
// properties), or not found for undefined.
inline void desc_of_object(GLECMA_Agent * agent, GLECMA_Value v, bool * found, GLECMA_PropertyDescriptor * d) {
  *d = GLECMA_PropertyDescriptor{};
  *found = v != GLECMA_UNDEFINED;
  if (!*found) {
    return;
  }
  GLECMA_Handle o = hold(agent, v);
  struct Field {
    const char * name;
    uint32_t bit;
  };
  static const Field fields[] = {{"value", GLECMA_DESC_VALUE}, {"writable", GLECMA_DESC_WRITABLE},
      {"get", GLECMA_DESC_GET}, {"set", GLECMA_DESC_SET}, {"enumerable", GLECMA_DESC_ENUMERABLE},
      {"configurable", GLECMA_DESC_CONFIGURABLE}};
  for (const Field & field : fields) {
    bool has = false;
    GLECMA_PropertyDescriptor fd{};
    EXPECT_EQ(glecma_object_get_own_property(agent, o, name_key(agent, field.name), &has, &fd, nullptr), GLECMA_OK);
    if (!has) {
      continue;
    }
    d->fields |= field.bit;
    GLECMA_Value w = get(agent, fd.value);
    switch (field.bit) {
      case GLECMA_DESC_VALUE: d->value = fd.value; break;
      case GLECMA_DESC_GET: d->get = fd.value; break;
      case GLECMA_DESC_SET: d->set = fd.value; break;
      case GLECMA_DESC_WRITABLE: d->writable = w == GLECMA_TRUE; break;
      case GLECMA_DESC_ENUMERABLE: d->enumerable = w == GLECMA_TRUE; break;
      default: d->configurable = w == GLECMA_TRUE; break;
    }
  }
}

/* ---- The driver ---------------------------------------------------------------------------------- */

GLECMA_Result driver_routine(GLECMA_Agent *, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome *,
    GLECMA_Failure *);
GLECMA_Result driver_exotic_native(GLECMA_Agent *, GLECMA_Handle, GLECMA_Handle, GLECMA_Handle, GLECMA_Outcome *,
    GLECMA_Failure *);

struct Driver {
  GLECMA_Agent * agent;
  GLECMA_Handle routine_fn[GLECMA_ROUTINE_COUNT] = {};
  GLECMA_Handle exotic_fn[X_COUNT] = {};
  uint32_t exotic_type = 0;
  uint32_t delegate_mask = 0;
  // The exotic [[Get]] answers with a delegate in the routine form (OrdinaryGet as a routine) instead.
  bool routine_get = false;
  uint32_t throw_mask = 0;
  // A planted liar, for the invariant checker: 1, every property absent; 2,
  // always extensible; 3, every key named twice; 4, a key named that the
  // object never had ("gained"); 5, a new object answered as the prototype.
  int lie = 0;
  uint64_t routine_calls[GLECMA_ROUTINE_COUNT] = {};
  uint64_t call_forms = 0;
  uint64_t exotic_entries[X_COUNT] = {};
  uint64_t steps = 0;
  GLECMA_Native routine_entries[GLECMA_ROUTINE_COUNT] = {};
  // When set, a routine delegate is performed by the image's routine, run in the interpreter, rather than by the
  // native that stands for the reference semantics in C (the differential then tests the image's routines).
  GRCORE_Context * image_ctx = nullptr;
  GLECMA_Handle image_realm = GLECMA_NO_HANDLE;
  uint64_t image_calls[GLECMA_ROUTINE_COUNT] = {}; // routines the image performed, by id

  // Performs routine delegates by the image's routines from now on; call it in a scope that outlives the use.
  void use_image(GRCORE_Context * ctx) {
    image_ctx = ctx;
    EXPECT_EQ(glecma_realm_create(agent, GLECMA_REALM_HOST_HELD, nullptr, &image_realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_set_current(agent, image_realm, nullptr), GLECMA_OK);
  }

  // Runs the image's routine `routine` over the arguments in `args` (a slots array) and makes `out` the outcome
  // the C routine's native would have answered: DONE with the value, or THREW.
  void run_image(uint32_t routine, GLECMA_Handle args, GLECMA_Outcome * out) {
    const RoutineRow * row = routine_row(routine);
    std::string text = std::string("%Routine(\"") + row->name + "\"";
    for (uint32_t i = 0; i < row->arity; i++) {
      text += ", %Ordinary(\"ListGet\", this, " + std::to_string(i) + ")";
    }
    text += ");";
    Parsed p = Parse(text, false, GLECMA_PARSE_INTERNAL_BUILTIN);
    EXPECT_EQ(p.result, GLECMA_OK) << text;
    GLECMA_Unit * unit = nullptr;
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_compile_builtin(p.tree, nullptr, nullptr, &f, &unit), GLECMA_OK) << (f.message ? f.message : "");
    GLECMA_Handle record = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_unit_record_bind(agent, image_realm, unit->identity, unit->ordinal, &record, &f), GLECMA_OK) << (f.message ? f.message : "");
    EXPECT_EQ(glecma_unit_record_install(agent, record, unit, nullptr), GLECMA_OK);
    glecma_agent_set_root(agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED); // an earlier THREW's, unread
    EXPECT_EQ(glecma_run_prepare_script(agent, record, args, &f), GLECMA_OK) << (f.message ? f.message : "");
    GRCORE_Outcome outcome;
    GRCORE_Result rr = grcore_run(image_ctx, glecma_agent_entry, agent, &outcome);
    glecma_unit_release(unit);
    EXPECT_EQ(glecma_outcome_prepare(agent, out, nullptr), GLECMA_OK);
    if (rr == GRCORE_ERR_GUEST) {
      out->completion = GLECMA_THREW;
      return;
    }
    EXPECT_EQ(rr, GRCORE_OK) << row->name << " reason " << glecma_interp_reason(agent);
    out->completion = GLECMA_DONE;
    GLECMA_Value v = glecma_agent_root(agent, GLECMA_ROOT_RUN_RESULT);
    EXPECT_EQ(glecma_handle_new(agent, v, &out->value, nullptr), GLECMA_OK);
  }

  GLECMA_Native exotic_entries_native[X_COUNT] = {};

  // Must be made inside a scope that outlives it: its functions are held there.
  explicit Driver(GLECMA_Agent * a);
  ~Driver() { current_driver() = nullptr; }
  Driver(const Driver &) = delete;
  Driver & operator=(const Driver &) = delete;

  GLECMA_Handle new_exotic(GLECMA_Handle proto = GLECMA_NO_HANDLE) {
    GLECMA_Handle h = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_object_new(agent, exotic_type, proto, &h, nullptr), GLECMA_OK);
    return h;
  }

  // The routine a native stands for, from the callee.
  int routine_of(GLECMA_Value callee) const {
    for (int i = 1; i < GLECMA_ROUTINE_COUNT; i++) {
      if (get(agent, routine_fn[i]) == callee) {
        return i;
      }
    }
    return -1;
  }
  int exotic_of(GLECMA_Value callee) const {
    for (int i = 0; i < X_COUNT; i++) {
      if (get(agent, exotic_fn[i]) == callee) {
        return i;
      }
    }
    return -1;
  }

  // Performs the outcome until it completes: each call-form delegate is
  // called, each routine's native is called with its arguments.
  Ans finish(GLECMA_Outcome & o, Kind kind, const GLECMA_PropertyDescriptor * done_desc = nullptr) {
    bool converted = false;
    for (int guard = 0; guard < 100000; guard++) {
      steps++;
      if (o.completion == GLECMA_THREW) {
        Ans a;
        a.c = GLECMA_THREW;
        return a;
      }
      if (o.completion == GLECMA_DONE) {
        Ans a;
        if (!converted) {
          if (kind == Kind::Bool) {
            a.b = o.boolean;
          } else if (kind == Kind::Value) {
            a.v = hold(agent, get(agent, o.value));
          } else {
            a.found = o.boolean;
            if (a.found && done_desc != nullptr) {
              a.d = *done_desc;
            }
          }
          return a;
        }
        GLECMA_Value v = get(agent, o.value);
        if (kind == Kind::Bool) {
          EXPECT_TRUE(v == GLECMA_TRUE || v == GLECMA_FALSE) << "a delegate for a boolean answered another value";
          a.b = v == GLECMA_TRUE;
        } else if (kind == Kind::Value) {
          a.v = hold(agent, v);
        } else {
          desc_of_object(agent, v, &a.found, &a.d);
        }
        return a;
      }
      GLECMA_Outcome next = GLECMA_OUTCOME_INIT;
      GLECMA_Failure f = GLECMA_FAILURE_INIT;
      if (o.routine == GLECMA_ROUTINE_NONE) {
        call_forms++;
        if (!glecma_is_callable(agent, get(agent, o.value))) {
          Ans a;
          a.c = GLECMA_DELEGATE;
          a.v = hold(agent, get(agent, o.value));
          return a;
        }
        EXPECT_EQ(glecma_obj_call(agent, o.value, o.receiver, o.arguments, &next, &f), GLECMA_OK)
            << (f.message ? f.message : "");
      } else {
        EXPECT_LT(o.routine, static_cast<uint32_t>(GLECMA_ROUTINE_COUNT));
        routine_calls[o.routine]++;
        const RoutineRow * row = routine_row(o.routine);
        EXPECT_NE(row, nullptr) << "routine " << o.routine << " is not in the table";
        if (row != nullptr) {
          EXPECT_EQ(list_length(agent, o.arguments), row->arity) << "routine " << row->name << "'s arguments";
        }
        GLECMA_Handle undefined = hold(agent, GLECMA_UNDEFINED);
        // Inside a run (a native the image's routine called), the C reference answers: it is the reference.
        if (image_ctx != nullptr && grcore_context_state(agent->context) != GRCORE_CONTEXT_RUNNING) {
          image_calls[o.routine]++;
          run_image(o.routine, o.arguments, &next);
        } else {
          EXPECT_EQ(glecma_obj_call(agent, routine_fn[o.routine], undefined, o.arguments, &next, &f), GLECMA_OK)
              << (f.message ? f.message : "");
        }
      }
      o = next;
      converted = true;
    }
    ADD_FAILURE() << "the driver did not finish";
    return Ans{};
  }

  /* The internal methods, dispatched and driven. */
  Ans gpo(GLECMA_Handle o) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_obj_get_prototype_of(agent, o, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Value);
  }
  Ans spo(GLECMA_Handle o, GLECMA_Handle p) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_obj_set_prototype_of(agent, o, p, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Bool);
  }
  Ans ext(GLECMA_Handle o) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_obj_is_extensible(agent, o, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Bool);
  }
  Ans prevent(GLECMA_Handle o) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_obj_prevent_extensions(agent, o, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Bool);
  }
  Ans gop(GLECMA_Handle o, GLECMA_Handle k) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    GLECMA_PropertyDescriptor d{};
    EXPECT_EQ(glecma_obj_get_own_property(agent, o, k, &d, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Desc, &d);
  }
  Ans define(GLECMA_Handle o, GLECMA_Handle k, const GLECMA_PropertyDescriptor & d) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    EXPECT_EQ(glecma_obj_define_own_property(agent, o, k, &d, &out, &f), GLECMA_OK) << (f.message ? f.message : "");
    return finish(out, Kind::Bool);
  }
  Ans has(GLECMA_Handle o, GLECMA_Handle k) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_obj_has_property(agent, o, k, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Bool);
  }
  Ans getp(GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle r) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_obj_get(agent, o, k, r, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Value);
  }
  Ans setp(GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle v, GLECMA_Handle r) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_obj_set(agent, o, k, v, r, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Bool);
  }
  Ans del(GLECMA_Handle o, GLECMA_Handle k) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_obj_delete(agent, o, k, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Bool);
  }
  Ans keys(GLECMA_Handle o) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_obj_own_property_keys(agent, o, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Value);
  }
  Ans call(GLECMA_Handle f, GLECMA_Handle self, const std::vector<GLECMA_Handle> & args) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    GLECMA_Handle list = args.empty() ? hold(agent, GLECMA_UNDEFINED) : slots_of(agent, args);
    EXPECT_EQ(glecma_op_call(agent, f, self, list, &out, nullptr), GLECMA_OK);
    return finish(out, Kind::Value);
  }

  /* The ordinary algorithms with their calls performed: what the routines run. */
  Ans ordinary_has_from(GLECMA_Handle o, GLECMA_Handle k, bool parent_step) {
    if (!parent_step) {
      Ans d = gop(o, k);
      if (d.c != GLECMA_DONE || d.found) {
        Ans a = d;
        a.b = d.found;
        return a;
      }
    }
    Ans p = gpo(o);
    if (p.c != GLECMA_DONE || get(agent, p.v) == GLECMA_NULL) {
      Ans a = p;
      a.b = false;
      return a;
    }
    return has(p.v, k);
  }
  Ans ordinary_get_from(GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle r, bool parent_step) {
    if (!parent_step) {
      Ans d = gop(o, k);
      if (d.c != GLECMA_DONE) {
        return d;
      }
      if (d.found) {
        if (!glecma_desc_is_accessor(&d.d)) {
          Ans a;
          a.v = hold(agent, get(agent, d.d.value));
          return a;
        }
        if (get(agent, d.d.get) == GLECMA_UNDEFINED) {
          Ans a;
          a.v = hold(agent, GLECMA_UNDEFINED);
          return a;
        }
        return call(d.d.get, r, {});
      }
    }
    Ans p = gpo(o);
    if (p.c != GLECMA_DONE) {
      return p;
    }
    if (get(agent, p.v) == GLECMA_NULL) {
      Ans a;
      a.v = hold(agent, GLECMA_UNDEFINED);
      return a;
    }
    return getp(p.v, k, r);
  }
  Ans set_receiver(GLECMA_Handle k, GLECMA_Handle v, GLECMA_Handle r) {
    Ans a;
    if (!glecma_value_is_ordinary_object(agent, get(agent, r))) {
      return a;
    }
    Ans e = gop(r, k);
    if (e.c != GLECMA_DONE) {
      return e;
    }
    if (e.found) {
      if (glecma_desc_is_accessor(&e.d) || !e.d.writable) {
        return a;
      }
      GLECMA_PropertyDescriptor d{};
      d.fields = GLECMA_DESC_VALUE;
      d.value = v;
      return define(r, k, d);
    }
    return define(r, k, data_desc(v));
  }
  Ans ordinary_set_from(GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle v, GLECMA_Handle r, bool parent_step) {
    Ans own;
    if (!parent_step) {
      own = gop(o, k);
      if (own.c != GLECMA_DONE) {
        return own;
      }
    }
    if (!own.found) {
      Ans p = gpo(o);
      if (p.c != GLECMA_DONE) {
        return p;
      }
      if (get(agent, p.v) != GLECMA_NULL) {
        return setp(p.v, k, v, r);
      }
      return set_receiver(k, v, r);
    }
    if (!glecma_desc_is_accessor(&own.d)) {
      return own.d.writable ? set_receiver(k, v, r) : Ans{};
    }
    if (get(agent, own.d.set) == GLECMA_UNDEFINED) {
      return Ans{};
    }
    Ans c = call(own.d.set, r, {v});
    if (c.c != GLECMA_DONE) {
      return c;
    }
    Ans a;
    a.b = true;
    return a;
  }
  Ans validate_and_apply(GLECMA_Handle o, GLECMA_Handle k, bool extensible, const GLECMA_PropertyDescriptor & d,
      bool found, const GLECMA_PropertyDescriptor & current) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_validate_and_apply(agent, o, k, extensible, &d, found ? &current : nullptr, &out, nullptr),
        GLECMA_OK);
    return finish(out, Kind::Bool);
  }
  Ans integrity_set_at(GLECMA_Handle o, GLECMA_IntegrityLevel level, GLECMA_Handle keys_list, uint32_t from,
      uint32_t step) {
    uint32_t n = list_length(agent, keys_list);
    for (uint32_t i = from; i < n; i++, step = GLECMA_INTEGRITY_STEP_READ) {
      GLECMA_Handle k = arg(agent, keys_list, i);
      GLECMA_PropertyDescriptor d{};
      d.fields = GLECMA_DESC_CONFIGURABLE;
      if (level == GLECMA_INTEGRITY_FROZEN) {
        if (step == GLECMA_INTEGRITY_STEP_READ) {
          Ans c = gop(o, k);
          if (c.c != GLECMA_DONE) {
            return c;
          }
          if (!c.found) {
            continue;
          }
          step = glecma_desc_is_accessor(&c.d) ? GLECMA_INTEGRITY_STEP_ACCESSOR : GLECMA_INTEGRITY_STEP_DATA;
        }
        if (step == GLECMA_INTEGRITY_STEP_DATA) {
          d.fields |= GLECMA_DESC_WRITABLE;
        }
      }
      Ans a = define(o, k, d);
      if (a.c != GLECMA_DONE) {
        return a;
      }
      if (!a.b) {
        return throw_type_error("Cannot redefine property");
      }
    }
    Ans a;
    a.b = true;
    return a;
  }
  Ans integrity_test_at(GLECMA_Handle o, GLECMA_IntegrityLevel level, GLECMA_Handle keys_list, uint32_t from) {
    uint32_t n = list_length(agent, keys_list);
    for (uint32_t i = from; i < n; i++) {
      Ans c = gop(o, arg(agent, keys_list, i));
      if (c.c != GLECMA_DONE) {
        return c;
      }
      if (c.found && (c.d.configurable || (level == GLECMA_INTEGRITY_FROZEN && glecma_desc_is_data(&c.d) &&
                                              c.d.writable))) {
        return Ans{};
      }
    }
    Ans a;
    a.b = true;
    return a;
  }
  Ans throw_type_error(const char * message) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_outcome_prepare(agent, &out, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_throw_type_error(agent, &out, message, nullptr), GLECMA_OK);
    Ans a;
    a.c = GLECMA_THREW;
    return a;
  }

  Ans throw_error(GLECMA_ErrorKind kind, const char * message) {
    GLECMA_Outcome out = GLECMA_OUTCOME_INIT;
    EXPECT_EQ(glecma_outcome_prepare(agent, &out, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_throw_error(agent, &out, kind, message, nullptr), GLECMA_OK);
    Ans a;
    a.c = GLECMA_THREW;
    return a;
  }

  // An answer written as a native's outcome.
  GLECMA_Result answer(GLECMA_Outcome * out, const Ans & a, Kind kind, GLECMA_Failure * failure) {
    if (a.c == GLECMA_THREW) {
      out->completion = GLECMA_THREW;
      return GLECMA_OK;
    }
    if (a.c == GLECMA_DELEGATE) {
      return glecma_throw_type_error(agent, out, "The callee is not a function", failure);
    }
    if (kind == Kind::Bool) {
      return glecma_done_value(agent, out, a.b ? GLECMA_TRUE : GLECMA_FALSE, failure);
    }
    if (kind == Kind::Value) {
      return glecma_done_value(agent, out, get(agent, a.v), failure);
    }
    GLECMA_Handle object = GLECMA_NO_HANDLE;
    GLECMA_Result r =
        glecma_from_property_descriptor(agent, a.found ? &a.d : nullptr, GLECMA_NO_HANDLE, &object, failure);
    return r == GLECMA_OK ? glecma_done_value(agent, out, get(agent, object), failure) : r;
  }
};

/* ---- The environment routine --------------------------------------------------------------------- */

// Whether a value is truthy, for the values a test puts in an unscopables object.
inline bool env_truthy(GLECMA_Value v) {
  if (v == GLECMA_UNDEFINED || v == GLECMA_NULL || v == GLECMA_FALSE) {
    return false;
  }
  if (glecma_value_is_number(v)) {
    double x = glecma_number_value(v);
    return x != 0.0 && x == x;
  }
  return true;
}

// ::GLECMA_ROUTINE_ENV_OP: the remainder of an object or global environment's
// operation from the object operation `stage` names, each object operation
// performed to completion by the driver. These are the steps of clauses
// 9.1.1.2 and 9.1.1.4, written once more in the test's own words: the engine's
// C steps are compared against them whenever a binding object delegates.
inline Ans env_op_perform(Driver & d, GLECMA_Handle env, int op, GLECMA_Handle name, GLECMA_Handle value, bool flag,
    uint32_t stage, GLECMA_Handle carry, Kind * kind) {
  GLECMA_Agent * ag = d.agent;
  GLECMA_Handle bo = GLECMA_NO_HANDLE;
  bool with = false;
  EXPECT_EQ(glecma_env_binding_object(ag, env, &bo, &with, nullptr), GLECMA_OK);
  *kind = Kind::Bool;
  auto yes = [&](bool b) {
    Ans r;
    r.b = b;
    return r;
  };
  auto thrown = [&](const Ans & r) { return r; };
  GLECMA_Handle undef = hold(ag, GLECMA_UNDEFINED);
  switch (op) {
    case GLECMA_ENV_OP_OBJ_HAS: {
      if (stage == 0) {
        Ans h = d.has(bo, name);
        if (h.c != GLECMA_DONE || !h.b) {
          return h;
        }
        if (!with) {
          return yes(true);
        }
      }
      GLECMA_Handle u = carry;
      if (stage <= 1) {
        GLECMA_Handle sym = GLECMA_NO_HANDLE;
        EXPECT_EQ(glecma_symbol_well_known(ag, GLECMA_WELL_KNOWN_UNSCOPABLES, &sym, nullptr), GLECMA_OK);
        Ans g = d.getp(bo, sym, bo);
        if (g.c != GLECMA_DONE) {
          return g;
        }
        u = g.v;
      }
      if (!glecma_value_is_object(get(ag, u))) {
        return yes(true);
      }
      Ans g2 = d.getp(u, name, u);
      if (g2.c != GLECMA_DONE) {
        return g2;
      }
      return yes(!env_truthy(get(ag, g2.v)));
    }
    case GLECMA_ENV_OP_OBJ_SET: {
      if (stage == 0) {
        Ans h = d.has(bo, name);
        if (h.c != GLECMA_DONE) {
          return h;
        }
        if (!h.b && flag) {
          return d.throw_error(GLECMA_ERROR_REFERENCE, "no such binding");
        }
      }
      Ans s = d.setp(bo, name, value, bo);
      if (s.c != GLECMA_DONE) {
        return s;
      }
      if (!s.b && flag) {
        return d.throw_type_error("Cannot assign to read only property");
      }
      return yes(true);
    }
    case GLECMA_ENV_OP_OBJ_GET: {
      *kind = Kind::Value;
      if (stage == 0) {
        Ans h = d.has(bo, name);
        if (h.c != GLECMA_DONE) {
          return h;
        }
        if (!h.b) {
          if (flag) {
            return d.throw_error(GLECMA_ERROR_REFERENCE, "no such binding");
          }
          Ans r;
          r.v = undef;
          return r;
        }
      }
      return d.getp(bo, name, bo);
    }
    case GLECMA_ENV_OP_OBJ_DELETE:
      return d.del(bo, name);
    case GLECMA_ENV_OP_OBJ_CREATE_MUTABLE: {
      GLECMA_PropertyDescriptor desc = data_desc(undef, true, true, flag);
      Ans r = d.define(bo, name, desc);
      if (r.c != GLECMA_DONE) {
        return r;
      }
      return r.b ? yes(true) : d.throw_type_error("Cannot redefine property");
    }
    case GLECMA_ENV_OP_GLOBAL_DELETE: {
      if (stage == 0) {
        Ans g = d.gop(bo, name);
        if (g.c != GLECMA_DONE) {
          return g;
        }
        if (!g.found) {
          return yes(true);
        }
      }
      return d.del(bo, name);
    }
    case GLECMA_ENV_OP_GLOBAL_HAS_RESTRICTED: {
      Ans g = d.gop(bo, name);
      if (g.c != GLECMA_DONE) {
        return g;
      }
      return yes(g.found && !g.d.configurable);
    }
    case GLECMA_ENV_OP_GLOBAL_CAN_VAR: {
      if (stage == 0) {
        Ans g = d.gop(bo, name);
        if (g.c != GLECMA_DONE) {
          return g;
        }
        if (g.found) {
          return yes(true);
        }
      }
      return d.ext(bo);
    }
    case GLECMA_ENV_OP_GLOBAL_CAN_FUNCTION: {
      if (stage == 0) {
        Ans g = d.gop(bo, name);
        if (g.c != GLECMA_DONE) {
          return g;
        }
        if (g.found) {
          bool data = (g.d.fields & (GLECMA_DESC_GET | GLECMA_DESC_SET)) == 0;
          return yes(g.d.configurable || (data && g.d.writable && g.d.enumerable));
        }
      }
      return d.ext(bo);
    }
    case GLECMA_ENV_OP_GLOBAL_CREATE_VAR: {
      bool has = stage == 1 ? get(ag, carry) == GLECMA_TRUE : false;
      if (stage == 0) {
        Ans g = d.gop(bo, name);
        if (g.c != GLECMA_DONE) {
          return g;
        }
        has = g.found;
      }
      if (stage <= 1) {
        Ans e = d.ext(bo);
        if (e.c != GLECMA_DONE) {
          return e;
        }
        if (has || !e.b) {
          return yes(true);
        }
      }
      if (stage <= 2) {
        Ans r = d.define(bo, name, data_desc(undef, true, true, flag));
        if (r.c != GLECMA_DONE) {
          return r;
        }
        if (!r.b) {
          return d.throw_type_error("Cannot redefine property");
        }
      }
      if (stage <= 3) {
        Ans h = d.has(bo, name);
        if (h.c != GLECMA_DONE) {
          return h;
        }
      }
      Ans s = d.setp(bo, name, undef, bo);
      if (s.c != GLECMA_DONE) {
        return s;
      }
      return yes(true);
    }
    case GLECMA_ENV_OP_GLOBAL_CREATE_FUNCTION: {
      bool full = stage == 1 ? get(ag, carry) == GLECMA_TRUE : false;
      if (stage == 0) {
        Ans g = d.gop(bo, name);
        if (g.c != GLECMA_DONE) {
          return g;
        }
        full = !g.found || g.d.configurable;
      }
      if (stage <= 1) {
        GLECMA_PropertyDescriptor desc = data_desc(value, true, true, flag);
        if (!full) {
          desc.fields = GLECMA_DESC_VALUE;
        }
        Ans r = d.define(bo, name, desc);
        if (r.c != GLECMA_DONE) {
          return r;
        }
        if (!r.b) {
          return d.throw_type_error("Cannot redefine property");
        }
      }
      Ans s = d.setp(bo, name, value, bo);
      if (s.c != GLECMA_DONE) {
        return s;
      }
      (void)thrown;
      return yes(true);
    }
    default:
      ADD_FAILURE() << "an environment operation the driver does not know: " << op;
      return yes(false);
  }
}

/* ---- The routines' natives ---------------------------------------------------------------------- */

inline GLECMA_Result driver_routine(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle self,
    GLECMA_Handle args, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)self;
  Driver & d = *current_driver();
  int id = d.routine_of(get(agent, callee));
  auto a = [&](uint32_t i) { return arg(agent, args, i); };
  auto level = [&](uint32_t i) {
    return static_cast<GLECMA_IntegrityLevel>(glecma_value_int32(get(agent, a(i))));
  };
  auto u32 = [&](uint32_t i) { return static_cast<uint32_t>(glecma_value_int32(get(agent, a(i)))); };
  switch (id) {
    case GLECMA_ROUTINE_CALL_SETTER: {
      Ans c = d.call(a(0), a(1), {a(2)});
      if (c.c != GLECMA_DONE) {
        return d.answer(out, c, Kind::Value, failure);
      }
      Ans t;
      t.b = true;
      return d.answer(out, t, Kind::Bool, failure);
    }
    case GLECMA_ROUTINE_ORDINARY_GET:
    case GLECMA_ROUTINE_ORDINARY_GET_PARENT:
      return d.answer(out, d.ordinary_get_from(a(0), a(1), a(2), id == GLECMA_ROUTINE_ORDINARY_GET_PARENT),
          Kind::Value, failure);
    case GLECMA_ROUTINE_ORDINARY_HAS:
    case GLECMA_ROUTINE_ORDINARY_HAS_PARENT:
      return d.answer(out, d.ordinary_has_from(a(0), a(1), id == GLECMA_ROUTINE_ORDINARY_HAS_PARENT), Kind::Bool,
          failure);
    case GLECMA_ROUTINE_ORDINARY_SET:
    case GLECMA_ROUTINE_ORDINARY_SET_PARENT:
      return d.answer(out, d.ordinary_set_from(a(0), a(1), a(2), a(3), id == GLECMA_ROUTINE_ORDINARY_SET_PARENT),
          Kind::Bool, failure);
    case GLECMA_ROUTINE_SET_RECEIVER:
      return d.answer(out, d.set_receiver(a(1), a(2), a(0)), Kind::Bool, failure);
    case GLECMA_ROUTINE_ORDINARY_DEFINE:
    case GLECMA_ROUTINE_ORDINARY_DEFINE_EXTENSIBLE: {
      GLECMA_PropertyDescriptor desc{}, current{};
      bool has_desc = false, found = false;
      desc_of_object(agent, get(agent, a(2)), &has_desc, &desc);
      if (id == GLECMA_ROUTINE_ORDINARY_DEFINE) {
        Ans c = d.gop(a(0), a(1));
        if (c.c != GLECMA_DONE) {
          return d.answer(out, c, Kind::Bool, failure);
        }
        found = c.found;
        current = c.d;
      } else {
        desc_of_object(agent, get(agent, a(3)), &found, &current);
      }
      Ans e = d.ext(a(0));
      if (e.c != GLECMA_DONE) {
        return d.answer(out, e, Kind::Bool, failure);
      }
      return d.answer(out, d.validate_and_apply(a(0), a(1), e.b, desc, found, current), Kind::Bool, failure);
    }
    case GLECMA_ROUTINE_ORDINARY_DELETE: {
      Ans c = d.gop(a(0), a(1));
      if (c.c != GLECMA_DONE) {
        return d.answer(out, c, Kind::Bool, failure);
      }
      Ans t;
      t.b = !c.found || c.d.configurable;
      if (c.found && c.d.configurable) {
        EXPECT_EQ(glecma_object_remove_own_property(agent, a(0), a(1), nullptr), GLECMA_OK);
      }
      return d.answer(out, t, Kind::Bool, failure);
    }
    case GLECMA_ROUTINE_SET_OR_THROW: {
      Ans s = d.setp(a(0), a(1), a(2), a(0));
      if (s.c == GLECMA_DONE && !s.b) {
        s = d.throw_type_error("Cannot assign to read only property");
      }
      return d.answer(out, s, Kind::Bool, failure);
    }
    case GLECMA_ROUTINE_CREATE_DATA_PROPERTY_OR_THROW:
    case GLECMA_ROUTINE_DEFINE_PROPERTY_OR_THROW: {
      GLECMA_PropertyDescriptor desc = data_desc(a(2));
      if (id == GLECMA_ROUTINE_DEFINE_PROPERTY_OR_THROW) {
        bool has_desc = false;
        desc_of_object(agent, get(agent, a(2)), &has_desc, &desc);
      }
      Ans s = d.define(a(0), a(1), desc);
      if (s.c == GLECMA_DONE && !s.b) {
        s = d.throw_type_error("Cannot redefine property");
      }
      return d.answer(out, s, Kind::Bool, failure);
    }
    case GLECMA_ROUTINE_DELETE_PROPERTY_OR_THROW: {
      Ans s = d.del(a(0), a(1));
      if (s.c == GLECMA_DONE && !s.b) {
        s = d.throw_type_error("Cannot delete property");
      }
      return d.answer(out, s, Kind::Bool, failure);
    }
    case GLECMA_ROUTINE_HAS_OWN_PROPERTY: {
      Ans c = d.gop(a(0), a(1));
      c.b = c.found;
      return d.answer(out, c, Kind::Bool, failure);
    }
    case GLECMA_ROUTINE_SET_INTEGRITY_LEVEL:
    case GLECMA_ROUTINE_SET_INTEGRITY_LEVEL_KEYS: {
      if (id == GLECMA_ROUTINE_SET_INTEGRITY_LEVEL) {
        Ans p = d.prevent(a(0));
        if (p.c != GLECMA_DONE || !p.b) {
          return d.answer(out, p, Kind::Bool, failure);
        }
      }
      Ans k = d.keys(a(0));
      if (k.c != GLECMA_DONE) {
        return d.answer(out, k, Kind::Bool, failure);
      }
      return d.answer(out, d.integrity_set_at(a(0), level(1), k.v, 0, GLECMA_INTEGRITY_STEP_READ), Kind::Bool,
          failure);
    }
    case GLECMA_ROUTINE_SET_INTEGRITY_LEVEL_AT:
      return d.answer(out, d.integrity_set_at(a(0), level(1), a(2), u32(3), u32(4)), Kind::Bool, failure);
    case GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL:
    case GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL_KEYS: {
      if (id == GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL) {
        Ans e = d.ext(a(0));
        if (e.c != GLECMA_DONE || e.b) {
          e.b = false;
          return d.answer(out, e, Kind::Bool, failure);
        }
      }
      Ans k = d.keys(a(0));
      if (k.c != GLECMA_DONE) {
        return d.answer(out, k, Kind::Bool, failure);
      }
      return d.answer(out, d.integrity_test_at(a(0), level(1), k.v, 0), Kind::Bool, failure);
    }
    case GLECMA_ROUTINE_TEST_INTEGRITY_LEVEL_AT:
      return d.answer(out, d.integrity_test_at(a(0), level(1), a(2), u32(3)), Kind::Bool, failure);
    case GLECMA_ROUTINE_ENV_OP: {
      Kind kind = Kind::Bool;
      Ans r = env_op_perform(d, a(0), static_cast<int>(u32(1)), a(2), a(3), get(agent, a(4)) == GLECMA_TRUE, u32(5),
          a(6), &kind);
      return d.answer(out, r, kind, failure);
    }
    default:
      ADD_FAILURE() << "a routine native the driver does not know: " << id;
      (void)failure;
      return GLECMA_ERR_INVALID;
  }
}

/* ---- The exotic type ---------------------------------------------------------------------------- */

// The calls an exotic entry delegates are to these natives, which run the
// Ordinary method on the object (this) and perform what it delegates.
inline GLECMA_Result driver_exotic_native(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle self,
    GLECMA_Handle args, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  Driver & d = *current_driver();
  int m = d.exotic_of(get(agent, callee));
  auto a = [&](uint32_t i) { return arg(agent, args, i); };
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  switch (m) {
    case X_GPO:
      EXPECT_EQ(glecma_ordinary_get_prototype_of(agent, self, &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Value), Kind::Value, failure);
    case X_SPO:
      EXPECT_EQ(glecma_ordinary_set_prototype_of(agent, self, a(0), &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Bool), Kind::Bool, failure);
    case X_EXT:
      EXPECT_EQ(glecma_ordinary_is_extensible(agent, self, &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Bool), Kind::Bool, failure);
    case X_PREVENT:
      EXPECT_EQ(glecma_ordinary_prevent_extensions(agent, self, &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Bool), Kind::Bool, failure);
    case X_GOP: {
      GLECMA_PropertyDescriptor desc{};
      EXPECT_EQ(glecma_ordinary_get_own_property(agent, self, a(0), &desc, &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Desc, &desc), Kind::Desc, failure);
    }
    case X_DEFINE: {
      GLECMA_PropertyDescriptor desc{};
      bool has = false;
      desc_of_object(agent, get(agent, a(1)), &has, &desc);
      EXPECT_EQ(glecma_ordinary_define_own_property(agent, self, a(0), &desc, &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Bool), Kind::Bool, failure);
    }
    case X_HAS:
      EXPECT_EQ(glecma_ordinary_has_property(agent, self, a(0), &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Bool), Kind::Bool, failure);
    case X_GET:
      EXPECT_EQ(glecma_ordinary_get(agent, self, a(0), a(1), &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Value), Kind::Value, failure);
    case X_SET:
      EXPECT_EQ(glecma_ordinary_set(agent, self, a(0), a(1), a(2), &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Bool), Kind::Bool, failure);
    case X_DELETE:
      EXPECT_EQ(glecma_ordinary_delete_property(agent, self, a(0), &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Bool), Kind::Bool, failure);
    case X_KEYS:
      EXPECT_EQ(glecma_ordinary_own_property_keys(agent, self, &o, nullptr), GLECMA_OK);
      return d.answer(out, d.finish(o, Kind::Value), Kind::Value, failure);
    case X_CALL: {
      Ans r;
      r.v = a(0); // the exotic's [[Call]] answers its this value
      return d.answer(out, r, Kind::Value, failure);
    }
    case X_CONSTRUCT: {
      Ans r;
      r.v = a(1); // and its [[Construct]], the new target
      return d.answer(out, r, Kind::Value, failure);
    }
    default:
      ADD_FAILURE() << "an exotic native the driver does not know";
      (void)failure;
      return GLECMA_ERR_INVALID;
  }
}

// Each exotic entry: counted, then thrown, delegated or answered in C as the
// masks say.
inline bool exotic_throws(int m) {
  Driver & d = *current_driver();
  d.exotic_entries[m]++;
  return (d.throw_mask & (1u << m)) != 0;
}
inline bool exotic_delegates(int m) {
  return (current_driver()->delegate_mask & (1u << m)) != 0;
}
inline GLECMA_Handle exotic_callee(int m) {
  return current_driver()->exotic_fn[m];
}

inline GLECMA_Result x_gpo(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Outcome * out, GLECMA_Failure * f) {
  if (exotic_throws(X_GPO)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_GPO)) {
    return glecma_delegate_call(agent, out, exotic_callee(X_GPO), o, 0, nullptr, f);
  }
  if (current_driver()->lie == 5) {
    return glecma_done_value(agent, out, get(agent, new_object(agent)), f);
  }
  return glecma_ordinary_get_prototype_of(agent, o, out, f);
}
inline GLECMA_Result x_spo(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle p, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  if (exotic_throws(X_SPO)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_SPO)) {
    return glecma_delegate_call(agent, out, exotic_callee(X_SPO), o, 1, &p, f);
  }
  return glecma_ordinary_set_prototype_of(agent, o, p, out, f);
}
inline GLECMA_Result x_ext(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Outcome * out, GLECMA_Failure * f) {
  if (exotic_throws(X_EXT)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_EXT)) {
    return glecma_delegate_call(agent, out, exotic_callee(X_EXT), o, 0, nullptr, f);
  }
  if (current_driver()->lie == 2) {
    return glecma_done_boolean(out, true, f);
  }
  return glecma_ordinary_is_extensible(agent, o, out, f);
}
inline GLECMA_Result x_prevent(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Outcome * out, GLECMA_Failure * f) {
  if (exotic_throws(X_PREVENT)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_PREVENT)) {
    return glecma_delegate_call(agent, out, exotic_callee(X_PREVENT), o, 0, nullptr, f);
  }
  return glecma_ordinary_prevent_extensions(agent, o, out, f);
}
inline GLECMA_Result x_gop(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k, GLECMA_PropertyDescriptor * desc,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  if (exotic_throws(X_GOP)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_GOP)) {
    return glecma_delegate_call(agent, out, exotic_callee(X_GOP), o, 1, &k, f);
  }
  if (current_driver()->lie == 1) {
    // A planted liar: every property reported absent.
    EXPECT_EQ(glecma_desc_prepare(agent, desc, nullptr), GLECMA_OK);
    return glecma_done_boolean(out, false, f);
  }
  return glecma_ordinary_get_own_property(agent, o, k, desc, out, f);
}
inline GLECMA_Result x_define(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * f) {
  if (exotic_throws(X_DEFINE)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_DEFINE)) {
    GLECMA_Result r = glecma_scope_open(agent, f);
    if (r != GLECMA_OK) {
      return r;
    }
    GLECMA_Handle object = GLECMA_NO_HANDLE;
    r = glecma_from_property_descriptor(agent, desc, GLECMA_NO_HANDLE, &object, f);
    if (r == GLECMA_OK) {
      GLECMA_Handle args[2] = {k, object};
      r = glecma_delegate_call(agent, out, exotic_callee(X_DEFINE), o, 2, args, f);
    }
    (void)glecma_scope_close(agent);
    return r;
  }
  return glecma_ordinary_define_own_property(agent, o, k, desc, out, f);
}
inline GLECMA_Result x_has(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  if (exotic_throws(X_HAS)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_HAS)) {
    return glecma_delegate_call(agent, out, exotic_callee(X_HAS), o, 1, &k, f);
  }
  return glecma_ordinary_has_property(agent, o, k, out, f);
}
inline GLECMA_Result x_get(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle r,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  if (exotic_throws(X_GET)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (current_driver()->routine_get) {
    GLECMA_Handle handles[3] = {o, k, r};
    return glecma_delegate_routine(agent, out, GLECMA_ROUTINE_ORDINARY_GET, 3, handles, nullptr, f);
  }
  if (exotic_delegates(X_GET)) {
    GLECMA_Handle args[2] = {k, r};
    return glecma_delegate_call(agent, out, exotic_callee(X_GET), o, 2, args, f);
  }
  return glecma_ordinary_get(agent, o, k, r, out, f);
}
inline GLECMA_Result x_set(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Handle v, GLECMA_Handle r,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  if (exotic_throws(X_SET)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_SET)) {
    GLECMA_Handle args[3] = {k, v, r};
    return glecma_delegate_call(agent, out, exotic_callee(X_SET), o, 3, args, f);
  }
  return glecma_ordinary_set(agent, o, k, v, r, out, f);
}
inline GLECMA_Result x_delete(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Handle k, GLECMA_Outcome * out,
    GLECMA_Failure * f) {
  if (exotic_throws(X_DELETE)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_DELETE)) {
    return glecma_delegate_call(agent, out, exotic_callee(X_DELETE), o, 1, &k, f);
  }
  return glecma_ordinary_delete_property(agent, o, k, out, f);
}
inline GLECMA_Result x_keys(GLECMA_Agent * agent, GLECMA_Handle o, GLECMA_Outcome * out, GLECMA_Failure * f) {
  if (exotic_throws(X_KEYS)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_KEYS)) {
    return glecma_delegate_call(agent, out, exotic_callee(X_KEYS), o, 0, nullptr, f);
  }
  GLECMA_Result r = glecma_ordinary_own_property_keys(agent, o, out, f);
  if (r == GLECMA_OK && current_driver()->lie == 3) {
    GLECMA_Handle twice = GLECMA_NO_HANDLE;
    uint32_t n = list_length(agent, out->value);
    EXPECT_EQ(glecma_slots_resize(agent, out->value, 2u * n, &twice, nullptr), GLECMA_OK);
    for (uint32_t i = 0; i < n; i++) {
      EXPECT_EQ(glecma_slots_set(agent, twice, n + i, get(agent, arg(agent, out->value, i))), GLECMA_OK);
    }
    return glecma_done_value(agent, out, get(agent, twice), f);
  }
  if (r == GLECMA_OK && current_driver()->lie == 4) {
    GLECMA_Handle more = GLECMA_NO_HANDLE, gained = GLECMA_NO_HANDLE;
    uint32_t n = list_length(agent, out->value);
    EXPECT_EQ(glecma_slots_resize(agent, out->value, n + 1u, &more, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_key_from_latin1(agent, reinterpret_cast<const uint8_t *>("gained"), 6, &gained, nullptr),
        GLECMA_OK);
    EXPECT_EQ(glecma_slots_set(agent, more, n, get(agent, gained)), GLECMA_OK);
    return glecma_done_value(agent, out, get(agent, more), f);
  }
  return r;
}
inline GLECMA_Result x_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle self, GLECMA_Handle args,
    GLECMA_Outcome * out, GLECMA_Failure * f) {
  if (exotic_throws(X_CALL)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_CALL)) {
    GLECMA_Handle a[2] = {self, args};
    return glecma_delegate_call(agent, out, exotic_callee(X_CALL), callee, 2, a, f);
  }
  return glecma_done_value(agent, out, get(agent, self), f);
}
inline GLECMA_Result x_construct(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle args,
    GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * f) {
  if (exotic_throws(X_CONSTRUCT)) {
    return glecma_throw_type_error(agent, out, "the exotic object throws", f);
  }
  if (exotic_delegates(X_CONSTRUCT)) {
    GLECMA_Handle a[2] = {args, new_target};
    return glecma_delegate_call(agent, out, exotic_callee(X_CONSTRUCT), callee, 2, a, f);
  }
  return glecma_done_value(agent, out, get(agent, new_target), f);
}

inline const GLECMA_ObjectMethods * exotic_methods() {
  static GLECMA_ObjectMethods table = [] {
    GLECMA_ObjectMethods t{};
    t.size = sizeof(GLECMA_ObjectMethods);
    t.get_prototype_of = x_gpo;
    t.set_prototype_of = x_spo;
    t.is_extensible = x_ext;
    t.prevent_extensions = x_prevent;
    t.get_own_property = x_gop;
    t.define_own_property = x_define;
    t.has_property = x_has;
    t.get = x_get;
    t.set = x_set;
    t.delete_property = x_delete;
    t.own_property_keys = x_keys;
    t.call = x_call;
    t.construct = x_construct;
    EXPECT_EQ(glecma_methods_fill(&t), GLECMA_OK);
    return t;
  }();
  return &table;
}

inline Driver::Driver(GLECMA_Agent * a) : agent(a) {
  current_driver() = this;
  for (int i = 1; i < GLECMA_ROUTINE_COUNT; i++) {
    routine_entries[i] = GLECMA_Native{sizeof(GLECMA_Native), routine_row(static_cast<uint32_t>(i)) != nullptr
                                                                   ? routine_row(static_cast<uint32_t>(i))->arity
                                                                   : 0u,
        glecma_routine_name(static_cast<uint32_t>(i)), driver_routine};
    EXPECT_EQ(glecma_native_function_new(agent, &routine_entries[i], GLECMA_NO_HANDLE, &routine_fn[i], nullptr),
        GLECMA_OK);
  }
  for (int i = 0; i < X_COUNT; i++) {
    exotic_entries_native[i] = GLECMA_Native{sizeof(GLECMA_Native), 0u, exotic_name(i), driver_exotic_native};
    EXPECT_EQ(glecma_native_function_new(agent, &exotic_entries_native[i], GLECMA_NO_HANDLE, &exotic_fn[i], nullptr),
        GLECMA_OK);
  }
  GLECMA_ObjectTypeIdentity identity{0, 0, "lang-ecmascript test exotic", 1};
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  EXPECT_EQ(glecma_object_type_register_methods(agent, &identity, exotic_methods(), &exotic_type, &f), GLECMA_OK)
      << (f.message ? f.message : "");
}

// A test native: answers the sum of its this value (an int32 or undefined)
// and its first argument, and counts its calls; for a getter or setter.
inline uint64_t & native_calls() {
  static uint64_t n = 0;
  return n;
}
inline GLECMA_Result counting_native(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle self,
    GLECMA_Handle args, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  native_calls()++;
  GLECMA_Value first = get(agent, arg(agent, args, 0));
  int32_t x = glecma_value_is_int32(first) ? glecma_value_int32(first) : 1000;
  GLECMA_Value s = get(agent, self);
  (void)s;
  return glecma_done_value(agent, out, glecma_number_from_int32(x + static_cast<int32_t>(list_length(agent, args))),
      failure);
}

}  // namespace glecma_test

#endif  // GHOTI_IO_GLECMA_TESTS_DRIVER_H
