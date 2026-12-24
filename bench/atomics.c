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

/* The round trip of two agents that wait for each other in shared memory: one stores and notifies, the other wakes, stores and
 * notifies back. Each agent has a thread, and nothing else is measured than what a script sees. (The operations of one agent
 * are in builtins.c.)
 *
 *   atomics          the figures
 *   atomics --smoke  a few rounds, once
 */

#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "measure.h"

#include "agent/agent.h"
#include "buffer/block.h"
#include "compile/compile.h"
#include "interp/interp.h"
#include "key/key.h"
#include "object/buffer_object.h"
#include "object/object.h"
#include "realm/realm.h"
#include "unit/records.h"
#include "unit/unit.h"
#include "value/value.h"

#include <ghoti.io/cutil/thread.h>
#include <ghoti.io/runtime-core/b/region.h>
#include <ghoti.io/runtime-core/b/run.h>

/* `me` is 0 or 1. A blocked agent and one that waits by promises play the same game. */
static const char * const blocking =
    "(function () { var t = new Int32Array(s), other = 1 - me, r, seen; for (r = 1; r <= rounds; r++) {"
    " if (me === 0) { Atomics.store(t, 0, r); Atomics.notify(t, 0); }"
    " while ((seen = Atomics.load(t, other)) !== r) Atomics.wait(t, other, seen);"
    " if (me === 1) { Atomics.store(t, 1, r); Atomics.notify(t, 1); } } })();";
static const char * const promised =
    "(async function () { var t = new Int32Array(s), other = 1 - me, r, seen, w; for (r = 1; r <= rounds; r++) {"
    " if (me === 0) { Atomics.store(t, 0, r); Atomics.notify(t, 0); }"
    " while ((seen = Atomics.load(t, other)) !== r) { w = Atomics.waitAsync(t, other, seen); if (w.async) await w.value; }"
    " if (me === 1) { Atomics.store(t, 1, r); Atomics.notify(t, 1); } } })(); 0;";

typedef struct {
  GRCORE_Group * group;
  GRCORE_Region * region;
  const char * text;
  int me;
  int rounds;
  double ns; // what its run took
} Player;

static void put(GLECMA_Agent * agent, GLECMA_Handle global, const char * name, GLECMA_Handle value) {
  GLECMA_Handle key = GLECMA_NO_HANDLE;
  GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
  d.fields = GLECMA_DESC_VALUE;
  d.value = value;
  bool ok = false;
  if (glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &key, NULL) != GLECMA_OK ||
      glecma_object_define_own_property(agent, global, key, &d, &ok, NULL) != GLECMA_OK || !ok) {
    measure_setup_failed("a global");
  }
}

