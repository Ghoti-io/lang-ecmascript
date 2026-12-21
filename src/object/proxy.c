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
 * Proxy exotic objects (object/proxy.h).
 */

#include <ghoti.io/lang-ecmascript/macros.h>

#include "object/proxy.h"

#include "agent/agent_internal.h"
#include "heap/heap.h"
#include "object/array.h"
#include "object/function.h"
#include "object/object_internal.h"
#include "value/value.h"

/** @brief The object's own words: null both once revoked. */
typedef struct {
  GLECMA_Value target;
  GLECMA_Value handler;
} ProxyTail;

static void proxy_trace(GRHEAP_Tracer * tracer, void * payload) {
  GLECMA_Object * o = payload;
  glecma_object_trace_common(tracer, o);
  ProxyTail * t = glecma_object_tail(o);
  grheap_trace_word(tracer, &t->target);
  grheap_trace_word(tracer, &t->handler);
}

// The two words are traced references, which an image carries itself.
static GRHEAP_Result proxy_snapshot(GRCORE_Context * context, void * payload, GRHEAP_ImageWriter * writer) {
  (void)context;
  (void)payload;
  (void)writer;
  return GRHEAP_OK;
}

static GRHEAP_Result proxy_restore(GRCORE_Context * context, void * payload, GRHEAP_ImageReader * reader,
    void * user) {
  (void)context;
  (void)payload;
  (void)reader;
  (void)user;
  return GRHEAP_OK;
}

static const GRHEAP_Type proxy_type = GRHEAP_TYPE_INIT_CODEC("lang-ecmascript proxy",
    GLECMA_OBJECT_HEADER + sizeof(ProxyTail), proxy_trace, NULL, NULL, proxy_snapshot, proxy_restore,
    &glecma_value_codec);

const GRHEAP_Type * glecma_proxy_heap_type(void) {
  return &proxy_type;
}

/* ---- The method table ------------------------------------------------------------------------- */

// Each method hands the whole clause to its routine: nothing observable happens here.
static GLECMA_Result proxy_delegate(GLECMA_Agent * agent, GLECMA_Outcome * out, uint32_t routine, uint32_t n,
    const GLECMA_Handle * handles, GLECMA_Failure * failure) {
  return glecma_delegate_routine(agent, out, routine, n, handles, NULL, failure);
}

#define DELEGATE_1(fn, routine)                                                                                  \
  static GLECMA_Result fn(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Outcome * out,                      \
      GLECMA_Failure * failure) {                                                                                \
    const GLECMA_Handle a[1] = {object};                                                                         \
    return proxy_delegate(agent, out, routine, 1, a, failure);                                                   \
  }
#define DELEGATE_2(fn, routine)                                                                                  \
  static GLECMA_Result fn(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle x, GLECMA_Outcome * out,     \
      GLECMA_Failure * failure) {                                                                                \
    const GLECMA_Handle a[2] = {object, x};                                                                      \
    return proxy_delegate(agent, out, routine, 2, a, failure);                                                   \
  }

DELEGATE_1(proxy_get_prototype_of, GLECMA_ROUTINE_PROXY_GET_PROTOTYPE_OF)
DELEGATE_2(proxy_set_prototype_of, GLECMA_ROUTINE_PROXY_SET_PROTOTYPE_OF)
DELEGATE_1(proxy_is_extensible, GLECMA_ROUTINE_PROXY_IS_EXTENSIBLE)
DELEGATE_1(proxy_prevent_extensions, GLECMA_ROUTINE_PROXY_PREVENT_EXTENSIONS)
DELEGATE_2(proxy_has_property, GLECMA_ROUTINE_PROXY_HAS_PROPERTY)
DELEGATE_2(proxy_delete_property, GLECMA_ROUTINE_PROXY_DELETE)
DELEGATE_1(proxy_own_property_keys, GLECMA_ROUTINE_PROXY_OWN_PROPERTY_KEYS)

static GLECMA_Result proxy_get_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    GLECMA_PropertyDescriptor * out_desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  (void)out_desc; // the routine's result is the descriptor object the dialect reads
  const GLECMA_Handle a[2] = {object, key};
  return proxy_delegate(agent, out, GLECMA_ROUTINE_PROXY_GET_OWN_PROPERTY, 2, a, failure);
}

static GLECMA_Result proxy_define_own_property(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key,
    const GLECMA_PropertyDescriptor * desc, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  GLECMA_Handle desc_object = GLECMA_NO_HANDLE;
  GLECMA_Result r = glecma_from_property_descriptor(agent, desc, GLECMA_NO_HANDLE, &desc_object, failure);
  if (r != GLECMA_OK) {
    return r;
  }
  const GLECMA_Handle a[3] = {object, key, desc_object};
  return proxy_delegate(agent, out, GLECMA_ROUTINE_PROXY_DEFINE_OWN_PROPERTY, 3, a, failure);
}

static GLECMA_Result proxy_get(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle receiver,
    GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_Handle a[3] = {object, key, receiver};
  return proxy_delegate(agent, out, GLECMA_ROUTINE_PROXY_GET, 3, a, failure);
}

static GLECMA_Result proxy_set(GLECMA_Agent * agent, GLECMA_Handle object, GLECMA_Handle key, GLECMA_Handle value,
    GLECMA_Handle receiver, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_Handle a[4] = {object, key, value, receiver};
  return proxy_delegate(agent, out, GLECMA_ROUTINE_PROXY_SET, 4, a, failure);
}

static GLECMA_Result proxy_call(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle this_value,
    GLECMA_Handle arguments, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_Handle a[3] = {function, this_value, arguments};
  return proxy_delegate(agent, out, GLECMA_ROUTINE_PROXY_CALL, 3, a, failure);
}

