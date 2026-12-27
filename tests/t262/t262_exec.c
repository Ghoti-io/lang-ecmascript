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
 * The test262 execution host (tools/check-test262.py `execute` runs it). Test-only code: it is not part of the library
 * and reaches the engine only through the mechanisms of execution-model.md: a run of the engine's entry function
 * under `grcore_run`, the uncaught exception in the agent's keyed slot, and the job queue.
 *
 * Reads one line per (file, mode) pair on standard input, tab separated:
 *
 *   mode  path  includes  flags  negative
 *
 * `includes` is a comma separated list of harness file paths (assert.js and sta.js first unless the pair is raw),
 * `flags` a comma separated list of test262 flags (`async`, `raw`, ...), `negative` `none`, `parse:SyntaxError`,
 * `runtime:<Type>` or `resolution:<Type>`. It answers one line per pair:
 *
 *   PASS
 *   PENDING <cause>   the pair needs what is not built: never a pass, never an ordinary failure
 *   FAIL <detail>
 *
 * The pair's script is the harness files and the test concatenated (as test262's own harness runs them), in a fresh
 * world and a fresh realm. `GLECMA_TEST_COMPILE_MODE=eager` compiles every function with the script; the default
 * compiles each on its first call. `--torture` runs the collector at every allocation of the heap.
 * `GLECMA_TEST_PAUSE_EVERY=N` makes the run pause at every Nth poll and resume at once, so a poll that falls inside a
 * getter, a coercion, an iterator step or a callback passed to a built-in is paused at and the answer must not change.
 *
 * The host's `$262` (INTERPRETING.md; the members the command-line host of the public API will have): `createRealm`,
 * `evalScript`, `gc`, `global`, `detachArrayBuffer` and `IsHTMLDDA`, a callable object with the [[IsHTMLDDA]] slot of Annex B.3.6 whose call answers null; and `agent` (t262_agents.h), whose agents
 * run on threads of their own. A pair that waits for two minutes, or whose agents take as long, is ended (`GLECMA_TEST_PAIR_SECONDS` says otherwise).
 * `--extensions off` (the default) makes every realm without the extensions of src/realm/extensions.def, the
 * edition score; `--extensions on` leaves them on, the default-on run printed beside it.
 */

#define _POSIX_C_SOURCE 200809L

#include <ghoti.io/chron/clock.h>
#include <ghoti.io/chron/zone.h>
#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "agent/agent.h"
#include "bigint/bigint.h"
#include "buffer/block.h"
#include "compile/compile.h"
#include "heap/heap.h"
#include "interp/convert.h"
#include "interp/interp.h"
#include "interp/jobs.h"
#include "key/key.h"
#include "object/buffer_object.h"
#include "object/function.h"
#include "object/host.h"
#include "object/islots.h"
#include "object/methods.h"
#include "object/object.h"
#include "realm/realm.h"
#include "string/str.h"
#include "unit/records.h"
#include "unit/unit.h"

#include <ghoti.io/cutil/clock.h>
#include <ghoti.io/cutil/cond.h>
#include <ghoti.io/cutil/mutex.h>
#include <ghoti.io/cutil/thread.h>
#include <ghoti.io/runtime-core/a/stack.h>
#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/options.h>
#include <ghoti.io/runtime-core/b/key.h>
#include <ghoti.io/runtime-core/b/poll.h>
#include <ghoti.io/runtime-core/b/region.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-core/b/run.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/options.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static bool torture = false;
// The extensions the realms of a run have on: none (the edition score), or all of them (the default-on run).
static bool extensions_on = false;
// The zone every realm of the run is given (--time-zone, from the embedded database), for the differential of Date.
static const GCHRON_Zone * time_zone = NULL;

typedef struct Cluster Cluster;

#define MAX_TIMERS 64

typedef struct {
  GRCORE_Group * group; // the pair's own world alone has it to destroy
  GRCORE_Context * ctx;
  GRHEAP_Heap * heap;
  GLECMA_Agent * agent;
  Cluster * cluster;
  struct Peer * peer; // NULL for the pair's own world
  GLECMA_Handle realm;
  GLECMA_Handle callback; // an agent's: the slot of the function that waits for a broadcast
  GLECMA_Unit * unit;     // an agent's
  uint64_t polls_seen;
  GLECMA_Pump * pump; // the one that runs
  // The timers of `setTimeout`: a slot each for the function, and beside it when to call it. Those of one time are called in the
  // order in which they were set.
  GLECMA_Handle timers;
  struct {
    int64_t at; // on glecma_agent_now's clock
    uint64_t order; // 0 for a free one
  } timer[MAX_TIMERS];
  uint64_t timers_set;
} World;

#define MAX_PEERS 32

// The world whose agent runs on this thread.
static _Thread_local World * current_world = NULL;

// A run's budgets: fuel for about a minute of the loop, and memory enough for any test.
#define FUEL_BUDGET UINT64_C(4000000000)
#define MEMORY_BUDGET (UINT64_C(1) << 31)

