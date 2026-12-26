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

// A machine that compiles and runs source text: a world, a realm, and the completion value of each script. Shared by the
// suites that run programs (test_run, test_builtin_fast, test_builtin_pause).

#ifndef GHOTI_IO_GLECMA_TESTS_SCRIPT_MACHINE_H
#define GHOTI_IO_GLECMA_TESTS_SCRIPT_MACHINE_H

#include "agent_fixture.h"
#include "driver.h"
#include "frame_trace.h"
#include "parse_test_support.h"
#include <ghoti.io/lang-ecmascript/engine.h>

#include "agent/agent_internal.h"
#include "compile/compile.h"
#include "compile_mode.h"
#include "interp/interp.h"
#include "object/function.h"
#include "object/islots.h"
#include "interp/coroutine.h"
#include "realm/realm.h"
#include "string/str.h"
#include "unit/records.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/b/run.h>

#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace glecma_test {

using Identity = std::array<uint8_t, GLECMA_IDENTITY_SIZE>;

struct Ran {
  GRCORE_Result result = GRCORE_OK;
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  GLECMA_Value value = GLECMA_UNDEFINED;
  GLECMA_Value thrown = GLECMA_UNDEFINED;
  GLECMA_EngineReason reason = GLECMA_REASON_NONE;
  std::string text; // the value as text when it is a string, a number or a boolean
};

struct Machine {
  World w;
  Scope scope;
  GLECMA_Handle realm = GLECMA_NO_HANDLE;
  std::vector<GLECMA_Unit *> units;

