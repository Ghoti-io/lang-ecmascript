#!/bin/sh
#
# A Number is a binary64. On 32-bit x86 every compile must carry
# -msse2 -mfpmath=sse, or the x87 stack rounds its results twice and they
# differ from every other target. This checks that each flag set of the
# Makefile takes that from the target of the compiler it is for:
#
#   control   the compilers as they are: the flags are there exactly if they
#             build 32-bit x86
#   32-bit    the same compilers with -m32, in CC and CXX and in EXTRA_CFLAGS
#             and EXTRA_CXXFLAGS: every set has them
#   planted   a Makefile that asks `uname -m` instead, and one for each of the
#             three places that name the flags with it left out, fail the 32-bit check
#
# Environment: CC, CXX, MAKE (`make check-arch-flags` sets them).

set -u
cd "$(dirname "$0")/.." || exit 1
CC="${CC:-cc}"
CXX="${CXX:-g++}"
MAKE="${MAKE:-make}"
planted="$(mktemp)"
trap 'rm -f "$planted"' EXIT INT TERM

fail() { printf 'check-arch-flags: FAIL: %s\n' "$*" >&2; exit 1; }

# sets <with|without> <makefile> <variable...>: prints how many sets were read;
# fails, naming the first, if a set does not have the flags, or does.
# A set is a variable that names a -std=, or one of the fuzz sets.
sets() {
  want="$1"; makefile="$2"; shift 2
  MAKEFLAGS='' $MAKE -s --no-print-directory -pn -f "$makefile" "$@" help 2>/dev/null | awk -v want="$want" '
    /^[A-Za-z_][A-Za-z0-9_]* *(:|::)?= / {
      key = $1; value = $0
      sub(/^[^=]*= */, "", value)
      if (!(key ~ /(CFLAGS|CXXFLAGS)$/ && value ~ /-std=/) && key !~ /^FUZZ_(SAN|LIB_FLAGS|BIN_FLAGS)$/) next
      if (seen[key]++) next
      count++
      value = " " value " "
      n = (value ~ / -msse2 /) + (value ~ / -mfpmath=sse /)
      if ((want == "with" && n != 2) || (want == "without" && n != 0)) { if (bad == "") bad = key }
    }
    END {
      if (bad != "") { print bad; exit 1 }
      print count + 0
    }'
}
is_i386() { "$@" -dM -E -x c /dev/null 2>/dev/null | grep -qw __i386__; }

if is_i386 $CC; then expected=with; else expected=without; fi
# No clang is needed: the fuzz sets are asked about the same compiler.
count="$(sets $expected Makefile CC="$CC" CXX="$CXX" FUZZ_CC="$CC")" ||
  fail "$count of the build as it is should be $expected the SSE flags"
[ "$count" -ge 10 ] || fail "only $count flag sets were found: this gate is measuring nothing"

if ! is_i386 $CC -m32; then
  printf 'check-arch-flags: %d flag sets ok; the 32-bit checks were NOT RUN: %s has no -m32 for x86\n' "$count" "$CC"
  exit 0
fi
got="$(sets with Makefile CC="$CC -m32" CXX="$CXX -m32" FUZZ_CC="$CC -m32")" || fail "with -m32 in the compilers, $got has no SSE flags"
[ "$got" = "$count" ] || fail "$got flag sets with -m32 and $count without"
got="$(sets with Makefile CC="$CC" CXX="$CXX" FUZZ_CC="$CC -m32" EXTRA_CFLAGS=-m32 EXTRA_CXXFLAGS=-m32)" ||
  fail "with -m32 in EXTRA_CFLAGS and EXTRA_CXXFLAGS, $got has no SSE flags"

plant() { # name, sed expression
  sed "$2" Makefile > "$planted"
  cmp -s Makefile "$planted" && fail "the plant '$1' changed nothing"
  if out="$(sets with "$planted" CC="$CC -m32" CXX="$CXX -m32" FUZZ_CC="$CC -m32")"; then fail "the plant '$1' was not caught"; fi
  case "$out" in *FLAGS | FUZZ_SAN) ;; *) fail "the plant '$1' failed for another reason: $out" ;; esac
}
case "$(uname -m)" in
  i?86) printf 'check-arch-flags: the uname plant was NOT RUN: this host is 32-bit x86\n' ;;
  *) plant 'the machine is asked' 's/^arch-fp-flags = .*/arch-fp-flags = $(if $(filter i386 i686,$(shell uname -m)),-msse2 -mfpmath=sse)/' ;;
esac
plant 'CFLAGS without them' 's/\$(ARCH_FP_CFLAGS) //'
plant 'CXXFLAGS without them' 's/\$(ARCH_FP_CXXFLAGS) //'
plant 'FUZZ_SAN without them' 's/ \$(call arch-fp-flags,\$(FUZZ_CC))$//'
printf 'check-arch-flags: %d flag sets follow the target of their compiler, with and without -m32; 4 plants caught\n' "$count"
