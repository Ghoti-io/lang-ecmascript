#!/bin/sh
# Copies standard input to FILE, and leaves FILE alone (its time included)
# when it holds the same bytes already. A rule that is made in every run of
# make writes its stamp or header through this, so nothing is rebuilt for a
# file that did not change.
#
# The new text goes to a file of this process beside FILE and is renamed over
# it, because several makes may run the same rule at once: `make -j test-full`
# starts one for each torture gate. With one shared name, one of them renamed
# the file another was about to compare, and the gate failed.
#
# Usage: ... | write-if-changed.sh FILE ; write-if-changed.sh --selftest
set -u

if [ "${1:-}" = "--selftest" ]; then
  d=$(mktemp -d "${TMPDIR:-/tmp}/glecma-write.XXXXXX") || exit 1
  trap 'rm -r "$d"' EXIT
  bad=0
  i=0
  while [ $i -lt 40 ]; do
    (n=0; while [ $n -lt 25 ]; do printf 'text %s\n' "$((n % 2))" | "$0" "$d/f" || { : > "$d/failed"; }; n=$((n + 1)); done) 2>/dev/null &
    i=$((i + 1))
  done
  wait
  [ ! -e "$d/failed" ] || { printf 'write-if-changed: a writer beside others failed\n' >&2; bad=1; }
  printf 'same\n' | "$0" "$d/f"
  touch -t 200001010000 "$d/f"
  printf 'same\n' | "$0" "$d/f"
  [ -z "$(find "$d/f" -newermt 2001-01-01)" ] || { printf 'write-if-changed: an unchanged file was written\n' >&2; bad=1; }
  printf 'other\n' | "$0" "$d/f"
  [ "$(cat "$d/f")" = other ] || { printf 'write-if-changed: a changed file was not written\n' >&2; bad=1; }
  [ "$(ls "$d" | wc -l)" -eq 1 ] || { printf 'write-if-changed: a temporary file was left\n' >&2; bad=1; }
  [ $bad -ne 0 ] || printf 'write-if-changed: 1,000 writes by 40 writers at once, none failed\n'
  exit $bad
fi

file=${1:?usage: write-if-changed.sh FILE}
new=$file.$$
trap 'rm -f "$new"' EXIT
cat > "$new" || exit 1
if ! cmp -s "$new" "$file"; then
  mv -f "$new" "$file"
fi
