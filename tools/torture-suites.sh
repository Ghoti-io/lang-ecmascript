#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-only
#
# Prints the target name of every unit suite that makes a heap: one whose
# source includes tests/agent_fixture.h, directly or through other headers of
# tests/. The torture gates run exactly these.
cd "$(dirname "$0")/../tests" || exit 1
reach=agent_fixture.h
grew=yes
while [ "$grew" = yes ]; do
  grew=no
  for h in *.h; do
    case " $reach " in *" $h "*) continue ;; esac
    for r in $reach; do
      if grep -q "^#include \"$r\"" "$h"; then
        reach="$reach $h"
        grew=yes
        break
      fi
    done
  done
done
for f in unit/test_*.cpp; do
  for r in $reach; do
    if grep -q "^#include \"\.\./$r\"" "$f"; then
      basename "$f" .cpp | sed 's/test_/test/; s/^test\([a-z]\)/test\U\1/'
      break
    fi
  done
done
