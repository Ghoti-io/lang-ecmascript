#!/bin/sh
#
# Runs each script of tests/data/builtins/ on the execution host (tests/t262/t262_exec.c) in both modes and fails
# unless every one passes: the minimal intrinsics' own behavior, which the test262 score reaches only in bulk. Each
# script runs again paused at every poll and at every seventh, resuming at once (GLECMA_TEST_PAUSE_EVERY): a poll lands
# inside a getter, a coercion, an iterator step, a callback passed to a built-in and a routine reached by a delegate,
# and the answer must not change.
#
# Usage: check-builtin-scripts.sh <t262_exec binary> <root>

set -eu
EXEC="${1:?usage: check-builtin-scripts.sh <t262_exec> <root>}"
ROOT="${2:?usage: check-builtin-scripts.sh <t262_exec> <root>}"
cd "$ROOT"
count=0
out=$(mktemp)
trap 'rm -f "$out"' EXIT
for f in tests/data/builtins/*.js; do
  modes="sloppy strict"
  # A script of sloppy code only (`with`, an arguments object that maps its parameters) says so on its first line.
  if head -n 1 "$f" | grep -q '^// flags: noStrict'; then
    modes=sloppy
  fi
  # A module (one that imports nothing: linking is not built) says so on its first line, and has no sloppy form.
  if head -n 1 "$f" | grep -q '^// flags: module'; then
    modes=module
  fi
  for mode in $modes; do
    flags=-
    # A script that settles through the job queue says so on its first line, and reports through $DONE as test262's do.
    if head -n 1 "$f" | grep -q '^// flags: async'; then
      flags=async
    fi
    if head -n 1 "$f" | grep -q '^// flags: module async'; then
      flags=async
    fi
    # A script that runs a nested script ($262.evalScript, createRealm) is in an opaque host operation, which declares a C
    # segment and cannot pause (documentation/design.md, "Host operations"), so it is not paused.
    everys="0 1 7"
    if grep -q '\$262' "$f"; then
      everys=0
    fi
    for every in $everys; do
      printf '%s\t%s/%s\t-\t%s\t-\n' "$mode" "$ROOT" "$f" "$flags" | GLECMA_TEST_PAUSE_EVERY=$every "$EXEC" > "$out"
      if [ "$(cat "$out")" != "PASS" ]; then
        printf 'check-builtin-scripts: %s [%s, paused every %s]: %s\n' "$f" "$mode" "$every" "$(cat "$out")" >&2
        exit 1
      fi
      count=$((count + 1))
    done
  done
done
[ "$count" -gt 0 ] || { printf 'check-builtin-scripts: no script; this gate is measuring nothing\n' >&2; exit 1; }
printf 'check-builtin-scripts: %d runs passed\n' "$count"
