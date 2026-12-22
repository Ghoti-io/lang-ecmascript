# Ghoti.io Lang-ecmascript

An ECMAScript (JavaScript) engine for embedding (`GLECMA`), built on the
Ghoti.io language runtime: `runtime-core` for the execution context, its
budgets and the guest stack, `runtime-heap` for the collected heap, and
`runtime-jit` for compiled code and `runtime-debug` for debugging, which the
execution layers of the engine are written against. It targets
**ECMA-262, 17th edition (ECMAScript 2026)**, with Annex B. It is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite).

The library is the engine and nothing more: the language and its built-in
objects. A web browser, a desktop application shell or a standalone runtime
supplies the event loop, timers, I/O and the DOM through host hooks. The
design, the target and the plan are in
[documentation/design.md](documentation/design.md).

## Status

**The parser, the object model, and a bytecode compiler and interpreter for the whole language.** The library
registers an ECMAScript engine with a runtime-core context, reports its version and target edition, takes source text
(UTF-8 or UTF-16, from a buffer or a stream, validated and copied, with exact line and column locations, under a size
cap), reads it by the whole lexical grammar of the edition, Annex B included, and parses a Script, a Module, an eval or
a dynamic function into a read-only tree, with every early error of the edition. Behind that public surface the engine
compiles the tree to its own bytecode (a function on its first call, or all of them eagerly), verifies the bytecode,
and runs it on runtime-core frames: values, strings, symbols, BigInt, objects with shapes and elements, environments,
realms with the minimal intrinsics the language itself needs, classes and private names, generators, async functions,
`eval`, `with`, tail calls and module code. Budgets, pauses and limits are runtime-core's, and the interpreter polls
at every function entry and loop head. Of the test262 `language/` tree, every in-scope pair parses as it should, and
every pair that needs only what is built runs and passes; the pairs that need a built-in object the standard library
supplies are listed, by cause, in `tests/data-test262-exec-pending.tsv`, each cause assigned to the story that builds it.

What is not here yet: the standard library (the built-in objects beyond the minimal intrinsics), the host API through
which an embedder runs script, and the debugger, snapshots and JIT built on the seams below. No interface is stable:
every header is labelled `@stability free` until the suite's first release.

## Example

```c
#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <stdio.h>

int main(void) {
  GRCORE_Group * group = NULL;
  GRCORE_Context * context = NULL;
  GRCORE_EngineId id = 0;

  if (grcore_group_create(NULL, NULL, &group) != GRCORE_OK ||
      grcore_context_create(group, NULL, &context) != GRCORE_OK) {
    return 1;
  }
  GLECMA_Result result = glecma_engine_register(context, &id);
  if (result != GLECMA_OK) {
    fprintf(stderr, "%s\n", glecma_result_string(result));
    return 1;
  }
  printf("ECMAScript %d is engine %u\n", GLECMA_ECMA262_YEAR, (unsigned)id);
  grcore_context_destroy(context);
  grcore_group_destroy(group);
  return 0;
}
```

`examples/register_engine.c` is the same program with its error handling;
`examples/source_locations.c` creates a source and asks where things are in
it. `make examples` builds and runs both.

## Compiling and running

Compiling and running are internal until the host API: the public entry points are the parse functions and the engine
registration. What exists, and how to exercise it:

- The compiler turns a parsed tree into a tree of code units (`src/compile/`); the bytecode is described by the
  instruction catalog (`tools/opcodes.txt`) and checked by a verifier before anything runs. A unit serializes to a
  canonical form that is the same on every target, with a prefix naming its producer, format version and feature set:
  a damaged byte is a corrupt unit, and a well-formed unit of another producer or version is refused as unsupported
  and says which it met.
- The interpreter (`src/interp/`) runs a unit on runtime-core frames. A run ends finished, paused, unwound by a
  limit, or with an uncaught exception, which is the agent's pending exception and not a library result.
- `make check-test262-exec` runs the test262 `language/` tree through the execution driver in both compile modes and
  with the collector torturing a sample, and compares with the pending ledger; `make check-builtin-scripts` runs the minimal
  intrinsics' own scripts. `make check-builtins` reads the built-ins' property tables (`src/builtins/builtins.def`) and compares
  them with a fresh realm, `make check-builtin-fast` runs every fast-pathed built-in's programs with and without the fast
  paths, and `make check-builtin-pause` runs built-in-heavy programs paused at every Nth poll.
