#!/usr/bin/env python3
"""The test262 conformance gate: pin, classification and the parse score.

Subcommands:

  check      The gate. Fails when the fetched corpus is missing, altered or
             has extra files; when a file or a `features:` tag has no row in
             the committed tables; when a pair fails and is not in the pending
             ledger, or is in it and passes. Prints the score.
  integrity  Only the first of those (the fetch script calls it).
  execute    The M3 execution score: every in-scope pair of test/language/ and
             test/annexB/language/ run in the test host (tests/t262/t262_exec.c),
             in both compile modes, each pair PASS, PENDING <cause> or FAIL; a
             pair that is not a pass must be named by the execution ledger with
             its cause, and a listed pair that passes fails the gate. With
             --update-ledger the ledger is rewritten from what was observed.
  sums       Write the committed list of file checksums from a fetched tree.
             Used once, deliberately, when the pin moves.

What the gate asks, per (file, mode) pair, is the one question M1 can answer
before there is a host to run anything: does the parser accept exactly what
the edition accepts? A test that expects a parse-phase SyntaxError passes
only when the parse is refused with GLECMA_ERR_SYNTAX; one that does not
passes only when the parse succeeds. Every other result, GLECMA_ERR_UNSUPPORTED
for work not yet built included, fails the pair, and a pair that fails must be
in the pending ledger, so that unbuilt work can never score.

The driver is a separate program (tests/t262/t262_driver.c) fed one
"mode<TAB>path" line per pair on standard input; it answers one result name
per line. It is the only place the library is called.

See documentation/design.md ("test262") and tools/test262/fetch.sh.

Usage: check-test262.py check --root DIR --sums FILE --classification FILE
           --tags FILE --pending FILE --concordance FILE --driver PROGRAM
           [--features NAME,NAME] [--unicode-version V.V.V]
"""
import argparse
import itertools
import fnmatch
import hashlib
import importlib.util
import os
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from collections import Counter, defaultdict

MODES = ("sloppy", "strict", "module", "raw")
DECISIONS = ("in", "include", "fixture", "fixture-refuse", "out")
STATES = ("in", "out", "in-when-on")


def fail(message):
    print("check-test262: %s" % message, file=sys.stderr)
    raise SystemExit(1)


def read_table(path, columns, what):
    """Rows of a TSV table: '#' lines and blank lines are comments."""
    try:
        text = open(path, encoding="utf-8").read()
    except OSError as error:
        fail("cannot read %s: %s" % (path, error))
    rows = []
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        cells = line.split("\t")
        if len(cells) != columns:
            fail("%s:%d: %s rows have %d tab-separated columns, this has %d"
                 % (path, number, what, columns, len(cells)))
        if not all(c.strip() for c in cells):
            fail("%s:%d: an empty column in a %s row" % (path, number, what))
        rows.append((number, cells))
    return rows


# ---------------------------------------------------------------- integrity

def walk(root):
    """Every file under root, as a sorted list of '/'-separated paths."""
    found = []
    for directory, subdirs, files in os.walk(root):
        subdirs.sort()
        for name in files:
            full = os.path.join(directory, name)
            found.append(os.path.relpath(full, root).replace(os.sep, "/"))
    return sorted(found)


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def read_sums(path):
    sums = {}
    try:
        text = open(path, encoding="utf-8").read()
    except OSError as error:
        fail("cannot read %s: %s" % (path, error))
    for number, line in enumerate(text.splitlines(), 1):
        if not line or line.startswith("#"):
            continue
        digest, _, name = line.partition("  ")
        if len(digest) != 64 or not name:
            fail("%s:%d: not '<sha256>  <path>'" % (path, number))
        if name in sums:
            fail("%s:%d: %s is listed twice" % (path, number, name))
        sums[name] = digest
    if not sums:
        fail("%s lists no files, so the integrity check would see nothing" % path)
    return sums


def integrity(root, sums_path):
    if not os.path.isdir(root):
        fail("the test262 corpus is not at %s; run tools/test262/fetch.sh "
             "(it needs the network; `make test` never fetches)" % root)
    sums = read_sums(sums_path)
    files = walk(root)
    present = set(files)
    missing = sorted(set(sums) - present)
    extra = sorted(present - set(sums))
    altered = [name for name in files
               if name in sums and sha256_file(os.path.join(root, name)) != sums[name]]
    problems = []
    for label, names in (("missing", missing), ("altered", altered), ("extra", extra)):
        if names:
            problems.append("%d %s file(s), for example %s"
                            % (len(names), label, ", ".join(names[:3])))
    if problems:
        fail("the corpus at %s differs from tools/test262/SHA256SUMS: %s"
             % (root, "; ".join(problems)))
    return files


def write_sums(root, sums_path):
    files = walk(root)
    with open(sums_path, "w", encoding="utf-8", newline="\n") as out:
        for name in files:
            out.write("%s  %s\n" % (sha256_file(os.path.join(root, name)), name))
    print("check-test262: wrote %d checksums to %s" % (len(files), sums_path))


# ---------------------------------------------------------------- metadata

HEADER = re.compile(r"/\*---(.*?)---\*/", re.S)
FIXTURE_REF = re.compile(r"[A-Za-z0-9_./-]*_FIXTURE\.js")


def unquote(item):
    item = item.strip()
    if len(item) >= 2 and item[0] == item[-1] and item[0] in "\"'":
        item = item[1:-1]
    return item


def parse_list(value, lines, index):
    """A flow list `[a, b]`, or a block list on the following lines."""
    value = value.strip()
    if value.startswith("["):
        if not value.endswith("]"):
            raise ValueError("an unterminated flow list")
        inner = value[1:-1]
        return [unquote(i) for i in inner.split(",") if i.strip()], index
    if value:
        raise ValueError("a list that is neither flow nor block: %r" % value)
    items = []
    while index < len(lines):
        match = re.match(r"^\s*-\s+(.*)$", lines[index])
        if not match:
            break
        items.append(unquote(match.group(1)))
        index += 1
    return items, index


def parse_metadata(text):
    """The keys the gate uses from a test's YAML header, or None for no header.

    Only `features`, `flags`, `includes` and `negative` matter here. A
    description or an `info` block scalar is skipped by indentation. A header
    that this cannot read is an error, never a default: a silent default is a
    test scored in the wrong mode.
    """
    match = HEADER.search(text)
    if not match:
        return None
    lines = re.split(r"\r\n|\r|\n", match.group(1))
    meta = {"features": [], "flags": [], "includes": [], "negative": None}
    index = 0
    while index < len(lines):
        line = lines[index]
        top = re.match(r"^([A-Za-z0-9_]+):\s*(.*)$", line)
        index += 1
        if not top:
            continue
        key, value = top.group(1), top.group(2)
        if key in ("features", "flags", "includes"):
            meta[key], index = parse_list(value, lines, index)
        elif key == "negative":
            fields = {}
            if value.startswith("{"):
                for part in value.strip("{} ").split(","):
                    name, _, v = part.partition(":")
                    fields[name.strip()] = unquote(v)
            elif value == "":
                while index < len(lines):
                    sub = re.match(r"^\s+([A-Za-z]+):\s*(.*)$", lines[index])
                    if not sub:
                        break
                    fields[sub.group(1)] = unquote(sub.group(2))
                    index += 1
            else:
                raise ValueError("a negative that is neither a mapping nor flow")
            if set(fields) != {"phase", "type"}:
                raise ValueError("negative needs exactly phase and type: %r" % fields)
            meta["negative"] = fields
    return meta


