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

/* $262.agent (INTERPRETING.md): agents on threads of their own, in one cluster with the pair's. Included by t262_exec.c alone.
 *
 * Each agent has a world of its own, which only its thread touches. What passes between them is in the cluster, under its mutex:
 * a broadcast (the region under a SharedArrayBuffer, and a value), the reports, and who has ended. The mutex is a leaf: no
 * engine call is made under it, and a port is posted only after it is released.
 *
 * An agent runs its script and then the pump, until nothing is left that could run: `receiveBroadcast` keeps its function, and the
 * broadcast calls it. An agent whose script throws ends the pair, for its reports would be waited for in vain. A watchdog ends a pair
 * that has done nothing for its time (every thread waits for what will not come), and one that is not over in its time after its
 * first agent was started (one may wait in a loop). A script that only works, however long, is left alone. */

#ifndef GHOTI_IO_GLECMA_TESTS_T262_AGENTS_H
#define GHOTI_IO_GLECMA_TESTS_T262_AGENTS_H

typedef struct Report {
  struct Report * next;
  size_t length;
  uint16_t units[];
} Report;

typedef struct Peer {
  struct Peer * next;
  struct Cluster * cluster;
  GCU_Thread thread;
  char * source;
  size_t length;
  GRCORE_Port * port; // while it runs
  GRCORE_RequestKind kind;
  bool started, ended, leaving;
  bool mail; // a broadcast it has not retrieved
  GRCORE_Region * region;
  uint64_t max_length;
  bool bigint;
  double number;
  int64_t integer;
} Peer;

struct Cluster {
  GCU_MUTEX_T mutex;
  GCU_Cond changed;
  GRCORE_Group * group;
  GRCORE_Port * main_port;
  Peer * peers;
  Report * reports;
  Report ** last_report;
  bool over; // the pair's script has ended, or the watchdog has ended it
  char failure[300];
  GCU_Thread watchdog;
  int64_t limit;   // of the watchdog, in milliseconds
  int64_t started; // when the first agent was, or 0
};

/* Ends every run of the cluster. */
static void cluster_end(Cluster * c, const char * failure) {
  GCU_MUTEX_LOCK(c->mutex);
  c->over = true;
  if (failure != NULL && c->failure[0] == '\0') {
    snprintf(c->failure, sizeof(c->failure), "%s", failure);
  }
  GRCORE_Port * ports[MAX_PEERS + 1];
  int n = 0;
  if (failure != NULL && c->main_port != NULL) {
    grcore_port_retain(ports[n++] = c->main_port);
  }
  for (Peer * p = c->peers; p != NULL; p = p->next) {
    if (p->port != NULL) {
      grcore_port_retain(ports[n++] = p->port);
    }
  }
  (void)gcu_cond_broadcast(&c->changed);
  GCU_MUTEX_UNLOCK(c->mutex);
  for (int i = 0; i < n; i++) {
    (void)grcore_port_post(ports[i], GRCORE_REQUEST_TERMINATE);
    grcore_port_release(ports[i]);
  }
}

