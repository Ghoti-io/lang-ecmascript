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
 * The kernels of Proxy, Proxy.revocable and a revocation function (clauses
 * 28.2.1.1 and 28.2.2), which run no script.
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "interp/kernel.h"

#include "agent/agent_internal.h"
#include "builtins/builtins.h"
#include "key/key.h"
#include "object/islots.h"
#include "object/methods.h"
#include "object/object.h"
#include "object/proxy.h"
#include "realm/realm.h"
#include "value/value.h"

static GLECMA_KernelStatus throw_code(GLECMA_KernelCall * call, uint32_t code) {
  GLECMA_Outcome o = GLECMA_OUTCOME_INIT;
  if (glecma_outcome_prepare(call->agent, &o, NULL) == GLECMA_OK &&
      glecma_throw_code(call->agent, &o, code, NULL, NULL) == GLECMA_OK) {
    return GLECMA_KSTATUS_THREW;
  }
  call->failure = GLECMA_ERR_OOM;
  return GLECMA_KSTATUS_RETRY_MEMORY;
}

// ProxyCreate (clause 10.5.14) of the two operands, into call->result.
static GLECMA_KernelStatus create(GLECMA_KernelCall * call) {
  GLECMA_Value target = GLECMA_UNDEFINED, handler = GLECMA_UNDEFINED;
  if (call->argc != 2 || glecma_handle_get(call->agent, call->args[0], &target) != GLECMA_OK ||
      glecma_handle_get(call->agent, call->args[1], &handler) != GLECMA_OK) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_object(target) || !glecma_value_is_object(handler)) {
    return throw_code(call, GLECMA_ERROR_CODE_NOT_AN_OBJECT);
  }
  call->failure = glecma_proxy_create(call->agent, call->args[0], call->args[1], &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}

/* proxy_construct(target, handler): new Proxy (clause 28.2.1.1). */
GLECMA_KernelStatus glecma_kernel_proxy_construct(GLECMA_KernelCall * call) {
  return create(call);
}

/* proxy_revocable(target, handler): Proxy.revocable (clause 28.2.2.1): the proxy and its revocation function, as the
 * two properties of a new ordinary object. */
GLECMA_KernelStatus glecma_kernel_proxy_revocable(GLECMA_KernelCall * call) {
  GLECMA_KernelStatus status = create(call);
  if (status != GLECMA_KSTATUS_DONE) {
    return status;
  }
  GLECMA_Agent * agent = call->agent;
  const GLECMA_Handle proxy = call->result;
  GLECMA_Handle revoke = GLECMA_NO_HANDLE, realm = GLECMA_NO_HANDLE, proto = GLECMA_NO_HANDLE,
      result = GLECMA_NO_HANDLE;
  bool populated = false;
  GLECMA_Result r = glecma_builtin_revoker_new(agent, proxy, &revoke, NULL);
  if (r == GLECMA_OK) {
    r = glecma_realm_current(agent, &realm, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_realm_intrinsic(agent, realm, GLECMA_INTRINSIC_OBJECT_PROTOTYPE, &proto, &populated, NULL);
  }
  if (r == GLECMA_OK) {
    r = glecma_object_new(agent, GLECMA_OBJECT_TYPE_ORDINARY, proto, &result, NULL);
  }
  static const char * const names[2] = {"proxy", "revoke"};
  for (uint32_t i = 0; r == GLECMA_OK && i < 2; i++) {
    GLECMA_Handle key;
    r = glecma_key_from_latin1(agent, (const uint8_t *)names[i], i == 0 ? 5u : 6u, &key, NULL);
    if (r == GLECMA_OK) {
      GLECMA_PropertyDescriptor d = {GLECMA_DESC_VALUE | GLECMA_DESC_WRITABLE | GLECMA_DESC_ENUMERABLE |
                                         GLECMA_DESC_CONFIGURABLE,
          true, true, true, i == 0 ? proxy : revoke, GLECMA_NO_HANDLE, GLECMA_NO_HANDLE};
      bool ok = false;
      r = glecma_object_define_own_property(agent, result, key, &d, &ok, NULL);
    }
  }
  if (r != GLECMA_OK) {
    call->failure = r;
    return GLECMA_KSTATUS_RETRY_MEMORY;
  }
  call->result = result;
  return GLECMA_KSTATUS_DONE;
}

/* proxy_revoke(F): a revocation function (clause 28.2.2.1): the proxy it was made for loses its target and handler,
 * the first time. */
GLECMA_KernelStatus glecma_kernel_proxy_revoke(GLECMA_KernelCall * call) {
  GLECMA_Value function = GLECMA_UNDEFINED, proxy = GLECMA_UNDEFINED;
  if (call->argc != 1 || glecma_handle_get(call->agent, call->args[0], &function) != GLECMA_OK ||
      !glecma_islot_get(call->agent, function, GLECMA_ISLOT_REVOCABLE_PROXY, &proxy)) {
    return GLECMA_KSTATUS_NOT_APPLICABLE;
  }
  if (!glecma_value_is_null(proxy)) {
    glecma_proxy_revoke(call->agent, proxy);
    GLECMA_Handle null_handle = GLECMA_NO_HANDLE;
    GLECMA_Result r = glecma_handle_new(call->agent, GLECMA_NULL, &null_handle, NULL);
    if (r == GLECMA_OK) {
      r = glecma_islot_set(call->agent, call->args[0], GLECMA_ISLOT_REVOCABLE_PROXY, null_handle, NULL);
    }
    if (r != GLECMA_OK) {
      call->failure = r;
      return GLECMA_KSTATUS_RETRY_MEMORY;
    }
  }
  call->failure = glecma_handle_new(call->agent, GLECMA_UNDEFINED, &call->result, NULL);
  return call->failure == GLECMA_OK ? GLECMA_KSTATUS_DONE : GLECMA_KSTATUS_RETRY_MEMORY;
}
