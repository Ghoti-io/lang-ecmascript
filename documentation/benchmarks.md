# Benchmarks

The harness is `bench/bench.c`. `make bench` runs every case; `make test`
builds it and runs it once on a tiny workload through the `check-bench` gate,
which also fails when `bench/` holds no source, so the harness cannot be
emptied without a test failing. The gate was seen to fail: with `bench/`
emptied, `make test` stopped at `check-bench` with "no benchmark harness
under bench/" and exit status 2.

## Cases

| Case | Unit of work | Input |
| --- | --- | --- |
| `calibration-xorshift` | one step of a serial xorshift64 chain; touches no library code | none |
| `source-decode-utf8` | create and release a source from each seed, UTF-8 | the seed set |
| `source-decode-utf16` | the same, from the seeds transcoded to UTF-16 | the seed set |
| `tokenize-utf8` | read every seed, already a source, to its end token by token | the five seeds (the decoder's three, `tokens.js`, `minified.js`) |
| `tokenize-utf16` | the same, from the seeds transcoded to UTF-16 | the same |
| `parse-utf8` | every seed (the same five) parsed to a tree with the tree builder; the clock stops before the trees are released | the five seeds |
| `parse-utf16` | the same, from the seeds transcoded to UTF-16 | the same |
| `parse-checking-utf8` | the same with the checking builder, which builds no function body | the same |
| `source-identity-utf8` | the source identity of each seed, already a source: the SHA-256 a load path computes to name a unit | the five seeds |
| `source-identity-utf16` | the same, from the seeds transcoded to UTF-16 | the same |
| `tree-destroy` | every seed's tree released; the parse that made it is not in the clock | the same |
| `parse-module-utf8` | one generated module (imports with attributes, exports of declarations, lists and `default`, and statements) parsed under the Module goal with the tree builder; the clock stops before the tree is released | the generated module, about 256 KiB |
| `reparse-functions-utf8` | every function of the five parse seeds read again with `glecma_parse_function`, from its range and a context derived from the tree; the first trees and the list of functions are built at setup | the five seeds (the same as `parse-utf8`) |
| `value-number-make` | a Number made with `glecma_number` from each of 4,096 doubles, half integral (the int32 form) and half not | a generated population |
| `value-classify` | each of 4,096 words classed (Number, Boolean, reference, other) and a Number read as a double | the same population as words, a third Numbers |
| `handle-scope-8` | a handle scope opened, eight handles made and each read, and the scope closed | none |
| `slots-store-256` | 256 words stored into a slot array through the heap's store entry, half of them references, half Numbers | one slot array, made at setup |
| `slots-new-16` | a slot array of sixteen words made in a scope of its own: an allocation (a GC point) and sixteen initializing stores | none |
| `string-concat-64` | two strings of 64 Latin-1 units concatenated in a scope of their own: an allocation (a GC point) and the copy of both operands | two strings, made at setup |
| `string-append-1024` | a string grown from empty by appending an 8-unit piece 1,024 times (`s = s + piece`), each step a new flat string, so the unit's copying grows with the square of the steps: the baseline the rope decision is taken against | one piece |
| `atom-intern-hit-256` | 256 names of eight Latin-1 units that are atoms already interned again from their units: a hash, a probe of the index and a compare, no allocation | the 256 atoms, made and held at setup |
| `atom-intern-new-256` | 256 names that are not atoms interned in a handle scope of their own and dropped: an allocation per name, and in time the table's builds and the collection of the dead atoms | none (the names count on, so each is new) |
| `object-create-add-8` | an ordinary object made in a scope of its own and given eight data properties by define; after the first unit every transition is found in its parent's table | eight keys, made at setup |
| `object-get-own-256` | 256 gets of own data properties of an eight-property object (four inline, four in the named store) | the object, made at setup |
| `object-get-chain4-256` | 256 gets of a property found four prototypes up | the chain, made at setup |
| `object-set-existing-256` | 256 sets (OrdinarySet) of existing writable data properties | the eight-property object |
| `object-has-own-256` | 256 [[HasProperty]] of own properties | the eight-property object |
| `object-has-chain4-256` | 256 [[HasProperty]] of a property found four prototypes up | the chain |
| `object-dispatch-get-own-256` | 256 gets as above, each through the object's method table (`O.[[Get]](P, O)`), the outcome's handles kept for the unit | the eight-property object |
| `object-dispatch-set-existing-256` | 256 sets as above, through the method table | the eight-property object |
| `object-location-load-256` | one lookup, then 256 loads through the location record it issued, each checking the holder's shape | the same object |
| `object-dictionary-add-delete-64` | an object in the dictionary form (property threshold 0) given 64 properties, then each deleted in the order made, so entries are emptied from the front and compacted | 64 index keys, made at setup |

Creating a source decodes every code point and indexes its lines, which is
the decoder's whole cost. The seed set is the three files under
`bench/seeds/`: `ascii.js` (plain ASCII script), `multibyte.js` (2-, 3- and
4-byte sequences) and `terminators.js` (CRLF, CR and LF line ends). Each seed
is repeated up to 256 KiB at setup so one unit is long enough to time; setup
is not timed; the tokenizer cases read sources that already exist, so
neither the decoder nor setup is in their clock, and they choose each goal by
the library's test driver's guess, not a parser's. Cases over a real-world corpus are separate cases, added when
that corpus is pinned.

## How noise is measured

Each case runs 9 repeats of its full workload. The report gives the best
repeat, the median, and the spread: (slowest - fastest) / median, in percent.
The best repeat is the figure to compare (it is the one least disturbed by
other work on the machine); the spread says how far to trust it. A spread
above about 10% means the machine was busy, and the run is repeated before a
figure is recorded. Every figure is recorded beside the calibration figure
taken in the same run, because a figure without it cannot be compared across
machines or compilers.

## Budgets

No time is budgeted. A wall-clock budget needs a quiet machine and a first
measurement of its case, taken and recorded here; until a case has a row in the
history below, nothing may claim it is fast or slow. From this story on, every
story that adds a capability runs the set before and after and appends the
figures.

What is budgeted is work, which a busy machine does not change: see "The speed
gate".

## The speed gate

`make check-perf`, part of `make test`, runs each script of `bench/perf/`
under `glecma-perf-run` (`tools/perf_run.c`) with N and with 2N operations and
takes the difference, so that start-up is gone. `tools/check-perf.py` holds two
things to `bench/perf/budgets.tsv`:

- callgrind's instructions an operation. More than 5% over the budget fails;
  more than 20% under fails too, and asks for the budget to be lowered.
- the engine's counters over the N operations, exactly: bytecodes executed,
  calls into the built-in dialect, heap allocations and barrier stores.

The budget file names the system, processor architecture, compiler and
optimization level it was measured with. Anywhere else, and without Valgrind,
the gate prints what it can measure and reports itself skipped. `make
perf-budgets` rewrites the file; a change that does so says in its commit why
the figures moved. `make bench` also prints the wall time of each case, with
the machine's load beside it, which nothing gates.

## Speed targets, met and missed

Targets for instructions an operation, loop included, were set when the value-level paths and the layer-1 paths of the
built-ins were planned, from the first measurement of the interpreter. They are estimates, not budgets: the budgets are
what the gate holds. The measurement after that work (callgrind, GCC 16.2.0, `-O2`; a later change may have moved a figure,
and `bench/perf/budgets.tsv` has the current ones):

| Case | Before | After | Target | |
| --- | ---: | ---: | ---: | --- |
| one turn of a loop in a function | 1,275 | 1,312 | 1,000 | missed |
| global read, write | 6,860 / 7,106 | 2,551 / 2,144 | 2,000 | missed |
| two property reads | 16,690 | 4,715 | 3,000 | missed |
| dense array read, write, append | 9,649 / 9,945 / 17,174 | 3,437 / 3,233 / 4,433 | 2,500 | missed |
| JS call | 14,086 | 5,745 | 7,000 | met |
| built-in call with a layer-1 path | 16,192 | 4,249 | 6,000 | met |
| `charCodeAt` | 42,866 | 4,439 | 8,000 | met |
| `for`-`of` element | 82,817 | 3,205 | 6,000 | met |

Each missed case is one turn of the loop around one step, and is missed by about what the turn costs over its target:
dispatch and the fuel account are what remains. `forEach` and `map` (about 15,500 and 20,700 an element) stay on the
general path, because a fast path for them is a built-in that re-enters guest code and the measured gain did not justify
one.

**The missed targets are accepted as they are.** One measure that was planned for them is not built: a generated
per-format operand decoder in place of the generic loop and table call (expected 10 to 20 percent on code bound by
dispatch). It is deferred, with superinstructions and a new dispatch design, to the compiled tiers' work.

## History

Compiler: GCC 16.2.0 (the suite's build image), `-O2`, release build.
Machine class: a 12-thread x86-64 laptop, 16 GB, shared with other work.

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| 1b | `calibration-xorshift` | 1.32 ns/step | 1.43 ns/step | 24.6% | | 1.32 ns/step |
| 1b | `source-decode-utf8` | 2.43 ms | 2.60 ms | 16.9% | 308 MiB/s | 1.32 ns/step |
| 1b | `source-decode-utf16` | 1.79 ms | 1.83 ms | 9.0% | 784 MiB/s | 1.32 ns/step |
| 1c | `calibration-xorshift` | 1.32 ns/step | 1.35 ns/step | 12.2% | | 1.32 ns/step |
| 1c | `source-decode-utf8` | 2.38 ms | 2.53 ms | 9.5% | 316 MiB/s | 1.32 ns/step |
| 1c | `source-decode-utf16` | 1.58 ms | 1.59 ms | 14.0% | 891 MiB/s | 1.32 ns/step |

These first figures are noisy (the calibration spread is 24.6%, over the 10%
line) because the machine was in use; they are a first measurement, not a
budget, and are to be retaken on a quiet machine before any budget is
derived from them. A unit is three sources of about 256 KiB each.

Story 1c (size-first structs, counted source) changed the created object by one
counter and one atomic increment per create and release; the 1b rows are its
"before", the 1c rows its "after", on the same machine. The differences are
within the spread of the runs, so no change in decoder cost is claimed.

Story 2 (the tokenizer) added the two tokenizer cases and two seeds for them
(`tokens.js`: every kind of token in dense runs; `minified.js`: minified-style
code). The decoder cases keep their three seeds, so their rows are comparable
with the earlier ones. Same compiler and machine class as above, one run each,
the best of nine repeats.

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| 2 before | `calibration-xorshift` | 1.25 ns/step | 1.25 ns/step | 3.1% | | 1.25 ns/step |
| 2 before | `source-decode-utf8` | 2.30 ms | 2.33 ms | 1.9% | 326 MiB/s | 1.25 ns/step |
| 2 before | `source-decode-utf16` | 1.56 ms | 1.56 ms | 0.8% | 900 MiB/s | 1.25 ns/step |
| 2 after | `calibration-xorshift` | 1.41 ns/step | 1.43 ns/step | 2.2% | | 1.41 ns/step |
| 2 after | `source-decode-utf8` | 2.29 ms | 2.31 ms | 1.6% | 327 MiB/s | 1.41 ns/step |
| 2 after | `source-decode-utf16` | 1.60 ms | 1.61 ms | 1.1% | 880 MiB/s | 1.41 ns/step |
| 2 | `tokenize-utf8` | 9.99 ms | 10.08 ms | 1.6% | 125 MiB/s, 39.6 Mtokens/s | 1.41 ns/step |
| 2 | `tokenize-utf16` | 10.02 ms | 10.07 ms | 3.7% | 240 MiB/s, 39.5 Mtokens/s | 1.41 ns/step |

A unit of the tokenizer cases is the five seeds read once: 395,477 tokens,
about 0.30 tokens per UTF-8 byte (the seeds are denser than ordinary code). The
decoder rows did not change beyond the noise (the UTF-16 row is 2.5% slower on
the second run, whose calibration is also 13% slower, a quieter and a busier
moment of the same machine), so story 2 claims no decoder regression. The
tokenizer rows are a first measurement, not a budget; an earlier run gave
42 Mtokens/s and 134 MiB/s at a calibration of 1.26 ns/step, so the
run-to-run difference of the machine is about 6%.

Story 4 (the parser and the public tree) added the four parser cases above. They
read the same five seeds as the tokenizer, which all parse as Scripts, so a
parse costs what a token costs plus what the grammar and the tree add, over
the same bytes and tokens. Same compiler and machine class as above, one run
each, the best of nine repeats (the "before" rows are the run taken before the
story's first commit, the "after" rows the run taken after its last).

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| 4 before | `calibration-xorshift` | 1.24 ns/step | 1.27 ns/step | 3.6% | | 1.24 ns/step |
| 4 before | `source-decode-utf8` | 2.21 ms | 2.24 ms | 1.3% | 339 MiB/s | 1.24 ns/step |
| 4 before | `source-decode-utf16` | 1.55 ms | 1.56 ms | 1.4% | 907 MiB/s | 1.24 ns/step |
| 4 before | `tokenize-utf8` | 9.14 ms | 9.24 ms | 1.6% | 137 MiB/s, 43.3 Mtokens/s | 1.24 ns/step |
| 4 before | `tokenize-utf16` | 9.65 ms | 9.70 ms | 2.8% | 249 MiB/s, 41.0 Mtokens/s | 1.24 ns/step |
| 4 after | `calibration-xorshift` | 1.35 ns/step | 1.36 ns/step | 7.3% | | 1.35 ns/step |
| 4 after | `source-decode-utf8` | 2.37 ms | 2.38 ms | 1.6% | 317 MiB/s | 1.35 ns/step |
| 4 after | `source-decode-utf16` | 1.52 ms | 1.53 ms | 1.1% | 926 MiB/s | 1.35 ns/step |
| 4 after | `tokenize-utf8` | 9.54 ms | 9.58 ms | 2.6% | 131 MiB/s, 41.4 Mtokens/s | 1.35 ns/step |
| 4 after | `tokenize-utf16` | 9.76 ms | 9.81 ms | 0.6% | 247 MiB/s, 40.5 Mtokens/s | 1.35 ns/step |
| 4 | `parse-utf8` | 27.8 ms | 27.9 ms | 1.3% | 45.0 MiB/s, 14.2 Mtokens/s | 1.35 ns/step |
| 4 | `parse-utf16` | 27.0 ms | 27.1 ms | 5.6% | 89.1 MiB/s, 14.6 Mtokens/s | 1.35 ns/step |
| 4 | `parse-checking-utf8` | 25.8 ms | 25.9 ms | 0.8% | 48.5 MiB/s, 15.3 Mtokens/s | 1.35 ns/step |
| 4 | `tree-destroy` | 0.529 ms | 0.537 ms | 2.9% | 2,368 MiB/s | 1.35 ns/step |

The decoder and tokenizer rows did not change beyond the noise: the calibration
itself is 9% slower in the second run, and the library rows are 3% to 7%
slower, which is the machine and not the code (the story touched neither
function). So no change in either is claimed. The parser rows are a first
measurement and not a budget: a parse takes about three times what reading
the tokens does, which is the grammar, the tree's allocation and the
declaration and reference events (about 70 ns per token on this machine
class). The checking builder is 7% faster over these seeds, which are mostly
top-level code with small bodies; its saving is what bodies cost, and no seed
holds enough of them to show it. Destroying a tree is 2% of the cost of
making one. A budget, peak memory and the corpus cases come with the corpus.

Story 5 (early errors, Annex B syntax and regular expression literals) added a
check to the parser's every declaration, label, class and function, and a call
into `regex` for every regular expression literal. **The workload changed:** a
seed repeated 256 KiB over now repeats inside a block each (`{`, the seed,
`}`), because repeating a seed otherwise declares its `let`, `const` and
classes again in every copy, which is an early error. The decoder and
tokenizer rows read the same text as the parser's, so every row below is on the
new workload (about 0.7% more bytes than the earlier rows' and two more
tokens per copy); the "before" rows are the library as it was at the end of
story 4, built with the new harness and run on the same machine class in the
same session, alternating with the "after" runs, which is why they differ from
the story 4 rows. Machine class as above, a quiet machine this time (the
calibration spread is 0.9% to 2.6%), the best of nine repeats, one run of the
"before" and two of the "after".

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| 5 before | `calibration-xorshift` | 1.33 ns/step | 1.34 ns/step | 2.6% | | 1.33 ns/step |
| 5 before | `source-decode-utf8` | 2.46 ms | 2.46 ms | 0.6% | 305 MiB/s | 1.33 ns/step |
| 5 before | `source-decode-utf16` | 1.53 ms | 1.53 ms | 2.4% | 922 MiB/s | 1.33 ns/step |
| 5 before | `tokenize-utf8` | 9.41 ms | 9.45 ms | 1.7% | 133 MiB/s, 42.5 Mtokens/s | 1.33 ns/step |
| 5 before | `tokenize-utf16` | 9.75 ms | 9.76 ms | 0.5% | 247 MiB/s, 41.1 Mtokens/s | 1.33 ns/step |
| 5 before | `parse-utf8` | 25.6 ms | 25.7 ms | 0.8% | 48.8 MiB/s, 15.6 Mtokens/s | 1.33 ns/step |
| 5 before | `parse-utf16` | 26.1 ms | 26.2 ms | 1.4% | 92.3 MiB/s, 15.3 Mtokens/s | 1.33 ns/step |
| 5 before | `parse-checking-utf8` | 25.3 ms | 25.3 ms | 0.5% | 49.5 MiB/s, 15.9 Mtokens/s | 1.33 ns/step |
| 5 before | `tree-destroy` | 0.413 ms | 0.423 ms | 4.9% | 3,029 MiB/s | 1.33 ns/step |
| 5 after (1) | `calibration-xorshift` | 1.30 ns/step | 1.30 ns/step | 0.9% | | 1.30 ns/step |
| 5 after (1) | `source-decode-utf8` | 2.37 ms | 2.38 ms | 0.9% | 317 MiB/s | 1.30 ns/step |
| 5 after (1) | `source-decode-utf16` | 1.48 ms | 1.48 ms | 0.6% | 951 MiB/s | 1.30 ns/step |
| 5 after (1) | `tokenize-utf8` | 9.24 ms | 9.28 ms | 0.9% | 135 MiB/s, 43.3 Mtokens/s | 1.30 ns/step |
| 5 after (1) | `tokenize-utf16` | 9.56 ms | 9.60 ms | 1.3% | 252 MiB/s, 41.9 Mtokens/s | 1.30 ns/step |
| 5 after (1) | `parse-utf8` | 27.1 ms | 27.2 ms | 2.0% | 46.1 MiB/s, 14.8 Mtokens/s | 1.30 ns/step |
| 5 after (1) | `parse-utf16` | 27.6 ms | 27.6 ms | 0.7% | 87.3 MiB/s, 14.5 Mtokens/s | 1.30 ns/step |
| 5 after (1) | `parse-checking-utf8` | 26.6 ms | 26.7 ms | 2.3% | 47.1 MiB/s, 15.1 Mtokens/s | 1.30 ns/step |
| 5 after (1) | `tree-destroy` | 0.471 ms | 0.488 ms | 7.0% | 2,656 MiB/s | 1.30 ns/step |
| 5 after (2) | `calibration-xorshift` | 1.33 ns/step | 1.33 ns/step | 2.0% | | 1.33 ns/step |
| 5 after (2) | `source-decode-utf8` | 2.46 ms | 2.47 ms | 0.7% | 305 MiB/s | 1.33 ns/step |
| 5 after (2) | `source-decode-utf16` | 1.52 ms | 1.53 ms | 1.2% | 924 MiB/s | 1.33 ns/step |
| 5 after (2) | `tokenize-utf8` | 9.32 ms | 9.36 ms | 0.7% | 134 MiB/s, 42.9 Mtokens/s | 1.33 ns/step |
| 5 after (2) | `tokenize-utf16` | 9.63 ms | 9.64 ms | 0.6% | 250 MiB/s, 41.6 Mtokens/s | 1.33 ns/step |
| 5 after (2) | `parse-utf8` | 27.0 ms | 27.1 ms | 1.6% | 46.3 MiB/s, 14.8 Mtokens/s | 1.33 ns/step |
| 5 after (2) | `parse-utf16` | 27.3 ms | 27.6 ms | 1.6% | 88.1 MiB/s, 14.6 Mtokens/s | 1.33 ns/step |
| 5 after (2) | `parse-checking-utf8` | 26.3 ms | 26.4 ms | 2.7% | 47.5 MiB/s, 15.2 Mtokens/s | 1.33 ns/step |
| 5 after (2) | `tree-destroy` | 0.460 ms | 0.468 ms | 5.1% | 2,717 MiB/s | 1.33 ns/step |

The decoder and tokenizer rows did not change beyond the noise (the story
touched neither). The parser rows cost 5% to 6% more: 25.6 to 27.0-27.1 ms for
`parse-utf8`, 26.1 to 27.3-27.6 ms for `parse-utf16`, 25.3 to 26.3-26.6 ms for the checking
builder, which is what the checks and the validation of the two regular
expression literals in each copy of `tokens.js` cost over these seeds (a
declaration record per declared name, a check when each scope that declares
one ends, a label or private-name stack operation per use). The cost is
the same for both builders, as the design requires. `tree-destroy` is 11%
slower in both "after" runs, which the story did not touch (the trees it
releases are the same shape): a difference of about 50 microseconds in a
0.4 ms case that is the noise of that case's own spread across sessions, and
is recorded and not explained. No budget is asserted.

The cost of one var declaration under many enclosing scopes, measured by
parsing a generated file (`{ let a0; { let a1; ... { var v0; var v1; ... } } }`)
through the test262 driver, once: 100,000 vars in the innermost of 250 nested
blocks that each declare a name take 0.16 s, 0.04 s when no block declares one
and 0.05 s for the same vars in a single block (`design.md`, "Early errors").

Story 6 (the Module, eval, dynamic-function and function re-parse goals)
changed the one entry every goal now runs through (`parser_execute`), added
the module and eval paths to the parser, and the tokenizer's bounded range,
and, in review, gave the source's seek an ASCII fast path.
It added two cases, which have no "before": `parse-module-utf8` (one generated module of 265,626 bytes per unit) and `reparse-functions-utf8`
(5,240 functions, 195,956 bytes of function text per unit). The "before" rows
are the library at the end of story 5 (`72c6a91`) built with the same harness
(the two new cases omitted) and run in the same session, alternating with
the "after" runs. **The machine was not quiet this time:** other work was
running, the calibration spread is 6.5% to 24.8%, and several rows spread over
20%, so a difference under about 10% is not a finding. The best of nine
repeats; two runs of each.

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| 6 before (1) | `calibration-xorshift` | 1.32 ns/step | 1.36 ns/step | 8.4% |  | 1.32 ns/step |
| 6 before (1) | `source-decode-utf8` | 2.77 ms | 2.88 ms | 21.9% | 271 MiB/s | 1.32 ns/step |
| 6 before (1) | `source-decode-utf16` | 1.74 ms | 1.81 ms | 6.9% | 807 MiB/s | 1.32 ns/step |
| 6 before (1) | `tokenize-utf8` | 10.3 ms | 10.8 ms | 6.7% | 122 MiB/s, 39.0 Mtokens/s | 1.32 ns/step |
| 6 before (1) | `tokenize-utf16` | 10.8 ms | 11.0 ms | 8.9% | 224 MiB/s, 37.2 Mtokens/s | 1.32 ns/step |
| 6 before (1) | `parse-utf8` | 31.3 ms | 32.2 ms | 35.5% | 40.0 MiB/s, 12.8 Mtokens/s | 1.32 ns/step |
| 6 before (1) | `parse-utf16` | 32.2 ms | 33.1 ms | 4.7% | 74.9 MiB/s, 12.4 Mtokens/s | 1.32 ns/step |
| 6 before (1) | `parse-checking-utf8` | 30.6 ms | 31.3 ms | 8.2% | 40.8 MiB/s, 13.1 Mtokens/s | 1.32 ns/step |
| 6 before (1) | `tree-destroy` | 0.615 ms | 0.666 ms | 23.0% | 2,035 MiB/s | 1.32 ns/step |
| 6 before (2) | `calibration-xorshift` | 1.43 ns/step | 1.45 ns/step | 6.5% |  | 1.43 ns/step |
| 6 before (2) | `source-decode-utf8` | 2.65 ms | 2.67 ms | 23.1% | 283 MiB/s | 1.43 ns/step |
| 6 before (2) | `source-decode-utf16` | 1.64 ms | 1.67 ms | 2.6% | 857 MiB/s | 1.43 ns/step |
| 6 before (2) | `tokenize-utf8` | 10.0 ms | 10.1 ms | 13.8% | 125 MiB/s, 40.0 Mtokens/s | 1.43 ns/step |
| 6 before (2) | `tokenize-utf16` | 10.3 ms | 10.6 ms | 8.5% | 233 MiB/s, 38.7 Mtokens/s | 1.43 ns/step |
| 6 before (2) | `parse-utf8` | 28.8 ms | 29.8 ms | 4.1% | 43.5 MiB/s, 13.9 Mtokens/s | 1.43 ns/step |
| 6 before (2) | `parse-utf16` | 28.7 ms | 29.0 ms | 3.2% | 84.1 MiB/s, 14.0 Mtokens/s | 1.43 ns/step |
| 6 before (2) | `parse-checking-utf8` | 27.3 ms | 28.2 ms | 34.4% | 45.9 MiB/s, 14.7 Mtokens/s | 1.43 ns/step |
| 6 before (2) | `tree-destroy` | 0.529 ms | 0.588 ms | 51.3% | 2,364 MiB/s | 1.43 ns/step |
| 6 after (1) | `calibration-xorshift` | 1.44 ns/step | 1.47 ns/step | 24.8% |  | 1.44 ns/step |
| 6 after (1) | `source-decode-utf8` | 2.75 ms | 2.93 ms | 11.3% | 273 MiB/s | 1.44 ns/step |
| 6 after (1) | `source-decode-utf16` | 1.81 ms | 2.09 ms | 26.5% | 777 MiB/s | 1.44 ns/step |
| 6 after (1) | `tokenize-utf8` | 10.4 ms | 10.5 ms | 35.7% | 120 MiB/s, 38.5 Mtokens/s | 1.44 ns/step |
| 6 after (1) | `tokenize-utf16` | 11.1 ms | 11.4 ms | 8.5% | 217 MiB/s, 36.1 Mtokens/s | 1.44 ns/step |
| 6 after (1) | `parse-utf8` | 31.6 ms | 31.8 ms | 3.2% | 39.6 MiB/s, 12.7 Mtokens/s | 1.44 ns/step |
| 6 after (1) | `parse-utf16` | 32.2 ms | 33.7 ms | 25.9% | 74.9 MiB/s, 12.4 Mtokens/s | 1.44 ns/step |
| 6 after (1) | `parse-checking-utf8` | 29.1 ms | 30.4 ms | 13.1% | 43.0 MiB/s, 13.7 Mtokens/s | 1.44 ns/step |
| 6 after (1) | `tree-destroy` | 0.496 ms | 0.561 ms | 30.2% | 2,524 MiB/s | 1.44 ns/step |
| 6 after (1) | `parse-module-utf8` | 5.8 ms | 5.9 ms | 2.6% | 43.6 MiB/s | 1.44 ns/step |
| 6 after (1) | `reparse-functions-utf8` | 32.4 ms | 33.6 ms | 7.9% | 5.8 MiB/s | 1.44 ns/step |
| 6 after (2) | `calibration-xorshift` | 1.26 ns/step | 1.40 ns/step | 17.8% |  | 1.26 ns/step |
| 6 after (2) | `source-decode-utf8` | 2.67 ms | 2.87 ms | 16.9% | 281 MiB/s | 1.26 ns/step |
| 6 after (2) | `source-decode-utf16` | 1.63 ms | 1.67 ms | 8.7% | 866 MiB/s | 1.26 ns/step |
| 6 after (2) | `tokenize-utf8` | 9.5 ms | 9.6 ms | 1.6% | 132 MiB/s, 42.1 Mtokens/s | 1.26 ns/step |
| 6 after (2) | `tokenize-utf16` | 10.0 ms | 10.0 ms | 2.3% | 242 MiB/s, 40.2 Mtokens/s | 1.26 ns/step |
| 6 after (2) | `parse-utf8` | 27.2 ms | 27.4 ms | 4.7% | 46.0 MiB/s, 14.7 Mtokens/s | 1.26 ns/step |
| 6 after (2) | `parse-utf16` | 28.2 ms | 28.4 ms | 1.7% | 85.5 MiB/s, 14.2 Mtokens/s | 1.26 ns/step |
| 6 after (2) | `parse-checking-utf8` | 26.5 ms | 26.6 ms | 4.3% | 47.2 MiB/s, 15.1 Mtokens/s | 1.26 ns/step |
| 6 after (2) | `tree-destroy` | 0.530 ms | 0.698 ms | 29.3% | 2,362 MiB/s | 1.26 ns/step |
| 6 after (2) | `parse-module-utf8` | 6.4 ms | 7.3 ms | 53.3% | 39.8 MiB/s | 1.26 ns/step |
| 6 after (2) | `reparse-functions-utf8` | 33.2 ms | 35.2 ms | 22.5% | 5.6 MiB/s | 1.26 ns/step |

The decoder, tokenizer and parser rows did not change beyond the noise: the
best `parse-utf8` is 28.8 and 31.3 ms before and 27.2 and 31.6 ms after, the
best `parse-checking-utf8` 27.3 and 30.6 ms before and 26.5 and 29.1 ms after,
and the quietest pair of runs (the second "before" and the second "after")
agree to within 6%. The module goal costs 5.8 to 6.4 ms for 265,626 bytes
(about 21 ns a byte, against about 21 ns a byte for the script seeds). Reading
one function again costs 32.4 and 33.2 ms for 5,240 functions, about 6.2
microseconds each, or 165 ns a byte of function text: the cost of reading
the range's text a second time, rescanning its tokens, and building its tree,
which is what the compiler of M3 will pay once per function it compiles on
its first call. An earlier measurement, before the ASCII path was added to the
source's seek and the tokenizer's bounded range stopped looking up a line and
column for the range's end, was about 12 microseconds each (a single run of
the whole set, 65 ms, on the same machine). No budget is asserted (X-M1-s6-2).


Story 7 (the closing story) added the cases over the real-world corpus
(`bench/bench_corpus.c`; `make bench` runs it after `bench`), the first figures
of those cases, and changed no code on a hot path (the one source change is the
result of an error arm that the ECMAScript dialect of `regex` never reaches), so
the seed-set rows are the same measurement as story 6's and are repeated only
to show the machine: this run, and the story 6 "after (2)" rows above, agree
within the noise. **The machine was not quiet** (other work was running; the
calibration spread is 23% to 33%, and several rows spread over 30%), so a
difference under about 10% is not a finding and the best of two runs is given
for the corpus cases. Compiler and machine class as above; the corpus is the
eighteen files of `tools/corpus/CORPUS.tsv` (20.38 MiB of UTF-8, 40.8 MiB as
UTF-16, thirteen Scripts and five Modules); one unit is every file once. The best of
five repeats; two runs.

| Story | Case | Best (run 1 / run 2) | Spread (run 1 / run 2) | Throughput (best run) | Calibration (best) |
| --- | --- | --- | --- | --- | --- |
| 7 | `corpus-decode-utf8` | 68.6 ms / 69.7 ms | 1.3% / 30.1% | 297 MiB/s | 1.36 / 1.54 ns/step |
| 7 | `corpus-decode-utf16` | 49.1 ms / 49.1 ms | 11.9% / 9.2% | 831 MiB/s | 1.36 / 1.54 ns/step |
| 7 | `corpus-tokenize-utf8` | 132.6 ms / 139.8 ms | 2.5% / 17.2% | 154 MiB/s | 1.36 / 1.54 ns/step |
| 7 | `corpus-parse-utf8` | 325 ms / 546 ms | 15.5% / 2.4% | 62.7 MiB/s | 1.36 / 1.54 ns/step |
| 7 | `corpus-parse-utf16` | 337 ms / 475 ms | 10.8% / 17.6% | 121 MiB/s | 1.36 / 1.54 ns/step |
| 7 | `corpus-parse-checking-utf8` | 267 ms / 321 ms | 11.1% / 2.9% | 76.2 MiB/s | 1.36 / 1.54 ns/step |
| 7 | `corpus-tree-destroy` | 3.6 ms / 3.2 ms | 37.3% / 37.1% | 6.4 GiB/s | 1.36 / 1.54 ns/step |

The two parse runs differ by 40% on a spread of 2% in the second, which is the
machine (the first run's parse figure is the one to read; a quiet run is to be
taken before a budget is derived). A parse of the corpus takes about 15 ns per
byte, five times the 3 ns the decoder takes and about twice the tokenizer's 6;
the checking builder saves 18%, which is what bodies cost over real code
(minified files have the most of them). **Peak memory**, which is what the
numbers above cannot show and is exact: through the metering allocator, the
most bytes held at once while one file is processed, at the largest file
(TypeScript's compiler, 9,112,572 bytes): the decoder 9.3 MB (1.0 byte per
source byte; 18.4 MB from UTF-16), the tokenizer the same (its source only), a
tree-builder parse 81.1 MB (8.9 bytes per source byte there; the worst ratio is
41.0, in lodash's minified build, where one node of a dense program is a
larger share of its few bytes; 90.2 MB from UTF-16), the checking builder 34.0
MB (12.4 per byte at worst). The process's resident-size high-water mark above
the text of that file, in a fresh process per case: decode 9.0 MiB (17.9 from
UTF-16), tokenize 9.2, parse 75.8 (84.1 from UTF-16), checking 28.5. No budget
is asserted.

The value operations (the object model's first layer: the value word, the
agent, handle scopes and the slot array) added the five value cases above and
the value-word measurement (`bench/value_word.c`, recorded in
`documentation/design.md`, "Choosing the word"). The value cases run in an
agent attached to a context and heap made as the test fixture makes them, with
the heap's instruments off. The "before" run was taken on the tree before the
first change, the "after" run after the last; same compiler and machine class
as above, the best of nine repeats.

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| M2.1 before | `calibration-xorshift` | 1.30 ns/step | 1.31 ns/step | 0.7% | | 1.30 ns/step |
| M2.1 before | `source-decode-utf8` | 2.41 ms | 2.42 ms | 0.9% | 312 MiB/s | 1.30 ns/step |
| M2.1 before | `tokenize-utf8` | 9.32 ms | 9.36 ms | 0.5% | 134 MiB/s, 42.9 Mtokens/s | 1.30 ns/step |
| M2.1 before | `parse-utf8` | 27.1 ms | 27.2 ms | 2.6% | 46.3 MiB/s, 14.8 Mtokens/s | 1.30 ns/step |
| M2.1 before | `parse-checking-utf8` | 26.6 ms | 26.7 ms | 0.5% | 47.1 MiB/s | 1.30 ns/step |
| M2.1 before | `tree-destroy` | 0.465 ms | 0.514 ms | 20.2% | 2,689 MiB/s | 1.30 ns/step |
| M2.1 after | `calibration-xorshift` | 1.28 ns/step | 1.28 ns/step | 14.2% | | 1.28 ns/step |
| M2.1 after | `source-decode-utf8` | 2.25 ms | 2.36 ms | 9.2% | 333 MiB/s | 1.28 ns/step |
| M2.1 after | `tokenize-utf8` | 9.00 ms | 9.02 ms | 5.2% | 139 MiB/s | 1.28 ns/step |
| M2.1 after | `parse-utf8` | 27.5 ms | 28.5 ms | 11.2% | 45.4 MiB/s | 1.28 ns/step |
| M2.1 after | `parse-checking-utf8` | 28.0 ms | 28.3 ms | 4.3% | 44.6 MiB/s | 1.28 ns/step |
| M2.1 after | `tree-destroy` | 0.530 ms | 0.551 ms | 12.0% | 2,361 MiB/s | 1.28 ns/step |
| M2.1 | `value-number-make` | 8.25 us (2.01 ns per Number) | 8.27 us | 3.6% | | 1.28 ns/step |
| M2.1 | `value-classify` | 3.19 us (0.78 ns per word) | 3.21 us | 3.9% | | 1.28 ns/step |
| M2.1 | `handle-scope-8` | 112 ns | 114 ns | 2.5% | | 1.28 ns/step |
| M2.1 | `slots-store-256` | 4.47 us (17.5 ns per store) | 4.67 us | 7.9% | | 1.28 ns/step |
| M2.1 | `slots-new-16` | 201 ns | 206 ns | 9.7% | | 1.28 ns/step |

No front-end code changed (the engine descriptor gained its conservative
decoder, which nothing reads before frames exist), and the front-end rows
moved within the noise of a busier second run: the calibration's spread went
from 0.7% to 14.2%, and the rows that are slower (`parse-checking-utf8` 5%,
`tree-destroy` 14%) are the ones whose spreads are widest. So no change in
them is claimed. The value rows are a first measurement, not a budget. A store
into a slot array costs 17.5 ns, most of it in finding the array from its
handle (the serial check, and the heap's check that the cell is a slot array)
rather than the store entry; a handle costs about 12 ns, the scope's opening
and closing the rest of the 112.


Strings added the two string cases and the string-representation measurement
(`bench/string_repr.c`, recorded in `documentation/design.md`, "Choosing the
representation"). The "before" run was taken on the tree before the first
change, the "after" run on the last; same compiler and machine class as
above, the best of nine repeats.

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| M2.2 before | `calibration-xorshift` | 1.33 ns/step | 1.40 ns/step | 32.0% | | 1.33 ns/step |
| M2.2 before | `source-decode-utf8` | 2.41 ms | 2.45 ms | 2.6% | 312 MiB/s | 1.33 ns/step |
| M2.2 before | `tokenize-utf8` | 11.35 ms | 11.51 ms | 5.1% | | 1.33 ns/step |
| M2.2 before | `parse-utf8` | 27.5 ms | 28.2 ms | 6.1% | | 1.33 ns/step |
| M2.2 before | `parse-checking-utf8` | 27.3 ms | 27.5 ms | 5.7% | | 1.33 ns/step |
| M2.2 before | `tree-destroy` | 0.532 ms | 0.542 ms | 10.2% | | 1.33 ns/step |
| M2.2 before | `value-number-make` | 8.22 us | 8.34 us | 29.8% | | 1.33 ns/step |
| M2.2 before | `value-classify` | 3.24 us | 3.29 us | 4.9% | | 1.33 ns/step |
| M2.2 before | `handle-scope-8` | 117 ns | 121 ns | 40.0% | | 1.33 ns/step |
| M2.2 before | `slots-store-256` | 4.74 us | 4.76 us | 9.7% | | 1.33 ns/step |
| M2.2 before | `slots-new-16` | 211 ns | 214 ns | 2.1% | | 1.33 ns/step |
| M2.2 after | `calibration-xorshift` | 1.31 ns/step | 1.33 ns/step | 1.4% | | 1.31 ns/step |
| M2.2 after | `source-decode-utf8` | 2.36 ms | 2.38 ms | 1.3% | 319 MiB/s | 1.31 ns/step |
| M2.2 after | `tokenize-utf8` | 9.41 ms | 9.50 ms | 2.0% | | 1.31 ns/step |
| M2.2 after | `parse-utf8` | 27.0 ms | 27.1 ms | 0.7% | | 1.31 ns/step |
| M2.2 after | `parse-checking-utf8` | 26.4 ms | 26.8 ms | 4.1% | | 1.31 ns/step |
| M2.2 after | `tree-destroy` | 0.519 ms | 0.523 ms | 2.4% | | 1.31 ns/step |
| M2.2 after | `value-number-make` | 8.56 us | 8.60 us | 1.1% | | 1.31 ns/step |
| M2.2 after | `value-classify` | 3.20 us | 3.25 us | 2.2% | | 1.31 ns/step |
| M2.2 after | `handle-scope-8` | 113 ns | 114 ns | 0.5% | | 1.31 ns/step |
| M2.2 after | `slots-store-256` | 4.60 us | 4.61 us | 5.3% | | 1.31 ns/step |
| M2.2 after | `slots-new-16` | 206 ns | 206 ns | 1.7% | | 1.31 ns/step |
| M2.2 | `string-concat-64` | 160 ns | 161 ns | 0.8% | | 1.31 ns/step |
| M2.2 | `string-append-1024` | 1.29 ms (1.26 us per append) | 1.30 ms | 0.7% | | 1.31 ns/step |

No front-end or value code changed but the agent's attach, which reads its
hash seed. The "before" run was the busier one (its calibration's spread was
32%, and three of its rows were above 10%), and its rows are slower or equal;
`tokenize-utf8` is 17% faster in the quieter run and `value-number-make` 4%
slower, each within what the two runs' spreads allow, so no change is
claimed. The string rows are a first measurement, not a budget. A
concatenation of two 64-unit Latin-1 strings costs 160 ns, an allocation, a
handle scope and a handle with 128 bytes copied; the repeated append makes 1,024 flat strings of up to 8,192 units and copies
about four million bytes in all, which is the work a rope would not do.

Atoms, symbols, BigInt and property keys added the two atom cases and the
atom-table measurement (`bench/atom_table.c`, recorded in
`documentation/design.md`, "The atom table"). "Before" is e2a1a67 and
"after" 7fa0126, each `make bench` in a fresh clone,
GCC 16.2 in the suite's build image, one run each, the best of the case's
repeats. Machine class as above, and busy both times: other builds were
running, the "before" calibration is 2.62 ns/step and the "after" 1.63, and
a third of the "after" rows have a spread above 40%.

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| M2.3 before | `calibration-xorshift` | 2.62 ns/step | 2.65 ns/step | 7.8% | | 2.62 ns/step |
| M2.3 before | `source-decode-utf8` | 6.75 ms | 6.86 ms | 3.8% | | 2.62 ns/step |
| M2.3 before | `tokenize-utf8` | 21.1 ms | 21.4 ms | 3.4% | | 2.62 ns/step |
| M2.3 before | `parse-utf8` | 60.7 ms | 62.4 ms | 8.0% | | 2.62 ns/step |
| M2.3 before | `parse-checking-utf8` | 57.5 ms | 59.7 ms | 9.2% | | 2.62 ns/step |
| M2.3 before | `tree-destroy` | 1.18 ms | 1.48 ms | 23.8% | | 2.62 ns/step |
| M2.3 before | `parse-module-utf8` | 12.1 ms | 13.1 ms | 14.4% | | 2.62 ns/step |
| M2.3 before | `value-number-make` | 20.5 us | 20.8 us | 3.7% | | 2.62 ns/step |
| M2.3 before | `value-classify` | 9.17 us | 9.30 us | 3.6% | | 2.62 ns/step |
| M2.3 before | `handle-scope-8` | 246 ns | 257 ns | 5.9% | | 2.62 ns/step |
| M2.3 before | `slots-store-256` | 10.1 us | 10.8 us | 21.2% | | 2.62 ns/step |
| M2.3 before | `slots-new-16` | 434 ns | 453 ns | 10.8% | | 2.62 ns/step |
| M2.3 before | `string-concat-64` | 282 ns | 390 ns | 30.1% | | 2.62 ns/step |
| M2.3 before | `string-append-1024` | 2.75 ms | 2.85 ms | 9.4% | | 2.62 ns/step |
| M2.3 after | `calibration-xorshift` | 1.63 ns/step | 1.65 ns/step | 39.1% | | 1.63 ns/step |
| M2.3 after | `source-decode-utf8` | 5.72 ms | 5.89 ms | 6.0% | | 1.63 ns/step |
| M2.3 after | `tokenize-utf8` | 14.6 ms | 17.4 ms | 21.8% | | 1.63 ns/step |
| M2.3 after | `parse-utf8` | 55.6 ms | 57.9 ms | 4.8% | | 1.63 ns/step |
| M2.3 after | `parse-checking-utf8` | 33.9 ms | 44.4 ms | 42.5% | | 1.63 ns/step |
| M2.3 after | `tree-destroy` | 0.697 ms | 0.739 ms | 72.6% | | 1.63 ns/step |
| M2.3 after | `parse-module-utf8` | 6.88 ms | 7.53 ms | 47.6% | | 1.63 ns/step |
| M2.3 after | `value-number-make` | 12.0 us | 16.1 us | 42.9% | | 1.63 ns/step |
| M2.3 after | `value-classify` | 3.99 us | 5.88 us | 87.3% | | 1.63 ns/step |
| M2.3 after | `handle-scope-8` | 153 ns | 158 ns | 16.7% | | 1.63 ns/step |
| M2.3 after | `slots-store-256` | 6.26 us | 6.41 us | 5.9% | | 1.63 ns/step |
| M2.3 after | `slots-new-16` | 268 ns | 274 ns | 48.0% | | 1.63 ns/step |
| M2.3 after | `string-concat-64` | 225 ns | 263 ns | 33.3% | | 1.63 ns/step |
| M2.3 after | `string-append-1024` | 1.67 ms | 1.99 ms | 45.1% | | 1.63 ns/step |
| M2.3 | `atom-intern-hit-256` | 16.0 us (62 ns per name) | 20.7 us | 75.0% | | 1.63 ns/step |
| M2.3 | `atom-intern-new-256` | 58.0 us (227 ns per name) | 107 us | 62.0% | | 1.63 ns/step |

Every "after" row is faster than its "before" row, by about as much as the
calibration is (it measures no library code), so the difference is the
machine's load, and no change is claimed either way: the story changed the
string module only where an atom is made and touched no front-end or value
path a case runs. The atom rows are a first measurement on a busy machine,
not a budget. Interning a name that is an atom already costs about 62 ns (a
hash of eight units, a probe and a compare of the units); a new name costs
about 227 ns, an allocation and an index insertion plus its share of the
table's builds and of the collections that clear the dropped atoms. Both are
to be retaken on a quiet machine before a budget is set.

The object model added the six `object-` cases and `bench/object_shapes.c`
(recorded in `documentation/design.md`, "Objects and shapes"). The "before"
run was taken on the tree before the first change, the "after" run on the
last, one after the other, same compiler; the machine was heavily loaded by
unrelated work throughout (a load average near 30 on twelve threads), so the
spreads are wide.

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| M2.4 before | `calibration-xorshift` | 2.10 ns/step | 2.16 ns/step | 14.2% | | 2.10 ns/step |
| M2.4 before | `source-decode-utf8` | 3.53 ms | 5.59 ms | 56.0% | | 2.10 ns/step |
| M2.4 before | `tokenize-utf8` | 21.0 ms | 21.5 ms | 5.1% | | 2.10 ns/step |
| M2.4 before | `parse-utf8` | 64.5 ms | 67.7 ms | 9.8% | | 2.10 ns/step |
| M2.4 before | `parse-checking-utf8` | 61.3 ms | 62.8 ms | 7.2% | | 2.10 ns/step |
| M2.4 before | `tree-destroy` | 1.26 ms | 1.49 ms | 26.4% | | 2.10 ns/step |
| M2.4 before | `parse-module-utf8` | 13.7 ms | 14.1 ms | 5.2% | | 2.10 ns/step |
| M2.4 before | `value-number-make` | 20.8 us | 21.5 us | 9.7% | | 2.10 ns/step |
| M2.4 before | `value-classify` | 10.5 us | 10.6 us | 5.7% | | 2.10 ns/step |
| M2.4 before | `handle-scope-8` | 183 ns | 238 ns | 59.0% | | 2.10 ns/step |
| M2.4 before | `slots-store-256` | 9.34 us | 9.93 us | 9.9% | | 2.10 ns/step |
| M2.4 before | `slots-new-16` | 404 ns | 419 ns | 10.1% | | 2.10 ns/step |
| M2.4 before | `string-concat-64` | 332 ns | 333 ns | 2.9% | | 2.10 ns/step |
| M2.4 before | `string-append-1024` | 2.78 ms | 2.82 ms | 7.1% | | 2.10 ns/step |
| M2.4 after | `calibration-xorshift` | 2.15 ns/step | 2.76 ns/step | 31.3% | | 2.15 ns/step |
| M2.4 after | `source-decode-utf8` | 7.12 ms | 7.34 ms | 5.9% | | 2.15 ns/step |
| M2.4 after | `tokenize-utf8` | 18.9 ms | 21.2 ms | 18.7% | | 2.15 ns/step |
| M2.4 after | `parse-utf8` | 58.3 ms | 64.4 ms | 14.1% | | 2.15 ns/step |
| M2.4 after | `parse-checking-utf8` | 60.9 ms | 61.7 ms | 8.4% | | 2.15 ns/step |
| M2.4 after | `tree-destroy` | 1.27 ms | 1.56 ms | 39.0% | | 2.15 ns/step |
| M2.4 after | `parse-module-utf8` | 12.5 ms | 12.8 ms | 18.2% | | 2.15 ns/step |
| M2.4 after | `value-number-make` | 19.2 us | 22.0 us | 15.1% | | 2.15 ns/step |
| M2.4 after | `value-classify` | 7.25 us | 7.73 us | 14.4% | | 2.15 ns/step |
| M2.4 after | `handle-scope-8` | 241 ns | 258 ns | 17.6% | | 2.15 ns/step |
| M2.4 after | `slots-store-256` | 5.65 us | 8.78 us | 75.3% | | 2.15 ns/step |
| M2.4 after | `slots-new-16` | 448 ns | 479 ns | 16.0% | | 2.15 ns/step |
| M2.4 after | `string-concat-64` | 398 ns | 423 ns | 11.2% | | 2.15 ns/step |
| M2.4 after | `string-append-1024` | 3.61 ms | 3.71 ms | 4.8% | | 2.15 ns/step |
| M2.4 | `object-create-add-8` | 3.42 us (427 ns per property) | 4.43 us | 29.1% | | 2.15 ns/step |
| M2.4 | `object-get-own-256` | 38.9 us (152 ns per get) | 63.7 us | 64.2% | | 2.15 ns/step |
| M2.4 | `object-get-chain4-256` | 64.3 us (251 ns per get) | 122 us | 207.7% | | 2.15 ns/step |
| M2.4 | `object-set-existing-256` | 69.0 us (269 ns per set) | 97.0 us | 37.6% | | 2.15 ns/step |
| M2.4 | `object-location-load-256` | 11.2 us (44 ns per load) | 17.6 us | 48.7% | | 2.15 ns/step |
| M2.4 | `object-dictionary-add-delete-64` | 39.8 us (311 ns per add or delete) | 44.3 us | 18.3% | | 2.15 ns/step |

The story touched no front-end, value or string path a case runs, and the
existing rows moved both ways by about as much as their spreads (`parse-utf8`
10% faster, `source-decode-utf8` twice as slow, `slots-store-256` faster with
a spread of 75%), so no change is claimed either way. The object rows are a
first measurement on a loaded machine, not a budget. A get through the
generic path (a handle checked, the shape's property table searched, a
result handle made) costs about 150 ns; through a location record the same
load costs about 44 ns, with no lookup; where the rest of it goes has not
been profiled. All of them are
to be taken again on a quiet machine before a budget is set.

`bench/object_shapes.c`, the same run:

| Measurement | 64 children | 1,000 | 64,000 |
| --- | --- | --- | --- |
| Transition table, bytes per child | 8.5 | 8.0 | 8.0 |
| One weak cell per child, bytes per child | 42.0 | 40.2 | 40.0 |
| Collection time the table adds, per child | +14 ns | +12 ns | +22 ns |
| Collection time the cells add, per child | +60 ns | +29 ns | +75 ns |

| Objects of | Shape form, bytes per property | Dictionary form | Ratio |
| --- | --- | --- | --- |
| 4 properties (10,000 objects) | 24.0 | 88.0 | 3.66 |
| 16 properties (10,000 objects) | 16.0 | 44.0 | 2.75 |
| 128 properties (2,000 objects) | 10.9 | 33.5 | 3.09 |

The bytes are exact (the heap's live bytes before and after); the times are
on the loaded machine. The shape form's figure is the objects alone (their
shapes are shared by all of them, so a shape's 96 bytes amortize to nothing);
the dictionary's is the object and its own table.

### Elements, watches, host types and realms (M2.5 to M2.7)

The three stories after the object model each had a before and an after
measured when the second milestone closed, from the commits themselves: the
trees at the last commit of the story before, of the story, and of the one
after were built and run with `make bench` in the suite's build image
(GCC 16.2, `-O2`, release), twice each in a row on one 32-thread x86-64
build host, the second run (the warm one) kept. The calibration loop read
1.16 to 1.20 ns per step in every run and its spread was 2.0% or less except in the M2.5
"before" run (9.1%), so these are among the quietest figures of this history (the build host also
ran other work, and each run's own calibration is the evidence of its noise). "Before" of M2.5 is 574f063, "after" of M2.5 and
"before" of M2.6 is 19749b8, "after" of M2.6 and "before" of M2.7 is 0e408b6, and
"after" of M2.7 is 836735e (so one run serves as the after of a story and the
before of the next). The cases are those of the tables above.

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| M2.5 before | `calibration-xorshift` | 1.17 ns/step | 1.17 ns/step | 9.1% |  | 1.17 ns/step |
| M2.5 before | `source-decode-utf8` | 1.98 ms | 2.14 ms | 7.3% | 378.13 MiB/s | 1.17 ns/step |
| M2.5 before | `tokenize-utf8` | 7.35 ms | 7.36 ms | 0.2% | 170.23 MiB/s, 54.46 Mtokens/s | 1.17 ns/step |
| M2.5 before | `parse-utf8` | 21.1 ms | 21.1 ms | 0.4% | 59.31 MiB/s, 18.98 Mtokens/s | 1.17 ns/step |
| M2.5 before | `parse-checking-utf8` | 20.5 ms | 20.6 ms | 0.4% | 60.96 MiB/s, 19.50 Mtokens/s | 1.17 ns/step |
| M2.5 before | `tree-destroy` | 311 us | 322 us | 6.1% | 4026.85 MiB/s | 1.17 ns/step |
| M2.5 before | `parse-module-utf8` | 4.12 ms | 4.12 ms | 0.7% | 61.50 MiB/s | 1.17 ns/step |
| M2.5 before | `value-number-make` | 7.03 us | 7.05 us | 0.8% |  | 1.17 ns/step |
| M2.5 before | `value-classify` | 2.15 us | 2.16 us | 1.6% |  | 1.17 ns/step |
| M2.5 before | `handle-scope-8` | 91.8 ns | 91.8 ns | 0.2% |  | 1.17 ns/step |
| M2.5 before | `slots-store-256` | 4.04 us | 4.06 us | 1.3% |  | 1.17 ns/step |
| M2.5 before | `slots-new-16` | 152 ns | 154 ns | 2.4% |  | 1.17 ns/step |
| M2.5 before | `string-concat-64` | 100 ns | 101 ns | 1.0% |  | 1.17 ns/step |
| M2.5 before | `string-append-1024` | 685 us | 686 us | 0.5% |  | 1.17 ns/step |
| M2.5 before | `object-create-add-8` | 1.39 us | 1.41 us | 1.5% |  | 1.17 ns/step |
| M2.5 before | `object-get-own-256` | 19.9 us | 19.9 us | 5.0% |  | 1.17 ns/step |
| M2.5 before | `object-get-chain4-256` | 40.6 us | 40.8 us | 2.6% |  | 1.17 ns/step |
| M2.5 before | `object-set-existing-256` | 29.8 us | 30.1 us | 5.2% |  | 1.17 ns/step |
| M2.5 before | `object-location-load-256` | 6.36 us | 6.41 us | 0.8% |  | 1.17 ns/step |
| M2.5 before | `object-dictionary-add-delete-64` | 14.1 us | 14.2 us | 1.3% |  | 1.17 ns/step |
| M2.5 after | `calibration-xorshift` | 1.17 ns/step | 1.17 ns/step | 0.1% |  | 1.18 ns/step |
| M2.5 after | `source-decode-utf8` | 2.09 ms | 2.09 ms | 6.2% | 359.74 MiB/s | 1.18 ns/step |
| M2.5 after | `tokenize-utf8` | 7.07 ms | 7.08 ms | 0.3% | 176.94 MiB/s, 56.61 Mtokens/s | 1.18 ns/step |
| M2.5 after | `parse-utf8` | 20.9 ms | 20.9 ms | 0.6% | 59.90 MiB/s, 19.16 Mtokens/s | 1.18 ns/step |
| M2.5 after | `parse-checking-utf8` | 20.2 ms | 20.3 ms | 3.3% | 61.80 MiB/s, 19.77 Mtokens/s | 1.18 ns/step |
| M2.5 after | `tree-destroy` | 478 us | 501 us | 10.7% | 2618.35 MiB/s | 1.18 ns/step |
| M2.5 after | `parse-module-utf8` | 4.09 ms | 4.12 ms | 1.4% | 61.88 MiB/s | 1.18 ns/step |
| M2.5 after | `value-number-make` | 7.63 us | 7.78 us | 2.6% |  | 1.18 ns/step |
| M2.5 after | `value-classify` | 2.21 us | 2.21 us | 1.3% |  | 1.18 ns/step |
| M2.5 after | `handle-scope-8` | 90.5 ns | 91 ns | 3.6% |  | 1.18 ns/step |
| M2.5 after | `slots-store-256` | 4.04 us | 4.12 us | 4.0% |  | 1.18 ns/step |
| M2.5 after | `slots-new-16` | 165 ns | 168 ns | 3.9% |  | 1.18 ns/step |
| M2.5 after | `string-concat-64` | 102 ns | 103 ns | 3.1% |  | 1.18 ns/step |
| M2.5 after | `string-append-1024` | 686 us | 694 us | 3.8% |  | 1.18 ns/step |
| M2.5 after | `object-create-add-8` | 1.52 us | 1.54 us | 2.3% |  | 1.18 ns/step |
| M2.5 after | `object-get-own-256` | 20.4 us | 20.5 us | 1.0% |  | 1.18 ns/step |
| M2.5 after | `object-get-chain4-256` | 40.2 us | 41.9 us | 6.8% |  | 1.18 ns/step |
| M2.5 after | `object-set-existing-256` | 30.3 us | 30.7 us | 1.3% |  | 1.18 ns/step |
| M2.5 after | `object-location-load-256` | 6.5 us | 6.52 us | 1.2% |  | 1.18 ns/step |
| M2.5 after | `object-dictionary-add-delete-64` | 15.4 us | 15.8 us | 2.8% |  | 1.18 ns/step |
| M2.6 before | `calibration-xorshift` | 1.17 ns/step | 1.17 ns/step | 0.1% |  | 1.18 ns/step |
| M2.6 before | `source-decode-utf8` | 2.09 ms | 2.09 ms | 6.2% | 359.74 MiB/s | 1.18 ns/step |
| M2.6 before | `tokenize-utf8` | 7.07 ms | 7.08 ms | 0.3% | 176.94 MiB/s, 56.61 Mtokens/s | 1.18 ns/step |
| M2.6 before | `parse-utf8` | 20.9 ms | 20.9 ms | 0.6% | 59.90 MiB/s, 19.16 Mtokens/s | 1.18 ns/step |
| M2.6 before | `parse-checking-utf8` | 20.2 ms | 20.3 ms | 3.3% | 61.80 MiB/s, 19.77 Mtokens/s | 1.18 ns/step |
| M2.6 before | `tree-destroy` | 478 us | 501 us | 10.7% | 2618.35 MiB/s | 1.18 ns/step |
| M2.6 before | `parse-module-utf8` | 4.09 ms | 4.12 ms | 1.4% | 61.88 MiB/s | 1.18 ns/step |
| M2.6 before | `value-number-make` | 7.63 us | 7.78 us | 2.6% |  | 1.18 ns/step |
| M2.6 before | `value-classify` | 2.21 us | 2.21 us | 1.3% |  | 1.18 ns/step |
| M2.6 before | `handle-scope-8` | 90.5 ns | 91 ns | 3.6% |  | 1.18 ns/step |
| M2.6 before | `slots-store-256` | 4.04 us | 4.12 us | 4.0% |  | 1.18 ns/step |
| M2.6 before | `slots-new-16` | 165 ns | 168 ns | 3.9% |  | 1.18 ns/step |
| M2.6 before | `string-concat-64` | 102 ns | 103 ns | 3.1% |  | 1.18 ns/step |
| M2.6 before | `string-append-1024` | 686 us | 694 us | 3.8% |  | 1.18 ns/step |
| M2.6 before | `object-create-add-8` | 1.52 us | 1.54 us | 2.3% |  | 1.18 ns/step |
| M2.6 before | `object-get-own-256` | 20.4 us | 20.5 us | 1.0% |  | 1.18 ns/step |
| M2.6 before | `object-get-chain4-256` | 40.2 us | 41.9 us | 6.8% |  | 1.18 ns/step |
| M2.6 before | `object-set-existing-256` | 30.3 us | 30.7 us | 1.3% |  | 1.18 ns/step |
| M2.6 before | `object-location-load-256` | 6.5 us | 6.52 us | 1.2% |  | 1.18 ns/step |
| M2.6 before | `object-dictionary-add-delete-64` | 15.4 us | 15.8 us | 2.8% |  | 1.18 ns/step |
| M2.6 after | `calibration-xorshift` | 1.17 ns/step | 1.17 ns/step | 0.2% |  | 1.16 ns/step |
| M2.6 after | `source-decode-utf8` | 2.1 ms | 2.1 ms | 0.6% | 357.74 MiB/s | 1.16 ns/step |
| M2.6 after | `tokenize-utf8` | 7.08 ms | 7.1 ms | 0.5% | 176.66 MiB/s, 56.52 Mtokens/s | 1.16 ns/step |
| M2.6 after | `parse-utf8` | 20.6 ms | 20.6 ms | 1.1% | 60.87 MiB/s, 19.48 Mtokens/s | 1.16 ns/step |
| M2.6 after | `parse-checking-utf8` | 20 ms | 20 ms | 0.6% | 62.70 MiB/s, 20.06 Mtokens/s | 1.16 ns/step |
| M2.6 after | `tree-destroy` | 331 us | 337 us | 16.1% | 3785.13 MiB/s | 1.16 ns/step |
| M2.6 after | `parse-module-utf8` | 4.01 ms | 4.02 ms | 0.9% | 63.13 MiB/s | 1.16 ns/step |
| M2.6 after | `value-number-make` | 7.47 us | 7.51 us | 1.9% |  | 1.16 ns/step |
| M2.6 after | `value-classify` | 2.13 us | 2.15 us | 1.2% |  | 1.16 ns/step |
| M2.6 after | `handle-scope-8` | 87.9 ns | 89 ns | 3.4% |  | 1.16 ns/step |
| M2.6 after | `slots-store-256` | 3.93 us | 3.96 us | 3.0% |  | 1.16 ns/step |
| M2.6 after | `slots-new-16` | 157 ns | 158 ns | 1.1% |  | 1.16 ns/step |
| M2.6 after | `string-concat-64` | 98.7 ns | 99.5 ns | 1.7% |  | 1.16 ns/step |
| M2.6 after | `string-append-1024` | 657 us | 658 us | 0.4% |  | 1.16 ns/step |
| M2.6 after | `object-create-add-8` | 1.38 us | 1.42 us | 9.5% |  | 1.16 ns/step |
| M2.6 after | `object-get-own-256` | 42 us | 42.5 us | 1.4% |  | 1.16 ns/step |
| M2.6 after | `object-get-chain4-256` | 68.8 us | 70.1 us | 4.1% |  | 1.16 ns/step |
| M2.6 after | `object-set-existing-256` | 51 us | 51.5 us | 2.1% |  | 1.16 ns/step |
| M2.6 after | `object-location-load-256` | 6.53 us | 6.53 us | 4.3% |  | 1.16 ns/step |
| M2.6 after | `object-dictionary-add-delete-64` | 17.7 us | 17.7 us | 0.8% |  | 1.16 ns/step |
| M2.7 before | `calibration-xorshift` | 1.17 ns/step | 1.17 ns/step | 0.2% |  | 1.16 ns/step |
| M2.7 before | `source-decode-utf8` | 2.1 ms | 2.1 ms | 0.6% | 357.74 MiB/s | 1.16 ns/step |
| M2.7 before | `tokenize-utf8` | 7.08 ms | 7.1 ms | 0.5% | 176.66 MiB/s, 56.52 Mtokens/s | 1.16 ns/step |
| M2.7 before | `parse-utf8` | 20.6 ms | 20.6 ms | 1.1% | 60.87 MiB/s, 19.48 Mtokens/s | 1.16 ns/step |
| M2.7 before | `parse-checking-utf8` | 20 ms | 20 ms | 0.6% | 62.70 MiB/s, 20.06 Mtokens/s | 1.16 ns/step |
| M2.7 before | `tree-destroy` | 331 us | 337 us | 16.1% | 3785.13 MiB/s | 1.16 ns/step |
| M2.7 before | `parse-module-utf8` | 4.01 ms | 4.02 ms | 0.9% | 63.13 MiB/s | 1.16 ns/step |
| M2.7 before | `value-number-make` | 7.47 us | 7.51 us | 1.9% |  | 1.16 ns/step |
| M2.7 before | `value-classify` | 2.13 us | 2.15 us | 1.2% |  | 1.16 ns/step |
| M2.7 before | `handle-scope-8` | 87.9 ns | 89 ns | 3.4% |  | 1.16 ns/step |
| M2.7 before | `slots-store-256` | 3.93 us | 3.96 us | 3.0% |  | 1.16 ns/step |
| M2.7 before | `slots-new-16` | 157 ns | 158 ns | 1.1% |  | 1.16 ns/step |
| M2.7 before | `string-concat-64` | 98.7 ns | 99.5 ns | 1.7% |  | 1.16 ns/step |
| M2.7 before | `string-append-1024` | 657 us | 658 us | 0.4% |  | 1.16 ns/step |
| M2.7 before | `object-create-add-8` | 1.38 us | 1.42 us | 9.5% |  | 1.16 ns/step |
| M2.7 before | `object-get-own-256` | 42 us | 42.5 us | 1.4% |  | 1.16 ns/step |
| M2.7 before | `object-get-chain4-256` | 68.8 us | 70.1 us | 4.1% |  | 1.16 ns/step |
| M2.7 before | `object-set-existing-256` | 51 us | 51.5 us | 2.1% |  | 1.16 ns/step |
| M2.7 before | `object-location-load-256` | 6.53 us | 6.53 us | 4.3% |  | 1.16 ns/step |
| M2.7 before | `object-dictionary-add-delete-64` | 17.7 us | 17.7 us | 0.8% |  | 1.16 ns/step |
| M2.7 after | `calibration-xorshift` | 1.20 ns/step | 1.20 ns/step | 2.0% |  | 1.17 ns/step |
| M2.7 after | `source-decode-utf8` | 2.16 ms | 2.16 ms | 0.5% | 347.32 MiB/s | 1.17 ns/step |
| M2.7 after | `tokenize-utf8` | 7.4 ms | 7.41 ms | 0.1% | 168.98 MiB/s, 54.06 Mtokens/s | 1.17 ns/step |
| M2.7 after | `parse-utf8` | 21.6 ms | 21.7 ms | 0.4% | 57.85 MiB/s, 18.51 Mtokens/s | 1.17 ns/step |
| M2.7 after | `parse-checking-utf8` | 21 ms | 21 ms | 0.4% | 59.54 MiB/s, 19.05 Mtokens/s | 1.17 ns/step |
| M2.7 after | `tree-destroy` | 338 us | 346 us | 9.4% | 3704.94 MiB/s | 1.17 ns/step |
| M2.7 after | `parse-module-utf8` | 4.2 ms | 4.21 ms | 0.4% | 60.30 MiB/s | 1.17 ns/step |
| M2.7 after | `value-number-make` | 7.62 us | 7.66 us | 1.4% |  | 1.17 ns/step |
| M2.7 after | `value-classify` | 2.21 us | 2.23 us | 1.5% |  | 1.17 ns/step |
| M2.7 after | `handle-scope-8` | 93.3 ns | 93.5 ns | 3.2% |  | 1.17 ns/step |
| M2.7 after | `slots-store-256` | 3.96 us | 4.05 us | 6.1% |  | 1.17 ns/step |
| M2.7 after | `slots-new-16` | 157 ns | 159 ns | 2.9% |  | 1.17 ns/step |
| M2.7 after | `string-concat-64` | 103 ns | 104 ns | 2.0% |  | 1.17 ns/step |
| M2.7 after | `string-append-1024` | 674 us | 678 us | 0.9% |  | 1.17 ns/step |
| M2.7 after | `object-create-add-8` | 1.69 us | 1.71 us | 3.0% |  | 1.17 ns/step |
| M2.7 after | `object-get-own-256` | 43.2 us | 44.8 us | 3.9% |  | 1.17 ns/step |
| M2.7 after | `object-get-chain4-256` | 71.4 us | 71.9 us | 2.6% |  | 1.17 ns/step |
| M2.7 after | `object-set-existing-256` | 53.3 us | 55.6 us | 5.5% |  | 1.17 ns/step |
| M2.7 after | `object-location-load-256` | 6.96 us | 7.01 us | 0.8% |  | 1.17 ns/step |
| M2.7 after | `object-dictionary-add-delete-64` | 17.8 us | 17.9 us | 1.1% |  | 1.17 ns/step |

**What the figures say.** The front end, the value word, the strings, the
atoms and the elements layer did not move beyond the spreads in any of the
three stories: `parse-utf8` is 20.2 to 21.0 ms throughout, `source-decode-utf8` 2.0 to 2.1 ms. M2.5 changed the
object rows by nothing the spreads resolve (`object-get-own-256` 19.9 us
before, 20.4 after) and added the layer's own program.

**M2.6 doubled the cost of the generic object operations, and nothing since
has changed it.** `object-get-own-256` went from 20.4 to 42.0 us (80 to
164 ns a get), `object-get-chain4-256` from 40.2 to 68.8 us,
`object-set-existing-256` from 30.3 to 51.0 us, and a read of an element through
[[Get]] (the elements program below) from 71 to 154 ns; the read of the same
element through the elements layer, 6.3 ns, did not move. M2.7 added about 3% on top
(42.0 to 43.2 us). Further trees built at the story's first commit show the step
is that commit's (868197a, "Route every object operation through a method
table and a call seam": 43.2 us, then 41.8 us at the host-type commit), not the
watches' (0e408b6 added nothing the case resolves: the watch is one
flag test on a property that has none). The step is in the route the method table gives the
operation: reading the source, each call enters through the table, opens a handle scope and
makes a cursor and a getter handle before it searches the shape, where the M2.5
path searched and returned. That was a reading; the profile and the fast paths written after it are under
"The fast paths of [[Get]], [[Set]] and [[HasProperty]]" below. A script's hot property access is meant
to go through the location records (`object-location-load-256`, 6.5 to 7.0 us, about 26 ns a load, not
moved by any of the three stories), not through [[Get]]. No budget on [[Get]] has been set, and none is
claimed met.

`bench/elements.c`, M2.5 after and M2.7 after (the same program, no change between): 

| Measurement | M2.5 after | M2.7 after |
| --- | --- | --- |
| Element read through the layer, 64 / 65,536 / 4,194,304 elements, masking on | 6.26 / 6.28 / 18.7 ns | 6.25 / 6.26 / 12.7 ns |
| The same through [[Get]] | 70.2 / 72.9 / 71.2 ns | 156.2 / 157.1 / 157.0 ns |
| Masking on minus off, through the layer | +0.00 / +0.02 / -2.8 ns | -0.03 / +0.02 / +0.5 ns |
| Bytes kept per element, packed / holey / sparse at 1,000 | 8.6 / 19.2 / 28.8 | 8.6 / 19.2 / 28.8 |
| Bytes kept per element, packed / holey / sparse at 100,000 | 11.1 / 16.6 / 36.7 | 11.1 / 16.6 / 36.7 |
| Fill, packed / holey / sparse at 1,000, ns per element | 123 / 147 / 161 | 133 / 157 / 176 |

The masking policy costs nothing the run resolves in the layer or through
[[Get]] (the largest differences are at 4,194,304 elements, where the read is
memory-bound and the two runs disagree in sign). The bytes are exact and the same at the two
commits.

`bench/watches.c` (M2.6 after / M2.7 after): setting and clearing one more watch costs
982 / 1,065 ns with 64 watches present, 2,640 / 2,751 ns with 4,095 and
31,360 / 31,517 ns with 65,535, which is linear in the number present from
a few thousand up (the clear walks the list). `bench/realms.c` (M2.7 after):
creating a realm costs 5.5 us at 1,000 realms (4.1 KB of heap and 26 objects each; the first
one, 13 us and 6.9 KB, includes the shapes and atoms every later realm shares), and keying,
creating, initializing and reading one binding 0.8 us. These are first
measurements with no earlier program to compare to.

### The fast paths of [[Get]], [[Set]] and [[HasProperty]] (before and after)

Profiled first (callgrind, release build, instructions per operation inside
the measured entry, 2,560 operations): the own-property [[Get]] took 1,720
instructions before the method table and 3,615 after it, a [[Set]] 2,860 and
4,735, a [[Get]] four prototypes up 3,834 and 6,336. The difference is handle
traffic, not the dispatch through the table and not the shape search (under
200 instructions of the 3,615): 18 handle lookups a get where there had been
8, six handles made where there had been two, two scopes opened where one had
been, and the arguments checked by the entry and again by the Ordinary method.
The fast paths (design.md) answer from storage without making any of it.

Three trees measured alternating, three rounds each, on one 32-thread x86-64
build host (GCC 16.2.0, `-O2`, release; calibration 1.17 ns/step on every run;
spread within a run 9% or less): the tree before the method table, the tree
with the table and no fast path, and the tree with the fast paths. The figure
is the best of the three rounds, per operation; the `object-has-*` cases were
added to the oldest tree for this, and the `object-dispatch-*` cases, which
call through the table, have no figure there because it had no table.

| Operation | Before the table | With the table | With the fast paths |
| --- | --- | --- | --- |
| [[Get]], own data property (`object-get-own-256`) | 74.6 ns | 164.7 ns | 54.0 ns |
| [[Get]], four prototypes up (`object-get-chain4-256`) | 158.6 ns | 276.8 ns | 57.1 ns |
| [[Set]], existing property (`object-set-existing-256`) | 114.0 ns | 212.7 ns | 54.4 ns |
| Element read through [[Get]], 64 / 65,536 / 4,194,304 elements | 70.6 / 71.0 / 70.3 ns | 153.5 / 157.5 / 160.8 ns | 45.2 / 46.6 / 45.6 ns |
| [[HasProperty]], own (`object-has-own-256`) | 27.8 ns | 107.6 ns | 33.9 ns |
| [[HasProperty]], four up (`object-has-chain4-256`) | 36.5 ns | 178.7 ns | 42.8 ns |
| `O.[[Get]]` through the table (`object-dispatch-get-own-256`) | none | 161.0 ns | 77.9 ns |
| `O.[[Set]]` through the table (`object-dispatch-set-existing-256`) | none | 203.7 ns | 84.0 ns |
| Location load (`object-location-load-256`, unchanged path) | 25.1 ns | 26.3 ns | 26.8 ns |

[[HasProperty]] is the one row not back to where it was (6 ns more): before the
table it read storage with nothing to ask, and the walk now asks each object's
type whether its methods are the Ordinary ones. `object-create-add-8` and the
dictionary case, which take no fast path, are within the spreads of the tree
with the table.

### The cleared report (before and after)

The atom table and the transition tables were moved onto the heap's cleared
report: each keeps its live count from the report the heap makes after a
collection, where it had read every slot to count. `bench/atom_table.c` and
`bench/object_shapes.c` gained a case that drops N entries, collects, and
times the collection against one that drops N plain objects instead (the
extra per cleared entry is the table's work, the report included), and a
case that counts the live atoms. Both programs ran at the commit before the
move with the new cases copied in, then with the move; the load was 10 to 22
on 12 threads throughout, so only a large difference means anything.

| Measurement | Before | After |
| --- | --- | --- |
| Collection time per cleared atom, N = 1,000 / 64,000 / 1,000,000 | +93.9 / +86.4 / +51.7 ns | +80.5 / +94.6 / +55.5 ns |
| Counting the live atoms, 1,013 / 64,013 / 1,000,013 held | 45.1 us / 2.19 ms / 34.7 ms | 2.6 / 3.0 / 1.6 ns |
| Collection time per cleared transition child, N = 64 / 1,000 / 64,000 | -48.6 / +24.5 / +74.0 ns | +11.8 / +26.4 / -36.5 ns |
| Bytes per entry (atoms; transition children) | 24.0 to 29.2; 8.0 to 8.5 | unchanged: the count is eight bytes in each table's header |

Counting, which a rebuild and the fan-out check on every new transition do,
went from a read of every slot to a field; the cost of the report at
collection is within the noise of the run, as it should be (it visits only
the cleared slots, which the collector visited anyway).

Code units added the two source-identity cases. A unit is named by the SHA-256
of its source and compile options, computed by the security library, so a load
that looks a unit up pays it. The figures below are from a different machine
class than those above, a 32-thread x86-64 build host, with the same compiler;
"before" was taken on the tree before the first change and "after" on the
last, one run each of fifteen repeats.

| Story | Case | Best | Median | Spread | Throughput | Calibration (best) |
| --- | --- | --- | --- | --- | --- | --- |
| M3.1 before | `source-decode-utf8` | 2.33 ms | 2.38 ms | 2.9% | | 1.24 ns/step |
| M3.1 before | `tokenize-utf8` | 7.46 ms | 7.52 ms | 1.6% | | 1.24 ns/step |
| M3.1 before | `parse-utf8` | 22.9 ms | 23.4 ms | 2.8% | | 1.24 ns/step |
| M3.1 after | `source-decode-utf8` | 2.24 ms | 2.36 ms | 7.3% | 334 MiB/s | 1.20 ns/step |
| M3.1 after | `tokenize-utf8` | 7.97 ms | 8.30 ms | 7.2% | | 1.20 ns/step |
| M3.1 after | `parse-utf8` | 22.8 ms | 23.4 ms | 4.8% | 55 MiB/s | 1.20 ns/step |
| M3.1 | `source-identity-utf8` | 4.13 ms | 4.20 ms | 4.2% | 303 MiB/s | 1.20 ns/step |
| M3.1 | `source-identity-utf16` | 7.86 ms | 8.23 ms | 29.7% | 307 MiB/s | 1.20 ns/step |

The identity costs about 3.2 ns a byte: 1.8 times the decoding of the same
source and 18% of parsing it (4.13 ms against 22.8 ms for the five seeds,
1.3 MB). It is affordable on a load that would otherwise parse and compile,
and it is the first thing to make faster if a cache of compiled units makes
the hit path the common one. No front-end code changed; the front-end rows
differ by no more than their spreads.

## The interpreter (milestone 3, story 2)

The permanent interpreter benchmark set is the shape-measurement set
(`bench/object_shapes.c`, with `bench/realms.c`) and `bench/interp.c`, which
runs a counted loop (`sum += i; i++` for a million iterations, five million
instructions) with no pauses, and with the run paused at every 1,000th, 100th
and 10th poll. A pause is a vote of a key whose request stays pending, so with
a pacer registered every poll takes the slow path and asks it; the figure
"a poll over the plain run" is that slow path, not the pause. First figures
(one run of nine repeats, GCC 16.2.0, `-O2`, a 32-thread x86-64 build host that
was lightly loaded; calibration 1.13 ns/step):

| Case | Best | Median | Spread |
| --- | --- | --- | --- |
| Loop, no pauses | 25.56 ns an instruction | 25.63 ns | 1.4% |
| Paused at every 1,000th poll (1,000 pauses) | 41.32 ns | 41.51 ns | 7.9% |
| Paused at every 100th poll (10,000 pauses) | 41.17 ns | 41.37 ns | 0.9% |
| Paused at every 10th poll (100,000 pauses) | 40.45 ns | 41.41 ns | 4.8% |

A poll that asks a key costs about 75 to 80 ns over the plain one, and a pause
and its resume cost too little to separate from that at these counts (the rows
differ by their spreads).

Second figures, after the decode was fixed (same container and host class, one
run of nine repeats; calibration 1.11 ns/step). The first profile (callgrind,
plain loop) put the generic `glecma_decode` first; the loop now decodes a
verified stream without the bounds checks (the narrow form reads a byte an
operand), takes the opcode's row without a lookup that can refuse, and adds and
compares two int32 words in 64 bits instead of through doubles:

| Case | Best | Median | Spread |
| --- | --- | --- | --- |
| Loop, no pauses | 12.24 ns an instruction | 12.50 ns | 3.6% |
| Paused at every 1,000th poll (1,000 pauses) | 26.96 ns | 27.10 ns | 2.1% |
| Paused at every 100th poll (10,000 pauses) | 27.23 ns | 27.38 ns | 0.6% |
| Paused at every 10th poll (100,000 pauses) | 28.54 ns | 28.77 ns | 1.8% |

The plain loop went from 25.6 to 12.2 ns an instruction (2.1 times). What is
left, from the profile of the plain loop (roughly a thousand machine instructions
an iteration of five VM instructions, setup included, of which the back-edge poll is a
third: `grcore_stack_poll`, two `grcore_stack_slots` lookups, fuel flush,
the GC point): the dispatch `switch` itself is about 10 machine instructions
an instruction, 5% of the run, which bounds what any dispatch technique could
save. **Dispatch stays a `switch`**: computed goto was not built, because the
profile bounds its gain below the run's noise and the decision is the rule's.
No CONVENTIONS row and no second arm. The next costs, in order, are the poll
(a third) and the decode of the wide form (the bench's emitter writes every
instruction wide; a compiled unit's stream is narrow, which the new narrow
path serves).

The pinned set is the shape and realm measurements plus `bench/interp.c`,
whose paused rows are the paused-and-resumed loop; `interp --plain-once` runs
the plain loop once for a profiler.

### Story 3 of the third milestone: the interpreter with the compiler's instructions

The pinned set (the shape and realm measurements and `bench/interp.c`) was run before this story's interpreter work
(the figures above: 12.24 ns an instruction for the plain loop with the calibration case at 1.11 ns a step) and after,
in the same container image on the same host class, which was shared with other work during these runs (load average 6
to 9):

| Case | After (two full runs) | Calibration of the run |
| --- | --- | --- |
| Integer loop, no pauses | 15.23 and 15.07 ns an instruction | 1.22 and 1.37 ns a step |
| Double loop, no pauses (new) | 15.40 and 14.98 ns an instruction | the same runs |

The integer loop reads 1.23 times the earlier figure while the calibration case reads 1.1 to 1.2 times its earlier
figure, so the difference is mostly the host; a residue of up to ten percent is possible and is not separable on a
loaded host. What the story added to the loop's path is the fill of the frame's new header words at a call (not on this
loop) and the broader dispatch of `step_frame`; the loop's own instructions take the same path as before. The loop is to
be measured again on an idle host with the full gate set.

The new double loop is the story's leftover: the value-word measurement taken again under the real dispatch loop. A
double accumulator costs what the integer one does (see design.md, "The value word").

### Story 3b of the third milestone: compiling a function on its first call

The pinned interpreter set was run before the story (the paused and unpaused loops) and after, in the same image on
the same host class, which was loaded by other work during both runs (load average above 17 at the second):

| Case | Before | After |
| --- | --- | --- |
| Integer loop, no pauses | 14.17 ns an instruction | 13.13 ns |
| Paused at every 1000th, 100th, 10th poll | 30.25, 30.45, 31.66 ns | 28.19, 28.31, 29.98 ns |
| Double loop, no pauses | 14.54 ns | 13.51 ns |
| Calibration | 1.14 ns a step | 1.11 ns |

The loops do not call a function, so the story left their path alone; the figures agree within the host's noise and
show no regression. The new case in `bench/interp.c` times a script of 256 small functions (each holding one inner
function): the lazy compile of the script (functions left uncompiled) at about 1.6 microseconds a function, the eager
compile (every function and inner function) at about 10.8 microseconds a function, and the compile of each function
from its constant at its first call at about 9.8 microseconds. A script that calls few of its functions therefore pays
the compile of those alone. The figures were taken on a loaded host (spread 3 to 18 percent) and are to be taken
again on an idle one with the full gate set.

### Story 5 of the third milestone: the remaining expressions and statements

The pinned interpreter set (`bench/interp.c`) was run on the tree before the story (8d68314) and after, in the same image
on the same host class, twice each in alternation (the host was shared with other work; spread up to 30 percent on one
run):

| Case | Before (two runs) | After (two runs) |
| --- | --- | --- |
| Integer loop, no pauses | 14.22 and 15.37 ns an instruction | 14.17 and 15.04 ns |
| Paused at every 1000th, 100th, 10th poll | 30.86, 31.27, 32.48 and 32.39, 33.01, 34.55 ns | 29.68, 29.73, 30.96 and 31.53, 31.52, 33.11 ns |
| Double loop, no pauses | 14.61 and 15.33 ns | 13.88 and 14.75 ns |
| Compile on first call, a function | 10.27 and 10.79 us | 9.90 and 10.55 us |
| Calibration | 1.18 and 1.24 ns a step | 1.13 and 1.33 ns |

The loops and compiles agree within the host's noise: the story added no cost to the dispatch loop's path. The new
cases of `bench/interp.c` (`story 5 ...`) time one loop each of a construct against the plain form it replaces, 200,000
iterations, in the bare interpreter world (an iterator is written in the script). After, on the first of the two runs:
the figures are nanoseconds an iteration of the loop, the script's whole run divided by its iterations: plain property reads
4,790 ns for sixteen instructions an iteration, an object pattern with a default 6,660 ns (22
instructions), an object rest 16,800 ns (194, the copy of the rest), a call with a default and a rest 7,590 ns (29), a
tagged template 4,890 ns (17), a for-of over four values from a script iterator 10,700 ns (60.5) and a BigInt add 3,900
ns (14). They are to be taken again on an idle host with the full
gate set.

### Built-in calls through the three layers

`bench/builtins.c` times a script of one loop per case in a realm with the built-ins, from the run's start to its end,
and reports nanoseconds an iteration, with the empty loop's cost taken away for "a call". The cases: a scalar built-in
with its layer-1 fast path (`hasOwnProperty` on an own string key), the same call with the agent forced to the
general path (the dialect's steps), a built-in that is a kernel bound directly (`Object.is`), `push` of one value with
and without its fast path, and a callback-heavy built-in (`join` over eight objects whose `toString` is script). The
fast-path column counts the calls a fast path completed, so a case that was meant to use one is seen to have done so.

**What the empty-loop figure contains.** The scripts of every table below but the promise jobs' keep their counters in
global variables, and a global access takes the general path of the object model. The empty loop's 4,000 to 6,000 ns an
iteration are almost all that: `callgrind` counts about 57,000 machine instructions an iteration of it, and about 2,800
for the same loop inside a function, where the counters are registers. The bodies of the cases read and write globals too, so a figure "over the empty loop" still holds the global accesses the body makes beyond
the loop's own; compare such cases with each other and do not read one as the cost of the feature alone. New cases put
their loop in a function and have an empty loop in a function to be judged against.

One full run in the pinned build image, release build, on a shared host (the calibration case reads 1.17 ns a step;
the spread of each case was 2 to 14 percent):

| Case | ns a call over the empty loop | Layer |
| --- | --- | --- |
| `hasOwnProperty`, fast path | 1,552 | 1 |
| `hasOwnProperty`, general path | 6,684 | 2 |
| `Object.is` (kernel bound directly) | 2,911 | 3 |
| `push` of one value, fast path | 2,493 | 1 |
| `push` of one value, general path | 7,418 | 2 |
| `join` of eight objects, script `toString` | 44,379 an iteration, 797 instructions | 2 |

The fast path takes the scalar call to a fifth of the general path's cost (instructions an iteration: 18 against 38 for
`hasOwnProperty`, 12 against 49 for `push`). The figures are from a loaded host and show the ratios, not the
machine's limit. The `join` case is the baseline a callback-heavy built-in is judged against when the group
stories move built-ins from the dialect to kernels.

The fundamental objects have four more cases, from a later run of the same program in the same image on a shared host
with a load average of 6 (the empty loop 4,034 ns, the spread of each case 5 to 11 percent; the cases above repeated
within 12 percent in it):

| Case | ns an iteration over the empty loop | instructions an iteration |
| --- | --- | --- |
| `Object.keys` of an object with eight properties | 38,141 | 386 |
| `for-in` over an object with eight properties | 179,264 | 1,233 |
| a call of a script function | 1,317 | 17 |
| a call of the same function bound to one argument | 2,635 | 16 |

A bound call costs about two calls: the delegation from the bound function to its target. Property enumeration has no
fast path; these are the figures a later one is judged against.

A property read and written through a proxy has six cases, beside the same on the object, from a full run of the same
program in the same image on a shared host (calibration 1.71 ns a step, spread 21 percent, so the figures show ratios
only; the empty loop 4,378 ns an iteration):

| Case | ns an iteration | instructions an iteration |
| --- | --- | --- |
| get of a property of an object | 3,969 | 13 |
| get through a proxy with no trap | 5,602 | 40 |
| get through a proxy with a `get` trap | 8,845 | 60 |
| set of a property of an object | 3,409 | 12 |
| set through a proxy with no trap | 15,206 | 129 |
| set through a proxy with a `set` trap (which writes the target) | 8,446 | 62 |

Every operation on a proxy runs a routine of the image; there is no fast path. A set through a proxy with no trap
costs more than one with a trap because the forwarded [[Set]] keeps the proxy as the receiver, so the target's
[[Set]] asks the proxy for its property and defines it, two more routines.

A generator walked by a loop, through a chain of iterator helpers, and through the same work written by hand in the loop,
the best of three full runs of the same program in the same image on a loaded shared host (spread 13 to 58 percent, so
the figures show ratios only; the empty loop 4,568 ns an iteration in the best run). An iteration is one value the
generator yields:

| Case | ns an iteration | instructions an iteration |
| --- | --- | --- |
| `for-of` over a generator | 7,807 | 62 |
| `map`, `filter` and `take` written by hand in the loop | 10,245 | 76 |
| `.map(f).filter(g).take(n)` | 21,156 | 240 |

A chain of three helpers costs about twice the loop written by hand: each value crosses three more suspended frames and
two calls of a callback, and each crossing makes a result object. This is what a compiled tier that inlines a helper's
step is judged against.

Promise jobs, each case with its loop inside a function, from one full run of the same program in the same image on a
loaded shared host (calibration 1.88 ns a step; the spread of the cases 3 to 19 percent, so the figures show ratios
only). The run drains the jobs, so a figure holds the making of the promises and the running of their jobs:

| Case | ns an iteration | instructions an iteration |
| --- | --- | --- |
| empty loop, inside a function | 168 | 10 |
| a chain of 20,000 `then` calls, a script handler each | 46,467 | 355 |
| `Promise.all` over 20,000 resolved promises | 81,224 | 654 |
| an `await` of a number in a loop of 20,000 | 47,128 | 300 |

The cost of one is the same for 100 promises as for 20,000. All of it is routines of the image, with no fast path;
the cells `promise_prototype_initial` and `promise_species` are there for one, and these figures are what it is judged
against.

The iterator and generator properties, and the validity cell over their prototypes, make a realm larger
(`bench/realms.c`, 1,000 realms, one run before and one after on the same loaded host):

| Build | ns to create one | heap bytes each | objects each |
| --- | --- | --- | --- |
| before | 503,536 | 85,595 | 899 |
| with them | 543,999 | 103,174 | 1,089 |

The Promise properties, `AsyncFunction`, `Array.fromAsync` and the two cells of the Promise objects take a realm to 109,270
bytes and 1,153 objects (the same program; the host was too loaded for a time beside the two above).
The rest of Number and BigInt, `Math` and the number parsers take it to 146,711 bytes and 1,534 objects.

**Functions of numbers.** `--match 'number: '` runs each case with its fast path and with the agent forced to the general path, the
loop inside a function. Medians of one full run in the pinned build image, release build, on a shared host with a load average of 10 to 16
(calibration 1.78 ns a step; the empty loop's median 412 ns, not taken away here):

| Case | fast path, ns an iteration | general path | instructions, fast and general |
| --- | --- | --- | --- |
| `Math.abs` | 4,919 | 7,730 | 12, 16 |
| `Math.floor` | 5,335 | 7,778 | 13, 17 |
| `Math.max` of two | 4,942 | 9,388 | 13, 58 |
| `Math.sqrt` | 4,319 | 6,399 | 12, 16 |
| `Math.sin` | 4,179 | 7,598 | 12, 16 |
| `Math.pow` | 5,185 | 6,769 | 13, 21 |
| `toString` of an integer | 4,690 | 6,957 | 11, 27 |
| `toString` of a fraction | 5,155 | 8,276 | 12, 28 |
| `toFixed(2)` of a fraction | 5,216 | 7,130 | 13, 48 |
| `parseInt` of five digits | 4,983 | 8,083 | 12, 24 |
| `parseFloat` of six characters | 4,674 | 8,284 | 11, 19 |
| `isNaN` | 3,991 | 5,660 | 11, 17 |
| `isFinite` | 3,450 | 3,305 | 11, 18 |

The spread of a case was 7 to 81 percent, so the figures show that a fast path takes about a third off a call and no more than that.
`isFinite` had the widest spread; in a run before this one its medians were 3,938 and 5,778. The function itself is a small part: `Math.sin` costs what
`Math.abs` does. What is left is the call: the arguments' list and the property reads of `Math` and of the function, through the global object.

**BigInt.** Two sizes, one below an increment's work and one far past it (load average 10 to 12, spread 4 to 45 percent; best of the run):

| Case | ns an iteration | instructions |
| --- | --- | --- |
| multiply of 1,000 bits by itself | 10,507 | 17 |
| `toString()` of 1,000 bits | 21,973 | 32 |
| multiply of 1,000,000 bits by itself | 47,051,227 | 37,372 |
| `toString()` of 1,000,000 bits | 461,524,152 | 1,172,551 |

The instructions of the last two are the loop that calls the kernel for one increment after another: the run can pause at each of
its turns.

### Strings

**What decides how a string is held.** `bench/builtins.c --match 'string sweep'` does the same work at sizes that double and
reports the time of one iteration: level where the work is linear, doubling with the size where it is not. Two builds of one tree
in the pinned build image, release build: strings that share text as they do (see "Shared text" in `design.md`), and the
same source with the length from which they share set past every string, so that each holds its own. A process a sweep, a heap that
collects at 16 MB, a shared host with a load average of 10 to 12. Best of a run and its median, ns an iteration:

| `s += 'x'`, N times | text shared | every string its own text |
| --- | --- | --- |
| 16,000 | 1,272 (1,411) | 7,153 (10,366) |
| 32,000 | 1,443 (1,457) | 10,046 (16,715) |
| 64,000 | 1,386 (1,476) | 15,588 (18,861) |
| 128,000 | 1,369 (1,483) | 28,705 (35,860) |
| 256,000 | 1,458 (1,492) | 48,496 (68,194) |
| 512,000 | 1,484 (1,498) | not run |
| 1,024,000 | 1,492 (1,513) | not run |

The spread was 3 to 16 percent with the text shared and 34 to 76 without, which does not touch the conclusion: one side is level over a
64-fold range and the other grows about seven-fold over a 16-fold one, toward doubling with the size as the copy
outgrows the rest of the iteration.

The same for a string that is read at each step, and for the two ways to take a long one apart (spread 4 to 45 percent shared, 12 to
82 not):

| Case | N | text shared | every string its own text |
| --- | --- | --- | --- |
| `s += 'x'; s.charCodeAt(i)` | 16,000 | 9,563 (12,449) | 20,149 (21,239) |
| | 64,000 | 9,887 (11,144) | 21,852 (26,896) |
| | 256,000 | 11,982 (12,555) | 73,064 (78,388) |
| | 1,024,000 | 11,188 (11,789) | not run |
| `s.slice(i)` for every `i` | 16,000 | 15,284 (16,562) | 12,395 (13,617) |
| | 64,000 | 14,927 (16,193) | 24,663 (38,897) |
| | 256,000 | 13,589 (18,236) | 64,367 (95,226) |
| | 1,024,000 | 19,118 (22,469) | not run |
| `s = s.substring(1)` until nothing is left | 16,000 | 14,037 (14,705) | 11,651 (13,526) |
| | 64,000 | 13,960 (14,404) | 22,226 (24,345) |
| | 256,000 | 14,318 (14,757) | 57,469 (98,741) |
| | 1,024,000 | 9,232 (12,702) | not run |

`slice(i)` of one text is not wholly linear: a part shorter than an eighth of the text is copied, so that it does not keep the
text alive, and those copies come to 1/128 of what copying every part costs. That is the rise at 1,024,000. `substring(1)` has no
such term, since each text is taken from the one before. At 16,000 units a copy is quicker than a view by about a fifth.

**The methods.** `--match 'string: '`: one call an iteration on a string of 43 units, inside a function, with the fast path and with the agent forced
to the general one. The best of two runs of the whole program (ns an iteration, a load average of 9 to 15, spread 2 to 71 percent):

| Method | fast path | general path | instructions, fast and general |
| --- | --- | --- | --- |
| `charCodeAt` | 6,654 | 10,765 | 13, 27 |
| `codePointAt` | 5,825 | 6,605 | 13, 27 |
| `charAt` | 5,171 | 6,339 | 13, 27 |
| `indexOf` | 5,401 | 8,250 | 12, 38 |
| `slice` | 5,827 | 9,889 | 13, 69 |
| `substring` | 6,039 | 10,659 | 13, 56 |
| `startsWith` | none | 14,803 | 41 |
| `trim` | none | 9,692 | 21 |
| `toUpperCase` | none | 10,836 | 23 |
| `replace` | none | 10,992 | 63 |
| `split` | none | 35,133 | 56 |
| `localeCompare` | none | 8,355 | 34 |
| `normalize` | none | 9,067 | 42 |

The figures in instructions are the ones to rely on; the times say that a fast path takes from a tenth to two fifths off a call and that
what is left is the call itself.

**The rest of the set, before and after String.** The 56 cases of `bench/builtins.c` that existed before, two runs of each build in
alternation: every case executes the same number of the engine's instructions as before but one, the `await` loop (300 an iteration before, 308 after: an
await's job now checks that its computation still exists). The times moved by a factor of 0.54 to 2.0 either way with a median of
0.82 (the four of BigInt left out), which is the host and says nothing of the engine. The plain loop of `bench/interp.c` ran at 19 or at 38 ns an instruction in both builds, by the moment; counted by `callgrind` it
is 1,323 million machine instructions before and 1,255 million after.

### Arrays

**The methods.** `bench/builtins.c --match 'array: '`, release build in the pinned build image, a 32-thread x86-64 host that other work shared
(load average 16), the quietest of three runs of the whole program (spread 2 to 15 percent; the loop around the call is taken off). The first group is
one call an iteration; the second is one call on 100,000 elements, divided by the elements, with a callback that does next to nothing.

| One call | ns | instructions |
| --- | --- | --- |
| `push` and `pop`, fast path | 4,051 | 15 |
| the same, general path | 11,634 | 73 |
| `a[i] = v` over an element, fast path | 267 | 11 |
| the same, general path | 1,342 | 11 |
| `indexOf` in 8 elements | 5,886 | 146 |
| `slice` of 8 | 17,809 | 189 |
| `join` of 8 | 21,650 | 426 |

| One element of 100,000 | ns | instructions |
| --- | --- | --- |
| made with `push` | 2,640 | 13 |
| `forEach` | 4,232 | 35 |
| `map` | 4,922 | 36 |
| `reduce` | 3,877 | 38 |
| `filter` | 4,571 | 40 |
| `slice`, the array made with `push` first | 2,644 | 13 |
| `fill`, the same | 2,692 | 13 |
| `reverse`, the same | 3,520 | 34 |
| `join`, the same | 4,596 | 58 |
| `sort` with a comparator, the same | 22,094 | 334 |
| `sort` of Numbers with none, the same | 17,308 | 333 |
| `sort` of strings with none, the same | 21,822 | 375 |
| `sort` with a comparator of a list in order, the same | 5,683 | 67 |
| `shift` from a queue of 2,000 | 14,952 | 103 |

`slice` and `fill` move their elements in runs, so what the table shows for them is the array being made. A list in order costs one comparison an
element, and any other about log2 n.

**`join` is linear.** `--match 'string sweep: join'`: N strings of one unit, sizes that double, the same run:

| N | ns an element |
| --- | --- |
| 16,000 | 4,658 |
| 32,000 | 4,595 |
| 64,000 | 4,450 |
| 128,000 | 4,677 |
| 256,000 | 4,591 |
| 512,000 | 4,513 |
| 1,024,000 | 4,505 |

### Typed arrays and DataView

`bench/builtins.c`, `--match 'typed array'`, `DataView` and `'array: length'`, release build in the pinned build image, a shared host
(calibration 1.13 to 1.43 ns/step). Nanoseconds a call over the empty loop inside a function, which is 154 to 173.

| Case | read | write |
| --- | --- | --- |
| an element of a Number type other than Float16, `a[i & 63]` | 151 to 158 | 151 to 156 |
| of Float16 | 186 | 153 |
| of BigInt64 and BigUint64 | 265 and 248 | 299 and 310 |

| Case | ns |
| --- | --- |
| `a.length`, by the getter (before) | 1,322 and 2,053 |
| `a.length`, answered without it (after) | 193 to 206 |
| `length` of an Array, for comparison | 234 to 252 |
| `a.byteLength`, by its getter | 1,376 |
| `new Int32Array(8)` | 6,024 |
| `subarray` | 8,042 |
| `set` of 8 from a typed array | 4,473 |
| `fill` of 8 | 4,809 |
| `at(-1)` | 2,982 |

A loop over a typed array reads its length before each element, and by the getter that was most of its time; it is the one read here that got a
fast path (design.md, "Typed arrays in script").

| DataView | fast path | general path |
| --- | --- | --- |
| `getUint8` | 1,182 | 3,787 |
| `getFloat64`, little-endian | 1,209 | 3,887 |
| `getInt32`, big-endian | 1,158 | 3,765 |
| `setInt32`, little-endian | 1,246 | 3,962 |

The methods a kernel does, over 100,000 elements that a loop first makes and writes; the loop alone is 2,708 ns an element. What a method adds
is within a few nanoseconds of the loop's own spread for `fill`, `indexOf`, `set` from another type, `sort` with no comparator of Uint8 and
of Float64, `toHex` with `fromHex`, and `toBase64` with `fromBase64` (at most 50 ns). `set` from an Array adds 484 ns an element, `forEach` 1,335, and `sort`
with a comparator 21,962.

`bench/elements.c`, what masking the position costs a load of eight bytes, with the look at the view that every read by a script takes, at
random elements of 64, 65,536 and 4,194,304:

| Load | masking on | masking off |
| --- | --- | --- |
| an element of a Float64Array | 22.7 / 22.7 / 59.7 ns | 22.6 / 22.7 / 60.0 ns |
| a DataView at an odd offset | 31.7 / 31.9 / 104.7 ns | 31.7 / 31.7 / 99.6 ns |

As for the elements of an Array, the run resolves no cost: the largest difference is where the load waits for memory.

### Collections, weak references and JSON

`bench/builtins.c`, `--match 'collection: '` and `--match 'JSON: '`, and `bench/weak_table.c`, release build in the pinned build image, a shared host
(calibration 1.43 to 1.77 ns/step; the spread of a case was 3 to 95 percent, so these are magnitudes, and the best of the repeats). One call, over the empty loop
inside a function:

| Case | ns |
| --- | --- |
| `get` of a Map of 1,000 Numbers; of strings | 1,707; 1,517 |
| `set` of a key a Map has | 1,213 |
| `has` of a Set of 1,000 | 2,265 |
| `get` of a WeakMap | 1,299 |
| `set` of 100,000 new Numbers in a Map, each; `add` in a Set | 1,508; 1,331 |
| `add` and `delete` of the oldest, a queue | 2,710 |
| `set` of a new object in a WeakMap (the object alone is 114) | 1,921 |

For each entry of a Set of 100,000, less the making of it: a copy, 1,190; `for`-`of`, 3,925; `forEach`, 2,515; `union` with itself, 13,258, which makes a Set through
the interpreter's calls.

**A WeakMap is one table and not an object an entry.** Per entry, every key alive, for 10, 1,000 and 100,000 entries. The table's figures count both its cells, the pairs and the
index. A key's stable ID costs 64.0, 41.0 and 52.4 bytes besides, whichever way its entry is kept.

| | one table | one ephemeron object an entry |
| --- | --- | --- |
| bytes | 57.6 / 28.8 / 36.7 | 80.0 / 72.2 / 74.5 |
| ns to insert | 457 / 227 / 336 | 319 / 270 / 485 |
| ns to look up | 67 / 82 / 480 | 48 / 60 / 468 |
| ns of a collection | 115 / 76 / 107 | 135 / 137 / 249 |

The table takes half the bytes and half the time of a collection from 1,000 entries on; a look-up is no faster by it.

**A plain value is written at once.** `JSON.stringify` of 10,000 records of about 100 units each (seven properties, an array of two and an object of two inside), for each record, less the making
of it, before the kernel `json_plain` and with it:

| | before | with it |
| --- | --- | --- |
| `stringify`, ns | 142,900 | 19,700 |
| the same, instructions of the interpreter | 1,711 | 133 |
| with a gap of 2, ns | 271,400 | 16,800 |
| with a replacer function, ns | 294,400 | 169,400 (the walk is the same; the difference is the host) |

`JSON.parse` of the same text is 13,700 to 19,700 ns a record, and with a reviver that keeps every value 235,000 more, in the quieter of the two runs.

### `caller` and `arguments` of sloppy functions (before and after)

`bench/builtins.c` and `bench/interp.c`, release build in the pinned build image, before and after plain sloppy
functions gained their own `caller` and `arguments`, alternating runs on a shared host; nanoseconds an iteration.

| Case | before (two runs) | after (two runs) |
| --- | --- | --- |
| a call of a script function | 5,714 and 5,855 | 5,574 and 5,483 |
| a call with two arguments past the parameters | 5,783 and 5,849 | 5,565 and 5,601 |
| a function expression made | 5,664 and 5,698 | 5,983 and 6,051 |

A call pays nothing, extra arguments included. Making a plain sloppy function costs about 6 percent more an iteration
of the loop that makes one: two more properties are defined. The interpreter's cases (one run after, one loaded run
discarded) are as before.

A fifth property was also one more than an object's inline slots, so `prototype` went to a store of its own. A script
function now has a fifth inline slot, and the properties of a new function are added without the general define. Counted
by `callgrind` for 1,000 iterations of the same loop, empty loop included (76.8 million instructions of each figure):

| Build | instructions, millions |
| --- | --- |
| before the two properties | 153.2 |
| with them | 160.9 |
| and with the fifth inline slot | 160.0 |
| and with the direct add | 157.4 |

So a creation costs about 5.5 percent more instructions than before the two properties, where it was 10 percent; what
is left is the two adds and the interning of their two names. In time, the best of three runs each on a loaded host was
5,922 ns an iteration before, 6,688 with the properties, and 6,410 with both changes.

### The interpreter's handle, type and name paths (before and after)

Four changes: the unary operators over a Number answer from the frame's slots;
a handle write and a type read inside a run stop calling into the heap and the
context; a unit record keeps the atoms of its unit's names; and the poll reads
the frame's slots once. Instructions are the speed gate's figures for an
operation. Times are nanoseconds an iteration from `glecma-perf-run --time`
over 200,000 iterations, the best of five runs of each build taken alternately
on a host whose load stayed between 2.6 and 3.7; nothing gates them.

| Case | instructions before | after | ns before | ns after |
| --- | --- | --- | --- | --- |
| array-append | 24,364 | 17,142 | 1,436 | 915 |
| array-length | 15,927 | 9,173 | 958 | 464 |
| array-read | 15,925 | 9,655 | 984 | 509 |
| array-write | 16,656 | 9,951 | 1,042 | 536 |
| call | 21,616 | 14,127 | 1,430 | 839 |
| call-builtin | 26,996 | 16,234 | 1,729 | 927 |
| for-of | 103,030 | 75,993 | 6,921 | 5,305 |
| global-let-read | 8,162 | 4,751 | 479 | 242 |
| global-let-write | 8,090 | 4,632 | 482 | 232 |
| global-read | 11,846 | 6,864 | 730 | 372 |
| global-write | 12,324 | 7,110 | 762 | 376 |
| local-arithmetic | 9,109 | 4,126 | 485 | 195 |
| loop | 2,425 | 1,275 | 128 | 67 |
| property-read | 28,650 | 16,702 | 1,789 | 876 |
| property-write | 29,909 | 17,274 | 1,844 | 923 |
| string-method | 64,880 | 42,797 | 4,355 | 2,673 |

## RegExp (M4 story 10)

`bench/builtins.c --match regexp`, release build, GCC 14.2 on a shared x86-64 host (calibration 1.16 ns a step); medians in
nanoseconds. A figure of a pattern run at the top level holds the loop's 4,000 ns, so read the differences.

| `/(b)c/` on `'aaaabc'` | short cut | general path |
| --- | --- | --- |
| `exec` | 6,912 | 10,045 |
| `test` | 2,087 | 13,462 |

`test` builds no result and `exec` does, which is most of what is left of it. The same `test` on a literal made at every turn is 4,170 ns
and on `new RegExp('(b)c')` at every turn 13,039: a literal's program is compiled once, and about 9 µs is what compiling this pattern
each time costs.

| Over a long string, for each match or unit | ns |
| --- | --- |
| `replace` with a function, for each match | 23,525 |
| `replace` by a string, for each match | 14,381 |
| `match` with `g`, for each match | 1,336 |
| `split` by a RegExp, for each unit | 49 |
| `split` by a string, for each unit | 48 |

`match` and `split` find their matches in one kernel. `replace` builds a result object for each match, as its clauses read them.
