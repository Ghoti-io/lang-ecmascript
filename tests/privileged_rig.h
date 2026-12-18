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

/**
 * @file
 *
 * A rig for privileged units: an agent with a realm, and a way to seal a hand-assembled unit as the built-in image
 * would (the only origin that may hold the privileged set), install it and run it.
 */

#ifndef GHOTI_IO_GLECMA_TESTS_PRIVILEGED_RIG_H
#define GHOTI_IO_GLECMA_TESTS_PRIVILEGED_RIG_H

#include "agent_fixture.h"
#include "unit_assembler.h"

#include "agent/agent_internal.h"
#include "interp/interp.h"
#include "realm/realm.h"
#include "unit/frame.h"
#include "unit/records.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <gtest/gtest.h>

#include <vector>

namespace glecma_test {

struct PrivRig {
  World w;
  Scope scope;
  GLECMA_Handle realm = GLECMA_NO_HANDLE;

  explicit PrivRig(const WorldConfig & c = WorldConfig()) : w(c), scope(w.agent) {
    EXPECT_EQ(glecma_realm_create(w.agent, GLECMA_REALM_HOST_HELD, nullptr, &realm, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_realm_set_current(w.agent, realm, nullptr), GLECMA_OK);
  }

  // Seals `s` as a privileged built-in unit and installs it; returns its record.
  GLECMA_Handle install(Asm & s, uint32_t visibility = GLECMA_VISIBILITY_PRIVATE_HELPER) {
    s.u->privileged = 1;
    s.u->visibility = visibility;
    EXPECT_EQ(glecma_unit_add_set(s.u, GLECMA_SET_PRIVILEGED, GLECMA_PRIVILEGED_VERSION), GLECMA_OK);
    EXPECT_EQ(s.seal(GLECMA_ORIGIN_IMAGE), GLECMA_OK) << glecma_verify_rule_name(s.error.rule);
    GLECMA_Handle record = GLECMA_NO_HANDLE;
    EXPECT_EQ(glecma_unit_record_bind(w.agent, realm, s.u->identity, s.u->ordinal, &record, nullptr), GLECMA_OK);
    EXPECT_EQ(glecma_unit_record_install(w.agent, record, s.u, nullptr), GLECMA_OK);
    return record;
  }

  GRCORE_Result run(GLECMA_Handle record, GRCORE_Outcome * outcome, GLECMA_Handle this_value = GLECMA_NO_HANDLE) {
    EXPECT_EQ(glecma_run_prepare_script(w.agent, record, this_value, nullptr), GLECMA_OK);
    return grcore_run(w.ctx, glecma_agent_entry, w.agent, outcome);
  }
  GLECMA_Value result() const {
    return glecma_agent_root(w.agent, GLECMA_ROOT_RUN_RESULT);
  }
  GLECMA_Value pending() const {
    return glecma_agent_root(w.agent, GLECMA_ROOT_PENDING_EXCEPTION);
  }
};

}  // namespace glecma_test

#endif
