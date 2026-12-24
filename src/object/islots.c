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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * The internal slots of the built-in objects (object/islots.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/islots.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "object/methods.h"
#include "object/object_internal.h"
#include "object/private.h"
#include "realm/realm.h"
#include "string/str.h"

#include <string.h>

static const char * const slot_descriptions[GLECMA_ISLOT_COUNT] = {
#define GLECMA_ISLOT(id, number, description) [number] = description,
#include "object/islots.def"
#undef GLECMA_ISLOT
};

bool glecma_islot_get(const GLECMA_Agent * agent, GLECMA_Value object, uint32_t slot, GLECMA_Value * out) {
  GLECMA_Value names = glecma_realm_slot_names(agent);
  uint32_t n = 0;
  if (slot >= GLECMA_ISLOT_COUNT || !glecma_value_is_object(object) || !glecma_value_is_object(names)) {
    return false;
  }
  const GLECMA_Value * words = glecma_slots_value_words(names, &n);
  GLECMA_PrivateElement e;
  if (slot >= n || !glecma_private_element_find(agent, object, words[slot], &e)) {
    return false;
  }
  *out = e.value;
  return true;
}

// The names, made once for the agent: one private name for each row, held in a slot array of the realm table.
static GLECMA_Result ensure_names(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  if (glecma_value_is_object(glecma_realm_slot_names(agent))) {
    return GLECMA_OK;
  }
  GLECMA_Result r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle array;
  r = glecma_slots_new(agent, GLECMA_ISLOT_COUNT, &array, failure);
  for (uint32_t i = 0; r == GLECMA_OK && i < GLECMA_ISLOT_COUNT; i++) {
    GLECMA_Handle text, name;
    r = glecma_scope_open(agent, failure);
    if (r != GLECMA_OK) {
      break;
    }
    r = glecma_string_from_latin1(agent, (const uint8_t *)slot_descriptions[i], strlen(slot_descriptions[i]), &text,
        failure);
    if (r == GLECMA_OK) {
      r = glecma_private_name_new(agent, text, &name, failure);
    }
    if (r == GLECMA_OK) {
      r = glecma_slots_set(agent, array, i, glecma_hv(agent, name));
    }
    (void)glecma_scope_close(agent);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_set_slot_names(agent, array);
  }
  (void)glecma_scope_close(agent);
  return r;
}

GLECMA_Result glecma_islot_set(GLECMA_Agent * agent, GLECMA_Handle object, uint32_t slot, GLECMA_Handle value,
    GLECMA_Failure * failure) {
  if (agent == NULL || slot >= GLECMA_ISLOT_COUNT) {
    return GLECMA_ERR_INVALID;
  }
  GLECMA_Result r = ensure_names(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  r = glecma_scope_open(agent, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  GLECMA_Handle name, realm = GLECMA_NO_HANDLE;
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  GLECMA_Value ov = GLECMA_UNDEFINED, current;
  uint32_t n = 0;
  r = glecma_handle_new(agent, glecma_slots_value_words(glecma_realm_slot_names(agent), &n)[slot], &name, failure);
  if (r == GLECMA_OK) {
    r = glecma_outcome_prepare(agent, &o, failure);
  }
  (void)glecma_handle_get(agent, object, &ov);
  if (r == GLECMA_OK) {
    if (glecma_islot_get(agent, ov, slot, &current)) {
      r = glecma_private_set(agent, object, name, value, &o, failure);
    } else {
      r = glecma_private_field_add(agent, realm, object, name, value, &o, failure);
    }
  }
  if (r == GLECMA_OK && o.completion == GLECMA_THREW) {
    r = GLECMA_ERR_INVALID; // a host object that refuses private elements: no built-in slot is kept on one
  }
  (void)glecma_scope_close(agent);
  return r;
}

void glecma_islot_replace(GLECMA_Agent * agent, GLECMA_Value object, uint32_t slot, GLECMA_Value value) {
  uint32_t n = 0;
  (void)glecma_private_field_replace(agent, object, glecma_slots_value_words(glecma_realm_slot_names(agent), &n)[slot], value);
}
