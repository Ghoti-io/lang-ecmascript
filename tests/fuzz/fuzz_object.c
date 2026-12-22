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
 * The object-model harness: an input the fuzzer chose is a short program of
 * operations on four objects and twelve keys of one agent, and the engine is
 * held to what needs no reference model:
 *
 *   - after every operation each object passes the invariants checker
 *     (src/object/invariants.c: a non-configurable property stays, a
 *     non-extensible object gains no key, [[OwnPropertyKeys]] has no
 *     duplicate and the key order is the specification's);
 *   - an operation the input has the engine refuse (an allocation fails, as
 *     out of memory or by the memory budget) answers only out of memory or a
 *     limit naming `memory`, and leaves every object as it was: the same keys
 *     in the same order and every property the same, which a snapshot of
 *     them taken before the operation compares;
 *   - the open scopes are as they were.
 *
 * The first byte picks the shape and element thresholds (eight settings, so
 * that dictionaries, one-child fan-out, no inline slots and an element map
 * for everything are all reached); each operation is then four bytes: the
 * opcode (low five bits; bit 7 arms a refusal and bit 6 chooses its kind), an
 * object, a key and a value, and when a refusal is armed a fifth byte says
 * which allocation of the operation it refuses.
 *
 * Built twice: by `make fuzz-object` under libFuzzer, and by `make fuzz-replay`
 * as a plain program over the seed corpus. An invariant that does not hold
 * aborts.
 */

#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>

#include "agent/agent.h"
#include "fuzz_common.h"
#include "heap/heap.h"
#include "key/key.h"
#include "object/elements.h"
#include "object/invariants.h"
#include "object/object.h"
#include "string/str.h"

#include <ghoti.io/runtime-core/b/budget.h>
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-heap/heap.h>
#include <ghoti.io/runtime-heap/options.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// An input that breaks an invariant names the line, so that a finding is
// read from the replay's output and not only from a core.
static void object_check(int condition, int line, const char * expression) {
  if (!condition) {
    fprintf(stderr, "fuzz_object.c:%d: %s\n", line, expression);
    abort();
  }
}
#define check(condition) object_check((condition) != 0, __LINE__, #condition)

#define OBJECTS 4u
#define KEYS 12u
#define MAX_OPS 400u

typedef struct {
  uint32_t dictionary, fanout, inline_slots, dense_min, sparse_ratio;
} Setting;

static const Setting settings[8] = {
    {GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT, GLECMA_OBJECT_INLINE_SLOTS,
        GLECMA_ELEMENTS_DENSE_MIN, GLECMA_ELEMENTS_SPARSE_RATIO},
    {0, GLECMA_SHAPE_TRANSITION_FANOUT, GLECMA_OBJECT_INLINE_SLOTS, GLECMA_ELEMENTS_DENSE_MIN,
        GLECMA_ELEMENTS_SPARSE_RATIO},
    {3, GLECMA_SHAPE_TRANSITION_FANOUT, GLECMA_OBJECT_INLINE_SLOTS, GLECMA_ELEMENTS_DENSE_MIN,
        GLECMA_ELEMENTS_SPARSE_RATIO},
    {GLECMA_SHAPE_DICTIONARY_PROPERTIES, 1, GLECMA_OBJECT_INLINE_SLOTS, GLECMA_ELEMENTS_DENSE_MIN,
        GLECMA_ELEMENTS_SPARSE_RATIO},
    {GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT, 0, GLECMA_ELEMENTS_DENSE_MIN,
        GLECMA_ELEMENTS_SPARSE_RATIO},
    {GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT, 8, GLECMA_ELEMENTS_DENSE_MIN,
        GLECMA_ELEMENTS_SPARSE_RATIO},
    {GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT, GLECMA_OBJECT_INLINE_SLOTS, 0, 0},
    {GLECMA_SHAPE_DICTIONARY_PROPERTIES, GLECMA_SHAPE_TRANSITION_FANOUT, GLECMA_OBJECT_INLINE_SLOTS, 1024, 64},
};

static const char * const names[6] = {"a", "b", "c", "constructor", "length", "x"};
static const uint64_t indices[5] = {0, 1, 2, 7, 1000};

typedef struct {
  GLECMA_Agent * agent;
  GLECMA_Handle keys;  // a slot array of the twelve keys
  GLECMA_Handle pool;  // a slot array of the four objects
} Rig;

static GLECMA_Value slot(Rig * r, GLECMA_Handle array, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  check(glecma_slots_get(r->agent, array, i, &v) == GLECMA_OK);
  return v;
}

static GLECMA_Value hvalue(Rig * r, GLECMA_Handle h) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  check(glecma_handle_get(r->agent, h, &v) == GLECMA_OK);
  return v;
}

