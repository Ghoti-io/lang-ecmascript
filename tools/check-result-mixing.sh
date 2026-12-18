#!/bin/sh
# The result-mixing gate. GLECMA_ERR_SYNTAX and runtime-core's GRCORE_ERR_GUEST are both 9, so a GLECMA_Result and a
# GRCORE_Result must never be held in one variable: the gate compiles a clean converter and two planted wrappers (one
# per direction) in C and in C++ with the enum-conversion diagnostics of each compiler as errors, and requires the clean
# one to compile and every planted one to be refused with an enum diagnostic.
#
# Usage: check-result-mixing.sh <include flags...>   (the library's own, as the Makefile's INCLUDE)
set -u
dir=$(dirname "$0")/../tests/mixing
tmp=$(mktemp -d "${TMPDIR:-/tmp}/glecma-mixing.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
fail=0
checked=0

c_flags="-std=c17 -pedantic-errors -Wall -Wextra -Werror -Wenum-conversion"
cxx_flags="-std=c++20 -pedantic-errors -Wall -Wextra -Werror -Wenum-compare"

run_one() { # label compiler flags suffix
  label=$1; cc=$2; flags=$3; sfx=$4
  if ! command -v "$cc" >/dev/null 2>&1; then
    printf 'check-result-mixing: %s (%s) is not installed, so this gate cannot see that compiler\n' "$label" "$cc" >&2
    fail=1
    return
  fi
  # shellcheck disable=SC2086
  if ! out=$("$cc" $flags $INCLUDE_FLAGS -c "$dir/clean.$sfx" -o "$tmp/clean.o" 2>&1); then
    printf 'check-result-mixing: %s: the clean converter did not compile, so this gate measures nothing:\n%s\n' "$label" "$out" >&2
    fail=1
    return
  fi
  for planted in planted_to_glecma planted_to_grcore; do
    # shellcheck disable=SC2086
    if out=$("$cc" $flags $INCLUDE_FLAGS -c "$dir/$planted.$sfx" -o "$tmp/$planted.o" 2>&1); then
      printf 'check-result-mixing: %s: %s.%s compiled: a result of one enum was converted to the other without a diagnostic\n' "$label" "$planted" "$sfx" >&2
      fail=1
      continue
    fi
    if ! printf '%s' "$out" | grep -qi "enum\|cannot convert\|cannot initialize\|invalid conversion\|incompatible"; then
      printf 'check-result-mixing: %s: %s.%s was refused for another reason:\n%s\n' "$label" "$planted" "$sfx" "$out" >&2
      fail=1
      continue
    fi
    checked=$((checked + 1))
  done
}

INCLUDE_FLAGS="$*"
run_one "gcc C" "${CC:-cc}" "$c_flags" c
run_one "gcc C++" "${CXX:-g++}" "$cxx_flags" cpp
run_one "clang C" clang "$c_flags" c
run_one "clang C++" clang++ "$cxx_flags" cpp

if [ "$fail" -ne 0 ]; then
  exit 1
fi
printf 'check-result-mixing: %s planted conversions refused by 4 compilers, the clean converter accepted by each\n' "$checked"