/* The processor time of every thread of the host, in milliseconds. */
static int64_t work_done(void) {
  struct timespec t = {0, 0};
  (void)clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static GCU_THREAD_FUNC_RETURN_T GCU_THREAD_FUNC_CALLING_CONVENTION watchdog_main(GCU_THREAD_FUNC_ARG_T arg) {
  Cluster * c = arg;
  const int64_t slice = c->limit < 1000 ? c->limit : 1000;
  int64_t looked = gcu_clock_monotonic_ms(), busy = looked, work = work_done();
  bool late = false;
  GCU_MUTEX_LOCK(c->mutex);
  while (!c->over && !late) {
    (void)gcu_cond_timedwait(&c->changed, &c->mutex, (int)slice);
    const int64_t now = gcu_clock_monotonic_ms();
    if (now - looked >= slice) {
      const int64_t w = work_done();
      if (w - work > (now - looked) / 100) { // more than the watchdog itself takes
        busy = now;
      }
      looked = now;
      work = w;
    }
    // The collector at every allocation makes the work of a pair many times as long.
    late = now - busy >= c->limit || (c->started != 0 && now - c->started >= c->limit * (torture ? 10 : 1));
  }
  late = late && !c->over;
  GCU_MUTEX_UNLOCK(c->mutex);
  if (late) {
    cluster_end(c, "the pair and its agents were not over in time");
  }
  return 0;
}

static bool cluster_open(Cluster * c, World * w) {
  memset(c, 0, sizeof(*c));
  c->last_report = &c->reports;
  c->group = w->group;
  const char * seconds = getenv("GLECMA_TEST_PAIR_SECONDS");
  c->limit = (seconds != NULL ? strtoll(seconds, NULL, 10) : 120) * 1000;
  (void)GCU_MUTEX_CREATE(c->mutex);
  (void)gcu_cond_create(&c->changed);
  w->cluster = c;
  return grcore_context_port(w->ctx, &c->main_port) == GRCORE_OK && gcu_thread_create(&c->watchdog, watchdog_main, c) == 0;
}

/* Ends the agents and waits for them. The pair's own context is destroyed after it, on its own thread. */
static void cluster_close(Cluster * c) {
  cluster_end(c, NULL);
  for (Peer * p = c->peers; p != NULL;) { // only the pair's own thread adds one
    Peer * next = p->next;
    (void)gcu_thread_join(p->thread);
    if (p->mail) {
      grcore_region_release(p->region);
    }
    free(p->source);
    free(p);
    p = next;
  }
  (void)gcu_thread_join(c->watchdog);
  for (Report * r = c->reports; r != NULL;) {
    Report * next = r->next;
    free(r);
    r = next;
  }
  if (c->main_port != NULL) {
    grcore_port_release(c->main_port);
  }
  (void)gcu_cond_destroy(&c->changed);
  (void)GCU_MUTEX_DESTROY(c->mutex);
}

/* Why the watchdog or an agent ended the pair, if one did. */
static bool cluster_failure(Cluster * c, char * out, size_t capacity) {
  GCU_MUTEX_LOCK(c->mutex);
  const bool failed = c->failure[0] != '\0';
  if (failed) {
    snprintf(out, capacity, "%s", c->failure);
  }
  GCU_MUTEX_UNLOCK(c->mutex);
  return failed;
}

/* ---- An agent's thread ---- */

static void peer_poll(GRCORE_Context * context, void * value, GRCORE_PollCall * call) {
  const Peer * p = value;
  if (grcore_pollcall_pending(call, p->kind)) {
    (void)grcore_context_clear_request(context, p->kind); // it only ends a wait: the loop looks at the mail
  }
}

static const GRCORE_Key peer_key = GRCORE_KEY_INIT("t262 mail", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_DECIDE, NULL, peer_poll, NULL,
    NULL, NULL, NULL);

/* Prepares the call of the function that waits for a broadcast. It is a run of its own and no job, so an exception ends it. */
static bool deliver(World * w, const Peer * mail) {
  GLECMA_Agent * agent = w->agent;
  GLECMA_DataBlock * block = NULL;
  GLECMA_Handle proto = GLECMA_NO_HANDLE, buffer = GLECMA_NO_HANDLE, number = GLECMA_NO_HANDLE, arguments = GLECMA_NO_HANDLE,
                callback = GLECMA_NO_HANDLE;
  GLECMA_Value fn = GLECMA_UNDEFINED, v = GLECMA_UNDEFINED;
  bool ok = glecma_scope_open(agent, NULL) == GLECMA_OK;
  if (!ok) {
    return false;
  }
  ok = glecma_slots_get(agent, w->callback, 0, &fn) == GLECMA_OK && glecma_handle_new(agent, fn, &callback, NULL) == GLECMA_OK &&
      glecma_slots_set(agent, w->callback, 0, GLECMA_UNDEFINED) == GLECMA_OK &&
      glecma_realm_intrinsic(agent, w->realm, GLECMA_INTRINSIC_SHARED_ARRAY_BUFFER_PROTOTYPE, &proto, NULL, NULL) == GLECMA_OK &&
      glecma_shared_block_of(agent, mail->region, &block, NULL) == GLECMA_BLOCK_DONE &&
      glecma_shared_buffer_of_block(agent, proto, block, mail->max_length, &buffer, NULL) == GLECMA_OK &&
      (mail->bigint ? glecma_bigint_from_int64(agent, mail->integer, &number, NULL)
                    : glecma_handle_new(agent, glecma_number(mail->number), &number, NULL)) == GLECMA_OK &&
      glecma_slots_new(agent, 2, &arguments, NULL) == GLECMA_OK;
  ok = ok && glecma_handle_get(agent, buffer, &v) == GLECMA_OK && glecma_slots_set(agent, arguments, 0, v) == GLECMA_OK;
  ok = ok && glecma_handle_get(agent, number, &v) == GLECMA_OK && glecma_slots_set(agent, arguments, 1, v) == GLECMA_OK;
  ok = ok && glecma_run_prepare_call(agent, callback, GLECMA_NO_HANDLE, arguments, NULL) == GLECMA_OK;
  (void)glecma_scope_close(agent);
  return ok;
}

/* Runs the script of an agent, and what it leaves. Returns what went wrong, or NULL. */
static const char * peer_run(World * w, Peer * p) {
  Cluster * c = p->cluster;
  GLECMA_Agent * agent = w->agent;
  GRCORE_Port * port = NULL;
  if (glecma_scope_open(agent, NULL) != GLECMA_OK || create_realm(agent, &w->realm) != GLECMA_OK ||
      glecma_realm_set_current(agent, w->realm, NULL) != GLECMA_OK || !install_host(agent, w->realm) ||
      glecma_slots_new(agent, 1, &w->callback, NULL) != GLECMA_OK || glecma_interp_setup(agent, NULL) != GLECMA_OK ||
      grcore_context_request_kind(w->ctx, &peer_key, &p->kind) != GRCORE_OK ||
      grcore_context_register(w->ctx, &peer_key, p) != GRCORE_OK || !pause_install(w) ||
      grcore_context_port(w->ctx, &port) != GRCORE_OK) {
    return "an agent's realm could not be made";
  }
  GCU_MUTEX_LOCK(c->mutex);
  p->port = port;
  const bool over = c->over;
  GCU_MUTEX_UNLOCK(c->mutex);
  if (over) {
    return NULL;
  }
  GLECMA_Source * source = NULL;
  GLECMA_Tree * tree = NULL;
  GLECMA_ParseOptions options = GLECMA_PARSE_OPTIONS_INIT;
  options.goal = GLECMA_PARSE_SCRIPT;
  GLECMA_Handle record = GLECMA_NO_HANDLE, global = GLECMA_NO_HANDLE;
  const bool ready = glecma_source_create_utf8(p->source, p->length, NULL, NULL, NULL, &source) == GLECMA_OK &&
      glecma_parse(source, &options, NULL, NULL, &tree) == GLECMA_OK &&
      glecma_compile_mode(tree, compile_mode(), NULL, NULL, NULL, NULL, &w->unit) == GLECMA_OK &&
      glecma_unit_record_bind(agent, w->realm, w->unit->identity, w->unit->ordinal, &record, NULL) == GLECMA_OK &&
      glecma_unit_record_install(agent, record, w->unit, NULL) == GLECMA_OK &&
      glecma_realm_global_object(agent, w->realm, &global, NULL) == GLECMA_OK &&
      glecma_run_prepare_script(agent, record, global, NULL) == GLECMA_OK;
  glecma_tree_destroy(tree);
  glecma_source_release(source);
  if (!ready) {
    return "an agent's script does not compile";
  }
  GCU_MUTEX_LOCK(c->mutex);
  p->started = true; // `start` answers
  (void)gcu_cond_broadcast(&c->changed);
  GCU_MUTEX_UNLOCK(c->mutex);
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  GRCORE_Result r = run_through(w, glecma_agent_entry, agent, &outcome);
  for (;;) {
    GLECMA_Value fn = GLECMA_UNDEFINED;
    (void)glecma_slots_get(agent, w->callback, 0, &fn);
    const bool waits = !glecma_value_is_undefined(fn);
    GCU_MUTEX_LOCK(c->mutex);
    const bool stop = c->over;
    const Peer mail = *p;
    if (waits && p->mail) { // retrieved
      p->mail = false;
      p->region = NULL;
      (void)gcu_cond_broadcast(&c->changed);
    }
    GCU_MUTEX_UNLOCK(c->mutex);
    if (waits && mail.mail) {
      const bool delivered = deliver(w, &mail);
      grcore_region_release(mail.region);
      if (!delivered) {
        return "a broadcast could not be delivered";
      }
      if (!stop) {
        r = run_through(w, glecma_agent_entry, agent, &outcome);
        continue;
      }
    }
    if (stop) {
      return NULL;
    }
    if (r == GRCORE_ERR_GUEST) {
      return "an agent's script threw";
    }
    if (r != GRCORE_OK) {
      return "an agent's run was ended";
    }
    GLECMA_Pump pump = {agent, waits, INT64_MAX, GLECMA_PUMP_IDLE};
    if (glecma_pump_prepare(agent, NULL) != GLECMA_OK) {
      return "an agent's pump could not be prepared";
    }
    r = run_through(w, glecma_agent_pump, &pump, &outcome);
    fn = GLECMA_UNDEFINED;
    (void)glecma_slots_get(agent, w->callback, 0, &fn);
    if (r == GRCORE_OK && pump.end == GLECMA_PUMP_IDLE && glecma_value_is_undefined(fn)) {
      return NULL; // nothing is left that could run
    }
  }
}

static GCU_THREAD_FUNC_RETURN_T GCU_THREAD_FUNC_CALLING_CONVENTION peer_main(GCU_THREAD_FUNC_ARG_T arg) {
  Peer * p = arg;
  Cluster * c = p->cluster;
  World w;
  const char * failure = "an agent's world could not be made";
  if (world_open(&w, c->group, true)) {
    w.peer = p;
    w.cluster = c;
    current_world = &w;
    failure = peer_run(&w, p);
    current_world = NULL;
  }
  GCU_MUTEX_LOCK(c->mutex);
  GRCORE_Port * port = p->port;
  p->port = NULL;
  p->started = p->ended = true;
  const bool over = c->over;
  (void)gcu_cond_broadcast(&c->changed);
  GCU_MUTEX_UNLOCK(c->mutex);
  if (port != NULL) {
    grcore_port_release(port);
  }
  glecma_unit_release(w.unit);
  world_close(&w);
  if (failure != NULL && !over) {
    cluster_end(c, failure);
  }
  return 0;
}

/* ---- The functions ---- */

static GLECMA_Value argument(GLECMA_Agent * agent, GLECMA_Handle arguments, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  return glecma_slots_get(agent, arguments, i, &v) == GLECMA_OK ? v : GLECMA_UNDEFINED;
}

static GLECMA_Result native_agent_start(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  Cluster * c = current_world->cluster;
  const GLECMA_Value text = argument(agent, arguments, 0);
  int n = 0;
  for (const Peer * q = c->peers; q != NULL; q = q->next) {
    n++;
  }
  if (!glecma_value_is_string(text) || n == MAX_PEERS) {
    return glecma_throw_error(agent, out, GLECMA_ERROR_TYPE, "agent.start needs a string, and starts no more than 32 agents", failure);
  }
  Peer * p = calloc(1, sizeof(*p));
  p->cluster = c;
  p->source = utf8_of_string(text, &p->length);
  GCU_MUTEX_LOCK(c->mutex);
  if (c->started == 0) {
    c->started = gcu_clock_monotonic_ms();
  }
  const bool started = !c->over && gcu_thread_create(&p->thread, peer_main, p) == 0;
  if (started) {
    p->next = c->peers;
    c->peers = p;
    while (!p->started && !c->over) {
      (void)gcu_cond_wait(&c->changed, &c->mutex);
    }
  }
  GCU_MUTEX_UNLOCK(c->mutex);
  if (!started) {
    free(p->source);
    free(p);
    return glecma_throw_error(agent, out, GLECMA_ERROR_PLAIN, "no agent could be started", failure);
  }
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

/* Blocks until each agent has retrieved it. One that has ended or is leaving will not. */
static GLECMA_Result native_agent_broadcast(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  Cluster * c = current_world->cluster;
  const GLECMA_Value buffer = argument(agent, arguments, 0), value = argument(agent, arguments, 1);
  const GLECMA_DataBlock * block = glecma_value_is_shared_buffer(agent, buffer) ? glecma_buffer_block(agent, buffer) : NULL;
  if (block == NULL) {
    return glecma_throw_error(agent, out, GLECMA_ERROR_TYPE, "agent.broadcast needs a SharedArrayBuffer", failure);
  }
  bool exact = true;
  for (Peer * p = c->peers; p != NULL; p = p->next) {
    GCU_MUTEX_LOCK(c->mutex);
    while (p->mail && !p->ended && !p->leaving && !c->over) {
      (void)gcu_cond_wait(&c->changed, &c->mutex);
    }
    GRCORE_Port * port = NULL;
    if (!p->mail && !p->ended && !p->leaving && !c->over) {
      grcore_region_retain(block->region);
      p->region = block->region;
      p->max_length = glecma_buffer_max_length(agent, buffer);
      p->bigint = glecma_value_is_bigint(value);
      p->integer = p->bigint ? glecma_bigint_value_to_int64(value, &exact) : 0;
      p->number = glecma_value_is_number(value) ? glecma_number_value(value) : 0;
      p->mail = true;
      grcore_port_retain(port = p->port);
    }
    GCU_MUTEX_UNLOCK(c->mutex);
    if (port != NULL) {
      (void)grcore_port_post(port, p->kind);
      grcore_port_release(port);
    }
  }
  GCU_MUTEX_LOCK(c->mutex);
  for (const Peer * p = c->peers; p != NULL; p = p->next) {
    while (p->mail && !p->ended && !p->leaving && !c->over) {
      (void)gcu_cond_wait(&c->changed, &c->mutex);
    }
  }
  GCU_MUTEX_UNLOCK(c->mutex);
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

static GLECMA_Result native_agent_receive(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  if (current_world->peer == NULL || !glecma_is_callable(agent, argument(agent, arguments, 0))) {
    return glecma_throw_error(agent, out, GLECMA_ERROR_TYPE, "agent.receiveBroadcast needs a function, in an agent that was started", failure);
  }
  (void)glecma_slots_set(agent, current_world->callback, 0, argument(agent, arguments, 0));
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

/* A value that is no string is converted, when that runs no script. */
static GLECMA_Result native_agent_report(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  GLECMA_Value v = argument(agent, arguments, 0);
  GLECMA_Handle text = GLECMA_NO_HANDLE;
  GLECMA_ConvStatus status = GLECMA_CONV_DONE;
  GLECMA_Result s;
  bool exact = false;
  if (glecma_value_is_bigint(v)) {
    char digits[24];
    snprintf(digits, sizeof(digits), "%lld", (long long)glecma_bigint_value_to_int64(v, &exact));
    status = exact ? GLECMA_CONV_DONE : GLECMA_CONV_DECLINED;
    s = glecma_string_from_latin1(agent, (const uint8_t *)digits, strlen(digits), &text, failure);
  } else {
    s = glecma_fast_to_string(agent, v, &text, &status, failure);
  }
  if (s != GLECMA_OK) {
    return s;
  }
  if (status != GLECMA_CONV_DONE) {
    return glecma_throw_error(agent, out, GLECMA_ERROR_TYPE, "agent.report takes a primitive, and a BigInt of no more than 64 bits", failure);
  }
  (void)glecma_handle_get(agent, text, &v);
  const uint32_t n = glecma_string_value_length(v);
  Report * r = malloc(sizeof(*r) + n * sizeof(r->units[0]));
  r->next = NULL;
  r->length = n;
  for (uint32_t i = 0; i < n; i++) {
    r->units[i] = glecma_string_value_unit_at(v, i);
  }
  Cluster * c = current_world->cluster;
  GCU_MUTEX_LOCK(c->mutex);
  *c->last_report = r;
  c->last_report = &r->next;
  GCU_MUTEX_UNLOCK(c->mutex);
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

static GLECMA_Result native_agent_get_report(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  (void)arguments;
  Cluster * c = current_world->cluster;
  GCU_MUTEX_LOCK(c->mutex);
  Report * r = c->reports; // the pair's own thread is the only one to take one
  GCU_MUTEX_UNLOCK(c->mutex);
  if (r == NULL) {
    return glecma_done_value(agent, out, GLECMA_NULL, failure);
  }
  GLECMA_Handle text = GLECMA_NO_HANDLE;
  GLECMA_Value v = GLECMA_UNDEFINED;
  const GLECMA_Result s = glecma_string_from_utf16(agent, r->units, (uint32_t)r->length, &text, failure);
  if (s != GLECMA_OK) {
    return s;
  }
  (void)glecma_handle_get(agent, text, &v);
  GCU_MUTEX_LOCK(c->mutex);
  c->reports = r->next;
  if (c->reports == NULL) {
    c->last_report = &c->reports;
  }
  GCU_MUTEX_UNLOCK(c->mutex);
  free(r);
  return glecma_done_value(agent, out, v, failure);
}

static GLECMA_Result native_agent_sleep(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  const GLECMA_Value v = argument(agent, arguments, 0);
  const double ms = glecma_value_is_number(v) ? glecma_number_value(v) : 0;
  const int64_t until = gcu_clock_monotonic_ms() + (ms > 0 && ms < 1e6 ? (int64_t)ms : 0);
  Cluster * c = current_world->cluster;
  GCU_MUTEX_LOCK(c->mutex);
  uint64_t left = 0;
  while (!c->over && (left = gcu_clock_ms_until(until)) != 0) {
    (void)gcu_cond_timedwait(&c->changed, &c->mutex, (int)left);
  }
  GCU_MUTEX_UNLOCK(c->mutex);
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

static GLECMA_Result native_agent_now(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  (void)arguments;
  return glecma_done_value(agent, out, glecma_number((double)gcu_clock_monotonic_ns() / 1e6), failure);
}

/* ---- Timers of the pair's own agent ---- */

/* The helper file of the asynchronous tests asks for `setTimeout`, and makes one of `Date` and a loop of promises where there is
 * none. That one would take the processor from the agents it waits for. */
static GLECMA_Result native_set_timeout(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  World * w = current_world;
  const GLECMA_Value fn = argument(agent, arguments, 0), delay = argument(agent, arguments, 1);
  uint32_t i = 0;
  while (i < MAX_TIMERS && w->timer[i].order != 0) {
    i++;
  }
  if (i == MAX_TIMERS || !glecma_is_callable(agent, fn)) {
    return glecma_throw_error(agent, out, GLECMA_ERROR_TYPE, "setTimeout needs a function, and holds no more than 64", failure);
  }
  const double ms = glecma_value_is_number(delay) ? glecma_number_value(delay) : 0;
  const GLECMA_Result s = glecma_slots_set(agent, w->timers, i, fn);
  if (s != GLECMA_OK) {
    return s;
  }
  w->timer[i].at = glecma_agent_now(agent) + (ms > 0 && ms < 1e6 ? (int64_t)(ms * 1e6) : 0);
  w->timer[i].order = ++w->timers_set;
  return glecma_done_value(agent, out, glecma_number((double)w->timer[i].order), failure);
}

static bool timers_install(World * w, GLECMA_Handle realm, GLECMA_Handle global) {
  static const GLECMA_Native entry = {sizeof(GLECMA_Native), 2, "setTimeout", native_set_timeout};
  GLECMA_Handle fn = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE;
  return glecma_realm_intrinsic(w->agent, realm, GLECMA_INTRINSIC_FUNCTION_PROTOTYPE, &proto, NULL, NULL) == GLECMA_OK &&
      glecma_slots_new(w->agent, MAX_TIMERS, &w->timers, NULL) == GLECMA_OK &&
      glecma_native_function_new(w->agent, &entry, proto, &fn, NULL) == GLECMA_OK &&
      define_data(w->agent, global, entry.name, fn);
}

/* The next timer, or MAX_TIMERS. */
static uint32_t timer_next(const World * w) {
  uint32_t next = MAX_TIMERS;
  for (uint32_t i = 0; i < MAX_TIMERS; i++) {
    if (w->timer[i].order != 0 && (next == MAX_TIMERS || w->timer[i].at < w->timer[next].at ||
                                      (w->timer[i].at == w->timer[next].at && w->timer[i].order < w->timer[next].order))) {
      next = i;
    }
  }
  return next;
}

/* Prepares the call of a timer's function, a run of its own, and frees the timer. */
static bool timer_fire(World * w, uint32_t i) {
  GLECMA_Agent * agent = w->agent;
  GLECMA_Handle callback = GLECMA_NO_HANDLE;
  GLECMA_Value fn = GLECMA_UNDEFINED;
  if (glecma_scope_open(agent, NULL) != GLECMA_OK) {
    return false;
  }
  w->timer[i].order = 0;
  const bool ok = glecma_slots_get(agent, w->timers, i, &fn) == GLECMA_OK && glecma_handle_new(agent, fn, &callback, NULL) == GLECMA_OK &&
      glecma_slots_set(agent, w->timers, i, GLECMA_UNDEFINED) == GLECMA_OK &&
      glecma_run_prepare_call(agent, callback, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, NULL) == GLECMA_OK;
  (void)glecma_scope_close(agent);
  return ok;
}

/* What the script of an asynchronous test leaves: its jobs, waits and timers, until it has given its verdict or none is left. */
static GRCORE_Result pump_pair(World * w, GRCORE_Outcome * outcome) {
  for (;;) {
    const uint32_t next = timer_next(w);
    if (next != MAX_TIMERS && w->timer[next].at <= glecma_agent_now(w->agent)) {
      const GRCORE_Result fired = timer_fire(w, next) ? run_through(w, glecma_agent_entry, w->agent, outcome) : GRCORE_ERR_INVALID;
      if (fired != GRCORE_OK || *outcome != GRCORE_OUTCOME_FINISHED || async_verdict[0] != '\0') {
        return fired;
      }
      continue;
    }
    GLECMA_Pump pump = {w->agent, next != MAX_TIMERS, next != MAX_TIMERS ? w->timer[next].at : INT64_MAX, GLECMA_PUMP_IDLE};
    if (glecma_pump_prepare(w->agent, NULL) != GLECMA_OK) {
      return GRCORE_ERR_INVALID;
    }
    w->pump = &pump;
    const GRCORE_Result r = run_through(w, glecma_agent_pump, &pump, outcome);
    w->pump = NULL;
    if (r != GRCORE_OK || *outcome != GRCORE_OUTCOME_FINISHED || async_verdict[0] != '\0' ||
        (pump.end == GLECMA_PUMP_IDLE && timer_next(w) == MAX_TIMERS)) {
      return r;
    }
  }
}

/* It may still have a promise to settle, so it is not ended: it is only not waited for. */
static GLECMA_Result native_agent_leaving(GLECMA_Agent * agent, GLECMA_Handle callee, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)callee;
  (void)this_value;
  (void)arguments;
  Peer * p = current_world->peer;
  if (p != NULL) {
    GCU_MUTEX_LOCK(p->cluster->mutex);
    p->leaving = true;
    (void)gcu_cond_broadcast(&p->cluster->changed);
    GCU_MUTEX_UNLOCK(p->cluster->mutex);
  }
  return glecma_done_value(agent, out, GLECMA_UNDEFINED, failure);
}

static bool install_agents(GLECMA_Agent * agent, GLECMA_Handle object_proto, GLECMA_Handle function_proto, GLECMA_Handle host) {
  static const GLECMA_Native entries[] = {
      {sizeof(GLECMA_Native), 1, "start", native_agent_start},
      {sizeof(GLECMA_Native), 2, "broadcast", native_agent_broadcast},
      {sizeof(GLECMA_Native), 0, "getReport", native_agent_get_report},
      {sizeof(GLECMA_Native), 1, "receiveBroadcast", native_agent_receive},
      {sizeof(GLECMA_Native), 1, "report", native_agent_report},
      {sizeof(GLECMA_Native), 1, "sleep", native_agent_sleep},
      {sizeof(GLECMA_Native), 0, "leaving", native_agent_leaving},
      {sizeof(GLECMA_Native), 0, "monotonicNow", native_agent_now},
  };
  const size_t first = current_world->peer == NULL ? 0 : 3, last = current_world->peer == NULL ? 3 : 5;
  GLECMA_Handle object = GLECMA_NO_HANDLE, fn = GLECMA_NO_HANDLE;
  bool ok = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, object_proto, &object, NULL) == GLECMA_OK;
  for (size_t i = 0; ok && i < sizeof(entries) / sizeof(entries[0]); i++) {
    if ((i >= first && i < last) || i == 5 || i == 7 || (i == 6 && current_world->peer != NULL)) {
      ok = glecma_native_function_new(agent, &entries[i], function_proto, &fn, NULL) == GLECMA_OK &&
          define_data(agent, object, entries[i].name, fn);
    }
  }
  return ok && define_data(agent, host, "agent", object);
}

#endif /* GHOTI_IO_GLECMA_TESTS_T262_AGENTS_H */
