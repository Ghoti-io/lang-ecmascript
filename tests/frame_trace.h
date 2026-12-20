// SPDX-License-Identifier: LGPL-3.0-only
//
// Copyright (C) 2026 Corey Pennycuff
//
// This file is part of Ghoti.io Lang-ecmascript.
//
// Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
// modify it under the terms of the GNU Lesser General Public License version 3
// as published by the Free Software Foundation.
//
// Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
// General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

/*
 * @file
 *
 * The frame-trace observer: an OBSERVE handler that, at every poll, records
 * each script frame on the stack and the live slots of its unit as the
 * verifier's liveness table says them (a dead slot may hold anything, so it
 * is never read). The words are compared raw, 64 bits at a time: a number, a
 * boolean, undefined and null are the same word in every run, so a plain run,
 * a torture run and a moving-stack run must record the same words; a
 * reference's address is not, so a reference contributes its tag only (the
 * object it names is checked by the program the test runs, which reads a
 * property through it).
 *
 * The handler allocates with the C library, never the context's allocator, so
 * it perturbs neither the budget nor the collector.
 */

#ifndef GLECMA_TESTS_FRAME_TRACE_H
#define GLECMA_TESTS_FRAME_TRACE_H

#include "agent/agent_internal.h"
#include "interp/interp.h"
#include "unit/frame.h"
#include "unit/unit.h"
#include "value/value.h"

#include <ghoti.io/runtime-core/a/continuation.h>
#include <ghoti.io/runtime-core/b/key.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/request.h>

#include <cstdint>
#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace glecma_test {

struct FrameTrace {
  // One poll: how many words it recorded and where they start in `words`.
  struct Poll {
    size_t first = 0;
    size_t count = 0;
  };
  std::vector<uint64_t> words;
  std::vector<Poll> polls;
  uint64_t frames_seen = 0;
  uint64_t slots_read = 0;
  uint64_t dead_slots_skipped = 0;
  uint32_t max_elided = 0;  // the most frames a tail call had dropped under any frame seen
  size_t max_frames = 0;    // the most stack frames at any poll
  // Planted instrument defects, for the gate that shows the observer fails: 1 reads every slot, live or not.
  int read_dead_too = 0;

  void add(uint64_t w) { words.push_back(w); }

  static uint64_t canonical(GLECMA_Value v) {
    if (glecma_value_is_reference(v)) {
      return glecma_value_tag(v) | (uint64_t{1} << 63);  // the tag only: an address is not the same twice
    }
    return v;
  }

  static void on_poll(GRCORE_Context * context, void * value, GRCORE_PollCall *) {
    auto * t = static_cast<FrameTrace *>(value);
    GRCORE_Stack * stack = grcore_context_stack(context);
    Poll p;
    p.first = t->words.size();
    GRCORE_FrameRef f = grcore_stack_top(stack);
    t->max_frames = std::max(t->max_frames, grcore_stack_frame_count(stack));
    for (size_t guard = grcore_stack_frame_count(stack); guard > 0; guard--) {
      GRCORE_FrameKind kind;
      if (grcore_stack_frame_kind(stack, f, &kind) != GRCORE_OK) {
        break;
      }
      size_t count = 0;
      uint64_t arguments = 0;
      if (kind == GRCORE_FRAME_GUEST && grcore_stack_slot_count(stack, f, &count) == GRCORE_OK &&
          count >= GLECMA_FRAME_HEADER_SLOTS &&
          grcore_stack_slot_get(stack, f, GLECMA_FRAME_ARGUMENTS, &arguments) == GRCORE_OK &&
          glecma_frame_kind(arguments) == GLECMA_FRAME_SCRIPT) {
        const uint64_t * s = grcore_stack_slots(stack, f);
        const GLECMA_Unit * unit = reinterpret_cast<const GLECMA_Unit *>(static_cast<uintptr_t>(s[GLECMA_FRAME_UNIT]));
        t->frames_seen++;
        t->max_elided = std::max(t->max_elided, glecma_frame_elided(arguments));
        t->add(0xF0A3F0A3u);  // a frame begins
        t->add(s[GLECMA_FRAME_NUMBER]);
        t->add(s[GLECMA_FRAME_OPERATION]);
        for (uint32_t h = 0; h < GLECMA_FRAME_OPERATION; h++) {
          t->add(canonical(s[h]));
        }
        std::vector<uint64_t> live(unit != nullptr ? unit->live_words : 0, 0);
        uint32_t offset = glecma_frame_operation_offset(s[GLECMA_FRAME_OPERATION]);
        bool have = unit != nullptr && glecma_unit_live_at(unit, offset, live.data());
        for (uint32_t i = 0; unit != nullptr && i < unit->slot_count && GLECMA_FRAME_HEADER_SLOTS + i < count; i++) {
          bool is_live = have && ((live[i / 64] >> (i % 64)) & 1u) != 0;
          if (!is_live && !t->read_dead_too) {
            t->dead_slots_skipped++;
            continue;
          }
          t->slots_read++;
          t->add(i);
          uint64_t w = s[GLECMA_FRAME_HEADER_SLOTS + i];
          t->add(unit->slot_types[i] == GLECMA_SLOT_RAW ? w : canonical(w));
        }
      } else {
        t->add(0xB0B0B0B0u);  // a record or a native frame: its place in the stack only
        t->add(static_cast<uint64_t>(kind));
      }
      GRCORE_FrameRef next = grcore_stack_caller(stack, f);
      if (next.offset == 0) {
        break;
      }
      f = next;
    }
    p.count = t->words.size() - p.first;
    t->polls.push_back(p);
  }

  // The first poll at which two traces differ, or -1 when they agree. A trace that ended early differs at
  // the poll it lacks.
  static long first_difference(const FrameTrace & a, const FrameTrace & b) {
    size_t n = std::min(a.polls.size(), b.polls.size());
    for (size_t i = 0; i < n; i++) {
      if (a.polls[i].count != b.polls[i].count) {
        return static_cast<long>(i);
      }
      for (size_t k = 0; k < a.polls[i].count; k++) {
        if (a.words[a.polls[i].first + k] != b.words[b.polls[i].first + k]) {
          return static_cast<long>(i);
        }
      }
    }
    return a.polls.size() == b.polls.size() ? -1 : static_cast<long>(n);
  }
};

inline const GRCORE_Key * frame_trace_key() {
  static const GRCORE_Key key = GRCORE_KEY_INIT("test frame trace", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_OBSERVE,
      nullptr, FrameTrace::on_poll, nullptr, nullptr, nullptr, nullptr);
  return &key;
}

// Registers the observer and leaves a request pending so that every poll takes the slow path, where the
// handlers run (and a collection may happen).
inline GLECMA_Result frame_trace_attach(GLECMA_Agent * agent, FrameTrace * t) {
  GRCORE_RequestKind kind;
  GRCORE_Port * port = nullptr;
  GLECMA_Result r = glecma_interp_setup(agent, nullptr);
  if (r != GLECMA_OK) {
    return r;
  }
  GRCORE_Context * ctx = agent->context;
  if (grcore_context_request_kind(ctx, frame_trace_key(), &kind) != GRCORE_OK ||
      grcore_context_port(ctx, &port) != GRCORE_OK ||
      grcore_context_register(ctx, frame_trace_key(), t) != GRCORE_OK) {
    return GLECMA_ERR_INTERNAL;
  }
  (void)grcore_port_post(port, kind);
  grcore_port_release(port);
  return GLECMA_OK;
}

}  // namespace glecma_test

#endif
