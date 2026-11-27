#!/bin/sh
# Fails when the registry of limit names (tools/limit-names.txt) and the
# members of GLECMA_Limits disagree, or when a name already committed has been
# removed, renamed or moved.
#
# Usage: check-limit-names.sh [root]
set -u
root=${1:-.}
registry=$root/tools/limit-names.txt
header=$root/include/ghoti.io/lang-ecmascript/limits.h
fail() { printf 'check-limit-names: %s\n' "$1" >&2; exit 1; }

[ -f "$registry" ] || fail "$registry is missing"
[ -f "$header" ] || fail "$header is missing"

names=$(grep -v '^#' "$registry" | grep -v '^[[:space:]]*$')
[ -n "$names" ] || fail "the registry holds no names, so this gate checks nothing"

# The members of the struct, less the size-first header.
members=$(awk '/^typedef struct GLECMA_Limits/{on=1;next} /^} GLECMA_Limits;/{on=0}
  on && /;/ { line=$0; sub(/\/\/\/<.*/,"",line); sub(/;.*/,"",line); n=split(line,a,/[ \t*]+/); print a[n] }' "$header" \
  | grep -v '^size$' | grep -v '^reserved$')
[ -n "$members" ] || fail "found no members in GLECMA_Limits; the pattern has rotted"

for n in $names; do
  printf '%s\n' "$members" | grep -qx "$n" || fail "registered name '$n' is not a member of GLECMA_Limits (removed or renamed)"
done
for m in $members; do
  printf '%s\n' "$names" | grep -qx "$m" || fail "member '$m' of GLECMA_Limits is not in the registry"
done

# Append-only against the committed registry, when there is one to compare.
if git -C "$root" rev-parse --git-dir >/dev/null 2>&1 &&
    git -C "$root" cat-file -e HEAD:tools/limit-names.txt 2>/dev/null; then
  old=$(git -C "$root" show HEAD:tools/limit-names.txt | grep -v '^#' | grep -v '^[[:space:]]*$')
  i=0
  for o in $old; do
    i=$((i + 1))
    now=$(printf '%s\n' "$names" | sed -n "${i}p")
    [ "$now" = "$o" ] || fail "committed name '$o' (entry $i) is now '${now:-<missing>}': the registry is append-only"
  done
fi
printf 'check-limit-names: %s names, all members registered\n' "$(printf '%s\n' "$names" | wc -l)"

# The engine's limit names: every option of src/agent/options.def is an
# `option` row, in order, every `option` row is an option, and the file is
# append-only against the committed copy.
engine=$root/tools/engine-limit-names.txt
defs=$root/src/agent/options.def
[ -f "$engine" ] || fail "$engine is missing"
[ -f "$defs" ] || fail "$defs is missing"
options=$(sed -n 's/^GLECMA_OPTION([A-Z_]*, *"\([a-z_]*\)".*/\1/p' "$defs")
[ -n "$options" ] || fail "found no option in $defs; the pattern has rotted"
listed=$(grep -v '^#' "$engine" | awk -F'\t' '$1 == "option" {print $2}')
[ "$options" = "$listed" ] || fail "the options of $defs ($(echo $options)) and the option rows of $engine ($(echo $listed)) differ"
erows=$(grep -v '^#' "$engine" | grep -v '^[[:space:]]*$')
for n in $(printf '%s\n' "$erows" | cut -f2); do
  printf '%s\n' "$names" | grep -qx "$n" && fail "'$n' is both a GLECMA_Limits name and an engine limit name"
done
if git -C "$root" rev-parse --git-dir >/dev/null 2>&1 &&
    git -C "$root" cat-file -e HEAD:tools/engine-limit-names.txt 2>/dev/null; then
  old=$(git -C "$root" show HEAD:tools/engine-limit-names.txt | grep -v '^#' | grep -v '^[[:space:]]*$')
  i=0
  printf '%s\n' "$old" | while IFS= read -r o; do
    i=$((i + 1))
    now=$(printf '%s\n' "$erows" | sed -n "${i}p")
    [ "$now" = "$o" ] || { printf 'check-limit-names: committed engine row %s (%s) is now %s: the file is append-only\n' "$i" "$o" "${now:-<missing>}" >&2; exit 1; }
  done || exit 1
fi
printf 'check-limit-names: %s engine limit names, every option registered\n' "$(printf '%s\n' "$erows" | wc -l)"
