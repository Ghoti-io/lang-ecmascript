#!/bin/sh
#
# Runs each script of tests/data/builtins/ on the execution host (tests/t262/t262_exec.c) in both modes and fails
# unless every one passes: the minimal intrinsics' own behavior, which the test262 score reaches only in bulk.
#
# Usage: check-builtins.sh <t262_exec binary> <root>

set -eu
EXEC="${1:?usage: check-builtins.sh <t262_exec> <root>}"
ROOT="${2:?usage: check-builtins.sh <t262_exec> <root>}"
cd "$ROOT"
count=0
out=$(mktemp)
trap 'rm -f "$out"' EXIT
for f in tests/data/builtins/*.js; do
  for mode in sloppy strict; do
    flags=-
    # A script that settles through the job queue says so on its first line, and reports through $DONE as test262's do.
    if head -n 1 "$f" | grep -q '^// flags: async'; then
      flags=async
    fi
    printf '%s\t%s/%s\t-\t%s\t-\n' "$mode" "$ROOT" "$f" "$flags" | "$EXEC" > "$out"
    if [ "$(cat "$out")" != "PASS" ]; then
      printf 'check-builtins: %s [%s]: %s\n' "$f" "$mode" "$(cat "$out")" >&2
      exit 1
    fi
    count=$((count + 1))
  done
done
[ "$count" -gt 0 ] || { printf 'check-builtins: no script; this gate is measuring nothing\n' >&2; exit 1; }
printf 'check-builtins: %d runs passed\n' "$count"
