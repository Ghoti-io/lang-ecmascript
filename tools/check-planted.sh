#!/bin/sh
# Applies each planted defect in tools/planted/registry.txt to a scratch copy
# of the tree and requires its gate to fail. Before the first plant of each
# gate it runs that gate on the unmodified copy and requires it to pass, so a
# gate that fails for some other reason proves nothing.
#
# A gate that runs the test binaries (test-quiet, the torture gates or one arm of them, arm-..., and test-timing) fails
# on a tree that does not compile as surely as on the defect, so for those the
# planted tree must first build (make test-build): a plant that does not
# compile is refused, not counted. Each test binary is bounded by
# PLANT_TEST_TIMEOUT seconds (default 1800; passed on as GTEST_FULL_TIMEOUT):
# a plant that makes a binary hang is stopped and reported as caught by the
# time limit, rather than blocking the run forever. The gates made of arms
# (the torture gates, test-weak-poison and arm-...) keep the Makefile's limit
# for each suite unless PLANT_TEST_TIMEOUT is set: some suites need more than
# the default on a sound tree.
#
# Usage: check-planted.sh [--only ID[,ID...]] ; PREFIX and PKG_CONFIG_PATH as for make;
# PLANT_JOBS=N runs each gate with make -jN.
set -u
only=
if [ "${1:-}" = "--only" ]; then only=$2; fi
root=$(cd "$(dirname "$0")/.." && pwd)
registry=$root/tools/planted/registry.txt
fail() { printf 'check-planted: %s\n' "$1" >&2; exit 1; }
[ -f "$registry" ] || fail "$registry is missing"
[ -n "${PREFIX:-}" ] || fail "PREFIX is not set (it is the prefix the dependencies are installed in)"

scratch=$(mktemp -d "${TMPDIR:-/tmp}/glecma-planted.XXXXXX") || fail "no scratch directory"
trap 'rm -r "$scratch"' EXIT
# A signal ends the run: an interrupted gate is never recorded as a catch.
trap 'exit 130' INT TERM

# $1: the gate about to run. An exported GTEST_FULL_TIMEOUT overrides the Makefile's limit of every arm.
bound_tests() {
  case ${PLANT_TEST_TIMEOUT:-}:$1 in
    :test-torture|:test-mark-torture|:test-weak-poison|:arm-*) unset GTEST_FULL_TIMEOUT ;;
    *) GTEST_FULL_TIMEOUT=${PLANT_TEST_TIMEOUT:-1800}; export GTEST_FULL_TIMEOUT ;;
  esac
}

fresh_copy() {
  work=$scratch/tree
  rm -rf "$work"
  mkdir -p "$work"
  if (cd "$root" && git rev-parse --git-dir >/dev/null 2>&1); then
    (cd "$root" && git ls-files -z --cached --others --exclude-standard | xargs -0 cp -p --parents -t "$work")
  else
    # A tree shipped without its repository: everything but the build output and the fetched corpora.
    (cd "$root" && find . -type f -not -path './build/*' -not -path './third_party/*' -print0 | xargs -0 cp -p --parents -t "$work")
  fi
  # Reuse built objects so a plant rebuilds only what it touches. They are the
  # ones this run's control runs built from these sources, never the tree's own
  # build/: that one may be stale (a source put back with an older time is not
  # rebuilt), and a control run on stale objects would pass for them.
  [ -d "$scratch/built" ] && cp -a "$scratch/built" "$work/build"
  # The fetched corpora are read through a link: a plant is a patch to a
  # tracked file, and never touches the real corpus.
  [ -d "$root/third_party" ] && ln -s "$root/third_party" "$work/third_party"
  return 0
}

controlled=" "
total=0
while IFS='|' read -r id name defect patch gate; do
  case $id in ''|\#*) continue ;; esac
  case ",$only," in
    ",,"|*",$id,"*) ;;
    *) continue ;;
  esac
  total=$((total + 1))
  bound_tests "$gate"
  fresh_copy
  case $controlled in
    *" $gate "*) ;;
    *)
      (cd "$work" && make ${PLANT_JOBS:+-j$PLANT_JOBS} "$gate" PREFIX="$PREFIX" >"$scratch/control.log" 2>&1) ||
        { tail -20 "$scratch/control.log" >&2; fail "gate '$gate' fails on the unmodified tree, so it proves nothing"; }
      controlled="$controlled$gate "
      if [ -d "$work/build" ]; then
        rm -rf "$scratch/built" && mv "$work/build" "$scratch/built" || fail "the control's build output could not be kept"
      fi
      fresh_copy ;;
  esac
  (cd "$work" && patch -p1 -s -f -N -i "$root/tools/planted/$patch" </dev/null) || fail "$id ($name): the patch does not apply"
  # A compile rule is no prerequisite of the objects it made.
  if grep -q '^+++ [^/]*/Makefile' "$root/tools/planted/$patch"; then rm -rf "$work/build"; fi
  case $gate in
    test-quiet|test-torture|test-mark-torture|test-weak-poison|test-timing|arm-*)
      (cd "$work" && make ${PLANT_JOBS:+-j$PLANT_JOBS} test-build PREFIX="$PREFIX" >"$scratch/build.log" 2>&1) ||
        { grep -m3 'error:' "$scratch/build.log" >&2; fail "$id ($name): the planted tree does not build, so its gate's failure would prove nothing"; } ;;
    check-planted-patches)
      # The plant is applied, so its own patch would not apply a second time.
      # Its row leaves the scratch registry, and the gate can then fail only
      # for what the plant did to the others. The patch file goes with the row.
      sed -i "/^$id|/d" "$work/tools/planted/registry.txt" && mv "$work/tools/planted/$patch" "$scratch/own.patch" ||
        fail "$id ($name): the plant's own row could not be taken out" ;;
  esac
  if (cd "$work" && make ${PLANT_JOBS:+-j$PLANT_JOBS} "$gate" PREFIX="$PREFIX" >"$scratch/plant.log" 2>&1); then
    fail "$id ($name): gate '$gate' PASSED with the defect planted: $defect"
  fi
  if grep -q '^run-gtest-full: TIMEOUT' "$scratch/plant.log"; then
    limit=$(sed -n 's/^run-gtest-full: TIMEOUT: .* ran past its limit of \([0-9]*\) s .*/\1/p' "$scratch/plant.log" | head -n 1)
    printf 'check-planted: %s %s: gate %s failed by a test binary running past %s s, as it must\n' "$id" "$name" "$gate" "$limit"
  else
    printf 'check-planted: %s %s: gate %s failed, as it must\n' "$id" "$name" "$gate"
  fi
done <"$registry"
[ "$total" -gt 0 ] || fail "no planted defect ran"
printf 'check-planted: %s defects, every gate failed on its own\n' "$total"
