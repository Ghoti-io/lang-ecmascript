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
 * The invariant checker. See invariants.h.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "object/invariants.h"
#include "object/object_internal.h"
#include "value/equal.h"

#include <stddef.h>

#define ROW 6u

// An object row's info.
#define OBJ_EXT_KNOWN 0x1
#define OBJ_EXT 0x2
#define OBJ_PROTO_KNOWN 0x4

// A property row's info, and an observation's.
#define P_CONFIGURABLE 0x1
#define P_ENUMERABLE 0x2
#define P_WRITABLE 0x4
#define P_ACCESSOR 0x8
#define P_FOUND 0x10
#define P_DETERMINED 0x20

static int32_t info_of(GLECMA_Value v) {
  return glecma_value_is_int32(v) ? glecma_value_int32(v) : 0;
}

typedef struct {
  uint32_t count;
  const char * first;
} Verdict;

static void violated(Verdict * v, const char * message) {
  if (v->count++ == 0) {
    v->first = message;
  }
}

static GLECMA_Value word(const GLECMA_Agent * agent, GLECMA_Handle h, uint32_t i) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  (void)glecma_slots_get(agent, h, i, &v);
  return v;
}

static uint32_t length(const GLECMA_Agent * agent, GLECMA_Handle h) {
  uint32_t n = 0;
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, h, &v) != GLECMA_OK || v == GLECMA_UNDEFINED) {
    return 0;
  }
  (void)glecma_slots_length(agent, h, &n);
  return n;
}

// The index in `list` (a slot array of keys, `n` long) of `key`, or n.
static uint32_t find_key(const GLECMA_Agent * agent, GLECMA_Handle list, uint32_t n, GLECMA_Value key) {
  for (uint32_t i = 0; i < n; i++) {
    if (word(agent, list, i) == key) {
      return i;
    }
  }
  return n;
}