def modes_for(flags):
    for flag in flags:
        if flag not in KNOWN_FLAGS:
            raise ValueError("unknown flag %r" % flag)
    chosen = [f for f in flags if f in ("onlyStrict", "noStrict", "raw", "module")]
    # `raw` says only that the harness and the strict directive are not
    # added, which a module never gets; it does not choose a second mode.
    if "module" in chosen and set(chosen) <= {"module", "raw"}:
        return ["module"]
    if len(chosen) > 1:
        raise ValueError("flags that exclude each other: %r" % chosen)
    if not chosen:
        return ["sloppy", "strict"]
    return {"onlyStrict": ["strict"], "noStrict": ["sloppy"],
            "raw": ["raw"], "module": ["module"]}[chosen[0]]


# test262's INTERPRETING.md: the flags a test may carry. A flag the gate does
# not know changes how a test runs and is refused, not ignored.
KNOWN_FLAGS = {"onlyStrict", "noStrict", "raw", "module", "async", "generated",
               "CanBlockIsFalse", "CanBlockIsTrue", "non-deterministic"}


# ---------------------------------------------------------------- tables

class Classifier:
    def __init__(self, path, unicode_version):
        self.rows = []
        self.unicode_version = tuple(int(p) for p in unicode_version.split("."))
        self.used = Counter()
        for number, (selector, decision, reason, where) in read_table(
                path, 4, "classification"):
            if decision not in DECISIONS:
                fail("%s:%d: decision %r is not one of %s"
                     % (path, number, decision, ", ".join(DECISIONS)))
            self.rows.append((number, selector, decision, reason, where))
        if not self.rows:
            fail("%s holds no rows" % path)

    def newer_unicode(self, name, root):
        """Whether a file was generated for a Unicode version above the pin.

        Two families: `test/language/identifiers/*-unicode-X.Y.Z*.js` (the
        version is in the name) and the generated property escapes, whose
        header names `Unicode vX.Y.Z`. Only a version above the pinned one is
        out; an older one is the same assertion the pinned data still makes.
        """
        m = re.search(r"-unicode-(\d+)\.(\d+)\.(\d+)", name)
        if name.startswith("test/language/identifiers/") and m:
            return tuple(int(g) for g in m.groups()) > self.unicode_version
        if "/property-escapes/generated/" in name and name.endswith(".js"):
            with open(os.path.join(root, name), "rb") as handle:
                head = handle.read(4096).decode("utf-8", "replace")
            v = re.search(r"Unicode v(\d+)\.(\d+)\.(\d+)", head)
            if v:
                return tuple(int(g) for g in v.groups()) > self.unicode_version
        return False

    def classify(self, name, root):
        for number, selector, decision, reason, where in self.rows:
            if selector == "toplevel:":
                hit = "/" not in name
            elif selector.startswith("suffix:"):
                hit = name.endswith(selector[7:])
            elif selector == "nonjs:":
                hit = not name.endswith(".js")
            elif selector == "unicode-newer:":
                hit = self.newer_unicode(name, root)
            elif selector.endswith("/"):
                hit = name.startswith(selector)
            else:
                hit = name == selector
            if hit:
                self.used[number] += 1
                return decision, reason, where
        return None


def load_tags(path):
    tags = {}
    for number, (tag, state, cite, note) in read_table(path, 4, "tag"):
        if state not in STATES:
            fail("%s:%d: state %r is not one of %s"
                 % (path, number, state, ", ".join(STATES)))
        if tag in tags:
            fail("%s:%d: tag %s has two rows" % (path, number, tag))
        tags[tag] = (state, cite, note)
    return tags


class Ledger(list):
    """The pending ledger's rows, with an index so that a lookup does not read
    every row: the ledger names thousands of files, and a pair is looked up
    for each of tens of thousands of pairs."""

    def __init__(self):
        super().__init__()
        self._exact = None
        self._prefixes = None

    def build(self):
        self._exact = {}
        self._prefixes = []
        for row in self:
            number, selector, mode, _reason, _cleared = row
            if selector.endswith("/"):
                self._prefixes.append(row)
            else:
                self._exact.setdefault(selector, []).append(row)


def load_pending(path):
    rows = Ledger()
    for number, (selector, mode, reason, cleared) in read_table(path, 4, "pending ledger"):
        if mode != "*" and mode not in MODES:
            fail("%s:%d: mode %r is not * or one of %s" % (path, number, mode, ", ".join(MODES)))
        rows.append((number, selector, mode, reason, cleared))
    return rows


def pending_match(rows, name, mode, used):
    if isinstance(rows, Ledger):
        # The first row, in table order, that names the pair.
        if rows._exact is None:
            rows.build()
        best = None
        candidates = rows._exact.get(name, ())
        for row in itertools.chain(candidates, rows._prefixes):
            number, selector, row_mode = row[0], row[1], row[2]
            if row_mode not in ("*", mode):
                continue
            if selector.endswith("/") and not name.startswith(selector):
                continue
            if best is None or number < best:
                best = number
        if best is not None:
            used[best] += 1
        return best
    for number, selector, row_mode, _reason, _cleared in rows:
        if row_mode not in ("*", mode):
            continue
        if selector.endswith("/"):
            hit = name.startswith(selector)
        else:
            hit = name == selector
        if hit:
            used[number] += 1
            return number
    return None


# ---------------------------------------------------------------- the gate

def survey(root, files, classifier, tags, features_on):
    """Classify every file; read metadata; resolve fixtures; build pairs.

    Returns (counts, pairs, problems) where a pair is (name, mode, expect).
    """
    problems = []
    skips = Counter()          # reason -> files
    pairs = []
    skipped = {}               # name -> the reason a file is out of scope (kept for the per-directory score)
    meta_of = {}
    tag_seen = set()
    fixtures = {}              # name -> (decision, importers)
    importers = defaultdict(set)
    kind = {}                  # name -> decision for in-scope-by-directory files
    in_files = 0

    for name in files:
        verdict = classifier.classify(name, root)
        if verdict is None:
            problems.append("%s is named by no row of the classification table" % name)
            continue
        decision, reason, where = verdict
        if decision == "out":
            skips["out: " + reason] += 1
            skipped[name] = reason
            # A tag is "present" wherever a file carries it, in scope or not.
            if name.endswith(".js") and name.startswith("test/"):
                try:
                    with open(os.path.join(root, name), "rb") as handle:
                        meta = parse_metadata(handle.read().decode("utf-8", "replace"))
                except ValueError as error:
                    problems.append("%s: %s" % (name, error))
                    continue
                if meta:
                    tag_seen.update(meta["features"])
            continue
        kind[name] = decision
        if decision == "include":
            continue
        with open(os.path.join(root, name), "rb") as handle:
            text = handle.read().decode("utf-8", "replace")
        if decision in ("fixture", "fixture-refuse"):
            fixtures[name] = decision
            for ref in set(FIXTURE_REF.findall(text)):
                target = os.path.normpath(os.path.join(os.path.dirname(name), ref)).replace(os.sep, "/")
                importers[target].add(name)
            continue
        try:
            meta = parse_metadata(text)
        except ValueError as error:
            problems.append("%s: %s" % (name, error))
            continue
        if meta is None:
            problems.append("%s has no test262 metadata header and is not a fixture" % name)
            continue
        meta_of[name] = meta
        tag_seen.update(meta["features"])
        for ref in set(FIXTURE_REF.findall(text)):
            target = os.path.normpath(os.path.join(os.path.dirname(name), ref)).replace(os.sep, "/")
            importers[target].add(name)

    # Tags: each present tag needs a row; its state decides the file.
    for tag in sorted(tag_seen):
        if tag not in tags:
            problems.append("the tag %r has no row in the tag table" % tag)

    def file_state(name):
        """None when in scope, else the skip reason."""
        for tag in meta_of[name]["features"]:
            if tag not in tags:
                return "tag %s has no row" % tag
            state, cite, _ = tags[tag]
            if state == "out":
                return "tag: " + tag
            if state == "in-when-on" and cite not in features_on:
                return "tag: %s (feature %s off)" % (tag, cite)
        return None

    in_scope = {}
    for name in meta_of:
        in_scope[name] = file_state(name) is None
        if not in_scope[name]:
            skips["out: " + file_state(name)] += 1
            skipped[name] = file_state(name)

    # A fixture is in scope when some importer is: a test in scope, or a
    # fixture in scope. Iterate to a fixed point so chains and cycles settle.
    fixture_in = {f: False for f in fixtures}
    changed = True
    while changed:
        changed = False
        for f in fixtures:
            if not fixture_in[f] and any(
                    in_scope.get(i) or fixture_in.get(i) for i in importers.get(f, ())):
                fixture_in[f] = True
                changed = True
    for f in sorted(fixtures):
        if not importers.get(f):
            problems.append("%s is imported by no file, so no tag or scope reaches it" % f)

    for name in sorted(kind):
        decision = kind[name]
        if decision == "include":
            in_files += 1
            for mode in ("sloppy", "strict"):
                pairs.append((name, mode, "accept"))
        elif decision in ("fixture", "fixture-refuse"):
            if not fixture_in.get(name):
                skips["out: fixture imported only by out-of-scope tests"] += 1
                skipped[name] = "fixture imported only by out-of-scope tests"
                continue
            in_files += 1
            pairs.append((name, "module", "refuse" if decision == "fixture-refuse" else "accept"))
        elif in_scope.get(name):
            meta = meta_of[name]
            try:
                modes = modes_for(meta["flags"])
            except ValueError as error:
                problems.append("%s: %s" % (name, error))
                continue
            expect = "accept"
            neg = meta["negative"]
            if neg:
                if neg["phase"] == "parse":
                    if neg["type"] != "SyntaxError":
                        problems.append("%s: a parse-phase negative of type %s" % (name, neg["type"]))
                    expect = "refuse"
                elif neg["phase"] not in ("resolution", "runtime"):
                    problems.append("%s: negative phase %r" % (name, neg["phase"]))
            in_files += 1
            for mode in modes:
                pairs.append((name, mode, expect))
    survey.meta = meta_of
    survey.skipped = skipped
    return in_files, skips, pairs, problems, tag_seen