  explicit Machine(const WorldConfig & c = WorldConfig()) : w(c), scope(w.agent) {
    EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_set_current(w.agent, realm, nullptr), GLECMA_OK);
  }
  // A world made from an image: the realm is the one the taker left in the persistent table, made current. The world's
  // config is one that does not attach an agent of its own.
  Machine(const GRHEAP_Image * image, GRHEAP_TypeResolver resolve, const WorldConfig & c)
      : w(c), scope((restore(w, image, resolve), w.agent)) {
    realm = hold(w.agent, glecma_agent_root(w.agent, GLECMA_ROOT_PERSISTENT_TABLE));
    EXPECT_EQ(glecma_realm_set_current(w.agent, realm, nullptr), GLECMA_OK);
  }
  static void restore(World & w, const GRHEAP_Image * image, GRHEAP_TypeResolver resolve) {
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    ASSERT_EQ(glecma_agent_attach_for_restore(w.ctx, &f, &w.agent), GLECMA_OK);
    GRHEAP_RestoreEnv env = GRHEAP_RESTORE_ENV_INIT(resolve, nullptr);
    GRHEAP_Result r = grheap_image_instantiate(w.heap, image, &env);
    if (r != GRHEAP_OK) {
      GRHEAP_ImageFailure why{};
      grheap_image_failure(w.heap, &why);
      ADD_FAILURE() << r << " " << (why.type ? why.type : "") << " " << (why.reason ? why.reason : "");
    }
    ASSERT_EQ(glecma_agent_settle_restored(w.agent, GLECMA_SEED_REDRAW, &f), GLECMA_OK);
  }
  ~Machine() {
    for (auto * u : units) {
      glecma_unit_release(u);
    }
  }

  static std::string Describe(GLECMA_Value v) {
    if (glecma_value_is_number(v)) {
      char b[64];
      double d = glecma_number_value(v);
      if (d == std::floor(d) && std::fabs(d) < 1e15) {
        std::snprintf(b, sizeof b, "%lld", static_cast<long long>(d));
      } else {
        std::snprintf(b, sizeof b, "%.17g", d);
      }
      return b;
    }
    if (glecma_value_is_string(v)) {
      std::string s;
      for (uint32_t i = 0; i < glecma_string_value_length(v); i++) {
        s += static_cast<char>(glecma_string_value_unit_at(v, i));
      }
      return s;
    }
    if (v == GLECMA_TRUE) return "true";
    if (v == GLECMA_FALSE) return "false";
    if (glecma_value_is_undefined(v)) return "undefined";
    if (glecma_value_is_null(v)) return "null";
    return "?";
  }

  // The kind of an error that ended a run, for a failure's message.
  std::string ThrownText(GLECMA_Value v) {
    GLECMA_ErrorKind kind = GLECMA_ERROR_PLAIN;
    if (glecma_error_kind(w.agent, v, &kind)) {
      std::string text = "error kind " + std::to_string(static_cast<int>(kind));
      GLECMA_Handle object = hold(w.agent, v), key = name_key(w.agent, "message");
      bool found = false;
      GLECMA_PropertyDescriptor d{};
      if (glecma_object_get_own_property(w.agent, object, key, &found, &d, nullptr) == GLECMA_OK && found &&
          d.value != GLECMA_NO_HANDLE) {
        text += ": " + Describe(get(w.agent, d.value));
      }
      return text;
    }
    return "a non-error " + Describe(v);
  }

  // Compiles and runs a script; the value is its completion value.
  // A fault kind and count refuse that allocation of the run, or with `fault_handles` that handle or scope; a pause for
  // memory is answered with the limit the world started with. A budget's refusal needs a budget: a world without one has
  // kFaultBudget for the run, which nothing but the fault meets.
  static constexpr uint64_t kFaultBudget = uint64_t{1} << 40;
  bool fault_handles = false;
  uint64_t pauses = 0;
  uint64_t fault_left = 0; // after a run with a fault: how many allocations (or handles) short of it the run ended, 0 when it fired
  bool keep_pending = false; // leave the uncaught exception in the agent for the test to read
  bool resume_pauses = true; // false: a paused run is returned as it is, and the machine is done with
  bool opaque_natives = false; // the programs call natives that run script, whose C frames a poll sees
  uint64_t room = UINT64_MAX; // the bytes the run may charge past what the prepared script holds, when not the maximum
  Ran Run(const std::string & source, bool strict = false, GLECMA_FaultKind fault = GLECMA_FAULT_NONE, uint64_t fault_at = 0) {
    Ran out;
    Parsed p = Parse(source, strict);
    EXPECT_EQ(p.result, GLECMA_OK) << source;
    GLECMA_Unit * unit = nullptr;
    GLECMA_Failure failure = {};
    failure.size = sizeof(failure);
    GLECMA_Result c = glecma_test_compile(p.tree, nullptr, nullptr, nullptr, &failure, &unit);
    EXPECT_EQ(c, GLECMA_OK) << source << " : " << failure.message;
    if (c != GLECMA_OK) {
      return out;
    }
    units.push_back(unit);
    GLECMA_Handle record = GLECMA_NO_HANDLE;
    Identity id{};
    std::memcpy(id.data(), unit->identity, id.size());
    EXPECT_EQ(glecma_unit_record_bind(w.agent, realm, id.data(), unit->ordinal, &record, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_unit_record_install(w.agent, record, unit, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_run_prepare_script(w.agent, record, GLECMA_NO_HANDLE, nullptr), GLECMA_OK);
    uint64_t limit = grcore_context_memory_limit(w.ctx);
    if (room != UINT64_MAX) {
      EXPECT_EQ(grcore_context_set_memory_bytes(w.ctx, grcore_context_memory_in_use(w.ctx) + room), GRCORE_OK);
    }
    const uint64_t raised = limit == GRCORE_UNLIMITED && fault == GLECMA_FAULT_BUDGET ? kFaultBudget : limit;
    if (fault == GLECMA_FAULT_BUDGET && grcore_context_memory_limit(w.ctx) == GRCORE_UNLIMITED) {
      EXPECT_EQ(grcore_context_set_memory_bytes(w.ctx, raised), GRCORE_OK);
    }
    if (fault_handles) {
      glecma_agent_set_handle_fault(w.agent, fault, fault_at);
    } else if (fault != GLECMA_FAULT_NONE) {
      EXPECT_EQ(glecma_agent_set_alloc_fault(w.agent, fault, fault_at), GLECMA_OK);
    }
    out.result = grcore_run(w.ctx, glecma_agent_entry, w.agent, &out.outcome);
    pauses = 0;
    while (resume_pauses && out.result == GRCORE_OK && out.outcome == GRCORE_OUTCOME_PAUSED) {
      pauses++;
      grcore_context_set_memory_bytes(w.ctx, raised);
      out.result = grcore_resume(w.ctx, &out.outcome);
    }
    if (fault != GLECMA_FAULT_NONE) {
      fault_left = fault_handles ? w.agent->fault.handles : w.agent->fault.countdown;
      (void)glecma_agent_set_alloc_fault(w.agent, GLECMA_FAULT_NONE, 0);
      glecma_agent_set_handle_fault(w.agent, GLECMA_FAULT_NONE, 0);
      if (raised != limit && out.outcome != GRCORE_OUTCOME_PAUSED) {
        EXPECT_EQ(grcore_context_set_memory_bytes(w.ctx, limit), GRCORE_OK);
      }
    }
    out.reason = glecma_interp_reason(w.agent);
    // The host-C-frame statistic: no poll of a program that calls no opaque native sees a declared C segment.
    if (!opaque_natives) {
      EXPECT_EQ(glecma_interp_stats(w.agent).max_c_segments, 0u) << source;
    }
    out.value = glecma_agent_root(w.agent, GLECMA_ROOT_RUN_RESULT);
    out.thrown = glecma_agent_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION);
    if (!keep_pending) {
      (void)glecma_agent_set_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION, GLECMA_UNDEFINED);
    }
    out.text = Describe(out.value);
    return out;
  }
};

// The completion value of `source` as text, with the run checked to have finished.
inline std::string Eval(Machine & m, const std::string & source, bool strict = false) {
  Ran r = m.Run(source, strict);
  EXPECT_EQ(r.result, GRCORE_OK) << source << (r.result == GRCORE_ERR_GUEST ? " threw: " + m.ThrownText(r.thrown) : "");
  EXPECT_EQ(r.outcome, GRCORE_OUTCOME_FINISHED) << source << " reason " << static_cast<int>(r.reason);
  return r.text;
}


}  // namespace glecma_test

#endif /* GHOTI_IO_GLECMA_TESTS_SCRIPT_MACHINE_H */