static GLECMA_Result proxy_construct(GLECMA_Agent * agent, GLECMA_Handle function, GLECMA_Handle arguments,
    GLECMA_Handle new_target, GLECMA_Outcome * out, GLECMA_Failure * failure) {
  const GLECMA_Handle a[3] = {function, arguments, new_target};
  return proxy_delegate(agent, out, GLECMA_ROUTINE_PROXY_CONSTRUCT, 3, a, failure);
}

#define PROXY_METHODS(call_entry, construct_entry)                                                               \
  {(uint32_t)sizeof(GLECMA_ObjectMethods), 0u, proxy_get_prototype_of, proxy_set_prototype_of,                   \
      proxy_is_extensible, proxy_prevent_extensions, proxy_get_own_property, proxy_define_own_property,          \
      proxy_has_property, proxy_get, proxy_set, proxy_delete_property, proxy_own_property_keys, call_entry,      \
      construct_entry}

static const GLECMA_ObjectMethods plain_methods = PROXY_METHODS(NULL, NULL);
static const GLECMA_ObjectMethods callable_methods = PROXY_METHODS(proxy_call, NULL);
static const GLECMA_ObjectMethods constructor_methods = PROXY_METHODS(proxy_call, proxy_construct);

static const GLECMA_ObjectTypeIdentity plain_identity = {0, 0, "lang-ecmascript proxy", 1};
static const GLECMA_ObjectTypeIdentity callable_identity = {0, 0, "lang-ecmascript callable proxy", 1};
static const GLECMA_ObjectTypeIdentity constructor_identity = {0, 0, "lang-ecmascript constructor proxy", 1};

GLECMA_Result glecma_proxy_types_register(GLECMA_Agent * agent, GLECMA_Failure * failure) {
  GLECMA_Result r = GLECMA_OK;
  if (agent->proxy_type == 0) {
    r = glecma_object_type_register_entry(agent, &plain_identity, &plain_methods, NULL, &agent->proxy_type, failure);
  }
  if (r == GLECMA_OK && agent->callable_proxy_type == 0) {
    r = glecma_object_type_register_entry(agent, &callable_identity, &callable_methods, NULL,
        &agent->callable_proxy_type, failure);
  }
  if (r == GLECMA_OK && agent->constructor_proxy_type == 0) {
    r = glecma_object_type_register_entry(agent, &constructor_identity, &constructor_methods, NULL,
        &agent->constructor_proxy_type, failure);
  }
  return r;
}

/* ---- The object ------------------------------------------------------------------------------- */

GLECMA_Result glecma_proxy_create(GLECMA_Agent * agent, GLECMA_Handle target, GLECMA_Handle handler,
    GLECMA_Handle * out, GLECMA_Failure * failure) {
  const GLECMA_Value t = glecma_hv(agent, target);
  const uint32_t type = glecma_value_is_constructor(agent, t) ? agent->constructor_proxy_type
                        : glecma_is_callable(agent, glecma_hv(agent, target)) ? agent->callable_proxy_type
                                                                              : agent->proxy_type;
  GLECMA_Handle null_handle, proxy;
  GLECMA_Result r = glecma_handle_new(agent, GLECMA_NULL, &null_handle, failure);
  if (r == GLECMA_OK) {
    r = glecma_object_alloc(agent, type, &proxy_type, sizeof(ProxyTail), null_handle, &proxy, failure);
  }
  if (r != GLECMA_OK) {
    return r;
  }
  ProxyTail * tail = glecma_object_tail(glecma_cell_of(glecma_hv(agent, proxy)));
  glecma_store(agent, glecma_cell_of(glecma_hv(agent, proxy)), &tail->target, glecma_hv(agent, target));
  tail = glecma_object_tail(glecma_cell_of(glecma_hv(agent, proxy)));
  glecma_store(agent, glecma_cell_of(glecma_hv(agent, proxy)), &tail->handler, glecma_hv(agent, handler));
  *out = proxy;
  return glecma_object_ok(failure);
}

bool glecma_value_is_proxy(const GLECMA_Agent * agent, GLECMA_Value v) {
  return glecma_value_is_object(v) && grheap_type_of(agent->heap, glecma_value_cell(v)) == &proxy_type;
}

static ProxyTail * tail_of(GLECMA_Value proxy) {
  return glecma_object_tail(glecma_cell_of(proxy));
}

GLECMA_Value glecma_proxy_target(const GLECMA_Agent * agent, GLECMA_Value proxy) {
  return glecma_value_is_proxy(agent, proxy) ? tail_of(proxy)->target : GLECMA_NULL;
}

GLECMA_Value glecma_proxy_handler(const GLECMA_Agent * agent, GLECMA_Value proxy) {
  return glecma_value_is_proxy(agent, proxy) ? tail_of(proxy)->handler : GLECMA_NULL;
}

void glecma_proxy_revoke(GLECMA_Agent * agent, GLECMA_Value proxy) {
  if (glecma_value_is_proxy(agent, proxy)) {
    glecma_store(agent, glecma_cell_of(proxy), &tail_of(proxy)->target, GLECMA_NULL);
    glecma_store(agent, glecma_cell_of(proxy), &tail_of(proxy)->handler, GLECMA_NULL);
  }
}

bool glecma_is_array(const GLECMA_Agent * agent, GLECMA_Value v, bool * revoked) {
  *revoked = false;
  while (glecma_value_is_proxy(agent, v)) {
    if (glecma_proxy_target(agent, v) == GLECMA_NULL) {
      *revoked = true;
      return false;
    }
    v = glecma_proxy_target(agent, v);
  }
  return glecma_value_is_array(agent, v);
}
