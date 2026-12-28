#!/bin/sh
# Fails when a local GLECMA_PropertyDescriptor or GLECMA_Outcome is declared without an initializer.
#
# Both hold handles, and what prepares one (glecma_desc_prepare, glecma_outcome_prepare) keeps each handle that is
# valid and clears what it holds. A declaration without an initializer has whatever the stack held, which can be the
# handle of a live value: the value is then lost, on the calls and the targets where the bytes happen to match. The
# address of the variable is passed to another function, so no compiler warning sees it.
#
# The gate reads lines: a declaration is a line of its own, of one or more names, in a function (indented). A member of
# a struct is excepted by the struct it is in. It first checks its own pattern on a planted file.
#
# Usage: check-initialized.sh [root]
set -u
root=${1:-.}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/glecma-initialized.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT

# Prints "file:line: text" of each bare declaration, then the number of initialized ones on a line "initialized N".
scan() {
  awk '
    FNR == 1 { depth = 0 }
    /^[ \t]*(typedef )?(struct|union)[^();=]*\{[ \t]*(\/\/.*)?$/ { depth++; next }
    depth > 0 && /^[ \t]*\}/ { depth--; next }
    depth == 0 && /^[ \t]+(static )?GLECMA_(PropertyDescriptor|Outcome) [A-Za-z_]/ {
      line = $0; sub(/\/\/.*/, "", line)
      if (line ~ /[={]/) { good++; next }
      if (line !~ /;[ \t]*$/ || line ~ /\(/) { next }
      { print FILENAME ":" FNR ": " $0 }
    }
    END { print "initialized " good + 0 }' "$@"
}

cat > "$tmp/control.c" <<'C'
typedef struct {
  GLECMA_Outcome member;
} Holder;
struct Other {
  GLECMA_PropertyDescriptor member;
};
GLECMA_Outcome declared(int a);
void f(void) {
  GLECMA_PropertyDescriptor good = GLECMA_PROPERTY_DESCRIPTOR_INIT;
  GLECMA_Outcome made = fresh();
  GLECMA_PropertyDescriptor also_good{}, and_good{};
  GLECMA_PropertyDescriptor bad_one;
    GLECMA_Outcome bad_two; // with a comment
  GLECMA_Outcome bad_three, bad_four;
  GLECMA_Outcome bad_five[2];
}
C
# The list the control is read from is made as the tree's is, so a kind of file the list leaves out fails here.
sources() {
  find "$@" -name '*.c' -o -name '*.inc' -o -name '*.h' -o -name '*.cpp'
}
mkdir "$tmp/control"
mv "$tmp/control.c" "$tmp/control/control.inc"
# shellcheck disable=SC2046
control=$(scan $(sources "$tmp/control"))
if [ "$(printf '%s\n' "$control" | grep -c 'bad_')" -ne 4 ] || [ "$(printf '%s\n' "$control" | wc -l)" -ne 5 ] ||
    ! printf '%s\n' "$control" | grep -qx 'initialized 3'; then
  printf 'check-initialized: the control file was read wrongly, so this gate measures nothing:\n%s\n' "$control" >&2
  exit 1
fi

sources "$root/src" "$root/tests" "$root/tools" | sort > "$tmp/files"
# shellcheck disable=SC2046
found=$(scan $(cat "$tmp/files"))
good=$(printf '%s\n' "$found" | sed -n 's/^initialized //p')
bad=$(printf '%s\n' "$found" | grep -v '^initialized ')
if [ -n "$bad" ]; then
  printf 'check-initialized: declared without an initializer (GLECMA_PROPERTY_DESCRIPTOR_INIT, GLECMA_OUTCOME_INIT):\n%s\n' "$bad" >&2
  exit 1
fi
if [ "${good:-0}" -lt 50 ]; then
  printf 'check-initialized: found only %s declarations; the pattern has rotted\n' "${good:-0}" >&2
  exit 1
fi
printf 'check-initialized: %s local descriptors and outcomes, each with an initializer\n' "$good"
