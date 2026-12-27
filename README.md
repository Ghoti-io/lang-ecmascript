# Ghoti.io Lang-ecmascript

A JavaScript engine for C programs, still being built. **You cannot run a script
with it yet.** What you can use today is the parser: give it JavaScript source
and it tells you exactly where a syntax error is, or gives you the program as a
tree you can walk.

It follows ECMAScript 2026, is written in C17, works from C++, and is part of
the [Ghoti.io suite](https://github.com/Ghoti-io/suite). If you need a scripting
language you can run now, use
[Lang-tang](https://github.com/Ghoti-io/lang-tang) or, for WebAssembly modules,
[Lang-wasm](https://github.com/Ghoti-io/lang-wasm).

## A first look

This program, `show.c`, checks a piece of JavaScript for syntax errors:

```c
#include <ghoti.io/lang-ecmascript/lang-ecmascript.h>
#include <stdio.h>
#include <string.h>

int main(void) {
  const char * text =
      "let total = 1;\n"
      "let total = 2;\n";

  GLECMA_Failure failure = GLECMA_FAILURE_INIT;
  GLECMA_Source * source = NULL;
  GLECMA_Tree * tree = NULL;

  GLECMA_Result result = glecma_source_create_utf8(
      text, strlen(text), NULL, NULL, &failure, &source);
  if (result == GLECMA_OK) {
    result = glecma_parse(source, NULL, NULL, &failure, &tree);
  }

  if (result == GLECMA_OK) {
    glecma_tree_dump(tree, stdout);
  }
  else {
    // Lines count from 1 and columns from 0.
    printf("line %zu, column %zu: %s\n", failure.location.line,
        failure.location.column,
        failure.message ? failure.message : glecma_result_string(result));
  }

  glecma_tree_destroy(tree);
  glecma_source_release(source);
  return result == GLECMA_OK ? 0 : 1;
}
```

It prints:

```
line 2, column 4: Identifier has already been declared in this script
```

Fix the second line and it prints the tree of the program instead.
[`examples/parse_tree.c`](examples/parse_tree.c) walks that tree and finds the
text of each function in it.

## Get it

Lang-ecmascript comes with the Ghoti.io suite. Follow the
[suite's instructions](https://github.com/Ghoti-io/suite) to build and install
the libraries, then compile your program with:

```bash
cc -o show show.c $(pkg-config --cflags --libs ghoti.io-lang-ecmascript-0)
```

The suite's "Use a library in your program" section covers the setup this
command needs.

## What's in the box

`<ghoti.io/lang-ecmascript/lang-ecmascript.h>` includes everything.

| I want to... | Header | Start with |
| --- | --- | --- |
| Load source text, and turn an offset into a line and column | [`source.h`](include/ghoti.io/lang-ecmascript/source.h) | `glecma_source_create_utf8()` |
| Load source from a file or in pieces | [`stream.h`](include/ghoti.io/lang-ecmascript/stream.h) | `glecma_source_create_stream()` |
| Parse a script or a module, and walk the tree | [`tree.h`](include/ghoti.io/lang-ecmascript/tree.h) | `glecma_parse()` |
| Say that the source is a module, or is inside a function | [`options.h`](include/ghoti.io/lang-ecmascript/options.h) | `glecma_parse_options_default()` |
| Parse one function, or the arguments of `new Function(...)` | [`goals.h`](include/ghoti.io/lang-ecmascript/goals.h) | `glecma_parse_function()` |
| Limit the size and depth of what is accepted | [`limits.h`](include/ghoti.io/lang-ecmascript/limits.h) | `GLECMA_LIMITS_INIT` |
| Find out which rule the source broke | [`core.h`](include/ghoti.io/lang-ecmascript/core.h) | `glecma_rule_name()` |

[`engine.h`](include/ghoti.io/lang-ecmascript/engine.h) registers the engine
with a [Runtime-core](https://github.com/Ghoti-io/runtime-core) context. That is
the first step toward running a script, and there is no public next step yet.

## Good to know

- **Source is read as a script by default.** `import` and `export` are errors
  until you set the `goal` in the parse options to `GLECMA_PARSE_MODULE`.
- **Columns count from 0 in UTF-16 units,** as JavaScript itself does. Lines
  count from 1.
- **A tree keeps its source alive.** You can release the source as soon as you
  have parsed it. Destroy the tree with `glecma_tree_destroy()`.
- **`NULL` means the defaults** for options, limits and the allocator. The
  default limits allow about 64 million units of source, nested 256 deep.
- **On a thread with a small stack, say so.** A parse may use up to 1 MiB of
  stack. Lower `native_stack_bytes` in the limits and deep input is refused
  with `GLECMA_ERR_LIMIT` instead of crashing.
- **Sources can be shared between threads.** They never change once created.

## Learn more

- [Design](documentation/design.md): how the parser and the engine work, and
  the choices the specification leaves open.
- [Built-in objects](documentation/builtins-catalog.tsv): which ones are done.
- [Examples](examples/), and [benchmarks](documentation/benchmarks.md).

For the full reference, run `make docs` and open `docs/html/index.html`.

## Platforms and status

Lang-ecmascript has not had its first release, so its API can still change.

| Part | State |
| --- | --- |
| Parsing scripts, modules and `eval` code | Works, and is public |
| Compiling and running the language | Works inside the library's own tests; no public way to use it |
| Built-in objects | The language's own are in, from `Array` to `WeakRef`, and run inside the library's tests. `import` and `import.meta` are not |
| Running scripts from C, debugging, compiling to machine code | Not started as a public interface |

A script never reaches the computer by itself. The time and the time zone a
`Date` reads, and when queued jobs such as a `Promise`'s callbacks run, are the
program's to supply. The calls for that are not public yet; the
[design](documentation/design.md) describes them.

A browser's or Node's own functions, such as `document`, `fetch` and `require`,
are not part of this library. Neither are `Intl` and `Temporal`.

Linux is the main platform. The Makefile has support for Windows, but it has not
been run on a Windows machine. There are no macOS test results.

## Working on Lang-ecmascript

Lang-ecmascript needs these libraries, which the suite installs for you:

- [CUtil](https://github.com/Ghoti-io/cutil) for the basics,
  [Unicode](https://github.com/Ghoti-io/unicode) for text and
  [Locale](https://github.com/Ghoti-io/locale) for language rules.
- [Regex](https://github.com/Ghoti-io/regex) for regular expressions,
  [Math](https://github.com/Ghoti-io/math) for numbers and
  [Security](https://github.com/Ghoti-io/security) for hashing.
- [Runtime-core](https://github.com/Ghoti-io/runtime-core) for running code
  within limits and [Runtime-heap](https://github.com/Ghoti-io/runtime-heap) for
  garbage collection.

The tests also need [GoogleTest](https://github.com/google/googletest) and some
downloaded data, and the fuzzers need Clang. From the directory that holds
`suite/` and `libs/`, after a local install:

```bash
export PKG_CONFIG_PATH="$PWD/.local/share/pkgconfig"
cd libs/lang-ecmascript
make fetch-test262 fetch-ecma262 fetch-corpus fetch-ucd   # once: downloads the test data
make test PREFIX="$PWD/../../.local"
```

| Command | What it does |
| --- | --- |
| `make test` | Runs the tests and every ordinary check |
| `make test-units` | Runs only the unit tests |
| `make examples` | Builds and runs the examples |
| `make test-asan` | Runs the tests with memory and undefined-behavior checks |
| `make fuzz` | Builds and runs every fuzzer briefly |
| `make help` | Lists everything else |

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