static GLECMA_Handle held(Rig * r, GLECMA_Value v) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  check(glecma_handle_new(r->agent, v, &h, NULL) == GLECMA_OK);
  return h;
}

// A word in a form that does not move: a pool object by its index, a key by
// its index, a string by its length, anything else as it is.
static uint64_t canon(Rig * r, GLECMA_Value v) {
  for (uint32_t i = 0; i < OBJECTS; i++) {
    if (v == slot(r, r->pool, i)) {
      return UINT64_C(0xA000) + i;
    }
  }
  for (uint32_t i = 0; i < KEYS; i++) {
    if (v == slot(r, r->keys, i)) {
      return UINT64_C(0xB000) + i;
    }
  }
  if (glecma_value_is_string(v)) {
    uint32_t n = 0;
    check(glecma_string_length(r->agent, held(r, v), &n) == GLECMA_OK);
    return UINT64_C(0xC0000000) + n;
  }
  if (glecma_value_is_object(v)) {
    return UINT64_C(0xDEAD);
  }
  return v;
}

// Every property of every object, and each object's key order, as words: the
// extensibility and prototype, then per key the found flag, attributes, kind,
// value or getter, setter and watch bits, then the listing of the keys.
#define LIST_MAX (KEYS + 8u)
#define PER_OBJECT (2u + KEYS * 6u + 1u + LIST_MAX)
typedef struct {
  uint64_t w[OBJECTS * PER_OBJECT];
} Snapshot;

static void snapshot(Rig * r, Snapshot * out) {
  memset(out, 0, sizeof *out);
  uint32_t at = 0;
  for (uint32_t o = 0; o < OBJECTS; o++) {
    check(glecma_scope_open(r->agent, NULL) == GLECMA_OK);
    GLECMA_Handle oh = held(r, slot(r, r->pool, o));
    bool ext = false;
    check(glecma_object_is_extensible(r->agent, oh, &ext, NULL) == GLECMA_OK);
    GLECMA_Handle proto = GLECMA_NO_HANDLE;
    check(glecma_object_get_prototype(r->agent, oh, &proto, NULL) == GLECMA_OK);
    out->w[at++] = ext;
    out->w[at++] = canon(r, hvalue(r, proto));
    for (uint32_t k = 0; k < KEYS; k++) {
      GLECMA_Value v = GLECMA_UNDEFINED;
      GLECMA_OwnPeek pk = glecma_object_peek(r->agent, slot(r, r->pool, o), slot(r, r->keys, k), &v);
      GLECMA_Value a = GLECMA_UNDEFINED, b = GLECMA_UNDEFINED;
      if (pk.found && pk.kind == GLECMA_PROP_ACCESSOR) {
        a = glecma_accessor_pair_get(v);
        b = glecma_accessor_pair_set(v);
      } else if (pk.found && pk.kind != GLECMA_PROP_LAZY) {
        a = v;
      } else if (pk.found) {
        // A lazy slot's argument: what it stands for, as a script sees it.
        a = v;
      }
      out->w[at++] = pk.found;
      out->w[at++] = pk.attributes;
      out->w[at++] = pk.found ? pk.kind : 0u;
      out->w[at++] = canon(r, a);
      out->w[at++] = canon(r, b);
      out->w[at++] = pk.watch;
    }
    GLECMA_Handle list = GLECMA_NO_HANDLE;
    check(glecma_object_own_keys(r->agent, oh, &list, NULL) == GLECMA_OK);
    uint32_t n = 0;
    check(glecma_slots_length(r->agent, list, &n) == GLECMA_OK);
    out->w[at++] = n;
    for (uint32_t i = 0; i < LIST_MAX; i++) {
      out->w[at++] = i < n ? canon(r, slot(r, list, i)) : 0u;
    }
    check(glecma_scope_close(r->agent) == GLECMA_OK);
  }
  check(at == OBJECTS * PER_OBJECT);
}

