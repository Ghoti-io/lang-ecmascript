#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Lang-ecmascript.
#
# Ghoti.io Lang-ecmascript is free software: you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public License version 3
# as published by the Free Software Foundation.
#
# Ghoti.io Lang-ecmascript is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
# General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
"""The test262 execution score of the built-ins, per directory.

Every pair (file, mode) of test/built-ins/, test/annexB/built-ins/ and test/harness/ that the classification and the tag
table put in scope runs in the test host (tests/t262/t262_exec.c), in a realm with every extension off and the feature
set empty: that is the edition score. A pair either passes or is pending; a pair that ends any other way is pending for
the story whose built-in it lacks, because the built-ins arrive story by story and a failure before the story is
delivered is the story's work. Unbuilt work never passes: a pair whose run ends with the unsupported reason, or that
names a built-in outside the property tables, is pending.

The gate fails when

  * a pair does not pass and neither the pending ledger (tests/data-test262-builtins-pending.tsv) nor the exclusions
    table (tests/data-test262-builtins-exclusions.tsv) names it with the cause observed: a pair that passed and no
    longer does is caught here, and so is a pair whose cause moved to another story (seen, then recorded);
  * a pair a ledger or exclusions row names passes (the ledger only shrinks);
  * a ledger or exclusions row names no pair (an exclusion cannot outlive its cause);
  * a pair is pending for a story the catalog marks done and is not excluded (a story is not done while a pair it
    owns is pending without a written exclusion);
  * an exclusion row has no reason of the four the scope document allows, or none of "who has to act";
  * a directory of test/built-ins/ or test/annexB/built-ins/ is in no row of the catalog;
  * with --default-run, a pair answers differently with the extensions on than with them off and the table
    tests/data-test262-builtins-extension-differences.tsv does not list it with its reason, or lists one that does not
    differ.

Scopes: `commit` is the directories of the groups the catalog marks started or done (the part that runs in every
`make test`), `whole` every directory (the part that runs at each story's close, in both compile modes, with the
default-on run and the collector-torture sample). documentation/design.md states the rule and the measured wall time.

Usage: check-test262-builtins.py run --root DIR --sums FILE --classification FILE --tags FILE --catalog FILE
           --pending FILE --exclusions FILE --differences FILE --stories FILE --driver PROGRAM
           [--scope commit|whole] [--default-run] [--update-ledger (with --scope whole)] [--seed-exclusions]
           [--torture-stride N]
           [--language-ledger FILE]
       check-test262-builtins.py --selftest
"""
import argparse
import importlib.util
import os
import re
import sys
import time
from collections import Counter, defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

DIRS = ("test/built-ins/", "test/annexB/built-ins/", "test/harness/")
REASONS = ("edition", "facility", "test262-defect", "implementation-defined")

# What the scope document lets an exclusion cite, in one word each (test262-scope.md, "The ledger and the exclusions"):
#   edition                 the test asserts behavior the 17th edition does not have (cite the clause)
#   facility                the test depends on a facility another milestone owns (name the milestone and story)
#   test262-defect          a test262 defect (the upstream issue, or the contradiction with the clause)
#   implementation-defined  the test assumes one of the choices an implementation may make (name ours and the decision)

# Globals of a group that a later story than the group's builds.
LATER_GLOBALS = {"parseFloat": (4, "Number, BigInt and Math"), "parseInt": (4, "Number, BigInt and Math")}

# A global a test names, and the catalog directory whose group builds it.
ROOT_ALIASES = {
    "Int8Array": "TypedArrayConstructors", "Uint8ClampedArray": "TypedArrayConstructors",
    "Int16Array": "TypedArrayConstructors", "Uint16Array": "TypedArrayConstructors",
    "Int32Array": "TypedArrayConstructors", "Uint32Array": "TypedArrayConstructors",
    "Float16Array": "TypedArrayConstructors", "Float32Array": "TypedArrayConstructors",
    "Float64Array": "TypedArrayConstructors", "BigInt64Array": "TypedArrayConstructors",
    "BigUint64Array": "TypedArrayConstructors", "TypeError": "NativeErrors", "RangeError": "NativeErrors",
    "ReferenceError": "NativeErrors", "SyntaxError": "NativeErrors", "EvalError": "NativeErrors",
    "URIError": "NativeErrors", "Intl": None,
}