def run_driver(driver, root, pairs):
    with tempfile.NamedTemporaryFile("w", suffix=".pairs", delete=False,
                                     encoding="utf-8") as handle:
        for name, mode, _expect in pairs:
            handle.write("%s\t%s\n" % (mode, os.path.join(root, name)))
        list_path = handle.name
    try:
        with open(list_path, "rb") as stdin:
            done = subprocess.run([driver], stdin=stdin, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, check=False)
    finally:
        os.unlink(list_path)
    if done.returncode != 0:
        fail("the driver %s exited %d: %s" % (driver, done.returncode,
                                              done.stderr.decode("utf-8", "replace")[:400]))
    answers = done.stdout.decode("utf-8").splitlines()
    if len(answers) != len(pairs):
        fail("the driver answered %d lines for %d pairs" % (len(answers), len(pairs)))
    return answers


def check(args):
    files = integrity(args.root, args.sums)
    classifier = Classifier(args.classification, args.unicode_version)
    tags = load_tags(args.tags)
    ledger = load_pending(args.pending)
    features_on = set(f for f in args.features.split(",") if f)

    in_files, skips, pairs, problems, tag_seen = survey(
        args.root, files, classifier, tags, features_on)
    # test262's own registry of tags (features.txt) and the tags the tests
    # carry are the two populations a tag row can come from; the table must
    # name all of the first and all of the second, and nothing else.
    registry = set()
    registry_path = os.path.join(args.root, "features.txt")
    if os.path.exists(registry_path):
        for line in open(registry_path, encoding="utf-8"):
            word = line.split("#")[0].strip()
            if word:
                registry.add(word)
    for tag in sorted(registry - set(tags)):
        problems.append("the tag %r is in features.txt and has no row in the tag table" % tag)
    for tag in sorted(set(tags) - registry - tag_seen):
        problems.append("tag table row %r names a tag no test carries and features.txt does not list" % tag)
    # A table that names nothing is stale: rows are exact.
    for number, selector, decision, reason, where in classifier.rows:
        if classifier.used[number] == 0 and selector != "unicode-newer:":
            problems.append("classification row %d (%s) matches no file at this pin" % (number, selector))
    if problems:
        for p in problems[:30]:
            print("check-test262: %s" % p, file=sys.stderr)
        fail("%d problem(s) in the classification or the tag table" % len(problems))
    if not pairs:
        fail("no (file, mode) pair is in scope, so this gate measures nothing")

    answers = run_driver(args.driver, args.root, pairs)
    used = Counter()
    passed = pending = 0
    unledgered = []
    now_passing = []
    refused_other = Counter()
    by_result = Counter()
    for (name, mode, expect), answer in zip(pairs, answers):
        by_result[answer] += 1
        ok = (answer == "OK") if expect == "accept" else (answer == "ERR_SYNTAX")
        row = pending_match(ledger, name, mode, used)
        if ok:
            passed += 1
            if row is not None:
                now_passing.append((name, mode, row))
        else:
            if expect == "refuse" and answer != "OK":
                refused_other[answer] += 1
            if row is None:
                unledgered.append((name, mode, expect, answer))
            else:
                pending += 1
    stale = [(n, s, m) for n, s, m, _r, _c in ledger if used[n] == 0]

    total = len(pairs)
    print("test262 pin %s" % os.path.basename(args.root.rstrip("/")))
    print("  files in the corpus: %d; in scope: %d; pairs (file, mode): %d" % (len(files), in_files, total))
    for reason, count in sorted(skips.items(), key=lambda kv: (-kv[1], kv[0])):
        print("  skipped %7d  %s" % (count, reason))
    print("  driver results: %s" % ", ".join("%s %d" % kv for kv in sorted(by_result.items())))
    print("  score: %d passed of %d pairs (%.2f%%); pending %d; failing outside the ledger %d"
          % (passed, total, 100.0 * passed / total, pending, len(unledgered)))
    print("  features on: %s" % (", ".join(sorted(features_on)) or "none"))

    shown = None if args.show_all else 8
    bad = False
    if unledgered:
        bad = True
        print("check-test262: %d failing pair(s) are not in the pending ledger, for example:" % len(unledgered), file=sys.stderr)
        for name, mode, expect, answer in unledgered[:shown]:
            print("  %s [%s] expected %s, got %s" % (name, mode, expect, answer), file=sys.stderr)
    if now_passing:
        bad = True
        print("check-test262: %d pair(s) in the pending ledger now pass; remove them from it, for example:" % len(now_passing), file=sys.stderr)
        for name, mode, row in now_passing[:shown]:
            print("  %s [%s] (ledger row %d)" % (name, mode, row), file=sys.stderr)
    if stale:
        bad = True
        print("check-test262: %d ledger row(s) match no pair:" % len(stale), file=sys.stderr)
        for n, s, m in stale[:shown]:
            print("  row %d: %s [%s]" % (n, s, m), file=sys.stderr)
    if bad:
        raise SystemExit(1)
    print("check-test262: ok")


# ---------------------------------------------------------------- the execution score (M3)

EXEC_DIRS = ("test/language/", "test/annexB/language/")