- `make check-node-behavior` runs generated programs under a pinned Node and under this engine and compares the traces
  they log (proper tail calls, which V8 lacks, are classified by rule). It needs a container engine and the pinned
  image, so it is not part of `make test`.
- The seams that the debugger and the host API will use are built and tested with stubs: copy-on-patch break and probe
  patches, an instrumented dispatch with step and count actions, restarting a frame from its entry, replacing the code
  unit of a live record, a call through a runtime-core boundary from another engine in each direction, and the
  engine's debugger descriptor, whose `breakable_locations` answers the position rows of the registered source units.
  `documentation/design.md` describes each.

## The API so far

- `core.h`: `GLECMA_Result` and `glecma_result_string`; the version
  (`glecma_version_string`, `glecma_version_number` and the `GLECMA_VERSION_*`
  macros); the target edition (`GLECMA_ECMA262_EDITION`,
  `GLECMA_ECMA262_YEAR`, `glecma_ecma262_edition`).
- `allocator.h`: `GLECMA_Allocator`, which is cutil's `GCU_Allocator`, and
  `glecma_allocator_default`.
- `engine.h`: `glecma_engine_descriptor`, the static descriptor that
  identifies an ECMAScript frame to runtime-core and its consumers;
  `glecma_engine_register`, which registers it with a context and is
  idempotent; and `glecma_engine_find`.
- `core.h` also holds what every parse call reports through:
  `GLECMA_ERR_SYNTAX`, appended after the shared nine results for source
  text that is not valid ECMAScript; `GLECMA_Location` (offset in input
  units, 1-based line, 0-based column in UTF-16 code units); and
  `GLECMA_Failure` (size first, set with `GLECMA_FAILURE_INIT`; result, static
  message, location, the limit's name for `GLECMA_ERR_LIMIT`, the broken
  rule's code for `GLECMA_ERR_SYNTAX` and the feature's name for a refused
  feature set), written on every return when the caller passes one;
  `GLECMA_Rule`, the append-only rule codes, with `glecma_rule_name` and
  `glecma_rule_clause`; and the Unicode version the engine is pinned to
  (`GLECMA_UNICODE_VERSION`, `glecma_unicode_version`).
- `limits.h`: `GLECMA_Limits` (size first, set with `GLECMA_LIMITS_INIT`, so a
  field can be added without breaking a caller built earlier) and
  `glecma_limits_default`. Its fields are `source_units` (default 64 Mi
  units), `tokens` (48 Mi), `literal_length` (16 Mi code points), `nesting`
  (256 levels), `nodes` (16 Mi) and `native_stack_bytes` (1 MiB, the stack the
  caller grants a parse); zero is a cap of zero.
- `options.h`: `GLECMA_ParseOptions` (size first: the limits, a feature set,
  the goal, the context and the eval context; `glecma_parse_options_default`),
  the goals (`GLECMA_PARSE_SCRIPT`, `_MODULE`, `_DIRECT_EVAL` and `_INDIRECT_EVAL`
  for `glecma_parse`; `_DYNAMIC_FUNCTION` and `_FUNCTION` are recorded in the
  trees of the entries in `goals.h`), the context flags (`GLECMA_CONTEXT_*`),
  `GLECMA_EvalContext` (what direct eval code inherits from the code that
  called `eval`: its strictness, `new.target`, `super` property and call,
  `arguments` in a field initializer, and the private names in scope;
  `glecma_eval_context_default`) and `GLECMA_FeatureSet`
  (`glecma_feature_set_add`, `glecma_feature_set_has`). The pinned edition is
  what an empty feature set accepts; this build defines no feature, so every
  entry that takes the options refuses a non-empty set with
  `GLECMA_ERR_UNSUPPORTED`, naming the feature, before it reads anything.
