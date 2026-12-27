#!/bin/sh
#
# Runs each script of tests/data/builtins/ on the execution host (tests/t262/t262_exec.c) in both modes and fails
# unless every one passes: the minimal intrinsics' own behavior, which the test262 score reaches only in bulk. Each
# script runs again paused at every poll and at every seventh, resuming at once (GLECMA_TEST_PAUSE_EVERY): a poll lands
# inside a getter, a coercion, an iterator step, a callback passed to a built-in and a routine reached by a delegate,
# and the answer must not change.
#
# The runs go side by side, one for each processor (GLECMA_SCRIPT_JOBS sets another number).
#
# Usage: check-builtin-scripts.sh <t262_exec binary> <root>

set -eu
if [ "${1:-}" = --one ]; then # --one <t262_exec> <root> <mode> <file> <flags> <every>: one run, for xargs below
  said=$(printf '%s\t%s/%s\t-\t%s\t-\n' "$4" "$3" "$5" "$6" | GLECMA_TEST_PAUSE_EVERY=$7 "$2") || said="$said (exit $?)"
  said=$(printf '%s' "$said" | tr -d '\r') # a Windows build ends its lines with CR LF
  [ "$said" != PASS ] || exit 0
  printf 'check-builtin-scripts: %s [%s, paused every %s]: %s\n' "$5" "$4" "$7" "$said" >&2
  exit 1
fi
EXEC="${1:?usage: check-builtin-scripts.sh <t262_exec> <root>}"
ROOT="${2:?usage: check-builtin-scripts.sh <t262_exec> <root>}"
cd "$ROOT"
runs=$(mktemp)
trap 'rm -f "$runs"' EXIT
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
      printf '%s %s %s %s\n' "$mode" "$f" "$flags" "$every" >> "$runs"
    done
  done
done
count=$(grep -c . "$runs") || true
[ "$count" -gt 0 ] || { printf 'check-builtin-scripts: no script; this gate is measuring nothing\n' >&2; exit 1; }
jobs=${GLECMA_SCRIPT_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}
xargs -n 4 -P "$jobs" sh "$0" --one "$EXEC" "$ROOT" < "$runs" || exit 1
printf 'check-builtin-scripts: %d runs passed\n' "$count"
