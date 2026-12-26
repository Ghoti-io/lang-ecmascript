#!/bin/sh
#
# Fail if GLECMA_ERR_UNSUPPORTED is returned from a place that is not a feature
# the build may lack.
#
# While the parser was being built, work not yet built answered
# GLECMA_ERR_UNSUPPORTED, which never passes a negative test of the conformance
# suite. It no longer may: the result means a feature the build does not define
# (a name in a feature set the build lacks, answered by the parse and tokenizer
# entries), an operation a kind of stream cannot do (a seek or a size on a
# callback stream), or a context's heap the engine cannot attach to (its mode,
# its address range, a dependency's version), a well-formed code unit this
# build cannot use or whose features its realm lacks, or a module that needs
# linking before it can run, and nothing else. So the source files that mention it are
# named here, one by one, with the reason, and a file that mentions it and is
# not named fails; so does a named file that no longer mentions it (a stale
# row says a path is there that is not).
#
# Usage: check-unsupported.sh <root>   (the library root)
#
# Fails on an empty population: a tree with no source measured nothing.

set -eu

ROOT="${1:?usage: check-unsupported.sh <root>}"
cd "$ROOT"

# file: why it may say GLECMA_ERR_UNSUPPORTED
allowed="src/core/core.c src/parse/entry.c src/lex/lexer.c src/lex/lexer.h src/source/stream.c src/agent/agent.c src/agent/agent.h src/engine/engine.c src/engine/engine.h src/interp/interp.c src/unit/verify.c src/unit/serial.c src/compile/compile.c src/compile/compile.h src/object/wrapper.c src/interp/kernel_function.c src/realm/realm.c src/realm/realm.h"
# (interp.c: also a unit whose
#  features its realm lacks, and a module that needs linking, which is not built until modules are linked.
# core.c: the name of the result and the conversion of runtime-core's own;
#  entry.c, lexer.c and lexer.h: a feature set naming a feature the build
#  lacks; stream.c: seek and size on a callback stream; agent.c and agent.h:
#  a refused attach to a heap whose mode or address range the engine cannot
#  use, or a free dependency of another version; engine.c and engine.h: the same
#  dependency check at the engine's registration. verify.c and serial.c: a code
#  unit of a core version, set, feature or build this one does not have, as the
#  container floor asks. interp.c: a call of a function whose unit is not yet
#  compiled, a feature this build lacks until the function story. compile.c and compile.h: the compile entry
#  takes a feature set and refuses one that names a feature the build lacks, before any work.
#  builtins.c: a built-in function whose C steps meet a case the dialect cannot yet express (an array-like with an
#  accessor, for Function.prototype.apply): the run ends with the internal unsupported reason, never a result a script
#  can see, until the construct it waits for is built. wrapper.c: ToObject of a primitive whose wrapper object is not
#  built (a String's), which ends the run the same way. kernel_function.c: dynamic code (eval, the Function
#  constructor) that meets a construct the compiler has not built ends the run the same way, the construct named.
#  realm.c: the settle of a heap image whose realm has a time zone the host's zone database does not have, which is
#  data the image needs and this host lacks; realm.h says so of the function.)

total=0
found=
for file in $(find src -type f \( -name '*.c' -o -name '*.h' \) | sort); do
  total=$((total + 1))
  if grep -q 'GLECMA_ERR_UNSUPPORTED' "$file"; then
    found="$found $file"
    case " $allowed " in
      *" $file "*) ;;
      *)
        printf 'check-unsupported: %s mentions GLECMA_ERR_UNSUPPORTED, and it is not a place that can mean a feature the build lacks, an operation a stream cannot do a heap the engine cannot use or a code unit this build cannot read\n' "$file" >&2
        exit 1 ;;
    esac
  fi
done
[ "$total" -gt 0 ] || { printf 'check-unsupported: no source under src/; this gate is measuring nothing\n' >&2; exit 1; }
for file in $allowed; do
  case " $found " in
    *" $file "*) ;;
    *)
      printf 'check-unsupported: %s is allowed to say GLECMA_ERR_UNSUPPORTED and no longer does; remove it from the list\n' "$file" >&2
      exit 1 ;;
  esac
done
printf 'check-unsupported: %d source files, %d name GLECMA_ERR_UNSUPPORTED, each for a feature the build lacks, a stream operation, a heap the engine cannot use, a code unit this build cannot read or data this host lacks\n' \
  "$total" "$(printf '%s\n' $found | wc -l)"