def fail(message):
    print("check-test262-builtins: %s" % message, file=sys.stderr)
    raise SystemExit(1)


def load_gate():
    spec = importlib.util.spec_from_file_location("check_test262", os.path.join(HERE, "check-test262.py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# ---------------------------------------------------------------- the catalog

class Catalog:
    """documentation/builtins-catalog.tsv: for each test262 directory, the group that builds it, the story, and whether
    the group has been started."""

    def __init__(self, path, overrides_path, gate):
        self.groups = {}
        self.dirs = {}          # "test/built-ins/Array/" -> group id
        self.story_of_dir = {}  # selector (a directory or a deeper prefix) -> (story, why)
        with open(path, encoding="utf-8") as handle:
            header = handle.readline().rstrip("\n").split("\t")
            for line in handle:
                if not line.strip():
                    continue
                row = dict(zip(header, line.rstrip("\n").split("\t")))
                self.groups[row["id"]] = row
                row["label"] = re.split(r" \(|,|:", row["group"])[0].strip()
                m = re.match(r"(\d+)", row["story"])
                if not m:
                    fail("%s: group %s has no story" % (path, row["id"]))
                row["story_number"] = int(m.group(1))
                parts = row["test262"].split(";")
                for part in parts:
                    part = part.strip()
                    prefix = "test/built-ins/"
                    if part.startswith("annexB:"):
                        part, prefix = part[len("annexB:"):], "test/annexB/built-ins/"
                    for entry in part.split(","):
                        entry = entry.strip()
                        if not entry or " " in entry:
                            continue  # prose: a group with no directory in M4
                        self.dirs[prefix + entry + "/"] = row["id"]
        for number, (selector, story, why) in gate.read_table(overrides_path, 3, "story override"):
            if not re.fullmatch(r"\d+", story):
                fail("%s:%d: the story %r is not a number" % (overrides_path, number, story))
            self.story_of_dir[selector] = (int(story), why)

    def directory_of(self, name):
        parts = name.split("/")
        if name.startswith("test/built-ins/"):
            return "/".join(parts[:3]) + "/"
        if name.startswith("test/annexB/built-ins/"):
            return "/".join(parts[:4]) + "/"
        return None

    def group_of(self, name):
        d = self.directory_of(name)
        return self.groups.get(self.dirs.get(d)) if d else None

    def story_of(self, name):
        """(story number, label) of the group that must make a pair of this file pass."""
        best = None
        for selector, (story, why) in self.story_of_dir.items():
            if name.startswith(selector) and (best is None or len(selector) > len(best[0])):
                best = (selector, story)
        group = self.group_of(name)
        if best is not None:
            return best[1], group["label"] if group else "harness"
        if group is not None:
            return group["story_number"], group["label"]
        return 14, "harness"

    def story_of_root(self, root):
        """(story, label) of the group that builds the global `root`, or None."""
        alias = ROOT_ALIASES.get(root, root)
        if alias is None:
            return None
        for prefix in ("test/built-ins/", "test/annexB/built-ins/"):
            group = self.groups.get(self.dirs.get(prefix + alias + "/"))
            if group is not None:
                return group["story_number"], group["label"]
        return None

    def check_directories(self, files):
        missing = sorted({self.directory_of(n) for n in files
                          if self.directory_of(n) is not None and self.directory_of(n) not in self.dirs})
        return missing

    def closed_stories(self):
        by_story = defaultdict(list)
        for g in self.groups.values():
            by_story[g["story_number"]].append(g["status"])
        return {s for s, statuses in by_story.items() if all(x == "done" for x in statuses)}

    def in_commit_scope(self, name):
        group = self.group_of(name)
        if group is None:
            return name.startswith("test/harness/")
        return group["status"] != "pending"


# ---------------------------------------------------------------- the cause of a pending pair

def pending_cause(catalog, name, observed_cause):
    """(owner, cause) of a pair that does not pass. `owner` is 'M4 s<n>' or 'M5 s3'; `cause` is the ledger text, which
    names the milestone and the story that supplies what the pair lacks."""
    if observed_cause.startswith("host: $262.agent"):
        return "M4 s13", "M4 s13 ($262.agent)"
    if observed_cause.startswith(("module resolution", "import() and import.meta")):
        return "M5 s3", "M5 s3 (module loading and import())"
    m = re.match(r"outside the table: ([A-Za-z_$][\w$]*)", observed_cause)
    if m:
        # A value of the global object is no built-in: what is missing is a member it inherits, which its directory says.
        root = None if m.group(1) in ("Infinity", "NaN", "undefined") else m.group(1)
        owner = None if root is None else LATER_GLOBALS.get(root) or catalog.story_of_root(root)
        if owner is not None:
            return "M4 s%d" % owner[0], "M4 s%d (%s)" % owner
        if m.group(1) == "Intl":
            return "M9 s2", "M9 s2 (Intl)"
    story, label = catalog.story_of(name)
    return "M4 s%d" % story, "M4 s%d (%s)" % (story, label)


# ---------------------------------------------------------------- tables

def read_ledger(gate, path):
    rows = []
    if not os.path.exists(path):
        return rows
    for number, (selector, mode, cause, cleared) in gate.read_table(path, 4, "pending ledger"):
        if mode != "*" and mode not in gate.MODES:
            fail("%s:%d: mode %r is not * or one of %s" % (path, number, mode, ", ".join(gate.MODES)))
        rows.append((number, selector, mode, cause, cleared))
    return rows


def read_exclusions(gate, path):
    rows = []
    if not os.path.exists(path):
        return rows
    for number, (selector, mode, reason, detail, actor) in gate.read_table(path, 5, "exclusions"):
        if mode != "*" and mode not in gate.MODES:
            fail("%s:%d: mode %r is not * or one of %s" % (path, number, mode, ", ".join(gate.MODES)))
        if reason not in REASONS:
            fail("%s:%d: the reason %r is not one of %s (\"not implemented\", \"slow\", \"flaky\", \"unknown\" and "
                 "\"a sibling library lacks it\" are not reasons)" % (path, number, reason, ", ".join(REASONS)))
        rows.append((number, selector, mode, reason, detail, actor))
    return rows


def read_differences(gate, path):
    rows = []
    if not os.path.exists(path):
        return rows
    for number, (selector, mode, reason) in gate.read_table(path, 3, "extension difference"):
        rows.append((number, selector, mode, reason))
    return rows


class Matcher:
    """Rows keyed by selector: an exact file or a directory prefix, with a mode or *."""

    def __init__(self, rows, selector_index=1, mode_index=2):
        self.exact = defaultdict(list)
        self.prefixes = []
        for row in rows:
            selector, mode = row[selector_index], row[mode_index]
            if selector.endswith("/"):
                self.prefixes.append(row)
            else:
                self.exact[selector].append(row)
        self.selector_index, self.mode_index = selector_index, mode_index

    def find(self, name, mode):
        best = None
        for row in self.exact.get(name, ()):
            if row[self.mode_index] in ("*", mode) and (best is None or row[0] < best[0]):
                best = row
        for row in self.prefixes:
            if name.startswith(row[self.selector_index]) and row[self.mode_index] in ("*", mode) and \
                    (best is None or row[0] < best[0]):
                best = row
        return best


# ---------------------------------------------------------------- the run

def population(gate, args):
    files = gate.integrity(args.root, args.sums)
    classifier = gate.Classifier(args.classification, "17.0.0")
    tags = gate.load_tags(args.tags)
    in_files, skips, pairs, problems, tag_seen = gate.survey(args.root, files, classifier, tags, set())
    if problems:
        for p in problems[:30]:
            print("check-test262-builtins: %s" % p, file=sys.stderr)
        fail("%d problem(s) in the classification or the tag table" % len(problems))
    return files, pairs, gate.survey.meta, gate.survey.skipped


def run_pairs(gate, args, lines, keys, env, extra=()):
    answers = gate.run_exec_driver(args.driver, lines, env, extra)
    return {key: gate.classify_observed(args.root, key[0], a) for key, a in zip(keys, answers)}


def evaluate(gate, catalog, observed):
    """The ledger cause of every pair: (state, cause) with state 'pass' or 'pending'; a failing run is pending for the
    story that owns the pair."""
    out = {}
    for key, (state, cause) in observed.items():
        if state == "pass":
            out[key] = ("pass", "")
        else:
            out[key] = ("pending", pending_cause(catalog, key[0], cause)[1])
    return out


def pairs_names(pairs):
    return [(name,) for name, mode, expect in pairs]


def main_run(args):
    gate = load_gate()
    started = time.time()
    catalog = Catalog(args.catalog, args.stories, gate)
    files, pairs, meta, skipped = population(gate, args)
    missing = catalog.check_directories(
        [k[0] for k in pairs_names(pairs) if k[0].startswith(("test/built-ins/", "test/annexB/built-ins/"))])
    if missing:
        fail("directories in no row of the catalog (documentation/builtins-catalog.tsv): %s" % ", ".join(missing))
    lines, keys = gate.exec_requests(args.root, pairs, meta, DIRS)
    if args.scope == "commit":
        keep = [i for i, key in enumerate(keys) if catalog.in_commit_scope(key[0])]
        lines, keys = [lines[i] for i in keep], [keys[i] for i in keep]
    if not lines:
        fail("no pair of the built-ins is in scope")
    scope_files = {k[0] for k in keys}

    modes = [("lazy", {"GLECMA_TEST_COMPILE_MODE": "lazy"})]
    if args.scope == "whole":
        modes.append(("eager", {"GLECMA_TEST_COMPILE_MODE": "eager"}))
    timings = {}
    results = {}
    for label, env in modes:
        t = time.time()
        results[label] = run_pairs(gate, args, lines, keys, env, ("--extensions", "off"))
        timings[label] = time.time() - t
    edition = evaluate(gate, catalog, results["lazy"])

    disagree = []
    if "eager" in results:
        eager = evaluate(gate, catalog, results["eager"])
        for key in keys:
            l, e = edition[key], eager[key]
            if l[0] == e[0] and (l[0] == "pass" or l[1] == e[1]):
                continue
            if e[0] == "pending" and results["eager"][key][1].startswith("not built") and l[0] != "pending":
                continue  # eager compiles functions the lazy mode never calls
            if l[0] == "pending" and e[0] == "pending":
                continue
            disagree.append((key, l, e))

    default_diffs = []
    if args.default_run:
        t = time.time()
        on = evaluate(gate, catalog, run_pairs(gate, args, lines, keys, {"GLECMA_TEST_COMPILE_MODE": "lazy"},
                                               ("--extensions", "on")))
        timings["default-on"] = time.time() - t
        for key in keys:
            if on[key] != edition[key]:
                default_diffs.append((key, edition[key], on[key]))

    torture_bad = []
    sample = []
    if args.torture_stride:
        sample = [i for i in range(len(keys)) if i % args.torture_stride == 0 and edition[keys[i]][0] == "pass"]
        if sample:
            t = time.time()
            got = gate.run_exec_driver(args.driver, [lines[i] for i in sample], {"GLECMA_TEST_COMPILE_MODE": "lazy"},
                                       ("--torture", "--extensions", "off"))
            timings["torture"] = time.time() - t
            for i, a in zip(sample, got):
                if gate.classify_answer(a)[0] != "pass":
                    torture_bad.append((keys[i], a))

    exclusions = read_exclusions(gate, args.exclusions)
    excluded = Matcher(exclusions)
    differences = read_differences(gate, args.differences)

    if args.seed_exclusions:
        write_seed_exclusions(args, gate, edition, keys)
        return
    if args.update_ledger:
        if args.scope != "whole":
            # What a narrower run did not observe it would drop from the file.
            fail("--update-ledger rewrites the whole ledger: run it with --scope whole")
        # Passing pairs are given too: a directory row may cover only a directory in which no pair passes.
        observed = {k: v for k, v in edition.items() if v[0] == "pass" or excluded.find(*k) is None}
        write_ledger(args, gate, observed)
        print("check-test262-builtins: wrote %s" % args.pending)
        return

    ledger = read_ledger(gate, args.pending)
    ledger_rows = Matcher(ledger)
    closed = catalog.closed_stories()

    used = Counter()
    used_exclusion = Counter()
    passed = 0
    per_dir = defaultdict(Counter)
    causes = Counter()
    problems = defaultdict(list)
    for key in keys:
        name, mode = key
        state, cause = edition[key]
        d = catalog.directory_of(name) or ("test/harness/" if name.startswith("test/harness/") else name)
        if state == "pass":
            passed += 1
            per_dir[d]["pass"] += 1
            for matcher, kind in ((excluded, "exclusion"), (ledger_rows, "ledger")):
                row = matcher.find(name, mode)
                if row is not None:
                    problems["now-passing"].append((key, kind, row[0]))
            continue
        x = excluded.find(name, mode)
        if x is not None:
            used_exclusion[x[0]] += 1
            per_dir[d]["excluded"] += 1
            continue
        per_dir[d]["pending"] += 1
        causes[cause] += 1
        m = re.match(r"M4 s(\d+)", cause)
        if m and int(m.group(1)) in closed:
            problems["closed"].append((key, cause))
        row = ledger_rows.find(name, mode)
        if row is None:
            problems["unledgered"].append((key, cause))
        else:
            used[row[0]] += 1
            if row[3] != cause:
                problems["cause"].append((key, row[3], cause))
    for number, selector, mode, cause, cleared in ledger:
        if used[number] == 0 and ledger_row_in_scope(args.scope, selector, catalog):
            problems["stale-ledger"].append((number, selector, mode))
    for row in exclusions:
        if used_exclusion[row[0]] == 0 and ledger_row_in_scope(args.scope, row[1], catalog):
            problems["stale-exclusion"].append((row[0], row[1], row[2]))

    diff_rows = Matcher(differences, 1, 2)
    diff_used = Counter()
    for key, a, b in default_diffs:
        row = diff_rows.find(*key)
        if row is None:
            problems["extension"].append((key, a, b))
        else:
            diff_used[row[0]] += 1
    if args.default_run:
        for number, selector, mode, reason in differences:
            if diff_used[number] == 0:
                problems["stale-difference"].append((number, selector, mode))

    report(args, catalog, keys, skipped, scope_files, per_dir, passed, causes, exclusions, used_exclusion, timings,
           results["lazy"], default_diffs, disagree, sample, torture_bad, started)
    bad = print_problems(args, problems, disagree, torture_bad)
    if bad:
        raise SystemExit(1)
    print("check-test262-builtins: ok")


def ledger_row_in_scope(scope, selector, catalog):
    if scope == "whole":
        return True
    probe = selector if selector.endswith("/") else selector
    return catalog.in_commit_scope(probe if not selector.endswith("/") else selector + "x")


def report(args, catalog, keys, skipped, scope_files, per_dir, passed, causes, exclusions, used_exclusion, timings,
           lazy_answers, default_diffs, disagree, sample, torture_bad, started):
    total = len(keys)
    pending = sum(c["pending"] for c in per_dir.values())
    excluded = sum(c["excluded"] for c in per_dir.values())
    print("test262 pin %s, execution of built-ins/ (edition score: every extension off, the feature set empty), scope %s"
          % (os.path.basename(args.root.rstrip("/")), args.scope))
    print("  pairs (file, mode) in scope: %d; passed %d (%.2f%%); pending %d; excluded %d"
          % (total, passed, 100.0 * passed / total, pending, excluded))
    skipped_by_dir = defaultdict(Counter)
    for name, reason in skipped.items():
        d = catalog.directory_of(name)
        if d is not None and (args.scope == "whole" or catalog.in_commit_scope(name)):
            skipped_by_dir[d][reason] += 1
    skipped_total = Counter()
    for counter in skipped_by_dir.values():
        skipped_total.update(counter)
    print("  per directory: passed / pending / excluded of pairs in scope; files skipped by reason")
    for d in sorted(set(per_dir) | set(skipped_by_dir)):
        c = per_dir.get(d, Counter())
        n = c["pass"] + c["pending"] + c["excluded"]
        why = ", ".join("%d %s" % (v, k) for k, v in skipped_by_dir[d].most_common(3)) if skipped_by_dir[d] else ""
        print("    %-52s %6d / %6d / %6d  of %6d%s" % (d, c["pass"], c["pending"], c["excluded"], n,
                                                       ("   skipped: " + why) if why else ""))
    print("  files skipped (out of scope), by reason:")
    for reason, count in skipped_total.most_common(12):
        print("    %7d  %s" % (count, reason))
    print("  pending by the story that supplies what the pair lacks:")
    for cause, count in sorted(causes.items(), key=lambda kv: (-kv[1], kv[0]))[:24]:
        print("    %7d  %s" % (count, cause))
    print("  exclusions: %d rows, %d pairs" % (len(exclusions), sum(used_exclusion.values())))
    if args.default_run:
        print("  default-on run (the extensions on) beside it: %d pair(s) differ from the edition score" % len(default_diffs))
    if "eager" in timings:
        print("  compile modes: %d pair(s) differ" % len(disagree))
    if args.torture_stride:
        print("  collector torture: %d sampled passing pair(s), %d differ" % (len(sample), len(torture_bad)))
    print("  wall time: %s; total %.0f s" % (", ".join("%s %.0f s" % (k, v) for k, v in timings.items()),
                                              time.time() - started))


def print_problems(args, problems, disagree, torture_bad):
    shown = None if args.show_all else 8
    bad = False
    texts = {
        "unledgered": ("pair(s) do not pass and no ledger or exclusions row names them", lambda r: "%s [%s] %s" % (r[0][0], r[0][1], r[1])),
        "cause": ("pair(s) are pending for another story than the ledger records", lambda r: "%s [%s] ledger: %s; observed: %s" % (r[0][0], r[0][1], r[1], r[2])),
        "now-passing": ("pair(s) pass and a %s row still names them; remove the row", lambda r: "%s [%s] (%s row %d)" % (r[0][0], r[0][1], r[1], r[2])),
        "stale-ledger": ("ledger row(s) match no pair", lambda r: "row %d: %s [%s]" % r),
        "stale-exclusion": ("exclusion row(s) match no pending pair", lambda r: "row %d: %s [%s]" % r),
        "closed": ("pair(s) are pending for a story the catalog marks done and are not excluded", lambda r: "%s [%s] %s" % (r[0][0], r[0][1], r[1])),
        "extension": ("pair(s) answer differently with the extensions on and are not in the differences table", lambda r: "%s [%s] off: %s, on: %s" % (r[0][0], r[0][1], r[1], r[2])),
        "stale-difference": ("extension-difference row(s) match no pair that differs", lambda r: "row %d: %s [%s]" % r),
    }
    for kind, (title, show) in texts.items():
        rows = problems.get(kind)
        if rows:
            bad = True
            print("check-test262-builtins: %d %s, for example:" % (len(rows), title.replace("%s", "ledger or exclusions")),
                  file=sys.stderr)
            for r in rows[:shown]:
                print("  " + show(r), file=sys.stderr)
    if disagree:
        bad = True
        print("check-test262-builtins: %d pair(s) differ between the lazy and the eager compile, for example:" % len(disagree), file=sys.stderr)
        for key, l, e in disagree[:shown]:
            print("  %s [%s] lazy %s, eager %s" % (key[0], key[1], l, e), file=sys.stderr)
    if torture_bad:
        bad = True
        print("check-test262-builtins: %d pair(s) answer differently under collector torture, for example:" % len(torture_bad), file=sys.stderr)
        for key, a in torture_bad[:shown]:
            print("  %s [%s] %s" % (key[0], key[1], a), file=sys.stderr)
    return bad


def clear_note(cause):
    if cause.startswith("M5"):
        return "M5 s8"
    m = re.match(r"M4 s(\d+)", cause)
    return "M4 s%s" % m.group(1) if m else "M4 s14"


def write_ledger(args, gate, observed):
    rows = gate.compress_ledger({k: (v[0], v[1]) for k, v in observed.items()})
    with open(args.pending, "w", encoding="utf-8", newline="\n") as out:
        out.write("# The built-ins ledger: (file, mode) pairs of test/built-ins/, test/annexB/built-ins/ and test/harness/ that do not\n"
                  "# pass yet, each with the milestone and story that supplies what the pair lacks. Written by\n"
                  "# `tools/check-test262-builtins.py run --update-ledger` from what the test host observed; reviewed as any change\n"
                  "# is.\n"
                  "#\n"
                  "# - a pair that does not pass and no row names fails the gate;\n"
                  "# - a row that names a pair that now passes fails the gate (the ledger only shrinks);\n"
                  "# - a row whose cause is not the one observed fails the gate (a change of cause is seen, then recorded);\n"
                  "# - a row that names no pair fails the gate;\n"
                  "# - a pair pending for a story the catalog marks done must be in the exclusions table, not here.\n"
                  "# A selector ending in / names every file under that directory; the mode is * or one mode.\n"
                  "# selector\tmode\tcause\tcleared by\n")
        for selector, mode, cause in rows:
            out.write("%s\t%s\t%s\t%s\n" % (selector, mode, cause, clear_note(cause)))


def write_seed_exclusions(args, gate, edition, keys):
    """The pairs whose lack is a facility another milestone owns, as exclusion rows: module loading and import()."""
    rows = set()
    for key in keys:
        state, cause = edition[key]
        if state != "pass" and cause.startswith("M5 s3"):
            rows.add(key[0])
    with open(args.exclusions, "w", encoding="utf-8", newline="\n") as out:
        out.write("# The built-ins exclusions: pairs that stay pending at the close of M4 for a reason the scope document allows\n"
                  "# (test262-scope.md, \"The ledger and the exclusions\"), one row per pair or per named pattern.\n"
                  "#\n"
                  "# reason: edition (the test asserts behavior the 17th edition does not have: cite the clause),\n"
                  "#         facility (the test needs a facility another milestone owns: name the milestone and story),\n"
                  "#         test262-defect (the upstream issue, or the contradiction with the clause),\n"
                  "#         implementation-defined (the test assumes one choice: name ours and the decision).\n"
                  "# \"Not implemented\", \"slow\", \"flaky\", \"unknown\" and \"a sibling library lacks it\" are not reasons.\n"
                  "# A row that matches no pending pair fails the gate; so does one whose pair passes. The count is printed with the\n"
                  "# score; the target is zero, and every row is an admitted gap reviewed at the close.\n"
                  "# selector\tmode\treason\tdetail\twho has to act\n")
        for name in sorted(rows):
            out.write("%s\t*\tfacility\tneeds module loading or import() (M5 s3)\tM5 s8, when the glecma host loads modules\n" % name)
    print("check-test262-builtins: wrote %d exclusion rows to %s" % (len(rows), args.exclusions))


# ---------------------------------------------------------------- selftest

def selftest():
    """The gate's own logic on made-up populations: causes, the matcher, the closed-story rule, the table readers."""
    import tempfile
    gate = load_gate()
    with tempfile.TemporaryDirectory() as d:
        cat = os.path.join(d, "catalog.tsv")
        with open(cat, "w") as f:
            f.write("id\tgroup\tclause\ttest262\tstatus\tkernels\tstory\n"
                    "A\tArray, iterator\t23.1\tArray; annexB: Array\tstarted\t\t6 (fromAsync: 8)\n"
                    "M\tMath (incl. f16round)\t21.3\tMath\tpending\t\t4\n"
                    "TA\ttyped arrays\t23.2\tTypedArrayConstructors, Uint8Array\tpending\t\t11\n"
                    "NS\tnamespace\t28.3\tnone in M4: prose here\tpending\t\t3\n")
        over = os.path.join(d, "stories.tsv")
        with open(over, "w") as f:
            f.write("test/built-ins/Array/fromAsync/\t8\tneeds async iteration\n")
        c = Catalog(cat, over, gate)
        checks = [
            (c.directory_of("test/built-ins/Array/prototype/map/a.js"), "test/built-ins/Array/"),
            (c.directory_of("test/annexB/built-ins/Array/a.js"), "test/annexB/built-ins/Array/"),
            (c.story_of("test/built-ins/Array/prototype/map/a.js"), (6, "Array")),
            (c.story_of("test/built-ins/Array/fromAsync/a.js"), (8, "Array")),
            (c.story_of_root("Float64Array"), (11, "typed arrays")),
            (c.story_of_root("Math"), (4, "Math")),
            (c.story_of_root("Intl"), None),
            (c.story_of_root("NoSuchThing"), None),
            (pending_cause(c, "test/built-ins/Array/prototype/map/a.js", "outside the table: Math.pow")[1], "M4 s4 (Math)"),
            (pending_cause(c, "test/built-ins/Array/prototype/map/a.js", "outside the table: arr.reduce")[1], "M4 s6 (Array)"),
            (pending_cause(c, "test/built-ins/Array/prototype/map/a.js", "not built: IntrinsicUnsupported")[1], "M4 s6 (Array)"),
            (pending_cause(c, "test/built-ins/Array/a.js", "host: $262.agent")[1], "M4 s13 ($262.agent)"),
            (pending_cause(c, "test/built-ins/Array/a.js", "module resolution (M5)")[1], "M5 s3 (module loading and import())"),
            (c.in_commit_scope("test/built-ins/Array/a.js"), True),
            (c.in_commit_scope("test/built-ins/Math/a.js"), False),
            (c.in_commit_scope("test/harness/assert-true.js"), True),
            (c.closed_stories(), set()),
            (c.check_directories(["test/built-ins/Array/a.js", "test/built-ins/Nope/a.js"]), ["test/built-ins/Nope/"]),
        ]
        for got, want in checks:
            if got != want:
                fail("selftest: got %r, wanted %r" % (got, want))
        # The matcher: the lowest row number wins, a mode narrows, a directory prefix covers a file.
        m = Matcher([(1, "test/built-ins/A/", "*", "x"), (2, "test/built-ins/A/f.js", "strict", "y")], 1, 2)
        for name, mode, want in (("test/built-ins/A/f.js", "strict", 1), ("test/built-ins/A/f.js", "sloppy", 1),
                                 ("test/built-ins/B/f.js", "strict", None)):
            row = m.find(name, mode)
            if (row[0] if row else None) != want:
                fail("selftest: the matcher answered %r for %s [%s]" % (row, name, mode))
        # An exclusion needs one of the four reasons.
        ex = os.path.join(d, "ex.tsv")
        with open(ex, "w") as f:
            f.write("test/built-ins/A/f.js\t*\tslow\twhy\tno one\n")
        saved, sys.stderr = sys.stderr, open(os.devnull, "w")
        try:
            read_exclusions(gate, ex)
        except SystemExit:
            sys.stderr = saved
        else:
            sys.stderr = saved
            fail("selftest: an exclusion with the reason 'slow' was accepted")
    print("check-test262-builtins: selftest ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("command", nargs="?", choices=("run",))
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--root")
    parser.add_argument("--sums")
    parser.add_argument("--classification")
    parser.add_argument("--tags")
    parser.add_argument("--catalog")
    parser.add_argument("--pending")
    parser.add_argument("--exclusions")
    parser.add_argument("--differences")
    parser.add_argument("--stories")
    parser.add_argument("--driver")
    parser.add_argument("--scope", choices=("commit", "whole"), default="commit")
    parser.add_argument("--default-run", action="store_true")
    parser.add_argument("--update-ledger", action="store_true")
    parser.add_argument("--seed-exclusions", action="store_true")
    parser.add_argument("--torture-stride", type=int, default=0)
    parser.add_argument("--show-all", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    if args.command != "run":
        parser.error("a command (run) or --selftest")
    for name in ("root", "sums", "classification", "tags", "catalog", "pending", "exclusions", "differences", "stories",
                 "driver"):
        if getattr(args, name) is None:
            parser.error("--%s is required" % name)
    main_run(args)


if __name__ == "__main__":
    main()
