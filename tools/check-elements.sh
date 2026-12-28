#!/bin/sh
#
# Fail if anything but the element layer reaches an object's element store.
#
# Indexed elements have one layer, src/object/elements.c: the forms, the
# going-sparse rule, the caps, the masking of every index a bound check
# passed, and the clearing of vacated slots before a length falls all live
# there, and are right only if every element access goes through it. A
# second path to the store (a fast read in the object model, a builtin that
# walks a vector) would skip some of that without failing any test of the
# layer. So no file outside the layer may name the object's element field,
# take its offset, or name a store's type or layout:
#
#   ->elements  .elements           the object's field
#   offsetof(..., elements)          its offset (a JIT guard's way in)
#   ElementVector  ElementMap        the store structures
#   element_vector_type / _map_type  the store heap types, outside the
#                                    layer and its header
#
# The one other file that may name the two heap types is src/agent/image.c: its
# table lists every heap type of the engine by its accessor, so that a heap image
# can name the type of each object it holds. It lists the accessor and nothing of
# the store (the field, the offset and the structures stay forbidden there).
#
# The layer's header, src/object/elements.h, declares the types the heap
# registers and the form offset a guard reads; it is exempt with the layer.
# Tests are exempt: they call the layer's entry points and probe it.
#
# Usage: check-elements.sh <root>
#   Scans <root>/src, <root>/include and <root>/bench. Fails on an empty
#   population, and when the layer itself is missing.

set -u

ROOT="${1:?usage: check-elements.sh <root>}"
LAYER="$ROOT/src/object/elements.c"
HEADER="$ROOT/src/object/elements.h"

if [ ! -f "$LAYER" ] || [ ! -f "$HEADER" ]; then
  printf 'check-elements: %s or its header is missing; this gate is measuring nothing\n' "$LAYER" >&2
  exit 1
fi
# The layer must itself name the field, or the patterns below have drifted
# from the code they are meant to find.
if ! grep -qE -- '->elements\b' "$LAYER"; then
  printf 'check-elements: the layer never names ->elements; the pattern no longer matches the field\n' >&2
  exit 1
fi

files="$(find "$ROOT/src" "$ROOT/include" "$ROOT/bench" -type f \( -name '*.c' -o -name '*.inc' -o -name '*.h' \) 2>/dev/null | sort)"
if [ -z "$files" ]; then
  printf 'check-elements: no sources under %s; this gate is measuring nothing\n' "$ROOT" >&2
  exit 1
fi

status=0
count=0
for f in $files; do
  count=$((count + 1))
  case "$f" in
    "$LAYER" | "$HEADER") continue ;;
  esac
  pattern='(->|\.)elements\b|offsetof[[:space:]]*\([^)]*\belements\b|\bGLECMA_Element(Vector|Map)\b|\bElement(Vector|Map)\b|glecma_element_(vector|map)_type'
  case "$f" in
    "$ROOT/src/agent/image.c") pattern='(->|\.)elements\b|offsetof[[:space:]]*\([^)]*\belements\b|\bGLECMA_Element(Vector|Map)\b|\bElement(Vector|Map)\b' ;;
  esac
  hits="$(grep -nE -- "$pattern" "$f" || true)"
  if [ -n "$hits" ]; then
    printf '%s\n' "$hits" | while IFS= read -r line; do
      printf 'check-elements: %s:%s: reaches the element store outside the element layer\n' "$f" "$line" >&2
    done
    status=1
  fi
done
if [ "$status" -eq 0 ]; then
  printf 'check-elements: %d files, the element store reached only through the element layer\n' "$count"
fi
exit "$status"
