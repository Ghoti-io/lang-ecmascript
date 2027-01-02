#!/bin/sh
# Fails when the planted-defect registry and the patches beside it disagree, or
# when a registered patch no longer applies to the tree. Nothing is built and no
# gate runs: this is what keeps `make check-planted`, which does both and takes
# hours, from finding its patches rotted. A patch applies here exactly as it
# does there (patch -p1, forward only).
#
# Usage: check-planted-patches.sh TREE ; check-planted-patches.sh --selftest
set -u

check() { # tree
  tree=$1
  registry=$tree/tools/planted/registry.txt
  [ -f "$registry" ] || { printf 'check-planted-patches: %s is missing\n' "$registry" >&2; return 1; }
  command -v patch >/dev/null 2>&1 || { printf 'check-planted-patches: patch(1) is needed\n' >&2; return 1; }
  bad=0
  rows=0
  ids=" "
  patches=" "
  say() { printf 'check-planted-patches: %s\n' "$1" >&2; bad=1; }
  while IFS='|' read -r id name defect file gate rest; do
    case $id in ''|\#*) continue ;; esac
    rows=$((rows + 1))
    if [ -z "$name" ] || [ -z "$defect" ] || [ -z "$file" ] || [ -z "$gate" ] || [ -n "$rest" ]; then
      say "row $id does not have the five fields"
      continue
    fi
    case $id in [0-9][0-9][0-9] | [1-9][0-9][0-9][0-9]) ;; *) say "row $id: the id is not three digits, or four" ;; esac
    case $ids in *" $id "*) say "row $id: the id is registered twice" ;; esac
    ids="$ids$id "
    # A patch carries the number of the row it was made for. A later row may
    # plant the same patch under another gate.
    case $file in
      "$id"-*.patch) ;;
      *) case $patches in *" $file "*) ;; *) say "row $id: the patch $file is not named $id-*.patch" ;; esac ;;
    esac
    patches="$patches$file "
    # A gate is a target of the Makefile, or one torture arm, whose target the Makefile makes from the suite's name.
    if printf '%s\n' "$gate" | grep -Eq '^arm-((torture|mark)-(0|16384|65536)|weak)-test[A-Z][a-z0-9_]*-[0-9]+$'; then
      suite=${gate%-*}
      suite=$(printf '%s' "${suite##*-test}" | tr 'A-Z' 'a-z')
      [ -f "$tree/tests/unit/test_$suite.cpp" ] || say "row $id: $gate is an arm of no suite"
    else
      grep -q "^$gate:" "$tree/Makefile" || say "row $id: the Makefile has no target $gate"
    fi
    if [ ! -f "$tree/tools/planted/$file" ]; then
      say "row $id: the patch $file is missing"
    elif ! out=$(cd "$tree" && patch -p1 -f -N --dry-run -i "tools/planted/$file" 2>&1 </dev/null); then
      say "row $id ($name): $file no longer applies"
      printf '%s\n' "$out" | sed 's/^/    /' >&2
    fi
  done <"$registry"
  for f in "$tree"/tools/planted/*.patch; do
    [ -f "$f" ] || continue
    case $patches in *" ${f##*/} "*) ;; *) say "${f##*/} is in no row of the registry" ;; esac
  done
  [ "$rows" -gt 0 ] || say "the registry has no row, so this measures nothing"
  [ "$bad" -eq 0 ] || return 1
  printf 'check-planted-patches: %s registered defects, every patch applies\n' "$rows"
}

# Each way of disagreeing, on a tree made for it, must be refused.
selftest() {
  scratch=$(mktemp -d "${TMPDIR:-/tmp}/glecma-patches.XXXXXX") || return 1
  trap 'rm -r "$scratch"' EXIT
  fresh() {
    t=$scratch/$1
    mkdir -p "$t/tools/planted" "$t/src"
    printf 'gate:\n\ttrue\n' >"$t/Makefile"
    printf 'one\ntwo\nthree\n' >"$t/src/file"
    printf -- '--- a/src/file\n+++ b/src/file\n@@ -1,3 +1,3 @@\n one\n-two\n+2\n three\n' >"$t/tools/planted/001-a.patch"
    printf '001|a|a defect|001-a.patch|gate\n' >"$t/tools/planted/registry.txt"
  }
  refused() { # case, what the report must say
    if out=$(check "$scratch/$1" 2>&1); then
      printf 'check-planted-patches: selftest: %s passed\n' "$1" >&2
      return 1
    fi
    case $out in
      *"$2"*) ;;
      *) printf 'check-planted-patches: selftest: %s was refused for another reason:\n%s\n' "$1" "$out" >&2; return 1 ;;
    esac
  }
  fresh good
  check "$scratch/good" >/dev/null || { printf 'check-planted-patches: selftest: a good tree was refused\n' >&2; return 1; }
  fresh shared
  printf '002|b|the same defect under another gate|001-a.patch|gate\n' >>"$t/tools/planted/registry.txt"
  check "$scratch/shared" >/dev/null || { printf 'check-planted-patches: selftest: two rows sharing a patch were refused\n' >&2; return 1; }
  fresh rotted
  printf 'uno\ndos\ntres\n' >"$t/src/file"
  refused rotted 'no longer applies' || return 1
  fresh applied
  printf 'one\n2\nthree\n' >"$t/src/file"
  refused applied 'no longer applies' || return 1
  fresh unregistered
  cp "$t/tools/planted/001-a.patch" "$t/tools/planted/002-b.patch"
  refused unregistered 'in no row' || return 1
  fresh missing
  rm "$t/tools/planted/001-a.patch"
  refused missing 'is missing' || return 1
  fresh twice
  printf '001|a|a defect|001-a.patch|gate\n' >>"$t/tools/planted/registry.txt"
  refused twice 'registered twice' || return 1
  fresh misnamed
  mv "$t/tools/planted/001-a.patch" "$t/tools/planted/009-a.patch"
  printf '001|a|a defect|009-a.patch|gate\n' >"$t/tools/planted/registry.txt"
  refused misnamed 'is not named' || return 1
  fresh nogate
  printf '001|a|a defect|001-a.patch|no-such-gate\n' >"$t/tools/planted/registry.txt"
  refused nogate 'has no target' || return 1
  fresh arm
  mkdir -p "$t/tests/unit" && : >"$t/tests/unit/test_one.cpp"
  printf '001|a|a defect|001-a.patch|arm-torture-0-testOne-0\n' >"$t/tools/planted/registry.txt"
  check "$scratch/arm" >/dev/null || { printf 'check-planted-patches: selftest: an arm of a suite was refused\n' >&2; return 1; }
  fresh noarm
  printf '001|a|a defect|001-a.patch|arm-torture-0-testNone-0\n' >"$t/tools/planted/registry.txt"
  refused noarm 'arm of no suite' || return 1
  fresh short
  printf '001|a|001-a.patch|gate\n' >"$t/tools/planted/registry.txt"
  refused short 'five fields' || return 1
  fresh empty
  printf '# nothing\n' >"$t/tools/planted/registry.txt"
  rm "$t/tools/planted/001-a.patch"
  refused empty 'no row' || return 1
  printf 'check-planted-patches: the selftest refused every planted disagreement\n'
}

case ${1:-} in
  --selftest) selftest ;;
  '') echo 'usage: check-planted-patches.sh TREE | --selftest' >&2; exit 2 ;;
  *) check "$1" ;;
esac