# The built-ins the execution score takes as in scope are the ones the property tables list (src/builtins/builtins.def,
# read by tools/builtins_tables.py): a missing name whose root is a global property of the tables is a defect; any other
# missing name is a built-in outside the tables, pending for the story that builds it. The harness's own globals are
# in scope too.
def _derive_table():
    import builtins_tables as bt
    rows = bt.parse()
    members = bt.table_members(rows)
    prototypes = {}
    for r in rows:
        if r.kind == "VALUE" and bt.unquote(r.f["key"]) == "prototype" and r.f["value"].startswith("INTRINSIC("):
            prototypes[r.f["owner"]] = r.f["value"][len("INTRINSIC("):-1]
    roots = {"$262", "print", "$DONE"}
    table_members = {}
    prototype_members = {}
    for r in rows:
        if r.f.get("owner") != "GLOBAL" or r.kind == "OBJECT":
            continue
        root = bt.unquote(r.f["key"])
        roots.add(root)
        slot = r.f.get("slot", "NONE")
        if r.kind == "FUNCTION" and slot != "NONE":
            table_members[root] = {k for k in members.get(slot, []) if not k.startswith("@@")}
            if slot in prototypes:
                prototype_members[root] = {k for k in members.get(prototypes[slot], []) if not k.startswith("@@")}
        elif r.kind == "VALUE" and r.f["value"].startswith("INTRINSIC("):
            # An object that is no function (Reflect) is a value of the global object, and has members of its own.
            table_members[root] = {k for k in members.get(r.f["value"][len("INTRINSIC("):-1], []) if not k.startswith("@@")}
    # String.prototype is a String object and Array.prototype an array: the "length" of each is the object's own and no row
    # of the table.
    prototype_members["String"].add("length")
    prototype_members["Array"].add("length")
    # Function.prototype is a function, and every function has these two of its own.
    prototype_members["Function"] |= {"length", "name"}
    return roots, table_members, prototype_members


TABLE_ROOTS, TABLE_MEMBERS, PROTOTYPE_MEMBERS = _derive_table()
NAME_PATTERN = re.compile(r"^(?:threw \w+: )?([A-Za-z_$][\w$]*(?:\.[A-Za-z_$][\w$]*|\[[^\]]*\])*) is not (?:a function|defined|a constructor)")


def classify_answer(answer):
    """(state, cause) of a driver answer: state is 'pass', 'pending' or 'fail'; cause names why for the last two."""
    if answer == "PASS":
        return "pass", ""
    if answer.startswith("PENDING "):
        return "pending", answer[8:]
    detail = answer[5:] if answer.startswith("FAIL ") else answer
    m = NAME_PATTERN.search(detail)
    if m:
        parts = re.split(r"\.|\[", m.group(1))
        root = parts[0]
        if root in TABLE_ROOTS:
            member = parts[1] if len(parts) > 1 else None
            in_prototype = member == "prototype" and len(parts) > 2
            if in_prototype and parts[2] not in PROTOTYPE_MEMBERS.get(root, ("constructor",)) and \
                    not root.endswith("Error"):
                return "pending", "outside the table: %s" % m.group(1)
            if member is None or member in TABLE_MEMBERS.get(root, ()) or root in ("$262",):
                return "fail", "M3 defect: %s not built yet" % m.group(1)
        # A name the table does not list: the test needs a built-in that is M4's, so the pair is pending for it and the
        # table is not widened to make it pass.
        return "pending", "outside the table: %s" % m.group(1)
    return "fail", "M3 defect: " + detail[:100]


def test_text(root, name):
    try:
        return open(os.path.join(root, name), encoding="utf-8", errors="replace").read()
    except OSError:
        return ""


# A failing pair that names a built-in the table does not list yet is pending for it. The rule reads the failing pair only (a
# passing pair needs none), so it cannot hide a pass. It reads the test's code, not its comments: the edition's text quoted
# there is full of words that are also names of built-ins.
BARE_NAMES = ("Date", "JSON", "RegExp", "Map", "Set", "WeakMap", "WeakSet")


# No function has an own caller, so a read of it throws (clause 10.2.4). A test that expects undefined instead relies
# on an extension the edition permits and this engine does not have: the pair stays pending for good.
IMPLEMENTATION_DEFINED_CALLER = "implementation-defined: reads a sloppy function's caller, which throws here"


def failure_cause(root, name, detail):
    """The pending cause of a failing pair that a later story or milestone clears, or None when it is a defect."""
    text = test_text(root, name)
    if "/arguments-object/" in name and re.search(r"\bcallee\.caller\b", text):
        return IMPLEMENTATION_DEFINED_CALLER
    bare = BARE_OUTSIDE.search(without_comments(text))
    return "outside the table: %s" % bare.group("name") if bare else None


OUTSIDE_ROOTS = ("Object", "Function", "Array", "String", "Number", "Boolean", "Symbol", "BigInt", "Promise", "Math", "JSON",
                 "Reflect", "Date", "RegExp", "Map", "Set", "WeakMap", "WeakSet", "WeakRef", "Proxy", "Atomics",
                 "ArrayBuffer", "DataView", "Intl", "Iterator")
OUTSIDE_PATTERN = re.compile(r"\b(" + "|".join(OUTSIDE_ROOTS) + r")\.(prototype\.)?([A-Za-z_$][\w$]*)")


# A comment, or a string that could hold what looks like one. Strings are matched so that they are kept whole.
COMMENT_OR_STRING = re.compile(r"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'""", re.S)


def without_comments(text):
    return COMMENT_OR_STRING.sub(lambda m: " " if m.group(0)[0] == "/" else m.group(0), text)


def _edition_members():
    """(owner -> the property names the edition gives it), from the inventory check-edition-properties keeps. A name
    that the edition gives no object is no built-in, so a test that expects it to be absent relies on nothing."""
    members = {}
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tests", "data-edition-properties.tsv")
    with open(path, encoding="utf-8") as handle:
        next(handle)
        for line in handle:
            fields = line.split("\t")
            members.setdefault(fields[1], set()).add(fields[2])
    return members


EDITION_MEMBERS = _edition_members()


def _bare_outside():
    """The pattern of a bare global name that the table lacks. Read from the table, so that a built-in leaves the pattern when
    it is built: a failing pair is then a defect and is not excused."""
    names = [n for n in BARE_NAMES if n not in TABLE_ROOTS]
    return re.compile(r"(?:(?<![\w$.])|\b(?:this|global|globalThis)\.)(?P<name>%s)\b" % "|".join(names)) if names else re.compile("(?!)")


BARE_OUTSIDE = _bare_outside()


def outside_reference(root, name):
    """The first `Root.member` the test names that the minimal intrinsics do not have, or None. A pair that fails
    without a thrown name (an absent property reads undefined) fails because of it, and is pending for it: the table
    is not widened to make the pair pass or to explain it."""
    try:
        text = open(os.path.join(root, name), encoding="utf-8", errors="replace").read()
    except OSError:
        return None
    text = without_comments(text)
    # Every object inherits Object.prototype's members, and a constructor Function.prototype's too.
    inherited = tuple(PROTOTYPE_MEMBERS.get("Object", ()))
    for m in OUTSIDE_PATTERN.finditer(text):
        base, in_proto, member = m.group(1), m.group(2), m.group(3)
        if in_proto:
            listed = tuple(PROTOTYPE_MEMBERS.get(base, ("constructor",))) + inherited
        else:
            listed = tuple(TABLE_MEMBERS.get(base, ()))
            if base in TABLE_ROOTS:
                # A constructor is a function: it inherits from Function.prototype and has its own "length" and "name".
                listed += tuple(PROTOTYPE_MEMBERS.get("Function", ())) + inherited + ("length", "name")
            if member == "prototype":
                continue
        # A property the test makes itself is no built-in it relies on.
        owner = base + (".prototype" if in_proto else "")
        # A member the edition gives no object is the test's own. One it does give stays a built-in the test relies on,
        # even where the test assigns it: it then reads or expects the built-in's attributes.
        edition = EDITION_MEMBERS.get(owner)
        if edition is not None and member not in edition:
            if re.search(r"\." + re.escape(member) + r"\s*=(?!=)", text) or \
                    (base in TABLE_ROOTS and member not in ("length", "name")):
                continue
        if edition is None and (re.search(r"\." + re.escape(member) + r"\s*=(?!=)", text) or
                re.search(r"defineProperty\([^,()]*,\s*[\"']" + re.escape(member) + r"[\"']", text)):
            continue
        if base not in TABLE_ROOTS or member not in listed:
            return "%s.%s%s" % (base, "prototype." if in_proto else "", member)
    return None