static GCU_THREAD_FUNC_RETURN_T GCU_THREAD_FUNC_CALLING_CONVENTION play(GCU_THREAD_FUNC_ARG_T arg) {
  Player * p = arg;
  GRCORE_Options * o = NULL;
  GRCORE_Context * ctx = NULL;
  GRHEAP_Options * h = NULL;
  GRHEAP_Heap * heap = NULL;
  GLECMA_Agent * agent = NULL;
  if (grcore_options_create(NULL, &o) != GRCORE_OK || grcore_options_set_capabilities(o, GRCORE_CAPABILITIES_ALL) != GRCORE_OK ||
      grcore_context_create(p->group, o, &ctx) != GRCORE_OK || grheap_options_create(NULL, &h) != GRHEAP_OK ||
      grheap_heap_create(ctx, h, &heap) != GRHEAP_OK || glecma_agent_attach(ctx, NULL, &agent) != GLECMA_OK ||
      glecma_scope_open(agent, NULL) != GLECMA_OK) {
    measure_setup_failed("an agent");
  }
  grcore_options_destroy(o);
  grheap_options_destroy(h);
  GLECMA_Source * source = NULL;
  GLECMA_Tree * tree = NULL;
  GLECMA_Unit * unit = NULL;
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, record = GLECMA_NO_HANDLE, global = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE,
                buffer = GLECMA_NO_HANDLE, number = GLECMA_NO_HANDLE;
  GLECMA_DataBlock * block = NULL;
  if (glecma_source_create_utf8(p->text, strlen(p->text), NULL, NULL, NULL, &source) != GLECMA_OK ||
      glecma_parse(source, &options, NULL, NULL, &tree) != GLECMA_OK ||
      glecma_compile_mode(tree, GLECMA_COMPILE_LAZY, NULL, NULL, NULL, NULL, &unit) != GLECMA_OK ||
      glecma_realm_create(agent, GLECMA_REALM_HOST_HELD, NULL, &realm, NULL) != GLECMA_OK ||
      glecma_realm_set_current(agent, realm, NULL) != GLECMA_OK || glecma_realm_global_object(agent, realm, &global, NULL) != GLECMA_OK ||
      glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_SHARED_ARRAY_BUFFER_PROTOTYPE, &proto, NULL, NULL) != GLECMA_OK ||
      glecma_shared_block_of(agent, p->region, &block, NULL) != GLECMA_BLOCK_DONE ||
      glecma_shared_buffer_of_block(agent, proto, block, GLECMA_BLOCK_FIXED, &buffer, NULL) != GLECMA_OK) {
    measure_setup_failed("a script and its buffer");
  }
  put(agent, global, "s", buffer);
  (void)glecma_handle_new(agent, glecma_number_from_int32(p->me), &number, NULL);
  put(agent, global, "me", number);
  (void)glecma_handle_new(agent, glecma_number_from_int32(p->rounds), &number, NULL);
  put(agent, global, "rounds", number);
  if (glecma_unit_record_bind(agent, realm, unit->identity, unit->ordinal, &record, NULL) != GLECMA_OK ||
      glecma_unit_record_install(agent, record, unit, NULL) != GLECMA_OK || glecma_interp_setup(agent, NULL) != GLECMA_OK ||
      glecma_run_prepare_script(agent, record, GLECMA_NO_HANDLE, NULL) != GLECMA_OK) {
    measure_setup_failed("a script's record");
  }
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  const double start = measure_now_ns();
  GRCORE_Result r = grcore_run(ctx, glecma_agent_entry, agent, &outcome);
  GLECMA_Pump pump = {agent, false, INT64_MAX, GLECMA_PUMP_IDLE};
  if (r == GRCORE_OK && glecma_pump_prepare(agent, NULL) == GLECMA_OK) {
    r = grcore_run(ctx, glecma_agent_pump, &pump, &outcome);
  }
  p->ns = measure_now_ns() - start;
  if (r != GRCORE_OK || outcome != GRCORE_OUTCOME_FINISHED) {
    measure_setup_failed("a player's run");
  }
  glecma_unit_release(unit);
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  (void)glecma_scope_close(agent);
  (void)grcore_context_destroy(ctx);
  return 0;
}

static void report(const char * label, const char * text, int rounds, int repeats) {
  double ns[MEASURE_REPEATS];
  for (int i = 0; i < repeats; i++) {
    GRCORE_Group * group = NULL;
    GRCORE_Region * region = NULL;
    if (grcore_group_create(NULL, NULL, &group) != GRCORE_OK || grcore_region_create(group, 8, 8, &region) != GRCORE_OK) {
      measure_setup_failed("a region");
    }
    Player players[2] = {{group, region, text, 0, rounds, 0}, {group, region, text, 1, rounds, 0}};
    GCU_Thread peer;
    if (gcu_thread_create(&peer, play, &players[1]) != 0) {
      measure_setup_failed("a thread");
    }
    (void)play(&players[0]);
    (void)gcu_thread_join(peer);
    ns[i] = players[0].ns;
    grcore_region_release(region);
    (void)grcore_group_destroy(group);
  }
  const MeasureFigure f = measure_figure(ns, repeats, (double)rounds);
  printf("%-52s %8.1f ns a round trip (median %.1f, spread %.1f%%)\n", label, f.best, f.median, f.spread);
}

int main(int argc, char ** argv) {
  bool smoke = false;
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--smoke") != 0) {
      fprintf(stderr, "atomics: unknown argument '%s'\n", argv[i]);
      return 2;
    }
    smoke = true;
  }
  const int repeats = smoke ? 1 : MEASURE_REPEATS, rounds = smoke ? 100 : 100000;
  printf("lang-ecmascript %s, two agents that wait for each other, %s run\n", glecma_version_string(), smoke ? "smoke" : "full");
  double cal[MEASURE_REPEATS];
  uint64_t sink = 0;
  const uint64_t steps = smoke ? 1000000ull : 200000000ull;
  for (int r = 0; r < repeats; r++) {
    sink ^= measure_calibration(steps, &cal[r]);
  }
  const MeasureFigure fc = measure_figure(cal, repeats, (double)steps);
  printf("calibration-xorshift best %.2f ns/step  median %.2f  spread %.1f%%\n", fc.best, fc.median, fc.spread);
  report("store and notify, wait", blocking, rounds, repeats);
  report("store and notify, waitAsync", promised, rounds, repeats);
  printf("(sink %llx)\n", (unsigned long long)sink);
  return 0;
}
