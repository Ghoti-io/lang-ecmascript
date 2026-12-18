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
 * ToObject of a primitive (wrapper.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/wrapper.h"

#include "agent/agent_internal.h"
#include "object/islots.h"
#include "object/object.h"
#include "object/object_internal.h"
#include "object/string_object.h"
#include "realm/realm.h"
#include "value/value.h"

GLECMA_Result glecma_to_object_value(GLECMA_Agent * agent, GLECMA_Handle value, GLECMA_Handle * out,
    GLECMA_Failure * failure) {
  GLECMA_Value v = GLECMA_UNDEFINED;
  if (glecma_handle_get(agent, value, &v) != GLECMA_OK) {
    return glecma_object_invalid(failure, "A value handle that is not valid");
  }
  if (glecma_value_is_object(v)) {
    *out = value;
    return GLECMA_OK;
  }
  GLECMA_Intrinsic which;
  uint32_t slot;
  if (glecma_value_is_boolean(v)) {
    which = GLECMA_INTRINSIC_BOOLEAN_PROTOTYPE;
    slot = GLECMA_ISLOT_BOOLEAN_DATA;
  } else if (glecma_value_is_number(v)) {
    which = GLECMA_INTRINSIC_NUMBER_PROTOTYPE;
    slot = GLECMA_ISLOT_NUMBER_DATA;
  } else if (glecma_value_is_symbol(v)) {
    which = GLECMA_INTRINSIC_SYMBOL_PROTOTYPE;
    slot = GLECMA_ISLOT_SYMBOL_DATA;
  } else if (glecma_value_is_bigint(v)) {
    which = GLECMA_INTRINSIC_BIG_INT_PROTOTYPE;
    slot = GLECMA_ISLOT_BIGINT_DATA;
  } else if (glecma_value_is_string(v)) {
    GLECMA_Handle realm, proto, object;
    GLECMA_Result r = glecma_realm_current(agent, &realm, failure);
    if (r == GLECMA_OK) {
      r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_STRING_PROTOTYPE, &proto, NULL, failure);
    }
    if (r == GLECMA_OK) {
      GLECMA_Value pv = GLECMA_UNDEFINED;
      (void)glecma_handle_get(agent, proto, &pv);
      if (!glecma_value_is_object(pv)) {
        return GLECMA_ERR_UNSUPPORTED; // the prototype is not built in this realm
      }
      r = glecma_string_object_create(agent, value, proto, &object, failure);
    }
    if (r == GLECMA_OK) {
      *out = object;
    }
    return r;
  } else {
    return GLECMA_ERR_UNSUPPORTED; // a value of no wrapper kind
  }
  GLECMA_Handle realm, proto, object;
  GLECMA_Result r = glecma_realm_current(agent, &realm, failure);
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, which, &proto, NULL, failure);
  }
  if (r == GLECMA_OK) {
    GLECMA_Value pv = GLECMA_UNDEFINED;
    (void)glecma_handle_get(agent, proto, &pv);
    if (!glecma_value_is_object(pv)) {
      return GLECMA_ERR_UNSUPPORTED; // the wrapper's prototype is not built in this realm
    }
    r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, &object, failure);
  }
  if (r == GLECMA_OK) {
    r = glecma_islot_set(agent, object, slot, value, failure);
  }
  if (r == GLECMA_OK) {
    *out = object;
  }
  return r;
}
