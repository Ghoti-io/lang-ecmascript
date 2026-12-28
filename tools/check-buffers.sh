#!/bin/sh
#
# Fail if anything but the element layer of buffers reaches a data block's bytes.
#
# src/buffer/element.h is the one place that turns a position into an address inside a buffer: it masks the position
# after the caller's check, uses the relaxed operations for a shared block, does an unaligned access by a defined copy,
# and has an answer for a buffer with no bytes. A kernel that formed `base + i` itself would skip some of that without
# failing any test of the layer. So no file but the layer and src/buffer/block.c, which makes and moves the storage, may
# name:
#
#   ->base  .base             a block's storage, or a witness's
#   grcore_region_data        a shared block's storage
#   grcore_shared_...         an operation on shared bytes, which wants an address
#
# A few other structures have a member of that name. The files and the exact expressions are listed below, so that a new
# use in the same file is still an offence. And the layer must keep its mask: its address function is the only one in it
# that adds to a base, and it adds what grcore_index_masked answers.
#
# Tests are exempt: they read the storage to check the layer.
#
# Usage: check-buffers.sh <root>
#   Scans <root>/src, <root>/include and <root>/bench. Fails on an empty
#   population, and when the layer itself is missing.

set -u

ROOT="${1:?usage: check-buffers.sh <root>}"
LAYER="$ROOT/src/buffer/element.h"
BLOCK="$ROOT/src/buffer/block.c"
PATTERN='(->|\.)base\b|\bgrcore_region_data\b|\bgrcore_shared_'

if [ ! -f "$LAYER" ] || [ ! -f "$BLOCK" ]; then
  printf 'check-buffers: %s or %s is missing; this gate is measuring nothing\n' "$LAYER" "$BLOCK" >&2
  exit 1
fi
if ! grep -qE -- "$PATTERN" "$LAYER" || ! grep -qE -- 'grcore_region_data' "$BLOCK"; then
  printf 'check-buffers: the layer names no storage; the pattern no longer matches the code\n' >&2
  exit 1
fi

files="$(find "$ROOT/src" "$ROOT/include" "$ROOT/bench" -type f \( -name '*.c' -o -name '*.inc' -o -name '*.h' -o -name '*.def' \) 2>/dev/null | sort)"
if [ -z "$files" ]; then
  printf 'check-buffers: no sources under %s; this gate is measuring nothing\n' "$ROOT" >&2
  exit 1
fi

status=0
count=0

# The mask, in the layer's address function.
at="$(sed -n '/^static inline uint8_t \* glecma_buffer_at(/,/^}/p' "$LAYER")"
if ! printf '%s\n' "$at" | grep -qF 'return w->base + grcore_index_masked('; then
  printf 'check-buffers: %s: glecma_buffer_at does not answer a masked position\n' "$LAYER" >&2
  status=1
fi
adds="$(grep -nE -- '(->|\.)base[[:space:]]*(\+|\[)|\+[[:space:]]*[A-Za-z_]+(->|\.)base\b|(^|[^&])&[[:space:]]*[A-Za-z_]+(->|\.)base\b' "$LAYER" \
  | grep -vF 'return w->base + grcore_index_masked(' || true)"
if [ -n "$adds" ]; then
  printf 'check-buffers: %s: an address formed beside glecma_buffer_at: %s\n' "$LAYER" "$adds" >&2
  status=1
fi

for f in $files; do
  count=$((count + 1))
  allowed='^$'
  case "${f#"$ROOT"/}" in
    src/buffer/element.h | src/buffer/block.c) continue ;;
    src/agent/handles.c) allowed='scope->base|scopes\[agent->depth\]\.base|top->base' ;;
    src/interp/interp.c) allowed='\br->base|\br\.base' ;;
    src/value/value.c) allowed='^ *\.base = 0,' ;;
    bench/value_word.c) allowed='codec\.base' ;;
  esac
  hits="$(sed -E "s/$allowed//g" "$f" | grep -nE -- "$PATTERN" || true)"
  if [ -n "$hits" ]; then
    printf '%s\n' "$hits" | while IFS= read -r line; do
      printf 'check-buffers: %s:%s: reaches the bytes of a buffer outside the element layer\n' "$f" "$line" >&2
    done
    status=1
  fi
done
if [ "$status" -eq 0 ]; then
  printf 'check-buffers: %d files, the bytes of a buffer reached only through the element layer\n' "$count"
fi
exit "$status"