// Whether a lazy slot became the data property it stands for between two
// snapshots is no change a script can see; the snapshots take a lazy slot's
// kind as it is, so the comparison tolerates exactly that: kind lazy before,
// kind data after.
static int same_snapshot(const Snapshot * a, const Snapshot * b) {
  for (uint32_t o = 0; o < OBJECTS; o++) {
    const uint64_t * x = &a->w[o * PER_OBJECT];
    const uint64_t * y = &b->w[o * PER_OBJECT];
    for (uint32_t i = 0; i < PER_OBJECT; i++) {
      if (x[i] == y[i]) {
        continue;
      }
      uint32_t within = i - 2u;
      if (i >= 2u && within < KEYS * 6u && within % 6u == 2u && x[i] == GLECMA_PROP_LAZY && y[i] == GLECMA_PROP_DATA) {
        continue;  // the kind
      }
      if (i >= 2u && within < KEYS * 6u && within % 6u == 3u && x[i - 1] == GLECMA_PROP_LAZY &&
          y[i - 1] == GLECMA_PROP_DATA) {
        continue;  // the value a lazy slot stands for
      }
      return 0;
    }
  }
  return 1;
}

static GLECMA_Handle make_key(Rig * r, uint32_t k) {
  GLECMA_Handle h = GLECMA_NO_HANDLE;
  if (k < 6u) {
    check(glecma_key_from_latin1(r->agent, (const uint8_t *)names[k], strlen(names[k]), &h, NULL) == GLECMA_OK);
  } else if (k < 11u) {
    check(glecma_key_from_uint64(r->agent, indices[k - 6u], &h, NULL) == GLECMA_OK);
  } else {
    GLECMA_Handle d = GLECMA_NO_HANDLE;
    check(glecma_string_from_latin1(r->agent, (const uint8_t *)"sym", 3, &d, NULL) == GLECMA_OK);
    check(glecma_symbol_new(r->agent, d, &h, NULL) == GLECMA_OK);
  }
  return h;
}

static GLECMA_Value value_of(Rig * r, uint8_t b) {
  switch (b % 6u) {
    case 0: return GLECMA_UNDEFINED;
    case 1: return GLECMA_TRUE;
    case 2: return GLECMA_FALSE;
    case 3: return glecma_number_from_int32((int32_t)(b >> 3));
    default: return slot(r, r->pool, (uint32_t)(b >> 3) % OBJECTS);
  }
}

// The operations. Each returns the engine's answer for the call the input arms
// a refusal for; everything else the operation needs is made before it.
typedef struct {
  uint8_t op, obj, key, val;
  int armed;
  int kind;
  uint32_t nth;
} Step;

