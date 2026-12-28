#!/bin/sh
#
# Fail if the object model calls a function value's code.
#
# The object model (src/object) answers every internal method and abstract
# operation with one of three results: done, threw, or a delegate naming the
# call to make. It never makes that call: a getter, a setter, a native's
# entry, a [[Call]] or a [[Construct]] is performed by whoever performs the
# delegate (the test driver here, an interpreter in an embedding that has one), which is what lets
# a script value's code run with the object model's state consistent and no
# C frame of the object model below it. The call seam is src/call; only it
# reads an entry to call it. So no file of the object model may:
#
#   call the call seam      glecma_call_native( glecma_obj_call(
#                           glecma_obj_construct( glecma_op_call(
#   call through an entry   ->fn( .fn( ->call( .call( ->construct( .construct(
#   read an entry at all    ->fn ->call ->construct (and the . forms), except
#                           a test against NULL: what IsCallable and the
#                           registration checks need
#   hold an entry's type    GLECMA_NativeFn in a .c file (a local copy is a
#                           call this text cannot see)
#
# One read is allowed by name: lazy.c's materializer table, whose `fn` is a
# C routine the shape names, not a function value.
#
# The call seam itself must match the call patterns, or they have drifted
# from the code they are meant to find.
#
# Usage: check-calls.sh <root>

set -u

ROOT="${1:?usage: check-calls.sh <root>}"
SEAM="$ROOT/src/call/call.c"
CALLS='glecma_(call_native|obj_call|obj_construct|op_call)[[:space:]]*\(|(->|\.)(fn|call|construct)[[:space:]]*\('
READS='(->|\.)(fn|call|construct)\b'
NULLTEST='(->|\.)(fn|call|construct)[[:space:]]*(==|!=)[[:space:]]*NULL'
ALLOWED='materializers\[id\]\.fn'

if [ ! -f "$SEAM" ]; then
  printf 'check-calls: %s is missing; this gate is measuring nothing\n' "$SEAM" >&2
  exit 1
fi
for want in '->fn(' '->call(' '->construct(' 'glecma_obj_call('; do
  if ! grep -F -- "$want" "$SEAM" | grep -qE -- "$CALLS"; then
    printf 'check-calls: the call seam has no %s the patterns match; they no longer find a call\n' "$want" >&2
    exit 1
  fi
done

files="$(find "$ROOT/src/object" -type f \( -name '*.c' -o -name '*.inc' -o -name '*.h' \) 2>/dev/null | sort)"
if [ -z "$files" ]; then
  printf 'check-calls: no sources under %s/src/object; this gate is measuring nothing\n' "$ROOT" >&2
  exit 1
fi

status=0
count=0
for f in $files; do
  count=$((count + 1))
  hits="$(grep -nE -- "$CALLS" "$f" || true)"
  reads="$(grep -nE -- "$READS" "$f" | sed -E "s/$NULLTEST//g; s/$ALLOWED//g" | grep -E -- "$READS" || true)"
  types=""
  case "$f" in
    *.c|*.inc) types="$(grep -nE -- '\bGLECMA_NativeFn\b' "$f" || true)" ;;
  esac
  for found in "$hits" "$reads" "$types"; do
    if [ -n "$found" ]; then
      printf '%s\n' "$found" | while IFS= read -r line; do
        printf 'check-calls: %s:%s: the object model reaches a function value'"'"'s code\n' "$f" "$line" >&2
      done
      status=1
    fi
  done
done
if [ "$status" -eq 0 ]; then
  printf 'check-calls: %d files of the object model, none calls a function value'"'"'s code\n' "$count"
fi
exit "$status"