def selftest_outside():
    """The classification of a pair that names a built-in outside the table, on made-up tests: a name outside is found,
    names inside are not, and a pair that passes while naming one is reclassified, so that a test cannot pass through
    a built-in the table lacks. The names the cases take to be outside are withdrawn from a copy of the table first, so
    that the cases do not depend on what is built."""
    global TABLE_ROOTS, TABLE_MEMBERS, PROTOTYPE_MEMBERS
    saved = TABLE_ROOTS, TABLE_MEMBERS, PROTOTYPE_MEMBERS
    TABLE_ROOTS = TABLE_ROOTS - {"JSON", "Math"}
    TABLE_MEMBERS = {**TABLE_MEMBERS, "Number": set(TABLE_MEMBERS.get("Number", ())) - {"NaN", "MAX_VALUE"}}
    PROTOTYPE_MEMBERS = {**PROTOTYPE_MEMBERS, "Array": set(PROTOTYPE_MEMBERS.get("Array", ())) - {"map", "reduce"}}
    try:
        _selftest_outside_cases()
    finally:
        TABLE_ROOTS, TABLE_MEMBERS, PROTOTYPE_MEMBERS = saved
    # With the table as it is: what it has is inside, and no name of the bare pattern is one it has.
    for name in BARE_NAMES:
        if (name in TABLE_ROOTS) == bool(BARE_OUTSIDE.search("var x = %s;" % name)):
            fail("the bare-name pattern and the table disagree about %s" % name)


def _selftest_outside_cases():
    import tempfile
    cases = [("var x = JSON.parse(t);", "JSON.parse"), ("Reflect.ownKeys({}); Proxy.revocable;", None), ("Array.prototype.map.call(a, f);", "Array.prototype.map"),
             ("Number.NaN !== Number.NaN;", "Number.NaN"), ("Math.pow(2, 3);", "Math.pow"),
             ("Object.defineProperty(o, 'a', {}); Array.isArray(a); Function.prototype.call;", None),
             ("Symbol.iterator; String.prototype.valueOf; String.prototype.length; Array.prototype.length;", None),
             ("Object.call; Function.prototype.isPrototypeOf(Boolean);", None),
             ("// Object.Assign\n/* Math.pow */ var s = '//'; JSON.parse(t);", "JSON.parse"),
             ("Object.prototype.value = 1; Object.prototype.value;", None),
             ("Object.prototype.prototype === undefined; Symbol.xyz;", None),
             ("Function.indicator = 1; Function.indicator;", None),
             ("Boolean.prototype.length = 2;", None),
             ("Function.prototype.length; Function.prototype.name;", None),
             ("Number.MAX_VALUE = 42;", "Number.MAX_VALUE"),
             ("Array.prototype.reduce = f;", "Array.prototype.reduce")]
    with tempfile.TemporaryDirectory() as d:
        for i, (text, want) in enumerate(cases):
            with open(os.path.join(d, "t%d.js" % i), "w") as f:
                f.write(text)
            got = outside_reference(d, "t%d.js" % i)
            if got != want:
                fail("the outside-the-table detection answered %r for %r, which should be %r" % (got, text, want))
        # A pass through a built-in the table lacks does not count: case 0 names one, case 1 none.
        for name, want in (("t0.js", ("pending", "outside the table: JSON.parse")), ("t1.js", classify_answer("PASS"))):
            got = classify_observed(d, name, "PASS")
            if got != want:
                fail("a passing pair %s was classified %r, which should be %r" % (name, got, want))


def classify_observed(root, name, answer):
    """(state, cause) of one pair's answer, as the execution score takes it: 'pass', 'pending' or 'fail', with the cause
    of the last two. The table is the contract: a pair that names a built-in outside it does not count as passing,
    because it may pass only because that property reads undefined; and one that fails is pending for it."""
    state = classify_answer(answer)
    if state[0] in ("fail", "pass"):
        outside = outside_reference(root, name)
        if outside is not None:
            return "pending", "outside the table: %s" % outside
    if state[0] == "fail":
        cause = failure_cause(root, name, answer)
        if cause is not None:
            return "pending", cause
    return state


def exec_requests(root, pairs, meta_of, dirs=EXEC_DIRS):
    """The driver's request lines and the (name, mode) each is for, for the pairs the score of `dirs` takes."""
    harness = os.path.join(root, "harness")
    lines, keys = [], []
    for name, mode, expect in pairs:
        if not name.startswith(dirs):
            continue
        meta = meta_of.get(name)
        if meta is None:
            continue  # a module fixture: parsed by M1's score, not a test
        flags = meta["flags"]
        incs = []
        if "raw" not in flags:
            incs = ["assert.js", "sta.js"]
            if "async" in flags:
                incs.append("doneprintHandle.js")
        incs += [i for i in meta["includes"] if i not in incs]
        neg = meta["negative"]
        negative = "none" if not neg else "%s:%s" % (neg["phase"], neg["type"])
        lines.append("%s\t%s\t%s\t%s\t%s" % (mode, os.path.join(root, name),
                                            ",".join(os.path.join(harness, i) for i in incs) or "-",
                                            ",".join(flags) or "-", negative))
        keys.append((name, mode))
    return lines, keys


def run_exec_driver(driver, lines, env_extra=None, extra_args=()):
    """Answers for every line. A driver that dies on a pair is restarted after it, and that pair answers FAIL."""
    env = dict(os.environ)
    env.update(env_extra or {})
    answers = []
    index = 0
    while index < len(lines):
        with tempfile.NamedTemporaryFile("w", suffix=".pairs", delete=False, encoding="utf-8") as handle:
            for line in lines[index:]:
                handle.write(line + "\n")
            list_path = handle.name
        try:
            with open(list_path, "rb") as stdin:
                done = subprocess.run([driver, *extra_args], stdin=stdin, stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE, check=False, env=env)
        finally:
            os.unlink(list_path)
        got = done.stdout.decode("utf-8", "replace").splitlines()
        answers.extend(got)
        index += len(got)
        if index < len(lines):
            # The driver stopped before the end: the next pair is the one it died on.
            how = "exit %d" % done.returncode if done.returncode >= 0 else "signal %d" % -done.returncode
            answers.append("FAIL the test host died (%s)" % how)
            index += 1
    return answers


