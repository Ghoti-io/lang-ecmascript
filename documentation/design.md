# Design

**Status:** the language of the 17th edition and its built-in objects run inside the library: source text, the
tokenizer, the parser, the compiler and the interpreter over the collected heap. Modules are parsed and not yet loaded
or linked, and there is no public interface that runs a script, so the only public surface is the parser and the engine's
registration with a context. There is no compiled code (JIT) and no `Intl`.

`lang-ecmascript` is an ECMAScript (JavaScript) engine for embedding: a
library that a host program links to run script under budgets it sets. It
is built on the suite's language runtime: `runtime-core` for the execution
context and the guest stack, `runtime-heap` for the collected heap,
`runtime-jit` for compiled code and `runtime-debug` for debugging. The same
runtime runs the suite's other languages, so a script, a WebAssembly module
and a Tang template can share one context, one set of budgets and one
debugger.

## The hosts it is for

The engine is meant to sit underneath several kinds of program:

- **A web browser.** Page script, with the DOM and CSSOM bound as host
  objects. This is why Annex B is in scope and why the host API has to be
  able to describe host-defined objects (WebIDL interfaces) cheaply.
- **A desktop application shell** in the manner of Electron: page script and
  privileged application script in separate realms or contexts, with the
  host deciding what each may reach.
- **A command-line program**: a host that runs scripts and module graphs
  loaded from files, and gives them whatever library of its own it chooses.
  The engine supplies no such library, and being compatible with another
  runtime's package ecosystem is not a goal.
- **Any application that wants scripting**: configuration, plugins, rules,
  automation, where untrusted code must be stopped rather than trusted.

None of these is part of the library. The engine implements ECMA-262: the
language and its built-in objects. Everything else a JavaScript programmer
thinks of as "JavaScript" - `setTimeout`, `console`, `fetch`, the DOM, `fs`,
`process`, the event loop itself - is defined by a host specification (HTML,
WHATWG, Node's API) and is the host's to provide through the hooks below. A
host library for each of the programs above is separate work.

## The target

**ECMA-262, 17th edition (ECMAScript 2026)**, approved by the Ecma General
Assembly on 30 June 2026, with **Annex B** (additional ECMAScript features for
web browsers). `GLECMA_ECMA262_EDITION` and `GLECMA_ECMA262_YEAR` in `core.h`
state it, and `glecma_ecma262_edition()` reports it at run time.

- The edition is **pinned**. A feature that is in a later draft and not in
  the 17th edition is not implemented ahead of time, however settled it
  looks. Moving to a later edition is one deliberate change: the header
  constants, the pinned conformance suite and this document together.
- **ECMA-402** (the internationalization API, `Intl`) is a separate standard
  and is not in scope as an object. The locale-sensitive methods ECMA-262
  defines (`toLocaleString` and its relatives) do not take the fallback
  form the edition permits: each returns what ECMA-402's algorithms give for
  the locale `und` with default options. The number and date methods call
  the number-pattern and date-format interfaces of the sibling libraries
  with the root locale's data passed in as an argument, and
  `toLocaleUpperCase` and `toLocaleLowerCase` use the root case mappings, so
  that an ECMA-402 layer calls the same interfaces with another locale's
  data and options and changes none of these results.
- **Temporal** is not in the 17th edition and is not implemented.
- **Conformance is measured by test262**, the official conformance suite,
  pinned to a commit that matches the edition. A test is in scope, or out of
  scope by its feature flags with a reason recorded beside it. An
  out-of-scope test is reported as such and never counted as a pass, and a
  skip cannot hide a test whose features are all in scope. The suite is
  fetched by a tool into an ignored directory and verified against a pinned
  checksum, never copied into this repository.

Where the specification leaves a choice to the implementation
(implementation-defined or host-defined behavior), the choice is named in the
documentation and tested as a choice.

## What exists

| Piece | Where | What it does |
| --- | --- | --- |
| Result vocabulary | `core.h` | The suite's shared nine results, `glecma_result_string` |
| Version and edition | `core.h`, `libver.h` | Generated version macros, the version functions, the target edition |
| Allocator | `allocator.h` | cutil's allocator under this library's name |
| Engine descriptor | `engine.h` | The descriptor runtime-core uses to recognize ECMAScript frames, and idempotent registration with a context |
| Syntax result, locations, failure record | `core.h` | `GLECMA_ERR_SYNTAX` appended after the shared nine; `GLECMA_Location`; `GLECMA_Failure`, which every parse call writes |
| Limits | `limits.h` | `GLECMA_Limits` and `glecma_limits_default`; the source, token, literal-length, nesting, node and native-stack caps (`source_units`, `tokens`, `literal_length`, `nesting`, `nodes`, `native_stack_bytes`) |
| Rule codes | `core.h` | `GLECMA_Rule`, the append-only codes of the rules a syntax error can break, with `glecma_rule_name` and `glecma_rule_clause` |
| Parse options, feature set | `options.h` | `GLECMA_ParseOptions` (the limits, a feature set, the goal, the context and the eval context), the goals and context flags, `GLECMA_EvalContext`, and `GLECMA_FeatureSet` (`glecma_feature_set_add`, `glecma_feature_set_has`); a set naming a feature the build lacks is refused. The names the build defines are the rows of `src/core/features.def`, which is empty |
| Goals beyond a source | `goals.h`, `src/parse/dynamic.c`, `src/parse/reparse.c` | `glecma_parse_dynamic_function` and `glecma_parse_function` with `GLECMA_FunctionContext`: CreateDynamicFunction's parsing steps, and one function read again from its range (see "The dynamic-function goal" and "The function re-parse goal") |
| Unicode version | `core.h` | `GLECMA_UNICODE_VERSION` and `glecma_unicode_version()` |
| Tokenizer | `src/lex/` (internal) | The whole lexical grammar, with Annex B, in each input element goal; reached through two internal entries |
| Source text | `source.h` | `GLECMA_Source`: UTF-8 or UTF-16 text copied, validated and checkpointed at creation; counts, the offset-to-location query, a dump, `glecma_source_retain` and `glecma_source_release` (the holders are counted atomically; the last release frees) |
| Parser and tree | `tree.h`, `src/parse/` | `glecma_parse`: a Script, a Module, or direct or indirect eval code into a read-only tree (`GLECMA_Tree`) with a walker, source ranges, a dump and one counted reference to its source; the builder interface with the tree builder and the checking builder; declaration and reference events (see "The parser") |
| Input stream | `stream.h` | `GLECMA_Stream` over memory, a file or a host's reader, and `glecma_source_create_stream` |
| Benchmark harness | `bench/`, `benchmarks.md` | `make bench`, a smoke run and an empty-`bench/` gate in `make test`, a calibration case, and the decoder, tokenizer, parser, tree destruction, module and function re-parse cases over small seed files and, in `bench_corpus.c`, over the real-world corpus with each case's peak memory; no budget is asserted, and the first figures are in the history |
| Real-world corpus | `tools/corpus/`, `tools/check-corpus.py`, `bench/bench_corpus.c` | Eighteen files of twelve packages fetched by hash and never committed; `check-corpus` parses each as its goal, in both encodings and with both builders, and reads every function again (see "The real-world corpus") |
| Node differential | `tools/check-node-differential.py`, `tools/node-oracle/`, `tools/gen-programs.py`, `tests/data-node-differences.tsv` | The accept/refuse decision compared with a pinned Node over test262, the corpus, the fuzz seeds and generated programs, every disagreement classified (see "The Node differential") |
| Hostile-input tests | `tests/unit/test_hostile.cpp`, `tests/timing/timing_hostile.cpp`, `tests/hostile_sweeps.h`, `tests/fuzz/` | The doubling (memory in `make test`, time in `make test-timing`), depth (`make test-timing`), limit, allocation-failure and thread sweeps, and eleven fuzz harnesses with a dictionary and a campaign target (see "Hostile input" and "Fuzzing") |
| Planted defects | `tools/planted/`, `tools/check-planted.sh` | The registry of defects each gate must be seen to fail on, and the target that applies each to a scratch tree; a planted tree must build before a test-running gate's failure counts, and a test binary that runs past its limit (600 s for a plant) is reported as caught by the limit. `make check-planted-patches`, part of `make test`, builds nothing: it fails when a registered patch no longer applies or the registry and the patch files disagree, and its selftest plants each disagreement |
| Test runner | `tools/run-gtest-full.sh` | Runs one whole test binary for a gate: no inherited selection, no zero-test or all-skipped pass, and a time limit per binary (`GTEST_FULL_TIMEOUT`, 1800 s, a torture arm included, whose long suites are cut into shards; 14,400 under Valgrind) past which the binary is stopped and the gate fails with a `TIMEOUT` line; `make check-gtest-full` plants each failure, a hang included |
| test262 gate | `tools/check-test262.py`, `tests/t262/`, `tools/test262/` | The pinned corpus, fetched and checked against a list of checksums; the classification and tag tables; the parse score in `make test` with a pending ledger (see "test262") |
| Clause concordance | `documentation/clause-concordance.tsv`, `tools/ecma262/`, `tools/check-clauses.py` | The 16th-to-17th clause numbers, built from the editions' text, and a gate that fails a cited clause the 17th lacks |
| Value word | `src/value/` (internal) | Every value and sentinel in one 64-bit word, NaN-boxed with references tagged; the codec every heap type and the root source name; the one Number constructor, with NaN canonicalized and the int32 form; Number::equal, sameValue and sameValueZero (see "The value word") |
| Agent | `src/agent/` (internal) | The engine's one key, attach to the context's heap with its refusals named in the failure record's `reason`, the one root source with the ten agent root slots, and the engine options (see "The agent", "The engine options"), and the per-agent shape thresholds and internal hooks (see "Objects and shapes") |
| Handle scopes | `src/agent/handles.c` (internal) | One 64-bit handle of a scope serial and an index, checked on every use; the per-agent scope stack, escaped handles (see "Handle scopes") |
| Slot array | `src/heap/` (internal) | The first heap type, the out-of-line store tables are built from; the engine's allocation and store entries (see "The heap, and the rules the engine's code keeps") |
| Torture gates | `make test-torture`, `make test-mark-torture` (in `make test-full`), `tests/agent_fixture.h`, `tools/check-gc-points.py` | Every heap-making suite under collection and relocation at every GC point with barrier verify, and under an interleaved mark, each under 4, 16 and 64 KiB page granules, with the GC points acted on reported by kind |
| Value-word measurement | `bench/value_word.c`, `bench/measure.h` | The candidates for the word measured under the per-type codec; its parts are reused for the next representation measured (the string forms) |
| Strings | `src/string/` (internal) | Immutable UTF-16 code-unit sequences in the Latin-1/UTF-16 dual form, a long concatenation or substring sharing text through views; creation from Latin-1, UTF-16 and UTF-8, length, code unit, concatenation, substring, equality, code-unit order, the cached hash and conversion to UTF-8 through cutil; the `string_units` option (see "Strings") |
| String-representation measurement | `bench/string_repr.c` | Flat UTF-16 against the Latin-1/UTF-16 dual form over the corpus's names and string values and generated workloads (see "Choosing the representation") |
| Atoms and the agent record | `src/key/atom.c` (internal) | The heap object the `well_known_symbols` root slot names; the atom table, one weak array of the heap with a hash index beside it; interning by content; the hash seed and the rehash under a new one (see "Atoms, symbols, BigInt and property keys") |
| Symbols | `src/key/symbol.c` (internal) | Symbol values with a never-reused serial, the thirteen well-known symbols, the registered-symbol table (`Symbol.for`, KeyForSymbol) and CanBeHeldWeakly |
| Property keys | `src/key/key.c` (internal) | A key is an integer index, an atom or a symbol, canonicalized once when it is made, from a string, an integer or a symbol |
| BigInt | `src/bigint/` (internal) | The heap representation behind limb accessors, canonical (no high zero limb, no negative zero); equality, order and hash by value; the `bigint_bits` option |
| Value identities and hash | `src/value/equal.c` (internal) | SameValue, SameValueZero and IsStrictlyEqual over every kind of value, and the value hash that agrees with SameValueZero, which returns a refusal when an object's stable ID cannot be issued |
| Weak-slot poison gate | `make test-weak-poison` (in `make test-full`) | Every heap-making suite with the heap's weak slots kept poisoned in memory, so a read of one that is not the weak-read entry reads a wrong word |
| Atom-table measurement | `bench/atom_table.c` | The atom table's bytes and collection time per atom against one weak cell per atom (see "The atom table") |
| Objects and shapes | `src/object/` (internal) | Ordinary objects with their prototype in the shape, immutable shared shapes reached by transitions in weak tables, property tables shared along a chain, the dictionary form, per-type root shapes, validity cells with `cells.def`, the two watch bits, location records, lazy data slots with `materializers.def`, and the `object_properties` option (see "Objects and shapes") |
| Indexed elements | `src/object/elements.c` (internal), `make check-elements` | The one element layer: the none, packed, holey and sparse forms with the unboxed kinds reserved, the going-sparse rule, index masking in every bound-checked helper under the context policy, the truncate primitive, the `no_indexed_prototype` cell, and the `elements_length` and `sparse_elements` options (see "Indexed elements") |
| Object differential | `tests/unit/test_objdiff.cpp` | Generated operation sequences run against the engine and a plain model of the same clauses, compared after every step, under eight threshold settings (two of them element thresholds) and under torture, with element truncation and the array-index boundary among the keys |
| Element measurement | `bench/elements.c` | Index masking's cost per element read in two contexts of one group, and each element form's bytes and fill time per element (see "Indexed elements") |
| Data blocks | `src/buffer/block.c` (internal) | The memory under a buffer: a counted block outside the heap whose bytes are charged to exactly one payer, which may outlive its context and be freed on any thread; the `buffer_bytes` option; the pressure external memory puts on the collector (see "Data blocks") |
| Buffers and their bytes | `src/object/buffer_object.c`, `src/buffer/element.h`, `src/buffer/convert.h` (internal), `make check-buffers` | The ArrayBuffer and SharedArrayBuffer brands, the first with its image, detachment and its key; the one layer that turns a position in a buffer into an address, masked, tearing where the edition allows it and race-free on a shared block; every element type's bits to a value and back (see "ArrayBuffer objects and their bytes") |
| Views of a buffer | `src/object/view_object.c` (internal) | The typed array and DataView brands, the one read that answers a view's bounds and length, and the internal methods of clause 10.4.5 (see "Views: typed arrays and DataView") |
| Collections | `src/collection/table.c` (internal) | The ordered table of Map and Set and its cursor, which keeps its place over removal, growth and `clear`; the `collection_entries` option (see "Collections") |
| Weak references | `src/collection/weak_table.c`, `weak_ref.c`, `registry.c` (internal) | The table of WeakMap and WeakSet, an ephemeron table with its chains in a second cell; the cell of a WeakRef and the kept objects; the table of FinalizationRegistry and the search for cleanup jobs (see "Weak references") |
| JSON | `src/json/reader.c`, `src/interp/kernel_json.c` (internal) | The reader of JSON text, which can stop between any two units and keeps its containers in the heap; the kernels of `JSON.rawJSON` and `JSON.stringify`; the `json_nesting` limit (see "JSON") |
| Internal methods | `src/object/methods.c`, `src/call/`, `src/object/invariants.c` (internal), `make check-calls` | The per-type method table, the three-way result and the routine ids, the call seam with its one-field native entry, minimal errors, and the invariant checker (see "Internal methods and the call seam") |
| Host types and foreign references | `src/object/host.c` (internal) | The host-object heap type over runtime-heap's host instances, the one fill of a descriptor's method table, and the foreign reference over another engine's codec (see "Host object types", "Foreign references") |
| Private elements | `src/object/private.c` (internal) | Private names, each object's private elements, the five clauses over them, and the HostEnsureCanAddPrivateElement seam (see "Private elements") |
| Watches | `src/object/watch.c` (internal) | Set and clear of a write or read watch, the agent's table of watches, the `watches` option and the watch hook's routes (see "Watches") |
| Code units | `src/unit/` (internal), `make check-catalog` | The bytecode: the instruction catalog, the unit and its tables, the verifier with its liveness, the text dump, the serialized form and the source identity (see "Code units") |
| Frames and the poll identity | `src/unit/frame.c` (internal) | The frame kinds (script, native, boundary), the script frame's header and the poll identity read back from a frame (see "Frames and the poll identity") |
| Unit and evaluation records | `src/unit/records.c` (internal) | What a context keeps about the units it runs, per realm and per evaluation (see "Unit records and evaluation records") |
| Watch measurement | `bench/watches.c` | The time of setting and clearing one watch with 64, 4,095 and 65,535 set (see "Watches") |
| Object-storage measurement | `bench/object_shapes.c`, `tools/measure-shape-placement.py` | The transition table's bytes and collection time per child against one weak cell per child, the bytes per property in each form, and the shape counts with the prototype in the shape against in the object |

The descriptor's callbacks are all NULL, which runtime-core reads as "the
engine has nothing to say": every slot is raw, frames have no source
location, and there are no scopes. The interpreter fills them in as its
frames acquire slots, scopes and locations.

Registration is idempotent where `grcore_engine_register` is not: a realm, a
module loader and a debugger can each make sure the engine is present
without agreeing which goes first. The ownership and running-state checks are
applied before the lookup as well as by runtime-core, so a second call
refuses what the first would have refused.


## The interpreter

The interpreter runs verified bytecode on runtime-core's guest-stack frames,
one frame per script call, in one loop for the whole run. Nothing in the
engine re-enters the loop: a C routine completes, throws, or answers a
delegate (a callee to call, or a routine to run), and the loop pushes the
callee's frame and, when it returns, delivers the value to the instruction at
its recorded dispatch step.

**A run.** `glecma_run_prepare_script` or `glecma_run_prepare_call` pushes the
bottom frame on the idle stack (the stack is the request), and the host calls
`grcore_run` with `glecma_agent_entry`. The value the bottom frame returns is
in the agent's run result slot; an uncaught exception unwinds the run with
`GRCORE_ERR_GUEST` and stays in the pending-exception slot. The library
defines no run, resume, abandon or pause result of its own: those are
runtime-core's.

**An uncaught exception** is not a `GLECMA_Result`. Nothing is appended to the enum for it: `grcore_run` and
`grcore_resume` answer runtime-core's `GRCORE_ERR_GUEST`, the thrown value is the agent's pending exception (the agent is
the engine's keyed per-context state, registered under the engine's key, and the pending exception is one of its six root
slots), and `glecma_run_uncaught` hands it to the host as a handle together with a failure record whose `result` is the
number of `GRCORE_ERR_GUEST` and whose `location` is the throw site: the line, column and source offset of the
instruction that threw. The site is the exception's own, taken where it was thrown: a callee's exception delivered to
its caller keeps it, and so does the rethrow at the end of a `finally`; a catch clause takes the exception for good,
so a later throw has a site of its own. Preparing another run while the exception is pending is refused with
`GLECMA_ERR_INVALID` and pushes nothing; the host drops it with `glecma_run_clear_uncaught` once it has read it.
`GLECMA_ERR_SYNTAX` and `GRCORE_ERR_GUEST` are both nine, so the two enums are never held in one variable (the headers say
so): the failure record's `result` is a `uint32_t`, the conversion from a runtime-core result is by name, and
`make check-result-mixing` compiles a clean converter and two planted wrappers (one per direction) in C and C++ with
GCC and with clang, each with its enum-conversion diagnostics as errors, and requires every planted wrapper to be
refused. M5 widens the gate to the public headers when the host API publishes them.
A property descriptor and an outcome hold handles, and preparing one keeps each handle in it that is valid and clears
what it holds. A local one is therefore never declared without an initializer: the bytes the stack held can be the
handle of a live value, which preparing would clear, on the calls and the targets where they happen to match. Its
address is passed on, so no compiler warning sees it; `make check-initialized` reads the declarations.

`throw` and `rethrow` are throw-point polls: the instruction charges no fuel (its catalog cost is 0), and the poll it
takes is how a pause or a terminate request reaches a loop that does nothing but throw.

**A frame** has the header of `unit/frame.h` (six value slots, then the
operation word, the argument word, the unit record's number and a counted
reference to the unit), then the unit's slots. The descriptor classifies the
header and each unit slot as the unit's slot table says, names the engine's
value codec (without it a moving collector never updates a frame slot), and
releases a frame's unit reference when the unwinder abandons the frame. The
poll identity of a frame is its record's number, the operation's offset and the
step of the header.

**Polls.** The entry poll, the back-edge poll and the throw point take a poll
with the frame's identity. A pause at one marks the operation's step with a
"polled" bit, so the resume continues past the poll instead of taking it
twice; a pause at a throw point also marks the step as a throw in progress.
Fuel is the instruction cost, accumulated per straight-line run in a counter
and flushed to the context before every poll, call, return and exit.

**Calls and delegates.** An instruction's dispatch step is the zero-based
index of the invocation it is making (`step_count` in the catalog, which the
verifier checks the frame's step against). A frame waiting for its callee sits
at step zero with the callee's frame, or a continuation record, above it:
the waiting is implicit, so the step the poll identity carries is always a
step the catalog names. A script callee returns by popping its frame and
delivering the value to the frame below, which finishes the instruction. A
native that cannot finish at once returns `GLECMA_PENDING` after making a call
request (`glecma_interp_request_call`); the loop takes the request, pushes a
boundary record above the caller and the callee's frame above that, and a
return, or an exception, is delivered to the record's registered continuation.
A step that is rebuilt (RC-43) names its value with a step-finish record
(`glecma_interp_finish_pending`), which the loop resumes and finishes once, so
no earlier step of the instruction runs again. A native's call and a nested
re-entry (`glecma_interp_reenter`) each hold a core activation; a nested run
cannot pause, so a pause there becomes a limit unwind, which the activations
above it see (`unwinding`) and return through. A native call costs one fixed
unit of fuel and takes a charge-and-poll, whose pause, if the context voted
one, is deferred to the next guest poll (RC-4).

**Memory.** A step's allocation that the budget refuses leaves the frame at the
start of the step, takes the allocation poll, and runs the instruction again on
a resume (RC-5). An allocation refused inside a host function's C frame, or in
a continuation (which has no step to start again from), ends the run with
core's out-of-memory unwind after the native returns; so does one that fails
with nothing refused. "What a refused step may have done" gives the rule in full. Memory exhaustion is never catchable. The bytes of a
data block are not memory exhaustion: a block the budget or the allocator refuses is one that cannot be created, which
the edition makes a RangeError (see "Data blocks").

**One loop.** `run_frames` is the only loop; a script call pushes a frame and
the loop switches to it, and only a native's re-entry
(`glecma_interp_reenter`) starts another, in a core activation of its own. The
run counts the loops running at once (`loop_depth_max`): one for a run, two
inside a re-entry. A helper that ran the callee in a loop nested in C would
return the same answers and burn C stack; the count and a planted defect are
what see it.

**Decoding.** The loop reads a verified stream with no bounds checks and no
refusable opcode lookup: the verifier has already refused everything those would
catch. Two int32 words are added, subtracted and compared in 64 bits and
stay int32 when the result fits (no case there can make a negative zero);
everything else goes through doubles.

**Observed frames.** The frame-trace observer (`tests/frame_trace.h`) is an OBSERVE
handler recording, at every poll, each script frame and the slots the verifier's
liveness table says are live (a dead slot may hold anything). Words are compared
raw, 64 bits at a time; a reference contributes its tag, not its address. A plain
run, a torture run with a relocating heap and mark torture, a moving stack, and
runs with the phase shuffle on under several seeds record the same words.

**Fuel gate.** A corpus that branches, throws and calls records its executed path
by hand, opcode by opcode, and the fuel the run charged must be the catalog's
cost of exactly that path, however the run is cut. A native call adds one fixed
unit through the charge-and-poll wrapper, which core counts.

**A finish that allocates** would have to re-push a step-finish record carrying the delivered value before taking the
allocation poll, or a retry would lose the value. No finish allocates (see "Compiling a function on its first call").

**What is not built.** `import()` and `import.meta`, which arrive with module loading. A run that reaches one ends with a
limit unwind whose engine reason is `GLECMA_REASON_UNSUPPORTED`; it is never public and never catchable, and
`check-stubs` holds the reason to those two.

**The anonymous-code placeholder** is `<anonymous>`: the descriptor's function-name callback answers it for every
frame, because a unit carries no name.

### The value-level paths

The instructions that read and write properties, global bindings and array elements, that call a function, and that step a
`for-of` or a spread each try a path that works on the values in the frame's slots: no handle, no scope, no outcome. It
decides from storage, then acts, and **declines before any effect** for anything it cannot prove: a watched shape, a type
with its own internal method, an accessor, a prototype with an indexed property where one would matter, a patched
`Array.prototype.values` or `%ArrayIteratorPrototype%.next`, an agent with several realms (the call, `for-of` and spread
paths) or an attached debugger seam (the same three). A declined instruction runs the general steps from its start. A path
holds no cell pointer across a point where the heap may collect. The agent's slow-paths-only switch turns all of them off,
and `testFastinterp` (`make check-fastinterp`) runs programs both ways and compares.

* A named or keyed read, and a read of a global binding, allocate nothing; so does a read of a primitive's property, which
  makes no wrapper object for it.
* A write stores to an existing data property, or adds one to an ordinary object or array where nothing on the chain has
  the key.
* A call of a script function pushes its frame from the caller's slots. It declines a function that reads `arguments`, a
  sloppy function that needs `this` made an object, and a push past a cap, whose `RangeError` the general path raises. A
  call of a built-in whose answer needs only the values (`charCodeAt`, `codePointAt`, the number functions of `Math`) is
  answered in place.

A path makes no handle and pushes no native frame, so the caps on handles, scopes and (for `for-of`, spread and a built-in
answered in place) guest frames refuse less often than they would on the general path. Those caps bound memory and
recursion; they are not observable limits of the language. Each step is charged as the instruction it is, and a built-in
answered in place its fixed cost of one unit, whatever its length: the lengths one step works through are bounded (65536
elements for a search or a spread, 4096 keys for `Object.keys`), which bounds the time between polls.

### What a refused step may have done

**The rule.** A step answers "refused, run me again" only when nothing it did would be repeated or seen. A step that has
gone past that point must finish, or end the run. A handle, a scope, an atom, a byte of the context's allocator and a cell
of the heap can each be refused, so each is made before the effect and never after it: the answer's own handle too, which
is written once the effect is made (`outcome_word`), and the storage an effect grows. A step with several effects makes
them all possible first (`glecma_env_create_lexical_bindings`), or keeps its progress in a record it goes on from.

**Where the run ends instead.** Three places have no step to run again: a native's own C frame, whether the native is a
host's or a built-in the call runs directly (one whose C code only enters its routine has done nothing, and the call runs
again); a continuation or the finish of an instruction with the value its callee
answered; and the start of a job. A refusal there ends the run as out of memory, with the budget as with the allocator. A
native that asked for a call and is then refused the callee's frame is such a place, since the native has run. A job that
was refused before it began goes back to the head of the queue, and the agent's next run starts it.

**A refusal is no answer.** A budget's refusal is `GLECMA_ERR_LIMIT` with the limit `memory`, and so are the engine's caps
with names of their own. A cap is a RangeError the program can catch and a refusal never is, so a kernel tells them apart
by the name (`glecma_kernel_cap`), and a predicate that has to make a handle to answer hands its refusal on. What reads a
word it already has makes no handle and cannot be refused.

**Host code.** The host's effect happens once, or its header says when it may be asked again: `src/object/host.h` for the
methods of a host type, `src/object/error_stack.h` for a stack formatter.

**How it is held.** `tests/unit/test_refusals.cpp` runs whole programs with the n-th allocation, and with the n-th handle
or scope, refused by the budget and by the allocator, and compares the answer, how often each host function ran and the
reason a run ended with those of a run that nothing refused. A budget sweep in which no run paused fails, because its fault
did not work. `make test` refuses each of a program's first 1200 to the budget, which is all of them for most programs, and
strides past those; `make test-refusals-dense`, in `make test-full`, takes the rest. The same file gives large operands to
ordinary budgets. `tools/refusal-verdicts.txt` has a verdict for every kernel, instruction, internal operation and hook by
name, and `make check-refusals` fails for one without; it fails too for a call that can be refused whose result is only
compared or thrown away, unless `tools/refusal-ignored.txt` gives the reason.

## Source text

Every parse starts from a `GLECMA_Source`: an immutable copy of the text the
host handed in, validated once, from which any offset's line and column can
be had cheaply. It is what the tokenizer reads and what every location in a
token, a tree node or a failure refers to.

**Input.** UTF-8 bytes or UTF-16 code units in host byte order, with an
allocator (NULL for the default) and limits (NULL for the defaults).
ECMA-262 source text is a sequence of code points, and the two encodings
reach it differently:

- UTF-8 must be well-formed by the Unicode Standard's Table 3-7: no overlong
  form, no encoded surrogate, nothing above U+10FFFF and no truncated
  sequence. Anything else is `GLECMA_ERR_CORRUPT`, and the failure's location
  is the first byte of the first ill-formed subsequence - the start of the
  maximal subpart section 3.9 defines - with its line and column. The
  decoder's segmentation is tested against Table 3-8's example, and against
  an oracle built from the encodings of every scalar value rather than from
  the table.
- UTF-16 is decoded as ECMA-262's UTF16DecodeString decodes it: a surrogate
  pair is one code point and an unpaired surrogate is a code point of its
  own, because a string literal may hold one. UTF-16 input therefore never
  fails to decode.

Nothing is stripped or replaced. A leading U+FEFF is ECMA-262 white space and
stays a code point of the source; a leading `#!` stays for the grammar to
read as a hashbang comment where the goal allows one. A NULL text with a
non-zero length, or a NULL output, is `GLECMA_ERR_INVALID`; an empty source
is valid.

**Locations.** A `GLECMA_Location` is an offset in the input's own units
(bytes or code units), a 1-based line and a 0-based column. Lines end at
ECMA-262's line terminators and at nothing else: LF, CR, CRLF (one
terminator), U+2028 and U+2029. The LF of a CRLF is on the CR's line, one
column on. Columns count UTF-16 code units in both encodings, because source
maps (v3) and browser developer tools count them that way: a UTF-8 host still
gets columns a debugger front end can use, and a code point above U+FFFF is
two columns wide. The end of the input is a location; an offset inside a
multi-unit code point is not, and is refused.

**Representation.** The source keeps the text in its input encoding, plus
one *checkpoint* per 1024 input units: the cursor state (offset, line,
column) at the first code-point boundary at or after each multiple of 1024.
A location query divides to find its checkpoint and walks forward at most one
interval and one code point, so a query costs O(1024) units of decoding
whatever the source's length. A source costs its copy (one byte per UTF-8
unit, two per UTF-16 unit), plus 24 bytes of checkpoint per 1024 units on a
64-bit host (about 2.3% of a UTF-8 copy, 1.2% of a UTF-16 one), plus one
fixed-size struct. The cursor that walks it never looks behind
itself: CR is the only terminator whose meaning depends on a neighbor, and it
is resolved by looking one unit ahead for LF, which is one unit in both
encodings. The same cursor builds the checkpoints at creation and answers
queries afterwards, and a differential test walks every source in its corpus
code point by code point and compares each position with the query and with
a reference model written from the line-terminator rules.

Alternatives rejected:

- **An array of decoded code points.** The tokenizer would index it directly,
  but it costs four bytes per code point - four times a UTF-8 input, twice a
  UTF-16 one - for a convenience a cursor gives for free, and it is a second
  copy of the text to keep consistent with the first.
- **A table of every line start.** Exact lookup by binary search, but its
  size is the number of lines, which a hostile input chooses: a source of
  newlines costs eight bytes per input byte. Checkpoints cost a fixed
  fraction of the input whatever its shape, and the bounded walk is cheap.
- **Stripping a leading byte order mark,** as a file reader might. ECMA-262
  defines U+FEFF as white space in source text, so it is the grammar's to
  skip, and removing it would shift every offset the host computes against
  its own buffer.
- **Replacing ill-formed UTF-8 with U+FFFD.** It would make a corrupt input
  parse as a different program than the bytes say, and an overlong encoding
  is the classic way to slip a character past a check that ran on the bytes.

**Ownership and threads.** The text is copied, and it is the copy that is
validated and scanned, never the caller's buffer: a thread still writing that
buffer during the call cannot get bytes past validation other than the ones
stored. The caller's buffer may be freed once the call returns, and the allocator is copied into the source
(its context must outlive it). Every allocation goes through that allocator;
the output is written only on success, and every failure, including an
allocation failing partway, frees everything already allocated. A source is
immutable once created and has no process-wide state behind it, so any
number of threads may query one at once and sources on separate threads are
independent.

## Limits

`GLECMA_Limits`, initialized with `GLECMA_LIMITS_INIT` or filled by
`glecma_limits_default`; NULL limits mean the defaults. The struct is
size-first: its first member is the size the caller was compiled against, the
library reads only the members within it and takes the default for any later
one, and fields are only added at the end, so a caller built before a field
existed keeps working (a test is built against a shorter struct to show it).
The names a failure reports (`source_units`, ...) are kept in an append-only
registry, `tools/limit-names.txt`, and `make check-limit-names` fails when one
is removed or renamed. A field of zero is a cap of zero, not a request for the default.
Each cap is checked before the allocation it bounds, and exceeding one is
`GLECMA_ERR_LIMIT` with the field's name in the failure record - never a
truncated result and never `GLECMA_ERR_OOM`. A field is added in the change
that enforces it, with its default and a test that drives it one past the
cap.

| Field | Caps | Default | Why |
| --- | --- | --- | --- |
| `source_units` | Input units of one source | 64 Mi (67,108,864) | Real bundles reach tens of megabytes, and a source costs about 1.03 times its input, so the default admits them while bounding what a hostile host-supplied string can make the library allocate: a copy of at most 64 MiB of UTF-8 or 128 MiB of UTF-16, plus its checkpoints. A host raises it deliberately |
| `tokens` | Tokens one tokenizer run produces (the end of input is not one) | 48 Mi (50,331,648) | See "Measured defaults" below |
| `literal_length` | Code points in one identifier, string literal, template part or regular expression literal, in the source text, delimiters included | 16 Mi (16,777,216) | See "Measured defaults" below |
| `nesting` | Levels of syntactic nesting: a statement, an assignment expression, a prefix operator, a pattern or an `**` operand inside another | 256 | See "Recursive descent and the stack" |
| `nodes` | Nodes one parse builds (the checking builder counts the nodes it skips as the tree builder counts the ones it builds, so both refuse the same input) | 16 Mi (16,777,216) | See "Measured defaults" below |
| `native_stack_bytes` | Native stack, in bytes, that the caller grants one parse beyond the point of the call | 1 MiB (1,048,576) | See "Recursive descent and the stack" |

A code unit has five caps of its own, checked when the unit is sealed, by
whoever made it:

| Field | Caps | Default | Why |
| --- | --- | --- | --- |
| `instruction_bytes` | Bytes of instructions of one unit, and the words of its liveness table | 16 Mi | Far above the code of any one function; bounds the verifier's working memory, which is linear in it |
| `constants` | Constants of one unit; also its names, template sites, scopes and feedback slots, each | 1 Mi | A generated table of literals is the large case |
| `slots` | Slots of one frame | 65,536 | The reach of a two-byte operand |
| `handlers` | Handler table entries of one unit | 65,536 | One per `try` and iteration, with room |
| `function_depth` | Units nested one inside another, the outermost counting one | 256 | The `nesting` cap's default, which bounds what a compiler can make |

These five are chosen as bounds on hostile input, not measured from a
corpus: there is no compiler yet to measure. One more bounds what a program does with a text at run time:
`json_nesting`, the arrays and objects one inside another that `JSON.parse` reads, 2^20 ("JSON").

**Measured defaults.** Both are measured on one machine class (a 12-thread
x86-64 laptop, GCC 16.2 `-O2`) over thirteen widely deployed JavaScript files
(jQuery minified and not, Underscore, PrismJS, MathJax's configuration
bundles, and small application scripts) and over two synthetic extremes.

- *Tokens.* The unminified files take 0.07 to 0.16 tokens per input byte and
  the dense ones (minified code, and a data file) 0.34 to 0.47 (the densest,
  jQuery's minified build, is 0.470). A source of the default `source_units` cap (64 Mi) therefore holds
  at most about 31.5 million tokens of real code, and the default of 48 Mi
  admits it with a margin of 1.6 times. The synthetic extreme is source of
  one-unit tokens (`a+a+a+...`, 1.0 token per unit), which no author writes
  and which the default refuses at 48 Mi tokens, three quarters of the source
  cap. The pinned corpus's densest file is 0.536 tokens per byte (core-js's
  minified bundle), so a 64 MiB source of it holds 36 million tokens and the
  default admits it with a margin of 1.33. The cap exists for a host that raises `source_units` far above the
  default, or one that wants fewer tokens than bytes. A source that reaches
  the cap costs the tokenizer about 0.65 seconds per 32 Mi tokens.
- *Literal length.* The longest string, template or regular expression
  literal among the files is 1,348 code points, far below any cap worth
  having; the sample holds no file that inlines binary data, which is where
  a single literal reaches megabytes. The default is therefore chosen from
  cost, not from a measured maximum: 16 Mi code points is a literal of tens
  of megabytes of data, larger than any the sample suggests a real source
  holds, and still cheap to bound. At the cap a
  literal costs 22 ms to scan and, when its value is asked for, 22 ms and
  32 MiB (two bytes per code point) to decode, so the cap bounds what one
  hostile literal can make the library spend. These figures come from a
  small, local sample; the pinned real-world corpus (see "The real-world
  corpus") was measured the same way afterwards and changes none of them: its
  longest literal is 22,288 code points, and no file inlines binary data.
- *Nodes.* Real source builds 0.08 nodes per byte (commented, formatted code)
  to 0.32 (minified code, the densest measured), and one node, with its share
  of the tree's names, texts and events, takes 85 to 110 bytes. The default
  of 16 Mi nodes is therefore about 1.7 GB of tree at its largest, and admits
  a 50 MB minified file or a 200 MB formatted one. A source of the default
  `source_units` cap is not guaranteed to fit: a minified 64 MiB file builds
  about 21 million nodes (on the pinned corpus's densest file, 0.401 nodes per
  byte, about 27 million). That is a deliberate bound on memory, stated rather
  than hidden, and a host that parses larger source raises the cap. The
  measurement is of the library's own tree on four real files and on the
  seeds, and then on the pinned real-world corpus.

## The failure record

`GLECMA_Failure` is written on every return of a call that takes one, when
the caller passes it, success included. It is size-first like the limits
(`GLECMA_FAILURE_INIT`), and the library writes only the members within the
size it is given. It holds the result, a static
English message or NULL, a location, for `GLECMA_ERR_LIMIT` the static name
of the field, for `GLECMA_ERR_SYNTAX` the rule code that was broken, and for
`GLECMA_ERR_UNSUPPORTED` from a feature set the name of the first feature the
build lacks. The location is meaningful for `GLECMA_ERR_CORRUPT` (the first
ill-formed byte) and `GLECMA_ERR_SYNTAX` (a point inside the offending
construct); otherwise it is zero. Every string pointer in it is static, so
the record needs no freeing; the one piece of the caller's text it carries,
a feature name, is copied into a fixed array, so it does not depend on the
caller's set outliving the call. For a refused attach of the engine to a
context, `reason` is the static name of the reason, from the fixed list in
"The agent". The members after `limit` (`rule`, a padding word, `feature`,
`reason`) were appended in the order given, so a caller built against the
shorter record is not written past.

The rule codes, `GLECMA_Rule`, are an append-only enumeration with explicit
values: a host stores and compares the numbers, so a code is never
renumbered, reused or removed, and a test pins each code's value. Each code
has a stable name and the clause of ECMA-262 it comes from
(`glecma_rule_name`, `glecma_rule_clause`). The clause numbers are the 17th
edition's (the concordance, `documentation/clause-concordance.tsv`, maps the
16th's, and `make check-clauses` fails a number the 17th lacks). The lexical rules are the first twenty-four; the parser's and the
early errors' rules are appended after them.

## The Unicode version

**One version for the whole engine.** Identifiers (ID_Start and ID_Continue)
and white space (the Space_Separators) in the tokenizer, and later case
mapping, normalization, collation and the property escapes of regular
expressions, all read tables of the same Unicode Character Database version,
which is 17.0.0. It moves only when the edition does, together with the
`unicode` library, the regular expression library and the collation data, as
one change. It is never moved alone, because a version that differs between
two parts of the engine makes a name valid to one and invalid to the other.

`GLECMA_UNICODE_VERSION` is the pin, and `glecma_unicode_version()` is the
version in use: the one `unicode` reports (`guni_ucd_version()`). A test
requires the two to be equal and equal to what `unicode` answers, so a build
against a `unicode` of another version fails its tests rather than lexing
differently. `make check-data-versions` asks the built `unicode` and `regex`
libraries and requires the three versions (theirs and the pin) to be one
string; the suite's pin check, which compares the pin files of every library
that generates tables, is its other half.

Identifier characters are classified by `unicode`'s `ID_Start` and
`ID_Continue` properties, which are what ECMA-262's `UnicodeIDStart` and
`UnicodeIDContinue` name, with `$`, `_`, ZWNJ and ZWJ added as the grammar
says. A test classifies every code point, raw and through a `\u{...}` escape,
against `unicode`'s own answer.

**From a stream.** CONVENTIONS section 5 has a library that reads input read
it through its own stream, so `GLECMA_Stream` hands out bytes from memory (a
borrowed block), from a file or from a host's reader, and
`glecma_source_create_stream` reads one to its end and makes a source. The
result equals the source the buffer constructor makes from the same bytes: the
stream is read into one buffer and that buffer is handed to the buffer
constructor, so the two cannot disagree on counts, locations or failures, and
a differential test and the fuzzers' option bit check it. The size cap is
checked as bytes arrive: the buffer never grows past one byte beyond the cap
(that byte is what tells a stream longer than the cap from one exactly as
long), so a stream of unbounded length costs at most the cap before it is
refused. A stream that reports an error is `GLECMA_ERR_IO` and stays failed;
a UTF-16 stream of an odd number of bytes is `GLECMA_ERR_CORRUPT`, located at
the end of the whole units. The price of one constructor is a second copy of
the text while the source is built (the buffer, then the source's own copy);
reading straight into the source's storage would save it and is rejected
until a measurement says the copy matters, because it would put a second
validation path in the constructor that every other source depends on. The
stream has no `read_line`: the tokenizer reads units, so nothing would call
it. Parsing that starts before the stream ends is not built; the contract is
the whole text first.

## The parse options and the feature set

Every entry that tokenizes takes `GLECMA_ParseOptions`: a size-first struct
holding the limits and a feature set, filled by `glecma_parse_options_default`
or `GLECMA_PARSE_OPTIONS_INIT`. A member beyond the caller's declared size
takes its default, so a caller built before a member was added keeps working,
and a test is built against a header-only struct. The goal and its context
are the next two members: a goal (`GLECMA_PARSE_SCRIPT`, `GLECMA_PARSE_MODULE`
and the eval goals, "The eval goals" below) and the context flags
(`GLECMA_CONTEXT_STRICT`, which can add strictness and never remove it). The
last member is the eval context, a pointer to a caller-supplied struct that
only the direct eval goal takes. A goal that is not one is `GLECMA_ERR_INVALID`. Every parse entry
takes the options, and the options are the only way to ask for anything: no
member selects the internal built-in entry.

A **feature set** (`GLECMA_FeatureSet`) names features that are finished at
TC39 and not in the pinned edition, so that one can be built and measured
before an edition turns it on. It is a plain value (sixteen names of up to 47
characters each, size-first, no allocation). The pinned edition is what an
empty set accepts. **This build defines no feature, so every non-empty set
is refused**, before the entry reads a token, with `GLECMA_ERR_UNSUPPORTED`
and the first feature named in the failure record. The alternative, ignoring
a feature the build lacks, would hand a caller who asked for a feature the
plain edition's parse with no sign that it was not what they asked for.
Adding a name to a set does not check it against the build: the refusal is
the entry's, so one set can be carried unchanged to an engine that has the
feature. The names this build defines are the rows of one registry,
`src/core/features.def`, an X-macro list that is empty: the refusal looks a
name up in it, so the first feature to be built is a row there and nothing
else in the refusal changes.

## The tokenizer

ECMA-262 has no single token stream. The lexical grammar is a set of
*input element goals*, and the syntactic grammar chooses one at each point:
where a `/` is division and where it begins a regular expression, where a
`}` is a punctuator and where it continues a template. Only a parser knows,
so the tokenizer is **pulled**: `glecma_lexer_next` reads one token under the
goal its caller names (division, regular expression, template tail, or the
combination), and a caller that must look ahead copies the lexer, which is a
plain value, and restores the copy. A test driver guesses goals from the
previous token (it is exact only where the guess is right and is never used
by a parser); the parser will name them.

**What a token is.** A kind (each punctuator has its own), a keyword (when a
name spells a reserved, strict-mode or contextual word), flags, and a start
and end location; it points into the source by offset and holds no text and
no allocation. What a token *means* is produced on demand by
`glecma_token_value`: a name with its escapes decoded, a string literal's
value (a lone surrogate stays one), a template part's cooked or raw value.
Numeric and BigInt literals are not evaluated here: the compiler computes
their values, with the maths library, where the arithmetic belongs.

**Locations.** The scanners work in offsets and bring a token's line and
column up to date once, at its end, by walking the units it covers. An error
inside a token locates its offset from the token's start. A test compares
every token's start and end with the source's own location query over a
corpus in both encodings, so the two ways of counting cannot drift apart.

**What is validated** (each with a rule code and a location inside the
construct): every punctuator, name (with `\u` escapes, each of which must be
an identifier character), numeric literal (decimal, hexadecimal, octal and
binary, BigInt, numeric separators, Annex B's legacy octal and leading-zero
decimal forms, and what may follow), string literal and each of its escapes,
template part and regular expression literal's shape and flags. Comments are
skipped: single-line, multi-line (a line terminator inside one counts for
automatic semicolon insertion), the hashbang at the very start, and, in the
Script goal only, Annex B's HTML-like comments (`<!--` anywhere, `-->` at the
start of a line or after only comments). In the Module goal they are not
comments, so `a <!-- b` is `a < ! -- b`.

**Strictness.** Legacy octal literals and escapes, `\8`, `\9` and
leading-zero decimals are errors in strict code. The tokenizer is told the
strictness it starts in and can be told again (a directive prologue makes a
function strict after its first tokens were read), and the tokens it already
returned carry flags (`LEGACY_OCTAL`, `NON_OCTAL_DECIMAL`) so that the parser
can refuse a literal or an escape that came before the directive.

**Templates.** A template's cooked value is undefined when it holds an
invalid escape, and that is not an error in a tagged template. The tokenizer
cannot know whether a template is tagged, so it does not refuse: the token
says its cooked value is undefined, records the rule of the first invalid
escape and where it is, and keeps the raw value intact. The parser reports it
for an untagged template. Cooked and raw values read CR and CRLF as LF; a
line separator and a paragraph separator are kept.

**Identifiers and reserved words.** A name token records the word it spells
after its escapes are decoded, and a flag when it was written with an escape.
Where the grammar needs an Identifier, the parser asks
`glecma_token_identifier_check`, which refuses a reserved word, a word
reserved in the context (strict code, a generator, a module or async
function) and a reserved word spelled with an escape, with a rule code for
each. An escaped word is a name and never the keyword, so it cannot be used
where a keyword is required. A name after a dot is never asked about.

**Limits.** The token cap is checked before a token is scanned; the
literal-length cap is checked as a literal is scanned, so a hostile literal
costs no more than the cap. Neither allocates: the tokenizer allocates
nothing, and a test counts the allocator's requests while a source is read to
its end.

### The internal built-in mode

The engine's own built-ins will be written in a dialect of strict ECMAScript
with one more token: an intrinsic is spelled `%Name`. The tokenizer has a mode
bit for it. With the bit set, `%IdentifierName` is one token (an intrinsic's
name, without escapes) where the parser expects a primary expression, which
is where a `/` would begin a regular expression, and nowhere else. The bit is
set only by an internal entry, which no public header declares, and no member
of the parse options selects it, so user source can never spell an intrinsic:
in every public goal `%` is the remainder operator, and `%Name(x)` is the
tokens `%`, `Name`, `(`, `x`, `)` it always was. A test checks both, and that
the public entry refuses the bit if it is passed.

## The parser

`glecma_parse` reads a source for a goal and returns a `GLECMA_Tree`. It is a
hand-written recursive-descent parser over the tokenizer, in `src/parse/`.
This section records its decisions and, for each, what was rejected.

**Tokens are pulled, and the grammar names the goal.** The tokenizer has no
single token stream (a `/` is division or the start of a regular expression, a
`}` is a punctuator or continues a template), so the parser asks for each token
under the default goal and *rescans* the current token where the grammar
needs another: a `/` or `/=` where an expression begins becomes a regular
expression, a `}` closing a template substitution becomes the template's
middle or tail, and a `%` in the internal built-in entry becomes an intrinsic
name. A rescan resets the tokenizer to the token's start, so the token cap
counts it once. Lookahead copies the tokenizer, which is a plain value; one or
two tokens are read ahead for `async`, `let`, `get` and `set`, `static`, and
a label. *Rejected:* choosing the goal from the previous token (as some
parsers do): it is wrong after `)` and `}`, the two places a program needs it
right.

**Errors leave by `longjmp`.** The first error is recorded in the parser and
control returns to the entry. Nothing the parser owns is released on the way:
everything it holds hangs off one struct, freed once at the entry, and the
tree is destroyed there on failure, so a failure at any point frees
everything, and a test fails each allocation of a parse in turn to show it.
*Rejected:* a result code from every function, which doubles the code of a
grammar this size and leaves a failure path through every statement to test.

**The tree** is a flat arena. A node is a 32-byte header (kind, flags, an
operator, the source range, counts), then its child pointers, then up to two
texts. A kind's children are *positional*: an optional child is an empty slot,
a `NULL`, so a walker reads `child(n, 1)` the same way whether or not the
slot is filled, and the kind list in `tree.h` gives each kind's slots. Names are
interned, so equal names are one copy, and every name or string is the
tree's own UTF-16 copy: the tree keeps no pointer into the caller's buffer.
Destroying a tree is a walk of its chunks, never a recursion, and so is the
dump. *Rejected:* one C struct per node kind (about seventy types, each with
its own walker code, and a new kind changes the ABI); a node per child with a
sibling link (a pointer per child and an indirection per step, for a shape the
positional slots already give); building the tree as JSON or ESTree-shaped
text (a second parse for every consumer).

**Ranges.** A node's range is in the source's own units. A function's and a
class's range is exactly its `Function.prototype.toString` text: a method's
starts at its first modifier or name and not at `static`, a computed key's
bracket is inside it, an arrow function's starts at its parameters or its
`async`. The range of a parenthesized expression is the inner expression's:
parentheses are not nodes, because evaluation, assignment targets and
`delete` see through them, and a node for them would have to be looked past
by every consumer. A test re-parses each function of a program from nothing
but its range.

**Values.** A numeric literal's value is not computed here: the compiler
computes it with exact arithmetic, and the node's range and two flags (legacy
octal, leading-zero decimal) say what to compute. A string's value and a
template part's cooked and raw values are UTF-16 code units (a lone surrogate
stays one), and a template part whose escape is invalid has the cooked-undefined
flag. *Rejected:* computing the double here (it would duplicate the compiler's
rounding, which must be correct for every literal).

**The builder interface.** The parser makes nodes only through
`GLECMA_TreeBuilder` and never reads one. What it needs to know about an
expression it has parsed (whether it can be assigned to, whether it was a
bare literal, its range) it keeps in a small record of its own. That is what
lets a second builder skip function bodies without changing a decision:
nothing the parser decides depends on a node that was not built. Two builders
implement the interface over one tree object. The *tree builder* builds every
node. The *checking builder* builds none inside a function body and makes the
reserved `GLECMA_NODE_UNMATERIALIZED_BODY` in place of the body; it is that
kind's only producer, so no tree a public parse returns holds one. In this
version it is reached by an internal entry (`glecma_parse_internal`); a public
parse that skips bodies is not part of the public interface. Both builders count every node the
parser asks for, whether it is built or not, so the node cap refuses the
same input under either, and both record every event, bodies included. A test
runs both over programs that parse and programs that do not and requires the
same result, the same rule, the same place and the same events, and the
fuzzer asserts it for every input it generates. *Rejected:* one builder and a
pass that prunes bodies afterwards (the whole point is not to build them);
letting the parser read a built node to decide (it would make the two
builders differ the first time a check read a body).

**Cover grammars are resolved from builder events, not by rewriting nodes.**
Two places in the grammar cannot tell what a construct is until later. A
parenthesized list may be an expression or arrow parameters, and `async (` ...
`)` a call or async arrow parameters: the group is parsed as an expression and
if `=>` follows, the builder is rewound to a mark taken at the group's start,
and the group is parsed again as parameters. An array or object literal
followed by `=` is an assignment pattern, and a `for-in` or `for-of` head may
be one: the same, with the literal parsed again as a pattern. A rewind
discards every node and event since the mark and the parser restores its own
state to the snapshot, so nothing of the first reading survives, and the node
count is restored too (a test shows the cap that admits a program equals the
nodes of its tree). A CoverInitializedName (`{a = 1}`) is the one thing a
literal may hold that an expression may not; it is recorded as pending and is an
error unless the literal turns out to be a pattern. A group that is found to
be arrow parameters has its offset remembered, so the second reading of an
enclosing group takes that decision without making it again: a chain of arrow
functions nested in each other's parameters costs quadratic work in the
nesting depth, bounded by the nesting cap, and not exponential. *Rejected:*
converting the expression's nodes into pattern nodes in place (the usual
technique): it reads built nodes to decide, which a body that was not built
cannot answer, and it is the refactoring the checking builder was reserved
to avoid; a speculative parse that is thrown away on a failure and retried
(it costs the same and loses the first error's place).

**Declaration and reference events.** Beside nodes, the builder receives
scopes entered and left (script, function, arrow, block, catch, `for`, class,
static block, field initializer, `with`), names declared (`var`, `let`,
`const`, function, class, parameter, catch parameter, a function expression's
own name, a class's inner name), names referenced with how (read, written,
`typeof`, `delete`) and uses that change how a function must be compiled
(`this`, `super` property and call, `new.target`, a call whose callee is the
plain name `eval`). A scope summary is computed from them, never by walking a
function's subtree, so a body that was checked and not built still has one. A
reference is first reported as a read when the name is parsed and its flags are
amended when what follows shows it is an assignment target (`a = 1` is a write
and not a read; `a += 1` and `a++` are both), the operand of `typeof` or of
`delete`. The events are kept in the tree and read through an internal
accessor; a public accessor is the compiler's story.

**The goals built.** The Script goal, sloppy or strict (by the context flag, or
by a directive), the Module goal with its `import` and `export` declarations
(see "The Module goal"), direct and indirect eval, the dynamic function and one
function read again (below). `import(...)` is built, and so is the refusal of
`import.meta` in a Script. Early errors are under "Early errors", below. What the grammar itself decides is built: every statement
and expression form of the edition; classes with fields, accessors, private
names, static blocks and `#x in o`; destructuring; arrow and async arrow
functions; generators and `async`/`await` as the grammar parameters `[Yield]`
and `[Await]` give them, including the contextual words as names where they
are names; optional chaining; template literals tagged and untagged (an
invalid escape is refused only when nothing tags the template); automatic
semicolon insertion with every restricted production; the directive prologue,
with the strictness it turns on applied to the token already read (a legacy
octal literal or escape before the directive is refused when it takes
effect), and strictness turned off again before the token after a strict
function's closing brace is read.

**Annex B syntax built here** is what the grammar itself needs: a function
declaration as the body of an `if` or of a label in sloppy code (the `if` form
is placed in a block of its own, as the Annex says it is to be treated), a
`for-in` head with an initializer in sloppy code, HTML-like comments (the
tokenizer's) and the legacy numeric forms. B.3.9, the call expression as an
assignment target (`f() = 1`, `f()++`, `for (f() of a)`), is accepted in
sloppy code for `=`, the compound operators, `++` and `--` and the `for`
heads, and refused in strict code, for the logical assignments and as a
destructuring target, because the clause is normative-optional for a host that
supports it and this library is built to sit under browsers; the assignment
throws a `ReferenceError` when it runs, which the compiler emits. The
early-error side of Annex B is "Early errors", below.

**The dump** (`glecma_tree_dump`) prints one node per line, indented, with its
kind, operator, flags, texts and range, and walks an unknown kind by number. It
is *not a printer*: its output does not reparse to the same tree, and nothing
reparses it. The decision is recorded here, closed by this story: a printer
that reproduces a tree needs every decision a parse made back again (where
parentheses are needed, where a `/` is division, where a semicolon must be
written, what a numeric literal's spelling was, comments), which is a second
implementation of the grammar to keep in step with the first, and its only
use here would be a differential the library already has more cheaply (the
two builders, the re-parse of each function). *Rejected:* a printer, for
that reason. A host that wants one walks the tree and prints source text
from the ranges.

**The tree's lifetime.** A tree holds one counted reference to its source and
releases it when it is destroyed, so a caller may release their own at once
and the source outlives the tree for as long as anyone else holds it. A
compiler that wants a function after its tree is gone reparses it from the
source; a test destroys a tree and parses each function again from its text
alone. The tree API promises nothing about use at run time.

### Early errors

Every early error of the edition is reported by the first parse, in every
strictness, and none reads a node. The checks live in the parser's own
records (`src/parse/early.c` and the context flags of `parser.h`), so a body
the checking builder did not build is checked exactly as a built one is; the
two builders must give the same result for the same input at the same place,
and `make check-differential` runs both over every test262 pair in scope, a
module pair under the Module goal, and fails on any difference in result, rule
or place. It was seen to fail on two plants that make a check
depend on whether the nodes it concerns were built, which is the only way a
check can differ between the two. The real-world corpus is run through it
when that corpus is pinned.

**Context flags** are the grammar's parameters and the static semantics that
`Contains` expresses, carried in the parser's flags: whether `return`,
`super.x`, `super()` and `new.target` are allowed, whether `arguments` is a
name, and whether the parser is reading parameters (where a `yield` or
`await` expression is an error). A function takes its own context, an arrow
function takes what the code around it allowed (`super`, `new.target` and
`arguments` pass through it), a method may use `super.x`, a derived
constructor `super()`, and a class field initializer or static block `super.x`
and `new.target` but not `super()` or `arguments`.

**Jump targets and labels** are a stack of labels and two counters (loops and
breakables) that a function, an arrow function or a static block sets aside
and restores. A label that labels an iteration statement is marked when that
statement begins, through any run of labels before it, which is what lets
`continue` name it. A labelled function declaration is an error as the body
of an `if`, a loop or `with`.

**Declarations** are records. Every name a scope declares is appended to one
stack, tagged with its kind (`var`, a `for-of` var, lexical, a plain
function, another function, a parameter, a simple or destructured catch
parameter). A scope's records are checked once, when it ends, by the rules of
its kind: a block or case block cannot hold a name twice or as both lexical
and var, except that sloppy code may declare one plain function twice (Annex
B.3.2.4); a function body, script or static block treats its top-level
functions as var-like, and a parameter may not also be lexical there; a
`for` head's lexical names may not be var-declared in its body; a catch
clause shares its scope with its block, a simple catch parameter may be
redeclared by a var but not by one a `for-of` head makes, and a destructured
one not at all (Annex B.3.4). A var declaration stays in the stack when its
scope ends, so that the scope around sees it too, until a function
boundary; a scope with no lexical name, function or parameter of its own has
nothing to check and passes them on untouched. The cost of a var is then
one record and one check at each enclosing scope that has a lexical name, which
the nesting cap bounds (measured: 100,000 vars in the innermost of 250 nested
blocks that each declare a name take 0.16 s, against 0.04 s when no block declares one and 0.05 s for the same
vars in one block). Checking at the end, and not at each declaration, is what lets a
directive late in a function body decide whether its parameters may repeat,
and costs the same linear time: a scope's names are hashed once when it ends.
*Rejected:* a hash per scope kept up as names are declared, which must also
be undone when a cover grammar rewinds; a record stack is cut back to a mark
and needs nothing else.

The checks that hold under the Module goal (strict code, `await` reserved, a
top level that declares its functions as lexical names, no HTML-like comments)
are the Module goal's settings of these same checks, so one body of code is
tested under both goals; the goal's own syntax and errors are "The Module
goal", below.

**Private names** are the same shape: a class's declarations and the
references made inside it are two stacks, and when the class ends its
declarations are checked for repeats (a getter and a setter of one
staticness may share a name) and its references are matched to them; what no
declaration answers moves out to the class around, and what is left at the
end of the parse, or was made in a class heritage, is an error.

**Cover grammars** keep their rewind: an object literal's second
`__proto__: value` is recorded as a pending error exactly as `{a = 1}` is,
and is an error unless the literal turns out to be a pattern. A rewind cuts
the labels, records and private names back to the mark with everything else.

**Regular expression literals** are validated by `regex`'s ECMAScript front
end (see "Regular expression literals").

### The Module goal

`GLECMA_PARSE_MODULE` reads a Module (clause 16.2): the Script grammar's
statements plus import and export declarations, in strict code, with `await`
an operator at the top level and a reserved word everywhere else, `import.meta`
valid and no HTML-like comments. The tree's root is a `GLECMA_NODE_MODULE`,
the node kinds 74 to 85 are the declarations (an import's source, attributes and
specifiers; an export's declaration, default, named list or `export *`), and the
tree records the goal. The decisions, each with what was rejected:

**A Module is the Script's parser with different settings, and its own item
loop.** The settings are parser flags (`PF_MODULE`, `PF_AWAIT_RESERVED` and, at
the top level only, `PF_AWAIT`), so every check that holds in strict code, in
a function, a class or a static block is the same code under both goals, and
top-level `await` is the existing `await` operator parse with the flag on.
Only the top level differs: `src/parse/module.c` reads module items, a loop
that takes an import or export declaration where it sees one and otherwise a
statement list item. An `import` or `export` anywhere else is an unexpected
token because the statement parser never admits one. *Rejected:* a second
statement parser for modules, which would have to be kept equal to the first.
A Module has no directive prologue (clause 16.2.1: the items are statements),
so a `"use strict"` string is an ordinary statement in the tree; it is strict
already.

**The module's names are scope records, checked once.** An import binds its
local name as a lexical declaration (declaration kind `GLECMA_BDECL_IMPORT`,
which the scope tracker treats as `let`), so "no lexical name twice, none also
var-declared" (clause 16.2.1.1) is the module scope's check at its end, the one
a block or a script has, with the top level's functions lexical as a module
makes them. The scope kind is `GLECMA_BSCOPE_MODULE` and its redeclaration is
its own rule code (`module-redeclaration`). **The exported names** are a hashed
set of interned names (equal names are equal pointers), so a thousand exports
cost a thousand insertions: `export var a, [b]`, `export function f`, `export
class C` export what the declaration added to the module scope's records (a
nested function's own names are gone when its scope ended, so they cannot be
mistaken for the module's), `export { a as b }` and `export * as ns` export
their written names, and `export default` exports `default`. A name already in
the set is the `module-duplicate-export` error at the second. **The local names
an `export { a }` refers to** are recorded as they are read and matched
against the module scope's declarations when the whole module has been read,
because the declaration may come after the export (`export { a }; var a;`); a
`from` clause, which is read after the list, discards them, since those names
are another module's. A string cannot name a local binding and a reserved word
cannot either, which depends on the same `from`, so each name carries the rule
it would break and the rule is applied once `from` is known. *Rejected:* a
tree walk at the end of the module, which no check may do (the checking
builder builds no body, and a differential holds the two builders to one
answer); a scan of the declarations for each export (quadratic in the number of
exports).

**Import attributes** (`with { type: "json" }`, clause 16.2.2) are a list node
of key and value pairs; two with one key are an error at the second
(`import-attribute-duplicate`), the key written as a name and as a string
being one key. The syntax is `with`, as the pinned edition has it, and not the
earlier `assert`.

**`export default`** takes a function, an `async` function or a class
declaration, with the name optional (such a function or class binds no name,
and the tree's declaration has an empty id), or an assignment expression
followed by a semicolon. The lookahead the grammar states (`function`, `async
function` on one line, `class`) decides which, so `export default async () =>
1` and `export default async` followed by a new line and a function are an
expression and an expression and a declaration.

**Module string names must be well formed** (clause 16.2.1.1, the value of a
string used as an import or export name holds no lone surrogate); a module
specifier and an attribute's key and value are not export names and are not
checked. The test262 gate covers all 869 module pairs the ledger held, and
`tests/unit/test_module.cpp` states each rule with the control that is
accepted.

### The eval goals

`eval` has two goals, and both read the Script grammar (clause 19.2.1.1).
**Indirect eval** (`GLECMA_PARSE_INDIRECT_EVAL`) is a Script in the global
context: it takes no context and no inherited strictness, and a caller that
gives either is `GLECMA_ERR_INVALID`, because it has no caller to inherit from.
**Direct eval** (`GLECMA_PARSE_DIRECT_EVAL`) is a Script read in the context of
the code that called `eval`, which the caller supplies as a struct on the parse
options, `GLECMA_EvalContext`: size-first like the options, so a caller built
before a member was added keeps working. It carries what PerformEval derives
from the running execution context: whether the caller is strict, in a function
(`new.target`), in a method (`super.x`), in a derived constructor (`super()`)
or in a class field initializer (`arguments` is not a name), and the private
names in scope. The flags are the same constants as the options' own context
flags (`GLECMA_CONTEXT_*`), which also serve the function re-parse goal; a
flag that implies another (a derived constructor is a method, a method is in a
function) without it is `GLECMA_ERR_INVALID`, so a caller's mistake is a
refusal and not a guess.

The parser reads the flags into the same context flags it keeps for code in a
function, so the eval code is checked by the one set of checks: `super.x` is
refused unless the flag allowed it, whatever function the eval code itself
declares, and an arrow function in the eval code inherits what the caller had
(clause 15.3) while a function does not. **Private names** are the one input
that is not a flag: the references no class of the eval code declares are
answered by the names in scope (`AllPrivateIdentifiersValid`, clause 15.7.1)
and the rest are `private-name-undeclared`. The names are interned through the
builder at the start of the parse, so a reference is matched to them by
pointer like every other name, and a name written with escapes or outside the
BMP is the name it spells. *Rejected:* passing the names as a callback, which
makes the cost per reference a call into the host and a host that is a
compiler a re-entrancy hazard; and taking them as UTF-8, which the tree's
texts are not.

**The tree records its goal, final strictness and context**, so the compiler
reads them from the tree and is not passed them twice: `glecma_tree_goal`,
`glecma_tree_strict` and `glecma_tree_eval_context`. The tree keeps its own
copy of the context, names included, in the arena that holds its texts; the
caller's memory may go as soon as the call returns. Eval code is a Script, so
its tree's root is a Script node, and the goal is what tells it from one.

### The dynamic-function goal

`glecma_parse_dynamic_function` is the parsing half of CreateDynamicFunction
(clause 20.2.1.1.1), for the four constructors (`Function`, `GeneratorFunction`,
`AsyncFunction`, `AsyncGeneratorFunction`). The caller gives the kind and the
two texts, the parameters (the arguments before the last, joined with `,`: that
is ToString and a concatenation on the caller's values) and the body, as
sources, so a lone surrogate in either arrives intact. The algorithm reads the
parameters alone as FormalParameters, the body alone as the kind's body, and
then the text it assembles as the kind's function expression, with every early
error of both; this does exactly that, as three runs of the parser, each over a
source of its own, and keeps the last one's tree.

Each piece is read alone so that each is valid alone: `new Function("/*", "*/
) {")` joins into a function and is not one, because neither piece is a
valid text on its own. That is the whole reason for the three runs, and the
reason the line feeds are in the assembled text: a line comment that ends the
parameters would otherwise swallow the closing parenthesis. The kind chooses
the parser flags of each reading (`yield` an operator in a generator's body,
`await` in an async function's), so `yield 1` is a statement in one body and a
syntax error in another. The tree is the function expression of the assembled
text, whose source (`glecma_tree_source`) is that text, the text of the
function's `toString`; its root is the whole of it and its name, `anonymous`,
is the text's and is not bound inside the function, as the algorithm sets a
name and binds none. A failure
found in one piece alone is placed in the source the caller gave for it, in its
own units, line and column (the line feed the algorithm puts before the body is
not counted, an error at the end is at the end of the piece, and a UTF-8 piece's
offset is in bytes); an error only the assembled text has (a duplicate parameter
in strict code, a directive over non-simple parameters) is in the assembled
text, which a failed call does not return. *Rejected:* one reading of
the assembled text, which accepts every text the algorithm refuses for being
valid only joined; and reading the body inside the parentheses-and-braces of a
wrapper without a source of its own, which gives the body no offsets of its own
and no way to cap or limit it separately.

Every goal reads through one entry, `parser_execute` (`src/parse/entry.c`): the
builder, the tokenizer, the limits, the one cleanup and the failure record are
the same for a Script and for the three readings here, so a goal is a job
(its source, its starting flags, a function that reads what it reads) and a
few lines.

### The function re-parse goal

A function is compiled on its first call, after the tree of the script that
holds it is gone, so it is read again from its range of the source it was first
read in: `glecma_parse_function`, with `GLECMA_FunctionContext` (size-first),
which holds the inputs the cross-milestone contract gives for that goal: the
range, the kind, the strictness, the flags (`super` property and call,
`new.target`, `yield`, `await`, inside a class field initializer or static
block, module code), the private names in scope and the feature set of the first
parse. The kinds are every form that has a body: functions, generators, async
functions and async generators, arrow and async arrow functions, methods,
getters, setters, base and derived constructors, field initializers and static
blocks. The result is the first parse's tree for that function, with locations
in the whole source, and a function that reads again differently is a defect,
never the program's syntax error: `GLECMA_ERR_INTERNAL`.

**The context is the parser's own flags at the place the function begins.**
Each flag of the struct is one parser flag, and the function's kind decides its
own (a function's `new.target`, a generator's `yield`, a method's `super.x`, a
derived constructor's `super()`; an arrow takes what is around it), so the
same code makes the same decisions in both parses: the re-parse is the first
parse's own grammar, started at a function, and not a second parser. *Rejected:*
a separate function grammar, which would have to be kept equal to the first;
and storing the parser's flags as one number in the compiled unit, which
would make the parser's private bit layout part of every cached program.
Two inputs are not in the contract's list and are here for correctness: whether
the function was written as a declaration, which decides the tree's kind and
where its name is bound (`GLECMA_FNCTX_DECLARATION`), and the class static block
as a flag of its own, because an arrow function in one has the block's
`arguments` rule but not its reserved `await` (test262's
`static-init-await-binding-valid` is a function named `await` in an arrow in a
static block).

**Only the range is read.** The tokenizer is told the text ends where the
function does. The token after a function the first parse read as a regular
expression (a `/` after a function declaration) would otherwise be read as
division here, and could fail on text that is not the function's; with the
range bound, nothing past it is read. A method's range starts at its first
modifier or its name, and so contains its name: it is read to find where the
parameters begin, and the builder is taken back to where it stood, so that the
references and functions of a computed name, which belong to the class's code,
are not the method's (a test shows the events). A class field initializer is
read as an Expression, because a parenthesized initializer's range holds what
is inside the parentheses (`(a, b)`).

**The equality is shown over the corpus.** `make check-reparse` (in
`TEST_GATES`) walks the tree of every test262 pair in scope with the rules of the
grammar, derives the context of each function from the tree alone (a second
statement of the context, in `tests/reparse_support.h`, which shares nothing
with the parser's flags), reads it again, and requires an equal tree: the same
kinds, flags, operators, ranges, texts and children, and the goal and strictness
the function should have. Every function is read twice, once with the strictness
it inherited and once with the strictness its code has (its own directive
included), which must give the same tree. At the pin that is 156,911 functions
of every kind. It cannot see a flag that only forbids (a function that was
accepted is never refused for a missing prohibition), so the unit tests give
each flag a function that needs it and is refused without it, and the real-world
corpus joins the gate when it is pinned.

### Regular expression literals

The pattern and flags of a literal are an early error unless `regex`'s
ECMAScript front end accepts them (`src/parse/regexp.c`). Only the front end
runs: the pattern is parsed and released, never compiled. The pattern is
handed over as its UTF-16 code units (the source's own when it is UTF-16, a
copy made from its bytes when it is UTF-8), which is what the edition reads: a
pattern without `u` or `v` is a sequence of code units, and under them of code
points, a lone surrogate being one. The flags are checked by the one function a
compile at run time uses (`src/regexp/program.c`): each of `dgimsuvy` at most
once, and `u` not with `v`. The check reads the source, never a node, so a
literal inside a function body that the checking builder did not build is
validated exactly as a built one is.

*The two libraries share one Unicode version, and the gate says so.*
`unicode`, `regex` and this library report 17.0.0, and `make
check-data-versions` fails when any of the three differs (it asks the built
libraries, not their pin files; the suite's pin check compares the files).
*They share the edition and not the test262 pin:* the front end is given the
17th edition and no pattern-level feature (the registry of features is empty),
and regex measures itself against its own test262 commit. Every test262
regular expression literal in scope that this library's pin holds is refused or
accepted as the edition says.

**Limits.** The pattern is bounded by the same caps as everything else. The
front end's nesting (each group, and each alternation or class inside one,
is a level) is capped at 256 and at what the parse's own `nesting` cap has
left: a literal nested deeper is `GLECMA_ERR_LIMIT` naming `nesting`, never a
syntax error. Its node count is charged to the parse's `nodes` cap and its
pattern length is what the literal measures; its other limits are off, being
bounded by the pattern's length. The front end recurses over the nesting, so
a literal is validated only when the native stack has room for its deepest
pattern: regex states what a parse or a compile may use (32 KiB and 1.5 KiB a
level of nesting), and that much, a level for each opening parenthesis or
bracket of the pattern and at most 256, is kept in reserve beyond the parser's
own, so a thread that cannot hold it is refused with `native_stack_bytes`
before the front end runs and never faults.

### Recursive descent and the stack

A hostile input must not make the parser overrun the native stack, whatever
thread it runs on. Two controls bound it. `nesting` counts *levels of
syntactic nesting*: a statement, an assignment expression, the operand of a
prefix operator or of a right-associative `**`, a pattern, a `new`, each inside
another (the layers an expression goes through on the way down, binary and
unary, are not levels). It is a bound on the depth a tree can reach through
nesting, and it is stated in the units a person can count. `native_stack_bytes`
is the real control: the parser notes its stack position at the entry, and
every recursive function compares the bytes used since with the grant and
returns `GLECMA_ERR_LIMIT` naming the field, never a fault. The position is
the frame's own address (`__builtin_frame_address`), because an
address-sanitized build moves locals to a stack of its own and an address of
a local would measure the wrong stack. A reserve of 24 KiB is kept back for
the frames between two checks, the tokenizer and the builder. A cap of zero is
a real cap of zero.

*Measured.* The bytes one level costs differ by what the nesting is made of.
Measured on x86-64 with GCC 16.2 `-O2` (`tools/measure-stack.c`, which finds,
for each shape, the least nesting and the least grant that admit it at two
depths and takes the slope):

| Shape | Bytes per level | Shape | Bytes per level |
| --- | --- | --- | --- |
| `(((x)))` | 2,208 | `{{{}}}` | 288 |
| `[[[x]]]` | 1,952 | `function f(){function f(){...}}` | 896 |
| `({a:({a:x})})` | 2,080 | `class A{m(){class A{m(){...}}}}` | 1,536 |
| `() => () => x` | 1,856 | `if (a) if (a) x;` | 944 |
| `f(f(f(x)))` | 1,344 | `a = a = x` | 352 |
| `` `${`${x}`}` `` | 1,936 | `a ? b : a ? b : x` | 400 |
| `[[[x]]] = y` | 1,952 | `!!!x` | 176 |
| `(a = (a = x) => 0) => 0` | 1,280 | `a ** a ** x`, `new new x` | 256, 304 |
| `l0: l1: x` | 864 | `async function f() { await ...` | 1,120 |

The worst is 2,208 bytes per level (a parenthesized group, which holds a
snapshot of the parser to return to; the snapshot grew when story 5 gave the
parser the stacks of its early errors to cut back, from 1,920), the commonest
real nesting is a function or a block at 288 to 880. An address-sanitized build takes about 4.4
KiB for the same input. The frames that hold a snapshot, and the other large
frames on the recursive path, are marked not to be inlined, because inlining
them into the path moved the worst case from 1.9 to 2.4 KiB per level on the
compiler measured (clang 19 at `-O2` lays the same frames out at 2,144 bytes
worst); a parenthesized group that is arrow parameters returns to
its caller before the arrow function is parsed, so that its frame is not under
every level of nested arrow bodies.

*Decision.* The default `nesting` is 256 and the default `native_stack_bytes`
1 MiB. At 256 levels the worst shape takes 552 KiB, so the deepest input the
default nesting admits parses in little more than half of the default grant, with the
reserve to spare, on a thread that has 1 MiB: a test finds, for each of nineteen
shapes, the deepest input the default admits and parses it with the default
limits on a thread whose entire stack is 1 MiB. 256 levels is almost five times the
deepest real source measured (of 1,187 real files, the packages of a Node.js
installation, minified and not, the deepest nests 53 levels, and every one
that is a Script parses: the 631 that are refused are ES modules, which the
Script goal refuses at their first `import` or `export`; the pinned corpus's
deepest, TypeScript's compiler, nests 54) and below the
depth at which a chain of `else if` or conditionals in generated code begins to
appear; it is the figure to raise first if a corpus says otherwise (a host that
does raises `nesting` and `native_stack_bytes` together, and the table says how
far). 1 MiB is the stack a Windows main thread starts with and less than any
Linux or glibc thread's; a host that parses on a thread with less (a macOS
secondary thread has 512 KiB, a musl thread 128 KiB) must lower the field,
because the library cannot see how much stack its caller has, and a test
parses deep input on a thread with 256 KiB and a grant of 128 KiB and requires
the refusal. *Rejected:* a nesting cap alone (it is safe only for the shape it
was measured on, and the table spans a factor of twelve); an explicit
stack with no recursion (it would rewrite the grammar around a
state machine and give up the correspondence with the specification's
productions that makes it reviewable); measuring a frame count (it counts
frames, not bytes, and the bytes are what a stack holds).

The same tool, run under emulation at the milestone's close, gives the worst
shape per level on the other targets: **32-bit x86 1,232 bytes** (the
parenthesized group again), **AArch64 2,368**, **s390x (big-endian) 2,824**, against
x86-64's 2,144 at that time. At 256 levels the worst is then 316 KB, 606 KB and 723 KB: the
deepest input the default nesting admits fits under the default 1 MiB grant on
every one of them, with the reserve to spare, and the unit test that parses the
deepest input of nineteen shapes on a 1 MiB thread ran on each. The figures
are of emulated code of one compiler (GCC 14 for the cross targets) and say how
the frames lay out, not how fast. The Win64 figure was not taken (the gates ran
under wine, which is not a Windows stack); a real Windows machine is the place
for it.


### The smallest supported native stack

With the default limits, the smallest native stack the library supports for a
context that compiles text at run time is **a thread of 1 MiB whose context
grants 896 KiB of it** (`grcore_options_set_native_stack_bytes`). That is the
stack a Windows main thread starts with and the default
`native_stack_bytes`, and it holds the worst shape at the `nesting` cap on
every target measured above (723 KB on s390x, the largest), with the reserve
and the frames above the compile. There, every text the cap admits is read and
compiled by `eval` and `Function`, and one level past it meets the nesting cap
and not the stack (`Run.TheNestingCapIsCompiledAtRunTimeOnTheSmallestSupportedStack`).
A sanitizer build's frames are several times larger and the test gives it four
times the stack.

*Running* script needs far less, since a call pushes a guest frame and no C
frame: a script recurses to the depth cap on a 128 KiB thread
(`Run.AScriptRecursesToTheDepthCapOnASmallNativeStack`). A host with less than
1 MiB (a musl or macOS secondary thread) is supported by lowering `nesting`
with the stack, for its own source through the limits it parses with and for
run-time text with `glecma_engine_set_run_time_limits`; without that, deeper
text is refused by naming the stack, never a fault. *Rejected:* supporting the
default `nesting` on a 512 KiB thread (the worst shape alone takes 552 KiB on
x86-64), and lowering the default cap for it (the cap bounds what a program may
say, and no host should lose it to the smallest one).

## Fuzzing

Eleven harnesses, five of them over source text: `tests/fuzz/fuzz_tokenizer.c`, `fuzz_source.c`, `fuzz_parser.c`,
`fuzz_goals.c` and `fuzz_alloc.c`, are libFuzzer targets (`make fuzz-tokenizer`
and so on) and, with a replay driver, plain programs (`make fuzz-replay`) that
run every file of the seed corpus through the same entry point. The replay
needs no libFuzzer, is part of `make test`, and runs again under ASan and UBSan
in `make test-asan`, so an input a campaign once found is a failing test. The first byte of an input chooses the
encoding (UTF-8 or UTF-16), strictness, the goal, the built-in entry, the
limits and how goals are chosen; the rest is the source. The tokenizer
harness checks that the result is one a tokenizer may return, that a failure
record agrees with it, that tokens lie inside the source in order and at the
positions the source reports, that a saved lexer reads a token twice the same
way, and that the same input fails the same way. The source harness
transcodes a well-formed UTF-8 input with its own decoder and requires the
two encodings to agree on code points, lines, locations and tokens. The
seeds are regenerated by `tests/fuzz/make-seeds.py`.

The parser harness (`fuzz_parser.c`) and the goals harness (`fuzz_goals.c`)
check what an input that is accepted must hold: the tree is walked and dumped,
every child lies in its parent, every scope event is closed, the other builder
gives the same result, rule and place, and **every function of it reads again
from its range as the tree it was** (`tests/reparse_support.h`, the walk the
re-parse gate uses). The goals harness chooses the goal with its first byte (a
Script, a Module, direct eval with a context it builds from the second byte,
indirect eval, a dynamic function of each kind with the input split into its
parameters and its body) and, for direct eval, knows which contexts are
inconsistent and requires `GLECMA_ERR_INVALID` for exactly those.

The allocation-failure harness (`fuzz_alloc.c`) runs an input twice through an
allocator that counts: once with nothing failing, to learn how many allocations
the work makes (the source's and the tree's), and once with the allocation the
input picks refused. It requires `GLECMA_ERR_OOM` and nothing else (not the
syntax error a later allocation would have found), no tree, and every block
freed, and, for the allocation one past the last, the answer the first run
gave. Its first byte chooses the goal (a Script, a Module, direct eval with a
context, indirect eval, a dynamic function), the encoding, the builder, the
strictness, whether the source is made from the stream constructor and whether
every function of an accepted program is read again through the failing
allocator; its seeds fail every allocation, in turn, of thirty small programs,
because a handful of picks over large seeds do not reach the allocation of each
construct. The unit sweep that does the same for fixed programs is
`Hostile.EveryAllocationOfEveryGoal...` (see "Hostile input").

The date harness (`fuzz_date.c`) gives a string to `Date.parse` in its eight-bit and its sixteen-bit form, which must agree, and reads back
a time it names from `toISOString`, and to the second from `toString` and `toUTCString`.

*A campaign.* `make fuzz-campaign-<harness>` runs one harness under libFuzzer for
`FUZZ_CAMPAIGN_SECONDS` (a day by default; the milestone close ran eight hours) from a scratch copy of its committed
seeds, slices cut from the real-world corpus (`tests/fuzz/corpus-seeds.py`:
windows of each file, with the header bytes the harness reads, so a campaign
starts from real token sequences and from every error that cutting a real
program where it was not meant to be cut gives) and a dictionary of the words,
punctuators, escapes and cover-grammar forms of the language
(`tests/fuzz/ecmascript.dict`), with value profiling, inputs of up to 64 KiB, a
thirty-second limit on one input (a slow unit is a finding, measured on the
host first) and 2 GiB of resident memory. The corpus it grows, every input that
crashed or timed out, and the log (the executions, the seconds, the coverage at
its end) are under the build directory and never the committed seeds; an
input that crashed is a regression test once it is copied to
`tests/fuzz/corpus/<harness>/` with its fix, and the campaign of a changed
parser is run again from the start, because a campaign over a changed parser is
not a campaign over the final one. `make -j10 fuzz-campaign` runs all ten side
by side. The floor for a milestone's close is eight hours per harness; a campaign of a day per
harness, on the final commit, is a condition for the suite's first release to be
decided, necessary and never sufficient, because the parser changes in later milestones.

The unit harness (`fuzz_unit.c`) reads an input as the serialized form of a
code unit, from each origin (a cache and the built-in image). What is accepted
is dumped whole and written again, and must come back byte for byte. Its seeds
are three units made by the tests (`GLECMA_WRITE_SEEDS=tests/fuzz/corpus/unit`
with `testUnit` rewrites them, which a change to the instruction catalog
requires, because it changes the producer identity); a campaign starts from
those alone. The object harness is described with the object model.

The JSON harness (`fuzz_json.c`) reads an input as a text, of units of eight bits or of sixteen, whole and in parts of one unit
of work and of a few. A second reader, recursive and written from the grammar (`tests/json_model.h`), must agree on whether it is JSON and at which unit
it is not, and the values of all three readings must be the same. `tests/fuzz/make-json-seeds.py` writes its seeds.

The RegExp harness (`fuzz_regexp.c`) reads an input as flags, a pattern and a subject in code units, leaning on the characters a
pattern is made of, and runs a script that compiles it at run time and asks every method for its answer. It runs twice, each time in
a world of its own with a memory budget: whole, and paused by fuel again and again; two runs that finish must answer the same. Its
seeds are written by `tests/fuzz/make-regexp-seeds.py`.

## Hostile input

Source from outside the process is untrusted. The claims about what it can do
to the parser, and what states each:

| Claim | What states it | Where |
| --- | --- | --- |
| No input crashes it, leaks, or takes it past a limit | Five libFuzzer harnesses over every parse entry, run for hours each at the close; their seeds replayed in `make test` and under ASan and UBSan | "Fuzzing" |
| Failing any allocation of any parse is `GLECMA_ERR_OOM` with nothing left held | `Hostile.EveryAllocationOf...` (every goal, both builders, three ways to make a source, a dynamic function), and the `fuzz_alloc` harness over the inputs a fuzzer finds | below |
| Memory grows linearly with the size of the input, within a stated factor | `Hostile.DoublingTheInputKeepsMemoryLinear` (`make test`), sixty-eight families of input at six sizes each | below |
| Time grows linearly with the size of the input, within a stated factor | `HostileTiming.DoublingTheInputKeepsTimeLinear` (`make test-timing`, on a quiet host), the same families and sizes | below |
| A nest costs a constant per level, except where the grammar must read it twice | `HostileTiming.DoublingTheDepthWithinTheCapKeepsTheCostPerLevelFlatOrLinearForTheCoverGrammars` (`make test-timing`) | below |
| A parse that is refused for a limit holds memory in proportion to the limit, not to the input | `Hostile.AParseRefusedForALimitHoldsMemory...` | below |
| The deepest input the default limits admit parses on a thread with 1 MiB of stack, and a smaller grant is refused and never faults | `ParseLimits.TheDeepestInputTheDefaultNestingAcceptsParsesOnADefaultStack`, `AParseOnAThreadWithASmallStackNeverFaults` | "Recursive descent and the stack" |
| Parses on separate threads are independent | `Hostile.ParsesOfEveryGoal...OnSeparateThreads...` and the older threaded tests, under `make test-tsan` | below |
| Every one of these checks is seen to fail | planted defects 134 to 138, among the rest of the registry (`make check-planted`) | "Planted defects" |

**The factor.** The doubling sweep (`tests/hostile_sweeps.h`) makes sixty-eight
families of input, each a size doubled five times (so the largest is thirty-two
times the smallest, between 0.2 and 10 MB), and parses each with the metering
allocator of `tests/test_helpers.h`, which counts every byte the library holds
at its peak. The families are the shapes a hostile input is made of: many
statements, many distinct and many repeated names (as `var`, as `let`, as
references), many functions, long and duplicated parameter lists, labels, long
chains of binary operators, members, calls and optional chains, arrays with and
without holes, objects with distinct and with repeated keys, spreads, long
parenthesized lists that are and are not arrow parameters, sequences of arrow
candidates and of pattern candidates, long patterns, long templates and
templates in templates, long strings, comments and identifiers, escapes, regular
expressions (long, alternated, grouped), lines (LF and CRLF), the decoders
(UTF-8, UTF-16, and a stream read one byte at a time), classes with thousands
of members and private names, modules with thousands of exports and imports,
and ten kinds of nest repeated at 100 to 240 levels (the cap is 256). The cost per
byte at each of the three largest sizes, over the least cost per byte of the
three smallest, is the factor: 1.0 is exactly linear, and a cost that is
quadratic in the size gives 32 here, so a factor of three is an order of
magnitude from the failure it exists to see.

Measured (GCC 16.2 `-O2`, a 12-thread x86-64 laptop shared with other work):
the worst time factor over the sixty-eight families is 1.8 (the least, 1.0),
and the worst memory factor 1.05. The memory is counted, not sampled, so it is
the same on every machine of a word size; the time is the least of three to
five runs of each size, which is why a loaded machine usually moves it by a
few tenths and not by a factor. Usually is not always: a ratio of wall-clock
times taken while other work comes and goes can pass any factor with no
defect present, so the time is asserted only by **`make test-timing`**, a gate
meant for a quiet host and not part of `make test`, which asserts the memory
(the same on any host, loaded or not). The timing gate runs
`HostileTiming.DoublingTheInputKeepsTimeLinear` and the depth sweep below; it
is seen to fail on planted defects 134 (every name set's keys hashed to one
slot, quadratic in a module's exports) and 135 (entering a nesting level walks
the levels entered, quadratic in the depth), whose gate it is. Time is
asserted within **3.0** and memory within **2.5** (`kTimeFactor`,
`kMemoryFactor` in `hostile_sweeps.h`). The
memory bound is wider than what is measured because the library's arenas double
as they grow: a table that has just doubled holds up to twice what it needs.
Under Valgrind and a sanitizer the sweep takes smaller sizes (the cost per byte
is a ratio, so it says the same).

**The depth.** Every nest costs the same per byte at any depth except those
the grammar cannot classify until their end: a parenthesis that turns out to
be arrow parameters, and an array or object literal that turns out to be a
pattern. Such a nest is parsed as one and, when the `=>` or the `=` is seen,
read again as the other (`parse_paren`, `finish_assignment`: the builder's
rewind, which is how the cover grammars are resolved without rewriting nodes),
with a memo of the decisions made so that the reading again does not itself
read nests again. A nest that is read again inside the reading again
(`(a = (a = (a = x) => 0) => 0) => 0`) is read again at each level: its cost
is quadratic in its depth and not in the size of the input, and the nesting
cap bounds the depth. `HostileTiming.DoublingTheDepth...` (`make test-timing`) holds the total number of
levels fixed and varies how they are divided into nests, from 6 levels deep
to the deepest the default limits admit (127 to 254), and measures the cost
per byte at each. Measured: `(a, b = (...) ...) => 0` costs 14 to 16 times
as much per byte at 127 levels as at 6, an async arrow's candidate 17 to 22,
`[[[...]]] = y` 33 to 58 at 254, and `[{a: [{a: ...}]}] = y` 14 to 20 at 127;
every other shape (a plain parenthesis, an array literal, a call, a template,
a function, a class, a block, arrow bodies) costs 0.8 to 1.7 times as much. So
the per-byte cost of a cover-grammar nest is proportional to its depth, with a
constant below one, and the cap of 256 makes the worst case a factor of about
sixty on the cost of the same bytes at shallow depth: a megabyte of the worst
nest costs a few seconds and not a minute. The test requires each such nest to
grow no faster than its depth (within the factor above) and every other nest not
to grow at all. *Rejected:* making the reading again linear by converting the
nodes of the first reading into the second (the builder interface forbids a
check, or the builder, to read a node it has made: it is what keeps the
checking builder's bodies out of memory); lowering the nesting cap (it is the
figure a real corpus sets: the deepest real file nests 54 levels).

**Limits hold memory.** A parse is refused for the first limit it passes, and the
check comes before the allocation it bounds, so the memory a refused parse
holds depends on the cap and not on the size of the input: the test refuses an
input four times and two hundred and fifty-six times over the cap of `nodes`,
`tokens`, `nesting` and `literal_length` and requires about the same peak
memory (within twice, and four KiB, the slack of a table that has doubled).

**Allocation failure.** Every allocation of a parse goes through the caller's
allocator, so each can be refused. `Hostile.EveryAllocationOfEveryGoalMayFail...`
runs each goal (a Script, a Module, direct eval with a context and a private
name, indirect eval), each valid and each refused, with both builders and each of
the three ways to make a source (UTF-8, UTF-16, a stream read a byte at a time),
once with nothing failing to count the allocations and then once for each, and
requires `GLECMA_ERR_OOM`, no tree and no source, and every block freed; one
more than the last allocation fails nothing and gives the answer the first run
gave. The dynamic function does the same through its two sources. The
`fuzz_alloc` harness (below) does it for the inputs a fuzzer finds.

**Threads.** `Hostile.ParsesOfEveryGoal...` parses a Script and a Module on
eight threads from two shared sources with shared options, limits and builders'
choices, two hundred times each; under `make test-tsan` it is the library's
claim that a parse touches nothing it does not own and a source is read-only.

## The real-world corpus

Conformance tests are small and written to be read. Real JavaScript is the
other population: minified bundles that put a hundred thousand tokens on one
line, a compiler of nine megabytes, an ES-module package. `tools/corpus/CORPUS.tsv`
names eighteen files of twelve npm packages: TypeScript 5.9.3's compiler,
Babel standalone 7.29.0 (minified), React DOM 18.3.1 (development and
minified), lodash 4.17.21, jQuery 3.7.1, moment 2.30.1, d3 7.9.0, core-js
3.51.0's minified bundle and RxJS 7.8.2 (Scripts), and three.js 0.187.0, Vue
3.5.45 (development and minified) and acorn 8.19.0 (Modules): 20.4 MiB, thirteen
Scripts and five Modules, seven minified. Each row has the exact package
version, the SHA-256 of the registry's tarball of it, of the member read and of
the license file, the goal the file is read under, whether it is minified, and
its license as the package declares it.

*Which files are admitted* is owner question Q-59. The rule applied here, which
the table's tool enforces and the owner is asked to confirm, is that a file is
admitted only when its license is plainly one that allows redistribution and
the package is public on the registry: MIT, ISC, Apache-2.0, BSD-2-Clause or
BSD-3-Clause. Fourteen files are MIT, two ISC (d3) and two Apache-2.0
(TypeScript, RxJS). A row under any other license is refused by
`tools/corpus/corpus.py` (planted defect 131 puts one in). Nothing is copied
into a repository of ours: `tools/corpus/fetch.sh` (`make fetch-corpus`) downloads
each tarball, checks all three hashes and writes the members under
`third_party/corpus/`, which is ignored, and every gate that reads the files
checks every hash first and fails, naming the script, on a missing, changed or
extra file (planted defect 130).

*What it is for.* `make check-corpus`, in `make test`, parses each file as its
goal from UTF-8 and again from UTF-16 and requires the same answer, parses it
with the tree builder and the checking builder and requires the same answer,
and reads every function of every tree again from its range in the context the
tree says it had and requires the first parse's tree: 47,992 functions of
eleven kinds (async generators and field initializers do not occur in the
corpus; test262's gate has them). The benchmark cases over the corpus
(`bench/bench_corpus.c`) and the seeds of a fuzz campaign (`tests/fuzz/corpus-seeds.py`)
read it, and so does the Node differential. `tools/measure-corpus.c` measures
what the corpus asks of the limits' defaults, by bisecting each field through
the public parse entry:

| Per byte of source, the most | Value | At | Default |
| --- | --- | --- | --- |
| Tokens | 0.536 | core-js's minified bundle | 48 Mi, which admits a 64 MiB source of it with a margin of 1.33 |
| Nodes | 0.401 | lodash, minified | 16 Mi, which a minified 64 MiB file passes at about 27 million |
| Peak memory of a tree-builder parse | 41 bytes | lodash, minified (9 for the formatted ones) | |
| Longest literal | 22,288 code points | three.js, a data string | 16 Mi |
| Deepest nesting | 54 levels | TypeScript | 256, which is 4.7 times it |

The defaults stand. The token margin is narrower than the 1.6 times the first
sample gave (that sample's densest file was 0.470; this corpus's is 0.536) and
is still above one; a source of the default `source_units` cap that is entirely
that dense is refused for `tokens` before `source_units`, which is stated and
deliberate. The literal default is still chosen from cost and not from a
maximum (the corpus has no file that inlines binary data). The nesting default
needs no raising for any file here (owner question Q-s4-2 asks for the
owner's confirmation of the figures).

*Rejected:* committing the files (their licenses want attribution that a
fetch keeps beside the file, and they are twenty megabytes); a gate that
fetches (it would pass with a network and fail without); the registry's
newest version of each package (a corpus that moves is not one whose first
figures can be compared); the files of the Node.js installation the first
sample used (they are whatever was installed).

## The Node differential

test262 says what the language requires, and the two builders check each other.
Neither is a second implementation reading the same text, so a decision nobody
wrote a test for, and a program nobody wrote, could be wrong in both.
`make check-node-differential` asks one: V8, through a pinned Node, whose source
is never read (Node is a reference for behavior only).

*The oracle.* The image `tools/node-oracle/PIN` names by digest,
`docker.io/library/node:24-slim@sha256:0e0ff4...`, which reports Node v24.21.0,
V8 13.6.233.17-node.53 and Unicode 17.0 (the data version this library is pinned
to), started with `--regexp-interpret-all`, `--experimental-vm-modules` and
`--no-warnings`. It is the pin the regular-expression library uses for its
ECMAScript oracle, for the same reason: V8's regular-expression interpreter and
compiler disagreed in an earlier version and the flag keeps the answer one
whatever replaces it. A newer V8 would be a new pin with its own triage (it
ships more of the 17th edition and answers some rows below differently) and a
written reason; none is justified here. The oracle prints its version and
flags and the gate requires them to equal the pin and prints them beside the
result.

*What it asks.* A script is compiled with `vm.Script` and a module parsed with
`vm.SourceTextModule`, and neither is run or linked, so what is compared is
the accept or refuse decision, early errors included. The inputs are the 81,624
in-scope test262 pairs (each in its mode: sloppy, strict, module, raw), the
corpus (each Script file also in strict mode), the fuzz seeds (decoded as the
harnesses read them; the eval and dynamic-function inputs, the built-in mode and
ill-formed text are not comparable and are counted), and 20,000 generated
programs (`tools/gen-programs.py`: a grammar of the statements and expressions
with the contextual keywords, a slash that may be division, a line break where a
semicolon may be inserted, arrow and pattern candidates, classes and templates,
damaged by one token edit in half of them) in sloppy, strict and module mode:
142,415 inputs.

*What it finds.* Every disagreement is a row of `tests/data-node-differences.tsv`
or the gate fails; a row that explains no disagreement fails it too, and a row
of a class that blames this library is refused, because a defect of ours is
fixed with a test. Two classes exist: `edition`, a syntax V8 and the pinned
edition decide differently, and `v8-defect`, citing the clause. There are
fourteen rows, all of one kind: **a call as an assignment target in strict
code.** Clause B.3.9 makes it a runtime ReferenceError only in code that is not
strict, and an early error in strict code; V8 accepts it in both. test262 says so
(eight of its tests, which V8 fails), and so do three generated programs, in strict
and module mode (six inputs). The first run over 150,000 generated programs found two more
shapes of disagreement and no defect of ours: `using` declarations, which the
pinned V8 implements and the 17th edition does not have (so the generator does
not write one: every program that had one disagreed, which said nothing else),
and `a<!--b` in a Module, where V8 refuses with "HTML comments are not allowed in
modules" a program the Module grammar reads as `a < !(--b)`: a V8 defect against
the grammar's tokens, two programs in 150,000 (it needs the rows `gen:086877` and
`gen:094244` if the generator's count is raised; at 20,000 there is none).

*Checked offline.* `make check-node-selftest`, in `make test`, runs the
comparison on canned answers (an unclassified disagreement in either direction
fails, a row for the other direction or mode does not cover it, an unused row
fails, a short answer fails), parses the pin, loads the table, and requires the
generator to be deterministic, because the table names generated programs by
index. The oracle itself needs a container engine and the pinned image
(`make fetch-node-oracle`), so it is not part of `make test`. Planted defects
132 (`delete x` accepted in strict code) and 133 (a disagreement without a row)
are seen to fail it.

### The built-ins differential

`make check-node-builtins` (`tools/check-node-builtins.py`, programs from `tools/gen-builtins-behavior.py`) calls the built
functions the property tables hold over operands that log what is asked of them, reads the descriptors and the enumerable keys
of what comes back, and orders jobs, in the pinned Node and in the test host. Node has more built-ins than the tables, so the
program first deletes from Node's intrinsics every property the tables lack: a conversion that falls back on a method then takes
the same path in both. Fixed programs follow the random ones; among them, every run of three requests (`next`, `return` and
`throw`, of a value and of a promise) made at once of each of four async generators, with a tick logged beside each answer,
so the order of the queue is compared job by job. The last 300 programs are generated interleavings of promises: chains,
subclasses, thenables of six kinds, the combinators over arrays and over iterators that fail, `finally`, async functions,
`for await`, async generators and `Array.fromAsync`, joined at random and some settled later by a job. A chain of jobs writes
a bar at each of its jobs all the while, so the trace says between which two jobs each handler ran.
A program that reaches unbuilt work is counted apart and never counts as agreement. A difference is
`edition` or `v8-defect` with its reason in `tests/data-node-builtins-differences.tsv`, or it fails. It needs a container
engine, so it is not in `make test`; its generator and wrapper are checked offline by `check-node-selftest`.

### The numbers differential

`make check-node-numbers` (`tools/check-node-numbers.py`) writes about 86,000 expressions from a seed and compares the text of
their values. Each case has one of two references. For what V8 computes exactly it is the pinned Node with full ICU, run for the
root locale: `toFixed`, `toExponential` and `toPrecision` up to 100 digits over subnormals and ties, `toString` of integers and
in the radices that are powers of two, decimal text read, and `toLocaleString`. For what V8 may approximate it is the program's
own arithmetic, on integers, fractions and decimals of 80 digits or more: the elementary functions of `Math`, `parseInt` past 2^53,
`Math.sumPrecise`, and BigInt arithmetic and text. This library must give the exact answer there. Node's answers to the same cases are
counted: V8 is often a unit in the last place away, and one more than two away fails the run, because then the reference is in doubt.
A Number that is no integer, in a radix that is no power of two, has no expected text, since V8 does not write the shortest digits;
the text is read back exactly and must give the Number.

It needs a container engine, so it is not in `make test`; its comparison is checked offline by `check-node-selftest`.

### The strings differential

`make check-node-strings` (`tools/check-node-strings.py`) does the same for the methods of `String`, over about 81,000 expressions: every
method over generated text, positions of every kind, templates and functions as replacements, and `localeCompare` in the root locale over pairs of
words with a common beginning, from some thirty ranges of scripts and from unpaired surrogates. Every answer is the pinned Node's, whose ICU has the same version of
Unicode and of CLDR's root table as `unicode` and `locale`; when one of them moves on, a difference has to be classified by the version.

### The regular-expression differential

`make check-node-regexp` (`tools/check-node-regexp.py`) makes random patterns, valid and not, over every flag, and compares what `exec`, `test`,
`replace`, `split`, `match`, `matchAll` and `search` answer with the pinned Node, which interprets every pattern. Where the text and that
engine differ (an empty match or a `lastIndex` between the halves of a pair, a group name inside a group of the same name), the case is not
generated and a fixed case asserts both answers.

### The arrays differential

`make check-node-arrays` (`tools/check-node-arrays.py`) runs calls of every method of `Array.prototype`, `Array.from` and `Array.of` on receivers
made from a seed: dense, with holes, sparse, with accessors, over a prototype that has elements, array-likes with lengths near 2^53, and proxies that
log each internal method. A callback may change the receiver, and a species may answer anything. The answer is the completion, the receiver
afterwards and the log. It leaves out what the edition leaves to the engine, and where V8 departs from the edition; the tool names each.

### The collections differential

`make check-node-collections` (`tools/check-node-collections.py`) compares JSON and the keyed collections: JSON texts made from the grammar, and the same
with a unit changed, read with and without a reviver that changes what is walked next; values with getters, `toJSON`, wrappers and raw text
written with every kind of replacer and gap; programs over a Map or a Set that change it while iterators and `forEach` walk it; the set methods with sets and
with set-like objects whose methods change the receiver. The answer is a text of the values, the order of keys and every call. It leaves out what the
pinned Node has not got and what only a collection of memory would show.

### The buffers differential

`make check-node-buffers` (`tools/check-node-buffers.py`) runs programs made from a seed over up to three views of one buffer: views of every
element type, of a fixed length or following a resizable buffer, whose steps call the methods of `%TypedArray%`, `DataView` and `ArrayBuffer`, read and
write elements by canonical and other keys, and resize or detach the buffer, also from conversions, callbacks, comparators and species
constructors. The answer is what each step gave, the log, the extent of each view and the bytes at the end. What V8 does otherwise is a table of
programs with both answers and the reason, and a row that the oracle no longer answers so fails. The pinned Node lacks the base64 and hexadecimal
methods, for which `tests/data/builtins/` has a model.

### What a differential must call

A function built later must not stay outside the comparisons unseen, so the self-tests, which `make test` runs (`check-node-selftest`), read the
inventory of the edition's properties. The generator of `check-node-builtins` refuses to write a program when a group that the catalog says is done
has a holder it cannot name, or no property; it calls every function there is but the ones the pinned Node lacks, which are a list.
The differentials of numbers, strings, arrays, buffers and collections each name in a table, with the reason, the functions of their groups that no
case calls; a function that is neither called nor in the table fails, and so does a row for one that is called. A row of the table of
`check-node-builtins` must name a program that does not depend on what else is built. The objects differential
compares the operations of the object model, not functions of the inventory.

### The adversarial harness

`tests/unit/test_adversarial.cpp` (`make check-adversarial`, also part of `make test`, and of both torture modes and
`make test-adversarial-dense` in `make test-full`) drives
every function row of the property tables, so a story that adds a row is attacked in the same commit. The hostile values
are one list, `tests/adversarial_operands.h`, read also by the call-sequence fuzzer; a new class of value is added there.

* Under hostile receivers and arguments, a fuel budget and a memory limit, every call ends in an answer or a limit
  result, never an internal reason.
* A row marked `effect_free` leaves every existing object it could reach exactly as it was. Operands whose own
  conversion writes are left out of this check, since that write is the script's.
* Every step refused for memory pauses, and after the budget is raised the run gives the unrefused answer. A refusal
  outside a step cannot be retried and ends the run with the memory unwind, the stack empty.
* Every allocation failing in turn ends the run with the limit result, the unwind reason out of memory.
* A terminate request during a long built-in stops the run within a poll, the heap verifies, and the agent takes the
  next run.
* With the properties the built-ins read replaced by throwing accessors, every built-in still answers.

A *place* of a sweep is one operand or one receiver of a row, or one refused room or failed allocation of a program.
Taking them all is most of the time of the unit suites, so which are taken depends on the target:

| Target | What the suite takes |
|---|---|
| `make test`, `test-quiet`, `check-adversarial`, `coverage` | every row and every program of every sweep; in each, the first place, the last and every sixth (operands, receivers) or ninth (rooms, allocations) between, the same ones each time |
| `make test-adversarial-dense` (in `make test-full`) | every place |
| `test-valgrind` | the spread of `make test` |
| `test-asan`, `test-tsan`, `test-weak-poison` | every place |
| `test-valgrind-dense` | every place, under Valgrind, in `VALGRIND_PARTS` processes |
| `test-torture`, `test-mark-torture` (in `make test-full`) | every 23rd row, every operand of those (every seventh in the effect check), steps and allocations at longer strides |

The first and last places of a sweep over operands or receivers are known beforehand. The last room that is refused and
the last allocation that can fail are found by the run: it strides until a fault does not happen, and halves back to the
last that did. Each sweep prints how many places it took of how many there are, and `tools/check-dense.py` fails the
dense target unless the two are equal for every sweep, so that a dense run that samples does not pass. The terminate
test has three places and takes them everywhere. Measured on a loaded 32-thread x86-64 host, the spread cut the time the
suite's arms take, summed, from 10,800 s to 1,400 s; the dense target took 1,080 s at 12 jobs.

The frames of a run that a poll's verdict ended (a terminate request, a budget) are dead: they are dropped by the next
prepare, or by a run made without one. They are not dropped inside the run, because unwinding them there ends a fuel
scope's unwind and core then has no unwind to report.

The call-sequence fuzzer (`tests/fuzz/fuzz_callseq.c`) builds a program from the input: calls of the rows over a pool
of the hostile values, each result replacing its receiver. `make fuzz-replay` runs its seeds
(`tests/fuzz/make-callseq-seeds.py`), `make fuzz-callseq` searches.

The kernels' own adversarial rows are `tests/data-kernels.tsv`, checked by `make check-kernels`: a story that adds a
kernel adds its row there. The built-ins built so far add no kernel.

### The second oracle

Where the pinned V8 is wrong, or a choice is the implementation's, or V8 lacks a built-in, behavior is checked against
two more engines: **SpiderMonkey 158.0.1** and **JavaScriptCore 2.54.3**, each run as its own shell with no flags. They
are asked about behavior only, never read. Every `v8-defect` row of the `data-node-*-differences.tsv` files names what
they answered: both agree with this library on each (the early error for a call as an assignment target in strict code;
a rejected `return` inside `yield*`; no close of an iterator whose `next` threw; one close by `Array.fromAsync` of an
iterator that gave a rejected promise). The same two engines decide the differences the built-ins differentials leave
out by name: V8 13.6 copies an overlapping `set` within a growable shared buffer in place, where the edition and both
engines copy the source first; `RegExp.prototype[@@replace]` reads `flags`, as SpiderMonkey 158 and
JavaScriptCore 2.54.3 do and V8 13.6 does not; and the engines read a string outside the Date Time String Format each in their own
way (for `"1"`, two answer a day of 2001 and one a day of the year 1), so it is NaN here. The built-ins V8 13.6 lacks, which `tools/node-oracle/PIN` lists
(`Math.sumPrecise`, `Iterator.concat`, the base64 and hex methods, `getOrInsert` and `getOrInsertComputed`), are held by
test262 and by both engines, which answer as this library does. No built-in is without an oracle.

## test262

The conformance suite is `tc39/test262`, the whole repository, at one pinned
commit. It is never committed: `tools/test262/fetch.sh` (`make fetch-test262`)
downloads that commit into the ignored `third_party/test262/<commit>/`, and
`tools/test262/SHA256SUMS` lists the SHA-256 of every file the commit holds
(56,485 of them). `make test` never fetches; a corpus that is absent fails
the gate and names the script, and one with a missing, altered or extra file
fails it too, so a published score names the corpus it was measured over.

### The pin

The commit is `e91219cb6b87865703ce8619b5bc0f7c2bf608e1`, committed
2026-03-30T23:42:41Z. It was chosen this way, and the way is the reason it
can be moved by rule rather than by taste:

1. test262 has no edition tags, so the edition is fixed on the specification's
   side. ECMA-262's `es2026` tag is a release branch, cut from `main` on
   2026-03-31T05:40:50Z (the merge base of the two, by GitHub's compare), plus
   one editorial commit that adds the edition's introduction on 2026-07-27.
   `main` is 213 commits ahead of that branch point. The 17th edition's
   normative text is `main` at the branch point.
2. The pin is the last test262 commit at or before that instant. A later
   commit can carry tests for ECMA-262 changes the 17th edition does not have,
   and a test for a normative change that has no `features:` tag cannot be
   told from one for the edition. Tests for the edition's own additions were
   written before the edition cut, so they are all present: the tags that the
   edition's introduction names (`Math.sumPrecise`, `iterator-sequencing`,
   `Array.fromAsync`, `Error.isError`, `upsert`, `uint8array-base64`,
   `json-parse-with-source`) each have tests at the pin.
3. The sibling regular-expression library pins its own commit
   (`35d566604512`, 2026-09-17) for the RegExp tree only. The two are not the
   same commit: that one is later than the branch point by the reasoning
   above, and each library's pin moves with its own work. They are named side
   by side here, and moving either is deliberate.

Moving the pin is deliberate and recorded: change `TEST262_COMMIT`, run
`tools/test262/fetch.sh --write-sums`, and review the list's difference. New
tests that fail are findings, not regressions.

### Classification

`tests/data-test262-classification.tsv` names every file of the corpus, in
order, and the first row that matches decides. A file no row names fails the
gate, and so does a row that matches no file. A file is a test (in scope, in
the modes its `flags:` select), a harness file (parsed as a Script, sloppy and
strict), a fixture (an imported module, parsed as a Module and in scope when
a test or fixture that imports it is), or out with a named reason that is
counted and printed. A skip is never a pass. At this pin 42,836 of the 56,485
files are in scope and give 81,624 (file, mode) pairs.

A fixture is in scope by what imports it, because it has no `features:` of
its own: a fixture imported only by tests that are out by tag is out with
that reason, and a fixture nothing imports fails the gate. Nine fixtures are
early errors on purpose (their importing tests expect the import to fail), so
the table names them `fixture-refuse` and the parse of each must be refused.
They were found by asking a second engine for the syntax of every in-scope
fixture and then reading the importing tests; the engine is an oracle for
the table's rows, not a part of the gate.

### The tag table

`tests/data-test262-tags.tsv` maps every `features:` tag at the pin (194, the
tags in test262's `features.txt`, all of which tests carry) to one of three
states: **in** (the 17th edition defines it; the row cites the clause), **out**
(it does not; the row names a string that must not occur in the edition's
text), and **in when the feature is on** (a feature of a later edition that a
build implements behind a feature set). No feature is defined yet, so no real
tag has the third state, and the gate's self-test proves it on a synthetic
row: scored out with the set empty, in with the feature on. The table is
built from the edition's text, never from which tests pass: `make
check-clauses` verifies each `in` row's clause in the concordance and each
`out` row's absence probe in the 17th edition's source. A tag with no row
fails the gate, and so does a row for a tag that nothing carries. Every
edition score is taken with the feature set empty.

### Modes and the score

A test with no flag runs as a sloppy Script and as a strict Script (the text
with `"use strict";` and a newline in front); `onlyStrict`, `noStrict`, `raw`
and `module` select one mode. A header the gate cannot read, a flag it does
not know, or a test with no header and no fixture role is an error, never a
default. `negative: {phase: parse, type: SyntaxError}` passes only when the
parse is refused with `GLECMA_ERR_SYNTAX` in every mode it runs in; every
other test passes only when the parse succeeds (a `resolution` or `runtime`
negative parses; resolving and running need a host). The score is the passing
pairs over the in-scope pairs, printed with the skips by reason.

### The pending ledger

While the parser was being built a pair could not pass, and every commit
passed `make test`. `tests/data-test262-pending.tsv` lists the pairs that cannot
pass yet (a row names a file, or a directory with a trailing `/`, and a mode
or `*`): a failing pair the ledger does not list fails the gate, a listed pair
that now passes fails it too, so the ledger stays exact, and pairs only leave
it. They are printed as their own count, never as passes or skips. A
construct or a check not yet built answered `GLECMA_ERR_UNSUPPORTED`, which
never passes a negative test, so that a parser that refused everything would
score nothing. No such path remains (the last was the Module goal; the one arm
that could still say it, regex's own "a pattern I do not read", is
`GLECMA_ERR_INTERNAL`, because the ECMAScript dialect never answers it), and
the ledger is empty.

The gate runs `tests/t262/t262_driver.c` once over every pair (one process,
one line in and one result out per pair). It is the only place the gate calls
the library. The ledger is empty: the last 869 rows, all Module pairs, left it
with the Module goal.

### The execution score

`make check-test262-exec` runs every in-scope (file, mode) pair of `test/language/` and `test/annexB/language/` in a test host
(`tests/t262/t262_exec.c`, test-only code outside `src/`). The host makes a fresh world and realm per pair (every
extension off and the feature set empty, so the score is the edition's; `--extensions on` leaves the default realm), installs
`print` and `$262`'s `global`, `gc`, `evalScript`, `createRealm`, `IsHTMLDDA` (a host object with the Annex B.3.6 flag) and
`detachArrayBuffer` and `agent`, and runs the harness files and the test as one script through the engine's entry function. It
reaches the engine only through the run, the uncaught exception of the agent's slot and the job mechanisms. A pair ends in one
of three answers:

- PASS: the script finished, or (a runtime negative) ended `GRCORE_ERR_GUEST` with a thrown value whose constructor is the named
  one; a parse negative passes when the parse refuses with a syntax error.
- PENDING `<cause>`: the pair needs what is not built: the compiler or the interpreter ended with the unsupported reason (the
  cause names the construct), the pair uses a `$262` member the host does not provide, or a module or `import()` pair. A pending pair is never a pass.
- FAIL: anything else.

Every pair that is not a pass must be named, with its cause, by the execution ledger `tests/data-test262-exec-pending.tsv`
(a directory selector when one cause covers the whole directory, otherwise a file). The gate fails on a pair that is not a pass
and not listed, on a listed pair that now passes, on a pair that ends for another cause than the one recorded, and on a row that
matches no pair, so the ledger only shrinks. Each row also names the story that clears its cause, which for a built-in is the
catalog's; a cause no story is known for, and a story the catalog marks done, fail the gate, so a defect of finished work cannot
stay listed as work to come. The whole run is made in the lazy and in the eager compile mode, which must agree
pair for pair (a pair that is pending in the eager mode only, because eager compiles functions the lazy mode never calls, is
counted and allowed), and a sample of the passing pairs (every fortieth) is run again with the collector at every allocation and
must still pass. `check-test262.py execute --update-ledger` rewrites the ledger from what was observed; the change is reviewed
like any other.

The host decides two of the pending causes, `import()` and a `$262` member, by looking for the words in the test's text, so what it
looks at has to be that text and nothing else. `make check-test262-host` holds it to that: the host's `--leftover` fills the memory a
file is read into with a given text before the read, and tests without the words must then still run, at every length that
matters to the memory, while tests that have them (at their very end, or after a NUL) must be found. It also holds every ledger
row and exclusion with one of these causes against its files: one whose file has none of the words fails. Planted defects 725 and
726 are a host that searches past the text and a check that does not look.

**The agents of the test host** (`$262.agent`, `tests/t262/t262_agents.h`) are real ones: each has a thread, a context and a heap of its
own, in the cluster of its pair. What passes between them is the block under a SharedArrayBuffer, a number and strings, kept
outside every heap under one mutex, and no call of the engine is made with it held.

- An agent runs its script and then the pump, until nothing is left that could run. A broadcast is posted to its port as a request;
  its function is then called in a run of its own, so an exception in it is seen, which one that escapes a job is not. `leaving` only ends the waiting for it, because it may still have a promise to settle.
- The main agent of an asynchronous test pumps too, for it may wait for a promise that another agent's notify settles.
- A test with the flag `CanBlockIsFalse` gets a main agent without the right to block. The others may always block.
- `setTimeout` is there for the tests whose helper file wants one, and only for them, so that no other test can come to depend on it.
  Without it the helper would read `Date` in a loop of promises. A timer's function is a run of its own too, and the pump returns to
  the host when the next is due.
- A pair that has done no work for two minutes is ended and is a failure: every thread of it waits for what will not come. So is a pair
  that is not over two minutes after its first agent was started, since an agent may wait in a loop (twenty minutes with the collector
  at every allocation), and one whose agent throws. A script without agents that works for longer is left to finish.

### The built-ins score

`make check-test262-builtins` (`tools/check-test262-builtins.py`) runs the pairs of `test/built-ins/`,
`test/annexB/built-ins/` and `test/harness/` in the same host, per directory. A pair that does not pass is pending for the
story that supplies what it lacks (the catalog's `story` column; `tests/data-test262-builtins-stories.tsv` moves a
sub-directory; a pair that names a global the tables lack is the story of the group that builds that global), and is listed
in `tests/data-test262-builtins-pending.tsv` with that cause. The gate fails on a pair that is not a pass and not listed, on a
listed pair that passes, on a pair pending for another story than the one recorded, on a row that names no pair, on a pair
pending for a story the catalog marks done, and on a directory in no catalog group. A pair that will stay pending has a row
in `tests/data-test262-builtins-exclusions.tsv`, whose reason is one of `edition`, `facility`, `test262-defect` and
`implementation-defined`, with who has to act; "not implemented", "slow" and "flaky" are not reasons.

The score is split in two, and the split is stated here so it is never silent:

- **in every `make test`** (`check-test262-builtins`): the directories of the groups the catalog marks `started` or `done`,
  lazy compile mode, extensions off;
- **at a story's close** (`make check-test262-builtins-whole`): every directory, both compile modes (which must agree), the
  default-on run beside the edition score (each pair that differs is listed with its reason in
  `tests/data-test262-builtins-extension-differences.tsv`) and the collector-torture sample of every fortieth passing pair.

Measured on a 12-thread x86-64 laptop host with a release build, the library and host already built: the per-change part takes
59 s; the whole takes 258 s (lazy 77 s, eager 95 s, default-on 80 s, torture 3 s). If the per-change part passes three minutes
on that class of host, the groups that are not the change's own move to the whole and this list says which.

`make check-edition-properties` confirms the property tables against the 17th edition's text: every property of every
intrinsic of clauses 19 to 28 and B.2 is a row of `tests/data-edition-properties.tsv`, marked built or pending. It fails on an
extra, a missing or a mis-attributed property (role, attributes, `length`, name or owning group). Properties defined only in
prose (the `length` and `name` of `Function.prototype`, of `%ThrowTypeError%`) are not headings and are not in the
inventory; `check-builtins` holds the tables to a fresh realm.

## The clause concordance

ECMA-262 renumbers its clauses between editions, so a clause cited from
memory is a guess. `documentation/clause-concordance.tsv` maps every clause
anchor (`sec-...`) of the 16th edition to the 17th's number (and the reverse),
following `oldids` through renames. `tools/ecma262/make-concordance.py` builds
it from the two editions' `spec.html`, fetched at pinned commits by
`tools/ecma262/fetch.sh` (checked against `tools/ecma262/SHA256SUMS`); `make
check-clauses` rebuilds it and fails a committed copy that differs.

A citation is written `clause 12.9.4`, `clauses 12.9.4 and 12.8` or `clause
B.1.1`, in a comment or in documentation, with the 17th edition's number; the
rule table's clause strings and the `glecma_rule_clause` assertions in the
tests are citations too. `make check-clauses` fails a citation the
concordance does not have as a 17th-edition clause. It checks that the number
exists and not that it names the topic cited, so a citation is still read
against the concordance's title for it. Nothing else is read as a citation.

## Layering on the runtime

**runtime-core** owns the execution context: the fuel, memory and stack
budgets, pause and resume, the requests other threads post, and the guest
stack. ECMAScript calls push frames on that guest stack; a call from script to
script never recurses on the C stack, so a deep recursion in script is a
budget the host set, not a native stack overflow. A budget that runs out
pauses the context, which the host can resume, extend or abandon; script
cannot catch it. Every frame names this engine's descriptor, which is how the
collector, the debugger and a profiler read it without knowing the language.

A call between languages - script calling a WebAssembly export, or a Wasm
import implemented in script - goes through runtime-core's boundary-call
interface, never by one engine reaching into another's frames. A value
crosses as a handle, not a pointer, and an exception crosses as an opaque
foreign exception that keeps its identity.

**runtime-heap** holds every ECMAScript object: ordinary objects, functions,
environments, strings, shapes, and the job and promise records. Collection is
precise: the engine describes each object type's references, and every root
(frame slots, handles, the realm's intrinsics) is reported. Object identity
comes from the heap's stable identities, never from addresses, because a
moving collector changes addresses. `WeakMap`, `WeakSet`, `WeakRef` and
`FinalizationRegistry` are built on the heap's weak cells and ephemerons.

**runtime-jit** comes after the interpreter, as a baseline tier that leaves
for the interpreter (deoptimizes) at any operation it does not compile. The
interpreter is the reference: compiled code must agree with it on results,
fuel, and the frames a debugger or collector sees at every poll.

**runtime-debug** attaches to a paused context through the engine
descriptor. Which wire protocol the engine speaks to developer tools (the
Debug Adapter Protocol the runtime already serves, the Chrome DevTools
Protocol a browser's tools expect, or both) is decided when the debugger is
built.

## The pipeline

1. **Source text.** A script or module arrives as UTF-8 or UTF-16 and is
   kept in that encoding, read as code points through a cursor (see "Source
   text" above). String values are sequences of UTF-16 code units, as the
   specification defines them, including lone surrogates.
2. **Tokenizer and parser.** A hand-written recursive-descent parser over
   the specification's grammar, with its cover grammars (arrow parameters,
   destructuring assignment), automatic semicolon insertion, the regular
   expression/division ambiguity, template literals, and the strict, sloppy
   and module goals. Nesting is bounded by a limit, so hostile input is
   refused rather than exhausting the C stack. Early errors are reported
   before any code runs, with a source location.
3. **Bytecode.** The parser's tree compiles to this library's own bytecode:
   a register or stack machine chosen when the compiler is designed, with a
   poll at every function entry and loop head so that budgets, pauses and
   the debugger have somewhere to stop.
4. **Interpreter.** Executes bytecode on runtime-core frames. It has no inline
   caches: the bytecode reserves a feedback slot at each site that would want
   one (the unit declares each slot's site kind, and the verifier checks every
   feedback operand against it), and the baseline tier fills them and builds
   the caches over object shapes for property access.
5. **Baseline JIT**, as above: a tier above the interpreter, not in this library.

## Seams for the debugger, the host API and the tiers above

Nothing here is a debugger, a host API or a code generator. Each mechanism the later layers need is built to the point
where a stub in the test tree exercises it, and is internal (no public header names it).

**Patches.** An agent holds a patch registry (`src/interp/seam.c`), keyed by unit. A break patch (the instruction at an
offset is replaced by a poll that reports a stop) and a probe patch (the same site, counting) are written into the
agent's own copy of the unit's stream, made the first time a patch is armed, and never into the shared
`unit->bytes`: two agents that run one unit do not see each other's patches, and the shared stream is byte-identical
before, during and after (the tests compare a hash). A privileged unit (a built-in's) refuses a break patch and accepts
a probe patch at every instruction start of its copy. A patch armed at a stop takes effect in a live activation of the
unit, because the frame reads the copy through the registry on every dispatch of an instrumented run.

**Dispatch modes.** A run is normal or instrumented. The instrumented dispatch (`exec_frame_instrumented`) performs a
count action, a step poll or both before each instruction, and gives the normal dispatch's result and fuel. The normal
dispatch is chosen when no action is armed, so a detached run pays nothing: the choice is made at the run's start, and
the loop that executes instructions has no test for the mode.

**Restart.** A frame can be restarted at its function's entry when the function's parameters have not been written. The
compiler records `written_params` for each function: a parameter reached through `with` or a closure is an environment
binding, and writing it is not a slot write. With the attached push path selected, a function that may write its
parameters has its arguments copied to a debugger-owned side stack and restarts from the originals; the same function
pushed before the attach is not restartable (`GLECMA_RESTART_NO_COPY`). The side stack is a root source, is truncated
by frame depth when the frames above are gone and at the end of a run, and costs nothing detached (no copy and equal
fuel, tested). A frame is refused with the reason: not a script frame, a coroutine, below an opaque host frame, or with
frames above it that are not script frames.

**Unit replacement.** A unit record's code unit is replaced with frames of the old unit live and a generator suspended
in it: the live frames keep the old unit (they hold it), and a call after the replacement reaches the new one. No
function object is visited. The record holds a counted reference to its unit, so the old unit lives as long as a frame or a suspended generator holds it.

**The foreign call.** `glecma_interp_push_foreign_call` is the internal entry that the host API's `glecma_call_foreign`
will wrap. Called from inside a boundary of a running context (after the engine's setup), it pushes a script call as a
frame of the other engine's activation, so a stub engine calls this engine through `grcore_boundary_enter` with
`resumable` true, is paused at every poll inside the callee, resumed (also on another thread), and unwound by a limit
the other side cannot catch. This engine's native calling a stub engine's function goes through the same boundary in the
other direction.

**Budget scopes.** A nested run is stopped by its own scope (runtime-core's `grcore_budget_scope_*`) and otherwise draws
on its parent's. An unwind for one scope alone ends when the native that opened the scope closes or unwinds it
(`scope_unwind`), and one the host opened around the whole run ends that in `GRCORE_ERR_LIMIT`, wherever the fuel ran out; a ceiling limit that a native swallowed still unwinds the whole run, and the test of that is a planted
defect.

**The debugger's descriptor.** The engine's descriptor points at `glecma_engine_debug` (`src/engine/debug.c`), which
answers `logical_activation`, `elided_frames`, `blackboxed`, `evaluation_boundary` and `breakable_locations`; the
others are NULL, so runtime-core answers UNSUPPORTED. A logical activation of a generator or async frame is its cell's
stable id, so one activation keeps its id across suspensions; any other frame's is its index in the stack.
`breakable_locations` answers the position rows of the registered source units bound in the current realm, with the
column counted from one. The source registry, the blackbox set and the evaluation-boundary marks are the agent's
(`seam.c`).

## The value word

Every ECMAScript language value, and each of the engine's internal
sentinels, is one 64-bit word on every target (`src/value/value.h`), so a
frame slot, an object slot, an element and an environment slot all hold one
word, and the interpreter, compiled code and a snapshot share one layout.

**The encoding is NaN-boxing with references tagged** (candidate A below),
decided in the engine's second milestone (story 1) by the measurement in
"Choosing the word", and approved by the owner on that measurement. A Number that is not an int32 is its IEEE 754
bit pattern, with every NaN canonicalized to `0x7FF8000000000000`; every
other kind lives in the negative quiet-NaN space, which no canonical double
occupies, with a tag in bits 48 to 63 and a payload in bits 0 to 47:

| Bits 63..48 | Kind | Payload |
| --- | --- | --- |
| below `0xFFF8` | a Number held as a double (NaN only as `0x7FF8...`) | the rest of the bits |
| `0xFFF8` | never a word: it is the NaN some hardware produces, kept out of the tag space so a missed canonicalization cannot forge a tag | |
| `0xFFF9` | a Number held as an int32 | the int32 in bits 0 to 31 |
| `0xFFFA` | undefined, null, false, true, and the sentinels: uninitialized (a binding in its temporal dead zone), hole (an empty element), absent (a result not yet produced) | a code |
| `0xFFFB` | reserved: the spare reference-like tag | none; nothing makes it |
| `0xFFFC` | an object, or an internal heap cell script never sees | the cell's address |
| `0xFFFD` | a String | the cell's address |
| `0xFFFE` | a Symbol | the cell's address |
| `0xFFFF` | a BigInt | the cell's address |

- **Address bits.** The word encodes **48 address bits** on every target: a
  reference's address is its payload, with no shift and no base. That is the
  user address space of x86-64 with four-level paging and of arm64 with
  48-bit virtual addresses, and every address of a 32-bit target. Nothing
  assumes the top byte of a pointer is zero: the engine checks, when it
  attaches, that the heap's address range (which the heap enforces on every
  block it is given) fits in 48 bits, and refuses a heap whose range is wider
  with `GLECMA_ERR_UNSUPPORTED` and the reason `address_range` (see "The
  agent").
- **The codec.** runtime-heap carries a value codec per heap type, per root
  source and per traced slot, so engines with different words share one heap.
  This engine's codec (`glecma_value_codec`) is the reference tag test, one
  mask compare (`word & 0xFFFC000000000000 == 0xFFFC000000000000`: exactly the
  four reference tags pass it), and the decode `address = word &
  0x0000FFFFFFFFFFFF`. Every heap type of the engine and its root source name
  it. A Number or an immediate never passes the tag test, so precise tracing
  never reads one as a reference.
- **The conservative decoder.** The engine descriptor's decoder, which
  runtime-core applies to a frame slot it cannot classify, is the same
  address mask with no tag test. A reference word decodes to its cell; a
  Number may decode to a live address and keep it alive (it is never moved
  then). How often that happens is measured, not asserted.
- **The int32 form.** An integral Number in int32 range other than -0 is
  held under the int32 tag. Which form holds a Number is never observable:
  the one constructor that makes a Number from a double (`glecma_number`)
  chooses the form and canonicalizes NaN, and every operation that could
  tell the forms apart is tested with the form forced on and forced off
  (`glecma_value_set_int32_form`, a test instrument). Number::equal,
  Number::sameValue and Number::sameValueZero (clauses 6.1.6.1.13 to
  6.1.6.1.15) are built on the word.
- **The spare tag** `0xFFFB` is reserved for an immediate the optimizing tier
  may add (a small BigInt, if its measurement asks for one). It lies outside
  both the reference tag test and the Number range, a static assertion keeps
  it there, and nothing makes or reads it.
- **One constructor for every double.** Every place a double reaches the
  engine from outside its own arithmetic (a host's value, a typed array's
  element) goes through `glecma_number`, so no payload can forge a tagged
  word.
- A Number is an IEEE 754 double, and the bits the interpreter computes must
  equal the bits compiled code computes. The library and its tests build with
  `-ffp-contract=off` and never `-ffast-math`, and a gate checks every flag
  set. On 32-bit x86 they build with `-msse2 -mfpmath=sse`, because the x87
  stack computes in 80 bits and rounds a result twice; the Makefile takes the
  flags from the compiler's target, `make check-arch-flags` holds every flag
  set to that, and a build whose `FLT_EVAL_METHOD` says a `double` is computed
  wider does not compile. A 32-bit x86 processor without SSE2 is not supported.
- Host-defined objects (a DOM node, a file handle) are values of the same
  representation with a host-described type, so that a host binding is not a
  second object model.

The word is reached only through the functions of `src/value/value.h`, so a
change of encoding is contained there.

### Choosing the word

Four candidates were considered. D, a two-word value (a tag word and a
payload word), doubles every slot and element and does not fit a one-word
guest slot, and was rejected without measurement. The other three were
measured by one harness, `bench/value_word.c` (`make bench` runs it; `make
test` smoke-runs it), each under the per-type codec: each candidate's
elements store is a heap object of a type that names the candidate's codec,
every store goes through the heap's store entry, and the mark-loop case puts a
second engine's types (lang-tang's low-bit encoding, holding the candidate's
words in slots traced with the candidate's codec) in the same heap.

| | A: NaN-boxing, references tagged | B: NaN-boxing, pointer-favoring | C: low-bit tagging, doubles boxed |
| --- | --- | --- | --- |
| Sketch | as above | a reference is the raw pointer (high sixteen bits zero); int32 and the other immediates in [2^48, 2^49); a double is its bits plus 2^49 | the low four bits tag the word; a reference is an aligned address; an int32 is `(i << 32) | 1`; a double that is not an int32 is a heap box |
| Address bits, 64-bit target | 48 | 48 | 64 (alignment frees the tag bits) |
| Address bits, 32-bit target | 32 | 32 | 32 |
| Store, load and class test, integers | 8.68 ns | 8.81 ns | 8.94 ns |
| ... non-integer doubles | 8.15 ns | 8.55 ns | 43.05 ns, one allocation per value |
| ... references | 8.58 ns | 8.64 ns | 12.11 ns |
| ... mixed (40% integers, 30% doubles, 20% references, 10% undefined) | 17.66 ns | 18.36 ns | 32.44 ns, 0.30 allocations per value |
| Bytes per value in an elements store, non-integer doubles | 8 | 8 | 40 (the word and a 32-byte box) |
| ... mixed | 8 | 8 | 17.6 |
| Collections per million non-integer Number results | 0 | 0 | 122 |
| Mark loop, 100,000 nodes, one engine / two engines in one heap | 6.65 / 7.32 ms (1.10) | 6.81 / 7.31 ms (1.07) | 6.61 / 7.33 ms (1.11) |
| F64 and I32 conversions at frame rebuilds, per 1000 operations of a generated arithmetic workload | none: every location is the word's bits | none | 153 F64 (each a box, so an allocation at a rebuild) and 167 I32, and 16 raw frame-state locations per rebuild that compiled code must carry |
| False retention by the conservative decoder, 1,000,000 doubles of five distributions against 20,000 live cells | 0 of 1,000,000 in each | 0 in each | 0 in each (it boxes doubles; the row counts its int32 words) |

The figures are the best of nine repeats, in ns per value, from one run of
`bench/value_word.c` built by GCC 16.2 at `-O2` (the suite's build image) on a
12-thread x86-64 laptop with 16 GB, shared with other work; the calibration
case of the same run was 1.31 ns per step (spread 12.3%). Every spread was
under 7% except C's non-integer doubles (87%: its collections fall in some
repeats and not others) and B's one-engine mark loop (67%); those two figures
are read as their order, not their value. The doubles of the false-retention
case are drawn from five arithmetic-like distributions (uniform on [0, 1),
prices in hundredths, a normal distribution with a standard deviation of
1000, compound growth, and large integral values); no word of any of them
fell inside a live cell. A figure is scoped to this harness: there is no
interpreter yet, and the measurement is taken again under the real dispatch
loop when the interpreter exists (the third milestone, story 2), which
confirms the choice or reopens it. The choice itself is made and is not
waiting for that.

**Taken again under the real dispatch loop (the third milestone, story 3):
confirmed.** `bench/interp.c` gained a loop whose accumulator is a double
(`sum += 0.5` on a counter that stays an int32), run through the same
dispatch loop as the integer one. Two full runs on a host shared with other
work (load average 6 to 9; calibration 1.22 and 1.37 ns a step): the integer
loop 15.23 and 15.07 ns an instruction, the double loop 15.40 and 14.98. A
Number that is not an int32 costs the dispatch loop what an int32 does and
allocates nothing, which is what the word's choice (A, NaN-boxing with
references tagged) claimed and candidate C could not: every non-integer result
of C is an allocation. The first of the two double figures had a 66% spread
(the run was disturbed); the second, at 7.5%, is the one to read. The figures
are in documentation/benchmarks.md.

What the figures say:

- C pays for every Number that is not an int32: five times the cost of a
  store, load and test, an allocation, five times the memory in an elements
  store, and a collection every eight thousand or so results; and compiled
  code would need F64 and I32 conversions and raw frame-state locations at
  every frame rebuild, which A and B never need. Its one advantage, the whole
  64-bit address, is not needed by any heap the suite's targets give a user
  process.
- A and B differ by a few percent, in A's favor on every population. B's
  free reference load is offset by a class test that has to read the cell for
  the kind of a reference (B has one reference tag), and by the add on every
  double. A's class tests are all on the word.
- The second engine in the heap costs the mark loop 7 to 11% for every
  candidate alike: that is the per-slot codec's cost, not the word's.
- The 32-bit figures are not measured. Every candidate encodes the whole
  32-bit address there, and the engine builds and passes its tests on i686,
  but that gate runs under an emulator, where a time says nothing about the
  target. They need a 32-bit host.

**Decision: A**, which is what the engine is built on, decided in the second
milestone's story 1 and approved by the owner on this measurement. The word is
reached only through `src/value/value.h`, so that the measurement under the
interpreter, if it reopened the choice, would change it at one place.

## The agent

An agent is the engine's per-context state (`src/agent/`), registered on a
runtime-core context under the engine's one static key: cardinality one, no
poll phase, and a destructor that runs in the context's teardown order
(reverse registration order). The key's name is the family `lang-ecmascript
agent ` followed by the build's symbol namespace token, so two builds of the
engine in one process have two keys of one family.

The agent **attaches** to the context's heap. Whoever configured the context
made the heap; the engine never creates or destroys one. Attach registers the
key and the engine's one root source, reads the engine options stored under
the key, and is **refused, not repaired**: a refusal changes nothing (the
registrations, the root sources, the context's metered memory and the heap
are as they were, which a test compares for each reason), and the failure
record's `reason` names it from a fixed list:

| Reason | Result | When |
| --- | --- | --- |
| `argument` | `GLECMA_ERR_INVALID` | A NULL context or output |
| `context_state` | `GLECMA_ERR_INVALID` | The caller does not own the context, or it is running |
| `no_heap` | `GLECMA_ERR_INVALID` | The context has no heap |
| `already_attached` | `GLECMA_ERR_INVALID` | The context already has an agent of this build |
| `another_build` | `GLECMA_ERR_INVALID` | The context already has an agent of another build of this engine (a key of the family with another namespace token) |
| `heap_mode` | `GLECMA_ERR_UNSUPPORTED` | The heap's mode is not the collected mode (an arena's reset would free the agent's tables under it) |
| `address_range` | `GLECMA_ERR_UNSUPPORTED` | The heap's address range is wider than the 48 bits the value word encodes |
| `dependency_version` | `GLECMA_ERR_UNSUPPORTED` | A `free` dependency is another version than the one built against. In the list now; nothing produces it, because the engine checks no dependency version at attach |
| `options` | `GLECMA_ERR_INVALID` | The bytes under the key in the context's options are not this build's engine options |

An attach that runs out of memory is not a refusal: `GLECMA_ERR_LIMIT` with
the limit name `memory` when the context's budget refused it, `GLECMA_ERR_OOM`
when the allocator returned NULL, and in either case nothing is left behind
(a test fails each of attach's allocations in turn).

**The root source.** The agent registers one root source with the context,
naming the engine's codec, and it reports a bounded set: the nine agent root
slots, then every slot of the handle stack. The slots are precise 64-bit slots
the collector may rewrite, and each agent root slot is empty (undefined) until
the part of the engine that fills it exists:

| Slot | Holds |
| --- | --- |
| `realm_table` | the realms |
| `well_known_symbols` | the agent record: a heap object holding the well-known symbols, the registered-symbol table, the atom table and (when objects exist) the per-type root shapes; filled at the first atom or symbol |
| `job_queue` | the jobs |
| `pending_exception` | a thrown value |
| `run_result` | a run's result |
| `persistent_table` | the host's persistent handles |
| `entry_realm` | the realm the run was entered in |
| `kept_alive` | the objects the current job must keep (clause 9.10) |
| `script_exception` | the uncaught exception of the run's script, while the run drains the jobs it left |
| `joining` | the objects whose `Array.prototype.join` is under way, innermost first ("Joining"); undefined outside every join |
| `async_waits` | the jobs, the promises and the buffers of the asynchronous waits that are not settled ("Waiting") |

Every table that grows with the program or with host objects is a heap object
reached from one of these, never a list of root slots, so the set reported
does not grow with what the heap holds: a test finds the same eleven with one
object and with a thousand. Nothing registers a second source and nothing
adds a slot.

## Handle scopes

The handle-scope API is the only way the engine's C code keeps a value
across a GC point. Scopes are entries of one per-agent scope stack; a scope
holds handles, scopes nest, and a scope can return one value to its parent
(`glecma_scope_close_escape`). A handle is **one 64-bit scalar**, passed and
returned by value: a scope serial in bits 16 to 63 and an index in that scope
in bits 0 to 15. Zero is no handle.

- **The serial is checked on every use, in every build.** Serials come from
  one process-wide sequence that never repeats (an agent takes them in blocks
  of 4096), and the open scopes of an agent are sorted by serial, so a handle
  names an open scope only if its serial is one, and its index is below that
  scope's count. A handle whose scope has closed, or that another agent made,
  names no open scope and is refused with `GLECMA_ERR_INVALID` without being
  read. A planted read that skips the check fails the suite in a release
  build.
- **The sequence is bounded**: 2^48 serials in a process on a 64-bit target
  and 2^44 on a 32-bit one. A scope opened past it is refused with
  `GLECMA_ERR_LIMIT` and the limit name `handle_serials`; at a million scopes
  a second that is nine years.
- The handle stack is the context's memory, charged like an allocation: a
  growth the budget refuses is `GLECMA_ERR_LIMIT` naming `memory`, and one the
  allocator refuses is `GLECMA_ERR_OOM`; either changes nothing. The stack may
  move when it grows, which is why a handle is an index and never an address.
- A write to a handle slot inside a run is the heap's inline root-slot store
  (`grheap_store_root_word`), which calls the checked store whenever the heap
  has a barrier to apply; an agent root slot, and every write outside a run,
  goes through the checked store, with no holder.
- **Inside a run the thread's claim is remembered, not asked for again.** The
  run entries (`glecma_agent_entry`, `glecma_agent_pump`) check that the calling
  thread owns the context and keep the agent in a thread-local until they
  return; a context cannot change hands while it runs, so an operation on that
  agent on that thread compares two words. Another thread, another agent, and
  any call outside a run ask the context as before. The same test gates reading
  an object's type from its header (`glecma_type_of`): only inside the run and
  with no instrument of the heap on; otherwise the heap searches for the object,
  so that a stale reference is refused under torture and verify.

## The engine options

Each cap of a running agent is an engine option, stored by the host in the
context's options under the engine's key (`grcore_options_set_keyed`) before
the context is made, through a setter and a getter per option
(`glecma_options_set`, `glecma_options_get`; the engine's own interfaces,
published with the host API). The bytes under the key are opaque and
size-first; an unset option reads back its default, a setter refuses zero
and a value above the option's maximum, and an agent reads the options once,
at attach, so changing them afterwards changes nothing in an agent already
attached. A refusal by a cap is `GLECMA_ERR_LIMIT` with the option's name as
the failure record's limit name (the names are registered, append-only, in
`tools/engine-limit-names.txt`, which `make check-limit-names` checks against
`src/agent/options.def`).

| Option | Bounds | Default | Largest |
| --- | --- | --- | --- |
| `handle_scope_depth` | Nesting of handle scopes in one agent | 256 | 65,536 |
| `handles` | Handles in one scope | 4,096 | 65,535 (the index has sixteen bits) |
| `string_units` | Code units in one string | 2^30 - 1 | 2^31 - 1 (every length is an int32); see "Strings" |
| `bigint_bits` | Bits in one BigInt's magnitude | 2^30 | 2^32; see "BigInt" |
| `object_properties` | Own named properties of one object (elements are not counted) | 2^24 | 2^30; see "Objects and shapes" |
| `elements_length` | The length of one object's element vector | 2^27 | 2^32 - 1 (the array-index range); see "Indexed elements" |
| `sparse_elements` | The entries of one object's element map | 2^24 | 2^30; see "Indexed elements" |
| `watches` | Watches set in one agent, write and read alike | 4,096 | 2^16; see "Watches" |
| `environment_bindings` | Bindings in one environment record (a declarative, function or module record; the global record's declarative part) | 2^20 | 2^23 - 1 (an entry's index shares a word with its flags); see "Environments" |
| `realms` | Live realms in one agent, host-held and collectable alike | 4,096 | 2^20; see "Realms" |
| `call_depth` | Frames on the guest stack at once, the script's own included | 10,000 | 2^24; see "Call depth and guest stack bytes" |
| `guest_stack_bytes` | Bytes the guest stack holds at once, frame headers included | 2^24 | 2^40; see "Call depth and guest stack bytes" |
| `buffer_bytes` | Bytes in one buffer, a resizable one's maximum included | 2^53 - 1 | 2^53 - 1 (the bound of the edition's ToIndex); see "Data blocks" |
| `collection_entries` | Entries in one Map, Set, WeakMap or WeakSet | 2^26 | 2^30 (an index and the capacity above it fit 32 bits); see "Collections" |

Beside the caps, the options carry one value that is not a cap: the hash
seed (`glecma_options_set_hash_seed`, `glecma_options_get_hash_seed`), which
replaces the seed an agent would draw (see "The hash seed"). Unset, an agent
draws its own.

**Measured defaults.** A handle costs one 8-byte slot of the handle stack and
a scope a 16-byte record; opening a scope, making eight handles and reading
each, and closing it takes 112 ns (the `handle-scope-8` case of the benchmark
set). Nothing in the engine nests scopes deeper than its own C call depth,
which the native-stack budget bounds; 256 levels is deeper than the
recursion any engine routine is allowed. At the defaults the whole handle
stack is at most 256 x 4,096 slots, 8 MiB, so the caps bound what a host
that leaks handles into one scope can make an agent hold, and the memory
budget bounds it before that. Both are host-level limits: script never sees
them.

**Review of the defaults (the engine's second milestone).** Every default was
re-derived from the measured sizes of the representation it caps, and none was
changed; the reasoning is kept here so that a later change to a form's size
shows which default it moves. A cap is a typed refusal that arrives before the
host's memory budget does, in a configuration whose budget is large; with a
small budget the budget answers first, with `memory` as the limit name (the
one-operation test tells the allocator, a cap and the budget apart).

- `elements_length`, 2^27 words: a packed vector holds 8 bytes a word, so one
  vector at the cap is 1 GiB, and growing it half-again at a time has the old
  and the new vector alive together, under 2 GiB at the last growth. The cap
  is of the order of the largest array a 64-bit browser engine's dense
  backing store allows, which is the order a program written for one expects
  a dense array to reach; a sparse array (a map) is not bound by it and is
  bound by `sparse_elements`. A dense vector with a larger length is not
  refused for that: its elements go to the map, or the store is refused with
  this cap's name where the form cannot change.
- `sparse_elements`, 2^24: at the 28 bytes an entry measured above, 448 MiB.
- `object_properties`, 2^24: at the 44 bytes a property of the dictionary
  form, 704 MiB; an object that large is in the dictionary form, not the
  shape form, so this is its real cost.
- `string_units`, 2^30 - 1 and `bigint_bits`, 2^30: 1 GiB of Latin-1 or 128
  MiB of limbs; the wide form of the longest string is 2 GiB, which the
  budget refuses before any default context allows it.
- `environment_bindings`, 2^20, `realms`, 4,096 and `watches`, 4,096: the
  counts a program that is not hostile reaches by orders of magnitude fewer;
  each is a bound on a table the engine scans or grows by doubling, not an
  allocation estimate.

These are arithmetic from measured per-element sizes, not a measurement of a
workload: the engine runs no script yet, and the first measurement of a
real program's counts is a milestone-three item (story 2's benchmark set),
which may move a default and would do it here, with the figure.

## The heap, and the rules the engine's code keeps

The engine's objects live in the context's one runtime-heap heap, beside other
engines' types, and its C code is written from the first heap type to the
rules a generational and incremental collector needs, so none of it is
rewritten when the collector becomes one:

- **A value is kept across a GC point only in a handle or a root slot.** An
  allocation is a GC point (the heap's own, its slow path). The engine
  declares any other point through the heap's GC-point entry and never
  collects under a switch of its own; so far its C code has no point but the
  allocation.
- **Every reference store goes through the heap's store entry**, naming the
  holder, an initializing store included (`glecma_store`), and nothing is
  elided. A store is not a GC point: a test sees no GC point of any kind
  counted across stores, handle writes and root writes.
- **Every heap type names the engine's codec**, registers a trace function
  that reports every word it holds, and has snapshot and restore hooks.
- An allocation outside a run that the context's budget and reserve refuse is
  `GLECMA_ERR_LIMIT` with the limit name `memory` (which is no option's name),
  and `grcore_context_memory_refusals` has risen; the heap is unchanged and the
  operation succeeds after the budget is raised. The allocator's NULL is
  `GLECMA_ERR_OOM`. No result is appended for either.

**The slot array** (`src/heap/slots.c`) is the first heap type: a length and
that many value words, every one traced. It is the out-of-line store every
growing table of the object model is built from: a store into it names the
array as holder, and a table grows by `glecma_slots_resize`, which allocates
the new array and then finds the old one again through its handle (the
allocation may have moved it) and copies its words through the store entry.

**The torture gates**, both in `make test-full`, run every suite that makes a heap
(every suite that includes the fixture that stands for the host,
`tests/agent_fixture.h`, itself or through another header of `tests/`;
`tools/torture-suites.sh` lists them) again with the heap's instruments on, under a page
provider of the system's granule, of 16 KiB and of 64 KiB; no constant of the
engine assumes a page size.

- `make test-torture`: a collection at every GC point, a move of every
  unpinned object at every collection, and barrier verify set to abort. The
  moving collector exists only in a runtime-heap built with `RELOCATE=yes`,
  installed into a prefix of its own and named by `RELOCATE_PREFIX`; the gate
  fails without it rather than run unmoved.
- `make test-mark-torture`: a marking step at every GC point, the store
  barrier checked against a stop-the-world mark, with barrier verify off, so a
  store that is right only under stop-the-world is caught by the interleaving
  alone.

Each arm's report lists the GC points seen and acted on by kind
(`tools/check-gc-points.py`) and fails when a kind the engine has
(`tests/data-gc-point-kinds.tsv`) was not acted on, when a kind it does not
list was seen, when a world ran under another granule than its arm, and,
under torture, when the heap loaded does not relocate. A test world that
turns a torture mode on itself reports nothing, so the report counts only what
the arm's mode did. Each was seen to fail
on a planted defect (`tools/planted/`): a local held unrooted across an
allocation, a field written without the barrier, a trace function that omits
a field, and a type that names another engine's codec fail the first; an
initializing store without the barrier fails the second; an arm without
torture, one that ignores its granule, and one that loads the heap that never
moves fail the report.

**Two engines in one heap.** A second, test-only engine (`tests/second_engine.h`)
shares the heap under a low-bit encoding: its pairs hold one of its own words
and one of this engine's (traced with this engine's codec, slot by slot), and
the engine's slot arrays hold references to its pairs. Both torture gates run
over objects of both that reference each other, cycles included.

**What the runtime provides that this rests on**, read from the installed
headers of the runtime-heap and runtime-core versions the engine is built
against:

| Need | Where it is |
| --- | --- |
| A value codec per heap type and per root source, and per traced slot | `GRHEAP_Type.codec` and `GRHEAP_TYPE_INIT_CODEC`, `grheap_trace_word_with` (runtime-heap `type.h`); `GRCORE_RootSource.codec`, `GRCORE_ROOT_SOURCE_INIT_CODEC`, `grcore_root_source_codec`, `grcore_context_set_root_codec` (runtime-core `b/roots.h`) |
| The attach check and the heap's address range | `grheap_attach_check` with `GRHEAP_Attach` and the reasons `GRHEAP_ATTACH_ADDRESS_RANGE` and `GRHEAP_ATTACH_MODE`, `grheap_address_bits`, `grheap_options_set_address_bits` (default 48 on a 64-bit target, 32 on a 32-bit one), enforced on every block taken (`heap.h`, `options.h`) |
| The GC-point entry | `grheap_gc_point` for the kinds the heap does not own, and `grheap_gc_point_counts` for seen and acted counts of every kind (`heap.h`) |
| The interleaved-mark torture | `grheap_options_set_mark_torture`, `GRHEAP_MARK_TORTURE=1` (abort) or `=count`, with `mark_steps`, `mark_cycles` and `mark_violations` in the stats (`options.h`, `heap.h`); an instrument over the stop-the-world collector, alternating insertion and deletion barriers |
| Relocation torture | `relocate.h`, installed by a `RELOCATE=yes` build only; `grheap_relocation_available` in every build |
| Page granules | `GRCORE_PageProvider.page_size`, the granule a provider reports (runtime-core `b/page.h`); the heap's block, card and mark geometry follows it |
| Options by key | `grcore_options_set_keyed`, `grcore_options_get_keyed` (`b/options.h`) |
| Keyed slots, one root source per context | `grcore_context_register`, `grcore_context_slot`, `grcore_context_registration` (`b/context.h`); `grcore_context_add_root_source` (`b/roots.h`) |
| Stable IDs, pins, a limit told from exhaustion | `grheap_id_of` (IDs from 1, never reused), `grheap_pin`, and `GRHEAP_ERR_LIMIT` (the budget refused, the refusal count rose) apart from `GRHEAP_ERR_OOM`, each with nothing changed (`id.h`, `roots.h`, `heap.h`) |
| The hash seed | `grcore_context_seed_draw`, draw 0 of the context's seed (runtime-core `b/seeds.h`) |
| A weak table in one object | `GRHEAP_WEAK_ARRAY` in `GRHEAP_WeakSpec` (`type.h`); `grheap_weak_read_word`, the only read of a weak slot, and `grheap_weak_cleared_next` (`weak.h`); the poison arm, `grheap_options_set_weak_poison` or `GRHEAP_WEAK_POISON=1` (`options.h`) |
| Clearing slots a count is about to drop | `grheap_clear_range(heap, holder, first, bytes)`, a store of the empty word over a run of aligned slots, given as the first slot's address and a length in bytes (`store.h`); barrier-verify fails a slot that left the trace still holding a reference |
| The lifetime hint | `grheap_alloc_with` with `GRHEAP_LIFETIME_LONG`, counted in the stats' `long_lived_allocations` (`heap.h`) |
| An object's hash | `grheap_identity_hash`, from the stable ID, which can be refused (`id.h`) |
| UTF-8 conversion with a rule for an unpaired surrogate | `gcu_utf8_to_utf16_n`, `gcu_utf16_to_utf8_n`, `GCU_Utf_Rule` (`GCU_UTF_REFUSE`, `GCU_UTF_REPLACE`, `GCU_UTF_CARRY`) and `GCU_Utf_Status` (cutil `utf.h`) |
| The allocator table, mutex, threads, the seeded hash | cutil's `allocator.h`, `mutex.h`, `thread.h`, `once.h`, `atomic.h` and the murmur3 hashes of `string.h` |

## Strings

A String is an immutable sequence of UTF-16 code units, lone surrogates and
NUL included (clause 6.1.4), held as a heap cell under the String tag of the
value word (`src/string/`). Its text is a movable heap object, so **no
pointer into it is kept across a GC point**: every operation that allocates
(making a string, concatenation, substring) takes its operands as handles and
finds them again through the handles after its allocation, and the
operations on words (length, code unit, equality, order, hash) never
allocate. A test under relocation sees a string move and keep its units, and
a planted concatenation that copies from an operand found before its
allocation fails `make test-torture`.

**The cell** is a sixteen-byte header and the text: a 32-bit length, an
eight-bit kind, eight bits of flags, a cached 32-bit hash and reserved zero
fields. There are two kinds, the two forms chosen by the measurement
below:

| Kind | Value | Text |
| --- | --- | --- |
| `latin1` | 0 | one byte a code unit: every unit of the string is below 0x100 |
| `utf16` | 1 | sixteen bits a code unit, in host byte order |

A long string made from others may share their text instead of holding its own (see "Shared text"). That is a flag of the
header and not a kind: its units are read as any other's. A string that holds its own text is made in the Latin-1 form exactly when its
units fit: creation scans, a concatenation of two Latin-1 strings is Latin-1,
and a substring of sixteen-bit text whose units fit is narrowed. Which form
holds a string is **never observable**: equality and the code-unit order
compare units, the hash is over units (four to a 64-bit chunk, built by
shifts, so both forms and every byte order give the same value), and a test
instrument (`glecma_string_set_latin1_form`) makes every string in the
sixteen-bit form so that each operation is checked across every pair of
forms. The hash is cached in the header under the agent's hash seed, which
attach reads as draw 0 of the context's seed (runtime-core's seed sequence);
a string restored from a heap image is read as not hashed. A concatenation
with an empty operand gives the other operand, and the whole substring the
string itself; strings are immutable, so the sharing cannot be seen.

**Operations** (the engine's own interfaces; the host API publishes the text
access a host needs): creation from Latin-1 bytes, from UTF-16 code units and
from UTF-8; length; the code unit at an index; copying a range out;
concatenation; substring; equality; the code-unit order of IsLessThan
(clause 7.2.12: by code unit, not code point, and a proper prefix first);
the hash; and conversion to UTF-8. Every one is checked against a reference
model that holds a `std::u16string`, over generated strings with lone
surrogates, NUL and astral pairs, in every pair of forms, under both torture
modes.

**UTF-8 is cutil's.** Conversion in either direction is cutil's
length-delimited pair (`gcu_utf8_to_utf16_n`, `gcu_utf16_to_utf8_n`), with
the caller's rule: `GCU_UTF_REFUSE` refuses ill-formed input (from UTF-8,
`GLECMA_ERR_CORRUPT` with the byte offset of the first refused sequence; to
UTF-8, an unpaired surrogate refused with its index, which is the
well-formed conversion), `GCU_UTF_REPLACE` makes each ill-formed piece
U+FFFD (to UTF-8 this is the specification's lossy rule, the one
`String.prototype.toWellFormed` applies), and `GCU_UTF_CARRY` carries an
unpaired surrogate in its three-byte form (WTF-8), so a string goes to UTF-8
and back unchanged. The engine decodes no multi-byte form itself. ASCII is
copied as it is (it is well-formed under every rule and one unit a byte);
other UTF-8 is converted into a buffer of the context's memory (on the stack
when short) and then scanned for its form; Latin-1 text goes to UTF-8 in
pieces widened on the stack, each converted by cutil, measured first so that
nothing is written unless all of it fits. The scan for the form reads code
units and decodes nothing, so it is the engine's.

**The length cap** is the engine option `string_units` (see "The engine
options"): 2^30 - 1 code units by default, at most 2^31 - 1, so that every
length and index is an int32 and a string's `length` is always a Number in
the int32 form. Every operation whose result would be longer is refused with
`GLECMA_ERR_LIMIT` naming `string_units`, before any of its input is read
(for UTF-8, once cutil has measured it) and with nothing changed; a test
accepts the cap and refuses one past it for every creation and for
concatenation, and at the default refuses a request one past it whose input
lies in a mapping that cannot be read. Script sees the refusal as a
RangeError.

For comparison, the bounds the other engines publish, read from their own
source headers on 2026-11-27 (constants only):

| Engine | Bound, in code units | Where it is stated |
| --- | --- | --- |
| V8 | 2^29 - 24 (536,870,888) with 64-bit pointers, 2^28 - 16 (268,435,440) with 32-bit | `v8::String::kMaxLength`, `include/v8-primitive.h` |
| SpiderMonkey | 2^30 - 2 (1,073,741,822), chosen so the bytes of a NUL-terminated two-byte string fit an `int32_t` | `JS::MaxStringLength`, `js/public/String.h` |
| JavaScriptCore | 2^31 - 1 (2,147,483,647), `INT_MAX` | `JSString::MaxLength`, `Source/JavaScriptCore/runtime/JSString.h` |

2^30 - 1 lies between them: above V8's and SpiderMonkey's, so a program that
runs in either is not refused for its strings' length, and below
JavaScriptCore's, whose bound is the ceiling of a signed 32-bit length.

### Shared text

A program that builds a string a piece at a time, or takes a long one apart from its front, copies the text again at each step if
every string holds its own, and so does work that grows with the square of the text. Two cells beside the plain one prevent
that. A **view** is a string's header, the cell that holds its text, and where in that text it begins. A **buffer** is text with
free units at one or both ends; it is not a string, and only views name it. A view never names a view.

- `substring` of 256 units or more, and of at least an eighth of the text it is taken from, is a view of that text. A shorter one
  is copied, so that a small part does not keep a large text alive: what a view holds is at most eight times its own length.
- A concatenation of 256 units or more whose longer operand was itself built by concatenation, or already ends (or begins) at the
  free units of a buffer, is a view of a buffer. The new units are written beyond the operand's, where no other view reads; the
  first concatenation onto an operand that has no such room copies both into a new buffer with room for as much again (half as much from 2^20
  units). So a loop of `+=` copies each unit a constant number of times on average, whether it adds at the back or at the front.
  A string that is concatenated once gets no slack.

No unit that a view can see is ever written again, so a view is as immutable as any string, and reading one never allocates:
that is the difference from a rope, which must be flattened by the first read, inside an operation that may not be able to
allocate, and whose depth has to be bounded. A view has the form of the text it shares, so a part of sixteen-bit text stays in
that form even when its own units would fit in eight; every string that holds its own text is in the form its units decide. A
string that becomes an atom stays the string it was, a view included. The measurement is in `documentation/benchmarks.md` ("Strings").

### Choosing the representation

Two flat candidates were measured by one harness, `bench/string_repr.c`
(`make bench` runs it; `make test` smoke-runs it), each a heap type with the
same sixteen-byte header and the same hash over code units, so the figures
differ by the representation alone: **F**, flat UTF-16 (every string sixteen
bits a unit), and **D**, the Latin-1/UTF-16 dual above. Ropes and slices are
not flat forms and were not candidates; UTF-8 or WTF-8 with an index was
rejected without measurement, because code-unit indexing is not constant time
there and indexed access is the language's primitive.

The populations are the real-world corpus's identifier names (1,320,966
occurrences, 57,110 distinct, every one ASCII) and string values (string
literals and template parts' cooked values: 109,257 occurrences, 30,104
distinct, of which 89.8% fit in Latin-1 and 89.5% are ASCII, the longest
21,314 units), read with the engine's own tokenizer from all eighteen files,
and generated strings of 8, 64 and 1,024 units, ASCII and with one unit above
U+00FF ("wide").

| | F: flat UTF-16 | D: Latin-1/UTF-16 dual | D/F |
| --- | --- | --- | --- |
| Heap bytes, distinct identifier names | 4,382,056 (76.7 a string) | 3,317,912 (58.1) | 0.76 |
| ... distinct string values | 3,514,584 (116.8) | 2,374,888 (78.9) | 0.68 |
| ... string value occurrences | 8,419,360 (77.1) | 6,551,776 (60.0) | 0.78 |
| ... generated ASCII, 8 / 64 / 1,024 units | 64 / 192 / 2,562 | 48 / 112 / 1,282 | 0.75 / 0.58 / 0.50 |
| Make from UTF-16, identifier names / string values | 32.6 / 41.9 ns | 42.3 / 49.1 ns | 1.30 / 1.17 |
| Make from UTF-8, identifier names / string values | 102.1 / 149.8 ns | 39.3 / 52.3 ns | 0.38 / 0.35 |
| Code unit at an index, names / values | 1.19 / 0.98 ns | 1.23 / 1.02 ns | 1.03 / 1.04 |
| ... generated wide, 8 / 64 / 1,024 units | 1.02 / 0.88 / 0.88 ns | 1.20 / 1.13 / 1.11 ns | 1.18 / 1.28 / 1.26 |
| Hash, per unit, names / values | 0.81 / 0.50 ns | 0.79 / 0.50 ns | 0.98 / 1.00 |
| Equality of equal strings in distinct cells, names / values | 6.37 / 7.86 ns | 4.37 / 5.54 ns | 0.69 / 0.70 |
| ... generated ASCII, 8 / 64 / 1,024 units | 2.68 / 6.04 / 90.3 ns | 3.38 / 3.61 / 38.1 ns | 1.26 / 0.60 / 0.42 |
| Code-unit order of distinct strings, names / values | 6.60 / 5.50 ns | 6.43 / 6.63 ns | 0.97 / 1.21 |
| ... generated ASCII, 8 / 64 units | 2.67 / 2.75 ns | 4.00 / 3.99 ns | 1.50 / 1.45 |
| Concatenation, ASCII + ASCII, 8 / 64 / 1,024 units each | 33.4 / 75.2 / 949 ns | 30.6 / 52.8 / 478 ns | 0.92 / 0.70 / 0.50 |
| ... ASCII + wide | 32.6 / 76.5 / 953 ns | 33.8 / 88.7 / 1,063 ns | 1.04 / 1.16 / 1.12 |
| ... wide + wide | 34.2 / 73.5 / 918 ns | 34.2 / 73.6 / 932 ns | 1.00 / 1.00 / 1.02 |

Heap bytes are the heap's own cell bytes, headers and rounding included. The
times are the best of nine repeats, per string, unit, pair or concatenation,
from one run built by GCC 16.2 at `-O2` (the suite's build image) on a
12-thread x86-64 laptop with 16 GB, shared with other work; the calibration
case of the same run was 1.25 ns per step (spread 10.1%). Several spreads
were above 10% (the 64- and 1,024-unit cases most, up to 54% and one
outlier repeat of 331%), so a ratio near 1 is read as no difference and only
the order of the others is claimed. The figures are scoped to this harness,
whose operations are inlined C over cells already found; the engine's own
operations add a handle's check and the heap's type test to each.

What the figures say:

- D holds the corpus's strings in 22 to 32% less heap and long ASCII in
  half, which is what the dual form is for; every identifier of the corpus
  is ASCII.
- Making a string from UTF-8, which is how source text and a host's text
  arrive, is 2.6 to 2.9 times faster under D, because ASCII is copied and not
  converted. Making one from UTF-16 is 17 to 30% slower, the cost of the scan
  that chooses the form.
- Reading a Latin-1 string costs what reading UTF-16 does; the sixteen-bit
  arm pays a branch on the kind, about 20% on a unit read in a loop.
  Equality and concatenation of Latin-1 strings move half the bytes and are
  up to twice as fast; mixing the forms costs a widening copy, at most 16%.
- The code-unit order of short Latin-1 strings is slower under D (a call of
  `memcmp` against an inlined loop that stops at the first unit); it is no
  slower over the corpus's names.

**Decision: D**, which is what the engine is built on, approved by the owner
on this measurement. The forms are invisible above `src/string/str.h`.

## Atoms, symbols, BigInt and property keys

**The agent record.** The `well_known_symbols` root slot names one heap
object, the agent record (`src/key/atom.c`), made at the first atom or
symbol an agent needs. It holds the thirteen well-known symbols, the atom
table and its hash index, the registered-symbol table and its index, and
the per-type root shapes (see "Objects and shapes"). Every one of its words
is traced, and nothing else is a root: a test interns a million names and
finds the root source still reporting six agent slots. The record, both
tables and both indexes are allocated with the heap's long-lifetime hint
(`grheap_alloc_with`, `GRHEAP_LIFETIME_LONG`), as is every atom's string;
a test reads the heap's `long_lived_allocations` rise.

### Atoms

An atom is the one string an agent holds for a sequence of code units: equal
units, whatever they were made from (Latin-1, UTF-16 or an existing string)
and in whichever form, give the same atom, so two property names are the
same key exactly when their words are equal. A string with no atom yet
becomes the atom itself (strings are immutable, so nothing can tell it from
a copy); interning an atom gives itself. The `string_units` cap applies to a
name interned from units, and not to the engine's own names (the well-known
symbols' descriptions), which exist under any cap.

**The atom table is one weak array of the heap**, not one weak cell per
atom: a heap object whose payload after an eight-byte header is a run of
slots, each holding an atom's word or 0 (`GRHEAP_WEAK_ARRAY`, `encoded`).
The collector clears a slot whose atom nothing else reaches, so a name the
program no longer uses is collected; a test drops a hundred atoms, collects,
and counts them gone. Slots are filled in order and not reused until the
table is built again, which happens when every slot is filled: the live
atoms are copied in their order into half as many slots again (sixteen at
least), so a table just built is two thirds full. The copy reads each slot
through the weak-read entry and writes it through the store entry, never as
a block. Beside the table is a **hash index**, a separate plain-data object
(a weak array's slots must run to the end of its payload) of twice as many
eight-byte buckets as the table has slots, each a slot number and that
slot's hash, probed linearly from the bucket the hash's high bits choose; a
probe reads a slot only when the bucket's hash matches, and passes over a
slot a collection cleared. A name made again takes the index entry of a
cleared slot with its hash, where there is one, so that a name whose atom
dies and is made over and over does not lengthen its bucket's walk.
**The count of live atoms comes from the heap's
cleared report**: the array's `cleared` function is called after each
collection that cleared a slot, with the heap and the payload, and walks
`grheap_weak_cleared_next` to take one from the table's count for each slot
reported. Sizing a rebuild, and the statistics, read that count instead of
reading every slot, so counting the live atoms is constant time however many
the table holds. A cleared slot is still found by the read that would have
read it, and a rebuild counts the atoms it copies and sets the count to that,
so the two cannot drift apart past one rebuild; a test checks after each
collection that the count equals the slots counted one by one through the
weak-read entry, and a planted defect that drops the report (202) fails it.
An image the heap restores is the one place the count can be high, since a
restore does not replay the clears; the first rebuild after it makes the
count exact, and the first engine image (M6) is where that is checked.
Measured (`benchmarks.md`, "The cleared report"), counting a million live
atoms went from 34.7 ms to a field read, and the report adds nothing to a
collection that the run's noise can show (52 to 95 ns per cleared atom
before and after); the count is eight bytes in the table's header.

**Every read of a slot is the heap's weak-read entry**
(`grheap_weak_read_word`), never a plain load: a heap may keep a weak slot
in another form than the word, and the heap's poison arm does exactly that,
keeping every slot XORed with a mask only the weak-read entry removes.
`make test-weak-poison` (part of `make test-full`) runs every heap-making suite
with the arm on and the heap's verify aborting, and a planted lookup that
loads a slot directly fails it.

**The atom table.** Its cost per entry, measured by `bench/atom_table.c`
(GCC 16.2 at `-O2` in the suite's build image, on a 12-thread x86-64 laptop
shared with other work; calibration 1.62 ns per step), with N short names
held:

| N | Table and index, bytes per atom (just built / full) | One weak cell per atom, bytes per atom | Collection time per atom over the names alone: table / cells |
| --- | --- | --- | --- |
| 1,000 | 29.2 / 24.1 | 40.2 | +7.0 ns / +19.1 ns |
| 64,000 | 26.5 / 24.0 | 40.0 | +10.4 ns / +36.1 ns |
| 1,000,000 | 29.0 / 24.0 | 40.0 | +15.1 ns / +50.9 ns |

The weak array's own cost is its eight-byte slot (twelve bytes per atom
just after a build); the rest is the index, sixteen bytes per slot. One weak
cell per atom costs a 32-byte cell and the eight-byte reference a table of
them holds, and it needs the same index besides, so the array is the smaller
by about 30 bytes an atom, and a collection judges its slots three times
faster. The collection times are the heap's work and are scoped to the
runtime-heap version the engine is built against; they are the best of nine
repeats.

### The hash seed

Every hash the engine keys a table by (a string's, a symbol's, a BigInt's,
an index key's, an object's) is taken under the agent's hash seed. The seed
is **draw 0 of the context's seed** (`grcore_context_seed_draw`), so two
agents of one group hash the same name differently and a group given a fixed
master seed hashes the same on every run and every target (a test pins the
seed and one hash). A host that stores a seed in the engine options
(`glecma_options_set_hash_seed`) replaces the draw, zero included. Nothing
else feeds it: no clock, no callback for entropy.

**The rehash** (`glecma_agent_rehash`) builds every index again under a new
seed. It allocates the new indexes first, so a refusal changes nothing, and
then commits the seed and a new **hash epoch**: a string caches its hash with
the epoch it was taken under and takes it again when the epoch has moved on.
Epochs are never reused; past 2^32 - 1 a rehash is refused with
`GLECMA_ERR_LIMIT` naming `hash_epochs`. Nothing a program can observe
depends on the seed: a test rehashes a table of six hundred atoms and a
hundred registered symbols under three seeds and finds every name's atom,
every key's symbol and each table's order as they were. A set of names
chosen to share a bucket under one seed shares few under another.

### Symbols

A symbol is a heap cell under the Symbol tag: its description (a string or
undefined) and a serial, from a per-agent sequence that is never reused, from
which its hash is made (an address is never hashed; past 2^64 - 1 serials a
new symbol is refused, naming `symbol_serials`). `glecma_symbol_new` makes a
new symbol whatever its description. **The well-known symbols** are the
thirteen of the pinned edition's table (clause 6.1.5.1), from
`Symbol.asyncIterator` to `Symbol.unscopables`, listed in
`src/key/wellknown.def`: one each for the agent's life, each described by an
atom, none registered. **The registered-symbol table** (`Symbol.for`, clause
20.4.2.2) is a slot array of the registered symbols, in the order they were
registered, held strongly (a registered symbol can be made again from its
key, so collecting it would be observable), with a hash index of its keys'
hashes: a key is matched by its code units, never by its string's identity.
KeyForSymbol (clause 20.4.5.1) gives the key back. CanBeHeldWeakly (clause
9.13) is true of an object and of a symbol that is not registered.

### Property keys

A property key is one of three word shapes, canonicalized once, when the key
is made (`src/key/key.c`), so that two ways to the same property reach the
same word and a lookup compares words:

- **An integer index**, 0 to 2^53 - 1: the canonical decimal string of such
  an integer (CanonicalNumericIndexString, clause 7.1.21, restricted to the
  non-negative integers), held as the integer's bits as a double. Those order
  as the integers do, so whether a key is an index, and whether it is an
  array index (0 to 2^32 - 2, clause 6.1.7), is one comparison each. "01",
  "-0", "1.0", "1e3", " 1" and "9007199254740992" are not indices; they are
  names.
- **An atom**: every other string.
- **A symbol**: itself.

Keys come from strings, symbols and integers (`glecma_key_from_uint64` and
`glecma_key_from_int64`; a negative integer, or one past 2^53 - 1, is the
atom of its decimal digits). A Number that is not an integer becomes a key
through ToString, which the Number built-ins bring; the engine takes no math
dependency for it now. The ordering OrdinaryOwnPropertyKeys gives (clause
10.1.11.1) is array indices ascending, then strings in creation order (an
integer index above the array-index range among them, as a string), then
symbols in creation order; the object model keeps it.

### BigInt

A BigInt is a heap cell under the BigInt tag holding a sign and a magnitude
of **32-bit limbs on every target**, least significant first
(`src/bigint/`): an eight-byte header (the limb count and the sign) and the
limbs. The form is **canonical**: no high zero limb and no negative zero, so
equal values have one form whatever they were made from, and equality
(BigInt::equal, clause 6.1.6.2.13), order (BigInt::lessThan, clause
6.1.6.2.12) and the hash are by value.

The limbs are the integer arithmetic's own form. The suite's arithmetic
(`GMATH_Int` in libs/math) takes caller-owned 32-bit limbs, sign and
magnitude, least significant first, canonical; so the limbs in a cell are an
operand it reads, and its result is copied into a cell, with no conversion
of width or order on either side. The width is the same on every target so
that a BigInt's cell, its hash and an image of it do not depend on the
target's word. The arithmetic still reads and writes a BigInt only through
`glecma_bigint_read_limbs` and `glecma_bigint_from_limbs`. A test checks
every operation against a 128-bit reference, and one that a 64-bit value is
two limbs read back least significant first.

**The `bigint_bits` option** caps a magnitude's bit length: 2^30 bits (128
MiB) by default, at most 2^32. A request past it is refused with
`GLECMA_ERR_LIMIT` naming `bigint_bits`, having read only the limbs above its
highest non-zero one (a test passes 2^25 + 1 limbs whose every limb but the
top is unreadable memory). At the largest cap a magnitude is 2^27 limbs,
which the header's 32-bit count holds. The default sits with the other engines' published
bounds, read from their constants on 2026-12-09 (no implementation read):

| Engine | Constant | Largest BigInt |
| --- | --- | --- |
| V8 | `BigInt::kMaxLengthBits` = 2^30 (`src/objects/bigint.h`) | 2^30 - 64 bits on a 64-bit target |
| SpiderMonkey | `BigInt::MaxBitLength` = 2^20 (`js/src/vm/BigIntType.h`) | 1,048,576 bits |
| JavaScriptCore | `JSBigInt::maxLengthBits` = 2^20 (`Source/JavaScriptCore/runtime/JSBigInt.h`) | 1,048,576 bits |

### Value identities and the value hash

SameValue (clause 7.2.9), SameValueZero (clause 7.2.10) and IsStrictlyEqual
(clause 7.2.14) are defined over every kind of value (`src/value/equal.c`):
a Number by the clause's rule for NaN and the zeros, in either of its forms;
a String by its code units; a BigInt by its value; a Symbol, an Object and
the rest by their words (SameValueNonNumber, clause 7.2.11). A test checks
the three over a table of every kind of value.

**The value hash** agrees with SameValueZero: two values it calls the same
hash equally (both zeros, every NaN, both forms of a Number, equal strings in
distinct cells, equal BigInts). An object is hashed by the heap's stable ID
(`grheap_identity_hash`), never by its address, and issuing an ID can be
refused, so the hash returns a result: `GLECMA_ERR_LIMIT` naming `memory` or
`GLECMA_ERR_OOM` when the ID cannot be issued, with no hash written. A test
refuses each allocation of the ID's issue in turn.

### Images

The record, the tables, symbols and BigInts hold no host pointer, so their
snapshot and restore hooks write and read nothing. The atom table is written
as weak by the heap itself, a slot whose atom the image does not hold being
written cleared; a string's atom flag travels with the string. A restore that
keeps the stored seed reads the indexes as they are, and one that draws a
new seed rehashes. A BigInt's limbs are written in the host's order now; the
fixed-order image form is the image format's, as the string text's is.

## Objects and shapes

Ordinary objects (clause 10.1) live in `src/object/` (internal): the object,
its shape, the storage of its named properties in two forms, the transition
tables that let objects with the same history share a shape, and three
things later tiers rest on that are built into the shape now: validity cells,
two watch bits, and the lazy data slot. Indexed elements have their own
layer (the object's `elements` word; see "Indexed elements"): an
integer-index key below 2^32 - 1 is an element, and any other key is a named
property.

**The layouts.** An object is four traced words (its shape, its named-slot
store or dictionary, its elements, its prototype info), two counts, and its
inline slots. Static assertions hold the offsets of the shape, the named
store, the element store, the inline slots and the named store's words, which
a guard compiled against them relies on. A shape is five traced words (parent, prototype, the key of
the transition that made it, its transition table, its property table) and
six plain ones (the object type's ordinal, the property count, the flags,
how it was made, the transition's entry info, one spare): 96 bytes on
the heap. Property i of an object whose shape is not a dictionary's is in
slot i, inline when i is below the object's inline capacity
(`GLECMA_OBJECT_INLINE_SLOTS`, 4, fixed when it is made), otherwise in the
out-of-line named store. An entry's attributes, its kind (data, accessor,
lazy), its watch bits and, for a lazy slot, its materializer's id share one
32-bit info word. An accessor property is one slot holding an accessor pair
(a small heap object with the getter and setter, 48 bytes), so a
property is always one slot and slot i is always property i.

**Where the prototype lives** was measured before the shape was built
(`tools/measure-shape-placement.py`): the transition rules simulated over
seven generated workloads, counting the shapes each placement makes and the
bytes it costs (a shape against a word in every object).

| Workload | Objects | Shapes, in the shape | Shapes, in the object | Bytes, in the shape less in the object |
| --- | --- | --- | --- | --- |
| class instances | 10,050 | 277 | 264 | -79,152 |
| object literals | 10,000 | 168 | 167 | -79,904 |
| per-call prototypes | 6,000 | 4,004 | 6 | +335,808 |
| `Object.create`, shared prototypes | 5,020 | 13 | 7 | -39,584 |
| prototype set after building | 2,010 | 10 | 7 | -15,792 |
| objects used as maps | 200 | 130 | 129 | -1,504 |
| generated operation sequences | 4,963 | 2,080 | 621 | +100,360 |

In the shape, the typical workloads (class instances, object literals,
`Object.create` with shared prototypes) make about as many shapes as in the
object and save the eight-byte word in every object; a shape check is then
also a prototype check, which is what an inline cache wants. The case it
loses is a prototype made per call (a constructor's fresh prototype each
time), which makes a shape per prototype: 4,004 against 6 shapes, 336 KB
more for 6,000 objects. The prototype is in the shape. An object made with a
prototype starts at that prototype's initial shape, kept in the prototype's
info, so objects made from one prototype share their shapes; a prototype
change is a transition labelled with the new prototype.

**Shapes are immutable once shared.** A change to an object moves it to
another shape by a transition; nothing writes a shape another object may
have. The one shape changed in place is a dictionary's, which belongs to one
object. A transition is found in the parent's transition table by the
child's own label (how it was made, its key, its entry info or its
prototype), compared as words, so no table is keyed by a shape's address.
Shapes along one chain of additions share one property table: a shape that
adds a property appends to its parent's table in place when the parent is
the table's newest shape and the table has room, so n additions cost one
table of n entries. Entries [0, n) of a table are never rewritten, so every
shape of n properties naming it reads the same n. A table of nine or more
entries has a hash index under the agent's hash epoch, rebuilt in place at
the next lookup after a rehash (plain data, no allocation), so a new seed
reaches every shape without a list of them.

**The transition table** is a weak array of the heap (`GRHEAP_WEAK_ARRAY`):
a parent holds its children weakly, a child its parent strongly, so a shape
no object and no child reaches is collected and its slot cleared, and a
million objects each with a key of its own leave the heap bounded (a test
makes them). Every read of a slot is the weak-read entry
(`grheap_weak_read_word`); the poison gate catches a plain load (planted
defect 186). Slots are filled in order, and a full table is built again with
its live children only, at twice their number, never more than the fan-out
threshold. The number of live children comes from the heap's cleared
report, as the atom table's does: the table's `cleared` function takes one
from its count for each slot a collection cleared, so the fan-out check on
every new transition and the size of a rebuild are constant time rather than
a read of every slot. A test checks after each collection that the count
equals the children counted through the weak-read entry, and a planted
defect that drops the report (203) fails it. The weak list of cell
dependents is the same object and keeps its count the same way. Measured by `bench/object_shapes.c` (`benchmarks.md`), the
table costs 8 bytes per live child against 40 for one weak cell per child
held in a slot array, and adds 12 to 22 ns per child to a collection against
29 to 75 ns for the cells.

**The two forms.** An object leaves the shape form for the dictionary form,
an insertion-ordered hash table of (key, value) pairs and info words owned by
the object with a dictionary shape of its own, when it would have more
properties than `dictionary_properties` (128), when its shape already has
`transition_fanout` (64) live children and a new transition is wanted, or
when a property other than the last one added is deleted. Deleting the last
property added takes the object back to its parent shape. The thresholds are
per agent and settable by a test (`glecma_agent_set_shape_thresholds`), and
the differential runs every sequence under the defaults, with every object a
dictionary, with a dictionary past three properties, with a fan-out of one,
with no and with eight inline slots, with every element in a map, and with
vectors to 1,024 elements; under each it checks that every element form the
setting allows was reached. Measured, an object in the
dictionary form costs 2.75 to 3.7 times the bytes per property of one in the
shape form whose shape it shares with others (44 against 16 bytes at sixteen
properties).

**A reference leaves the traced set only through a store.** Every count a
trace function reads (an object's inline slots in use, the named store's
`used`, a dictionary's entries) falls only after the slots it drops were
cleared through `grheap_clear_range`; a deleted dictionary entry in the
middle is marked deleted in its info (a key word cannot mark it: the word of
the index key 0 is 0) and its two words cleared. Barrier-verify, which the
torture gate runs aborting, fails a slot that fell out of the trace still
holding its last value (planted defects 187 and 188). No type yet traces a
byte range (`trace_range`); the heap then traces the whole object, which is
correct and costs a large dictionary its whole table at a remembered store.

**Object types and root shapes.** An object type is registered by its
identity (a registry id and generation, a name, a version), the ordinary
object being type 0; each type has a root shape of its own, made on first
use and kept in the agent record's `root_shapes` word, a slot array by type
ordinal. A shape carries its type's ordinal, so no two types share a shape
(planted defect 197).

**Validity cells** (`object/cells.def`). A cell is a small heap object with a
valid bit; it is never made valid again. The prototype-chain cell of an
object stands for "nothing on the chain from this object upward has changed
in a way a lookup through it could see". It is kept in the object's
prototype info and registered with every object above it, in a weak list of
dependents, so a cell nobody holds is collected. A change to an object
invalidates its own cell and every cell registered with it: exactly the
cells at and below the change. Each row of `cells.def` is a store that
invalidates a cell (a property added, deleted or reconfigured, which
includes an integrity level that changes an attribute; a prototype changed;
the dictionary form entered; a watch bit changed) and the test that performs
it. A value written, an extension prevented and a lazy value made change
nothing a lookup through the object can see, and invalidate nothing: the
holder's shape still changes for the last two, so a location record naming
it is no longer valid. Each invalidation is
reported, once per cell, to the agent's internal hook (`invalidated`, plain C,
no script; the tests are its only recipient), and counted per store. The cells
suite performs each prototype-chain store, by each operation that makes it, at
each position of a chain of four. A test that a row names fails when that run
of it did not perform the row's store, a filtered run included, and the suite
fails when a row names a test it does not hold. No cell is given for a chain
with a dictionary or a watched shape on it.

**The watch bits.** A key's entry carries two bits, write and read, and a
shape carries their union in the flags word every access reads. Setting a
key's bits is a transition, so other objects with the shape are untouched.
No location record is issued for a watched shape, and both fast paths decline
one even when handed a record that names it exactly (planted defects 190 and
191). Setting and clearing a watch, the agent's table of them and the hook a
watched access reaches are in "Watches", under "Internal methods and the call
seam".

**The location record.** A lookup returns where it found a property: the
holder (the object or one on its chain), the holder's shape at the lookup,
the slot, its attributes and kind. A record is issued only for what a cache
may keep: never for a dictionary holder, a watched shape, or a lazy slot not
yet made. It is valid exactly while the holder has the shape it names, and
the fast load and store go through it with no lookup.

**The fast paths of [[Get]], [[Set]] and [[HasProperty]].** The C entries and
the Ordinary methods of the table first try an answer that needs no handle
(`glecma_object_fast_get`, `_has`, `_set`), and take the clauses' steps from
the first when that declines. The dispatchers of [[Get]], [[Set]] and
[[HasProperty]] try it too, when the object's own entry is the Ordinary one, so
that such a call checks its arguments and prepares its outcome once. Nothing was done by then: the walk reads storage
only, with no allocation, no GC point and no effect. The read walk goes up the
chain while each object answers [[GetOwnProperty]] and [[GetPrototypeOf]] the
Ordinary way and each parent's [[Get]] or [[HasProperty]] is the Ordinary one,
and ends at a data property or at the chain's end; the write is only an
existing own writable data property of the receiver, and makes the global
binding report that store makes. It declines:

| Condition | Planted |
| --- | --- |
| A shape with either watch bit | 241 (read walk), 242 (store) |
| A watched element (its entry's bit; the shape carries none) | 252, 253, 254 |
| An accessor, or a lazy slot not yet made ([[HasProperty]] takes both) | 243, 256 |
| A property that is not writable, or a receiver other than the object | 244, 245 |
| An object asked with its own [[GetOwnProperty]] or [[GetPrototypeOf]] | 247, 251, 255 |
| A receiver with its own [[DefineOwnProperty]], but for an index that an array has: for that one ArrayDefineOwnProperty is the Ordinary store | 248 |
| A parent with its own [[Get]] or [[HasProperty]] | 249, 250 |

Planted 246 drops the store's binding report, and 257 to 259 let a dispatcher
answer for an object whose own [[Get]], [[Set]] or [[HasProperty]] is not the
Ordinary one. A thread that does not own the
agent takes the slow path, which refuses it. An operation answered this way
opens no scope, so the `handle_scope_depth` and `handles` caps refuse it only
where it makes a handle (the C `get`'s result). `testFastpath` runs each
condition with the fast paths on and with them switched off
(`glecma_agent_set_slow_paths_only`) and compares what each operation answers
and leaves behind.

**Lazy data slots** (`object/materializers.def`). A lazy slot holds an
argument word and names a registered materializer by id (never by address,
so an image can name it): engine C code that runs no script and makes the
value on first touch, wherever the clauses read the property
([[GetOwnProperty]], a get or set reaching it, a define of it). The property
then becomes the data property it stood for, by a transition. A refusal
leaves the slot lazy and the object as it was (planted defect 195). Until
made, the slot is found but issues no record. A test reads a lazy object and
a plain one through every reflection path and finds no difference; the
differential's model has the plain data property. Two materializers are
**live** (a sloppy function's `caller` and `arguments`): each is given the
object, its value is written into the slot for the read at hand, and the
property stays lazy, so the next read asks again; a define that validation
lets through changes nothing in it. The value last read stays reachable from
the function until the next read.

**The `object_properties` option** caps the own named properties of one
object (its elements have caps of their own, below):
2^24 by default, 2^30 at most (a dictionary's buckets, twice its entries,
fit 32 bits). An object at the default cap holds at least 448 MiB of
dictionary (28 bytes an entry: the key and value words, an info word, two
4-byte buckets), so on most hosts the memory budget refuses first; it is a
host-level limit, as the handle caps are. A define, a set or a lazy define
past it is `GLECMA_ERR_LIMIT` naming `object_properties`, with nothing
changed.

**Images.** Nothing of the object model holds a host pointer (a type is an
ordinal, a materializer an id), so every new type's snapshot and restore
hooks write and read nothing; the transition tables and the cell dependents
are weak arrays, written weak by the heap itself.

## Indexed elements

An object's properties whose keys are array indices (0 to 2^32 - 2) are its
**elements**, and they are kept apart from its named properties, in an
element store the object names (`src/object/elements.c`). An integer index of
2^32 - 1 or more (2^53 - 1, say) is not an array index and is a named
property like any string. `[[OwnPropertyKeys]]` lists the elements first,
ascending, then the strings and the symbols in creation order, as the
clauses order them; the differential's keys include 2^32 - 2, 2^32 - 1 and
2^53 - 1 so that the boundary is compared under every threshold setting.

**The forms.** The store is in one of four forms, read from its first 32-bit
word, which is at offset 0 of every store so that one load tells a guard the
form:

| Form | When | Store |
| --- | --- | --- |
| None | No element | No store: the object's field is undefined |
| Packed | Indices 0 to n - 1 all present, all plain (writable, enumerable, configurable data) | A vector: form, length, capacity, count, then the value words |
| Holey | A vector with an absent index below its length | As packed, an absent entry holding the hole sentinel. Never packed again |
| Sparse | An index far past the end, or any element that is not plain (other attributes, an accessor, a lazy value, a watch bit) | A map: the object model's insertion-ordered dictionary, keyed by index keys, holding each element's value and info word; indices listed ascending by a sort |

Values 4 to 7 of the form are reserved for the unboxed int32 and double kinds
(packed and holey each), which nothing makes: the layer has no unboxed kind,
and a static assertion keeps the four forms above below them (planted 208
gives a form a reserved value and fails the build). A hole is absent: a get
passes it to the prototype, `[[GetOwnProperty]]` finds nothing, and a
present element holding undefined is a different thing, which a test shows.

**The going-sparse rule.** A plain element stays in a vector while the
vector's length would be at most `max(dense_min, sparse_ratio x population)`
(16 and 4 by default, per agent, settable by a test); otherwise the store
becomes a map. A map of plain elements becomes a vector again when its count
reaches a power of two of at least 8 and its length is at most half that
bound, so a store does not move back and forth at the edge. A vector grows
by half again (at least 4 words, at most the cap). The rule is what bounds
the memory an element costs whatever its index: a store at 2^32 - 2 on an
empty object allocates a map of four entries, not a vector of four billion
words, and a test asserts it in bytes allocated. A second test stores 20,000
elements at random indices (dense from 0, spread over the whole range, and
at four and eight indices per element, and with every element in a map) and
asserts every single store allocates at most 64 bytes per element present
plus a fixed header, and that what is kept after a collection is at most 64
bytes per element.

**One layer.** The element store is read and written by
`src/object/elements.c` alone: the forms, the going-sparse rule, the caps,
the masking and the clearing below are right only if every access goes
through it, and a second path (a fast read in the object model, a builtin
walking a vector) would skip them with no test of the layer failing. `make
check-elements` (in `make test`) fails any other source under `src/`,
`include/` or `bench/` that names the object's element field, takes its
offset, or names a store's structure or heap type; planted 204, a fast path
in the object model that reads the field directly, fails it. The gate fails
on an empty population and when the layer itself no longer names the field
(the pattern having drifted). The interpreter, the built-ins, the snapshot
hooks and the serializer will go through the layer too.

**Index masking.** Every helper of the layer that checks an index against a
bound (get, write, add, remove, truncate, and the map's entry index) masks
the index after the check with `grcore_index_masked`, so that a check the
processor mispredicts cannot read or write past the store. The policy is
runtime-core's, per context (`grcore_options_set_index_masking`, on by
default, fixed when the context is made); an agent reads it once at attach
(`grcore_context_index_masking`). It is not an option of the engine. The
masking does not make a context or a realm a side-channel boundary. A test
runs every helper's check and mask through `glecma_elements_probe` in two
contexts of one group that differ only in the switch: past the bound the
index is 0 with the policy on and itself with it off, and within it the same
in both. Planted 205, a get helper that checks the bound and returns the
index unmasked, fails it. The cost is a case of `bench/elements.c`, below.

**Shrinking.** Removing an element and truncating the elements clear the
vacated slots through the heap's range-clear entry (`grheap_clear_range`)
before the length falls, so a reference leaves the traced set through a
store. Removing the last element of a vector shortens it past the holes
below it; removing one in the middle leaves a hole. Neither allocates: a
vector is never shrunk on a delete, and the store goes when the count
reaches zero. The truncate primitive, `glecma_elements_truncate(object,
length)`, is what an array's `length` uses: it removes every element at
the new length and above, highest first, and stops at the first that is not
configurable, giving the length it stopped at (one past that element), as
ArraySetLength does. Planted 206, a truncation that lowers the length without
clearing, fails the heap's barrier-verify under the torture arm. A map that
loses at most 16 indices (`glecma_elements_truncate_few`) is asked for each of
them and not walked, so that `pop` of a sparse array does not read the whole
map (planted 580).

**Walks and runs.** The methods of `Array` reach elements in bulk through four
entries of the layer. `glecma_elements_seek` answers the nearest index that is
present from either end; over a map a walk keeps the sorted list of its indices,
so that a whole walk sorts once, and sorts again only when elements were added
ahead of it. `glecma_elements_overwrite_run` and `glecma_elements_append_run`
write a run of plain elements of a vector, from another vector or of one value,
in the order the steps of the edition would. "Array" says where they may stand
for those steps.

**Prototype cells.** The `no_indexed_prototype` cell (`cells.def`) stands
for "no object on this chain has an element", what an array's fast paths
will check of `Array.prototype` and `Object.prototype`. It is kept in each
object's prototype info and registered with every object of the chain, as
the prototype-chain cell is, and an element added to any of them invalidates
it: by a define, by a set, or by a lazy define, each a row of `cells.def`
with its test (planted 207 adds an element and invalidates nothing). An
element changed or removed does not invalidate it, and no element change
invalidates a prototype-chain cell, which stands for named lookups. An
element is found by a lookup but never issued a location record.

**Integrity levels.** Sealing or freezing an object with elements moves a
vector to a map first (the map's entries carry the attributes) and then
takes the shape's step; the allocation comes before either change, so a
refusal changes nothing.

**The `elements_length` option** caps the length of one object's vector:
2^27 by default, 2^32 - 1 at most (the array-index range ends at 2^32 - 2).
A plain store the going-sparse rule would keep in a vector, but past the
cap, is `GLECMA_ERR_LIMIT` naming `elements_length` with nothing changed; a
store the rule sends to a map is not the vector's to refuse. **The
`sparse_elements` option** caps the entries of one object's map: 2^24 by
default, 2^30 at most (the dictionary's buckets fit 32 bits). A store past
it is `GLECMA_ERR_LIMIT` naming `sparse_elements`. Tests set each cap,
accept a store at it and refuse one past it, through a define, a set and a
lazy define; planted 209 and 210 check each cap one past its value.

**A refusal changes nothing.** Every allocation an element store makes (a
vector grown, a vector made a map, a map grown, a vector sealed) comes before
any change, and a test refuses each by the memory budget and finds the form,
the count, the capacity and the attributes as they were.

**Tracing.** A vector traces its words below its length, whole; a map traces
its dictionary.

**Measured.** `bench/elements.c` measures each form's bytes per element,
counted exactly by the heap after the stores grown out of are collected: at
64 elements a packed vector keeps 14.0 bytes per element (8 for the word, the
rest the header and the half-again growth room), a holey one with every other
index 20.0, and a map over the whole index range 32.8 (28 an entry and its
header). These are the same on any host of the word size. Its masking case
reads the elements of one packed vector at random indices, through the layer
and through [[Get]], in a context with the policy on and in one of the same
group with it off; a first run on a loaded host showed no difference the
run could resolve (14.14 against 14.13 ns a read through the layer). The
benchmark set was taken before and after the layer (documentation/benchmarks.md,
"Elements, watches, host types and realms"): the front end, the strings and the
objects did not move, and the read through the layer costs 6.3 ns at 64 and at 65,536 elements and
12.7 to 18.7 ns at 4,194,304, where it is memory-bound, with the masking policy on or off.

## Internal methods and the call seam

Every object's essential internal methods ([[GetPrototypeOf]],
[[SetPrototypeOf]], [[IsExtensible]], [[PreventExtensions]],
[[GetOwnProperty]], [[DefineOwnProperty]], [[HasProperty]], [[Get]], [[Set]],
[[Delete]], [[OwnPropertyKeys]]), and [[Call]] and [[Construct]] where it has
them, are entries of a **method table** its type names
(`src/object/methods.h`). The agent's type table holds, per ordinal, the
type's identity and its table; ordinal 0 is the Ordinary table (clause
10.1). A table is registered complete: `glecma_methods_fill` sets every unset
essential entry to the Ordinary method, and a registration refuses a table
with any essential entry unset, a table of another size, or a second table
for an identity already registered. `glecma_obj_<method>` dispatches through
the table; IsCallable and IsConstructor (clauses 7.2.3, 7.2.4) are "the
table has [[Call]]" and "has [[Construct]]".

**The three-way result.** Every internal method and abstract operation here
answers with an outcome:

- **done**, with the answer (a boolean, a value, or found and a descriptor);
- **threw**, with the thrown value in the agent's pending-exception root slot
  (the errors are minimal: an object with [[ErrorData]], its kind and an
  optional `message` property; an error's prototype is the one the realm
  names, so an error made without one has none);
- **delegate**, naming what must run before the operation can finish, in one
  of two forms. The **call form** names a callee, a receiver and an argument
  list; the callee's result is the operation's final value. The **routine
  form** names a routine id and its argument list; the routine performs the
  whole remainder of the operation. A delegate is returned before any
  observable effect, so the remainder can always restart from the point the
  routine names.

The refusals of the host level (`GLECMA_ERR_OOM`, `GLECMA_ERR_LIMIT`,
`GLECMA_ERR_INVALID`) stay results of their own, with nothing changed.

**No C function of the object model calls script.** Ordinary [[Get]] that
finds a getter returns the call form `(getter, Receiver, no arguments)`;
Ordinary [[Set]] that finds a setter returns `CALL_SETTER`. An object model
algorithm that asks another object's method (a parent's [[Get]], a receiver's
[[DefineOwnProperty]]) dispatches; when that method delegates, the enclosing
algorithm delegates the routine that resumes it from before that step, and a
throw passes up. When the object's own methods are the Ordinary ones, the
algorithm runs on its storage directly, with nothing observable, so the
common path never builds a delegate. `make check-calls` fails any source
under `src/object` that calls the call seam, calls through an entry, reads
an entry other than to test it against NULL, or holds a native entry's type
(planted defect 211 calls a getter directly).

**The call seam** (`src/call`) is the one place an entry is read to be
called. A native function's entry (`GLECMA_Native`: its size, `length`, name
and C function) is one field of the function object, read at every call; the
seam keeps no copy (planted defect 213 keeps one). Swapping the entry
(`glecma_native_swap_entry`) invalidates the function's `NATIVE_ENTRY`
validity cell, a row of `cells.def`, and reports it, so a cache that inlined
the old entry is told. A native function is made as CreateBuiltinFunction
does (clause 10.3.4): "length", then "name", each non-writable,
non-enumerable and configurable.

**The routine ids.** Each id stands for the remainder of one operation. The
list is `GLECMA_Routine` in `src/object/methods.h`; a test-only table in
`tests/driver.h` gives each its name, its arity and the C routines that may
return it, and the test driver registers a native under each id that
performs it. A descriptor argument is the object FromPropertyDescriptor
makes; a list argument is a slot array; a level is the integrity level as a
number.

| Id | Arguments | The steps it stands for |
| --- | --- | --- |
| `call_setter` | setter, Receiver, V | Call(setter, Receiver, « V »), then answer true (clause 10.1.9.2 steps 5 to 7) |
| `ordinary_get` | O, P, Receiver | OrdinaryGet (clause 10.1.8.1) from step 1 |
| `ordinary_get_parent` | O, P, Receiver | OrdinaryGet from step 2.a, "Let parent be ? O.[[GetPrototypeOf]]()" |
| `ordinary_has` | O, P | OrdinaryHasProperty (clause 10.1.7.1) from step 1 |
| `ordinary_has_parent` | O, P | OrdinaryHasProperty from step 3, "Let parent be ? O.[[GetPrototypeOf]]()" |
| `ordinary_set` | O, P, V, Receiver | OrdinarySet (clause 10.1.9.1) from step 1 |
| `ordinary_set_parent` | O, P, V, Receiver | OrdinarySetWithOwnDescriptor (clause 10.1.9.2) from step 1.a, with ownDesc undefined |
| `set_receiver` | Receiver, P, V | OrdinarySetWithOwnDescriptor from step 2.b, for a data property found writable |
| `ordinary_define` | O, P, Desc | OrdinaryDefineOwnProperty (clause 10.1.6.1) from step 1 |
| `ordinary_define_extensible` | O, P, Desc, current | OrdinaryDefineOwnProperty from step 2, with current (undefined when absent) |
| `ordinary_delete` | O, P | OrdinaryDelete (clause 10.1.10.1) from step 1 |
| `set_or_throw` | O, P, V | Set(O, P, V, true) (clause 7.3.4) |
| `create_data_property_or_throw` | O, P, V | CreateDataPropertyOrThrow (clause 7.3.6) |
| `define_property_or_throw` | O, P, Desc | DefinePropertyOrThrow (clause 7.3.8) |
| `delete_property_or_throw` | O, P | DeletePropertyOrThrow (clause 7.3.9) |
| `has_own_property` | O, P | HasOwnProperty (clause 7.3.12) |
| `set_integrity_level` | O, level | SetIntegrityLevel (clause 7.3.15) from step 1 |
| `set_integrity_level_keys` | O, level | SetIntegrityLevel from "Let keys be ? O.[[OwnPropertyKeys]]()" |
| `set_integrity_level_at` | O, level, keys, i, step | SetIntegrityLevel's loop from key i: step 0 reads the key's descriptor, 1 and 2 define it as data or as accessor (frozen) |
| `test_integrity_level` | O, level | TestIntegrityLevel (clause 7.3.16) from step 1 |
| `test_integrity_level_keys` | O, level | TestIntegrityLevel from "Let keys be ? O.[[OwnPropertyKeys]]()" |
| `test_integrity_level_at` | O, level, keys, i | TestIntegrityLevel's loop from key i |

**Proving it.** A test-only exotic type overrides every entry; each entry
answers in C, throws, or delegates its whole work as the test chooses. The
delegate differential runs one random sequence of operations on ordinary
objects and on exotic mirrors whose chosen methods delegate (each alone, all
together, none), comparing every answer, the getter and setter calls made,
and the whole state after every step. After every step the **invariant
checker** (`src/object/invariants.c`, clause 6.1.7.3) runs over every object
of both: extensibility never returns, a non-extensible object's prototype
and keys stay put, a non-configurable property stays as it was seen, and
[[OwnPropertyKeys]] names each key once and omits no non-configurable one.
A fact an outcome did not determine (a delegate) concludes nothing. Planted
liars (a property reported absent, extensibility regained, a key named
twice, a key removed past the methods) fail it, and planted defect 214
disarms one of its checks.

### Host object types

A host type is described by a **descriptor**: runtime-core's engine-neutral
header (`GRCORE_HostType`: its size, name, version, value slots, raw bytes,
finalizer and weak-slot list) followed by this engine's table, which is found
where `grcore_host_type_table` says, never at a member offset. The table
(`GLECMA_HostTable`, `src/object/host.h`) states its own size, this engine's
flags and the method table: the eleven essential internal methods, and
[[Call]] and [[Construct]] when the type has them. `glecma_host_type_fill`
sets every unset essential entry to the Ordinary method; it is the one fill
there is, and a registration calls it, so a host writes only the methods its
type overrides.

**A host object** has the ordinary layout (shape, named properties, elements,
prototype), so every Ordinary method works on it unchanged; its tail holds the
descriptor pointer and the word of its **instance**, runtime-heap's host
instance of the type. The instance holds the declared value slots, strong,
traced by the heap with this engine's codec, and the raw bytes, which nothing
traces. No host code traces anything: there is no host trace callback, and a
slot is written only through the barrier store. The two objects are the
price of that: the heap's instance layout is its own, and its canary and its
**stray-word scan** live in its trace. Under GC torture an instance made
while torture is on carries a canary after its raw bytes, and every marking
trace checks it and scans the bytes for a word that names a live object
(`host_canary_violations`, `host_stray_words`, abort under verify-abort). A
test host type outside `src/` (two slots and a raw-bytes struct) runs under
both torture modes, and a planted script value in its raw bytes is counted
by the scan, whatever the kind of the value (object, string, symbol, BigInt),
while the controls, plain data in the same bytes and the value in a slot, are
not. Planted defect 260 has the engine keep a copy of a stored slot value in
the raw bytes, and only the scan's count catches it. The scan reads aligned
8-byte words.

A type may set two flags. `GLECMA_HOST_REFUSES_PRIVATE` makes a private element of its objects a TypeError.
`GLECMA_HOST_IS_HTMLDDA` is the [[IsHTMLDDA]] internal slot of Annex B.3.6: `typeof` answers "undefined", ToBoolean answers
false (including the attributes of a property descriptor), and the loosely-equal comparison with `null` or `undefined`
answers true; everything else treats the object as an ordinary one. The dialect's `typeof` is the edition's Type(v), which the
annex does not change, so it compiles to its own privileged instruction (`IntrinsicTypeOf`). A flag the engine does not know
is refused at registration.

A descriptor that lists a weak slot is refused. The registry of host types
and its seal, the scheduling of finalizers and the images of raw bytes are
not part of the host object: they belong to the host API that registers
descriptors.

### Proxies and Reflect

A proxy (clause 10.5, `src/object/proxy.c`) is one of three object types,
plain, callable and constructor, chosen at creation from its target; its tail
holds [[ProxyTarget]] and [[ProxyHandler]], both null once revoked. Each of its
thirteen internal methods, [[Call]] and [[Construct]] included, **delegates
before anything observable** to a routine of the built-in image
(`_routine_proxy_*` in `src/builtins/routines.js`) that performs the clause.
The routine reads the handler's trap, calls it, and checks the invariant against
the target, each step through the target's own internal method, so a target
that is a proxy delegates again. A chain of proxies therefore costs guest frames
and no C recursion, and ends at the call-depth limit with the program's
RangeError. Because the routine is interpreted code, a pause or a fuel limit can
fall anywhere in it and the run resumes without asking a trap twice.

Each invariant the edition states has a TypeError code of its own
(`src/object/error-codes.def`, `PROXY_*`), so an embedder can tell which one a
handler broke. The `Proxy` constructor is bound to a kernel; `Proxy.revocable`'s
revoker is a built-in function holding the proxy. `Reflect` is the thirteen
routines' public face: each of its functions checks its target and performs the
one internal method, through the same dispatch as the language's own operators.

Two operations of the edition look through a proxy without asking a trap:
IsArray (`glecma_is_array`, a TypeError when a proxy of the chain is revoked)
and GetFunctionRealm.

**What proves it.** `tests/unit/test_proxy.cpp` breaks every invariant of every
trap once and runs truthful traps over random operations, which no invariant may
refuse. The delegate differential runs its sequences on proxies with no trap
beside the ordinary objects. The pause harness pauses at every poll under each
trap. The built-ins differential records the order and arguments of the traps a
built-in uses, and compares them with another engine's.

### Module namespace objects

A module namespace object (clause 10.4.6, `src/object/namespace.c`) holds its
export names sorted by code unit, a module record and the number of a
**binding resolver**. The resolver is the one thing that knows where a binding
lives: given the record, the name and its index, it answers a value or says the
binding is uninitialized. It runs no script, and it is asked at every read, so
the object is live. None of the object's internal methods runs script; a read of
an uninitialized binding is a ReferenceError. Resolvers are registered per
agent, at most eight, and an image holds the number, so an agent an image is
restored into registers its resolvers in the same order.

No module is linked yet, so no resolver of the engine's own exists and script
cannot reach a namespace object; linking supplies them. Two test resolvers, one
reading an environment record and one reading plain C storage, drive the object
(`tests/unit/test_namespace.cpp`), and the test262 pairs that import a namespace
are pending for linking.

### Foreign references

A **foreign reference** is an object of this engine whose heap type is
registered with another engine's codec and has one slot, holding one of that
engine's value words: how an object here keeps an object there alive. Its
heap type is made with `GLECMA_FOREIGN_REF_TYPE(name, codec)`, one per
foreign codec, and is traced by `grheap_trace_word_with` and that codec.
Script never sees one: no operation of the object model accepts it. A cycle
through two engines (an object here holding a foreign reference to a pair
there, which holds a reference back) is collected when nothing else holds it,
under both torture modes, and lives while either engine roots it (planted
defect 218 leaves the word untraced).

### Private elements

A private name (clause 6.2.12) is a heap value of its own with its
description, compared by identity. An object's private elements (clause
6.2.10) are a list in its side record, four words a row (the name, the kind,
the value or getter, the setter), grown by doubling; they are not
properties, so no internal method, key list or integrity level sees them.
PrivateElementFind, PrivateFieldAdd, PrivateMethodOrAccessorAdd, PrivateGet
and PrivateSet (clauses 7.3.26 to 7.3.31) are `src/object/private.c`; an
accessor's getter and setter come back as the call form, as Ordinary [[Get]]
and [[Set]] do, and a field is written with the barrier store.

**The seam** is HostEnsureCanAddPrivateElement (clause 7.3.29), at the head
of both adds. The clause lets a host refuse only a host-defined exotic
object, so an object that is not a host object is never refused and nothing
is asked about it. For a host object the descriptor's
`GLECMA_HOST_REFUSES_PRIVATE` flag refuses, and then the agent's
`can_add_private_element` row of the internal hooks is asked, given the realm
of the running code (undefined until realms exist) before the object. A
refusal is a TypeError and leaves the object unchanged (planted defect 215
ignores the flag). The clause runs the
check for a web browser host only; a host that is not one has nothing to
refuse with, so running it for every host answers the same.

### Watches

A watch names an object, one of its own properties and a kind, write or
read. Setting one (`glecma_watch_set`) puts the property's watch bit for that
kind on it (a transition to the watched variant of its shape, or, for an
element, a map entry's bit) and a row in the agent's table of watches: a
slot array in the agent record, three words a row (the object, the key, the
kind), which holds the object by a traced reference, so the collector moves
the row's word with the object. Setting a watch already set changes nothing;
clearing (`glecma_watch_clear`) removes the row and the bit. The `watches`
option counts the rows, write and read alike. A watch ends with its property:
a delete removes its rows. A row is there only while its property carries
the bit, so setting a watch not set appends without looking; a clear, and the
delete of a watched property, find the row by a scan. An access reads the
bits on the shape, where it already looks, so the table costs no access
anything.

**The hook** is one row of the internal hooks, `watch`, given the kind of
access, the object, the key, and the data values before and after (absent for
an accessor). It is plain C, called after the access is known to succeed,
once per access of its kind; it cannot change the access and sees no getter
or setter run on its account.

| Kind | Reaches the hook | Never |
| --- | --- | --- |
| Write | A successful [[Set]] that stores the watched property (the object as the receiver, however the walk reached it); a successful [[DefineOwnProperty]] of it, an empty descriptor included; a successful [[Delete]] of it, and an element the truncate primitive deletes, as ArraySetLength deletes them one by one | A read; a refused write; a setter's call |
| Read | The ordinary [[Get]] that finds the watched property (on the object found, up any chain), and a call of [[GetOwnProperty]] on it (HasOwnProperty and the integrity operations' calls included) | A write; [[HasProperty]]; the look an Ordinary method takes at the property as a step inside itself |

The last column is what keeps the count the same on every path: OrdinarySet,
OrdinaryDelete and OrdinaryDefineOwnProperty ask O.[[GetOwnProperty]] as a
step, and the C path that reads the storage for that step tells the hook
nothing, so the path that asks through the method table asks the Ordinary
method quietly too (planted defect 217 tells the hook of that step, and
planted defect 216 drops the write a [[Set]] stores). An exotic type whose
own method calls the Ordinary
[[GetOwnProperty]] makes a read of it. SetIntegrityLevel and
TestIntegrityLevel on a watched object take the clauses' key-by-key steps,
rather than the storage's single change, so each key's calls reach its
watches as they would from anywhere else.

The `watches` default is 4,096 and its largest value 2^16, read against
`bench/watches.c`, which times setting one more watch and clearing it with
64, 4,095 and 65,535 set. Measured on a 32-thread x86-64 build host, release
build, GCC 16.2.0, with the `watches` option set to one more than the count
so the extra watch is within it, best of the repeats (spread 3% or less):
1.07 microseconds at 64, 2.74 at 4,095 and 31.4 at 65,535, set and clear
together, against a calibration loop of 1.17 ns per step. The clear scans the
table, so the figure grows with the count, steeply once the table outgrows
the cache. These are figures, not a budget: no limit is asserted against them. A debugger sets a handful.
Which accesses a debugger reports as a stop, and watches on bindings and internal
slots, are the debugger's.

**Cost of the method table.** Routing every operation through the table made the
generic operations about twice as slow as the shape search they replaced: a
[[Get]] of an own data property 164 ns where it was 80, a [[Set]] of an existing
one 199 ns where 118, and an element read through [[Get]] 154 ns where 71. A
profile put the cost in handle traffic (scopes opened, handles made and looked
up, arguments checked twice), not in the call through the table. The fast paths
("The fast paths of [[Get]], [[Set]] and [[HasProperty]]", under "Objects and
shapes") answer the ordinary cases without it, at 54, 54 and 46 ns, below the
figures from before the table; the figures, and the profile's, are in
`benchmarks.md`. What they decline still pays the handle protocol, as do
[[DefineOwnProperty]], [[Delete]] and [[GetOwnProperty]] through the table. No
budget on [[Get]] is set, and the location records (26 ns a load) are the path
meant for a script's hot accesses.

## Environments

The five environment records of clause 9.1 and the private environment of
clause 9.2 are heap types (`src/env/`): declarative, function, module, object
and global, each its own type, and the private environment record. An
environment is reached by the slot its holder keeps and by name: a
declarative-family record holds a table of bindings, an object record holds
its binding object, the global record holds an object record, a declarative
record and the global this value. No environment refers to a guest-stack
slot; a closure that outlives its frame holds the record itself.

A declarative-family table is two slot arrays: entries of four words (name,
value, flags with the index of the slot a compiler assigned, the validity
cell of the binding) and an open-addressing index from a name's atom to an
entry. A binding's entry index never changes while it exists: growth doubles
the entry table and rebuilds only the index, and a deleted entry joins a free
list that the next binding takes, so a compiled reference by index stays right
(`glecma_env_find_slot`, `glecma_env_slot_get`, `glecma_env_slot_set`,
`glecma_env_slot_initialize`). A name is an atom, so the lookup compares
words. The `environment_bindings` option caps the live bindings of one table;
a binding past it is `GLECMA_ERR_LIMIT` naming the option, and nothing
changes. An uninitialized binding holds the engine's uninitialized word; a
read or a set of one throws a ReferenceError (clause 9.1.1.1.6 and
9.1.1.1.5), and a set of a missing binding in a sloppy record makes one
(clause 9.1.1.1.5, step 1). A module record's import binding is an indirect
binding (clause 9.1.1.5.1): its entry names the exporting record and the slot
there, and a read follows the live slot, so a later write by the exporter is
seen; it is immutable and strict.

**Three-way results.** An object record's operation is [[HasProperty]], [[Get]],
[[Set]], [[Delete]] or [[DefineOwnProperty]] of its binding object, which may
be exotic, so every operation of an object record and of the global record's
object part returns the three-way result (`GLECMA_DONE`, `GLECMA_THREW` or
`GLECMA_DELEGATE`). An operation that cannot reach an exotic object
(a declarative record's) is always done or thrown. A delegate returns before
any effect of the step it stands for, as every delegate does, and names the
routine `env_op` with seven arguments: the record, which operation, the name,
the value, the strict or deletable flag, the **stage** and one **carry** word.
The stage counts the object operations the operation had completed (each a
read or an effect already made); the carry is the one value a later stage
needs (the `@@unscopables` object, or whether the property existed). The
performer finishes the operation from that stage. The stages of each
operation are the object operations of its clause, in order: HasBinding of a
`with` record is HasProperty, Get(`@@unscopables`), Get(unscopables, name);
SetMutableBinding is HasProperty then Set; GetBindingValue is HasProperty then
Get; the global operations of clauses 9.1.1.4.12 to 9.1.1.4.17 are written
likewise. `tests/unit/test_env.cpp` runs every operation against an object
that answers in C and against one whose every internal method delegates, and
compares the answers, the thrown error kinds and the state left behind; a
planted defect resumes one stage wrongly.

**The validity cell of a global binding.** A binding of the global record that
has not been reassigned can carry a validity cell (`glecma_global_binding_cell`,
`GLOBAL_BINDING` in `cells.def`), which a compiled global read checks instead
of looking the name up. For a binding of the declarative part, the cell lives
in the entry and is invalidated by a set after the initialization
(`binding_set`) and by the binding's deletion (`binding_deleted`). The
initialization itself is the binding's first value, not a reassignment. For a
binding of the object part (an own data property of the global object), the
global object's side record holds (key, cell) pairs, scanned linearly: a
global object carries few cells, and the scan runs only on an object that has
any (one test of its side record's word). A define of the property
(`property_defined`, both when its attributes change and when only its value
is applied, an integrity level that changes its attributes included), its
delete (`property_deleted`) and a write by any route
(`property_set`; a data property's value is what a compiled read returns)
invalidate it, and the object's value store declines the in-place fast path
while a cell is registered. An accessor property gets no such cell; a cell of
an intrinsic's named properties may name one (@@species), and an accessor
given another function is a define like the rest, though its attributes and the
pair that holds its functions stay as they were. Each store has a test named in
`cells.def`.

The `environment_bindings` default is 2^20, read against `bench/realms.c`,
which makes a name's key, creates a binding, initializes it and reads it back
in a declarative record. Measured on a 32-thread x86-64 build host, release
build, GCC 16.2.0, best of nine repeats (spread 3% or less): 788 ns a binding
with 1,000 in the record and 835 ns with 100,000, against a calibration loop of
1.17 ns per step, so the doubling of the table is amortized to nothing a
program would see. An entry is four words, 32 bytes, so a record at the default
holds 32 MiB of entries beside its index. These are figures, not a budget.

## Realms

A realm (clause 9.3, `src/realm/`) is a heap object with a kind. A
**host-held** realm is rooted through the realm table until the host drops it
(`glecma_realm_drop`); a **collectable** realm is held weakly by the agent and
collected, with its intrinsics, global object, global environment and
unit-record table, when nothing reachable names it. Dropping a host-held realm
makes it collectable. Nothing outside the engine's tests creates a collectable
realm before the host API does.

The realm table is one heap object in the agent's `realm_table` root slot: a
strong list of the host-held realms, a weak array of the collectable ones
(whose cleared-slot callback keeps the live count), and the current realm.
Realms add no root slot: the agent reports six slots with one realm and with a
thousand (a test makes the count). A realm owns its intrinsics table (a slot
array indexed by the generated enum), its unit-record table (a heap object that
the module story fills), its global object and its global environment, a
copy of the feature set it was made with, a `[[HostDefined]]` word and the
no-indexed-property cell. All of a realm's objects are allocated with the long
lifetime hint.

**Ordinals.** Each realm carries an ordinal drawn at commit (after every
allocation succeeded, so a refusal draws none) from a 64-bit counter on the
agent, which only rises and is never reused: a realm created after another was
collected has a new ordinal. The `realms` option caps the live realms, host-held
and uncollected collectable alike, not the ordinals drawn; a creation past it is
`GLECMA_ERR_LIMIT` naming `realms`. A spent counter is `GLECMA_ERR_LIMIT`
naming `realm_ordinals`; the counter ends at 2^64 - 2, because a realm's
`Math.random` seed is draw 1 + ordinal of its context's seed and draw 0 is the
agent's hash seed, so no ordinal's draw can wrap onto it.

**Extensions.** An extension (behavior beyond the edition that engines share: the `stack` property of errors, the
RegExp legacy statics) is a row of `src/realm/extensions.def` and has a realm option that turns it off. A realm is made
with every extension on unless the `GLECMA_RealmOptions` of `glecma_realm_create_with` set the extension's bit in
`extensions_off`; `glecma_realm_extension_enabled` reads it, and the code of an extension reads that and not a
global: the loader of the property tables skips the rows of an extension that is off (`Error.captureStackTrace` and
`Error.stackTraceLimit`). Their rows state no `feature`.

### A function's realm

A function records the realm it was made in, a script function through its
unit's record and a native function in its tail, and the current realm follows
the running frame: a call switches to the callee's realm and a return or an
unwind switches back, derived from the frames, so a pause holds nothing extra.
Until an agent has made a second realm nothing is read or switched.
GetFunctionRealm (clause 7.3.25, `glecma_get_function_realm`) looks through
bound functions and proxies, and throws for a revoked proxy. Where
GetPrototypeFromConstructor finds no object on the new target's `prototype`, the
prototype is the same intrinsic of that function's realm. The switch a call from
the host makes belongs to the host API, which does not exist yet.

`%Object.prototype%` of every realm is an immutable prototype exotic object (clause 10.4.7): it carries an internal
slot that OrdinarySetPrototypeOf reads, and accepts no prototype but the null it has.

### `caller` and `arguments`

The edition puts `caller` and `arguments` on `Function.prototype` as accessors that always throw (clause 10.2.4), and
permits a host to give a function of sloppy code its own (clause 17, "Forbidden Extensions"). This engine does what
Node does, because old code (`callParent` helpers, stack walkers) reads them. Functions of strict code, classes,
arrows, methods, getters, setters, generators, async functions, bound functions and built-ins have none, and a read of
either on one reaches the accessors and throws.

**Which functions.** A plain function of sloppy code: a declaration, an expression, or one made by `Function`,
whatever its parameters. Each has two own data properties, `arguments` then `caller`, ahead of `prototype`, not
writable, not enumerable and not configurable.

**The values are read from the running stack**, at each [[Get]] and [[GetOwnProperty]]. They are the one exception
here to the invariant of clause 6.1.7.3 that a property that is neither writable nor configurable keeps its value, and
it is V8's: an `Object.defineProperty` of the value it had before the function was called is refused while it runs.
Both are `null` when the function has no frame on the stack; where it has several, the topmost answers.

**`caller`** is the function of the frame below. Script, module and eval code are passed over, and so is every private
helper of the built-in dialect (the engine at work for an operator, a conversion or a proxy trap), so none of them is
ever seen. It is `null` when nothing is left; when the function found is strict, a class's constructor, method, field
initializer or static block among them; when a public built-in is what called (a callback of `Object.groupBy`, a
promise's executor, `String(object)`); and when the frame took the place of a strict function's by a tail call, so
that the frame below is never named in its stead. `call`, `apply`, `Reflect.apply`, `Reflect.construct`, `eval`,
bound functions and proxies are seen through, as are the built-ins that V8 has no script frame for (the Error
constructors, `Symbol`, `Object.defineProperty`, `Object.defineProperties`, `Array.prototype.push`, `JSON`'s two
methods): the list is in `src/interp/function_legacy.c`. A function returned as `caller` may be an arrow, a method, a
generator or an async function; never a strict one, never a built-in, never a bound function or a proxy.

**`arguments`** is a new object at each read, holding the arguments of the call, `length`, `callee` and `@@iterator`,
with no tie to the parameters either way. An argument that has a parameter reads as the frame holds that parameter now:
`function f(x) { x = 9; return f.arguments[0] }` answers 9. A parameter that an environment holds (one a closure
captures, or any of a function that uses `arguments`, `eval` or `with`) reads as it was passed. That is what V8 shows.

**Cost.** No call pays for the reads. A plain sloppy function's unit keeps one more slot
(`GLECMA_UNIT_KEEPS_ARGUMENTS`), which the call fills only when it gave more arguments than there are parameters, and
making such a function defines the two properties. A frame marks that a strict tail call put it there. With them a
plain sloppy function is made with five named properties, so a script function has one inline slot more than other
objects: with four, `prototype` would need a store of its own, an allocation for every function made. The properties of
a function just made are added by `glecma_object_add_data`, which skips the general define's descriptor and validation:
the object cannot have them yet.

### Stack traces

The **stack extension** (`GLECMA_EXTENSION_STACK`) is what engines share beyond the edition: the `stack` property of
error objects, `Error.captureStackTrace` and `Error.stackTraceLimit`. With it off none of the three exists and an
error object's own keys are the edition's.

**The trace.** An error object holds a structured trace, taken when it is made (by a constructor, by the engine for
an error it raises itself, or by `Error.captureStackTrace`): an array of slots, the reserved word for asynchronous
parent frames (undefined today) and then ten fields a frame (`src/object/error_stack.h`): the function's name, the
script's id, its URL and its source map URL, the line, the column, the source offset, the offset the function starts
at, the realm, and the flags `native`, `async`, `constructor`, `top-level`, `eval` and `built-in`. The newest frame is
first. A public built-in is one frame, with its name, `native` and `built-in` and no position, whether it runs as a
frame of dialect code or is a kernel running in none; a private helper of the dialect is not a frame. The capture
depth counts the frames a trace holds. A script's URL and source map URL are empty (no host API gives a source a name
yet), the script id is unique in the process, and the realm is the current one, since a function carries none.

**Which frames.** As V8 does, a trace leaves out the frames down to and including the one running the constructor the
error was made by (its new target), so an error's constructors and their `super` calls are not frames; a new target
that no frame runs leaves a trace with none. `Error.captureStackTrace(object, function)` leaves out the frames down to
and including that function's. `Error.stackTraceLimit` is read at each capture: it starts at 10, is truncated toward
zero, a negative number or NaN is zero, and a value that is no Number leaves the `stack` property `undefined`.

**The string.** `stack` is an own data property, writable and configurable and not enumerable, made with the error
and never recomputed. (V8 gives the object `captureStackTrace` is given an accessor; here it is the same data
property.) The default layout is a header and one line a frame:

```
RangeError: boom
    at f (script.js:2:3)
    at new C (script.js:5:1)
    at Array.map (native)
```

The header is made from the data properties `name` and `message` found along the prototype chain, without calling a
getter or a conversion; a host's formatter (`glecma_agent_set_stack_formatter`, an internal entry until the host API
publishes it) is given the header, the frames and the realm, may leave frames out, and runs no script: a run, a call
or a construct asked for while it is running is refused.

**Positions.** The position of a frame is the one the unit's position table gives for the instruction that was
running, which is the start of the statement or expression that has one; a call has none of its own, so a column is
the start of its statement. Columns in the string count from 1.

**Sharing.** Atoms, the registered-symbol table and the well-known symbols
belong to the agent, so two realms of one agent make the same atom for the same
name and the same registered symbol for the same key; each realm has its own
intrinsics and global object.

**The current realm.** The realm whose functions are running is a word of the
table, so it is held while it is current. An error is made with the current
realm's prototype for its kind (`glecma_realm_error_prototype`); with no current
realm it has no prototype.

The `realms` default is 4,096 and its largest value 2^20, read against the same
benchmark's creation of a realm with the intrinsics M2 populates: 5.6 us with
100 and with 1,000 realms already made (best of nine, spread 4%), 4.1 KB of
heap in 26 objects each; the first realm of an agent costs 13 us and 67 objects,
because it also makes the shapes the others share. The default therefore holds
about 17 MB of realms, and allows the thousand live realms a host that makes a
realm per frame or per sandbox needs; a host past it raises the option. These are
figures, not a budget.

### The intrinsics list

The enum of intrinsics is generated (`tools/gen-intrinsics.py`) from a checked-in
list, `tools/ecma262/intrinsics.tsv`: one row for each well-known intrinsic
object of the 17th edition's table, the objects the text names as
`%Constructor.prototype%` though no row lists them, and a test-only row. A
row may name a feature of `features.def`; realm creation installs the row only
when the realm's feature set has the feature, and a gate treats a conditioned
row as present (the test-only row proves the condition). The list also holds
who fills each row: realm creation populates what the object model needs
(`%Object.prototype%`, `%Function.prototype%`, `%Error.prototype%` and the six
native error prototypes), and every other row is pending (its slot holds undefined) until the
built-in that populates it is written, so the count of unfilled rows only
shrinks. `make check-intrinsics`
compares the list, the generated file and the edition's table.
`%Object.prototype%` is bound to the realm's no-indexed-property cell at
creation, and `%Array.prototype%` to the one beside it.

## Refusals, images, fuzzing and the differential

This section is what proves the object model's storage and its refusals as a
whole, after each part has its own tests.

**Three refusals, told apart.** An operation refused because the allocator
returned NULL answers `GLECMA_ERR_OOM`; one refused by an option's cap answers
`GLECMA_ERR_LIMIT` with the option's name as the failure record's limit name;
one refused by the context's memory budget answers `GLECMA_ERR_LIMIT` with the
limit name `memory`, and the context's memory-refusal count rises. One test
(`RefusalSweeps.OneOperationTellsTheAllocatorACapAndTheBudgetApart`) drives
one operation, the making of a 1 MiB string, into each and compares the result
and the record. A refusal appends nothing to a result and adds no field to
`GLECMA_Limits`. The refusals are made by the test instrument of the engine's
allocation funnel (`glecma_agent_set_alloc_fault`): armed with a kind and a
count, the nth allocation the engine makes is refused as the allocator would
(`GLECMA_FAULT_OOM`) or as the budget would (`GLECMA_FAULT_BUDGET`, which
squeezes the budget to what is in use and has the context's allocator refuse,
so that the counter really rises). Nothing in the engine reads the instrument
but the one function every engine allocation goes through.

**A refusal changes nothing the caller can see.** The allocation-failure and
budget sweeps (`RefusalSweeps.EveryAllocationOfEveryOperation...`) run the
object model's generated sequences (the reference model of the object
operations, in `tests/objdiff.h`) under five of its storage settings (the
thresholds that select a storage form). In each sequence every allocation of
every operation is refused in turn, five ways: the context's allocator
returns NULL, the page provider refuses (a short sequence seldom grows the
heap by a block, so this arm counts few refusals), the engine's own funnel is
refused as an allocator would and as the budget would, and the budget is set
to what is in use plus a headroom that is stepped up; the engine's surviving
state is compared with the model's, property by property, key order and
prototype link included, not only the status. Two things a refusal may leave
that the model does not, both invisible to a caller, are accepted and
compared as such: a lazy data property that was made before a later step of
the same operation was refused stays made (a lazy property and the data
property it stands for are one property through every reflection path); and
`SetIntegrityLevel` is not atomic, as the clause is not (it changes one
property at a time), so one refused part way leaves the prefix it had done:
the object not extensible and some properties sealed or frozen. Repeating the
call finishes it.

**Heap images.** A heap holding every type of the engine is taken as an image
and restored into a fresh context and heap, once with the hash seed kept and
once with it drawn again and every hashed table rehashed (`HeapImage.*`). The
type table (`src/agent/image.c`) names the engine's heap types for the
restore, and `check-heap-types` fails a type that is not in it. What a restore
has to find at the destination is registered the same way as at the source:
the object types in the same order (a shape records its type's ordinal and its
identity, and a restore into a destination whose type of that ordinal is
another is refused, by name), the native entries under the same ids (an image
holds no address; the engine's own natives have ids with the top bit set, a
host's have ids without it), and the host types by name and version. A weak
target nothing else reached (an atom, a collectable realm) is written cleared
and comes back cleared, and the counts the tables keep of live entries are
recounted from what came back. The restored heap agrees with the reference
model's lookups and key order, and goes on: it allocates, collects and keeps
what it holds.

**The type gate.** `check-heap-types` fails any heap type of the sources that
has no snapshot hook or no restore hook, that has no row in
`tests/data-heap-types.tsv`, or whose row names a test that does not exist. No
type is listed as waiting: a row says which test exercises the type under the
torture modes, and the all-types image names every one.

**The list of brands.** `src/object/brands.def` lists one row per brand an
object of this engine can carry: its name, the heap type that carries it (or
the internal slot, for an ordinary object that is told apart by one), and the
stage that added it. `check-brands` fails a brand the sources define that
the list lacks and a row no source defines (the list is the one a class table
for a serializer is built on, so none may be missed).

**Object storage has one module.** `check-storage` fails a file outside
`src/object/` that names a shape, a property table, a dictionary, a named
store or the entry-info words; every operation on an object goes through the
method table, so an object whose storage is not ordinary is reached by the
same call.

**Fuzzing the object model.** `tests/fuzz/fuzz_object.c` reads an operation
stream (a storage setting, then operations of four bytes, a refusal armed in
some) over four objects and twelve keys and checks, after every operation, the
invariants of every object, and, for an operation refused, that the state is
the one found (the two exceptions above). `make fuzz-replay` feeds the whole
committed corpus through it with the other harnesses'. The closing campaign is
`make fuzz-campaign` (at least 24 hours a harness); its duration, executions
and corpus growth are recorded here when it has run, and no figure stands in
for it.

**The Node differential of the object model.** `make check-node-objects`
generates programs of `Reflect` and `Object` calls on a pool of objects (a
`defineProperty` in each shape of descriptor, `set` with a receiver and a
primitive receiver, `get`, `delete`, `setPrototypeOf`, `preventExtensions`,
`seal`, `freeze`, `isFrozen`, `isSealed`, the key listing, and a final dump of
every property of every object), each with the trace the reference model says
it prints, and runs them in the pinned Node. A line that differs is a
disagreement; each is classified in
`tests/data-node-object-differences.tsv` as the edition's and the pinned V8's
decision differing or as a V8 defect against a cited clause, and one the table
does not classify fails the gate, as does a row that classifies none. The
first run, 300 programs of 234 lines each, agreed on every line: no row.

## Code units

A code unit is one function, script, module body, eval body or class field
initializer as bytecode (`src/unit/`, internal). It is immutable once
sealed, holds no heap reference, belongs to no agent, and is counted through
runtime-core's code handle, so one unit is run by every context that loads
it. It is allocated through the allocator it is made with; with a group's
counting allocator its memory is charged to the cluster. A draft is filled by
a compiler, by the loader of the serialized form, or by the tests' assembler,
and **sealing runs the verifier**: there is no unverified unit to run.

### The shape and the operands

The machine is a **register machine**: three-address instructions over the
frame's slots. **Wide operands are spelled by a prefix**: an operand is one
byte, `Wide` before an instruction makes each two and `ExtraWide` four; a
jump's displacement is two bytes, and four under either prefix.

Three shapes (registers, an accumulator with registers, a stack) were built
as prototypes, each with three encodings (the prefix, fixed 16-bit and fixed
32-bit operands), and run over six small programs (an integer loop, recursive
calls, property access, closures, string building, `try`/`finally`), on a
32-thread x86-64 build host with GCC 16.2.0 `-O2`, three runs of fifteen
repeats. Geometric means relative to registers with a prefix; a row's best
time spread by a median of 3% between runs (22% at worst):

| Shape, encoding | Time | Bytes | Time, every operand wide | Bytes, wide |
| --- | --- | --- | --- | --- |
| registers, prefix | 1.00 | 1.00 | 1.00 | 1.00 |
| registers, fixed 16-bit | 0.98 | 1.51 | 0.79 | 0.87 |
| registers, fixed 32-bit | 1.23 | 2.74 | 0.76 | 1.58 |
| accumulator, prefix | 1.07 | 0.91 | 1.39 | 0.82 |
| accumulator, fixed 16-bit | 1.20 | 1.27 | 1.02 | 0.74 |
| accumulator, fixed 32-bit | 1.71 | 2.12 | 1.00 | 1.23 |
| stack, prefix | 1.21 | 0.84 | 1.31 | 0.69 |
| stack, fixed 16-bit | 1.26 | 1.13 | 1.03 | 0.67 |
| stack, fixed 32-bit | 1.85 | 1.83 | 1.08 | 1.08 |

The stack shape is the smallest and runs 1.4 to 1.8 times the instructions of
the register one; the accumulator saves a tenth of the bytes for 7% of the
time, and loses more when operands are wide. Fixed 16-bit operands are no
faster in the common case and half as large again. The cost of the choice:
when every operand is wide, the prefix is a fifth slower than fixed 16-bit.
The prototypes allocated registers naively, so their frames were the largest
of the three (848 bytes against 440 in the recursive case).

### The instruction catalog

`src/unit/catalog.def` is the one table the verifier, the dump and, later, the
interpreter and compilers read: for each instruction its number, name,
extension set, operands with their roles, fuel cost, dispatch steps with the
clause of each, effects (throws, runs script, allocates), classes of state
read and written, breakable kind, feedback site, poll and control flow.
`make check-catalog` fails a row with a column left empty, a row whose columns
contradict each other, and an opcode number that `tools/opcodes.txt`, which is
append-only, does not give that name: **a number is never reused**.

- `Break` (1) is reserved for a per-context patched copy of a stream. It is
  never emitted and the verifier refuses it; there is no debug-site
  instruction.
- `Entry` is every unit's first instruction and no other; `Entry` and
  `JumpLoop`, the one backward jump, are the polls of the poll table.
- A suspending instruction is a `begin` and a `finish(step, value)`; the legal
  resume points of an instruction are step 0 and the steps below its count.
- Feedback operands name a slot whose site kind the unit declares; the kind
  of the slot (operand, call target, element, allocation, branch) follows
  from the site's.
- The `Intrinsic` instructions, `CallHostOperation` and `KernelCall` are the
  **privileged set**. A privileged unit comes only from the built-in image.
  A kernel call answers one of six statuses: done, threw, retry after a
  memory refusal, unwind, more, not applicable.

### The unit

- **Header**: core version; the (extension set id, version) list, ids
  ascending; kind; flags; ordinal (the function's pre-order index); privilege
  and visibility; feature set; source identity; source range.
- **Frame**: slot count, each slot a value or a raw slot, parameter count and
  formal length, and the restart description (the parameters the body may
  write).
- **Tables**: instructions; the constant pool (Numbers as IEEE 754 bits,
  BigInt magnitudes, UTF-16 strings, nested units, uncompiled-function
  constants, jump tables); names; template sites; scopes; handlers; the
  position table; the poll table (offsets only); the block-range table;
  the feedback slots' site kinds; and the liveness table the verifier makes.

An **uncompiled-function constant** holds exactly what the function re-parse
goal takes (`GLECMA_FunctionContext`, with the declaration flag) and the
scope summary; its feature set is its unit's.

**Reserved and empty**: the `disposal` set (version 0: a handler kind, whose
flags byte is zero, and a scope kind, both refused), the `coverage` set
(version 0: the block-range table, whose rows must start instructions), and
the privileged set's bit and visibility outside the image.

A set this build does not know, a set at a higher version, a later core
version and a feature it lacks are refused as unsupported, named.

### The verifier

`src/unit/verify_rules.def` names the rules; a refusal names the rule and the
instruction's offset. It checks the header, privilege by the loader's origin,
every instruction's decoding and every operand against its role (slot type,
ranges, constant types, table indices, feedback kind, jump targets), the poll
table against the polling instructions, handlers (nested or disjoint, forward),
loops (nested, entered only at the header, at most 1,024 deep), scopes,
positions and breakable kinds, block ranges, tail calls (strict code, no
protected range), suspension against the kind, nested units (same source,
later ordinal, range inside) and uncompiled constants. It recurses on nothing.
What it cannot check is an environment access's depth and binding index, which
depend on the environments the unit is closed over; the interpreter keeps that
bounds check.

**Liveness** is computed per basic block: the slots live on entry, a handler's
target included for an instruction that can throw. Structured loops make one
reverse pass per level of nesting enough. `glecma_unit_live_at` answers for
any instruction.

### The serialized form

A permanent prefix (the magic `GLCU`, a container kind, a format version, a
producer identity), a unit count, and the units in pre-order, little-endian
and fixed-width; a nested unit is the index of a later one. One unit has one
form. The producer identity is the SHA-256 of the library's version and its
catalog, so **the form is private to a build**. Bytes that break the format
they claim are corrupt; a well-formed container this build cannot use
(another build, a later format, another kind of container) is unsupported,
saying which. A privileged unit is never written to a cache, and bytes read
from one cannot claim the privilege. `make fuzz-unit` fuzzes the reader and,
through it, the verifier; the committed seeds are replayed by `make test`.

The dump (`glecma_unit_dump`) is a text form of a unit and the units in it,
for tests and for people; there is no assembler for it.

### Source identity

A unit names its source by the SHA-256 of the source with its goal, context
flags (strictness among them), dynamic-function kind, tool flags, feature
names in name order, private names in scope, encoding and code units. The
hash is the security library's; this library implements none. A source given
as UTF-8 and the same text given as UTF-16 have different identities. See
[benchmarks.md](benchmarks.md) for what it costs beside a parse.

## The exact-version check

runtime-core's engine-facing interface (the headers under `a/`) and the
collector formats it shares with runtime-heap are `free`: a consumer requires
the exact version it was built against. When the engine registers with a
context (and when it attaches) it compares what it was compiled against with
what is loaded: runtime-core's version number, runtime-heap's, and the format
version of the collector descriptors the context's heap reports. On a
difference it refuses with `GLECMA_ERR_UNSUPPORTED`, the failure record's
message naming the library and its `reason` `dependency_version`, and
registers nothing, so no callback is installed. A test plants a claim that
differs in each of the three and asserts the refusal and an empty engine
table; the registration that omits the check is a planted defect that test
catches. The public `glecma_engine_register` has no failure record, so the
naming is read through the internal `glecma_engine_register_checked`.

## Frames and the poll identity

The layout of a frame on runtime-core's guest stack (`src/unit/frame.h`,
internal). There are three kinds: **script**, a frame of a code unit;
**native**, an opaque host function; and **boundary**, runtime-core's
continuation record, which this library does not define. A script frame is a
header followed by the unit's slots: the function, `this`, `new.target`, the
environment, the evaluation record, the unit record and the suspended-frame
cell of a generator or async function (values the collector traces), then two
raw words, the offset of the operation in progress with its
dispatch step, and the frame's kind with the argument count.

A **poll identity** is (unit record number, bytecode offset, dispatch step,
callback poll index, continuation), the same on every tier. The step and the
index are zero at an entry or back-edge poll; a throw point and an allocation
poll carry the operation's step. Inside a host callback the step is the
callback's, the index is that of the callback's latest poll, and the
continuation says which of its bodies is running; runtime-core keeps all
three. While a callback waits for a guest call, the continuation record on top
carries the identity of the operation it continues; a poll made there (a callee
with no guest frame) has the record's. A test reads the identity at each.

## Suspendable frames and jobs

A generator, an async function and an async generator run on the guest stack like any function, and can leave it in the
middle and come back (`src/interp/coroutine.h`, `coroutine.c`, `coroutine.inc`).

**The suspended frame** is a heap object, "lang-ecmascript suspended frame": the state, a counted reference to the
frame's code unit, and a copy of the frame's words (header and slots). It holds no code address: the operation word is
an offset and a dispatch step. Its words are traced by the header's fixed layout and the unit's slot types, as a frame
on the stack is, so a moving collection rewrites them; an abandoned computation is collected with the object that owns
it and lets its unit go. A completed one holds neither unit nor words. A heap image holds no code, so an image of a heap
with an unfinished computation is refused; a completed one is in the image. A frame that has a cell names it in its
header, so that an exception or an unwind that leaves the frame completes the computation.

**The instructions.** `InitialYield`, after the declarations are instantiated, makes the generator object (its
prototype the function's `prototype`, or the realm's intrinsic when that is no object), saves the frame and answers the
object. `Yield` saves the frame and delivers its operand to whatever resumed it, and on resumption writes the value and
the kind (next, return, throw) to two slots; the compiled code after it throws, returns through every enclosing
`finally`, or goes on. It allocates nothing. `Await` saves the frame the same way, after a routine has arranged the
reaction that resumes it, and writes the value and whether it is a rejection. `GeneratorReturn` completes the
computation; `AsyncSettle` resolves or rejects an async function's promise, made at its first `await`, or at its end if
it has none. `IntrinsicResumeGenerator` is how the dialect resumes: it pushes the saved words as a frame, and the step
it resumes at takes a poll, so a run can pause, and a collection run, at every resumption.

**What is compiled.** `yield*` is a loop over the ordinary call and property-read instructions that forwards next,
return and throw to the delegate; `for await` is the `for-of` loop with an `Await` after each step and an awaited close.
Neither has machinery of its own in C. An async function's body, from its parameters on, is under a catch handler that
rejects its promise.

**What is dialect code.** `Generator.prototype.next`, `return` and `throw`; the async generator's methods, its request
queue (arrays in the generator object's internal slots) and the steps of clause 27.6.3; the reactions that resume a
frame after an await; and the async-from-sync iterator of clause 27.1.5. A return to a generator that has not started,
or has finished, runs no frame.

**Iterator helpers** are generators of the dialect, as clause 27.1.2 has them: `map`, `filter`, `take`, `drop`, `flatMap`
and `Iterator.concat` each validate their arguments in a plain routine and then call a `function*` of the image, whose
suspended frame is all the state there is, so a chain waiting between two `next` calls holds no C frame and no guest
frame. `InitialYield` of a privileged unit makes the object over `%IteratorHelperPrototype%` and marks the frame's cell
(`GLECMA_COROUTINE_HELPER`), so that the methods of a helper refuse a generator and a generator's refuse a helper. The
underlying iterator is closed once, by whichever ends the helper first: a `finally` that only a return completion of the
`yield` enters, a callback's throw, or, when the helper never started, its `return`, which completes the frame before it
closes. *Rejected:* a state machine in C for each helper, which would need its own trace, its own pause points and its own
re-entry rule, all of which a frame has. A helper that is running refuses `next` and `return` with a TypeError, which is
the edition's rule; V8 13.6 instead answers a finished result to a `return` made while an earlier `return` is closing the
iterator.

**The constructors** `GeneratorFunction`, `AsyncGeneratorFunction` and `AsyncFunction` are the `Function` constructor's routine with another
data word (see "The text `eval` and `Function` compile").

**The brands.** Boolean and Symbol objects, generators, async generators, helpers and the wrapper of `Iterator.from` are
ordinary objects that an internal slot gives their brand: the second list of `brands.def`, `GLECMA_SLOT_BRAND`.
`check-brands` holds it to the slots, and to every coroutine brand the dialect tests.

**The validity cell** `iterator_prototype_initial` says that `next`, `return`, `throw`, `@@iterator` and `@@asyncIterator` are
what realm creation left on the six iterator and generator prototypes, present or absent, and that no prototype of
theirs was changed. Each realm makes one when its tables are in (`glecma_realm_iterator_cell`); a property added counts as
defined, because one added in front of an inherited method is found first. No fast path reads it yet: a compiled tier
that inlines a step of a helper or a generator needs it.

## Promises

Promise (clause 27.2) is dialect code over internal slots of an ordinary object: the state, the result, the two reaction
lists (plain arrays), the handled flag and the realm the promise was made in. That realm is written once, when the promise
is made, by whichever route (the constructor, a capability, a combinator, an async function, an async-from-sync
continuation, `Array.fromAsync`), and is what the host is told of a rejection; a capability made by another realm's
constructor has that constructor's.

**Functions with values.** The dialect has no closures. A resolving function, a job, an executor, an element function or
one of `finally`'s functions is a function the engine makes, by the kernel `hidden_function`, over a built-in of
`builtins.def` whose owner is `HIDDEN` (no object holds it), with up to three values in slots of its own
(`CAPTURE_0` to `CAPTURE_2` of `islots.def`), in the current realm or one that is named. The slots are the capture's
alone: a function whose values were in a bound function's slots was taken for one by `instanceof`, by a construction and
by GetFunctionRealm. The resolving functions of one promise share an array that says one of them was called, and so do
the pair of element functions `allSettled` makes for an element.

**Capabilities.** A capability is `[promise, resolve, reject]`. Where nothing but the engine could hold the two functions
(what `then` derives from an intrinsic promise) it is the promise alone and no function is made; a `then` in a chain so
makes a promise, two reactions and a job. The one difference a script could see is the realm of the TypeError of a
promise resolved with itself, and that path makes the resolving function in the promise's realm. `then` takes this form
when SpeciesConstructor answers the running realm's own `%Promise%`; the reads of `constructor` and `@@species` are made
either way.

**The combinators** `all`, `allSettled`, `any` and `race` are one routine with a data word; their element functions share
an array of the values, the capability and the count left. The AggregateError of `any` has the message "All promises were
rejected", which the edition leaves out and V8 has, and a `stack` where the extension is on.

**`Array.fromAsync`** is the one async function of the dialect, as the edition writes it (clause 23.1.2.2). Everything
else that waits is a reaction, because the count of jobs is observable and an async function's awaits would add to it.

**`AsyncFunction`** is the `Function` constructor's routine with another data word (see "The text `eval` and `Function`
compile"); a function it makes has no `prototype`.

**The validity cells.** `promise_prototype_initial` says that `then`, `catch`, `finally`, `constructor` and
`@@toStringTag` of `Promise.prototype`, and its prototype, are what realm creation made them; `promise_species` that
`Promise[@@species]`, `Promise.resolve` and `Promise.prototype.constructor` are. A property of another name spends
neither. Each realm makes both when its tables are in. As with the iterators' cell, no fast path reads them yet.

## Jobs and the host's operations

**The drain is the run's.** When the bottom frame of a run returns, the oldest job of the queue is called as a new bottom
frame, and the run ends when the queue is empty (`next_job` in `src/interp/interp.c`). So a pause inside a job returns
from the run, resuming goes on with the same drain, and no C frame is held under a job; the statistic that counts C
segments at every poll is zero through it. No built-in drains the queue, and a nested run (a re-entry) does not. A job's
value is not the run's result, and an exception that escapes a job (from a capability's own function, since the engine's
jobs catch the rest) ends that job alone: the jobs after it run and the script's result stands.

**A script that throws has its jobs run too**, by the same run: clause 9.5 discards no job for an abrupt completion, and
V8, SpiderMonkey and JavaScriptCore run them after the exception is known and before any later task. The exception waits in the
agent's `script_exception` root, with its throw site beside it, while the drain goes on (the pending slot is the jobs'
own meanwhile); when the queue is empty it is pending again and the run ends with it, the same value with the same site
and stack, however often the drain paused and whatever the jobs threw. The host hears of it once, at the end of the
run.

**A run that is ended for good starts no job.** A termination, a refused fuel budget, out of memory and a limit of the
engine's own that is no catchable exception all end the run where it is, with the limit as its result, even when the
script had thrown and the drain was under way: the exception is then nobody's result and is dropped. The jobs that had
not begun stay in the queue, since the queue is the agent's and not the run's, and the agent's next run drains them after
its script. The job that was running is over: it had left the queue when it began, and is not run again. So no job runs
twice, and none that had not begun is lost while the agent lives.

**The pump** (`glecma_agent_pump`) is a second entry function, for an agent whose script has ended and whose host still waits for
something. It runs the jobs that are queued, waits for a request or for the host's time, and returns to the host, which runs its
timer or its message as a call of its own and pumps again. The jobs come before the wait, each time: a queued job
posts no request, so a wait would sleep on it. A request that a job's own poll has met is spent, so the pump then returns to the host
in place of waiting. The poll after the wait has no guest frame; a pause there leaves an empty
stack, and resuming goes on with the pump. The drain is the run's own, so it empties the kept objects after each job and looks for the
cleanup jobs of the registries when no other job is left. An agent collects on its own thread alone, so a target can die in
the wait only by what a request's handler does, and the drain after that wake finds it.

**The queue** (`src/interp/jobs.c`) is a linked list in the agent's `job_queue` root. A job is a function, its argument
list and the realm it is for: the realm of the handler or of the thenable's `then`, the current one when that is a revoked
proxy, none for a reaction with no handler.

**The host's operations** of clause 9.5 are rows of the agent's internal hooks (`GLECMA_InternalHooks`), each NULL for the
edition's default. They are plain C, run no script, allocate nothing in the heap, and are not yet public:

| Hook | Operation | Called |
| --- | --- | --- |
| `enqueue_promise_job` | HostEnqueuePromiseJob | with each job and its realm; the default adds it to the queue |
| `make_job_callback` | HostMakeJobCallback | when a handler is passed to `then` (or an `await` makes one), and for a thenable's `then`; what it answers is kept with the handler |
| `job_callback_enter`, `job_callback_leave` | HostCallJobCallback | around the call the engine makes, with that value; `leave` also when the call throws |
| `promise_rejection` | HostPromiseRejectionTracker | with a promise rejected with no handler, or given its first handler after that, and the promise's realm |

What a host replaces is the queue and its policy, never the drain: a hook that keeps a job gives it back with
`glecma_job_queue_push`, in whatever order and at whatever time it likes, and the next drain runs it.
HostCallJobCallback is two notifications, because a host function that made the call itself would leave a C frame under
the job. A run that is ended for good inside a callback (a limit, a termination) sends no `leave`. The dialect reaches
the hooks with `%CallHook`, by the numbers of `src/interp/hooks.def`; `check-selfhost` holds each use to its row.

**ClearKeptObjects** (clause 9.10) runs where the edition puts it, when the script has ended and when each job has: the
drain empties the agent's `kept_alive` root before it takes the next job. Nothing fills that root until WeakRef is built.

## Unit records and evaluation records

A context's state for the units it runs is in heap objects
(`src/unit/records.c`, internal), so it dies with what it belongs to and a
minor collection scans no list of loaded code.

- A **unit record** belongs to one (source identity, ordinal) pair in one
  realm, in the realm's unit-record table. It is made at the **bind point**
  (the start of evaluation of a script, module or eval body; a function's
  first call), numbered there from one counter per context, and can exist
  with no unit: before a compile and after its bytecode is dropped, keeping
  its number. It holds the counted reference to the unit, the materialized
  string constants, the atoms of the unit's names (filled as each is first
  used, so that a property or global name is interned once; a table of names,
  holding nothing about any object), the feedback slots (weak, with a
  failed-speculation bit each), the instruction-stream pointer, and, laid out but unused, the
  compiled-code entry, the call and back-edge counters and coverage.
- A heap image keeps a record and its number and not its unit.
- An **evaluation record** is one evaluation of one parse. It holds the
  template objects, by unit ordinal and site, so two evaluations of one
  program have distinct ones.
- A **function object** holds its evaluation record and its ordinal, and no
  reference to a unit. Calling one waits for the interpreter.

## Compiling a Module

The compile entry takes a Module's tree as it takes a Script's. The root unit
is of kind `MODULE`, strict, with a `MODULE_CODE` flag, and carries the
module's record (clause 16.2.1.7.2, ParseModule) in three tables: the
**requests** (a specifier and its import attributes, sorted by key; two
declarations with one specifier and one set of attributes make one request),
the **attributes**, and the **entries**. An entry is an import (by name, or the
namespace), or an export that is local, indirect, a namespace re-export or
`export *`. An export of an imported name is indirect, except an imported
namespace, which is a local binding. The verifier checks every index, and that
the local name of an import or a local export is a binding of the module's
scope; the serializer carries the tables, and the dump prints them.

Every binding of a module's scope is in its environment, imports as immutable
bindings, where linking can connect them to another module's. An
`export default` of an expression or of an anonymous function or class binds
`*default*`; an anonymous function declaration is instantiated with the
module's other functions, and an anonymous definition is named `default`. A
module that awaits at its top level is compiled as an async function's body:
its run answers the promise, which is rejected by what would otherwise be an
uncaught throw.

**Running.** A module that requests no other runs as it stands, with `this`
undefined. One that requests another is refused by
`glecma_run_prepare_script` with `GLECMA_ERR_UNSUPPORTED` until modules are
linked and loaded; linking, namespace objects, `import()` and `import.meta`
are not built. A module's top level is read with `await` as an operator, so a
method with an awaited computed key, which is read again from its source at its
first call, is read with that flag too.

**What `GLECMA_ERR_UNSUPPORTED` means.** A code unit with a set or a set
version this build does not know, a feature the build lacks, a unit whose
features its realm lacks, a dependency of another version at attach, a heap
whose mode or address range the engine cannot use, an operation a stream cannot
do, and a module that needs linking. `tools/check-unsupported.sh` names every
file that may answer it.

## The compiler

The compiler turns a tree (the front end's output) into a tree of code units. It takes the tree, an allocator and the
feature set (empty until the feature sets that name features exist) and no context: it never touches a heap, a handle or
an agent, so it can run on any thread and its failures are plain results.

### Where a number comes from

No number a script can see is computed by the C library. A numeric literal's value is read by `math` from the literal's
own text: `gmath_decimal_parse` for a decimal (correctly rounded, ties to even, any length), `gmath_radix_to_double` for
a binary, octal or hexadecimal literal and for a legacy octal one, and `gmath_int_from_digits` for a BigInt literal's
magnitude, which becomes the unit's 32-bit-limb constant. A separator is dropped before the digits are read; the lexer
has already refused one in a bad place. `math` is therefore a declared dependency of this library (the suite manifest,
the Makefile and `tools/check-edges.sh` name it), and no converter or limb arithmetic is written here.

`tools/check-libm.sh` is the gate that keeps it so, and `make test` runs it. It fails on a reference, in any object the
library builds from `src/`, to a transcendental function of the C library in any precision, to the `strtod` family
(`strtod`, `strtof`, `strtold`, `atof`, the `strfrom` functions and glibc's internal spellings), or to glibc's
floating-point formatter; and on a string literal under `src/` that holds a floating `printf` conversion, because a call
of `snprintf` is the same symbol whatever its format. `snprintf` itself is legitimate (messages), and so are the exact
functions IEEE 754 defines (`fmod`, `sqrt`, `fabs`): their results do not depend on the library's quality. The gate's
selftest builds a `strtod` call, a `sin` call and a `"%.17g"` format and requires each refused, a clean control accepted
and an empty population refused; a planted defect (the decimal path of the literal reader calling `strtod`) is seen to
fail it.

The literal values are checked against `tests/data-literals.tsv`: 4,121 literals (halfway cases between adjacent doubles
and a digit either side, the subnormal range and its edges, the overflow boundary, random decimals with and without an
exponent, integers in every radix with and without separators, legacy octal and non-octal decimal forms, and BigInts of
up to 2,000 digits in every radix a literal has), each with the bits or the digits a pinned Node gave it. The file is
data, regenerated by `tools/gen-literal-corpus.py` from a fixed seed; the engine's test reads it and never runs Node.

### Scopes, bindings and placement

Scope analysis (`src/compile/analyze.c`) runs once over the tree from the front end's builder events and gives every
function-like scope a summary: its declared bindings, the names it mentions that nothing inside it declares, whether it
contains a direct `eval` or a `with`, and which of its bindings a nested function mentions. It never walks a function's
subtree to find these. `tests/unit/test_analyze.cpp` compares the summary built under the checking builder with the one
built from the tree, function by function, for the whole corpus.

A binding lives in a frame slot unless something forces it into an environment: a closure mentions it, a direct `eval`
or a `with` can see it, or the function has a mapped arguments object (below). Slot bindings cost nothing at a call; an
environment binding is reached by a hop count and an index. Each function-like scope numbers its units in pre-order (the
unit's ordinal), parameters take the first slots, and the single function scope holds the parameters and the body's
top-level declarations (a function with parameter expressions will split them when the instructions that need two
scopes are built). Per-iteration bindings of a `for` loop are copied by `CopyScope`.

The temporal dead zone: a lexical slot starts at the uninitialized sentinel and a read of it is `CheckTdz`; an
environment read is `LoadEnvChecked`. The compiler omits the check only where the order of the source proves the
binding initialized (a read after the declaration in the same function, not inside a closure and not across a loop
back-edge that re-enters the scope). An assignment to a `const` is a `ThrowError` with the table's constant-assignment
code; the check is made at compile time and the throw is in the instruction stream.

A script's top-level `var` and function declarations are properties of the global object, made by `DeclareGlobals` in
the three passes the specification gives (every name checked, then created); its `let`, `const` and `class` names go to
the global declarative record by `InitGlobal`. Everything else a script mentions is `LoadGlobal` or `StoreGlobal` by
name.

**The arguments objects.** A function that can see `arguments` has one reserved slot right after its parameters: the call
stores the whole argument list there as a slot array. The unmapped object (strict, or non-simple parameters) is a plain
object built from it. The mapped object (sloppy, simple parameters) is an exotic type (`src/object/arguments.c`,
clause 10.4.4) registered after the script function type: it holds the call's environment and a flag per index, the
function's environment slots 0 to P-1 are the parameter positions, and a parameter name repeated later in the list leaves
the earlier position unmapped (the compiler gives it a hidden name that starts with a zero unit). A function
declared under a parameter's name is stored in the parameter's own binding, as clause 10.2.11 has it, so the mapped
object shows the function and a write through either reaches the other. Because the parameters
of such a function live in the environment, no heap object refers to a guest-stack slot. A delete, an accessor definition
or a non-writable definition of a mapped index unmaps it. The strict object's `callee` is the accessor both halves of
which are `%ThrowTypeError%`. Every arguments object has an own `@@iterator` that is `%Array.prototype.values%`, an
intrinsic of the realm, so what a program does to `Array.prototype` does not reach it. [[Set]] writes through to the
parameter and then runs the Ordinary algorithm, whose [[DefineOwnProperty]] on the receiver writes it again: the two are the specification's
own, and one is redundant for a write to the object itself; the plants therefore target the mapping test, which both
share. A plain sloppy function that cannot see `arguments` has the same reserved slot for its `arguments` property
("`caller` and `arguments`"), filled only when a call gives more arguments than there are parameters.

### Compiling a function on its first call

`glecma_compile` compiles the script and nothing inside it: each function written in the script becomes an
uncompiled-function constant of its parent's pool, and the function is compiled when it is first called. Two modes,
`GLECMA_COMPILE_LAZY` (the default) and `GLECMA_COMPILE_EAGER` (`glecma_compile_mode`; a test option, and what the image
compile always is because it has no source to read again). The first parse checks every body in both modes; skipping
bodies is a later story.

**The script record** (`GLECMA_Script`, `src/unit/script.c`) is counted. It holds one reference to the counted,
immutable source (`glecma_source_retain`), the limits and feature set of the first parse and the source's identity. Every
unit made from the script holds a reference, so the source lives as long as any unit that could be asked to read a
function again, and no tree has to: the tree is freed as soon as the script is compiled (nothing of the compiler or the
interpreter holds a pointer into it, which the poisoned-tree test shows under ASan). A function is read again from the
source in place, with no copy.

**The constant is the whole input.** `GLECMA_Uncompiled` holds exactly the fields of the function re-parse goal (range,
kind, context flags, private names, feature set from its unit) plus what the code around the function would otherwise be
asked: the scope summary, the unit ordinal the function will have, its nesting level, its formal length (the closure's
`length`), and each free name resolved where the function was made (`GLECMA_FreeBinding`: the name, the environments
between the closure's own and the binding's, the place in that environment, whether the binding is an environment slot or
a global-scope name, what declared it, and whether a read must check the temporal dead zone, which is the parent's
elision state at that point). `glecma_compile_function` reads nothing of the unit that holds the constant but its name
table, its feature set, its identity and its script: it re-parses with `glecma_parse_function`, analyzes the tree with
the free bindings declared in the synthetic scope the re-parse reads the function in (`glecma_analyze_function`), and
compiles it with a pseudo frame standing for the code around it, so an access to a free binding is the same instruction
the eager path emits (`BindInfo::outer_hops` adds the environments the function's own chain makes). The eager mode
compiles each function directly from its parent's analysis, as the compiler did before this story; the two paths are kept
equal by the differential test (every function of a corpus compiled both ways has the same dump), which is what makes
the eager mode a useful option and not a second compiler to trust.

**The bind point is the first call, in both modes.** `CreateClosure` makes the function object from what the constant
holds and records where it came from (the unit record of the running frame and the constant's index, in the function's
tail); it binds no record. The first call binds the function's unit record (numbering it) and, when the record has no
unit, makes it: a compiled unit is installed, an uncompiled one is compiled and installed. The record numbers, the fuel
and the poll identities of a run are therefore the same whichever mode compiled it (CAP-19); memory verdicts are not
compared, because the modes allocate at different times.

**A compile charges no fuel and takes zero-work runtime polls.** It counts work (a node compiled, and one unit per eight
source units read again) and polls at the interpreter's interval (`GLECMA_COMPILE_POLL_INTERVAL`) through
`glecma_charge_and_poll(agent, 0)`, so a terminate request stops a long compile. A pause owed at such a poll is deferred
to the next guest poll (RC-4), so these are not poll identities and the differential does not see them. The parse of the
function has no hook.

**Memory.** The compile's tree, analysis, scratch and unit are allocated through the group's counting allocator (RC-31),
so they are charged to the cluster. A refusal ends the compile with `GLECMA_ERR_OOM`, nothing changed; when the group's
refusal count rose, the calling instruction takes the allocation poll and is retried on resume, and a failure the
counting allocator did not make ends the run through RC-27 (`grcore_context_unwind_out_of_memory`). A call made from a
continuation, which has no step to retry from, ends the run that way too.

**Caps are the function's.** A function that meets `instruction_bytes`, `constants`, `slots`, `handlers` or
`function_depth` (a function's level, the script being 1, past the limit) is a catchable RangeError at that function's
first call, carrying the stable code `GLECMA_ERROR_CODE_CAP_BASE` plus the cap (`glecma_error_code`), in both modes. The
lazy mode finds it when it compiles; the eager mode finds it with the script and records it in the constant
(`compiler_cap`) without failing the script. A cap met by the script's own unit fails the whole compile, as before.

**A finish that allocates.** `finish_at` was read case by case at this story: every finish stores the delivered word into
a slot, jumps, or returns it (the pair of `GetIterator` is read from the answer's words), and the one that creates a
value, `IntrinsicGetMethod`'s TypeError, ends the run in memory when it is refused, as every allocation inside a finish
does. No finish needs the step-finish record re-pushed, so the rule stands untested for lack of a case; the first
finish that allocates and can be retried adds the test. The compile-on-call retry is at the call instruction and loses
nothing, because the instruction starts again from its start.

### Call depth and guest stack bytes

A recursion without a base case must end in an error a program can catch, and a host that sets a smaller budget must
get its own verdict instead. Two engine options bound the guest stack: `call_depth` (the frames on it, the script's
own included) and `guest_stack_bytes` (its bytes, runtime-core's 72-byte frame header counted). They are
options, not `GLECMA_Limits` members, because they bound a running agent and not one parse. At the one place a script
call pushes its frame, before the frame is pushed and before runtime-core's depth budget is charged, the interpreter
tests both: a call that would pass either throws a `RangeError` ("Maximum call stack size exceeded") that a
`try`/`catch` in the program can take, carrying the stable code `CALL_DEPTH` or `STACK_BYTES`. A host budget set
below an option's value (`grcore_options_set_guest_depth`) is reached first, and the run ends `GRCORE_ERR_LIMIT`
naming the guest depth, with no exception thrown to catch: a budget is the host's verdict, never the program's.

The defaults, 10,000 frames and 16 MiB, were measured, not chosen, against recursion of frames of several widths. A frame of a function with no locals is 168 bytes and each slot adds eight, so 10,000
frames of ordinary functions take 2 to 8 MiB, which the byte cap admits with room to spare, and the byte cap is what
ends a recursion of unusually wide frames. At 10,000 frames the whole run takes about 30 ms; past 100,000 the cost
grows faster than the depth (a million frames take seconds to tens of seconds and up to a gigabyte), which is
the reason the cap is finite whatever the host's budget defaults are: runtime-core's guest-depth, native-depth and
native-stack budgets all default to unlimited.

### Proper tail calls

A call in tail position (clause 15.10.1) is compiled to `TailCall`, `TailCallWithThis` or `TailCallSpread`: strict code
of a function that is no generator, async function or derived constructor, the value of a `return` or of a concise
arrow body, through `?:`, `&&`, `||`, `??`, the comma operator, an optional chain and a tagged template, with no
`finally` block or iterator close still to run and outside every `try` block that has a `catch` clause. The choice is
static and there is no option to turn it off. The built-in dialect's own `return f()` stays a call: a routine says
`%TailCall` where it means one.

At run time the caller's frame is dropped where the callee's frame is about to be pushed, so a tail recursion holds a
constant amount of guest stack, through a bound function and through `call` and `apply` too. The frame stays when a
resumable native's continuation record is above it, and when the frame is a construct of an ordinary function, whose
result may be the object it made. A tail call to a native is an ordinary call whose value the frame then returns. The
room for the new frame is reserved before the old one is popped, so a refused allocation still finds the call to retry.
The frame's header counts the frames dropped from under it, up to 16,777,215. The depth and byte caps see the stack as
it is, so only the fuel budget bounds an endless tail recursion.

### try, catch and finally

A `try` with a catch clause protects its block with one handler of kind catch whose slot receives the exception. A `try`
with a finally block wraps the rest in a handler of kind finally, and keeps two slots: a completion selector and a value.
The selector is 0 for falling off the end, 1 for a throw (the handler stores the exception in the value slot and sets 1),
and 2 + i for the i'th other way out the statement's blocks were seen to leave by: a `break` or `continue` to a target
outside, or a `return` (which stores its value in the value slot). Each such exit sets the selector, pops the
environments down to the try statement's depth and jumps to the finalizer, which is compiled once. After it, the code
tests the selector in turn: 1 is `Rethrow` of the value, and each exit is carried on from where the try statement is,
through the next finally block outward if there is one (its own selector, with a return's value moved across) and
otherwise as the plain jump or return. A `break`, `continue`, `return` or `throw` in the finalizer replaces the pending
completion because it leaves by a jump, and the finalizer is compiled outside the statement's own finally context, so
its exits do not run it again. The completion value of a script's `try` statement is the block's or the catch clause's;
the finalizer's is dropped when it completes normally (the value is saved and restored around it). The unit's handler
table is sorted by start with an outer range before the ranges it holds, so a statement reserves its handler's row
before it compiles the block (a nested `try` inside a block was out of order before); an empty block drops it again.
Memory exhaustion is not an exception and runs neither a catch clause nor a finalizer: the run is unwound.

### `with` and names resolved at run time

`with` (clause 14.11) makes an object environment of its value's object (`EnterWith`) for the statement it governs.
Which names the object has is not known until it runs, so a reference written under a `with` is compiled to look the
name up: `LoadName`, `ResolveName` with `LoadResolved`, `StoreResolved` and `DeleteName`, and `LoadNameForCall`, which
also gives the call its `this` (the object the name was found on). Only a name declared between the `with` and the
reference keeps its static home, and code no `with` reaches keeps static resolution for every name, which a test asserts
through the dump. An assignment resolves its reference before it evaluates the right-hand side and writes to the record
it resolved (`var x = v` inside `with` included), and the write asks the record again whether the property is still
there, as SetMutableBinding does. The object record's operations run script (a getter of `Symbol.unscopables`, a
property's own accessors), so each is one built-in routine reached as a delegate, and can pause, throw and resume like
any call. A function written under a `with` carries one bit in its uncompiled-function constant, so compiling it at its
first call looks up the same names the eager mode does.

### Direct eval

A call written `eval(...)` (not through `?.`) is direct when the value of `eval` is this realm's `%eval%` when it runs,
which no compiler can know: the arguments are evaluated once, `JumpIfNotEval` tests the callee, and the two arms are
`DirectEval` and the ordinary call (a tail call where the position is one; `%eval%` itself is never a tail call). The
site's string constant carries what PerformEval derives from the caller: the context flags and the names of the private
names visible there. `this`, `new.target`, the home object and whether the code is a field initializer are the running
frame's. The kernel reads and compiles the text as for indirect eval, at the direct eval goal, and the result is a
function over the calling frame's environment that the instruction then calls.

**Which names are static.** A function that holds a direct eval keeps every binding it declares in an environment the
eval can reach. In sloppy code the eval may add bindings to the function's variable environment, so a reference that is
not bound between itself and that function is compiled to look the name up when it runs, as under `with`. A function
that no eval or `with` reaches keeps static resolution for every name, and so does strict code, whose eval declares
nothing outside itself.

**The environments made for it.** A named function expression whose body evals has its name in an environment of its
own, so a `var` of the same name shadows it. A parameter list with expressions gives an eval in it an environment
between the parameters and what is outside them, and an eval in the body one of its own around the body.

**Declarations.** Eval code's lexical declarations are its own, in slots or an environment like any function's, with
their dead zones. Sloppy eval code, direct and indirect, declares its `var` and function names by `DeclareEval`
(clause 19.2.1.3): it walks from the frame's environment to the variable environment (the first one a function made for
its variables, else the global environment), refuses a name a lexical declaration on the way holds (a `catch`
parameter is passed, Annex B.3.4), asks the global object whether it can declare, and makes deletable bindings. The
Annex B functions of eval code (B.3.3.3) are declared by the same instruction, which records in a slot whether each
function's copy to the variable environment is to be made when its block runs. `VarEnv` and `BindThisByName` are the
instructions eval code needs for that copy and for a `super()` whose `this` belongs to the constructor around it.

### The text `eval` and `Function` compile

Indirect `eval` and the constructors `Function`, `GeneratorFunction` and `AsyncGeneratorFunction`
hand their text to one kernel, `compile_source`, and direct eval to
`direct_eval_source`; both read and compile it inside the run. It charges one work unit for each code unit of the text before it reads it, so the fuel is a function
of the text's length and not of the outcome, and the functions written in the text are compiled at their first calls,
which charge nothing. Each call makes its own evaluation record, so one text evaluated twice has two sets of template
objects. The text is held to the agent's copy of `GLECMA_Limits`, with `native_stack_bytes` replaced by what the
context's native limit word leaves when it has one, as a first-call compile is. It is read and compiled under the
current realm's feature set. The text a constructor assembles names its function `anonymous`, and that name is no
binding inside it (clause 20.2.1.1.1 binds none): the source records that it is such a text, the parser reads the name
without declaring it, on the first parse and on every parse of the function again, and the record is part of the source
identity, since the same text given to `eval` does bind the name.

**A host sets these caps** with `glecma_engine_set_run_time_limits` on the options a context is made with; they are read
once, at attach, like every engine option. The caps are `GLECMA_Limits` under its ordinary rules: size-first, any value
accepted, no separate ceiling, so a host that trusts its scripts can also raise one. A host's `native_stack_bytes` only
lowers what the context has left. A first-call compile of a function in that text is held to the same caps, which the
compiled script keeps.
A cap met there is a catchable `RangeError` whose code names it (`GLECMA_ERROR_CODE_CAP_SOURCE_UNITS`, `_TOKENS`,
`_LITERAL_LENGTH`, `_NESTING`, `_NODES`, `_NATIVE_STACK`, and the code-unit caps). The tree and the unit are allocated
from the context's counting allocator: an allocation the budget refuses is the calling instruction's allocation poll, and
memory running out is never an exception.

### What the compiler does not lower yet

A construct the compiler does not lower returns `GLECMA_ERR_LIMIT` with no limit named and the message "unsupported": `import()` and `import.meta`. This is an interim answer,
never a public one; each construct is lowered by the story that builds its instructions and the test of the refusal
moves to the instruction's own test then. The recursion of the compiler is bounded by `native_stack_bytes`: the check
compares the stack used with the limit before it descends, a deeper program is `GLECMA_ERR_LIMIT` naming the field, and
a level costs about 272 bytes of native stack (array literals nested, measured on x86-64 with GCC 16 at -O2); the test
runs the program at the bound and one level past it.

### What the interpreter runs, and what ends the run

The interpreter runs everything above plus: closures (`CreateClosure` captures the environment and, for an arrow, the
`this` and `new.target` of the creating frame; `length`, `name` and, for a function, `prototype` are defined as the
specification gives); `Construct` of a script function that is a constructor; the number, string and boolean operators
with the specification's conversions; `typeof`, `in`, loose and strict equality; keyed and named get, set, define and
delete; method and accessor definition with the `get ` and `set ` name prefixes; `SetPrototype` for `__proto__:`; a catch
handler's restoration of the frame's environment (the throw's environment depth less the handler's, counted from the
unit's scope ranges).

A unary operator over a value that needs no conversion (`Negate`, `BitNot`, `Increment`, `Decrement`, `ToNumber` and
`ToNumeric` of a Number, and `LogicalNot` of anything whose truth is read from the value alone) is answered on the frame's
slots: no handle scope and no handle, so no cap or refused allocation reaches it, and the fuel, the polls and the result
are those of the general path, which `glecma_agent_set_slow_paths_only` takes instead. An int32 stays an int32 where the
result is one; `-0`, 2^31 and -2^31 - 1 are made as doubles.

The C fast paths of ToPrimitive, ToString, ToNumber, ToPropertyKey and the object-reading half of ToPropertyDescriptor
(`src/interp/convert.c`) complete the conversion or decline before anything observable has happened: a string, number,
boolean, null, undefined or symbol operand is converted; an object operand, or an accessor on the descriptor object,
declines. Number to string is `math`'s shortest decimal; string to number is the specification's StringToNumber over
`math`'s decimal and radix parsers. An object operand, which no fast path converts, is not a decline: the instruction delegates to a routine of the image
(see "The internal dialect"). What still ends the run with the internal unsupported reason (the core's limit result, the
engine reason "unsupported"; never public, never catchable, never reported as a pass) is the construct that arrives with
a later story: arrays and template objects (no Array object exists before the built-ins), regular expression literals,
BigInt operators, a primitive receiver of a property access or spread (wrapper objects).

**Classes.** A class is compiled whole by `class_value`: the class scope (its inner name binding is an immutable
binding in its dead zone until the class is made, which is why it is a lexical declaration of the analysis), the
constructor, then each method and accessor defined non-enumerable by `DefineMethod` on the prototype object or, for a
`static` member, on the constructor. Its key is a string, a symbol or a Number: a computed name and a BigInt literal go through
`ToPropertyKey` first. `CreateClass` makes the constructor from its constant and defines `length`,
`name` and the non-writable `prototype` in that order, with `constructor` on the prototype object; its register operand
is the first of three consecutive registers: the parent of the prototype object, the parent of the constructor and the
name. The name of a class that has none of its own is passed in (clause 8.4.5) so that a static member called `name`
stays. A class with no constructor is given a unit of its own, which the parser reserves a function scope for (an
ordinal in the numbering of the units) and the compiler makes in both compile modes; its range is the class's text. A
class constructor has no [[Call]]: calling one is `CLASS_CONSTRUCTOR_CALL`, a TypeError, and a base class's
[[Construct]] makes its object from the new target's `prototype` as a plain function's does.

**Derived classes.** A heritage is evaluated in the class scope, then `CheckHeritage` tests that it is null or a
constructor (a constructor is a function whose unit is a plain function or a class constructor, which is known before its
first call) and, after an ordinary `GetNamed` of its `prototype` (so that a getter is a dispatch step), that the result is
an object or null. The constructor of a derived class has a binding of its own for `this`, named `this`, which no
program can write: it is a `let` binding in the constructor's scope, in its dead zone until `super()` returns, and an
arrow function inside the constructor captures it as it captures any binding. `this`, `super()` and `super.x` read it
through the ordinary checked load, which is the ReferenceError before `super()`. `super(...)` is `SuperCall` (or
`SuperCallSpread`): the callee is the [[Prototype]] of the active function (an arrow function's active function is the one
it was made in, recorded when the closure is made), the new target is the frame's, and the instruction is a construct
that gives the new target to the parent. `BindThis` then takes the raw value of the binding (read by `LoadEnvRaw`, which
answers the dead zone's marker instead of throwing) and throws `SUPER_CALLED_TWICE` when it is bound: the arguments
have been evaluated by then, as the clause orders. `DerivedReturn` makes the value the constructor returns: an object is the
result, undefined is the binding of `this` as it is, anything else is kept; the construct then throws a TypeError for a
value that is no object and a ReferenceError for one that is still unbound, after the body has ended, so that no handler of
the body can catch either (a `try` around a `return` does not see them). A derived
class with no constructor is given the unit `constructor(...args) { super(...args); }` without the iteration of the
array that the clause's text would make observable (clause 15.7.14 step 14 does not iterate). A function's home object is
a word of the function (the other word is the function an arrow was made in): `DefineMethod` and `CreateClass` set it, and
`super.x`, `super[x]` and the writes and calls through them are `GetSuperNamed`, `GetSuperKeyed`, `SetSuperNamed` and
`SetSuperKeyed`, which look the property up on the base with `this` as the receiver, so that a getter or setter found there sees it. The
base is the home object's prototype, which `GetSuperBase` reads when the reference is made (clause 13.3.7.3): after a
computed key's expression, before the key is converted and before the right-hand side of an assignment, so that neither can
change it. A null base is a TypeError before the conversion of the key. The key is converted before the instruction.

**Fields, private names and static blocks.** Every private name of a class is a hidden `const` binding of the class
scope, named with its `#` (which no identifier has), that `NewPrivateName` fills at the start of each evaluation of the
class, before the heritage: the name is an identity, never a string, and a function that uses `#x` captures the binding as
it captures any other, which is also how a function compiled alone finds it (the constant records the private names of its
free names, which the re-read needs to accept the `#x` it meets). `o.#x`, `o.#x = v`, the compound forms and the updates,
`o?.#x`, calls through a private method and `#x in o` are `GetPrivate`, `SetPrivate` and `HasPrivate`; the elements are
added by `AddPrivateField`, `AddPrivateMethod` and `AddPrivateAccessor`, and a private accessor's getter and setter are
one element. A private method's function is made once when the class is evaluated, named for its private name, with the
home object it gives `super`.

An initializer is the unit of its own, a function of no parameters whose body is the expression, called with the instance
(or the class) as `this`; one that gives an anonymous function a name after a public key takes the key as its argument, and
a static block is a function of its own as well. Both are made whole when the class is compiled, in either compile mode.
What an instance gets is a list kept on the constructor (the internal slot `CLASS_ELEMENTS`: rows of four, a kind and its
operands) which `SetInstanceElements` stores and `InitializeInstanceElements` reads: that instruction is a delegate, the
routine `initialize_instance_elements` of the image, which adds the private methods and accessors and then defines each
field in order, calling its initializer with `%Call`, so that script an initializer runs is a dispatch step and no C frame
holds it. A base class's constructor runs it before its body, a derived class's constructor (or an arrow function in it)
right after `super()` binds `this`; a class with no instance elements pays one slot lookup. The static private methods are
added to the class once its inner name binding is initialized, then each static field and block runs in order with the
class as `this`.

A word read before a point that can collect (an allocation, a conversion) is read again from its handle after it; the
collection-and-relocation arm of `tests/unit/test_run.cpp` found two places where it was not.

## The internal dialect

The built-ins of the engine are written in a subset of the language itself, the internal dialect, compiled ahead of
time by the engine's own compiler into an image embedded in the library. The dialect has three layers by construction:
a C fast path that completes an operation or declines before any observable effect; a general path in bytecode, the
routines of the image; and the resumable protocol that lets a host function ask for a script call. Engine C never runs
script: it delegates, and the interpreter's loop performs the call as a frame.

**Built-in mode.** The compiler has a mode in which the tokenizer's IntrinsicName token (`%Name`) is legal; the image
tool `glecma-mkimage` is the only caller of the internal tokenizer entry, and `make check-selfhost` fails an image source
that reaches the entry any other way and a source file of the engine that names it. The dialect has no `eval`, no
`Function`, no class and no closure; its only generators are the routines that compute an iterator helper, which is what a
generator of the image answers, and its only async function is the one of Array.fromAsync, whose steps the edition states
as an async closure; the same gate holds it to that. User source cannot spell an
intrinsic: the token is an early error outside the mode (the test parses `%Call` as a script, a module and a function
body). `%Name(args)` lowers to one privileged instruction through the `intrinsic_forms` table of the compiler (`W` a
destination, `v` a value, `i` an id, `f` flags, `*` a range of registers); privileged instructions (opcodes 192 to 221)
verify only in a unit with the privilege bit, which only the image's units have.

**Visibility.** A function whose name begins with `_` is a private helper; any other function of the image is a public
built-in. A public built-in's frame shows its name, native true and no location (a stack never shows the image's text); a
private helper is not shown. `toString` of a public built-in gives the NativeFunction form. A built-in unit has no
breakable location, and every one of its instructions is a legal patch site for a probe, because a probe patch is a
replacement of one instruction by another of the same length that the pause machinery already reads.

**The image.** `src/builtins/routines.js` is the dialect source and `src/builtins/image.manifest` lists the files and a
`build_option` condition per function. `tools/mkimage.c` writes `image_data.c` (a C array of the sealed units), with the
license header from its generator and bytes that depend on nothing about the build or the run (no process id, no time,
no target word size); `make check-image` builds it twice, builds the tool a second way (no optimization, no inlining) and compares the bytes, builds with and without a test-only option to see
the conditional function in one arm and not the other, and fails a nondeterministic tool. The loader
(`src/builtins/image.c`) registers the image's routines in an agent lazily, at the first delegate whose routine the agent
has not yet registered; a routine's record is bound in the agent's current realm so that its frames carry a record number
as any frame does.

**Delegates and routines.** `src/object/delegates.def` is the one list of the routines: each row names the routine, its
arity and its producer, which is the C function (or the instruction, `interp:<Instruction>`, or `later:<what>` for a
producer a later story builds) that answers with the routine as a delegate. It generates the `GLECMA_Routine` enum and the
name table; `make check-delegates` fails a delegate with no routine in the image (planted: a routine renamed) and a
routine that is no delegate's. A routine of the image is also a legal delegate target for module evaluation. The
Proxy delegation targets are the routines of "Proxies and Reflect".

A routine reserves one raw slot for kernel status. The routines are written against the specification's algorithm and
call the internal methods through `%InternalMethod(name, args)` (dispatch through the object's methods, delegating again
if the method does), and the ordinary-object operations through `%Ordinary(name, args)` (the table is
`src/interp/internal-ops.def`). A property descriptor passed between a routine and C is a null-prototype object that
has an own data property for each field the descriptor has; `%Ordinary("Descriptor", value, get, set, flags)` makes one,
the flag bits being 1, 2 and 4 for the values of writable, enumerable and configurable, 8, 16 and 32 for their presence,
and 64, 128 and 256 for the presence of the value, the getter and the setter. A routine that answers two values (the
iterator and its next method) answers a two-element list (`ListPair`); an exhausted iterator is answered with the marker
`Uninitialized`, which no script value is.

**Operators on objects.** The interpreter's fast path declines on an object operand, and the instruction then calls the
routine of its family (`binary_op`, `relational_op`, `loose_equals`, `unary_op`, `to_string`, the keyed get, set, define and
delete, `in_operator`, `instance_of`, `copy_data_properties`, and the iteration protocol: `get_iterator`, `iterator_step`,
`iterator_close`). The result is delivered by `finish_at`, which has a case for every instruction that delegates. Conversion
order and exceptions follow the specification: an operand's ToPrimitive runs before the other's, and an exception of a
conversion propagates untouched. A fast path never changes the answer; the delegate differential
(`tests/unit/test_delegates.cpp`) runs random sequences of operations on ordinary and exotic objects with every routine
performed by the image and by the C reference, at every combination of exotic internal methods, and compares the
descriptors, values and exceptions.

**A callable fix.** `typeof` of a script function gave "object" and `%Call` of a closure threw, because the object model's
`glecma_is_callable` knew only natives and host objects; it now includes script functions, and `glecma_obj_call` answers a
call-form delegate for one.

**Host operations.** A host type's table may carry operations that are no internal method (`GLECMA_HostOperation`: an
entry, and a kind). `CallHostOperation (dst, operation, receiver, args)` runs one through the call path as any native is
run. A SCRIPT_FREE operation completes or throws and never asks for script; a RESUMABLE one may answer PENDING with a call
request and has a continuation; an OPAQUE one holds raw words and may re-enter, so its activation declares a C segment and
cannot pause. The statistic of declared C segments at a poll is zero over every program the tests run and one only inside
an opaque native.

**Reentry.** The interpreter's loop is reached from three places only: the run entry, the pump of an agent that waits
(`glecma_agent_pump`), and the nested-activation entry (`glecma_interp_reenter`); `make check-reentry` reads the sources and fails any other function that names the loop's
functions.

## The minimal intrinsics

### The property tables

Every built-in object is one **property table** in `src/builtins/builtins.def`: a `GLECMA_OBJECT` row naming the
intrinsic, who makes it (realm creation, an ordinary object, an Array exotic object, a String exotic object, or the
function row that is it) and its prototype, then one row per property, in the order the properties are created. A
property is a `GLECMA_FUNCTION` row (a data property holding a built-in function, or one half of an accessor: a getter
row, then a setter row) or a `GLECMA_VALUE` row (a string, a number, `undefined`, an intrinsic, a well-known symbol, the
global object). The header of the file lists the columns; they are the key, the kind, the unit or kernel or value, an
optional layer-1 fast path, `effect_free`, `build_option`, `feature`, the function's `length` and `name`, the
attributes, and the intrinsic slot the function fills. A realm is made by walking the rows
(`glecma_builtins_install_rows`): the objects first, then the function objects and the intrinsics they are, then the
properties in order. The same loader takes a table of a test's own, which is how the two conditions are tested.

- `build_option` and `feature` are conditions. A row whose `build_option` the build lacks (the image's `--enable`
  options) is not created, and a row whose `feature` the realm's feature set lacks is not installed in that realm.
  Every row of the library has both empty, and the gate treats a conditioned row as present; the first rows to use
  them change no table format.
- `effect_free` says whether calling the function writes nothing a program can observe: no store to an object that
  existed before the call, no job enqueued, no hook called. It describes the function's own writes; the script a
  coercion or a callback runs is vetted where it runs, so `call`, `apply` and `Array.prototype.join` are effect-free
  and `Array.prototype.push` is not. A row that states neither value fails the gate.
- A function is named by its unit, its kernel or its C routine, never by an address, and a built-in is never written to
  a heap image: the image holds the dialect, and a realm made from it builds its functions from the tables.
- A row never names a "pure" function (the word belongs to host type operations), and no row has a column for what a
  unit catches: a unit has a handler table and a kernel never catches.

`make check-builtins` is the gate. A script reads the tables and fails a function row with no `effect_free`, a row
that names no unit, routine or kernel that exists, a repeated id or key, an accessor whose halves are not a getter
then a setter named `get x` and `set x`, a populated intrinsic with no table, a table whose intrinsic is not populated, a
condition on a row, and a disagreement with `documentation/builtins-catalog.tsv`: a group marked started with no table,
a table of a group marked pending, or a kernel the catalog binds directly that no row binds. A test (`testBuiltins`)
compares every table with a fresh realm: the own keys of each object in the table's order with its attributes, each
function's name, length and constructorness, and the whole realm with a checked-in dump
(`tests/data-realm-properties.tsv`), so a property no table lists fails as surely as a row the loader dropped. The
test262 execution score reads its list of the built-ins the language tests may touch from the same tables
(`tools/builtins_tables.py`), and no longer keeps a list of its own.

### The layers

A call to a built-in meets up to three layers (the third is the kernels, `src/interp/kernels.def`). Layer 1 is a **fast
path**, a C function a row names: it completes the call or declines, and declines before anything observable has
happened (it reads storage, decides, then acts), never runs script and never throws. Layer 2 is the general path,
dialect code, which is the specification's steps. A fast path exists only where a named benchmark asks for it.
`Object.prototype.hasOwnProperty` has one for a string or symbol key on an ordinary receiver; `Array.prototype.push` has
one for one value onto an Array exotic object that is extensible, has a writable `length` and whose chain has no indexed
property, and `Array.prototype.pop` one for an array whose last element is there and plain. `Array.prototype.indexOf` and
`includes` have one for a plain array with no indexed property on its chain, and `Object.keys` one for an object whose own
keys are what its storage says. `Function.prototype.apply` copies the elements of such an array in one step, inside its
general path. The agent's slow-paths-only switch (`glecma_agent_set_slow_paths_only`), which the object model's fast paths
already honor, takes every built-in fast path out too, so a test runs the same program both ways and compares: the
**forced-general-path differential** (`testBuiltinfast`, `make check-builtin-fast`). It also counts the calls a fast
path completed, so that a differential over a program the fast path declines throughout fails instead of passing
by seeing nothing. The measured price of the layers is in the benchmark history.

Polls, fuel and the call depth are the context's, not a built-in's: a built-in declares no cost and keeps no counter
of work (the one counter on the agent is of fast-path completions, which tests read). A unit is charged the
instructions it runs, a kernel charges work units through the engine's charge-and-poll wrapper, and a built-in that
calls a callback pushes frames counted against `call_depth` like any call. `testBuiltinpause` runs built-in-heavy
programs with a pause at every Nth poll for every N (with the fast paths on and off), a pause voted in a kernel's runtime
poll (deferred to the next guest poll), counting getters, a long built-in loop (the same fuel charged paused or not),
and a built-in calling a callback below, at and past the cap.

### Function and constructor entries

A built-in function is a native function object whose entry is one function row. A row either names a C routine
(`NATIVE`: it completes, throws, or delegates the whole remainder before any effect, as `Function.prototype.call` does;
`DIRECT`: a script-free kernel's routine bound as the function, as `Object.is` and `Array.isArray` are; the kernel's row of `kernels.def` is added by the story of the group that has it, and the routine is the C function until then) or a public function of
the internal dialect (`UNIT`, and `CTOR` for a constructor): the entry is then one trampoline that tries the row's fast
path and then delegates in the routine form, to the unit registered under the row's own routine id, with `(this,
new.target, callee, the row's data word, the argument list, the first three arguments)`. A function row's place among
the function rows is its routine id. A constructor is a native function with a second object type that adds
`[[Construct]]`; `new` on it delegates the same way with the new target. Everything that can run script is therefore
dialect bytecode, and the image holds it.

Internal slots of the wrapper, promise, bound-function and iterator objects are private elements keyed by agent-wide
private names (`src/object/islots.def`), so no heap type is needed for each. The dialect reads and writes them
with the slot instructions under the internal-slot brand. A slot holding `undefined` is absent.

The decisions that a reader may overrule:

- `Function.prototype.call` and `apply` stay native routines: each already answers a delegate, which is the tail
  call of clauses 20.2.3.1 and 20.2.3.3 (no frame stays under the callee), for any number of arguments, so a dialect
  form would only add a frame and a copy. `apply` reads an array-like itself while that runs no script; one with an
  accessor or a `length` that is no Number is read by the routine `apply_array_like` into an array of the engine's own
  (at most 65,536 elements, the RangeError of too deep a stack past it), which then tail calls `apply` again.
- The kernel `error_create` is total over its operands (a non-object prototype gives an object with none), as every
  kernel is, so that its gate row may feed it any operand.

- A String wrapper is a String exotic object (`src/object/string_object.c`): the string is in the `[[StringData]]` slot,
  its code units answer as read-only enumerable integer-indexed properties (`[[GetOwnProperty]]`, `[[DefineOwnProperty]]`
  and `[[OwnPropertyKeys]]` of clause 10.4.3), and `length` is an ordinary own property. `%String.prototype%` is one,
  holding the empty string. A read of `"s".length` counts the code units without making a wrapper; every other property
  of a string primitive is read on a wrapper with the primitive as the receiver (clause 6.2.5.5), also through `s[k]`.
- Array and string iterators are ordinary objects with the `[[IteratedObject]]`, `[[ArrayIterationKind]]` and
  `[[ArrayLikeNextIndex]]` slots. An array iterator is exhausted when its index is -1 and keeps the array it iterated
  (the specification drops it), because a slot holding `undefined` is absent and the slot is what tells the two
  iterator kinds apart. `Array.prototype[@@iterator]` is the function `values`.
- A bound function (`src/builtins/builtins.c`) is a native function whose target, bound `this` and bound arguments are
  in the `[[BoundTargetFunction]]`, `[[BoundThis]]` and `[[BoundArguments]]` slots. The kernel `bound_unwrap` resolves a
  whole chain of binds at once, polled: no step of it is observable, so a chain takes neither a frame nor a handle per
  bind. A call is then a delegate to the final target; a construct (a bound function of a constructor has
  `[[Construct]]`) is the routine `bound_construct`, which constructs that target with the new target the chain
  leaves. Its `length` and `name` are defined by `Function.prototype.bind` in the dialect (clause 20.2.3.2) after the
  kernel `bound_function_create` makes the object.
- `%ThrowTypeError%` is one frozen function a realm, the getter and setter of `Function.prototype`'s `arguments` and
  `caller` and of the `callee` of an unmapped arguments object (clause 10.2.4). A plain sloppy function has own
  `caller` and `arguments` properties instead ("`caller` and `arguments`").
- The own keys of an intrinsic are in the order of its table's rows, which follows V8's where the specification fixes
  none. The global object's order is the tables' section order.
- `Object.is`, `Function.prototype.toString`, the `Boolean.prototype` and `Symbol.prototype` methods, `Symbol.keyFor`
  and `Error.isError` are kernels bound directly as the functions.
- Dynamic code is compiled by one kernel, `compile_source`, which parses a string, compiles it and answers a function
  object that runs it in the current realm's global environment. Indirect `eval` compiles an *eval* unit (kind EVAL: its
  `this` is the global object, and `var` and function declarations it makes are deletable). An eval unit that declares
  a lexical binding, or any declaration in strict code, needs a new environment that the compiler does not lower yet and
  ends the run with the unsupported reason; a direct `eval` is likewise not built. The `Function` constructor validates
  the parameter and body strings as separate pieces (`glecma_parse_dynamic_function`, so that a body cannot close the
  parameter list), wraps the assembled text as a parenthesized function expression and evaluates that as a script, so
  the function is an ordinary closure over the global environment. The one visible departure is that the name
  `anonymous` is bound inside the new function (a named function expression's own binding), where the specification
  gives the function the name without the binding. Dynamic code is always compiled lazily, whatever the mode.
- The gate rows of `tests/data-kernels.tsv` gained two operand kinds: `bigint` (a BigInt of the row's unit count in bits)
  and `script_function` (a script function whose source has that many code units), for the kernels that read them.
- Promise and the job queue are described in "Promises" and "Jobs and the host's operations".
- The test host's `$262.evalScript` runs a script as a nested run in the realm of the `$262` it belongs to, so its
  exceptions, its jobs and its limits are the run's; `$262.createRealm` makes a realm with the host installed. A function
  of a second realm runs in its own realm ("A function's realm").
- Compound assignment and the update operators evaluate a computed key once: the base is checked for `null` and
  `undefined` first, then the key is converted to a property key one time, and the read and the write use that key
  (clauses 13.15.2 and 13.4). A quoted index key in an object literal (`{"6": x}`) is the index key `6`, as `{6: x}` is.
  `a?.b()` and `(a?.b)()` call `b` with `a` as `this`, and `(null?.b)()` calls `undefined`.

## Destructuring, iteration, spread and BigInt operators

**Patterns** lower through one routine family in the compiler, used by declarations, assignment, parameters and catch
parameters alike, so that iteration and destructuring have one implementation for classes and generators to reuse. An
array pattern takes an iterator (`GetIterator`), steps it per element, and keeps a `done` flag: a normal end closes the
iterator when the flag is clear, and a FINALLY handler closes it with the throw flag set when an element's default or
target throws, so the error of `return()` never replaces the error in flight. An object pattern calls
`RequireObjectCoercible`, converts a computed key once (`ToPropertyKey`), and `CopyDataProperties` with the keys
already named excluded gives its rest element. The excluded keys are compared as property keys: `1`, `'1'` and `1n` leave
out the one property.

**for-of** uses the same machinery: the loop is a FINALLY region whose exit paths (`break`, `return`, a `continue` to an
outer loop, a throw) close the iterator, while a `continue` to the loop itself and an exhausted iterator do not. A
`let` or `const` head is entered once for the right-hand side (every name dead) and then as a fresh scope per
iteration. **for-in** is two delegates, `ForInPrepare` (lists the keys once, own first, prototype keys not shadowed or
repeated, symbols skipped) and `ForInNext` (skips a key deleted before its turn).

**Parameters.** A list with a default, a pattern or a rest element is non-simple: its names start uninitialized (a
read before the initialization is a ReferenceError), an unmapped `arguments` object is created before the first
parameter runs, and `CreateRestArray` builds the rest array from the arguments the call kept.

**Spread** in an array literal is the delegate `ArraySpread`; in a call it builds one array and calls `CallSpread` or
`ConstructSpread`. The kernels `args_from_array` and `rest_array` are polled and work in proportion to the elements.

**Templates.** `GetTemplateObject` builds the cooked and raw arrays once per site per evaluation record, freezes both,
and caches the object on the record, so a site yields one object however often it runs.

**BigInt operators.** An operand that is an object is converted to a primitive first (the dialect routine), then the
instruction runs again on primitives. Multiplication, division, remainder and power are the incremental kernel
`bigint_arith` (see "Incremental kernels"); addition, shifts and the bitwise operations are polled; `bigint_compare` compares a BigInt exactly with a BigInt or a Number. Mixing a BigInt with another
type, `>>>`, division or remainder by zero, a negative exponent and a result over the size cap are errors.

**Annex B.3.2.** In sloppy code a plain function declared in a block also has a var of its name, assigned when the
declaration is reached. A generator's or an async function's declaration has none: the name ends with its block. The parser
says which it is in the declaration's event (`GLECMA_BDECL_FUNCTION_OTHER`).

**Annex B.3.4.** A catch parameter that is a pattern does not let a block-level function of the same name hoist past it.

**Assignment to an unresolvable name** in strict code resolves the reference (`CheckGlobalBinding`, which answers whether
the global object has the binding) before the right-hand side runs; the right-hand side then runs, and only after it
does an unresolvable reference throw the ReferenceError (clause 13.15.2, then PutValue), so a right-hand side that
creates the global does not make the assignment legal and its side effects still happen. The answer is kept in a slot and
tested after the right-hand side.

**Parameter scope.** A function whose parameter list holds an expression (a default, a computed key in a pattern, or any
initializer) has a second scope for its body, so a closure made in the list sees the parameters and never the body's
`var`s (clause 10.2.11 step 28). The parser reports it as a scope of its own kind (`GLECMA_BSCOPE_BODY`) around the
block of the body; a function without such a list has none and its body is the function scope. Every `var` and every
function declaration of the body is declared in the body scope (the scope's `var_scope`); a `var` with the name of a
parameter, or of `arguments`, starts from the parameter's value. The body's lexical declarations share that one scope:
the spec's third environment, for lexical declarations of sloppy functions, is observable only through direct `eval`,
which is not built (the ledger names it), and a story that builds it can split the scope at `GLECMA_BSCOPE_BODY`. A
plain `var arguments` makes the function need the arguments object as if it had been referred to (clause 10.2.11 steps
15 to 22).

**Call expressions as assignment targets** (Annex B.3.8, sloppy code only) are early errors in strict code and, in
sloppy code, a ReferenceError at run time after the call has been made and before the right-hand side or the update's
operand is read (`INVALID_ASSIGNMENT_TARGET`).

**The per-iteration environment of `for (let ...)`** is copied once before the first test as well as before each
iteration (clause 14.7.4.2 step 4), so a closure made in the initializer holds the first iteration's bindings.

**A finish that allocates.** No finish of a story-5 instruction allocates: `GetIterator`, `IteratorStep`,
`IteratorClose`, `ArraySpread`, `ForInPrepare`, `ForInNext`, `CopyDataProperties` and `CheckGlobalBinding` store words
or slots a routine answered and break, so none re-pushes a step-finish record, and no test of that rule is owed for them.
The refusal sweeps of the story-5 programs (`Lazy.EveryAllocationOfTheStory5ProgramsRefusedInTurn`) would see one that
began to allocate, as a lost value, a step run twice or a catchable error. Only `IntrinsicGetMethod`'s TypeError
allocates in a finish, and it was there before the story.

**A refused allocation while the built-in image is read.** The image is read the first time a routine is delegated. A
refusal there is a refused allocation like any other (the step runs again, or the run ends with the memory unwind, never
catchable); it was once remembered as an image that cannot be read, which ended the run as unsupported and never read the
image again. Registering a routine again replaces it, so a retry after a partial read is safe.

## Kernels

A kernel is script-free C work with a row in `src/interp/kernels.def` (id, entry, class, work unit, arity and the
catalog's effect columns) and a gate row in `tests/data-kernels.tsv`. A kernel never calls script and never calls an
internal method that could dispatch to an accessor, a Proxy or a host override; it holds values in handles only; and
when an allocation is refused it answers "refused, nothing changed" so the instruction takes the allocation poll and
runs again. `KernelCall` runs one by number and puts its status in a raw slot as a plain number: DONE (0), THREW (1),
RETRY_MEMORY (2), UNWIND (3), MORE (4) and NOT_APPLICABLE (5). A `Switch` on the raw slot branches on it, and a
status the code does not handle is a decline the code spells out; the dialect never spells NOT_APPLICABLE.

There are three classes. A BOUNDED kernel does at most one poll interval of work whatever its operands, so it never
polls. A POLLED kernel's work grows with its operands, so it reports that work to the runtime poll. An INCREMENTAL
kernel does at most one interval's work a call, keeps its progress in a heap object and answers MORE; a loop of
bytecode drives it, and the loop's back edge is a real poll.

A work unit is target independent (elements, string code units, bytes, bits or source code units, never machine
words or limbs), so the fuel a kernel charges is the same on a 32-bit, a big-endian and a 64-bit target.

### The poll interval and the fuel per work unit

The engine fixes a poll interval of 4096 work units and 16 work units per fuel (`src/interp/kernel.h`). A kernel
reports its work as it goes, and every whole interval it has done takes the runtime poll with 256 fuel; the remainder
below an interval is part of the instruction's own cost, which is why the fuel is the same whatever the operand's
alignment. A runtime poll can only vote to unwind: a pause the budget votes there is deferred to the next poll of a
guest frame (the interpreter counts the deferral), because a native's C frame cannot be paused.

Measured with `bench/kernels.c` (an operand of 1,048,576 code units, nine repeats, the build image, an x86-64 host
under other load):

| Work | ns per work unit |
| --- | --- |
| compare or equal, both Latin-1 (a library `memcmp` a chunk at a time) | 0.035 |
| compare or equal, any UTF-16 operand (a loop over code units) | 0.44 |
| concat, both Latin-1 | 0.50 |
| concat, one or both UTF-16 | 0.98 to 1.10 |

An interval is therefore 0.14 us of the fastest work and 4.5 us of the slowest, and a runtime poll taken in a
kernel costs about what the loop's own poll does (81 ns over the plain run in `bench/interp.c`). The interval is long
enough that the poll is under 2 percent of the slowest work and short enough that a pause or an unwind waits at most a
few microseconds; against the fastest work (a Latin-1 compare) the poll is the larger part of an interval, which
costs nothing a user can see because that work is over in under a microsecond per interval. The interpreter's own
instruction costs 14 ns (the loop of `bench/interp.c`, one fuel an instruction), so 16 work units a fuel bills the
slowest kernel work at about the time an instruction of the same fuel takes (about 17 ns), and bills faster work
more: fuel bounds the slowest time and never under-bills it by more than a quarter. The kernel gate
(`make check-kernels`) asserts both figures, that every poll sits under a kernel entry, that every entry has its row,
and, for every gate row, a verdict under a tiny fuel scope (the fuel charged past the scope's budget is at most one
interval's) and under a small memory budget.

Measured after the dialect, the image and the delegating instructions were added (the same bench, the same image, an
x86-64 host under other load): the plain loop of `bench/interp.c` is 13.3 ns an instruction (14.0 before), the pause
cost 73 to 80 ns a poll over the plain run, and the kernels as in the table above. An instruction that never delegates
pays nothing for the delegating ones: the decline test is the same test the fast path already made.

**An operator over a long string.** An instruction works on a string without a poll only when the string is shorter than an
interval. `+` of two strings, an equality or a relation of two, and every conversion of one to a Number (arithmetic, `==` against a
Number or a Boolean, a relation, an array's `length`, `ToLength`) run the kernels `string_concat`, `string_equal`, `string_compare` and
`string_to_number` past that length. A pause voted inside one is taken at the next instruction, and a request to terminate ends the run
inside it. A numeral is read a unit at a time into a buffer of 800 digits and a mark for what follows them, which is all the exact
result can depend on, so `Number`, `parseFloat` and `parseInt` need no copy of the text and have no last step that grows with it.
Measured on an x86-64 host at the longest string the default options allow, 2^30 - 1 digits: `+s` was 4.3 s with no poll inside, and
its longest wait is now 0.3 to 8 ms on a host under load (the time between two polls is 20 us of work); `parseFloat` polled while it
looked for the end of the numeral and then read it in 1.5 s without one.

**A long string as a property key.** To be a key a string is made an atom, which hashes all of it and compares all of it with an atom
that has its hash and its length. A string that is long and is no atom yet is therefore never converted by an instruction
(`glecma_fast_to_property_key` declines it): the instruction first runs the kernel `string_to_key` on the slot the key is in, which
leaves the atom there, and goes on as for any key. `Symbol.for` interns its key the same way, so its registry compares no text. A name
that a computed key gives a function is built by `string_concat` when it is long. A name written in the source is not covered: it is
hashed in one step each time it is used, and `literal_length` bounds it.

**Operations that walk an object.** `[[OwnPropertyKeys]]` of an ordinary object, an array, a String object or a typed array with more than 4096 keys is
the kernel `own_property_keys`, whose sort of a map's indices is by their bytes and so has a bound on each step. Lowering an array's
`length` past more than 4096 elements is the kernel `array_truncate`; the elements go before `length` is lowered, so a run that is
ended inside has an array with elements missing at its end and never one with an element past its `length`. What still takes one step
is a copy of a store of words: a vector that grows or becomes a map, a dictionary that grows, a table of atoms that is built again.

### Incremental kernels

Multiplying, dividing or raising two BigInts of 2^30 bits, or writing one in decimal, takes far longer than a pause may
wait, and none of these can be cut by the elements of an array. They are INCREMENTAL kernels over the resumable operations
of `math`: `bigint_arith`, `bigint_to_string` and `bigint_from_string`. One call asks the arithmetic for 28,672 bits of work,
which stops at the first of its quanta past that, and does at most 65536 bits a call, counted in bits of the target-independent work `math` reports,
never in limbs. Then it answers MORE, or the result.

What an unfinished operation holds is in a heap object of its own type, the progress (`src/bigint/progress.h`): the
resumable state and the scratch limbs as plain bytes, and two traced slots, one for the cell the result is written in and one for the cell read.
Nothing in it is an address, so a collection between two calls may move it and all it names, and an image may be taken of a
heap that holds one. The operands are not in it; the loop passes them again.

An operator runs its first increment inside its own instruction, so a small operand costs no call and no progress object.
When that answers MORE the instruction delegates to a dialect routine whose loop calls the kernel until it is done, and the
loop's back edge is a poll of a guest frame, where a pause is honored. The built-ins call the kernels from such a loop
directly. A result past `bigint_bits` is refused, as a RangeError, from the operands' lengths wherever these decide it, before the work.
`Bignum.OneCallDoesAtMostTheStatedWork` measures the bound with operands at the cap, and `make check-kernels` fails when
this section and `src/interp/kernel.h` state different figures.

`string_normalize`, `string_case_map` and `string_collate` are incremental kernels over `unicode`'s bounded operations. One call asks
for 4096 code units and does at most 8192 code units a call: the library goes on past what it was asked for to the end of the piece it is in, by a bound it
states. `Kernels.AStringKernelStopsWithinItsBoundOnTextAtTheCap` measures it.

## The host API (the design)

The embedding API follows the specification's own structure, so that a host
can be checked against ECMA-262 rather than against this library's habits:

- **Agent** - one runtime-core context. An agent cluster (a page and its
  workers, a server and its worker threads) is a context group.
- **Realm** - a global object and its intrinsics. A host can create several
  realms in one agent (iframes, a privileged shell realm beside a page).
- **Script and module records** - parse, link and evaluate as separate steps,
  so that a host can report early errors before running anything and load a
  module graph asynchronously.
- **Host hooks**, each one of the specification's host-defined operations:
  enqueueing promise jobs (the host owns the event loop and decides when the
  job queue drains), loading an imported module, tracking unhandled promise
  rejections, deciding whether a string may be compiled (`eval` and
  `Function` under a content security policy), `import.meta` properties,
  `FinalizationRegistry` cleanup scheduling, and the clock and random source
  (`Date.now`, `Math.random`), which the host supplies so that a run can be
  deterministic and replayable.
- **Values across the API** are handles in scopes that the collector sees,
  never raw pointers into the heap.
- **Results.** A failure of the API itself (a bad argument, an exhausted
  allocator, an exceeded limit) is a `GLECMA_Result`. An exception thrown by
  script is not a library failure and has no `GLECMA_Result` of its own: the run
  answers runtime-core's `GRCORE_ERR_GUEST`, and the thrown value is available to
  the host as a handle with the throw site in a failure record
  (see "The interpreter"). A script's
  syntax or early error is `GLECMA_ERR_SYNTAX`, so that "this is not valid
  ECMAScript" is distinct from ill-formed text (`GLECMA_ERR_CORRUPT`) and from
  a caller's mistake (`GLECMA_ERR_INVALID`).

## Decisions about the built-ins, and what was rejected

The decisions the standard library rests on, one paragraph each, with the alternatives that were turned down. Where a
section above or below describes the result, it is named.

**Built-ins take three layers.** Engine code that can run script is bytecode, written in the internal dialect and compiled
ahead of time; script-free work proportional to the data is in C kernels; a C fast path serves a common case that needs
no script and either completes or declines before anything observable has happened. Engine code in C never runs script.
All three are registered through declarative property tables that a gate compares with a fresh realm and with the
catalog (see "The internal dialect", "Kernels", "The minimal intrinsics"). *Rejected:* a resumable state machine in C for
every built-in (several hundred of them, each a place for a value in a C local to go stale); C that recurses into script
(a C frame under a callback cannot pause, be saved or move); hand-written registration calls per property (nothing can
check them, and creation order becomes accidental); a table generated from the edition's text (there is no form of it to
generate from).

**Every unspecified choice is in one table** ("Implementation-defined behavior"), and a gate requires a line for every
clause that leaves one. A limit a script can meet is a catchable `RangeError` only when it is a static cap; a budget (fuel,
memory, a request) is never catchable, so that a handler cannot spend it again.

**`stack` is an own data property of an error, on by default, under a realm option.** It is formatted from a structured
trace captured at construction, by a script-free formatter a host will be able to replace (see "Stack traces").
*Rejected:* an accessor on `Error.prototype` (`captureStackTrace` needs an own property, and code that copies an error
reads own properties); no `stack` (unusable for diagnosis); `captureStackTrace` under an option of its own (it is useless
without `stack`); formatting inside the engine with no hook (a host could not map sources); deferring the string until it
is read (it needs the frames kept alive, and the cost of building it has not been measured).

**`Math` is correctly rounded.** Every function calls `math`; no number a script can see comes from the platform's C
library, and a gate fails a reference to it. *Rejected:* the C library's functions (they differ by platform and version);
reproducing another engine's approximations bit for bit.

**Comparison and case mapping use the root locale.** `localeCompare` is root collation by the Unicode Collation Algorithm,
with the table passed to `unicode`'s collator as an argument so that another locale changes no interface; the locale case
methods are the mappings without a language. *Rejected:* code-point order of the normalized strings (it puts `Z` before
`a`); code-unit order (not even aware of canonical equivalence); the Default Unicode Collation Element Table (a different
order from every engine's root locale); a collator written here.

**Jobs are frames the run's entry drains.** Reaction jobs, resolving functions, combinator element functions and the
asynchronous built-ins are dialect closures, generators and async functions in one first-in, first-out queue for each
agent; what a host replaces is the queue and its policy, never a C frame under a job. *Rejected:* a queue per realm; a
second queue for `Atomics.waitAsync` or finalization; reaction jobs as C functions with captured state; one replaceable
drain function.

**One pattern engine, and the legacy statics as an extension.** `RegExp` compiles and matches only through `regex`, and a
match is work charged in the context's fuel, so an exhausted budget ends the run and is not catchable. The legacy static
properties that every browser has and old pages read are provided per realm, disabled for subclasses and other realms,
with an option to turn them off (see "Regular expressions"). *Rejected:* omitting them; a version without those
restrictions (a match would leak across realms); a second matcher here for anything `regex` lacks; a catchable exception
for an exhausted budget; converting a subject to UTF-8 (lone surrogates and a code-unit `lastIndex` cannot be expressed).

**Dates are read and written by `chron`, in UTC without a zone.** The host gives a realm its zone and clock; the library
never reads the machine's. `Date.parse` reads the Date Time String Format, what `toString` and `toUTCString` write, and a
fixed legacy grammar of the forms the browsers agree on (see "Date"). *Rejected:* defaulting to the machine's zone (the
same script would answer differently by machine); a date parser here; accepting whatever another engine accepts.

**Shared memory is one context group's.** A shared block is a region owned by the group, never traced and never moved;
every access goes through `runtime-core`'s primitives, sequentially consistent for `Atomics` and word-wise for plain
access; a wait parks the context, and a request or a terminate reaches it (see "Data blocks" and "Atomics"). *Rejected:*
a shared collected heap between agents; private atomics or a private futex here; a mutex and condition variable for waits
(a terminate could not reach a blocked agent).

**Unbuilt work never passes a test.** A stub ends a run with the limit result and the engine reason `unsupported`, which
no handler catches and the test host scores as pending. The only work not built is `import()` and `import.meta`, and a
gate holds the reason to them. *Rejected:* a stub that throws an exception (a negative test would pass on it).

**A capability the suite lacks is added to the sibling library that owns it.** No fallback, approximation or private copy
stands in here: text, collation and case are `unicode`'s, numbers and digits `math`'s, dates and zones `chron`'s, locale
data `locale`'s, base64 and hex `cutil`'s, waits and atomics `runtime-core`'s.

**The `toLocale*` results are what ECMA-402 answers with no options**, not the fallback form the edition permits, so that
an internationalization layer extends the methods and never changes what they return (see "Number, BigInt and Math",
"Date"). Arrays join with `","`, as the browsers do. *Rejected:* returning the `toString` forms; formatting here from a
copy of the patterns; reading a host's locale before there is a layer for it; building the root locale into `math`,
`unicode` or `chron`, which would give a second entry point for every other locale.

## Implementation-defined behavior

What the edition leaves to the implementation, and what this library chose.

| Item | Clause | Choice |
| --- | --- | --- |
| The digits `toFixed` and `toExponential` accept | 21.1.3.3, 21.1.3.2 | 0 to 100. The 17th edition fixes the range; an implementation may no longer extend it |
| The digits `toPrecision` accepts | 21.1.3.5 | 1 to 100, fixed by the edition as well |
| `toString(radix)` of a Number that is no integer, radix not 10 | 6.1.6.1.20 | The fewest digits that read back as the Number |
| `Number.prototype.toLocaleString`, `BigInt.prototype.toLocaleString` | 21.1.3.4, 21.2.3.2 | What ECMA-402 answers for the locale `und` and default options (see "Number, BigInt and Math") |
| Text of more than 20 significant digits read as a Number (`Number`, `parseFloat`, `parseInt` in any radix) | 7.1.4.1.1, 19.2.4, 19.2.5 | Every digit counts, and the result is rounded once; the edition would allow the rest to be read as zeros, and an approximation in some radices |
| `String.prototype.localeCompare` | 22.1.3.12 | The root collation of the Unicode Collation Algorithm with the attributes CLDR's root gives; an unpaired surrogate as an unassigned code point (see "String") |
| `toLocaleString`, `toLocaleDateString`, `toLocaleTimeString` of a Date | 21.4.4.38 to 21.4.4.40 | The default fields as American English writes them, arguments ignored (see "Date") |
| `toLocaleUpperCase`, `toLocaleLowerCase` | 22.1.3.27, 22.1.3.26 | What `toUpperCase` and `toLowerCase` answer: the mappings without a language |
| The longest string | 6.1.4 | The option `string_units`; past it, a RangeError before anything is allocated |
| The order in which `sort` and `toSorted` compare, and what an inconsistent comparator gives | 23.1.3.30.1 | A stable merge sort that takes the runs a list has and merges them in the order of powersort (see "Array"); an inconsistent comparator gives some order of the same elements |
| `Array.prototype.toLocaleString` | 23.1.3.32 | The separator is `","` with no space, in every locale, as the browsers have it; each element's `toLocaleString` is called with no argument |
| An array inside its own `join`, `toString` or `toLocaleString` | 23.1.3.18 | The empty string, as every browser has it; the edition's steps would not end (see "Joining"). `flat(Infinity)` of an array that holds itself is a RangeError at the call depth, there and here |
| `sort` of an object whose length is one or less | 23.1.3.30 | The object, with nothing asked of it but its length, as every browser has it and the draft of the next edition says; the 17th edition reads the element and writes it back (see "Sorting") |
| `Math.random` | 21.3.2.28 | xoshiro256++, one generator for each realm (see below) |
| NaN payload bits, where code can see them (a NaN written to a buffer) | 6.1.6.1 | The canonical quiet NaN (`0x7FF8000000000000`, `0x7FC00000` as a binary32), whatever NaN was read or computed |
| `**`, `Math.pow` and the approximated `Math` functions | 6.1.6.1.3, 21.3.2 | `math`'s functions, correctly rounded, so the bits are the same on every platform |
| The byte order of a typed array's elements | 9.6 (agents), 25.1.3 | The platform's own, which `DataView` overrides as its argument says |
| The global object and `this` at the top level | 9.3.1, 19 | An ordinary object whose [[Prototype]] is `%Object.prototype%`, with no property beyond the edition's and Annex B's; a host adds its own |
| A host's own private names | 7.3.29 | HostEnsureCanAddPrivateElement allows every object (an internal seam; no public hook yet) |
| Jobs: order and where they run | 9.5, 9.5.1, 9.5.5 | One first-in, first-out queue for each agent, drained by the run; the job callback hooks are internal and do nothing |
| Agents and clusters | 9.6 | One agent to a `runtime-core` context; agents of one context group may share memory (see "Data blocks" and "Atomics") |
| When a FinalizationRegistry's callbacks run, and in what order | 9.9.4.1, 9.12 | After the promise jobs, when the drain finds no other; the oldest registry first, its oldest dead record first (see "Weak references") |
| Which early error a text with several is refused for | 11.1.6 | The first the parser meets, and only that one |
| The `debugger` statement | 14.16.1 | With no debugger attached, nothing; with one, the pause it asks for |
| `eval` and `Function` | 19.2.1.1 | Every string compiles: there is no host hook to refuse one yet |
| The text of a built-in function | 20.2.3.5 | `function name() { [native code] }` |
| Error messages and codes, and `stack` | 17 | Messages are this library's, each with a stable code; `stack` is described under "Stack traces". A syntax or early error is always a `SyntaxError`, and no host error stands in for one |
| `for`-`in` order | 14.7.5 | The object's own keys first in [[OwnPropertyKeys]] order, then each prototype's that no earlier object had, symbols skipped; the list is made when the loop begins, and a key deleted before its turn is skipped |
| `caller` and `arguments` of sloppy functions (the web's, not the edition's) | 17.1 | Own data properties read from the running stack, never a strict function (see "`caller` and `arguments`") |
| Legacy `RegExp` statics (not the edition's) | 22.2 | On, per realm, with a realm option to turn them off (see "Regular expressions") |
| The longest buffer | 25.1 | The engine option `buffer_bytes`; its default is the edition's own bound, so the memory budget is what refuses |
| Resizing and growing a buffer | 25.1.3.8, 25.2.2.4 | The engine does it (HostResizeArrayBuffer and HostGrowSharedArrayBuffer are left unhandled) |
| The extra time `Atomics.wait` adds to a timeout | 25.4.3.14 | None |
| A front-end cap met at run time (`eval`, `Function`, `new RegExp`, `JSON.parse`) | 17 | A catchable `RangeError` with a stable code |
| What a refused and repeated step costs | - | It is charged, and allocates, again; only an incremental kernel keeps its progress, so a comparison of fuel is made only where progress is kept |
| The current time, the zone, the zone's name, `Date.parse`'s other grammar | 21.4.3.2, 21.4.4 | See "Date" |
| `[[IsHTMLDDA]]` | B.3.6 | No object has it but the test host's `$262.IsHTMLDDA` |

## Number, BigInt and Math

**Each function is two parts.** A function that takes an argument is a unit of the internal dialect, which checks the receiver
and converts the arguments in the edition's order, and a kernel that is given primitives. The predicates
(`Number.isFinite`, `isInteger`, `isNaN`, `isSafeInteger`), the two `valueOf` methods and `Math.random` run no script whatever they are given, so the
kernel is bound directly.

**Conversions.** Every digit read or written is `math`'s: the exact value of the double decides a tie in `toFixed`, `toExponential` and
`toPrecision`, so `(1.005).toFixed(2)` is `1.00`. No conversion reads the C library's locale; the suite of the numbers runs
again under a locale whose decimal separator is a comma (`make check-number-locale`).

**`Math`.** `Math.pow` and `**` are one function of `src/interp/convert.c`, which answers NaN for a base of 1 or -1 where IEEE 754's
`pow` answers 1. The elementary functions are those of `math`, which are made to return the double nearest the exact value; that is not proven for every
argument of every function (`pow` and `atan2` among them), and `math`'s documentation says for which it is. `Math.f16round` rounds once, from binary64 to binary16.
`Math.sumPrecise` and `Math.hypot` of more than two arguments add into an exact accumulator, one value at a time, which a progress
object holds between two values. A 32-bit x86 build computes in SSE2 registers (`tools/check-arch-flags.sh`), because the x87's
registers would round a sum or a product twice.

**Fast paths.** A function of `Math` called with exactly the Numbers it takes, `isNaN` and `isFinite` of a Number, `toString` in radix 10 and
`toFixed` of a Number, and `parseFloat` and `parseInt` of a string of at most 256 code units run their kernel at the call, with
no dialect frame (`src/builtins/builtins.c`; the figures are in `documentation/benchmarks.md`). Any other call takes the unit.
`testBuiltinfast` runs each program both ways and requires one answer.

**`Math.random`.** The edition asks that the functions of two realms give distinct sequences. Each realm has a xoshiro256++ generator
whose four words of state are in the realm's own cell. They are made at the realm's first call by SplitMix64 from draw 1 + r of the
context's seed (runtime-core's `grcore_context_seed_draw`), r being the realm's ordinal, so the same master seed and the same order of realms give the
same sequences, and draw 0 stays the hash seed's. No clock is read, there is no option that seeds one realm, and the generator is
not for secrets.

**`toLocaleString`.** The answer is ECMA-402's for the locale `und` with default options: the root locale's decimal pattern, groups of three and at most
three digits of fraction. `locale` holds the root locale's pattern, symbols and digits, `math` has the formatter, and this library
passes the first to the second; it formats nothing and holds no locale data. The arguments, which the edition reserves for
ECMA-402, are ignored, and are not converted.

## String

**Each method is two parts**, as a number's is: a unit of the dialect that checks the receiver, converts the arguments in the
edition's order and dispatches a pattern through its symbol, and a kernel over strings and Numbers. Searching, building, trimming, splitting,
well-formedness and the HTML methods are polled (`src/interp/kernel_string.c`). Normalization, case mapping and collation are incremental
(`src/interp/kernel_unicode.c`). `string_iterator_next` is bound directly. `replaceAll` with a function finds a match, calls the function and goes on; the
edition finds every match first, and since a string cannot change nothing can tell the two apart.

**Searching.** The search compares at each place in turn, which is the quickest way for nearly every text. When that has compared more
than four units a place it changes to the two-way method (Crochemore and Perrin, 1991), whose comparisons are at most twice the text's length
whatever the text and the pattern are, and which needs no table that grows with the pattern. A search from the end reads both backwards.

**A pattern's symbol.** `match`, `matchAll`, `replace`, `replaceAll`, `search` and `split` ask a pattern for its method only when it is an
object, as the 17th edition says; V8 13.6 still asks a primitive's prototype. A pattern that is not a regular expression is made one by `match`,
`matchAll` and `search` (RegExpCreate, see "Regular expressions").

**Unicode.** Normalization and case mapping are `unicode`'s, at the version `glecma_unicode_version` names; the identifier rules and the
`regex` library read the same version, and `StringBuiltins.OneVersionOfUnicode` fails when they do not. Case mapping is the full one, without a language: a string can
grow, and a sigma that ends a word is the final one, however many marks lie between it and the word's letters. `make check-ucd-strings` asks
every row of `NormalizationTest.txt`, `UnicodeData.txt` and `SpecialCasing.txt`, and every code point they leave out.

**`localeCompare` and the locale case methods** answer for the root locale, as ECMA-402 would for `und` with default options. The order is the
Unicode Collation Algorithm's over the root table that the `locale` library holds. The engine passes the table and the default
attributes to `unicode`'s collator at each comparison, and neither library has a table built in. The arguments ECMA-402 gives a meaning to
(the locale, the options) are reserved by this edition, and are not looked at, so an invalid one throws nothing. An unpaired surrogate is ordered as an unassigned code
point: after every letter and Han character, by its value.

**Fast paths.** `charCodeAt`, `codePointAt` and `charAt` of a string at a Number, `indexOf` of two strings of at most 256 units, and `slice` and
`substring` that give at most 256 units run their kernel at the call.

**Cells.** `string_prototype_initial` is valid while every property of `String.prototype`, and its prototype, is the one the realm was
made with; `string_iterator_initial` while `String.prototype[Symbol.iterator]` and `%StringIteratorPrototype%.next` are. Compiled code will guard on
them; nothing reads them yet.

## Array

**Each method is a unit of the dialect** that takes the edition's steps one for one: what a proxy, a getter, a species or a changed
length can observe is the edition's, `make check-node-arrays` and `testArraybuiltins` hold it. The kernels (`src/interp/kernel_array.c`)
only leave out, or do together, steps that nothing can observe, and reach elements through the element layer alone (`make check-elements`).

**Lengths.** A length goes to 2^53 - 1, and an index past 2^32 - 2 is an ordinary key. Where the edition asks HasProperty of each index and does
nothing for an absent one, `array_next_index` and `array_previous_index` answer the next index that is there, for a receiver
whose [[HasProperty]] is the Ordinary one all along its chain. So the work of a walk is in proportion to the elements, whatever the length
says. For any other receiver, a proxy on the chain among them, they answer the next index and every step is taken. `find`, `includes`, the methods that
copy (`toSorted`, `with`) and the iterators read an absent index as `undefined`, one step each, since the edition reads it. A walk of a
sparse array sorts its indices once; a callback that keeps adding elements ahead of the walk has them sorted again each time.

**Runs.** `shift`, `unshift`, `splice`, `copyWithin`, `slice`, `concat`, `fill` and the last part of `sort` take one step generally, and then ask
`array_copy_run` or `array_fill_run` for the rest. A run is taken where both arrays are plain: nothing watches them, their elements are in
vectors, an element that is written is there, or is added past the end with no indexed property on the chain, and `length` follows. It
ends at the first element that is absent, and the general step goes on from there. After a run of none the next 16 steps are general. A run
that is refused memory part way answers how far it came, so no element is moved twice.

**Sorting.** The elements are collected first, and the sort works on the list, so nothing a comparator does to the array changes what is sorted.
A receiver whose length is one or less is returned with nothing else asked of it, so a frozen array of one element is no TypeError: V8,
SpiderMonkey and JavaScriptCore do that, against the 17th edition, whose steps read the one element and write it back; web pages rely on it
([ecma262 issue 4101](https://github.com/tc39/ecma262/issues/4101)). It is what the browsers do that is followed here, not a later edition
ahead of time; the draft was changed to the same on 2026-12-17 ([pull request 4103](https://github.com/tc39/ecma262/pull/4103)).
The sort is a merge sort of the runs the list has, merged in the order of powersort (Munro and Wild, 2018), a run shorter than 16 being
made longer by binary insertion. It is stable, makes at most about n log2 n comparisons, and n - 1 for a list that is in order or in reverse.
With no comparator the order is that of the elements' strings by code unit (`array_compare_default`): two strings are compared as they are and
a Number by its digits; any other element is converted once, in order, before the first comparison. The edition converts at each comparison, and
leaves the comparisons to the implementation. `undefined` is never compared.

**Joining.** `join`, `toString` and `toLocaleString` collect the strings of the elements, one conversion each in order, and `array_join_copy` writes the
result once. When the length so far passes `string_units` the RangeError is thrown there, before the elements that follow are read. A
run of absent elements is one entry of the list, and the separators of a long one are written by the kernel.

This is one of two places where Array departs from the text of the 17th edition (the other is under "Sorting"). The steps for an array that holds itself recurse without end; V8, SpiderMonkey
and JavaScriptCore answer the empty string for an object whose join is under way, and programs rely on it. The committee has the change open,
[ecma262 issue 289](https://github.com/tc39/ecma262/issues/289) and [pull request 1518](https://github.com/tc39/ecma262/pull/1518), and test262 has
no case for it. Where the engines differ this follows the pull request, SpiderMonkey and JavaScriptCore: the object is looked for before its
`length` is read and the separator converted (V8 looks after both). The list is one for the three methods and for all realms of the agent, as SpiderMonkey and
JavaScriptCore have it (V8 keeps one for each realm). `array_join_enter` puts the object on the list, the agent's `joining` root, with the frame of the call; whatever
takes that frame off the stack, a return, an exception, or a limit that ends a nested run or the whole one, takes the object off the list
with it. If the edition comes to say something else, that is what this will do.

**Fast paths.** `push` of one value and `pop` of a plain element run at the call; an index an array has is stored by the fast [[Set]].

**Cells.** `array_prototype_initial` is valid while every property of `Array.prototype`, its `length` among them, and its prototype, are what
the realm was made with; `array_species` while `Array.prototype.constructor` and `Array[Symbol.species]` are; `array_iterator_initial` while
`Array.prototype[Symbol.iterator]`, `keys`, `values`, `entries` and `%ArrayIteratorPrototype%.next` are. Nothing reads them yet.

## Collections

**The ordered table** (`src/collection/table.c`) holds the entries of a Map or a Set in one cell: the entries in the order they were
added, one word each in a Set and two in a Map, and behind them the hash of each, the chains, and sometimes their numbers. An entry is found by
its hash and SameValueZero. Lookups, insertions and removals are of constant work, whatever the size.

- *A removed entry keeps its place*, as an element of the edition's list does (clause 24.1), and holds a sentinel no program value is. A
  zero word would not do: it is the Number 0, which is a key.
- *Growth is the only time entries move.* An insertion that finds no room copies those that are left to a table with room for twice as
  many, which grows, compacts or shrinks. The hashes are copied, so no key is read again; the old table is the collection's until the
  last entry is in the new one, so a run that ends half way, or a refusal, changes nothing. A removal that leaves a sixteenth of a large
  table in use makes a smaller one, or goes on without it if there is no memory.
- *The work is reported* while a key is hashed or compared, a chain is walked, removed entries are passed over and a table is
  copied. A key may be a string of 2^30 units, so no operation is bounded by a constant.
- The cap is the option `collection_entries`, on the entries that are left.

**The cursor** keeps its place while a program adds and removes: each entry has a number, one more than the entry added before it, and a cursor
remembers the number it is at. While nothing was removed the numbers are consecutive and are not stored. A table made anew stores them only when a
cursor is open and entries were removed; else it counts anew. The table counts the cursors that are open. One that is dropped half way is still
counted, which costs eight bytes an entry at the next copy and never a wrong answer. `clear` gives a new table that goes on counting, so a cursor
sees what is added after it. *Not done:* a link from each table to the one that took its place, which would keep every table alive as long as
the oldest iterator; and a list of the iterators, which would be walked at each copy.

**Map and Set** (`src/interp/kernel_collection.c`, clauses 24.1 and 24.2) keep the table in an internal slot. Every operation on a key is one kernel
that finds, makes room and stores; it makes its answer and whatever the change needs before the change, so a refusal is tried again from
the start and an ended run leaves the collection as it was. Whatever calls a program (the constructors, `forEach`, `groupBy`,
`getOrInsertComputed`, the seven set methods) is in the internal dialect, and walks a live collection with a cursor.

- `new Map(map)` and `new Set(set)` copy the table at once when no program could tell: the cell of the iterator (`map_iterator_initial`,
  `set_iterator_initial`) stands, the argument's prototype is the realm's own, it has no `@@iterator` of its own, and the `set` or `add` that was
  read is the realm's. The copy is refused when the new collection is not as it was made.
- The set methods read `size`, `has` and `keys` in the edition's order. `intersection`, `isDisjointFrom` and `isSubsetOf` walk the receiver as it
  is at each step; `difference`, `union` and `symmetricDifference` work on a copy.

**Images.** A table out of an image has its chains made again before they are read, since the hash seed may be another and the image's word is not to be
trusted. A header that does not fit the cell refuses the image.

## JSON

**The reader** (`src/json/reader.c`, clause 25.5.2.1) is a state machine over ECMA-404 whose whole state is a heap object: the innermost
container and the property its next value is for, the containers around it in a linked list of slot arrays, and where it is in the token being read. A
nesting costs no native stack, and a text of 2^30 units is read in parts of a bounded length, between any two of which the program can be
paused, collected or ended.

- *Nothing of a program runs.* The containers are the realm's own and their properties are defined, not set, so a `__proto__` in a text is a
  property as any other. Of two equal names the first gives the place and the last the value.
- *A part is a step at a time.* Each step allocates before it changes the state, so a refusal for memory leaves the reader at the last step it
  finished, and a repeated part goes on from there.
- *A long string is read twice:* once to its end, which gives its length and whether it needs sixteen bits a unit, and once to write it.
  One without escapes shares the text. A numeral's digits are taken one at a time by the converter that `Number` uses, which keeps as many as can
  matter, so no numeral is copied.
- *The cap* on containers inside one another is the limit `json_nesting`, 2^20 as it is: a RangeError. (V8 reads four times that; the cap is there so that a host can bound the memory a short text asks for.)

**The reviver** (clause 25.5.2.3) is walked in the internal dialect. With a reviver the reader makes a record beside each value, which has what the reader
gave and, for a primitive, where its text is. The third argument has `source` only if the value there is still the one that was read, by
SameValue. Records exist only when there is a reviver.

**`JSON.rawJSON`** (clause 25.5.3) reads its text with the same reader, and makes a frozen object with no prototype, whose internal slot `isRawJSON` and
`stringify` ask for.

**`JSON.stringify`** (clause 25.5.4) is in the internal dialect too, since a getter, `toJSON` or a replacer may run at any value; the text
grows as a rope. A string is quoted by one kernel, which measures and then writes. The objects being written are a
linked chain that a kernel searches, so a cycle is found where the edition finds it, and nesting is bounded by the call depth: a RangeError, as in the browsers.

- *A plain value is written at once* by a kernel, `json_plain`: objects of the ordinary type and arrays, whose own properties are all data and
  which find no `toJSON` on their chains, with nothing watched. No step of such a value runs a program or can be seen, and nothing is allocated while
  it is read. Anything else (a hole, an accessor, a wrapper, a proxy, a BigInt, a function) makes it answer that it does not apply, with nothing
  done, and so do more than 64 levels and more than a poll interval of text; the walk above then takes that object and asks again for the ones inside. After an answer
  of no it waits 1, 2, 4 and up to 64 objects before it asks again, so a value of which nothing is plain costs little more. A replacer, or a
  list of names, turns it off.
- *Array indices* are passed to `toJSON` and the replacer as strings, and are made strings only then.
- *The names a replacer array lists* are collected with a set, so a long list costs what it is long.

## Weak references

**The table of WeakMap and WeakSet** (`src/collection/weak_table.c`) is two cells. The first holds the pairs of a key and its value, which the
collector reads as an ephemeron table: a value is marked when its key is, so a key that only its own value reaches dies. The second is the
index: hashes, chains and the free pairs, plain data that no collection reads or writes.

- *A dead pair is noticed late.* The collector clears its two words and nothing else. It stays in its chain, where it equals no key, until an
  insertion finds no room: that counts the live pairs, and frees the dead in place or makes a table of another size. So the
  work of a collection does not depend on the chains, and an insertion's is constant when spread over those before it.
- *A key is hashed by its stable ID*, which an object or a symbol is given when it first is a key anywhere and which no collection changes.
- *The cap* is the option `collection_entries`, on the keys that are alive: at it the dead are looked for first.
- *An operation is one kernel*, as those of Map are: it finds, makes room and stores, with the answer made before the change.
- *Images.* The heap writes a pair whose key the image has not as no pair. The index is never trusted: the chains are made again from the
  pairs before they are read, and an index that is missing or of another size is replaced.

What can be held weakly (clause 9.13) is an object or a symbol that `Symbol.for` did not make. `new WeakMap(iterable)` always walks its argument; the
short way of copying a Map or a Set is for those alone, since a weak collection cannot be walked.

**WeakRef** (`src/collection/weak_ref.c`, clause 26.1) keeps its target in a weak cell. The object a WeakRef is made for, and one that `deref`
answers, joins the kept objects (clause 9.11): a chain in an agent root, which the drain empties when the script or a job has ended. The agent
counts how often it did, and a cell remembers the count at which it last joined, so it joins once a job however often it is asked. That
number means nothing in another agent, so a restore clears it.

**FinalizationRegistry** (`src/collection/registry.c`, clause 26.2) keeps its records in one cell, in the order they were registered: the held
values, which are strong; a state each; the chains of the unregister tokens; and at the end the targets and the tokens, which are weak.

- *A collection tells the table* which targets died, in plain C with the heap busy. It marks those records and counts them. It allocates nothing,
  follows no chain and calls nobody.
- *The search for cleanup jobs* comes when the drain finds no other job: if anything died since the last time, each registry with a dead record is
  given one job, the oldest registry first. So the callbacks come after the promise jobs, as they do in the browsers, in an order no address
  decides. The agent holds its registries weakly: one that no program reaches goes, and its callbacks never come (clause 9.9 allows it).
- *The job* (clause 9.13) takes the oldest dead record, calls the callback, and goes on until none is left. A callback that throws ends the
  job, and the rest of the records get another. A run that ends for good inside a job loses the one record whose callback was being called.
  A job that has begun, however it ends, makes the next search look at every registry again.
- *A growth* copies the records that are left. A target may have died before the copy or may die during it, and a collection reports a
  slot once: a record whose target reads as dead is marked in the new table, and the new table hears of the later ones itself.
- *An image* has no target that nothing else in it reaches, and no report says so. So the first use of a restored table looks at every record,
  makes the chains again and trusts neither them nor the counts; and a restored agent's first search looks at every registry.
- *The host* may take the jobs instead (`enqueue_cleanup_job`, HostEnqueueFinalizationRegistryCleanupJob). A registry has one job at most until that has begun.

## Regular expressions

**A RegExp object** is an ordinary object with one own property, `lastIndex`, and an internal slot holding its record
(`src/regexp/program.h`): the source, the flags as given and as bits, the program, the realm that made it and whether it was made for
`%RegExp%` itself. `compile` puts a whole new record in place by one store, so a refusal leaves the object as it was.

**The program** is what `regex` compiled: a cell of its own (`src/regexp/program.c`), shared by every object made from the same string with
the same `i`, `m`, `s`, `u` and `v`; `d`, `g` and `y` do not reach it. What `regex` owns lives in the context's allocator and is freed
by the cell's destroy hook.

- *Its bytes are counted as memory held outside the heap*, after the cell is reachable, as `64 * instructions + 8 * units of the pattern`:
  a figure of the program alone, so that when the collector runs, which decides what a weak reference answers, is the same on every
  target.
- *An image holds no program.* The snapshot writes the cell's two pointers as nothing, and the first use after a restore compiles it again
  from the source the cell keeps.
- *A literal* (clause 13.2.7.3) makes a new object each time it is evaluated, from the program its site made the first time. The unit's
  record keeps that program strongly: dropped by a collection, the fuel of a loop would depend on when collections run.

**Compiling** (`regexp_compile`) reads the pattern's own code units, copied first, since the compile asks the engine's poll as it works and a
collection may move the string. The work reported is one unit a code unit of the pattern and `regex`'s own count. A pattern is refused
with a RangeError, which the program can catch, when it is longer than `regexp_units` (2^20), has more groups than `regexp_groups` (32767),
nests deeper than 256 or than the native stack left allows, or compiles to more than `regexp_program` instructions (2^22). What `regex`
reports as a syntax error is a SyntaxError with its message.

**`source`** escapes a solidus outside a class and writes a line terminator as its escape (clause 22.2.6.13.1), reading the string an
interval at a time, since a literal's may be long.

**A match** (`regexp_match`, clause 22.2.7.2) is `regex`'s own search over the subject's code units, sticky ones anchored at `lastIndex`. It is
incremental: a call does at most 4096 units of `regex`'s work and reports them, and the loop around it is where a pause or a fuel scope
takes hold. Its progress is a **match cell** that holds the search, the program and the subject; the subject's address is read at each
call, since a string may move or change its form. The cell is allocated before the first step, so nothing is allocated after a step that
found something. A search that runs out of memory is dropped and begun again, and the work it had reported is not reported twice. A run
that did little work is kept on its program for the next match; one that did more is freed, since its stacks grow with its work. An image
holds no run.

With `u` or `v`, a `lastIndex` between the halves of a pair takes the character it belongs to; `index` and the matched substring begin at
`lastIndex`, as the text has it. No limit of `regex` on steps, backtracking or memory is set: fuel and the context's memory budget end a
search.

**The methods that run script** (clause 22.2.6) are written in the builtins' dialect in the clause's order: `@@match`, `@@matchAll`,
`@@replace`, `@@search`, `@@split` and the RegExp String Iterator, which `String.prototype.match`, `matchAll`, `search`, `replace`,
`replaceAll` and `split` call. `GetSubstitution` for a RegExp is in the same dialect; the pieces of a replacement are joined once, at the end,
with the string length limit held as they are collected.

**The legacy static properties** (`RegExp.$1`, `input`, `lastMatch` and the rest, an extension a realm can be made without:
`GLECMA_EXTENSION_REGEXP_LEGACY_STATICS`) read the match of the last successful RegExpBuiltinExec **in the realm that ran it**, whatever object
it ran on: a subclass's match updates them, and one on another realm's object updates the running realm's, as V8, SpiderMonkey and
JavaScriptCore do and unlike the proposal, which disables them. The match cell keeps its subject; a string is cut only when a getter asks.
Only that realm's `%RegExp%` is a receiver of them, and with the extension on `compile` refuses an object of another realm or a subclass, as the
proposal says.

**`RegExp.escape`** is one polled kernel over the code points of the string, run once to measure and once to write.

**The short cut of `exec` and `test`.** When the argument is a String, `lastIndex` is an own data property holding an integer from 0 to
2^31 - 1 (writable, if the flags store it), and, for `test`, the object would run the realm's own `exec` (no `exec` of its own, the realm's
`RegExp.prototype` as its prototype, and the `regexp_prototype_initial` cell standing), the call is done in C: one step of the search, the
result built, and only then `lastIndex` and the legacy statics stored. A search that one step does not decide, and any refusal, declines with
nothing a program can see changed; the fuel of the step is spent all the same. Three cells are kept for each realm:
`regexp_prototype_initial`, `regexp_species` and `regexp_string_iterator_initial`.

**Every match at once.** For an object with the realm's `RegExp.prototype` as it was made, nothing of its own that the clauses read, and a
writable `lastIndex`, `@@match` with `g`, `@@replace` with `g` and `@@split` find their matches in one incremental kernel
(`regexp_match_all`): no script can run between two of them. Split searches forward instead of trying each place with `y`, takes no match
that begins at the end of the string, stops at its limit, and leaves the legacy statics as the clauses' own loop would. A `limit` that is
an object, and an empty string, take the long way.

## Data blocks

The bytes of a buffer (clause 6.2.9) are a **data block** (`src/buffer/block.h`): a counted header and its storage, both outside the
heap and both from the group's uncounted base allocator, because a block may outlive the buffer object, the agent and the context that
made it. What it costs is carried beside it as a charge, and at every instant exactly one payer carries it: a context, the group's
in-flight total, or nobody here (a shared region charges its cluster, a host's block charges what the host likes).

| State | Who may change it | What frees it |
| --- | --- | --- |
| Paid by a context | That context's owner thread | Only that thread can drop the last reference |
| In flight, with a hold on the group | Whoever has the only right to adopt it | Any thread |
| A region, or a host's | Never changes | Any thread |

While a buffer object refers to a block its context pays. When the object lets go and others still hold the block, the charge moves to
flight first and the reference is dropped second, so a foreign thread never meets a charge only the owner may settle. The group's hold
is given back last of all, since the group may be destroyed the moment it is gone.

**A block another holds never moves.** A holder on another thread may be reading. A growth past the capacity, or a shrink, of a block
with more than one reference makes a new block and copies; the holder keeps the bytes it had and stops seeing the script's writes.

**The slack is zero.** Every byte from the length to the capacity is zero, and there are at least eight, so a masked position is
readable at any width and a growth cannot show what a shrink gave up. A block of a fixed length reserves nothing more. A resizable one
has whole page granules, grows by an eighth at least when it has to move, and gives back what a shrink frees. Its maximum is not
reserved: the storage may move, and a budget would be charged for bytes the program never uses.

**What a refusal is.**

| Refused | Answer |
| --- | --- |
| A length or a maximum above `buffer_bytes` | RangeError, `BUFFER_BYTES` |
| One no address space here holds: 2^47 on a 64-bit target, 2^31 on a 32-bit one | RangeError, `BUFFER_IMPOSSIBLE`, before any allocation is tried |
| The block's bytes, by the budget or by the allocator, after a collection and a second try | RangeError, `BUFFER_IMPOSSIBLE`, with no pause and nothing changed |
| Anything beside the bytes (the block's header, an object, a handle) | As every allocation: the allocation poll, or the end of the run |

The edition throws a RangeError for a block that is impossible to create (clause 6.2.9.1), and the browsers throw one for an allocation
that fails; to end the run there would stop a healthy program that asked for too much. A block never uses the budget's reserve: served
from it, a block a little over the budget would stop the program where a larger one only throws. The budget's refusal count does not rise
for a block, so the engine keeps its own (`blocks_refused`). If memory is gone altogether the RangeError cannot be made either, and that
refusal ends the run.

**Pressure.** The heap sees a buffer of a gigabyte as one small cell, so external memory says itself when it is taken: past 32 MiB since
the last collection, or past what survived that one if it was more, a collection runs before the memory is asked for. The bytes are
counted once they are had, so a refused block and a retried step count nothing. In a deterministic context the threshold is the constant,
and only a collection that decides weak references starts the count again, so the schedule follows the program and nothing else; a
collection after a refusal decides none, because the refusal depends on the host.

### Shared blocks

A shared block's storage is a region of the cluster (runtime-core, `b/region.h`): reserved at its maximum, committed as it grows, and
never moved or made shorter, so an agent that read an old length may go on inside it. Each agent keeps a table of the regions its buffers
have met, with **one block for a region**; two buffers share memory exactly when their blocks are the same pointer. The table has a
reference of its own to each block and attaches the region to the context.

| Step | What happens |
| --- | --- |
| A buffer is made here, or arrives from another agent | The table is asked first; a region it lacks is attached and gets its block |
| A buffer object dies | Its reference is dropped, and nothing else: the agent may be gone, and a region with an interrupted wait cannot be detached |
| The next request for external memory after a collection | Blocks with only the table's reference are detached and let go |
| The agent ends | The table's references are dropped; the context gives its attachments back |

The small allocations (the table's room, the header) come before the region, which is made once. The reservation, the pages and the
cluster's limit are the block's bytes: refused twice, with a collection and a sweep of the table between, they are `BUFFER_IMPOSSIBLE`.

**A region's bytes count towards the collections of every agent that attaches it**, and a growth towards those of the agent that grows
it. An agent that only received buffers and dropped them would otherwise keep them all, since its cells are few and small, and the
cluster's limit would refuse the agents beside it. One limit is left. Only the agent that was refused collects, so it can still be
refused for what another holds as garbage; there is no request that asks a peer to collect. A host that runs agents close to their
cluster's limit collects in the others when one reports `BUFFER_IMPOSSIBLE`.

## ArrayBuffer objects and their bytes

An ArrayBuffer (`src/object/buffer_object.h`) is an ordinary object with one reference to a data block and its maximum length. It is
the only thing in the heap that refers to a block. Whoever needs the bytes asks the object each time, because a detach, a transfer or a
resize changes what the answer is. A detached buffer has no block and keeps its maximum; detaching it again is no error, since clause
25.1.3.5 has no step that refuses.

**The detach key.** `DetachArrayBuffer(buffer, key)` throws a TypeError, `BUFFER_DETACH_KEY`, when the key is not the block's, and
changes nothing. Only a host's block has one, compared by address; an engine block's is undefined. It is how a host keeps a script from
taking memory the host still uses.

**In an image** a buffer is whether it was detached, its length and its bytes. The restored block is charged to the destination context.
A host's block and a shared one refuse the image: bytes cannot make them again.

**One layer** (`src/buffer/element.h`) turns a position into an address. `make check-buffers` fails any other file that names a block's
storage. The layer is right about four things that a kernel's own `base + i` would each get wrong:

- *Masking.* The caller compares the index with the length of its view. The layer then masks the final byte position against the number
  of positions at which the element fits in the whole buffer. One rule serves a typed array, a DataView and an atomic operation at any
  offset, and what a mispredicted check can reach is bytes that script reads through the view's `buffer` anyway. A buffer with no such
  position has a pad of the agent's own as its address.
- *Sharing.* A shared block is read and written by runtime-core's relaxed operations, whole at an aligned position. At an unaligned one,
  which only a DataView asks for, it goes byte by byte; the edition lets that tear.
- *Alignment and byte order.* An unaligned access copies the bytes. An element is in the host's order.
- *Overlap.* `MOVE` is as if through a copy of the source. `FORWARD` ascends and sees its own writes, so a forward overlap repeats,
  which `slice` onto its own buffer requires.

A **witness** is one read of a buffer's base and length, and everything about a view derives from that one read. It dies at an
allocation, a poll, a host's callback and a return to script; a kernel takes a fresh one after each.

**A NaN read from a buffer becomes the one NaN** before it is a value (`src/buffer/convert.h`). The value word keeps its tags in NaNs, so
a payload that a program wrote as integers and read as a float would otherwise be a pointer of its choosing. A copy between two views of
one element type moves bytes and keeps the payload.

**In script** (clause 25.1; `src/builtins/routines.js`, `src/interp/kernel_buffer.c`) the order of the steps, and every step that may
run a program's code, is the routine's; the kernels make, resize, move and copy. After each step that may run a program's code the
routine measures the buffer again. A kernel still checks the range it is given, and declines one that is outside: a measurement that a
routine forgot is an engine failure that a test sees, and never an address outside the block.

- *The constructor* converts the length and the maximum, compares them, and only then reads the prototype. The bytes come last.
- *`transfer`* moves the engine's own block to the new buffer: the same block when the length stays, whoever else holds a reference to
  it, and otherwise the block resized, or a copy when somebody else reads it. A host's block is copied into one of the engine's and
  given back. Whatever can refuse does so while the source still has its bytes.
- *Bytes that cannot be had* are a RangeError script can catch, at once, with nothing changed: the length is past the `buffer_bytes`
  cap or the address space, or the allocator or the budget has no room for them after a collection. No pause asks the host for more.
  The object, the block's header and the error itself are allocations like any other, whose refusal no script sees.
- *Work* is counted when it is done: a megabyte zeroed, copied or moved costs the fuel of a megabyte, and a refused one nothing.

### SharedArrayBuffer

A SharedArrayBuffer is the same object with a brand of its own: a reference to a shared block, and a maximum. The two brands refuse
each other's methods. A SharedArrayBuffer is never detached, so it always has its block. Its length only grows, so a length that was
read once stays inside it, whatever another agent does.

**The host grants it.** A runtime-core context without `GRCORE_CAPABILITY_SHARED_MEMORY` has the constructor, as the edition requires,
and calling it with `new` is a TypeError, `SHARED_MEMORY`, before any argument is converted. A context has nothing by default, and a
deterministic one cannot be granted this.

- *`grow`* converts the length and then asks the region, which puts the growths of all agents in an order. The one that comes second
  with a shorter length is a RangeError, and with the same length succeeds.
- *`slice`* must refuse a species constructor that gives back the same memory. Two objects may have one block, since a buffer that went
  to another agent and came back is another object, so the blocks are compared and not the objects. It always calls the constructor
  it finds.
- *Pages that cannot be had* are a RangeError at once, as for an ArrayBuffer. They count against the cluster's limit, not the
  context's budget.
- *An image* refuses a SharedArrayBuffer: its memory belongs to a live cluster.

## Views: typed arrays and DataView

The twelve typed arrays are one brand and DataView is another (`src/object/view_object.h`). A view holds its buffer object, the byte
it starts at, and its length, or that it tracks the buffer's. It keeps no address, no length of the buffer and no mark that the
buffer was detached.

**One read answers everything.** `glecma_witness_of_view` is IsTypedArrayOutOfBounds, TypedArrayLength, IsViewOutOfBounds and
GetViewByteLength (clauses 10.4.5 and 25.3.1) in one function. It reads the length of the buffer once and derives the rest, so no
two answers about a view come from two lengths. A detached buffer puts its views out of bounds. A tracking view does not count a last
element that is there in part. The bounds are compared by division, so that no length wraps into a small one.

**The internal methods** (clause 10.4.5) differ from the ordinary ones for a *numeric* key: an index, or a string that is the text a
Number has ("-0", "1.5", "Infinity"; not "1.0"). The test allocates nothing: the first unit rules out almost every name, and the rest
are converted to a Number and back. A numeric key never reaches the prototype, whether or not the element is there. A write to an
element that is not there answers true and does nothing.

**A value is converted before the index is looked at**, and also when the index was never valid. A value whose conversion can run a
program's code is therefore the work of a routine, `typed_array_set_element`: it converts, and then a kernel looks at the view
afresh. Script that detached or shrank the buffer in the conversion turns the write into nothing.

**Keyed access by a Number** (`ta[i]`) is answered before the Number is made a property key, which would make an atom of every index
from 2^32 - 1 on. Whatever is not an element that is there takes the general path.

**The keys** are the indices of one read of the length, then the object's own. A list of keys has at most 2^32 - 1 members; a view
with more elements is a RangeError, before anything is allocated.

**Over a SharedArrayBuffer** the views are the same objects, and three things differ.

- *The order in which a length is read.* The edition reads the length of a growable buffer for the access of one element, and for
  `get` and `set` of a DataView, without an order, and everywhere else with a sequentially consistent read: a getter, the validation
  of a method and its later look, a constructor, the keys. So an agent that was told of a growth in any way at all sees it in the
  next `length`. The caller of the witness names the order. A kernel that looks again after a poll only asks whether its range is still
  there, which needs no order. A shared block can report each read to a test, which holds every operation to its order.
- *Whole elements.* Another agent sees an element's old value or its new one. Copies therefore go by the widest element that both
  places and the count are multiples of, and never by bytes; a forward copy onto its own buffer too, where the distance is a
  multiple of the same width. An array as a whole is not atomic: a sort reads its elements, sorts them privately and writes them back.
- *Preventing extensions.* A view of a fixed length over a shared buffer can lose no element, because the buffer never shrinks, so
  it may become non-extensible. Over a resizable ArrayBuffer it may not.

### Atomics

`Atomics` is an ordinary object. A routine validates the array, converts the index and compares it with the length from before, and
converts the values; then a kernel (`src/interp/kernel_atomics.c`) looks at the array again, since a conversion may have changed
its buffer, and does one operation.

- *One operation, once.* The handle of the answer, and the BigInt it may be, are made before the operation, and the BigInt is filled
  afterwards. A call refused memory has therefore changed nothing, and a call that changed something cannot be refused.
- *The order* is that of one total order of all such operations: each is one sequentially consistent operation of runtime-core
  on the element. On an ordinary buffer it is a load and a store, because no other agent sees that memory, and storage given by
  a host need not be aligned.
- *An element that is there in part.* The 17th edition compares only the position with the length of the buffer, which an element cut by
  `resize` passes. The kernel asks for the whole element and throws the same RangeError.
- *A lock.* `Atomics.isLockFree(8)` is false where eight bytes take a lock (32-bit PowerPC). The narrower operations do not take
  it; the memory model promises nothing about a race between operations of different widths.

**Waiting.** `Atomics.wait` is an incremental kernel that sleeps instead of working. Its first call makes all it needs, enters the queue
of the place, and sleeps in runtime-core (`grcore_wait`), where the comparison and the queueing are one step under the region's mutex.

- *A request ends the sleep and not the wait.* The kernel answers that there is more to do, the loop that drives it polls, and the kernel
  sleeps again. All that time the agent keeps its place in the queue, so a notify that comes while the run is paused is
  found when it is resumed, and an agent that is woken for any other reason is still ahead of those that came later.
- *The deadline* is fixed at the first call. A pause is part of the timeout, and a wait never ends before it.
- *The end of a run* takes the agent out of the queue.
- *A collection in the wait* is one in the middle of a job: the kept objects stay, and a cleanup job for what has died comes after the script.
- *Nesting.* Code that runs while the agent is in the queue (a debugger's evaluation in a pause) cannot wait: a TypeError.
- *An agent that may not block* gets a TypeError after every conversion, whatever the element holds. The context's right to
  block is the edition's [[CanBlock]].

`Atomics.notify` wakes the oldest first, at a cost that depends on how many it wakes.

**Waiting without blocking.** `Atomics.waitAsync` queues a place under a token (`grcore_wait_async`), and `interp/async_waits.h` keeps, for each
token, the promise and the deadline. Its rules:

- *All is made first.* The promise, the row and the job that would resolve it exist before the wait is queued, so nothing that follows can be
  refused. A token that has been taken from runtime-core is known to nobody else, and losing it would leave the promise pending for ever.
- *Settling* happens before the queue of jobs is looked at, each time. It takes the tokens that a notify has ended and ends the waits whose time
  is up; when both happened to one wait, whichever was first in runtime-core counts. A notify posts a request to the agent. Its handler spends the request and
  marks the agent, before the tokens are taken: a notify that comes in between posts it again.
- *Whose notify it was.* The edition resolves a waiter of the notifying agent inside `Atomics.notify`, and any other by a job.
  runtime-core says of each token which it was. (Engines differ here; this one follows the edition.)
- *A timeout of 0* is answered at once and is never queued, so no notify counts it.
- *No image.* The memory and the place in the queue belong to a live cluster. A pending wait therefore holds its buffer, which refuses an image.
- *The pump* waits while such a wait is not settled, and no longer than until the next deadline. One with no time left still looks at the
  requests, so a host that only ever pumps without waiting is told of a notify too.

**A refusal of the cluster's.** The memory limit of a cluster covers all its agents. When it refuses a compile or a kernel, the agent collects,
sweeps the regions it no longer refers to, and tries once more before its host is asked. Only the agent that was refused collects, so garbage
that another agent holds can still refuse it: a host that limits a cluster should leave room for that.

### Typed arrays in script

The twelve constructors are one unit, `builtin_typed_array_constructor`, whose `data` is the element type. `src/buffer/kinds.def` is the
one list of the types: a name, the intrinsic, the width, and whether the elements are BigInts. `%TypedArray%` makes no object.

**A unit reads a length after the last step that may run script, and gives the kernel a range.** `typedarray_length` answers undefined
for a value that is no typed array, -1 for one out of bounds, and the length otherwise: it is ValidateTypedArray, and it is asked
again after every conversion, callback and constructor call. The forms of the constructor (clause 23.2.5.1) differ in when the prototype is
read: before the argument is looked at when it is an object, after its conversion when it is not. An iterable is read to its end
before the bytes are had; an array-like is read element by element, each stored before the next is read, so a conversion can change
what comes after it. `from` does the same between the calls of its mapper.

**Elements from one type to another** are the work of `typedarray_convert`. Two arrays of one type are a copy of bytes. For two types
within one buffer the edition reads a copy of the source, and here none is made. Let g(i) be the place where element i of the target
starts less the place where element i of the source does. Going up is right at i when g(i + 1) <= 0, and going down when g(i) >= 0.
g is linear in i, so each holds on one side of a point: a wider target is written down from the end to the point and then up from
the start to it, with at most one element between them that is read first and written last; a narrower one down from the point, then
up from it. So the operation needs no memory and cannot be refused. The one operation whose result the edition defines by its own
writes (`slice` into a view of the same buffer) asks for the other mode, in which an element is read after those before it are written.

**The species.** `buffer_species` answers the intrinsic constructor, with no property read, when the cell `typedarray_species` stands, the
object's prototype is the running realm's own of its type, and the object has no property of its own. Otherwise the unit reads
`constructor` and `@@species` as the edition has it. The second condition is what sends a subclass's object to the general path.

**The methods that call nothing back** convert their arguments, measure the array again, and give a kernel what is left of the range.
`typedarray_fill`, `typedarray_reverse` and `typedarray_search` go over it in parts and look at the view anew after each poll, since a
host may change a buffer there; what is no longer there is passed over. A search turns the value it is given into the bits an
element of the type would have, and answers at once when no element can equal it: 1.5 is in no Int8Array, a Number in no BigInt64Array.
Either zero is both, and only `includes` finds a NaN. An index that the length had and has no more reads as undefined, which `includes`
finds and `indexOf` does not.

**The methods with a callback** take the length once, before the first call. An element that is gone by its turn reads as undefined, and
one that a growth adds is not visited. `map` makes its result before the first call and `filter` after the last, from a list of what was
kept; each element is stored by the ordinary conversion, which may run a program's code and is followed by a look at the array.

**The iterators** are those of arrays, made by `_routine_array_iterator`; a kind three greater says that the array is a typed one. `next` then
asks the view for its length, so a `length` property of the array's own is not read. A typed array out of bounds is an error each time
`next` is called and does not end the iterator, which goes on when the array is back in bounds; one that has ended stays ended.

**The sort with no comparator** is `typedarray_sort`. It copies the elements out as unsigned integers whose order is the wanted one (a
signed type has its sign bit turned, a floating one every bit of a negative and the sign bit of any other, and every NaN is the
greatest), sorts by their bytes from the least, and writes them back. That is linear in the length and compares nothing. Its
memory is twice the elements' bytes, from the agent's allocator, had before anything is written: a refusal is the engine's own, and
the instruction runs again. Bytes are counted instead, and 64 elements or fewer are sorted by insertion on the C stack. With a
comparator the elements are read into a list, which the merge sort of Array.prototype.sort orders, and written back one by one.

**`with`** looks at its index again after the value is converted, and copies the elements that are still there. One that is not reads as
undefined, whose conversion makes a zero, a NaN, or, for a BigInt type, a TypeError that goes to the caller. The 17th edition asserts there
that nothing is thrown; every engine throws, and later text agrees with them.

**The matrix.** `tests/data/builtins/typed-array-matrix.js` runs every operation that can run a program's code with each place where it can
as a hook that changes the buffer once, in seven ways, over six types and four kinds of view, and compares the answer, the order of
what ran and the bytes left with a model: the clause's steps over a plain array, with no typed array in it. A step that uses a length from
before a call shows as a cell.

**DataView.** The accessors are three units, `builtin_data_view_get`, `builtin_data_view_set` and, for the BigInt types,
`builtin_data_view_set_big`, whose `data` is the element type. They convert the index, then the value, and only then measure the view: one
that is out of bounds is a TypeError, an index past it a RangeError. The kernels `dataview_get` and `dataview_set` load or store the
element's bits and turn them round when the order asked for is not the host's; the turn is of the integer, so a NaN's payload never
passes through a floating register. The getters `byteLength` and `byteOffset` throw for a view out of bounds, where a typed array's answer 0.
Each accessor has a fast path that gives the same kernel the arguments as they are; the kernel declines, before any effect, an index
that is not an integer inside the view, an order that is not a Boolean or absent, and a value that has still to be converted.

**Base64 and hexadecimal.** The six methods of `Uint8Array` (clause 23.3) are units that check the receiver and the text, read and check the
options, and give the rest to four incremental kernels of `src/interp/kernel_codec.c`. The alphabets, the white space and the rules of the last
group are `cutil`'s, whose resumable decoder is written to the edition's FromBase64 and FromHex; one call looks at 4096 characters, or encodes 4098 bytes,
whole groups of three. What goes in and out of a view passes through the stack, so the element layer alone touches the buffer.

A text of one step is decoded before anything is made. A longer one is given a buffer of the most it can come to, which no script has seen, and
that is cut to size at the end. Where such a buffer cannot be had, or is past `buffer_bytes`, the bytes are counted first and the text is gone over again: so
an error of the text comes before one of the length, and a text that is mostly white space is not refused for its length. `setFromBase64` and `setFromHex` write what stood
before an error, as the edition says.

A pause between two steps may run other code, so each step looks at the view again. A decode whose target became shorter ends there, as if it were full, and
says how much it wrote; an encode whose source became shorter is the TypeError of a view out of bounds. No program can see either without a host that
runs code in a pause.

**`length`.** A read of a property named `length` answers the length of a typed array without calling the getter, when the read would have
found that getter: the array has no property of its own, its prototype is the running realm's of its type, and
`typedarray_prototype_initial` stands. Anything else is looked up. The loop over an array reads it before each element.

**Cells.** `typedarray_prototype_initial` is valid while each of the thirteen prototypes has the properties and the prototype the realm
was made with, and none of the twelve has been given a `length`, which would be found before the getter. `typedarray_species` is valid while `%TypedArray%[Symbol.species]`, `ArrayBuffer[Symbol.species]` and the `constructor` of the twelve prototypes and
of `ArrayBuffer.prototype` are the realm's, and the twelve constructors still inherit the first: one that is given a `@@species` of its own,
or another prototype, spends the cell. `typedarray_iterator_initial` is valid while `%TypedArray%.prototype`'s `[Symbol.iterator]`, `values`,
`keys` and `entries` are the realm's; `next` is the arrays' own, which `array_iterator_initial` has.

## Date

Date (clause 21.4) is built on `chron`: its calendar, its time zones, its clock, its Date string forms and its pattern formatter. The engine
computes no date of its own, holds no zone data and reads nothing of the machine: not its zone, not `TZ`, not the process locale, not the
wall clock.

### The zone and the clock of a realm

A realm is given a zone and a clock by the host, in `GLECMA_RealmOptions` (`zone`, a `const GCHRON_Zone *`; `clock`, a
`const GCHRON_Clock *`). Both are borrowed: the database that owns the zone outlives the realm.

- **No zone is UTC.**
- **With no clock the realm does not know the time:** `Date.now()` is NaN and `new Date()` is an Invalid Date. The library does not read the
  wall clock by itself; 0 would be false, and a throw would break a program that only logs. A clock that fails, or answers outside the range
  of time values, is the same. The instant is rounded down to the millisecond. A clock is C code of the host, called while the engine
  runs, and may not call the engine. `glecma_realm_now` is the only place that reads one.
- A record from a caller built against the first version of the options (through `extensions_off`) has no zone and no clock; a longer
  record is taken only when every byte past what the library knows is zero.

**In a heap image** a realm holds its zone's restore identifier (`gchron_zone_restore_id`) and never its rules or its address, and no form
of the clock. A take is refused for a zone whose identifier is longer than `GCHRON_ZONE_ID_MAX` or that has none (a machine's zone file with
no name), rather than read back as UTC. Before the settle the host gives the agent a zone database (`glecma_agent_set_zone_db`) and a clock
(`glecma_agent_set_restore_clock`); `glecma_agent_settle_restored` finds each realm's zone by its identifier, so **the same image under a newer
release of the time zone database has the newer rules**, and gives the clock to each realm that had one. A settle that cannot find a zone
fails (`glecma_agent_unrestored_zone` says which) and may be done again. The identifier is read from the image as untrusted text.

### The object and local time

A Date is an ordinary object whose [[DateValue]], a time value or NaN, is in an internal slot. Its arithmetic is in `src/date/date.h`, its
kernels in `src/interp/kernel_date.c`; the steps that run script (the conversions of arguments, their order, `toJSON`, `@@toPrimitive`) are
in the dialect. A method reads the zone and the clock of **its own realm**, whoever calls it.

A realm caches the interval between two transitions in which one offset holds, so a run of getters searches the zone once. A local time that
a zone repeats is its earlier instant, and one it skips is read with the offset before the transition (clause 21.4.1.26).

### Text

`Date.parse` and the one-string constructor are `chron`'s grammar of `Date.parse`: the Date Time String Format and a fixed legacy grammar
that reads what `toString` and `toUTCString` write, seconds of an offset included, so `Date.parse(d.toString())` is `d` whenever `d` has no
milliseconds. The units are read where they lie, in one call that cannot be suspended (about 0.6 ms for a million units, `bench/builtins.c`); the work is reported before it, and a string of more
than 2^20 code units is NaN (only a comment in parentheses could be that long and still be a date).

`toString` and `toTimeString` write the zone's long name in English in parentheses, from `locale`, as the browsers write it for an English
user. The season asked for is the one with clocks ahead, found from the offsets on either side of the instant: the time zone database's
daylight flag marks Ireland's winter, and Morocco's Ramadan, whose clocks are behind. Where CLDR has no name the offset is written
(`GMT-05:00`); with no zone, or UTC, `Coordinated Universal Time`. The name is of the zone's present group whatever the instant.

`toLocaleString`, `toLocaleDateString` and `toLocaleTimeString` have no ECMA-402 here: they ignore their arguments and write the default
fields in the realm's zone as American English does (`1/2/2025, 3:04:05 PM`), which is how the browsers and Node answer when no locale is
chosen. The patterns are `locale`'s (`gloc_english_default_date_patterns`). Number and BigInt use the root locale's decimal pattern, which
writes what American English writes, so an Array's `toLocaleString` reads as one locale's text. The formatter uses native stack; with less than 16 KiB left, or allowed by
`glecma_engine_set_run_time_limits`, they are a RangeError.

### What the edition leaves open

| Point | Choice |
| --- | --- |
| The current time | The realm's clock, rounded down to the millisecond; NaN with none |
| Local time zone | The realm's zone; UTC with none |
| Name of the zone in `toString` | CLDR's English long name; the offset in force where there is none |
| Strings that are not the Date Time String Format | `chron`'s fixed legacy grammar; NaN otherwise |
| `toLocale*` | American English, arguments ignored |
| `MakeDay` of a month that begins outside the range of time values | Any finite day count, as the browsers have it; a year beyond ±1,000,000 or a month beyond ±10,000,000 is NaN |

## Built-ins and the suite libraries they will use

Each of these becomes a declared dependency in the commit that first uses
it, not before:

| Built-in | Library | Why |
| --- | --- | --- |
| Identifiers, `String.prototype.normalize`, case mapping | `unicode` | `ID_Start`/`ID_Continue`, normalization forms and case tables, from the Unicode version the edition names |
| `RegExp` | `regex` | Its ECMAScript front end, legacy and Unicode modes |
| `Number.prototype.toString`, `parseFloat`, numeric literals | `math` | Shortest round-tripping decimal and correctly rounded decimal-to-double |
| `toLocaleString` of Number and BigInt | `locale` | The root locale's decimal pattern, symbols and digits, passed to `math`'s formatter |
| `toLocale*` of Date, the zone's name in `toString` | `locale` | English's default date patterns and zone names; root's day periods |
| `Math` | `math` | The elementary functions, with the bit-exactness rule above |
| `Date` | `chron` | Calendar arithmetic and local time zone offsets |
| Objects, strings, environments | `runtime-heap` | The collected heap |
| Compiled code | `runtime-jit` | The baseline tier |
| Debugging | `runtime-debug` | Optional; the debugger attaches through the descriptor |

`JSON`, the string algorithms, and the abstract operations are written here
from the specification.

## How it will be tested

- **test262**, pinned (see "test262"): the conformance score is the in-scope
  tests that pass, with the out-of-scope tests listed by reason.
- **Unit tests** that cite the clause they test, so that a test states a
  requirement rather than the code's current behavior.
- **Fuzzing** of the tokenizer, the parser and the compiler with libFuzzer,
  each harness with a seed corpus that `make test` replays, and a campaign of a
  day per harness at the close of each milestone.
- **A differential against another engine's behavior**: the outputs of an
  independent engine for the same program, used as an oracle. Its source is
  never read; only its answers are compared. For the front end it is a pinned
  Node, over test262, a real-world corpus, the fuzz seeds and generated
  programs (see "The Node differential").
- **Planted defects**: every gate is shown to fail on a defect put where it
  looks, by a registry that `make check-planted` applies (`tools/planted/`).
- **GC torture and a moving stack**: every suite that makes a heap also runs
  with a collection and a move of every object at every GC point and barrier
  verify aborting, and with a marking step interleaved at every GC point, under
  three page granules (built: see "The heap, and the rules the engine's code
  keeps"); with the interpreter, a guest stack that moves on every push joins
  them, so that a missing root fails a test instead of corrupting memory
  later.
- **Interpreter against compiled code**, once the JIT exists, compared frame
  by frame at every poll.
- **Sanitizers**: ASan with UBSan, TSan and Valgrind, each a make target. One
  test of the TSan run, two or more agents on separate threads making realms
  and collecting, is also part of `make test` (`make check-tsan-agents`, Linux),
  because nothing else in `make test` can see the agents sharing state.

**The two forms of the gate.** `make test` is what every change passes: the build, the unit suites, the structural and
table gates, test262 and the fuzz replay. Two suites take only some of their places there (`testRefusals` and
`testAdversarial`). `make test-full` is `make test`, those two suites dense (`test-refusals-dense`,
`test-adversarial-dense`) and the three gates that run the heap-making
suites again under the collector's instruments (`test-torture`, `test-mark-torture`, `test-weak-poison`), which are most of
the time; it runs when a group of changes is finished, and before that whenever a change touches allocation, a barrier, a
root or the layout of an object. It needs `RELOCATE_PREFIX`, as `test-torture` does. Nothing is in the short form only, and
nothing left the full one. Each unit suite is an arm of `test-units`, as each suite is of a torture gate, so the suites run
beside each other: an arm keeps its own log and prints it whole when the suite fails, the others still run, and the exit
status is the failure's; then `tools/check-arms.sh` compares the tests the arms completed with the tests the binaries
list, so a shard nobody ran is a failure too. Its selftest plants an arm that fails, crashes, hangs, runs nothing or is
missing. Measured on a 32-thread x86-64 host with other work on it (32 jobs, the build included):
`make test` 423 s, of which the unit suites are about 100 (454 s when they ran one after another); `make test-full` 1,868 s without the marking arms, which took 101 s on their own; 623 arms, the
longest 1,110 s. A long suite is cut into shards
(`TORTURE_SHARDS_<suite>` in the Makefile), each arm prints its seconds, and an arm has 1,800 s before it is stopped
as a hang. A shard is a share of the tests, so a long sweep is written as one test for each block of its work.

A sweep that refuses the n-th allocation of a program, or pauses it at the n-th poll, for every n, needs a fresh realm at
each step and no more than one realm made: what the steps differ in begins after it. So the machine is made once and each
step runs in a copy of the process (`tests/machine_copies.h`), which nothing it does can leave behind; a step that fails or
crashes fails its test. The sweeps written this way were compared with the ones that made a realm at every step over 34,343
steps: the program, the fault, its place, the outcome, the text and the count of points and of collections were the same at
each. Under torture they take 0.39 to 0.83 of the time, and the longest of them the least. A sweep of the making of a realm
itself, and one whose steps change what the realm is made with, make one at every step.

## Implementation rule

The engine is written from the specification. Nothing is copied, ported,
transcribed or closely paraphrased from another JavaScript engine, whatever
its license, and no other engine's source is read while this one is written.
Another engine's behavior may be used as a test oracle, as above.

## Errors

| Result | Meaning here |
| --- | --- |
| `GLECMA_ERR_INVALID` | A bad caller argument: NULL where a pointer is required, a NULL text with a non-zero length, an allocator with a NULL function, an offset that is past the end or inside a code point, a context the caller does not own, a context that is running, or one that does not hold the engine (`glecma_engine_find`) |
| `GLECMA_ERR_LIMIT` | A budget or limit refused the operation: a `GLECMA_Limits` field or an engine option, named in the failure record; the context's memory budget and reserve, with the limit name `memory`; the process's handle serials, with `handle_serials`; an agent's hash epochs and symbol serials, with `hash_epochs` and `symbol_serials`; for registration, the context's memory budget refused the engine table |
| `GLECMA_ERR_IO` | `glecma_source_dump`'s stream refused a write or a flush |
| `GLECMA_ERR_CORRUPT` | The text is not well-formed UTF-8; the failure record locates the first ill-formed byte |
| `GLECMA_ERR_OOM` | The allocator returned NULL. Source creation takes an allocator, not a context, so a runtime-core context's counting allocator refusing for the context's memory budget is reported here too; a host that passed one tells the two apart through the context |
| `GLECMA_ERR_INTERNAL` | The library's own invariant failed, including a runtime-core result this library has no counterpart for |
| `GLECMA_ERR_SYNTAX` | Appended after the shared nine: well-formed source text that is not valid ECMAScript for its goal, a grammar error or an early error. It departs from the suite's section 5 vocabulary, which calls a front end's compile error `ERR_FORMAT`, and its value is nine, as `GRCORE_ERR_GUEST`'s is, so a `GLECMA_Result` and a `GRCORE_Result` are never held in one variable (`core.h` says so) |
| `GLECMA_ERR_UNSUPPORTED` | A feature the build does not define: a name in a feature set that the build lacks (every non-empty set, today), which the failure record names; an operation a kind of stream cannot do (a seek or a size on a callback stream); and a heap the engine cannot attach to, its mode or its address range, which the failure record's `reason` names. It never means work not yet built: no such path remains |

Outputs are written only on success, and a refusal changes nothing.