GLECMA_Result glecma_invariants_check(GLECMA_Agent * agent, GLECMA_Handle record, GLECMA_Handle object,
    uint32_t * out_violations, const char ** out_message, GLECMA_Failure * failure) {
  if (failure != NULL && failure->size < GLECMA_FAILURE_HEADER_SIZE) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Value rv = GLECMA_UNDEFINED, ov = GLECMA_UNDEFINED;
  uint32_t scratch = 0;
  if (agent == NULL || out_violations == NULL || out_message == NULL ||
      glecma_handle_get(agent, record, &rv) != GLECMA_OK ||
      (rv != GLECMA_UNDEFINED && glecma_slots_length(agent, record, &scratch) != GLECMA_OK) ||
      glecma_handle_get(agent, object, &ov) != GLECMA_OK || !glecma_value_is_ordinary_object(agent, ov)) {
    return glecma_object_invalid(failure, "A NULL output, a record that is not a slot array, or not an object");
  }
  Verdict verdict = {0, NULL};
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  // What the object answers now, each fact determined or not.
  GLECMA_Outcome sub = GLECMA_OUTCOME_INIT;
  bool ext_known = false, ext = false, proto_known = false, keys_known = false;
  GLECMA_Handle proto, keys = GLECMA_NO_HANDLE;
  r = glecma_handle_new(agent, GLECMA_UNDEFINED, &proto, failure);
  if (r == GLECMA_OK) {
    r = glecma_obj_is_extensible(agent, object, &sub, failure);
    ext_known = r == GLECMA_OK && sub.completion == GLECMA_DONE;
    ext = ext_known && sub.boolean;
  }
  if (r == GLECMA_OK) {
    sub = (GLECMA_Outcome)GLECMA_OUTCOME_INIT;
    r = glecma_obj_get_prototype_of(agent, object, &sub, failure);
    proto_known = r == GLECMA_OK && sub.completion == GLECMA_DONE;
    if (proto_known) {
      (void)glecma_handle_set(agent, proto, glecma_hv(agent, sub.value));
    }
  }
  if (r == GLECMA_OK) {
    sub = (GLECMA_Outcome)GLECMA_OUTCOME_INIT;
    r = glecma_obj_own_property_keys(agent, object, &sub, failure);
    keys_known = r == GLECMA_OK && sub.completion == GLECMA_DONE;
    keys = sub.value;
  }
  uint32_t nkeys = keys_known ? length(agent, keys) : 0;
  // The keys to ask about: the object's, then those recorded for it.
  uint32_t nrec = length(agent, record) / ROW;
  GLECMA_Handle probe = GLECMA_NO_HANDLE;
  uint32_t np = nkeys;
  if (r == GLECMA_OK) {
    for (uint32_t i = 0; i < nrec; i++) {
      GLECMA_Value k = word(agent, record, i * ROW + 1u);
      if (word(agent, record, i * ROW) == glecma_hv(agent, object) && k != GLECMA_HOLE &&
          find_key(agent, keys, nkeys, k) == nkeys) {
        np++;
      }
    }
    r = glecma_slots_new(agent, np, &probe, failure);
  }
  if (r == GLECMA_OK) {
    uint32_t at = 0;
    for (; at < nkeys; at++) {
      (void)glecma_slots_set(agent, probe, at, word(agent, keys, at));
    }
    for (uint32_t i = 0; i < nrec; i++) {
      GLECMA_Value k = word(agent, record, i * ROW + 1u);
      if (word(agent, record, i * ROW) == glecma_hv(agent, object) && k != GLECMA_HOLE &&
          find_key(agent, keys, nkeys, k) == nkeys) {
        (void)glecma_slots_set(agent, probe, at++, k);
      }
    }
  }
  // One observation per key: (info, value or getter, setter).
  GLECMA_Handle obs = GLECMA_NO_HANDLE, key = GLECMA_NO_HANDLE;
  if (r == GLECMA_OK) {
    r = glecma_slots_new(agent, 3u * np, &obs, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_handle_new(agent, GLECMA_UNDEFINED, &key, failure);
  }
  for (uint32_t i = 0; r == GLECMA_OK && i < np; i++) {
    (void)glecma_handle_set(agent, key, word(agent, probe, i));
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
    GLECMA_PropertyDescriptor d = {0, false, false, false, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
    r = glecma_obj_get_own_property(agent, object, key, &d, &o, failure);
    int32_t info = 0;
    if (r == GLECMA_OK && o.completion == GLECMA_DONE) {
      info = P_DETERMINED;
      if (o.boolean) {
        bool accessor = glecma_desc_is_accessor(&d);
        info |= P_FOUND | (d.configurable ? P_CONFIGURABLE : 0) | (d.enumerable ? P_ENUMERABLE : 0) |
                (accessor ? P_ACCESSOR : 0) | (!accessor && d.writable ? P_WRITABLE : 0);
        (void)glecma_slots_set(agent, obs, 3u * i + 1u, glecma_hv(agent, accessor ? d.get : d.value));
        (void)glecma_slots_set(agent, obs, 3u * i + 2u, accessor ? glecma_hv(agent, d.set) : GLECMA_UNDEFINED);
      }
    }
    (void)glecma_slots_set(agent, obs, 3u * i, glecma_number_from_int32(info));
    (void)glecma_scope_close(agent);
  }
  if (r != GLECMA_OK) {
    (void)glecma_scope_close(agent);
    return r;
  }
  GLECMA_Value self = glecma_hv(agent, object);
  // [[OwnPropertyKeys]]: no duplicate.
  for (uint32_t i = 0; i < nkeys; i++) {
    for (uint32_t j = i + 1u; j < nkeys; j++) {
      if (word(agent, keys, i) == word(agent, keys, j)) {
        violated(&verdict, "[[OwnPropertyKeys]] named a key twice");
      }
    }
  }
  // Against the record.
  bool was_nonext = false;
  for (uint32_t i = 0; i < nrec; i++) {
    if (word(agent, record, i * ROW) != self) {
      continue;
    }
    GLECMA_Value k = word(agent, record, i * ROW + 1u);
    int32_t info = info_of(word(agent, record, i * ROW + 2u));
    if (k == GLECMA_HOLE) {
      if ((info & OBJ_EXT_KNOWN) && !(info & OBJ_EXT)) {
        was_nonext = true;
        if (ext_known && ext) {
          violated(&verdict, "[[IsExtensible]] answered true after answering false");
        }
        if ((info & OBJ_PROTO_KNOWN) && proto_known &&
            !glecma_same_value(word(agent, record, i * ROW + 3u), glecma_hv(agent, proto))) {
          violated(&verdict, "[[GetPrototypeOf]] of a non-extensible object changed");
        }
      }
      continue;
    }
    if (info & P_CONFIGURABLE) {
      continue; // a configurable property may change or go
    }
    uint32_t at = find_key(agent, probe, np, k);
    int32_t now = info_of(word(agent, obs, 3u * at));
    if (keys_known && find_key(agent, keys, nkeys, k) == nkeys) {
      violated(&verdict, "[[OwnPropertyKeys]] omitted a key seen non-configurable");
    }
    if (!(now & P_DETERMINED)) {
      continue;
    }
    if (!(now & P_FOUND)) {
      violated(&verdict, "A property seen non-configurable was reported absent");
      continue;
    }
    if (now & P_CONFIGURABLE) {
      violated(&verdict, "A property seen non-configurable was reported configurable");
    }
    if ((now & P_ACCESSOR) != (info & P_ACCESSOR)) {
      violated(&verdict, "A property seen non-configurable changed its kind");
    }
    if ((now & P_ENUMERABLE) != (info & P_ENUMERABLE)) {
      violated(&verdict, "A property seen non-configurable changed [[Enumerable]]");
    }
    GLECMA_Value w1 = word(agent, record, i * ROW + 3u), w2 = word(agent, record, i * ROW + 4u);
    if (info & P_ACCESSOR) {
      if (!glecma_same_value(w1, word(agent, obs, 3u * at + 1u)) ||
          !glecma_same_value(w2, word(agent, obs, 3u * at + 2u))) {
        violated(&verdict, "A non-configurable accessor changed its getter or setter");
      }
    } else if (!(info & P_WRITABLE) && !(now & P_ACCESSOR)) {
      if (now & P_WRITABLE) {
        violated(&verdict, "A non-configurable, non-writable property was reported writable");
      }
      if (!glecma_same_value(w1, word(agent, obs, 3u * at + 1u))) {
        violated(&verdict, "A non-configurable, non-writable property changed its value");
      }
    }
  }
  if (was_nonext && keys_known) {
    for (uint32_t i = 0; i < nkeys; i++) {
      bool recorded = false;
      for (uint32_t j = 0; j < nrec && !recorded; j++) {
        recorded = word(agent, record, j * ROW) == self && word(agent, record, j * ROW + 1u) == word(agent, keys, i);
      }
      if (!recorded) {
        violated(&verdict, "A non-extensible object gained a key");
      }
    }
  }
  if (ext_known && !ext && keys_known) {
    for (uint32_t i = 0; i < nkeys; i++) {
      int32_t now = info_of(word(agent, obs, 3u * i));
      if ((now & P_DETERMINED) && !(now & P_FOUND)) {
        violated(&verdict, "[[OwnPropertyKeys]] of a non-extensible object named a key it does not have");
      }
    }
  }
  // The new record: the other objects' rows, then this object's.
  uint32_t keep = 0, add = 1;
  for (uint32_t i = 0; i < nrec; i++) {
    keep += word(agent, record, i * ROW) != self;
  }
  for (uint32_t i = 0; i < np; i++) {
    int32_t now = info_of(word(agent, obs, 3u * i));
    bool undetermined_old = false;
    if (!(now & P_DETERMINED)) {
      for (uint32_t j = 0; j < nrec && !undetermined_old; j++) {
        undetermined_old = word(agent, record, j * ROW) == self && word(agent, record, j * ROW + 1u) == word(agent, probe, i);
      }
    }
    add += undetermined_old || ((now & P_FOUND) && (!(now & P_CONFIGURABLE) || (ext_known && !ext)));
  }
  GLECMA_Handle next;
  r = glecma_slots_new(agent, (keep + add) * ROW, &next, failure);
  if (r == GLECMA_OK) {
    self = glecma_hv(agent, object); // the allocation may have moved it
    uint32_t at = 0;
    for (uint32_t i = 0; i < nrec; i++) {
      if (word(agent, record, i * ROW) != self) {
        for (uint32_t w = 0; w < ROW; w++) {
          (void)glecma_slots_set(agent, next, at * ROW + w, word(agent, record, i * ROW + w));
        }
        at++;
      }
    }
    // The object row: what is known now, or what was known before.
    int32_t oinfo = (ext_known ? OBJ_EXT_KNOWN : 0) | (ext ? OBJ_EXT : 0) | (proto_known ? OBJ_PROTO_KNOWN : 0);
    GLECMA_Value pw = glecma_hv(agent, proto);
    for (uint32_t i = 0; i < nrec && (!ext_known || !proto_known); i++) {
      if (word(agent, record, i * ROW) == self && word(agent, record, i * ROW + 1u) == GLECMA_HOLE) {
        int32_t old = info_of(word(agent, record, i * ROW + 2u));
        if (!ext_known) {
          oinfo |= old & (OBJ_EXT_KNOWN | OBJ_EXT);
        }
        if (!proto_known && (old & OBJ_PROTO_KNOWN)) {
          oinfo |= OBJ_PROTO_KNOWN;
          pw = word(agent, record, i * ROW + 3u);
        }
      }
    }
    (void)glecma_slots_set(agent, next, at * ROW, self);
    (void)glecma_slots_set(agent, next, at * ROW + 1u, GLECMA_HOLE);
    (void)glecma_slots_set(agent, next, at * ROW + 2u, glecma_number_from_int32(oinfo));
    (void)glecma_slots_set(agent, next, at * ROW + 3u, pw);
    at++;
    for (uint32_t i = 0; i < np; i++) {
      int32_t now = info_of(word(agent, obs, 3u * i));
      GLECMA_Value k = word(agent, probe, i);
      if (!(now & P_DETERMINED)) {
        for (uint32_t j = 0; j < nrec; j++) {
          if (word(agent, record, j * ROW) == self && word(agent, record, j * ROW + 1u) == k) {
            for (uint32_t w = 0; w < ROW; w++) {
              (void)glecma_slots_set(agent, next, at * ROW + w, word(agent, record, j * ROW + w));
            }
            at++;
            break;
          }
        }
        continue;
      }
      if ((now & P_FOUND) && (!(now & P_CONFIGURABLE) || (ext_known && !ext))) {
        (void)glecma_slots_set(agent, next, at * ROW, self);
        (void)glecma_slots_set(agent, next, at * ROW + 1u, k);
        (void)glecma_slots_set(agent, next, at * ROW + 2u, glecma_number_from_int32(now & 0xF));
        (void)glecma_slots_set(agent, next, at * ROW + 3u, word(agent, obs, 3u * i + 1u));
        (void)glecma_slots_set(agent, next, at * ROW + 4u, word(agent, obs, 3u * i + 2u));
        at++;
      }
    }
    (void)glecma_handle_set(agent, record, glecma_hv(agent, next));
  }
  (void)glecma_scope_close(agent);
  if (r != GLECMA_OK) {
    return r;
  }
  *out_violations = verdict.count;
  *out_message = verdict.first;
  return glecma_object_ok(failure);
}
