#!/bin/sh
#
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
#
# Fail if anything outside the object module reaches an object's storage.
#
# Every operation on an object goes through the method table, so that an
# object whose storage is not the ordinary one (a Proxy, a typed array, a
# module namespace) is reached by the same call and the engine's other code
# never reads storage it did not make. The storage is the object module's:
# shapes, property tables, dictionaries, named stores, the accessor pair, the
# prototype info, the weak lists and the entry-info words (src/object/). A
# file outside src/object/ that names one of them reads or writes storage by a
# route the table does not see, and passes every test of the table, because
# the table is not on the path. So no file outside src/object/ may name:
#
#   GLECMA_Shape  GLECMA_Object  GLECMA_NamedStore  GLECMA_Dictionary
#   GLECMA_PropertyTable  GLECMA_AccessorPair  GLECMA_ProtoInfo
#   glecma_shape_*  glecma_dict_*  glecma_ptable_*  glecma_weak_list_*
#   glecma_proto_info_ensure  glecma_object_tail  glecma_object_alloc
#   glecma_object_trace_common  GLECMA_INFO_*  glecma_info_*
#
# A heap type's own accessor (glecma_shape_heap_type and the like, which the
# type table of a heap image lists) is not storage and is not matched. Tests
# are exempt: they call the module's entry points and probe it.
#
# Usage: check-storage.sh <root>
#   Scans <root>/src and <root>/include outside src/object/. Fails on an empty
#   population, and when the module itself no longer names the tokens.

set -u

ROOT="${1:?usage: check-storage.sh <root>}"
MODULE="$ROOT/src/object"
PATTERN='\bGLECMA_(Shape|Object|NamedStore|Dictionary|PropertyTable|AccessorPair|ProtoInfo)\b|\bglecma_(shape_(root|find|key_at|info_at|transition|new_dictionary|initial|of_object)|dict_[a-z]+|ptable_[a-z]+|weak_list_[a-z]+|proto_info_ensure|object_tail|object_alloc|object_trace_common|info_[a-z]+)\b|\bGLECMA_INFO_[A-Z_]+\b'

if [ ! -f "$MODULE/object_internal.h" ] || ! grep -qE -- "$PATTERN" "$MODULE/object_internal.h"; then
  printf 'check-storage: %s/object_internal.h is missing or names none of the storage tokens; the pattern has drifted from the code\n' "$MODULE" >&2
  exit 1
fi

files="$(find "$ROOT/src" "$ROOT/include" -type f \( -name '*.c' -o -name '*.h' \) -not -path "$MODULE/*" 2>/dev/null | sort)"
if [ -z "$files" ]; then
  printf 'check-storage: no sources outside %s; this gate is measuring nothing\n' "$MODULE" >&2
  exit 1
fi

status=0
count=0
for f in $files; do
  count=$((count + 1))
  hits="$(grep -nE -- "$PATTERN" "$f" || true)"
  if [ -n "$hits" ]; then
    printf '%s\n' "$hits" | while IFS= read -r line; do
      printf 'check-storage: %s:%s: reaches object storage outside the object module\n' "$f" "$line" >&2
    done
    status=1
  fi
done
if [ "$status" -eq 0 ]; then
  printf 'check-storage: %d files, object storage reached only inside the object module\n' "$count"
fi
exit "$status"