// A world in the cluster `group`, or in one of its own for NULL.
static bool world_open(World * w, GRCORE_Group * group, bool may_block) {
  memset(w, 0, sizeof(*w));
  GRCORE_Options * o = NULL;
  if ((group == NULL && grcore_group_create(NULL, NULL, &w->group) != GRCORE_OK) || grcore_options_create(NULL, &o) != GRCORE_OK) {
    return false;
  }
  (void)grcore_options_set_fuel(o, FUEL_BUDGET);
  (void)grcore_options_set_memory_bytes(o, MEMORY_BUDGET);
  (void)grcore_options_set_capabilities(o, may_block ? GRCORE_CAPABILITIES_ALL : GRCORE_CAPABILITY_SHARED_MEMORY);
  if (grcore_context_create(group != NULL ? group : w->group, o, &w->ctx) != GRCORE_OK) {
    return false;
  }
  grcore_options_destroy(o);
  GRHEAP_Options * h = NULL;
  if (grheap_options_create(NULL, &h) != GRHEAP_OK) {
    return false;
  }
  grheap_options_set_torture(h, torture);
  grheap_options_set_verify(h, GRHEAP_VERIFY_OFF);
  if (grheap_heap_create(w->ctx, h, &w->heap) != GRHEAP_OK) {
    return false;
  }
  grheap_options_destroy(h);
  if (glecma_agent_attach(w->ctx, NULL, &w->agent) != GLECMA_OK) {
    return false;
  }
  // GLECMA_TEST_SLOW runs every test with the fast paths off, so that the same ledger holds both ways.
  glecma_agent_set_slow_paths_only(w->agent, getenv("GLECMA_TEST_SLOW") != NULL);
  return true;
}

static void world_close(World * w) {
  if (w->ctx != NULL) {
    (void)grcore_context_destroy(w->ctx);
  }
  if (w->group != NULL) {
    (void)grcore_group_destroy(w->group);
  }
}

// ---- The host's globals ---------------------------------------------------------------------------------------

static GLECMA_Handle key_of(GLECMA_Agent * agent, const char * name) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  if (glecma_key_from_latin1(agent, (const uint8_t *)name, strlen(name), &h, NULL) != GLECMA_OK) {
    return GLECMA_NO_HANDLE;
  }
  return h;
}

static bool define_data(GLECMA_Agent * agent, GLECMA_Handle object, const char * name, GLECMA_Handle value) {
  GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
  d.fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
  d.writable = true;
  d.enumerable = false;
  d.configurable = true;
  d.value = value;
  bool ok = false;
  return glecma_object_define_own_property(agent, object, key_of(agent, name), &d, &ok, NULL) == GLECMA_OK && ok;
}

static void text_of_string(GLECMA_Value s, char * out, size_t capacity) {
  size_t n = 0;
  for (uint32_t i = 0; i < glecma_string_value_length(s) && n + 1 < capacity; i++) {
    uint16_t u = glecma_string_value_unit_at(s, i);
    out[n++] = (u >= 32 && u < 127) ? (char)u : '?';
  }
  out[n] = '\0';
}

// print: the host's output is not the pair's answer, but an async test's verdict is a line it prints
// (Test262:AsyncTestComplete, or Test262:AsyncTestFailure: and the reason), which is kept for the answer.
#define VERDICT_LENGTH 4096
static char async_verdict[VERDICT_LENGTH];

static GLECMA_Result native_print(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_slots_get(agent, arguments, 0, &v) == GLECMA_OK && glecma_value_is_string(v)) {
    char line[VERDICT_LENGTH];
    text_of_string(v, line, sizeof(line));
    if (strncmp(line, "Test262:Async", 13) == 0 && async_verdict[0] == '\0' && current_world->peer == NULL) {
      memcpy(async_verdict, line, sizeof(async_verdict));
      if (current_world->pump != NULL) {
        current_world->pump->until_ns = INT64_MIN; // the pair is over when the jobs are done, whatever else it waits for
      }
    }
  }
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

