#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-only
#
# run-arm.sh LOG SHARD COMMAND [ARG ...]: one arm of the unit suites or of a torture gate, which may
# run beside others: COMMAND under run-gtest-full.sh, its output in LOG rather
# than interleaved. SHARD is "-" for the whole suite or "i/n" for shard i of n.
# A failing arm prints its whole log; a passing one its completion line and its seconds.
set -u
log=$1
shard=$2
shift 2
mkdir -p "$(dirname "$log")"
here=$(dirname "$0")
name=$(basename "$log" .log)
if [ "$shard" = - ]; then
  shard=
fi
began=$(date +%s)
GTEST_FULL_SHARD=$shard "$here/run-gtest-full.sh" "$@" >"$log" 2>&1
status=$?
if [ "$status" -eq 0 ]; then
  printf '%s: %s, %d s\n' "$name" "$(grep '^run-gtest-full: completed' "$log" | tail -1)" $(($(date +%s) - began))
  exit 0
fi
printf '\n### %s FAILED ###\n\n' "$name"
cat "$log"
exit "$status"