def selftest_host(driver):
    """The test host reads a text to its end and no further. Its --leftover fills the memory a file is read into before the
    read, so what a search past the end would find is there each time and not by the chance of what was freed."""
    import_cause = "PENDING import() and import.meta (M5)"
    full = b"//" + b"x" * ((1 << 16) - 3) + b"\n"
    cases = [("import( ", b"1 == 1;\n", "PASS"), ("import.meta ", b"1 == 1;\n", "PASS"),
             ("(", b"1 == 1; // import", "PASS"), ("import( ", b"", "PASS"),
             # as long as the memory first asked for, one byte less, and past it
             ("import( ", full, "PASS"), ("import( ", full[:2] + full[3:], "PASS"), ("import( ", full + b"1 == 1;\n", "PASS"),
             # and a text that has the word is found to have it: at its very end, after a NUL, past the first memory
             ("x", b"1 == 1; // import(", import_cause), ("x", b"/*\0*/ import('x');\n", import_cause),
             ("x", full + b"import.meta", import_cause)]
    with tempfile.TemporaryDirectory() as d:
        for i, (left, text, want) in enumerate(cases):
            path = os.path.join(d, "t%d.js" % i)
            with open(path, "wb") as f:
                f.write(text)
            got = run_exec_driver(driver, ["\t".join(("sloppy", path, "-", "-", "-"))], None, ("--leftover", left))
            if got != [want]:
                fail("the test host answered %r for %r%s with %r left in its memory, which should be %r" % (
                    got, text[:24], "..." if len(text) > 24 else "", left, want))
        # With a second for a pair: work is not cut short, and a wait for what will not come is, asleep or in a loop.
        late = "FAIL the pair and its agents were not over in time"
        agents = [("var t = $262.agent.monotonicNow(); while ($262.agent.monotonicNow() - t < 2500);", "PASS"),
                  ("Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0);", late),
                  ("$262.agent.start('1;'); while ($262.agent.getReport() === null);", late),
                  ("$262.agent.start('throw 1;'); while ($262.agent.getReport() === null);", "FAIL an agent's script threw")]
        for text, want in agents:
            path = os.path.join(d, "agents.js")
            with open(path, "w") as f:
                f.write(text)
            got = run_exec_driver(driver, ["\t".join(("sloppy", path, "-", "-", "-"))], {"GLECMA_TEST_PAIR_SECONDS": "1"})
            if got != [want]:
                fail("the test host answered %r for %r with a second for the pair, which should be %r" % (got, text, want))
    return len(cases) + len(agents)


# The causes that say what a test's own text names: a row with one is false for a file that does not have the text.
TEXT_CAUSES = (("import() and import.meta", ("import(", "import.meta"), False), ("M5 s3 (module loading", ("import(", "import.meta"), True),
               ("needs module loading or import()", ("import(", "import.meta"), True))
MODULE_FLAG = re.compile(r"^\s*flags:.*\bmodule\b", re.M)


def unfounded_rows(root, rows, scored):
    """The (row number, file) of every ledger row whose cause names a text that a file it covers does not have. `rows` are
    (number, selector, cause); a directory covers the files of it that are in `scored`, the ones the scores run."""
    out = []
    for number, selector, cause in rows:
        for prefix, words, or_module in TEXT_CAUSES:
            if not cause.startswith(prefix):
                continue
            names = [selector]
            if selector.endswith("/"):
                names = sorted(n for n in scored if n.startswith(selector))
            for name in names:
                text = test_text(root, name)
                if not any(w in text for w in words) and not (or_module and MODULE_FLAG.search(text)):
                    out.append((number, name))
    return out


def selftest_unfounded():
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(os.path.join(d, "t"))
        for name, text in (("a.js", "import('x');"), ("b.js", "import.meta;"), ("c.js", "1 == 1;"), ("m.js", "/*---\nflags: [module]\n---*/"),
                           ("g.js", "gc();"), ("unscored.js", "")):
            with open(os.path.join(d, "t", name), "w") as f:
                f.write(text)
        late, module = "import() and import.meta (M5)", "M5 s3 (module loading and import())"
        rows = [(1, "t/a.js", late), (2, "t/b.js", late), (3, "t/c.js", late), (4, "t/", late),
                (7, "t/m.js", module), (8, "t/c.js", module), (9, "t/c.js", "not built: RegExpLiteral"), (10, "t/gone.js", late)]
        want = [(3, "t/c.js"), (4, "t/c.js"), (4, "t/g.js"), (4, "t/m.js"), (8, "t/c.js"), (10, "t/gone.js")]
        got = unfounded_rows(d, rows, {"t/%s.js" % n for n in "abcmg"})
        if got != want:
            fail("the check of the causes a text shows answered %r, which should be %r" % (got, want))


def host(args):
    """What the scores rest on: the host reads a test and no more, and no ledger blames a text its file does not have."""
    selftest_unfounded()
    cases = selftest_host(args.exec_driver)
    _in, _skips, pairs, problems, _tags = survey(args.root, integrity(args.root, args.sums),
                                                 Classifier(args.classification, args.unicode_version), load_tags(args.tags), set())
    if problems:
        fail("%d problem(s) in the classification or the tag table" % len(problems))
    # A fixture has no metadata: it is parsed, and no score runs it.
    scored = {pair[0] for pair in pairs if survey.meta.get(pair[0]) is not None}
    rows = 0
    bad = []
    for path in args.ledgers.split(","):
        # An exclusion gives its reason before its cause.
        table = [(number, selector, fields[1] if fields[0] == "facility" else fields[0])
                 for number, (selector, _mode, *fields) in read_ledger_rows(path)]
        rows += len(table)
        bad.extend((path, number, name) for number, name in unfounded_rows(args.root, table, scored))
    if bad:
        print("check-test262: %d file(s) are in a ledger for a text they do not have, for example:" % len(bad), file=sys.stderr)
        for path, number, name in bad[:None if args.show_all else 8]:
            print("  %s row %d: %s" % (path, number, name), file=sys.stderr)
        raise SystemExit(1)
    print("check-test262: host ok (%d texts, %d ledger rows)" % (cases, rows))


def read_ledger_rows(path):
    """(number, fields) of each row of a ledger or of the exclusions."""
    with open(path, encoding="utf-8") as handle:
        for number, line in enumerate(handle, 1):
            fields = line.rstrip("\n").split("\t")
            if line.strip() and not line.startswith("#"):
                yield number, fields


def read_exec_ledger(path):
    rows = []
    if not os.path.exists(path):
        return rows
    for number, (selector, mode, cause, cleared) in read_table(path, 4, "execution ledger"):
        if mode != "*" and mode not in MODES:
            fail("%s:%d: mode %r is not * or one of %s" % (path, number, mode, ", ".join(MODES)))
        rows.append((number, selector, mode, cause, cleared))
    return rows


def compress_ledger(observed):
    """Rows for the observed non-passing pairs: one row for a directory every pair under which is not passing for one
    cause, else one row for a file (mode * when its modes share the cause, else one row per mode)."""
    by_file = defaultdict(dict)
    for (name, mode), (state, cause) in observed.items():
        by_file[name][mode] = (state, cause)
    # Per directory: the set of causes of every pair under it, and whether any pair passes.
    tree = {}
    for name, modes in by_file.items():
        parts = name.split("/")
        for depth in range(1, len(parts)):
            prefix = "/".join(parts[:depth]) + "/"
            info = tree.setdefault(prefix, [set(), False])
            for state, cause in modes.values():
                if state == "pass":
                    info[1] = True
                else:
                    info[0].add(cause)
    rows = []
    covered = []
    for prefix in sorted(tree, key=lambda p: (p.count("/"), p)):
        causes, passes = tree[prefix]
        if passes or len(causes) != 1 or any(prefix.startswith(c) for c in covered):
            continue
        if prefix in EXEC_DIRS or prefix.count("/") <= 2:
            continue  # never a whole top-level directory: a row that wide hides a regression
        covered.append(prefix)
        rows.append((prefix, "*", next(iter(causes))))
    for name in sorted(by_file):
        if any(name.startswith(c) for c in covered):
            continue
        modes = by_file[name]
        fails = {m: v[1] for m, v in modes.items() if v[0] != "pass"}
        if not fails:
            continue
        if len(fails) == len(modes) and len(set(fails.values())) == 1:
            rows.append((name, "*", next(iter(fails.values()))))
        else:
            for m, cause in sorted(fails.items()):
                rows.append((name, m, cause))
    return rows