static GLECMA_Result native_gc(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  (void)arguments;
  if (current_world != NULL) {
    (void)grheap_collect(current_world->heap);
  }
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

// $262.detachArrayBuffer(buffer): DetachArrayBuffer (clause 25.1.3.5) with no key; it answers null. A value that is no
// ArrayBuffer is a TypeError.
static GLECMA_Result native_detach_array_buffer(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  GLECMA_Value v = GLECMA_UNDEFINED;
  GLECMA_Handle buffer;
  (void)glecma_slots_get(agent, arguments, 0, &v);
  GLECMA_Result r = glecma_handle_new(agent, v, &buffer, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  if (!glecma_value_is_array_buffer(agent, v)) {
    return glecma_throw_code(agent, out, GLECMA_ERROR_CODE_INCOMPATIBLE_RECEIVER, NULL, failure);
  }
  r = glecma_buffer_detach(agent, buffer, NULL, out, failure);
  return r == GLECMA_OK && out->completion == GLECMA_DONE ? glecma_done_value(agent, out, GLECMA_NULL, failure) : r;
}

// $262.IsHTMLDDA: a callable object whose type has the [[IsHTMLDDA]] slot; called, it answers null (INTERPRETING.md
// says it does so for no argument and for the empty string, the two calls the tests make; this answers null to any).
static GLECMA_Result htmldda_call(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  (void)arguments;
  return glecma_done_value(agent, out, GLECMA_NULL, failure);
}

static GLECMA_HostType htmldda_type;

// The object type of $262.IsHTMLDDA, registered with the agent (once per agent: a second registration finds the first).
static bool htmldda_type_register(GLECMA_Agent * agent, uint32_t * ordinal) {
  static bool described = false; // the descriptor is filled once: a later realm of the run registers the same bytes
  if (!described) {
    memset(&htmldda_type, 0, sizeof(htmldda_type));
    htmldda_type.header = (GRCORE_HostType)GRCORE_HOST_TYPE_INIT("test262_ishtmldda", 1);
    htmldda_type.table.table_size = sizeof(GLECMA_HostTable);
    htmldda_type.table.flags = GLECMA_HOST_IS_HTMLDDA;
    htmldda_type.table.methods.size = sizeof(GLECMA_ObjectMethods);
    htmldda_type.table.methods.call = htmldda_call;
    described = true;
  }
  return glecma_host_type_register(agent, &htmldda_type.header, ordinal, NULL) == GLECMA_OK;
}

static const GLECMA_Native detach_entry = {sizeof(GLECMA_Native), 1, "detachArrayBuffer", native_detach_array_buffer};
static const GLECMA_Native print_entry = {sizeof(GLECMA_Native), 1, "print", native_print};
static const GLECMA_Native gc_entry = {sizeof(GLECMA_Native), 0, "gc", native_gc};

static bool install_host(GLECMA_Agent * agent, GLECMA_Handle realm);
static bool install_agents(GLECMA_Agent * agent, GLECMA_Handle object_proto, GLECMA_Handle function_proto, GLECMA_Handle host);

// The UTF-8 of a string's code units (a lone surrogate as U+FFFD), in a buffer the caller frees.
static char * utf8_of_string(GLECMA_Value s, size_t * length) {
  uint32_t n = glecma_string_value_length(s);
  char * out = malloc((size_t)n * 3 + 1);
  size_t k = 0;
  for (uint32_t i = 0; out != NULL && i < n; i++) {
    uint32_t c = glecma_string_value_unit_at(s, i);
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && glecma_string_value_unit_at(s, i + 1) >= 0xDC00 &&
        glecma_string_value_unit_at(s, i + 1) < 0xE000) {
      c = 0x10000 + ((c - 0xD800) << 10) + (glecma_string_value_unit_at(s, i + 1) - 0xDC00);
      i++;
    } else if (c >= 0xD800 && c < 0xE000) {
      c = 0xFFFD;
    }
    if (c < 0x80) {
      out[k++] = (char)c;
    } else if (c < 0x800) {
      out[k++] = (char)(0xC0 | (c >> 6));
      out[k++] = (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      out[k++] = (char)(0xE0 | (c >> 12));
      out[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
      out[k++] = (char)(0x80 | (c & 0x3F));
    } else {
      out[k++] = (char)(0xF0 | (c >> 18));
      out[k++] = (char)(0x80 | ((c >> 12) & 0x3F));
      out[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
      out[k++] = (char)(0x80 | (c & 0x3F));
    }
  }
  if (out != NULL) {
    out[k] = '\0';
  }
  *length = k;
  return out;
}

// $262.evalScript(source): the host's ParseScript and ScriptEvaluation (clause 16.1.6), in the realm the function
// belongs to (its CAPTURE_0 slot). The script runs as a nested run of the interpreter on the agent's stack, so
// its exceptions, its jobs (queued, drained when the whole run's script ends) and its limits are the run's.
static GLECMA_Result native_eval_script(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)this_value;
  GLECMA_Value text = GLECMA_UNDEFINED, rv = GLECMA_UNDEFINED, cv = GLECMA_UNDEFINED;
  (void)glecma_slots_get(agent, arguments, 0, &text);
  (void)glecma_handle_get(agent, callee, &cv);
  if (!glecma_islot_get(agent, cv, GLECMA_ISLOT_CAPTURE_0, &rv) || !glecma_value_is_string(text)) {
    return glecma_throw_error(agent, out, GLECMA_ERROR_TYPE, "evalScript needs a string", failure);
  }
  size_t length = 0;
  char * bytes = utf8_of_string(text, &length);
  if (bytes == NULL) {
    return GLECMA_ERR_OOM;
  }
  GLECMA_Source * source = NULL;
  GLECMA_Tree * tree = NULL;
  GLECMA_Unit * unit = NULL;
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  options.goal = GLECMA_PARSE_SCRIPT;
  GLECMA_Result s = glecma_source_create_utf8(bytes, length, NULL, NULL, NULL, &source);
  free(bytes);
  if (s == GLECMA_OK) {
    s = glecma_parse(source, &options, NULL, NULL, &tree);
  }
  if (s == GLECMA_ERR_SYNTAX) {
    glecma_source_release(source);
    return glecma_throw_error(agent, out, GLECMA_ERROR_SYNTAX, "evalScript: the script does not parse", failure);
  }
  GLECMA_Failure f = GLECMA_FAILURE_INIT;
  if (s == GLECMA_OK) {
    s = glecma_compile_mode(tree, getenv("GLECMA_TEST_COMPILE_MODE") != NULL &&
        strcmp(getenv("GLECMA_TEST_COMPILE_MODE"), "eager") == 0 ? GLECMA_COMPILE_EAGER : GLECMA_COMPILE_LAZY, NULL, NULL,
        NULL, &f, &unit);
  }
  GLECMA_Handle realm = GLECMA_NO_HANDLE, previous = GLECMA_NO_HANDLE, record = GLECMA_NO_HANDLE,
                evaluation = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE, global = GLECMA_NO_HANDLE,
                fn = GLECMA_NO_HANDLE, none = GLECMA_NO_HANDLE;
  if (s == GLECMA_OK) {
    s = glecma_handle_new(agent, rv, &realm, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_realm_current(agent, &previous, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_unit_record_bind(agent, realm, unit->identity, unit->ordinal, &record, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_unit_record_install(agent, record, unit, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_evaluation_new(agent, realm, unit->identity, &evaluation, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &proto, NULL, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_realm_global_object(agent, realm, &global, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_script_function_new(agent, evaluation, unit->ordinal, proto, &fn, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_script_function_set_captures(agent, fn, GLECMA_NO_HANDLE, global, GLECMA_NO_HANDLE);
  }
  if (s == GLECMA_OK) {
    s = glecma_slots_new(agent, 0, &none, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_realm_set_current(agent, realm, NULL);
  }
  if (s == GLECMA_OK) {
    s = glecma_interp_reenter(agent, fn, global, none, NULL, NULL, out, failure);
    (void)glecma_realm_set_current(agent, previous, NULL);
  } else if (s == GLECMA_ERR_LIMIT && f.reason != NULL && strcmp(f.reason, "unsupported") == 0) {
    glecma_interp_note_unsupported(agent, "evalScript of a script the compiler does not build yet");
    s = GLECMA_ERR_UNSUPPORTED;
  }
  glecma_unit_release(unit);
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  return s;
}

// A realm of this run: every extension off (the edition score) unless the run asks for the default.
static GLECMA_Result create_realm(GLECMA_Agent * agent, GLECMA_Handle * out_realm) {
  GLECMA_RealmOptions options = GLECMA_REALM_OPTIONS_INIT;
  options.clock = gchron_clock_system(); // tests of Date and of Atomics' helpers read the time
  options.zone = time_zone;
  if (!extensions_on) {
    options.extensions_off = (1u << GLECMA_EXTENSION_COUNT) - 1u;
  }
  return glecma_realm_create_with(agent, GLECMA_REALM_HOST_HELD, NULL, &options, out_realm, NULL);
}

// $262.createRealm(): a new realm with the host installed, and its $262.
static GLECMA_Result native_create_realm(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  (void)arguments;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, global = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE;
  GLECMA_Result s = create_realm(agent, &realm);
  if (s == GLECMA_OK && !install_host(agent, realm)) {
    s = GLECMA_ERR_INTERNAL;
  }
  if (s == GLECMA_OK) {
    s = glecma_realm_global_object(agent, realm, &global, NULL);
  }
  GLECMA_Value host = GLECMA_UNDEFINED;
  if (s == GLECMA_OK) {
    key = key_of(agent, "$262");
    GLECMA_Handle value = GLECMA_NO_HANDLE;
    GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
    bool has = false;
    s = glecma_object_get_own_property(agent, global, key, &has, &d, NULL);
    if (s == GLECMA_OK && has) {
      value = d.value;
      (void)glecma_handle_get(agent, value, &host);
    }
  }
  if (s != GLECMA_OK) {
    return s;
  }
  return glecma_done_value(agent, out, host, failure);
}

static const GLECMA_Native eval_script_entry = {sizeof(GLECMA_Native), 1, "evalScript", native_eval_script};
static const GLECMA_Native create_realm_entry = {sizeof(GLECMA_Native), 0, "createRealm", native_create_realm};

static bool install_host(GLECMA_Agent * agent, GLECMA_Handle realm) {
  GLECMA_Handle global, object_proto, function_proto, host, fn;
  if (glecma_realm_global_object(agent, realm, &global, NULL) != GLECMA_OK ||
      glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &object_proto, NULL, NULL) != GLECMA_OK ||
      glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &function_proto, NULL, NULL) != GLECMA_OK ||
      glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, object_proto, &host, NULL) != GLECMA_OK) {
    return false;
  }
  if (glecma_native_function_new(agent, &print_entry, function_proto, &fn, NULL) != GLECMA_OK ||
      !define_data(agent, global, "print", fn)) {
    return false;
  }
  if (glecma_native_function_new(agent, &gc_entry, function_proto, &fn, NULL) != GLECMA_OK ||
      !define_data(agent, host, "gc", fn)) {
    return false;
  }
  if (glecma_native_function_new(agent, &eval_script_entry, function_proto, &fn, NULL) != GLECMA_OK ||
      glecma_islot_set(agent, fn, GLECMA_ISLOT_CAPTURE_0, realm, NULL) != GLECMA_OK ||
      !define_data(agent, host, "evalScript", fn)) {
    return false;
  }
  if (glecma_native_function_new(agent, &create_realm_entry, function_proto, &fn, NULL) != GLECMA_OK ||
      !define_data(agent, host, "createRealm", fn)) {
    return false;
  }
  if (glecma_native_function_new(agent, &detach_entry, function_proto, &fn, NULL) != GLECMA_OK ||
      !define_data(agent, host, "detachArrayBuffer", fn)) {
    return false;
  }
  {
    uint32_t ordinal = 0;
    GLECMA_Handle dda = GLECMA_NO_HANDLE;
    if (!htmldda_type_register(agent, &ordinal) ||
        glecma_host_object_new(agent, ordinal, object_proto, &dda, NULL) != GLECMA_OK ||
        !define_data(agent, host, "IsHTMLDDA", dda)) {
      return false;
    }
  }
  return install_agents(agent, object_proto, function_proto, host) && define_data(agent, host, "global", global) && define_data(agent, global, "$262", host);
}

// ---- Reading what a run ended with -----------------------------------------------------------------------------

static void text_of(GLECMA_Value s, char * out, size_t capacity) {
  size_t n = 0;
  if (glecma_value_is_string(s)) {
    for (uint32_t i = 0; i < glecma_string_value_length(s) && n + 1 < capacity; i++) {
      uint16_t u = glecma_string_value_unit_at(s, i);
      out[n++] = (u >= 32 && u < 127) ? (char)u : '?';
    }
  }
  out[n] = '\0';
}

static bool read_property(GLECMA_Agent * agent, GLECMA_Handle object, const char * name, GLECMA_Value * out) {
  GLECMA_GetResult g;
  memset(&g, 0, sizeof(g));
  GLECMA_Handle key = key_of(agent, name);
  if (key == GLECMA_NO_HANDLE || glecma_object_get(agent, object, key, object, &g, NULL) != GLECMA_OK || g.getter) {
    return false;
  }
  return glecma_handle_get(agent, g.handle, out) == GLECMA_OK;
}

// The name of the constructor of a thrown value: the kind of an error the engine made, else `constructor.name`.
static void thrown_name(GLECMA_Agent * agent, GLECMA_Value v, char * out, size_t capacity) {
  static const char * const kinds[] = {"Error", "EvalError", "RangeError", "ReferenceError", "SyntaxError", "TypeError",
      "URIError"};
  GLECMA_ErrorKind kind;
  snprintf(out, capacity, "%s", "?");
  if (!glecma_value_is_object(v)) {
    snprintf(out, capacity, "%s", "a non-object");
    return;
  }
  GLECMA_Handle h;
  if (glecma_handle_new(agent, v, &h, NULL) != GLECMA_OK) {
    return;
  }
  GLECMA_Value c = GLECMA_UNDEFINED, n = GLECMA_UNDEFINED;
  if (read_property(agent, h, "constructor", &c) && glecma_value_is_object(c)) {
    GLECMA_Handle ch;
    if (glecma_handle_new(agent, c, &ch, NULL) == GLECMA_OK && read_property(agent, ch, "name", &n) &&
        glecma_value_is_string(n)) {
      text_of(n, out, capacity);
      return;
    }
  }
  if (glecma_error_kind(agent, v, &kind) && (unsigned)kind < sizeof(kinds) / sizeof(kinds[0])) {
    snprintf(out, capacity, "%s", kinds[kind]);
  }
}

static void thrown_message(GLECMA_Agent * agent, GLECMA_Value v, char * out, size_t capacity) {
  out[0] = '\0';
  GLECMA_Handle h;
  GLECMA_Value m = GLECMA_UNDEFINED;
  if (glecma_value_is_object(v) && glecma_handle_new(agent, v, &h, NULL) == GLECMA_OK &&
      read_property(agent, h, "message", &m)) {
    text_of(m, out, capacity);
  }
}

// ---- Pausing at the polls ---------------------------------------------------------------------------------------

static uint64_t pause_every = 0; // set once, before any thread

static void pause_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  (void)context;
  World * w = value;
  if (++w->polls_seen % pause_every == 0) {
    (void)grcore_pollcall_vote(call, GRCORE_VERDICT_PAUSE);
  }
}

static const GRCORE_Key pause_key = GRCORE_KEY_INIT("t262 pause", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, NULL,
    pause_poll, NULL, NULL, NULL, NULL);

// Registers the key that pauses a run, when the environment asks for it.
static bool pause_install(World * w) {
  if (pause_every == 0) {
    return true;
  }
  GRCORE_RequestKind kind;
  GRCORE_Port * port = NULL;
  if (glecma_interp_setup(w->agent, NULL) != GLECMA_OK || grcore_context_request_kind(w->ctx, &pause_key, &kind) != GRCORE_OK ||
      grcore_context_port(w->ctx, &port) != GRCORE_OK ||
      grcore_context_register(w->ctx, &pause_key, w) != GRCORE_OK || grcore_port_post(port, kind) != GRCORE_OK) {
    return false;
  }
  grcore_port_release(port);
  return true;
}

/* Runs an entry function to its end, whatever pauses it. */
static GRCORE_Result run_through(World * w, GRCORE_EntryFn entry, void * user, GRCORE_Outcome * outcome) {
  GRCORE_Result r = grcore_run(w->ctx, entry, user, outcome);
  // The fuel bounds a run that goes on. This bounds one that pauses again and again and gets nowhere, and is far above what
  // the longest script takes when it pauses at every poll.
  uint64_t pauses = 0;
  while (r == GRCORE_OK && *outcome == GRCORE_OUTCOME_PAUSED && pauses++ < 100000000) {
    r = grcore_resume(w->ctx, outcome);
  }
  return r;
}

// ---- One pair ---------------------------------------------------------------------------------------------------

/* --leftover: what the memory a file is read into holds before the read, over and over. Memory from the allocator holds
 * what was freed there, so a search that runs past the end of a text finds words of another file by chance; with this it
 * finds them each time. NULL leaves the memory as the allocator gave it. */
static const char * leftover;

static void fill_leftover(char * room, size_t n) {
  const size_t period = leftover != NULL ? strlen(leftover) : 0;
  for (size_t i = 0; period != 0 && i < n; i++) {
    room[i] = leftover[i % period];
  }
}

/* The bytes of a file, with a NUL after them that the length does not count. A text may hold NULs of its own, so it is
 * searched by its length (`mentions`). */
static char * read_file(const char * path, size_t * length) {
  FILE * f = fopen(path, "rb");
  if (f == NULL) {
    return NULL;
  }
  size_t cap = 1 << 16, used = 0;
  char * b = malloc(cap);
  fill_leftover(b, cap);
  for (;;) {
    if (used + 1 == cap) {
      cap *= 2;
      b = realloc(b, cap);
      fill_leftover(b + used, cap - used);
    }
    size_t got = fread(b + used, 1, cap - used - 1, f);
    used += got;
    if (got == 0) {
      break;
    }
  }
  fclose(f);
  b[used] = '\0';
  *length = used;
  return b;
}

/* Whether the text has the word, inside its length. */
static bool mentions(const char * text, size_t length, const char * word) {
  const size_t n = strlen(word);
  for (size_t i = 0; i + n <= length; i++) {
    if (memcmp(text + i, word, n) == 0) {
      return true;
    }
  }
  return false;
}

typedef struct {
  char * text;
  size_t length, capacity;
} Buffer;

static void append(Buffer * b, const char * s, size_t n) {
  if (b->length + n + 1 > b->capacity) {
    b->capacity = (b->length + n + 1) * 2;
    b->text = realloc(b->text, b->capacity);
  }
  memcpy(b->text + b->length, s, n);
  b->length += n;
  b->text[b->length] = '\0';
}

static uint32_t compile_mode(void) {
  const char * m = getenv("GLECMA_TEST_COMPILE_MODE");
  return m != NULL && strcmp(m, "eager") == 0 ? GLECMA_COMPILE_EAGER : GLECMA_COMPILE_LAZY;
}

static void answer(const char * kind, const char * detail) {
  // One line, no tabs.
  char line[VERDICT_LENGTH + 32];
  snprintf(line, sizeof(line), "%s%s%s", kind, detail != NULL && detail[0] != '\0' ? " " : "", detail != NULL ? detail : "");
  for (char * c = line; *c != '\0'; c++) {
    if (*c == '\n' || *c == '\r' || *c == '\t') {
      *c = ' ';
    }
  }
  puts(line);
}

#include "t262_agents.h"

/* Whether the promise a run answered with is rejected, and why. */
static bool promise_rejection(GLECMA_Agent * agent, GLECMA_Value * out_reason) {
  const GLECMA_Value promise = glecma_agent_root(agent, GLECMA_ROOT_RUN_RESULT);
  GLECMA_Value state = GLECMA_UNDEFINED;
  return glecma_value_is_object(promise) &&
      glecma_islot_get(agent, promise, GLECMA_ISLOT_PROMISE_STATE, &state) && glecma_value_is_number(state) &&
      glecma_number_value(state) == 2.0 &&
      glecma_islot_get(agent, promise, GLECMA_ISLOT_PROMISE_RESULT, out_reason);
}

static void run_pair(char * mode, char * path, char * includes, char * flags, char * negative) {
  bool strict = strcmp(mode, "strict") == 0, module = strcmp(mode, "module") == 0;
  bool is_async = strstr(flags, "async") != NULL;
  size_t length = 0;
  char * test = read_file(path, &length);
  if (test == NULL) {
    answer("FAIL", "the test file cannot be read");
    return;
  }
  if (strncmp(negative, "resolution:", 11) == 0) {
    answer("PENDING", "module resolution (M5)");
    free(test);
    return;
  }
  if (mentions(test, length, "import(") || mentions(test, length, "import.meta")) {
    answer("PENDING", "import() and import.meta (M5)");
    free(test);
    return;
  }
  const bool timed = strstr(includes, "atomicsHelper.js") != NULL;
  Buffer script = {NULL, 0, 0};
  if (strict) {
    append(&script, "\"use strict\";\n", 14);
  }
  if (includes[0] != '\0' && strcmp(includes, "-") != 0) {
    for (char * p = includes; p != NULL;) {
      char * comma = strchr(p, ',');
      if (comma != NULL) {
        *comma = '\0';
      }
      size_t n = 0;
      char * h = read_file(p, &n);
      if (h == NULL) {
        answer("FAIL", "a harness file cannot be read");
        free(test);
        free(script.text);
        return;
      }
      append(&script, h, n);
      append(&script, "\n", 1);
      free(h);
      p = comma != NULL ? comma + 1 : NULL;
    }
  }
  append(&script, test, length);
  free(test);

  GLECMA_Source * source = NULL;
  GLECMA_Tree * tree = NULL;
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  options.goal = module ? GLECMA_PARSE_MODULE : GLECMA_PARSE_SCRIPT;
  bool parse_negative = strncmp(negative, "parse:", 6) == 0;
  GLECMA_Result s = glecma_source_create_utf8(script.text, script.length, NULL, NULL, NULL, &source);
  if (s == GLECMA_OK) {
    s = glecma_parse(source, &options, NULL, NULL, &tree);
  }
  free(script.text);
  if (s == GLECMA_ERR_SYNTAX && parse_negative) {
    answer("PASS", NULL);
    glecma_source_release(source);
    return;
  }
  if (s != GLECMA_OK || parse_negative) {
    answer("FAIL", parse_negative ? "a parse-phase negative was accepted" : "the parse refused the script");
    glecma_tree_destroy(tree);
    glecma_source_release(source);
    return;
  }
  async_verdict[0] = '\0';
  World w;
  Cluster cluster;
  current_world = &w;
  if (!world_open(&w, NULL, strstr(flags, "CanBlockIsFalse") == NULL)) {
    answer("FAIL", "the world could not be made");
    glecma_tree_destroy(tree);
    glecma_source_release(source);
    world_close(&w);
    return;
  }
  const bool clustered = cluster_open(&cluster, &w);
  GLECMA_Agent * agent = w.agent;
  GLECMA_Handle realm = GLECMA_NO_HANDLE, record = GLECMA_NO_HANDLE, global = GLECMA_NO_HANDLE;
  GLECMA_Unit * unit = NULL;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  char detail[300];
  detail[0] = '\0';
  if (!clustered || glecma_scope_open(agent, NULL) != GLECMA_OK ||
      create_realm(agent, &realm) != GLECMA_OK ||
      glecma_realm_set_current(agent, realm, NULL) != GLECMA_OK || !install_host(agent, realm) ||
      glecma_realm_global_object(agent, realm, &global, NULL) != GLECMA_OK || (timed && !timers_install(&w, realm, global))) {
    answer("FAIL", "the realm could not be made");
    goto done;
  }
  s = glecma_compile_mode(tree, compile_mode(), NULL, NULL, NULL, &failure, &unit);
  if (s != GLECMA_OK) {
    if (s == GLECMA_ERR_LIMIT && failure.reason != NULL && strcmp(failure.reason, "unsupported") == 0) {
      snprintf(detail, sizeof(detail), "not built: %s", failure.message != NULL ? failure.message : "?");
      answer("PENDING", detail);
    } else {
      snprintf(detail, sizeof(detail), "the compile ended %d %s", (int)s, failure.message != NULL ? failure.message : "");
      answer("FAIL", detail);
    }
    goto done;
  }
  if (glecma_unit_record_bind(agent, realm, unit->identity, unit->ordinal, &record, NULL) != GLECMA_OK ||
      glecma_unit_record_install(agent, record, unit, NULL) != GLECMA_OK) {
    answer("FAIL", "the run could not be prepared");
    goto done;
  }
  s = glecma_run_prepare_script(agent, record, global, NULL);
  if (s != GLECMA_OK) {
    if (module && s == GLECMA_ERR_UNSUPPORTED) {
      answer("PENDING", "module resolution (M5)");
    } else {
      answer("FAIL", "the run could not be prepared");
    }
    goto done;
  }
  {
    GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
    if (!pause_install(&w)) {
      answer("FAIL", "the pause key could not be registered");
      goto done;
    }
    GRCORE_Result r = run_through(&w, glecma_agent_entry, agent, &outcome);
    if (r == GRCORE_OK && outcome == GRCORE_OUTCOME_FINISHED && is_async && async_verdict[0] == '\0') {
      r = pump_pair(&w, &outcome);
    }
    bool runtime_negative = strncmp(negative, "runtime:", 8) == 0;
    /* A module that awaits answers with its promise, which the host reads: a rejection is the module's throw. */
    GLECMA_Value rejected = GLECMA_UNDEFINED;
    const bool module_threw = module && r == GRCORE_OK && outcome == GRCORE_OUTCOME_FINISHED &&
        (unit->flags & GLECMA_UNIT_ASYNC) != 0 && promise_rejection(agent, &rejected);
    if (r == GRCORE_OK && outcome == GRCORE_OUTCOME_FINISHED && is_async && !runtime_negative) {
      // The verdict is what $DONE printed once the job queue was drained.
      if (strcmp(async_verdict, "Test262:AsyncTestComplete") == 0) {
        answer("PASS", NULL);
      } else if (strncmp(async_verdict, "Test262:AsyncTestFailure:", 25) == 0) {
        answer("FAIL", async_verdict + 25);
      } else {
        answer("FAIL", "the async test never called $DONE");
      }
    } else if (module_threw) {
      char name[80], message[160];
      thrown_name(agent, rejected, name, sizeof(name));
      thrown_message(agent, rejected, message, sizeof(message));
      if (runtime_negative && strcmp(name, negative + 8) == 0) {
        answer("PASS", NULL);
      } else {
        snprintf(detail, sizeof(detail), "threw %s: %s", name, message);
        answer("FAIL", detail);
      }
    } else if (r == GRCORE_OK && outcome == GRCORE_OUTCOME_FINISHED) {
      answer(runtime_negative ? "FAIL" : "PASS", runtime_negative ? "expected a throw and none came" : NULL);
    } else if (r == GRCORE_ERR_GUEST) {
      GLECMA_Handle thrown = GLECMA_NO_HANDLE;
      char name[80], message[160];
      if (glecma_run_uncaught(agent, &thrown, NULL) != GLECMA_OK) {
        answer("FAIL", "an uncaught exception that cannot be read");
        goto done;
      }
      GLECMA_Value v = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, thrown, &v);
      thrown_name(agent, v, name, sizeof(name));
      thrown_message(agent, v, message, sizeof(message));
      if (runtime_negative && strcmp(name, negative + 8) == 0) {
        answer("PASS", NULL);
      } else {
        snprintf(detail, sizeof(detail), "threw %s: %s", name, message);
        answer("FAIL", detail);
      }
    } else if (r == GRCORE_ERR_LIMIT && glecma_interp_reason(agent) == GLECMA_REASON_UNSUPPORTED) {
      const char * what = glecma_interp_unsupported_what(agent);
      snprintf(detail, sizeof(detail), "not built: %s", what != NULL ? what : "?");
      answer("PENDING", detail);
    } else if (r == GRCORE_ERR_LIMIT && cluster_failure(&cluster, detail, sizeof(detail))) {
      answer("FAIL", detail);
    } else {
      snprintf(detail, sizeof(detail), "the run ended %d outcome %d reason %d", (int)r, (int)outcome,
          (int)glecma_interp_reason(agent));
      answer("FAIL", detail);
    }
  }
done:
  cluster_close(&cluster);
  glecma_unit_release(unit);
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  current_world = NULL;
  world_close(&w);
}

// getline() is POSIX and Windows lacks it. Reads one line, its newline kept, into a buffer it grows; 0 at the end of
// the input or when the buffer cannot grow.
static size_t read_line(char ** line, size_t * capacity, FILE * in) {
  size_t length = 0;
  for (int c = 0; c != '\n' && (c = getc(in)) != EOF;) {
    if (length + 2 > *capacity) {
      const size_t wider = *capacity == 0 ? 256 : *capacity * 2;
      char * grown = realloc(*line, wider);
      if (grown == NULL) {
        return 0;
      }
      *line = grown;
      *capacity = wider;
    }
    (*line)[length++] = (char)c;
    (*line)[length] = '\0';
  }
  return length;
}

int main(int argc, char ** argv) {
  const char * every = getenv("GLECMA_TEST_PAUSE_EVERY");
  pause_every = every != NULL ? strtoull(every, NULL, 10) : 0;
  GCHRON_ZoneDb * zones = NULL; // held for the life of the process
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--time-zone") == 0 && i + 1 < argc) {
      if ((zones == NULL && gchron_zonedb_embedded(NULL, NULL, &zones) != GCHRON_OK) ||
          gchron_zonedb_zone(zones, argv[++i], &time_zone) != GCHRON_OK) {
        fprintf(stderr, "t262_exec: no time zone '%s'\n", argv[i]);
        return 2;
      }
    } else if (strcmp(argv[i], "--tzdata-version") == 0) {
      if (zones == NULL && gchron_zonedb_embedded(NULL, NULL, &zones) != GCHRON_OK) {
        return 2;
      }
      printf("%s\n", gchron_zonedb_version(zones));
      return 0;
    } else if (strcmp(argv[i], "--torture") == 0) {
      torture = true;
    } else if (strcmp(argv[i], "--leftover") == 0 && i + 1 < argc) {
      leftover = argv[++i];
    } else if (strcmp(argv[i], "--extensions") == 0 && i + 1 < argc &&
               (strcmp(argv[i + 1], "on") == 0 || strcmp(argv[i + 1], "off") == 0)) {
      extensions_on = strcmp(argv[++i], "on") == 0;
    } else {
      fprintf(stderr, "t262_exec: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  char * line = NULL;
  size_t capacity = 0;
  size_t got;
  while ((got = read_line(&line, &capacity, stdin)) > 0) {
    if (line[got - 1] == '\n') {
      line[got - 1] = '\0';
    }
    char * fields[5];
    char * p = line;
    int n = 0;
    while (n < 5) {
      fields[n++] = p;
      char * tab = strchr(p, '\t');
      if (tab == NULL) {
        break;
      }
      *tab = '\0';
      p = tab + 1;
    }
    if (n != 5) {
      answer("FAIL", "a malformed request line");
    } else {
      run_pair(fields[0], fields[1], fields[2], fields[3], fields[4]);
    }
    fflush(stdout);
  }
  free(line);
  return 0;
}
