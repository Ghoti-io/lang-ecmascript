#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-only
#
# check-arms.sh ARM_DIR MODE EXECUTABLE ...: the arms of one run (tools/run-arm.sh, logs ARM_DIR/MODE-<suite>-<shard>.log)
# completed, between them, every test the binaries list. A suite with no arm, a shard nobody ran and a log of another
# suite all leave the two counts apart, which no arm can see by itself.
#
# check-arms.sh --selftest DIR: planted arms that fail, crash, hang, run nothing or are missing are each reported. DIR
# is a directory of the build tree; each self-test writes in a new one under it, which `make clean` takes away.
set -u
here=$(dirname "$0")

if [ "${1:-}" = --selftest ]; then
  [ $# -eq 2 ] || { printf 'usage: check-arms.sh --selftest DIR\n' >&2; exit 2; }
  mkdir -p "$2" && work=$(mktemp -d "$2/selftest.XXXXXX") || exit 2
  bad() { printf 'check-arms: %s\n' "$1" >&2; exit 1; }
  # A binary of four tests that shards as GoogleTest does; ARM_FAULT says how it misbehaves, in shard 1 only.
  cat >"$work/testProbe" <<'X'
#!/bin/sh
if [ "${1:-}" = --gtest_list_tests ]; then printf 'Probe.\n  T0\n  T1\n  T2\n  T3\n'; exit 0; fi
i=${GTEST_SHARD_INDEX:-0} n=${GTEST_TOTAL_SHARDS:-1} count=0 status=0
fault=
[ "$i" = 1 ] && fault=${ARM_FAULT:-}
t=$i; while [ "$t" -lt 4 ]; do count=$((count + 1)); t=$((t + n)); done
[ "$fault" = empty ] && count=0
printf '[==========] Running %d tests from 1 test suite.\n' "$count"
t=$i; k=0
while [ "$k" -lt "$count" ]; do
  printf '[ RUN      ] Probe.T%d\n' "$t"
  [ "$fault" = crash ] && kill -SEGV $$
  [ "$fault" = hang ] && sleep 30
  if [ "$fault" = fail ]; then echo 'the planted expectation'; printf '[  FAILED  ] Probe.T%d (0 ms)\n' "$t"; status=1
  else printf '[       OK ] Probe.T%d (0 ms)\n' "$t"; fi
  t=$((t + n)); k=$((k + 1))
done
printf '[==========] %d tests from 1 test suite ran. (0 ms total)\n[  PASSED  ] %d tests.\n' "$count" "$count"
exit $status
X
  chmod +x "$work/testProbe"
  # arm DIR FAULT SHARD: one of the probe's two arms, its output added to DIR/out.
  arm() {
    mkdir -p "$work/$1"
    ARM_FAULT=$2 GTEST_FULL_TIMEOUT=2 "$here/run-arm.sh" "$work/$1/unit-testProbe-$3.log" "$3/2" "$work/testProbe" >>"$work/$1/out" 2>&1
  }
  arm good '' 0 && arm good '' 1 || bad 'the control arms failed'
  "$0" "$work/good" unit "$work/testProbe" >/dev/null || bad 'the control arms were not accepted'
  for f in fail:'the planted expectation' crash:'Probe.T1' hang:'run-gtest-full: TIMEOUT' empty:'zero-passing'; do
    fault=${f%%:*}
    arm "$fault" "$fault" 0 || bad "the arm beside the planted fault '$fault' failed"
    arm "$fault" "$fault" 1 && bad "an arm with the planted fault '$fault' passed"
    grep -q 'unit-testProbe-1 FAILED' "$work/$fault/out" && grep -q "${f#*:}" "$work/$fault/out" ||
      bad "an arm with the planted fault '$fault' did not print its report"
    "$0" "$work/$fault" unit "$work/testProbe" >/dev/null 2>&1 && bad "the count accepted the planted fault '$fault'"
  done
  arm lone '' 0 || bad 'the control arm failed'
  "$0" "$work/lone" unit "$work/testProbe" >/dev/null 2>&1 && bad 'a shard nobody ran was not noticed'
  "$0" "$work/none" unit "$work/testProbe" >/dev/null 2>&1 && bad 'a suite with no arm was not noticed'
  printf 'check-arms: failing, crashing, hanging, empty and missing arms are each reported\n'
  exit 0
fi

[ $# -ge 3 ] || { printf 'usage: check-arms.sh ARM_DIR MODE EXECUTABLE ...\n' >&2; exit 2; }
dir=$1
mode=$2
shift 2
all=0
suites=0
bad=0
for exe in "$@"; do
  suite=$(basename "$exe" .exe)
  listed=$("$exe" --gtest_list_tests | awk '/^[^ ]/ { off = /^DISABLED_/ } /^  / && !off && $1 !~ /^DISABLED_/ { n++ } END { print n + 0 }')
  ran=$(cat "$dir/$mode-$suite"-*.log 2>/dev/null | awk '/^run-gtest-full: completed / { n += $3 } END { print n + 0 }')
  if [ "$listed" -eq 0 ] || [ "$listed" -ne "$ran" ]; then
    printf 'check-arms: %s lists %d tests and its arms completed %d\n' "$suite" "$listed" "$ran" >&2
    bad=1
  fi
  all=$((all + ran))
  suites=$((suites + 1))
done
[ "$bad" -eq 0 ] || exit 1
printf 'check-arms: %d suites, %d tests, each run once\n' "$suites" "$all"