def execute(args):
    files = integrity(args.root, args.sums)
    classifier = Classifier(args.classification, args.unicode_version)
    tags = load_tags(args.tags)
    in_files, skips, pairs, problems, tag_seen = survey(args.root, files, classifier, tags, set())
    if problems:
        for p in problems[:30]:
            print("check-test262: %s" % p, file=sys.stderr)
        fail("%d problem(s) in the classification or the tag table" % len(problems))
    lines, keys = exec_requests(args.root, pairs, survey.meta)
    if not lines:
        fail("no test of language/ is in scope")
    lazy = run_exec_driver(args.exec_driver, lines, {"GLECMA_TEST_COMPILE_MODE": "lazy"})
    eager = run_exec_driver(args.exec_driver, lines, {"GLECMA_TEST_COMPILE_MODE": "eager"})
    selftest_outside()
    selftest_stories()
    catalog = load_catalog(args.catalog, args.stories)

    def classify_pair(key, answer):
        return classify_observed(args.root, key[0], answer)

    observed = {key: classify_pair(key, a) for key, a in zip(keys, lazy)}
    eager_state = {key: classify_pair(key, a) for key, a in zip(keys, eager)}

    # The two compile modes must agree pair for pair. The one difference allowed is a pair the eager mode finds
    # pending on a construct not built because it compiles functions the lazy mode never calls.
    disagree, eager_only = [], 0
    for key in keys:
        l, e = observed[key], eager_state[key]
        if l[0] == e[0] and (l[0] == "pass" or l[1] == e[1]):
            continue
        if e[0] == "pending" and e[1].startswith("not built") and l[0] != "pending":
            eager_only += 1
            continue
        if l[0] == "pending" and e[0] == "pending":
            continue  # two unbuilt constructs: the first one reached differs by mode
        disagree.append((key, l, e))

    # The collector at every allocation, on a deterministic sample of the passing pairs (every Nth): the answer must
    # be the same as the normal run's.
    stride = args.torture_stride
    sample = [i for i in range(len(keys)) if i % stride == 0 and observed[keys[i]][0] == "pass"] if stride else []
    torture_bad = []
    if sample:
        got = run_exec_driver(args.exec_driver, [lines[i] for i in sample],
                              {"GLECMA_TEST_COMPILE_MODE": "lazy"}, ("--torture",))
        for i, a in zip(sample, got):
            if classify_answer(a)[0] != "pass":
                torture_bad.append((keys[i], a))

    if args.update_ledger:
        rows = compress_ledger(observed)
        with open(args.exec_pending, "w", encoding="utf-8", newline="\n") as out:
            out.write("# The execution ledger: (file, mode) pairs of test/language/ and test/annexB/language/ that do not pass yet,\n"
                      "# each with its cause. Written by `tools/check-test262.py execute --update-ledger` from what the test host\n"
                      "# observed; reviewed as any change is.\n"
                      "#\n"
                      "# - a pair that does not pass and no row names fails the gate;\n"
                      "# - a row that names a pair that now passes fails the gate (the ledger only shrinks);\n"
                      "# - a row whose cause is not the one observed fails the gate (a change of cause is seen, then recorded);\n"
                      "# - a row that names no pair fails the gate;\n"
                      "# - a row whose cause no story is known to clear, or whose story the catalog marks done, fails the gate.\n"
                      "# Causes: `not built: <construct>` (the run ended with the unsupported reason: pending, never a pass),\n"
                      "# `outside the table: <built-in>` (needs a built-in that no story has built yet), `host: <member>` ($262),\n"
                      "# `module resolution` and `import() and import.meta` (module loading).\n"
                      "# A selector ending in / names every file under that directory; the mode is * or one mode.\n"
                      "# selector\tmode\tcause\tcleared by\n")
            for selector, mode, cause in rows:
                story = clearing_story(catalog, cause)
                out.write("%s\t%s\t%s\t%s\n" % (selector, mode, cause, story[0] if story else "no story"))
        print("check-test262: wrote %d ledger rows to %s" % (len(rows), args.exec_pending))

    if args.dump:
        with open(args.dump, "w", encoding="utf-8") as dump:
            for key in keys:
                dump.write("%s\t%s\t%s\t%s\n" % (key[0], key[1], observed[key][0], observed[key][1]))

    ledger = read_exec_ledger(args.exec_pending)
    storyless = ledger_story_problems(catalog, ledger)
    exact, prefixes = {}, []
    for number, selector, mode, cause, cleared in ledger:
        (prefixes if selector.endswith("/") else None)
        if selector.endswith("/"):
            prefixes.append((number, selector, mode, cause))
        else:
            exact.setdefault(selector, []).append((number, mode, cause))
    used = Counter()

    def ledger_row(name, mode):
        best = None
        for number, row_mode, cause in exact.get(name, ()):
            if row_mode in ("*", mode) and (best is None or number < best[0]):
                best = (number, cause)
        for number, selector, row_mode, cause in prefixes:
            if name.startswith(selector) and row_mode in ("*", mode) and (best is None or number < best[0]):
                best = (number, cause)
        return best

    passed = 0
    pending_by = Counter()
    failing_by = Counter()
    unledgered, now_passing, wrong_cause = [], [], []
    per_dir = defaultdict(lambda: Counter())
    for key in keys:
        state, cause = observed[key]
        directory = "/".join(key[0].split("/")[:3 if key[0].startswith("test/language/") else 4])
        per_dir[directory][state] += 1
        row = ledger_row(*key)
        if row is not None:
            used[row[0]] += 1
        if state == "pass":
            passed += 1
            if row is not None:
                now_passing.append((key, row[0]))
            continue
        (pending_by if state == "pending" else failing_by)[cause] += 1
        if row is None:
            unledgered.append((key, state, cause))
        elif row[1] != cause:
            wrong_cause.append((key, row[1], cause))
    stale = [(n, s, m) for n, s, m, _c, _k in ledger if used[n] == 0]

    total = len(keys)
    print("test262 pin %s, execution of language/" % os.path.basename(args.root.rstrip("/")))
    print("  pairs (file, mode) in scope: %d" % total)
    print("  score: %d passed of %d (%.2f%%); pending %d; failing %d" % (
        passed, total, 100.0 * passed / total, sum(pending_by.values()), sum(failing_by.values())))
    print("  compile modes: %d pairs differ; %d pairs are pending in the eager mode only (it compiles functions the "
          "lazy mode never calls)" % (len(disagree), eager_only))
    print("  collector torture: %d sampled passing pairs, %d differ" % (len(sample), len(torture_bad)))
    print("  per directory (passed / pending / failing of pairs):")
    for directory in sorted(per_dir):
        c = per_dir[directory]
        print("    %-52s %6d / %6d / %6d  of %d" % (directory, c["pass"], c["pending"], c["fail"], sum(c.values())))
    print("  pending by cause (top 25):")
    for cause, count in pending_by.most_common(25):
        print("    %7d  %s" % (count, cause))
    print("  failing by cause (top 25):")
    for cause, count in failing_by.most_common(25):
        print("    %7d  %s" % (count, cause))
    if args.measure:
        for name in args.measure.split(","):
            count = sum(c for cause, c in itertools.chain(pending_by.items(), failing_by.items()) if name in cause)
            print("  pairs that name %r in their cause: %d" % (name, count))

    shown = None if args.show_all else 8
    bad = False
    if disagree:
        bad = True
        print("check-test262: %d pair(s) differ between the lazy and the eager compile, for example:" % len(disagree), file=sys.stderr)
        for key, l, e in disagree[:shown]:
            print("  %s [%s] lazy %s, eager %s" % (key[0], key[1], l, e), file=sys.stderr)
    if torture_bad:
        bad = True
        print("check-test262: %d pair(s) answer differently under collector torture, for example:" % len(torture_bad), file=sys.stderr)
        for key, a in torture_bad[:shown]:
            print("  %s [%s] %s" % (key[0], key[1], a), file=sys.stderr)
    if unledgered:
        bad = True
        print("check-test262: %d pair(s) do not pass and no ledger row names them, for example:" % len(unledgered), file=sys.stderr)
        for key, state, cause in unledgered[:shown]:
            print("  %s [%s] %s: %s" % (key[0], key[1], state, cause), file=sys.stderr)
    if now_passing:
        bad = True
        print("check-test262: %d pair(s) in the ledger now pass; remove them from it, for example:" % len(now_passing), file=sys.stderr)
        for key, row in now_passing[:shown]:
            print("  %s [%s] (ledger row %d)" % (key[0], key[1], row), file=sys.stderr)
    if wrong_cause:
        bad = True
        print("check-test262: %d pair(s) end for another cause than the ledger records, for example:" % len(wrong_cause), file=sys.stderr)
        for key, listed, seen in wrong_cause[:shown]:
            print("  %s [%s] ledger: %s; observed: %s" % (key[0], key[1], listed, seen), file=sys.stderr)
    if stale:
        bad = True
        print("check-test262: %d ledger row(s) match no pair:" % len(stale), file=sys.stderr)
        for n, s, m in stale[:shown]:
            print("  row %d: %s [%s]" % (n, s, m), file=sys.stderr)
    if storyless:
        bad = True
        print("check-test262: %d ledger row(s) name no story that is still to come:" % len(storyless), file=sys.stderr)
        for line in storyless[:shown]:
            print("  %s" % line, file=sys.stderr)
    if bad:
        raise SystemExit(1)
    print("check-test262: execution ok")