static GLECMA_Result operate(Rig * r, const Step * st, GLECMA_Failure * failure) {
  GLECMA_Agent * a = r->agent;
  GLECMA_Handle o = held(r, slot(r, r->pool, st->obj % OBJECTS));
  GLECMA_Handle k = held(r, slot(r, r->keys, st->key % KEYS));
  GLECMA_Handle v = held(r, value_of(r, st->val));
  GLECMA_Handle other = held(r, slot(r, r->pool, (uint32_t)(st->val >> 3) % OBJECTS));
  bool flag = false;
  GLECMA_Result result = GLECMA_OK;
  GLECMA_PropertyDescriptor d = GLECMA_PROPERTY_DESCRIPTOR_INIT;
  d.value = GLECMA_NO_HANDLE;
  d.get = GLECMA_NO_HANDLE;
  d.set = GLECMA_NO_HANDLE;
  d.writable = (st->val & 1u) != 0;
  d.enumerable = (st->val & 2u) != 0;
  d.configurable = (st->val & 4u) != 0;
  GLECMA_GetResult gr;
  GLECMA_SetResult sr;
  GLECMA_Handle keys = GLECMA_NO_HANDLE;
  uint64_t got = 0;
  switch (st->op % 14u) {
    case 0:  // define a data property
    case 1:
      d.fields = GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
      d.value = v;
      break;
    case 2:  // define an accessor
      d.fields = GLECMA_DESC_GET | GLECMA_DESC_SET | GLECMA_DESC_ENUMERABLE | GLECMA_DESC_CONFIGURABLE;
      d.get = other;
      d.set = v;
      break;
    default:
      break;
  }
  if (st->armed) {
    check(glecma_agent_set_alloc_fault(a, st->kind ? GLECMA_FAULT_BUDGET : GLECMA_FAULT_OOM, st->nth) == GLECMA_OK);
  }
  switch (st->op % 14u) {
    case 0:
    case 1:
    case 2:
      result = glecma_object_define_own_property(a, o, k, &d, &flag, failure);
      break;
    case 3:
      result = glecma_object_delete(a, o, k, &flag, failure);
      break;
    case 4:
      result = glecma_object_set(a, o, k, v, o, &sr, failure);
      break;
    case 5:
      result = glecma_object_get(a, o, k, o, &gr, failure);
      break;
    case 6:
      result = glecma_object_has_property(a, o, k, &flag, failure);
      break;
    case 7:
      result = glecma_object_own_keys(a, o, &keys, failure);
      break;
    case 8:
      result = glecma_object_set_prototype(a, o, other, &flag, failure);
      break;
    case 9:
      result = glecma_object_prevent_extensions(a, o, failure);
      break;
    case 10:
      result = glecma_object_set_integrity(a, o, (st->val & 1u) ? GLECMA_INTEGRITY_FROZEN : GLECMA_INTEGRITY_SEALED, failure);
      break;
    case 11:
      result = glecma_object_define_lazy(a, o, k, st->val & 7u, GLECMA_MATERIALIZER_TEST_DIGITS,
          glecma_number_from_int32((int32_t)st->val), &flag, failure);
      break;
    case 12: {
      static const uint64_t lengths[4] = {0, 2, 101, UINT64_C(4294967295)};
      glecma_elements_truncate(a, slot(r, r->pool, st->obj % OBJECTS), lengths[st->val % 4u], &got);
      break;
    }
    default:
      break;  // 13: a collection point, below
  }
  if (st->armed) {
    glecma_agent_set_alloc_fault(a, GLECMA_FAULT_NONE, 0);
  }
  return result;
}

