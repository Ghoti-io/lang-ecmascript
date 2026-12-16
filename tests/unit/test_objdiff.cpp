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

// The object model against a reference model: generated sequences of the
// essential internal methods of clause 10.1 on a pool of objects, each run
// on the engine and on a model that is an ordered list of properties per
// object written straight from the clauses, with the whole state compared
// after every operation. Every sequence runs under each set of thresholds
// (the measured defaults, every object a dictionary, a fan-out of one, no
// inline slots, eight), so that both forms, and the moves between them, run
// every sequence; and under each set of element thresholds (the defaults,
// every element in a map, vectors to 1024), so that the element forms and
// the moves between them do too. The keys include the array indices at the
// edge of the range (2^32 - 2) and the integer indices past it (2^32 - 1,
// 2^53 - 1), which are named properties. The model's lazy property is a data
// property whose value is made on the touches the clauses say read it; the
// engine's must be indistinguishable from it.

#include "../objdiff.h"

using namespace glecma_test;
using namespace glecma_objdiff;

namespace {

void run_sequences(int sequences, int steps) {
  for (const Setting & s : settings) {
    uint32_t forms_seen = 0;
    for (int seq = 0; seq < sequences; seq++) {
      World w;
      Scope scope(w.agent);
      Engine e(w);
      const int objects = 6;
      setup_world(w, s, e, objects, nullptr, 0);
      if (::testing::Test::HasFailure()) {
        FAIL() << s.name << ": setup";
      }
      Run run(e, 20261209u + static_cast<uint32_t>(seq) * 7919u, objects);
      make_pool(w, e, run, objects);
      for (int i = 0; i < steps; i++) {
        run.step();
        run.compare_all();
        if (::testing::Test::HasFailure()) {
          FAIL() << s.name << ", sequence " << seq << ", step " << i << ": " << run.trace.str();
        }
      }
      forms_seen |= run.forms_seen;
    }
    // Every form the setting allows was reached, so each was compared.
    uint32_t vectors = (1u << GLECMA_ELEMENTS_PACKED) | (1u << GLECMA_ELEMENTS_HOLEY);
    uint32_t want = (1u << GLECMA_ELEMENTS_NONE) | (1u << GLECMA_ELEMENTS_SPARSE) | (s.dense_min == 0 ? 0u : vectors);
    if (!tortured()) { // a tortured run is too short to promise every form
      EXPECT_EQ(forms_seen, want) << s.name;
    }
  }
}

}  // namespace

TEST(ObjectDifferential, GeneratedSequencesAgreeWithTheModelUnderEveryThreshold) {
  if (tortured()) {
    run_sequences(2, 60);
  } else {
    run_sequences(40, 400);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