- `goals.h`: `glecma_parse_dynamic_function` reads the function
  `Function`, `GeneratorFunction`, `AsyncFunction` and `AsyncGeneratorFunction`
  make from their arguments (the parameters alone, the body alone, and the
  assembled text, as clause 20.2.1.1.1 requires), and `glecma_parse_function`
  reads one function again from its range of its source, with
  `GLECMA_FunctionContext` (its kind, its strictness, the flags of the code
  around it, the private names in scope and the first parse's feature set), to
  give the tree the first parse gave it. A function that does not read again
  is `GLECMA_ERR_INTERNAL`, never a syntax error.
- `source.h`: `glecma_source_create_utf8` and `glecma_source_create_utf16`
  copy and validate source text (ill-formed UTF-8 is `GLECMA_ERR_CORRUPT` at
  the first bad byte; a lone UTF-16 surrogate is a code point of its own;
  nothing is stripped, a leading BOM included); `glecma_source_location`
  maps an offset to its line and column, with lines split at ECMA-262's five
  line terminators; `glecma_source_encoding`, `_units`, `_code_points`,
  `_lines`, `_dump`, `_retain` and `_release`. A source is immutable and atomically counted, and any number of
  threads may read one at once.
- `stream.h`: `GLECMA_Stream` over a block of memory, a file or a host's
  reader, and `glecma_source_create_stream`, which reads one to its end into a
  source equal to the one the buffer constructors make from the same bytes
  (the size cap is checked as the bytes arrive).
- `tree.h`: `glecma_parse` parses a source into a `GLECMA_Tree`, which the
  caller destroys with `glecma_tree_destroy`; the tree is read through
  `glecma_tree_root` and the walker (`glecma_node_kind`, `_flags`,
  `_operator`, `_start`, `_end`, `_location`, `_child_count`, `_child`,
  `_text`), and listed with `glecma_tree_dump`; `glecma_tree_goal`,
  `glecma_tree_strict` and `glecma_tree_eval_context` give the goal the tree was
  read for, the strictness it ended in and, for direct eval code, the context
  it was read in. A node's children are
  positional (an empty slot is `NULL`), its range is exactly the text
  `Function.prototype.toString` gives for a function or class, and a walker
  that has a default case for a kind it does not know keeps working as kinds
  are added. The tree holds one counted reference to its source and keeps no
  pointer into the caller's buffer.

```c
GLECMA_Tree * tree = NULL;
GLECMA_Failure failure = GLECMA_FAILURE_INIT;
GLECMA_Result result = glecma_parse(source, NULL, NULL, &failure, &tree);
if (result == GLECMA_ERR_SYNTAX) {
  // The rule says what the grammar refused, the location where.
  fprintf(stderr, "%s (%s) at line %zu, column %zu\n", failure.message,
      glecma_rule_name(failure.rule), failure.location.line,
      failure.location.column);
  return 1;
} else if (result != GLECMA_OK) {
  fprintf(stderr, "%s\n", glecma_result_string(result));
  return 1;
}
glecma_tree_dump(tree, stdout);
glecma_tree_destroy(tree);  // the source is the caller's to release
```

A parse on a thread with a small stack says so: set
`GLECMA_ParseOptions::limits->native_stack_bytes` to what the thread can
spare, and a deep input is refused with `GLECMA_ERR_LIMIT` naming
`native_stack_bytes`, never a fault.

```c
GLECMA_Source * source = NULL;
GLECMA_Failure failure = GLECMA_FAILURE_INIT;
GLECMA_Result result =
    glecma_source_create_utf8(text, length, NULL, NULL, &failure, &source);
if (result == GLECMA_ERR_CORRUPT) {
  // The location names the first ill-formed byte.
  fprintf(stderr, "%s at line %zu, column %zu\n",
      failure.message != NULL ? failure.message : "ill-formed UTF-8",
      failure.location.line, failure.location.column);
  return 1;
} else if (result == GLECMA_ERR_LIMIT) {
  fprintf(stderr, "over the %s limit\n", failure.limit);
  return 1;
} else if (result != GLECMA_OK) {
  fprintf(stderr, "%s\n", glecma_result_string(result));
  return 1;
}
GLECMA_Location location;
if (glecma_source_location(source, offset, &location) == GLECMA_OK) {
  printf("line %zu, column %zu\n", location.line, location.column);
} else {
  // Past the end, or inside a multi-unit code point.
  fprintf(stderr, "offset %zu is not a position\n", offset);
}
glecma_source_release(source);
```

Outputs are written only on success, and a failure leaves nothing allocated.
A NULL allocator means the default, and NULL limits mean the defaults.

## Building

```bash
export PKG_CONFIG_PATH="<prefix>/share/pkgconfig"
make test PREFIX=<prefix>
```

`<prefix>` holds `cutil`, `runtime-core`, `security`, `unicode`, `chron`, `locale`, `regex`, `math` and `runtime-heap`, installed by the suite's
`install.sh` or by each library's `make install PREFIX=<prefix>`. pkg-config
is the only way the library finds them. Pass `PREFIX` on every make: it is
also what gives the built programs their run path. Once installed, a program
links with `pkg-config --cflags --libs ghoti.io-lang-ecmascript-0`, and
`make check-install PREFIX=<prefix>` proves that path with a C and a C++
consumer.

The tokenizer and the builder interface are internal: `glecma_parse` is the
public entry that reads source, and the tests, fuzzers and benchmarks reach
the tokenizer and the checking builder directly. `make fuzz-replay` runs the seed corpus of the
tokenizer, source, parser, goals and allocation-failure fuzzers through their entry points;
`make fuzz-tokenizer`, `make fuzz-source`, `make fuzz-parser`, `make fuzz-goals` and `make fuzz-alloc`
build them for libFuzzer (clang), and `make fuzz-campaign-<harness>` runs one for a day (or
`FUZZ_CAMPAIGN_SECONDS`) from a scratch copy of its seeds, slices of the real-world corpus and a
dictionary. `make bench` reports the throughput of the source decoder, the tokenizer, the parser (the
Module goal included) and the function re-parse over small seed files, and, over the real-world corpus,
the decoder, tokenizer, parser and tree destruction with each case's peak memory.

`make test` is what every change passes; its unit suites run beside each other (`make test-units` runs only those). `make test-full RELOCATE_PREFIX=<prefix2>` runs all of it and the collector's
torture gates (`test-torture`, `test-mark-torture`, `test-weak-poison`), several times as long; `<prefix2>` holds a
`runtime-heap` built with `RELOCATE=yes`, whose collector moves objects.

`make test` runs the unit tests and the gates: every exported symbol carries
the version namespace (`check-symbols`), every public header carries a
stability label (`check-labels`), the library includes and links nothing but
its declared dependencies (`check-edges`), every compile flag set disables
floating-point contraction (`check-fp-contract`) and computes a `double` in SSE on 32-bit x86 (`check-arch-flags`), strict-aliasing warnings are
armed (`check-aliasing`) and every compile rule records its flags
(`check-stamps`), the limit names are an append-only registry
(`check-limit-names`), no local property descriptor or outcome starts as
whatever the stack held (`check-initialized`), the benchmark harness exists and runs (`check-bench`),
no path answers `GLECMA_ERR_UNSUPPORTED` for anything but a feature the build
lacks or a stream operation (`check-unsupported`), the real-world corpus parses
(`check-corpus`) and the fuzz seeds replay clean (`fuzz-replay`). The test262
and the real-world corpora are fetched, never committed, and hash-checked
(`make fetch-test262`, `make fetch-corpus`, `make fetch-ucd`). `make check-node-differential`
compares the accept and refuse decisions with a pinned Node in a container
(`make fetch-node-oracle` pulls the image), each disagreement classified in
`tests/data-node-differences.tsv`. `make check-planted` applies
each planted defect in `tools/planted/` to a scratch copy and requires its
gate to fail; `make test` checks only that every registered patch still applies
(`make check-planted-patches`), and runs one test, two agents on separate
threads, under ThreadSanitizer (`make check-tsan-agents`, Linux). `make test-asan`, `make test-tsan` and `make test-valgrind`
run the same tests under the sanitizers. `make test-timing` runs the checks
that are ratios of wall-clock times (a parse's time linear in its input, and a
nest's cost per level flat in its depth); a loaded host moves such a ratio, so
they are meant for a quiet host and are not part of `make test`, which builds
them and asserts the memory half of the same sweeps. `make help` lists every
target.

## License

LGPL-3.0-only. `COPYING` holds the GPL-3.0 and `COPYING.LESSER` the LGPL-3.0
that is written as additional permissions on top of it. Contributions are not
being accepted at this time; `CONTRIBUTING.md` says why.
