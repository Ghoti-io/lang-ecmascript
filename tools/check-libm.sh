#!/bin/sh
#
# Fail if the library's own code reaches the C library for a number a script can
# see: a transcendental function, strtod and its family, or a floating conversion
# of the printf family. Every guest-visible number comes from `math`.
#
#   - the object files built from src/ must not reference (nm -u) a libm
#     transcendental function in any precision, a strtod-family reader, a
#     float-to-text formatter, or glibc's internal printf and strtod helpers;
#   - no string literal under src/ may hold a printf floating conversion
#     (%e %f %g %a, either case), because a call of snprintf and its family
#     is one symbol whatever its format says.
#
# Exact functions the language defines by IEEE 754 itself (fmod, sqrt, fabs,
# trunc, floor, ceil, scalbn) are not in the list: their results do not depend on
# the library's quality.
#
# Usage: check-libm.sh <object-dir> <root>   scan the objects under <object-dir>
#                                            (tests excluded) and the sources under <root>/src
#        check-libm.sh --selftest            build a control that references strtod and
#                                            require the check to fail on it, and a clean
#                                            one it must accept
#
# Fails on an empty population.

set -u

BASES='sin|cos|tan|asin|acos|atan|atan2|sinh|cosh|tanh|asinh|acosh|atanh|exp|exp2|exp10|expm1|log|log2|log10|log1p|cbrt|hypot|pow|pow10|erf|erfc|tgamma|lgamma|lgamma_r|gamma|sincos|j0|j1|jn|y0|y1|yn'
SYMBOLS="^(__)?(${BASES})(f|l|f32|f64|f128|f32x|f64x)?(_finite|_fma)?\$"
STRTOD='^(strtod|strtof|strtold|strtof32|strtof64|strtof128|strtof32x|strtof64x|atof|wcstod|wcstof|wcstold|__strtod_internal|__strtof_internal|__strtold_internal|__strtod_l|__strtof_l|__strtold_l|__strtod_nan|__strtof_nan|__strtold_nan|__isoc23_strtod|strfromd|strfromf|strfroml|ecvt|fcvt|gcvt|qecvt|qfcvt|qgcvt|ecvt_r|fcvt_r|__printf_fp|__printf_fp_l|__vfprintf_fp)$'
FORMAT='"[^"]*%[-+ #0-9.*lLhjzt]*[aAeEfFgG][^"]*"'

# check <object-dir> <root>: prints each offence, returns 1 when there is one.
check() {
  objdir=$1
  root=$2
  status=0
  objects=$(find "$objdir" -name '*.o' ! -path '*/tests/*' 2>/dev/null | sort)
  if [ -z "$objects" ]; then
    printf 'check-libm: no object files under %s; this gate is measuring nothing\n' "$objdir" >&2
    return 2
  fi
  count=0
  for o in $objects; do
    count=$((count + 1))
    bad=$(nm -u "$o" 2>/dev/null | awk '{print $NF}' | grep -E "$SYMBOLS|$STRTOD" || true)
    if [ -n "$bad" ]; then
      printf 'check-libm: %s references %s\n' "$o" "$(printf '%s' "$bad" | tr '\n' ' ')" >&2
      status=1
    fi
  done
  if [ -d "$root/src" ]; then
    hits=$(grep -rnE --include='*.c' --include='*.inc' --include='*.h' "$FORMAT" "$root/src" 2>/dev/null || true)
    if [ -n "$hits" ]; then
      printf 'check-libm: a printf floating conversion in a string literal under src/:\n%s\n' "$hits" >&2
      status=1
    fi
  fi
  if [ "$status" -eq 0 ]; then
    printf 'check-libm: %d objects reference no transcendental, strtod or float-printf symbol, and src/ spells no floating conversion\n' "$count"
  fi
  return $status
}

if [ "${1:-}" = "--selftest" ]; then
  dir=$(mktemp -d "${TMPDIR:-/tmp}/glecma-libm.XXXXXX") || exit 1
  trap 'rm -rf "$dir"' EXIT
  mkdir -p "$dir/bad/obj" "$dir/good/obj" "$dir/fmt/obj" "$dir/fmt/src"
  cat > "$dir/bad/a.c" <<'C'
double strtod(const char *, char **);
double f(const char * s) { return strtod(s, 0); }
C
  cat > "$dir/bad/b.c" <<'C'
double sin(double);
double g(double x) { return sin(x); }
C
  cat > "$dir/good/a.c" <<'C'
double fmod(double, double);
double f(double x) { return fmod(x, 3.0); }
C
  cat > "$dir/fmt/a.c" <<'C'
int snprintf(char *, __SIZE_TYPE__, const char *, ...);
int f(char * b, double d) { return snprintf(b, 32, "%.17g", d); }
C
  cp "$dir/fmt/a.c" "$dir/fmt/src/a.c"
  : > "$dir/good/b.c"
  for k in bad good fmt; do
    for f in "$dir/$k"/*.c; do
      cc -O0 -c "$f" -o "$dir/$k/obj/$(basename "$f" .c).o" || exit 1
    done
  done
  mkdir -p "$dir/good/src"
  check "$dir/bad/obj" "$dir/bad" >/dev/null 2>&1 && { echo 'check-libm: selftest: a strtod and a sin reference were accepted' >&2; exit 1; }
  check "$dir/fmt/obj" "$dir/fmt" >/dev/null 2>&1 && { echo 'check-libm: selftest: a "%.17g" format was accepted' >&2; exit 1; }
  check "$dir/good/obj" "$dir/good" >/dev/null 2>&1 || { echo 'check-libm: selftest: a clean control was refused' >&2; exit 1; }
  check "$dir/none" "$dir/good" >/dev/null 2>&1
  [ $? -eq 2 ] || { echo 'check-libm: selftest: an empty population was not refused' >&2; exit 1; }
  echo 'check-libm: selftest: strtod, sin and a float format were each refused, a clean control accepted, an empty population refused'
  exit 0
fi

objdir="${1:?usage: check-libm.sh <object-dir> <root> | --selftest}"
root="${2:?usage: check-libm.sh <object-dir> <root> | --selftest}"
check "$objdir" "$root"
rc=$?
[ "$rc" -eq 0 ] || exit 1