static void run(const uint8_t * data, size_t size) {
  if (size < 1u) {
    return;
  }
  const Setting * setting = &settings[data[0] & 7u];
  GRCORE_Group * group = NULL;
  GRCORE_Context * ctx = NULL;
  GRHEAP_Heap * heap = NULL;
  GRCORE_Options * options = NULL;
  GRHEAP_Options * hoptions = NULL;
  check(grcore_group_create(NULL, NULL, &group) == GRCORE_OK);
  check(grcore_options_create(NULL, &options) == GRCORE_OK);
  check(grcore_context_create(group, options, &ctx) == GRCORE_OK);
  grcore_options_destroy(options);
  check(grheap_options_create(NULL, &hoptions) == GRHEAP_OK);
  check(grheap_options_set_mode(hoptions, GRHEAP_MODE_COLLECTED) == GRHEAP_OK);
  check(grheap_heap_create(ctx, hoptions, &heap) == GRHEAP_OK);
  grheap_options_destroy(hoptions);
  GLECMA_Agent * agent = NULL;
  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  check(glecma_agent_attach(ctx, &failure, &agent) == GLECMA_OK);
  GLECMA_ShapeThresholds st = {setting->dictionary, setting->fanout, setting->inline_slots};
  check(glecma_agent_set_shape_thresholds(agent, &st) == GLECMA_OK);
  GLECMA_ElementThresholds et = {setting->dense_min, setting->sparse_ratio};
  check(glecma_agent_set_element_thresholds(agent, &et) == GLECMA_OK);

  check(glecma_scope_open(agent, NULL) == GLECMA_OK);
  Rig rig;
  memset(&rig, 0, sizeof rig);
  rig.agent = agent;
  check(glecma_slots_new(agent, KEYS, &rig.keys, NULL) == GLECMA_OK);
  check(glecma_slots_new(agent, OBJECTS, &rig.pool, NULL) == GLECMA_OK);
  for (uint32_t k = 0; k < KEYS; k++) {
    check(glecma_scope_open(agent, NULL) == GLECMA_OK);
    check(glecma_slots_set(agent, rig.keys, k, hvalue(&rig, make_key(&rig, k))) == GLECMA_OK);
    check(glecma_scope_close(agent) == GLECMA_OK);
  }
  for (uint32_t i = 0; i < OBJECTS; i++) {
    check(glecma_scope_open(agent, NULL) == GLECMA_OK);
    GLECMA_Handle proto = i == 0 ? GLECMA_NO_HANDLE : held(&rig, slot(&rig, rig.pool, i - 1u));
    GLECMA_Handle o = GLECMA_NO_HANDLE;
    check(glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, &o, NULL) == GLECMA_OK);
    check(glecma_slots_set(agent, rig.pool, i, hvalue(&rig, o)) == GLECMA_OK);
    check(glecma_scope_close(agent) == GLECMA_OK);
  }
  GLECMA_Handle record = GLECMA_NO_HANDLE;
  check(glecma_handle_new(agent, GLECMA_UNDEFINED, &record, NULL) == GLECMA_OK);

  Snapshot before, after;
  size_t at = 1;
  for (unsigned n = 0; n < MAX_OPS && at + 4u <= size; n++) {
    Step step;
    step.op = data[at];
    step.obj = data[at + 1];
    step.key = data[at + 2];
    step.val = data[at + 3];
    step.armed = (step.op & 0x80u) != 0;
    step.kind = (step.op & 0x40u) != 0;
    step.nth = 1;
    at += 4u;
    if (step.armed) {
      step.nth = at < size ? 1u + (data[at] % 24u) : 1u;
      at++;
    }
    uint32_t depth = glecma_scope_depth(agent);
    if (step.armed) {
      snapshot(&rig, &before);
    }
    check(glecma_scope_open(agent, NULL) == GLECMA_OK);
    GLECMA_Failure f = GLECMA_FAILURE_INIT;
    GLECMA_Result r = (step.op % 14u) == 13u ? GLECMA_OK : operate(&rig, &step, &f);
    check(glecma_scope_close(agent) == GLECMA_OK);
    if ((step.op % 14u) == 13u) {
      check(grheap_collect(heap) == GRHEAP_OK);
    }
    check(glecma_scope_depth(agent) == depth);
    if (r != GLECMA_OK) {
      // Only a refusal the input armed, and only the two it can make.
      check(step.armed);
      check(r == GLECMA_ERR_OOM || (r == GLECMA_ERR_LIMIT && f.limit != NULL && strcmp(f.limit, "memory") == 0));
      snapshot(&rig, &after);
      // SetIntegrityLevel changes one property at a time, as the clause does,
      // so one refused part way leaves the prefix it had done (the object is
      // not extensible, some properties are sealed); every other operation
      // leaves the state it found.
      if ((step.op % 14u) != 10u) {
        if (!same_snapshot(&before, &after)) {
          fprintf(stderr, "fuzz_object.c: operation %u on object %u key %u changed the state it was refused on\n",
              step.op % 14u, step.obj % OBJECTS, step.key % KEYS);
        }
        check(same_snapshot(&before, &after));
      }
    }
    // The invariants of every object, after every operation.
    for (uint32_t o = 0; o < OBJECTS; o++) {
      check(glecma_scope_open(agent, NULL) == GLECMA_OK);
      uint32_t violations = 0;
      const char * message = NULL;
      GLECMA_Result c = glecma_invariants_check(agent, record, held(&rig, slot(&rig, rig.pool, o)), &violations,
          &message, NULL);
      check(c == GLECMA_OK);
      check(violations == 0);
      check(glecma_scope_close(agent) == GLECMA_OK);
    }
  }
  check(glecma_scope_close(agent) == GLECMA_OK);
  check(grcore_context_destroy(ctx) == GRCORE_OK);
  check(grcore_group_destroy(group) == GRCORE_OK);
}

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t * data, size_t size) {
  run(data, size);
  return 0;
}
