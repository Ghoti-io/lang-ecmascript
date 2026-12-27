#!/bin/sh
#
# The image gate: glecma-mkimage gives the same bytes every time, builds a conditional unit only in a build that has
# its option, and the image the build embedded is the one the tool makes from the sources now.
#
#   * Reproducible: two runs of the tool on the dialect write the same bytes, one of them from another directory
#     with another umask and clock-independent environment, so nothing of the run or the machine is in the image.
#   * The build option: tests/data/image-option.js has a function conditional on a test-only option. Without the
#     option the image has no trace of it (its name, and so its unit, is absent and the image is smaller); with
#     the option it has it. Both arms are run, and an option the manifest does not name changes nothing.
#   * Byte-identical across two builds: the tool built a second way (no optimization, no inlining) writes the same
#     bytes as the build's own, for the library's dialect and for each arm of the option dialect.
#   * The embedded image is the tool's output: the generated source the build compiled in equals a fresh run.
#
# Usage: check-image.sh <glecma-mkimage> <library root> <the generated image source of the build> [<the tool built another way>]

set -eu

TOOL="${1:?usage: check-image.sh <glecma-mkimage> <library root> <generated image source>}"
ROOT="${2:?}"
BUILT="${3:?}"
OTHER="${4:-}"
case "$TOOL" in /*) ;; *) TOOL="$PWD/$TOOL" ;; esac
case "$BUILT" in /*) ;; *) BUILT="$PWD/$BUILT" ;; esac
case "$OTHER" in ''|/*) ;; *) OTHER="$PWD/$OTHER" ;; esac
D=$(mktemp -d "${TMPDIR:-/tmp}/check-image.XXXXXX")
trap 'rm -rf "$D"' EXIT
cd "$ROOT"

fail() {
  printf 'check-image: %s\n' "$1" >&2
  exit 1
}

DIALECT=src/builtins/routines.js
MANIFEST=src/builtins/image.manifest

"$TOOL" --dialect "$DIALECT" --manifest "$MANIFEST" --out "$D/one.c" || fail "the tool failed on the dialect"
mkdir "$D/elsewhere"
# What the loader needs to find the tool and its libraries is kept: PATH (where Windows looks for a DLL), and a
# Windows emulator's own variables where the gate runs under one. None of it is an input of the image.
(umask 077; cd "$D/elsewhere" && env -i LC_ALL=C TZ=Asia/Tokyo PATH="$PATH" LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}" \
  ${HOME:+HOME="$HOME"} ${WINEPATH:+WINEPATH="$WINEPATH"} ${WINEPREFIX:+WINEPREFIX="$WINEPREFIX"} \
  "$TOOL" --dialect "$ROOT/$DIALECT" --manifest "$ROOT/$MANIFEST" --out "$D/two.c") || fail "the tool failed from another directory"
cmp -s "$D/one.c" "$D/two.c" || fail "two runs of the tool wrote different bytes: the image depends on the run"
cmp -s "$D/one.c" "$BUILT" || fail "the image the build embedded is not what the tool writes from the sources now"
grep -q 'Copyright (C) 2026' "$D/one.c" || fail "the generated source carries no license notice"

OPT=tests/data/image-option
"$TOOL" --dialect "$OPT.js" --manifest "$OPT.manifest" --out "$D/without.c" || fail "the option dialect does not build"
"$TOOL" --dialect "$OPT.js" --manifest "$OPT.manifest" --out "$D/with.c" --enable GLECMA_TEST_ONLY_OPTION \
  || fail "the option dialect does not build with its option"
"$TOOL" --dialect "$OPT.js" --manifest "$OPT.manifest" --out "$D/other.c" --enable SOME_OTHER_OPTION \
  || fail "the option dialect does not build with another option"
grep -q '"Always"' "$D/without.c" || fail "the unconditional function is missing without the option"
grep -q '"OnlyWithTheOption"' "$D/without.c" && fail "the conditional function is in a build without its option"
grep -q '"Always"' "$D/with.c" || fail "the unconditional function is missing with the option"
grep -q '"OnlyWithTheOption"' "$D/with.c" || fail "the conditional function is missing in a build with its option"
cmp -s "$D/without.c" "$D/other.c" || fail "an option the manifest does not name changed the image"
cmp -s "$D/without.c" "$D/with.c" && fail "the option changed nothing"
size_of() { sed -n 's/^const size_t glecma_image_size = \([0-9]*\);/\1/p' "$1"; }
[ "$(size_of "$D/without.c")" -lt "$(size_of "$D/with.c")" ] || fail "the image without the option is not the smaller"

if [ -n "$OTHER" ]; then
  "$OTHER" --dialect "$DIALECT" --manifest "$MANIFEST" --out "$D/second.c" || fail "the tool built another way failed on the dialect"
  cmp -s "$D/one.c" "$D/second.c" || fail "two builds of the tool wrote different bytes: the image depends on how the tool was built"
  for arm in without with; do
    extra=""
    [ "$arm" = with ] && extra="--enable GLECMA_TEST_ONLY_OPTION"
    # shellcheck disable=SC2086
    "$OTHER" --dialect "$OPT.js" --manifest "$OPT.manifest" --out "$D/$arm-second.c" $extra \
      || fail "the tool built another way failed on the option dialect"
    cmp -s "$D/$arm.c" "$D/$arm-second.c" || fail "two builds of the tool wrote different bytes for the option dialect ($arm the option)"
  done
fi

printf 'check-image: the image is reproducible (%s bytes), its conditional unit is in the build that has the option and in no other\n' \
  "$(size_of "$D/one.c")"
