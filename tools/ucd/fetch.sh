#!/bin/sh
#
# Fetch the files of the Unicode Character Database that `make check-ucd-strings` reads, of the version the engine is built
# on, into third_party/ucd/<version>/, checking each against its pinned SHA-256 (tools/ucd/SHA256SUMS).
#
# Licence: the files are Unicode, Inc.'s, under the Unicode License; they are fetched and never committed.
#
# Usage:  tools/ucd/fetch.sh
#
# Copyright 2026 by Corey Pennycuff

set -eu

root=$(cd "$(dirname "$0")/../.." && pwd)

sha256() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print $1}'
  else
    shasum -a 256 "$1" | awk '{print $1}'
  fi
}

while read -r want path; do
  case $want in ''|\#*) continue ;; esac
  dest="$root/third_party/ucd/$path"
  if [ -s "$dest" ] && [ "$(sha256 "$dest")" = "$want" ]; then
    printf 'have    ucd %s\n' "$path"
    continue
  fi
  printf 'fetch   ucd %s\n' "$path"
  mkdir -p "$(dirname "$dest")"
  curl --fail --silent --show-error --location --output "$dest.partial" \
      "https://www.unicode.org/Public/$(dirname "$path")/ucd/$(basename "$path")"
  got=$(sha256 "$dest.partial")
  if [ "$got" != "$want" ]; then
    rm -f "$dest.partial"
    printf 'fetch.sh: %s has digest %s, not the pinned %s\n' "$path" "$got" "$want" >&2
    exit 1
  fi
  mv "$dest.partial" "$dest"
done <"$root/tools/ucd/SHA256SUMS"