def load_catalog(path, stories):
    """The catalog of the built-ins (documentation/builtins-catalog.tsv) as the built-ins score reads it."""
    spec = importlib.util.spec_from_file_location(
        "check_test262_builtins", os.path.join(os.path.dirname(os.path.abspath(__file__)), "check-test262-builtins.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.Catalog(path, stories, argparse.Namespace(read_table=read_table))


def clearing_story(catalog, cause):
    """(text, done) of the story that makes the pairs with this cause pass, and whether that story is done; None for a cause no
    story is known for. A built-in's story and its state are the catalog's."""
    if cause.startswith("implementation-defined"):
        return "never: documentation/design.md records the choice", False
    if cause.startswith(("module resolution", "import() and import.meta")):
        return "M5 s3 (module loading and import())", False
    number = text = None
    if cause.startswith("host: $262.agent"):
        number, text = 13, "M4 s13 ($262.agent)"
    elif cause == "not built: RegExpLiteral":
        number, text = 10, "M4 s10 (RegExp: a literal creates a RegExp object)"
    else:
        m = re.match(r"outside the table: ([A-Za-z_$][\w$]*)", cause)
        owner = catalog.story_of_root(m.group(1)) if m else None
        if owner is not None:
            number, text = owner[0], "M4 s%d (%s)" % owner
    return None if number is None else (text, number in catalog.closed_stories())


def ledger_story_problems(catalog, rows):
    """What is wrong with the last column of the ledger's rows, a line each. `rows` are read_exec_ledger's."""
    out = []
    for number, selector, _mode, cause, cleared in rows:
        story = clearing_story(catalog, cause)
        if story is None:
            out.append("row %d: %s: no story is known to clear the cause %r" % (number, selector, cause))
        elif story[1]:
            out.append("row %d: %s: waits for %s, which is done" % (number, selector, story[0]))
        elif cleared != story[0]:
            out.append("row %d: %s: says %r clears it, and it is %r" % (number, selector, cleared, story[0]))
    return out


def selftest_stories():
    """The story of a cause, on a made-up catalog in which story 9 is done, story 10 has one group left and story 13 none begun."""
    with tempfile.TemporaryDirectory() as d:
        catalog, stories = os.path.join(d, "catalog.tsv"), os.path.join(d, "stories.tsv")
        with open(catalog, "w", encoding="utf-8") as f:
            f.write("id\tgroup\tclause\ttest262\tstatus\tkernels\tstory\n"
                    "MP\tMap\t24.1\tMap\tdone\t\t9\nRX\tRegExp, its iterator\t22.2\tRegExp\tpending\t\t10\n"
                    "XX\tother\t1\tOther\tdone\t\t10\nSB\tSharedArrayBuffer\t25.2\tSharedArrayBuffer\tpending\t\t13\n")
        open(stories, "w").close()
        c = load_catalog(catalog, stories)
        cases = [("outside the table: RegExp.prototype.exec", "M4 s10 (RegExp)", None),
                 ("not built: RegExpLiteral", "M4 s10 (RegExp: a literal creates a RegExp object)", None),
                 ("module resolution (M5)", "M5 s3 (module loading and import())", None),
                 ("host: $262.agent", "M4 s13 ($262.agent)", None),
                 ("outside the table: RegExp", "M4 s11 (RegExp)", "and it is"),
                 ("outside the table: Map", "M4 s9 (Map)", "which is done"),
                 ("outside the table: arr.reduce", "M4 s10 (RegExp)", "no story"),
                 ("not built: DefineMethod", "M4 s4 (BigInt)", "no story"), ("M3 defect: x", "M3", "no story")]
        for cause, cleared, want in cases:
            got = ledger_story_problems(c, [(1, "t.js", "*", cause, cleared)])
            if (len(got) != 0) != (want is not None) or (want is not None and want not in got[0]):
                fail("the check of a row's story answered %r for %r [%s]" % (got, cause, cleared))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("command", choices=("check", "integrity", "sums", "execute", "host"))
    parser.add_argument("--exec-driver", help="the execution host (execute)")
    parser.add_argument("--exec-pending", help="the execution ledger (execute)")
    parser.add_argument("--catalog", help="the built-ins catalog: the story of a built-in and whether it is done (execute)")
    parser.add_argument("--stories", help="the exceptions to the catalog's stories (execute)")
    parser.add_argument("--ledgers", help="the execution ledgers, comma separated (host)")
    parser.add_argument("--update-ledger", action="store_true", help="rewrite the execution ledger from what was observed")
    parser.add_argument("--torture-stride", type=int, default=0,
                        help="run every Nth passing pair again with the collector at every allocation (execute)")
    parser.add_argument("--dump", help="write every pair's state and cause, tab separated, to this file (execute)")
    parser.add_argument("--measure", default="", help="comma separated names whose pairs are counted (execute)")
    parser.add_argument("--root", required=True)
    parser.add_argument("--sums", required=True)
    parser.add_argument("--classification")
    parser.add_argument("--tags")
    parser.add_argument("--pending")
    parser.add_argument("--concordance")
    parser.add_argument("--driver")
    parser.add_argument("--features", default="")
    parser.add_argument("--show-all", action="store_true",
                        help="list every failing pair, not the first eight")
    parser.add_argument("--unicode-version", default="17.0.0")
    args = parser.parse_args()
    if args.command == "sums":
        write_sums(args.root, args.sums)
    elif args.command == "integrity":
        integrity(args.root, args.sums)
    elif args.command == "host":
        for needed in ("classification", "tags", "exec_driver", "ledgers"):
            if getattr(args, needed) is None:
                fail("host needs --%s" % needed.replace("_", "-"))
        host(args)
    elif args.command == "execute":
        for needed in ("classification", "tags", "exec_driver", "exec_pending", "catalog", "stories"):
            if getattr(args, needed) is None:
                fail("execute needs --%s" % needed.replace("_", "-"))
        execute(args)
    else:
        for needed in ("classification", "tags", "pending", "driver"):
            if getattr(args, needed) is None:
                fail("check needs --%s" % needed)
        check(args)


if __name__ == "__main__":
    main()
