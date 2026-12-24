#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-3.0-only
#
# Run one complete Google Test binary for a release gate. Caller-supplied
# selection/sharding variables must not silently reduce the suite.
#
# GTEST_FULL_TIMEOUT bounds one binary's run in seconds (default 1800; 0
# means no limit). A binary that runs past it is stopped and reported as
# "run-gtest-full: TIMEOUT", exit status 124, so a hang fails its gate loudly
# instead of blocking it, and a planted defect that hangs counts as caught.
# A binary killed before the limit (the system does so when memory runs out) is
# reported as "run-gtest-full: KILLED", exit status 137.
#
# GTEST_FULL_SHARD="i/n" runs shard i (from 0) of n: the caller then runs every
# shard of 0 to n-1, which is the whole suite once. It is the only way to run
# less than a whole binary, and the inherited GoogleTest variables stay cleared.

set -u

# Sanitizer libraries belong on the test process, not this Bash wrapper.
# Preloading libasan into Bash makes LeakSanitizer report Bash allocations.
if [[ ${GTEST_FULL_TEST_LD_PRELOAD+x} && -n ${LD_PRELOAD:-} ]]; then
    printf 'run-gtest-full: wrapper must start without LD_PRELOAD\n' >&2
    exit 2
fi

if [[ ${1:-} == --selftest ]]; then
    positive=$(GTEST_FILTER=-* GTEST_TOTAL_SHARDS=2 GTEST_SHARD_INDEX=1 \
        GTEST_SHARD_STATUS_FILE=/nonexistent/shard-status \
        GTEST_REPEAT=7 GTEST_ALSO_RUN_DISABLED_TESTS=1 "$0" bash -c '
        [[ -z ${GTEST_FILTER+x} && -z ${GTEST_TOTAL_SHARDS+x} &&
           -z ${GTEST_SHARD_INDEX+x} && -z ${GTEST_SHARD_STATUS_FILE+x} &&
           -z ${GTEST_REPEAT+x} &&
           -z ${GTEST_ALSO_RUN_DISABLED_TESTS+x} &&
           "$2" == "--gtest_filter=*" ]] || exit 1
        printf "[==========] Running 1 test from 1 test suite.\n[ RUN      ] Probe.Passes\n[       OK ] Probe.Passes (0 ms)\n[==========] 1 test from 1 test suite ran. (0 ms total)\n[  PASSED  ] 1 test.\n"
    ' 2>&1)
    if [[ $? -ne 0 || "$positive" != *"1 test from 1 test suite ran."* ]]; then
        printf 'run-gtest-full: inherited selection was not cleared\n' >&2
        exit 1
    fi
    if [[ $(uname -s) == Linux ]]; then
        preload=$(LD_PRELOAD= GTEST_FULL_TEST_LD_PRELOAD=libc.so.6 "$0" bash -c '
            [[ -z ${GTEST_FULL_TEST_LD_PRELOAD+x} &&
               ${LD_PRELOAD:-} == libc.so.6 ]] || exit 1
            printf "[==========] Running 1 test from 1 test suite.\n[ RUN      ] Probe.Preload\n[       OK ] Probe.Preload (0 ms)\n[==========] 1 test from 1 test suite ran. (0 ms total)\n[  PASSED  ] 1 test.\n"
        ' 2>&1)
        if [[ $? -ne 0 || "$preload" != *"completed 1, passed 1, skipped 0"* ]]; then
            printf 'run-gtest-full: child-only preload was not preserved\n' >&2
            exit 1
        fi
        printf 'run-gtest-full: child-only preload control passed\n'
    else
        printf 'run-gtest-full: preload DSO control applies on Linux only\n'
    fi
    zero=$("$0" bash -c '
        printf "[==========] 0 tests from 0 test suites ran. (0 ms total)\\n"
    ' 2>&1)
    if [[ $? -ne 2 || "$zero" != *"incomplete or zero-passing Google Test run"* ]]; then
        printf 'run-gtest-full: planted zero-selection was not rejected\n' >&2
        exit 1
    fi
    skipped=$("$0" bash -c '
        printf "[==========] Running 1 test from 1 test suite.\n[ RUN      ] Probe.Skips\n[  SKIPPED ] Probe.Skips (0 ms)\n[==========] 1 test from 1 test suite ran. (0 ms total)\n[  PASSED  ] 0 tests.\n[  SKIPPED ] 1 test, listed below:\n[  SKIPPED ] Probe.Skips\n"
    ' 2>&1)
    if [[ $? -ne 2 || "$skipped" != *"incomplete or zero-passing Google Test run"* ]]; then
        printf 'run-gtest-full: planted all-skipped suite was not rejected\n' >&2
        exit 1
    fi
    named=$("$0" bash -c '
        printf "[==========] Running 2 tests from 1 test suite.\n[ RUN      ] Probe.Passes\n[       OK ] Probe.Passes (0 ms)\n[ RUN      ] Probe.Skips\n[  SKIPPED ] Probe.Skips (0 ms)\n[==========] 2 tests from 1 test suite ran. (0 ms total)\n[  PASSED  ] 1 test.\n[  SKIPPED ] 1 test, listed below:\n[  SKIPPED ] Probe.Skips\n"
    ' 2>&1)
    if [[ $? -ne 0 || "$named" != *"completed 2, passed 1, skipped 1"* ]]; then
        printf 'run-gtest-full: named-skip inventory was not counted\n' >&2
        exit 1
    fi
    sharded=$(GTEST_SHARD_INDEX=5 GTEST_FULL_SHARD=1/3 "$0" bash -c '
        [[ $GTEST_SHARD_INDEX == 1 && $GTEST_TOTAL_SHARDS == 3 && -z ${GTEST_FULL_SHARD+x} ]] || exit 1
        printf "[==========] Running 1 test from 1 test suite.\n[ RUN      ] Probe.Passes\n[       OK ] Probe.Passes (0 ms)\n[==========] 1 test from 1 test suite ran. (0 ms total)\n[  PASSED  ] 1 test.\n"
    ' 2>&1)
    if [[ $? -ne 0 ]]; then
        printf 'run-gtest-full: the asked shard was not given to the child\n' >&2
        exit 1
    fi
    if GTEST_FULL_SHARD=3/3 "$0" true >/dev/null 2>&1; then
        printf 'run-gtest-full: a shard index past the count was accepted\n' >&2
        exit 1
    fi
    hung=$(GTEST_FULL_TIMEOUT=1 "$0" bash -c '
        printf "[==========] Running 1 test from 1 test suite.\n[ RUN      ] Probe.Hangs\n"
        end=$((SECONDS + 30)); while (( SECONDS < end )); do :; done
    ' 2>&1)
    if [[ $? -ne 124 || "$hung" != *"run-gtest-full: TIMEOUT"* ]]; then
        printf 'run-gtest-full: planted hang was not stopped and reported\n' >&2
        exit 1
    fi
    killed=$("$0" bash -c 'kill -9 $$' 2>&1)
    if [[ $? -ne 137 || "$killed" != *"run-gtest-full: KILLED"* || "$killed" == *TIMEOUT* ]]; then
        printf 'run-gtest-full: a binary killed before its time limit was not reported as killed\n' >&2
        exit 1
    fi
    printf 'run-gtest-full: selection, shard, zero-case, all-skipped, named-skip, hang and kill controls passed\n'
    exit 0
fi

if [[ $# -eq 0 ]]; then
    printf 'usage: run-gtest-full.sh COMMAND [ARG ...]\n' >&2
    exit 2
fi

output=$(mktemp "${TMPDIR:-/tmp}/gtest-full.XXXXXXXX") || exit 2
trap 'rm -f "$output"' EXIT

limit=${GTEST_FULL_TIMEOUT:-1800}
if [[ ! $limit =~ ^[0-9]+$ ]]; then
    printf 'run-gtest-full: GTEST_FULL_TIMEOUT must be a whole number of seconds, not "%s"\n' "$limit" >&2
    exit 2
fi
watch=()
if (( limit > 0 )); then
    if ! command -v timeout >/dev/null 2>&1; then
        printf 'run-gtest-full: a time limit needs timeout(1); set GTEST_FULL_TIMEOUT=0 to run without one\n' >&2
        exit 2
    fi
    watch=(timeout --kill-after=10 "$limit")
fi

shard_env=()
if [[ -n ${GTEST_FULL_SHARD:-} ]]; then
    if [[ ! $GTEST_FULL_SHARD =~ ^([0-9]+)/([1-9][0-9]*)$ ]] || (( 10#${BASH_REMATCH[1]} >= 10#${BASH_REMATCH[2]} )); then
        printf 'run-gtest-full: GTEST_FULL_SHARD must be "i/n" with i below n, not "%s"\n' "$GTEST_FULL_SHARD" >&2
        exit 2
    fi
    shard_env=(GTEST_SHARD_INDEX="${BASH_REMATCH[1]}" GTEST_TOTAL_SHARDS="${BASH_REMATCH[2]}")
fi

child_preload=()
if [[ ${GTEST_FULL_TEST_LD_PRELOAD+x} ]]; then
    child_preload=(LD_PRELOAD="$GTEST_FULL_TEST_LD_PRELOAD")
fi

started=$SECONDS
"${watch[@]}" env -u GTEST_FULL_TEST_LD_PRELOAD -u GTEST_FULL_TIMEOUT \
    -u GTEST_FILTER -u GTEST_TOTAL_SHARDS -u GTEST_SHARD_INDEX \
    -u GTEST_SHARD_STATUS_FILE \
    -u GTEST_REPEAT -u GTEST_ALSO_RUN_DISABLED_TESTS \
    -u GTEST_FULL_SHARD "${shard_env[@]}" \
    "${child_preload[@]}" \
    "$@" --gtest_brief=0 --gtest_color=no --gtest_filter='*' 2>&1 | tee "$output"
statuses=("${PIPESTATUS[@]}")
ran=$(( SECONDS - started ))
# 137 is the limit's own kill of a binary that would not stop, or, before the limit, somebody else's: most often the system's, for memory.
if (( statuses[0] == 137 && (limit == 0 || ran < limit) )); then
    printf 'run-gtest-full: KILLED: %s was killed by signal 9 after %s s, which is not its time limit; memory is the usual cause\n' "$1" "$ran" >&2
    exit 137
fi
if (( limit > 0 && (statuses[0] == 124 || statuses[0] == 137) )); then
    printf 'run-gtest-full: TIMEOUT: %s ran past its limit of %s s (GTEST_FULL_TIMEOUT) and was stopped\n' "$1" "$limit" >&2
    exit 124
fi
if (( statuses[0] != 0 )); then
    exit "${statuses[0]}"
fi
if (( statuses[1] != 0 )); then
    printf 'run-gtest-full: output capture failed\n' >&2
    exit 2
fi
if ! awk '
    /^\[=+\] Running [0-9]+ tests? from/ {
        started = $3
        saw_start = 1
    }
    /^\[ *RUN *\] / {
        line = $0
        sub(/^.*\] +/, "", line)
        if (seen_run[line]++) duplicate_run = 1
        runs++
    }
    /^\[=+\] [0-9]+ tests? from [0-9]+ test suites? ran\./ {
        total = $2
        complete = 1
    }
    /^\[ *PASSED *\] [0-9]+ tests?\./ {
        line = $0
        sub(/^.*\] /, "", line)
        split(line, words, " ")
        passed = words[1]
    }
    /^\[ *SKIPPED *\] [0-9]+ tests?([.,]|$)/ {
        line = $0
        sub(/^.*\] /, "", line)
        split(line, words, " ")
        skipped = words[1]
        skip_list_started = 1
    }
    skip_list_started && /^\[ *SKIPPED *\] [^0-9 ]/ {
        line = $0
        sub(/^.*\] +/, "", line)
        if (!(line in seen_run)) unknown_skip = 1
        if (seen_skip[line]++) duplicate_skip = 1
        named_skips++
    }
    END {
        if (!saw_start || !complete || total <= 0 || passed <= 0 ||
            started != total || runs != total || duplicate_run ||
            skipped != named_skips || unknown_skip || duplicate_skip ||
            total != passed + skipped)
            exit 1
        printf "run-gtest-full: completed %d, passed %d, skipped %d\n", total, passed, skipped
    }
' "$output"; then
    printf 'run-gtest-full: incomplete or zero-passing Google Test run\n' >&2
    exit 2
fi
