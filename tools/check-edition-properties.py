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
"""Every property of every intrinsic in clauses 19 to 28 (and Annex B.2), against the 17th edition's text.

The edition's source text (third_party/ecma262, fetched by `make fetch-ecma262`) is read for the clause headings that
define a property: a function (`Array.prototype.at ( _index_ )`), an accessor (`get Array [ %Symbol.species% ]`), a
value (`Math.PI`), a constructor of the global object (`Array ( . . . )`). From a heading come the owner, the key, the
role, the function's "length" (the parameters before the first optional one, the rest parameter not counted) and the
property's attributes (the clause's own sentence, or the default of clause 17).

tests/data-edition-properties.tsv is that inventory with a status column, `built` or `pending`, for each property; the
gate fails when

  * the inventory is not what the text gives (a clause changed, or the file was edited by hand);
  * a table of src/builtins/builtins.def holds a property the inventory lacks and
    tests/data-edition-extensions.tsv does not name it with a reason (an extra);
  * an inventory row is `built` and no table holds it (a missing), or `pending` and a table does (a stale row);
  * a table's property differs from the text in its role, its attributes, its "length", its name, or the catalog group
    that owns it (a mis-attributed one);
  * a property of a group the catalog marks done is `pending`;
  * a row of the feature-tag table that names a built-in (`Array.fromAsync`) and is `in` has no inventory row at the
    clause it cites.

`--write` rewrites the inventory from the text and the tables. `--report` prints, per catalog group, the properties the
text defines, the number built and the story that builds the rest.

Usage: check-edition-properties.py [--root DIR] [--spec FILE] [--write | --report | --selftest]
"""
import argparse
import os
import re
import sys
from collections import Counter, defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import builtins_tables as bt  # noqa: E402

ROOT = os.path.dirname(HERE)
EDITION17 = "d89c03f2db8a597bc915b363a6518d0cc8acdbc0"
INVENTORY = os.path.join("tests", "data-edition-properties.tsv")
EXTENSIONS = os.path.join("tests", "data-edition-extensions.tsv")
HEADER = "clause\towner\tkey\trole\tattrs\tlength\tgroup\tstatus\n"

# An owner the name rule below does not spell: the spec name -> the intrinsic id of builtins.def.
OWNER_OVERRIDES = {
    "%GeneratorFunction.prototype.prototype%": "GENERATOR_PROTOTYPE",
    "%AsyncGeneratorFunction.prototype.prototype%": "ASYNC_GENERATOR_PROTOTYPE",
    "%GeneratorFunction.prototype%": "GENERATOR_FUNCTION_PROTOTYPE",
    "%AsyncGeneratorFunction.prototype%": "ASYNC_GENERATOR_FUNCTION_PROTOTYPE",
    "%AsyncFunction.prototype%": "ASYNC_FUNCTION_PROTOTYPE",
    "%ThrowTypeError%": "THROW_TYPE_ERROR",
    "%TypedArray%": "TYPED_ARRAY",
    "%TypedArray%.prototype": "TYPED_ARRAY_PROTOTYPE",
    "Global": "GLOBAL",
}


# Properties whose value is a function the text names under another property: "the initial value of the @@iterator
# property is %Array.prototype.values%", so the function's own name is that of the other property.
ALIASES = {"@@iterator", "toGMTString", "trimLeft", "trimRight"}
# The same for a key that is an alias of one owner only.
ALIASES_OF = {("Set.prototype", "keys")}


def fail(message):
    print("check-edition-properties: %s" % message, file=sys.stderr)
    raise SystemExit(1)


# ---------------------------------------------------------------- the text

def clauses(path):
    """Every emu-clause and emu-annex of the text with its number, title, type, id and body."""
    text = open(path, encoding="utf-8").read()
    token = re.compile(r"<(/?)(emu-clause|emu-annex)\b([^>]*)>|<h1>(.*?)</h1>", re.S)
    stack, top, annex, out = [], 0, 0, []
    for m in token.finditer(text):
        if m.group(4) is not None:
            if stack and "title" not in stack[-1]:
                title = re.sub(r"\s+", " ", re.sub(r"<[^>]+>", "", m.group(4))).strip()
                stack[-1]["title"] = re.sub(r"_(NativeError|TypedArray)_", r"\1", title)
                stack[-1]["h1end"] = m.end()
            continue
        close, tag, attrs = m.group(1), m.group(2), m.group(3)
        if close:
            stack[-1]["end"] = m.start()
            stack.pop()
            continue
        ident = re.search(r'id="([^"]*)"', attrs)
        kind = re.search(r'type="([^"]*)"', attrs)
        if not stack:
            if tag == "emu-annex":
                annex += 1
                number = chr(64 + annex)
            else:
                top += 1
                number = str(top)
        else:
            stack[-1]["kids"] += 1
            number = "%s.%d" % (stack[-1]["num"], stack[-1]["kids"])
        entry = {"num": number, "id": ident.group(1) if ident else "", "type": kind.group(1) if kind else "",
                 "kids": 0, "start": m.start(), "parent": stack[-1] if stack else None}
        stack.append(entry)
        out.append(entry)
    for e in out:
        e["body"] = text[e.get("h1end", e["start"]):e["end"]]
        e.setdefault("title", "")
    return out


def own_text(entry):
    """The clause's body up to its first sub-clause: what the clause says about itself."""
    body = entry["body"]
    cut = re.search(r"<emu-(clause|annex)\b", body)
    return body[:cut.start()] if cut else body


def attrs_of(text, default):
    """The attributes a clause states for its property, as the letters W, E, C (NONE for none)."""
    m = re.search(r"\{ \[\[Writable\]\]: \*(true|false)\*, \[\[Enumerable\]\]: \*(true|false)\*, "
                  r"\[\[Configurable\]\]: \*(true|false)\* \}", text)
    if m:
        return "".join(c for c, v in zip("WEC", m.groups()) if v == "true") or "NONE"
    m = re.search(r"\{ \[\[Enumerable\]\]: \*(true|false)\*, \[\[Configurable\]\]: \*(true|false)\* \}", text)
    if m:
        return "".join(c for c, v in zip("EC", m.groups()) if v == "true") or "NONE"
    return default


def length_of(params):
    """The "length" of a function whose heading parameters are `params`: the ones before the first optional, the rest
    parameter not counted."""
    required = params.split("[")[0]
    return len([p for p in re.findall(r"(\.\.\.)?_\w+_", required) if True]) - len(re.findall(r"\.\.\._\w+_", required))


SYMBOL = re.compile(r"^(?P<owner>\S+) \[ %Symbol\.(?P<sym>\w+)% \]$")
DOTTED = re.compile(r"^(?P<owner>%?[\w$]+%?(?:\.[\w$]+)*?)\.(?P<key>[\w$]+)$")


def split_title(title):
    """(role, owner, key, params) of a clause heading that names a property, or None."""
    m = re.match(r"^(?:(get|set) )?(.*?)(?: \((.*)\))?$", title)
    role = {"get": "GETTER", "set": "SETTER", None: "DATA"}[m.group(1)]
    head, params = m.group(2), m.group(3)
    params = params.strip() if params is not None else None
    s = SYMBOL.match(head)
    if s:
        return role, s.group("owner"), "@@" + s.group("sym"), params
    d = DOTTED.match(head)
    if d:
        return role, d.group("owner"), d.group("key"), params
    return None


def extract(path):
    """Rows of the inventory: dicts with clause, owner (spec name), key, role, attrs, length."""
    cl = clauses(path)
    by_num = {e["num"]: e for e in cl}
    rows = []
    constructor_length = {}
    for e in cl:
        n = e["num"]
        if not re.match(r"^(19|2[0-8])\.|^B\.2\.", n):
            continue
        # "Properties of the X Constructor" states the constructor's "length".
        m = re.search(r'has a \*"length"\* property whose value is \*(\d+)\*<sub>𝔽</sub>', own_text(e))
        if m and re.search(r"Constructors?$", e["title"]):
            name = re.sub(r"^Properties of the (.*?) Constructors?$", r"\1", e["title"]).replace(" ", "")
            constructor_length[name] = int(m.group(1))
    for e in cl:
        n, title, kind = e["num"], e["title"], e["type"]
        if not re.match(r"^(19|2[0-8])\.\d|^B\.2\.\d", n):
            continue
        if title in ("Properties of the NativeError Constructors", "Properties of the TypedArray Constructors") or \
                title == "Properties of the %TypedArray% Intrinsic Object":
            pass
        if kind not in ("", "built-in function"):
            continue
        parent = e["parent"]
        # Global object: 19.1 values, 19.3 constructors, 19.4 other properties.
        if n.startswith("19.") and parent is not None and parent["num"] in ("19.1", "19.4"):
            rows.append({"clause": n, "owner": "Global", "key": title, "role": "DATA",
                         "attrs": attrs_of(own_text(e), "WC"), "length": ""})
            continue
        if n.startswith("19.") and parent is not None and parent["num"] == "19.3":
            key = title.split(" ")[0]
            family = "NativeError" if key in NATIVE_ERRORS else "TypedArray" if key in TYPED_ARRAYS else key
            rows.append({"clause": n, "owner": "Global", "key": key, "role": "DATA", "attrs": "WC",
                         "length": str(constructor_length.get(family, "")),
                         "defined": constructor_clause(cl, key)})
            continue
        if n.startswith("19.") and parent is not None and parent["num"] in ("19.2", "19.2.6") and kind == "built-in function":
            m = re.match(r"^([\w$]+) \((.*)\)$", title)
            rows.append({"clause": n, "owner": "Global", "key": m.group(1), "role": "DATA", "attrs": "WC",
                         "length": str(length_of(m.group(2)))})
            continue
        if kind == "" and not re.search(r"[.\[]", title):
            continue  # a heading that names no property (a section, "length" of an instance)
        parsed = split_title(title)
        if parsed is None:
            continue
        role, owner, key, params = parsed
        if kind == "" and params is not None:
            # A property with parameters is a function though its clause does not say so (JSON.rawJSON).
            kind = "built-in function"
        if kind == "":
            if " " in title.replace(" [ %Symbol.", "").replace("% ]", ""):
                continue
            default = "WC"
            rows.append({"clause": n, "owner": owner, "key": key, "role": "DATA",
                         "attrs": attrs_of(own_text(e), default), "length": ""})
            continue
        if params is None and role == "DATA":
            continue
        # A built-in function. A constructor clause `Array ( ..._values_ )` has no owner and is not a property here.
        default = "C" if role != "DATA" else "WC"
        length = ""
        if role == "DATA":
            length = str(length_of(params))
            m = re.search(r'\*"length"\* property of this (?:function|method) is \*(\d+)\*', own_text(e))
            if m:
                length = m.group(1)
        elif role == "SETTER":
            length = "1"
        else:
            length = "0"
        rows.append({"clause": n, "owner": owner, "key": key, "role": role, "attrs": attrs_of(own_text(e), default),
                     "length": length})
    return expand(rows), cl


def constructor_clause(cl, key):
    """The clause that defines the constructor `key` (the one that says it is %key%), so that the constructor is
    owned by the group of that clause and not by the global object's."""
    family = {"EvalError": "NativeError", "RangeError": "NativeError", "ReferenceError": "NativeError",
              "SyntaxError": "NativeError", "TypeError": "NativeError", "URIError": "NativeError"}.get(key, key)
    if family == key and key in TYPED_ARRAYS:
        family = "TypedArray"
    for e in cl:
        if re.match(r"^(2[0-8])\.", e["num"]) and e["num"].count(".") <= 2 and \
                re.search(r"^The %s Constructors?$" % re.escape(family), e["title"]):
            return e["num"]
    for e in cl:
        if re.match(r"^(2[0-8])\.", e["num"]) and ("<dfn>%%%s%%</dfn>" % key) in own_text(e):
            return e["num"]
    return ""


NATIVE_ERRORS = ("EvalError", "RangeError", "ReferenceError", "SyntaxError", "TypeError", "URIError")
TYPED_ARRAYS = ("Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array",
                "Float16Array", "Float32Array", "Float64Array", "BigInt64Array", "BigUint64Array")


def expand(rows):
    """The generic names of the text (NativeError, TypedArray) are each of the objects they stand for."""
    out = []
    for r in rows:
        head = r["owner"].split(".")[0]
        if head in ("NativeError", "TypedArray"):
            for name in (NATIVE_ERRORS if head == "NativeError" else TYPED_ARRAYS):
                out.append(dict(r, owner=name + r["owner"][len(head):]))
        else:
            out.append(r)
    return out


# ---------------------------------------------------------------- the tables and the catalog

def snake(name):
    words = re.findall(r"[A-Z]+(?![a-z])|[A-Z]?[a-z]+|\d+", name.replace("%", "").replace(".", " "))
    return "_".join(w.upper() for w in words)


def owner_id(spec_owner):
    if spec_owner in OWNER_OVERRIDES:
        return OWNER_OVERRIDES[spec_owner]
    parts = spec_owner.replace("%", "").split(".")
    return "_".join(snake(p) for p in parts)


def read_catalog(root):
    rows = []
    with open(os.path.join(root, "documentation", "builtins-catalog.tsv"), encoding="utf-8") as handle:
        header = handle.readline().rstrip("\n").split("\t")
        for line in handle:
            if line.strip():
                rows.append(dict(zip(header, line.rstrip("\n").split("\t"))))
    return rows


def catalog_clauses(catalog):
    """[(clause prefix, group id)] from the catalog's clause column, longest first."""
    out = []
    for row in catalog:
        text = re.sub(r"\(.*?\)", "", row["clause"])
        for part in text.split(","):
            m = re.match(r"\s*([A-F]|\d+)(\.\d+)*", part)
            if m and " to " not in part:
                out.append((m.group(0).strip(), row["id"]))
    out.sort(key=lambda x: -len(x[0]))
    return out


def group_of_clause(clause, prefixes):
    for prefix, gid in prefixes:
        if clause == prefix or clause.startswith(prefix + "."):
            return gid
    return None


def table_properties(root):
    """{(owner id, key, role-class): row} for every property the tables define; getter and setter are one accessor."""
    rows = bt.parse(os.path.join(root, "src", "builtins", "builtins.def"))
    props = {}
    makers = {r.f["slot"]: r.f for r in rows if r.kind == "FUNCTION" and r.f["slot"] != "NONE"}
    for r in rows:
        if r.kind == "OBJECT" or r.f["owner"] == "HIDDEN":
            continue
        f = r.f
        key = bt.unquote(f["key"])
        if r.kind == "VALUE":
            if f["value"].startswith("CREATION_NUMBER"):
                continue
            named = re.fullmatch(r"INTRINSIC\((\w+)\)", f["value"])
            maker = makers.get(named.group(1)) if named else None
            # A function object that is the value of a second property (Number.parseFloat is the global parseFloat) keeps the
            # length and the name its own row gives it.
            props[(f["owner"], key, "VALUE")] = {"attrs": f["attrs"], "length": maker["length"] if maker else "",
                                                 "group": f["group"], "role": "DATA",
                                                 "name": bt.unquote(maker["name"]) if maker else "", "line": r.line}
        else:
            role = f["role"]
            # Constructors of the global object are read as functions of GLOBAL.
            props[(f["owner"], key, role)] = {"attrs": f["attrs"], "length": f["length"], "group": f["group"],
                                              "role": role, "name": bt.unquote(f["name"]), "line": r.line}
    return props


def normalize_attrs(a):
    return "NONE" if a in ("NONE", "") else "".join(sorted(a, key="WEC".index))


def extension_rows(root):
    path = os.path.join(root, EXTENSIONS)
    rows = set()
    if os.path.exists(path):
        for line in open(path, encoding="utf-8"):
            if line.strip() and not line.startswith("#"):
                cells = line.rstrip("\n").split("\t")
                if len(cells) != 3 or not all(c.strip() for c in cells):
                    fail("%s: a row is owner, key, reason" % path)
                rows.add((cells[0], cells[1]))
    return rows


def build_inventory(root, spec_rows, catalog):
    """The inventory with its status and group, and the problems found in the tables."""
    prefixes = catalog_clauses(catalog)
    groups = {g["id"]: g for g in catalog}
    props = table_properties(root)
    problems = []
    inventory = []
    seen = set()
    for r in spec_rows:
        owner = owner_id(r["owner"])
        gid = group_of_clause(r.get("defined") or r["clause"], prefixes)
        if gid is None:
            problems.append("clause %s (%s.%s) belongs to no catalog group" % (r["clause"], r["owner"], r["key"]))
            gid = "?"
        role_class = "VALUE" if r["role"] == "DATA" and r["length"] == "" and r["owner"] != "Global" or \
            (r["owner"] == "Global" and r["length"] == "" and r["key"] in ("globalThis", "Infinity", "NaN", "undefined",
                                                                           "Atomics", "JSON", "Math", "Reflect")) else r["role"]
        slot = (owner, r["key"], role_class)
        if r["key"] == "constructor" and slot not in props:
            # A constructor that is no global has its function row here, on its prototype object.
            slot = (owner, r["key"], r["role"])
        if role_class == "DATA" and slot not in props and props.get((owner, r["key"], "VALUE"), {}).get("length"):
            slot = (owner, r["key"], "VALUE")
        tp = props.get(slot)
        seen.add(slot)
        status = "built" if tp else "pending"
        inventory.append(dict(r, owner_id=owner, group=gid, status=status, slot=slot, table=tp))
    return inventory, props, seen, problems, groups


def later_properties(group):
    """The property names a group's story column says a later story builds: "2 (parseFloat, parseInt: 4; JSON: 9)"."""
    inside = re.search(r"\((.*)\)", group.get("story", ""))
    names = set()
    for part in inside.group(1).split(";") if inside else ():
        names.update(n.strip() for n in part.split(":")[0].split(","))
    return names


def compare(inventory, props, seen, groups, extensions):
    problems = []
    for row in inventory:
        tp = row["table"]
        label = "%s.%s (clause %s)" % (row["owner"], row["key"], row["clause"])
        if tp is None:
            continue
        if normalize_attrs(tp["attrs"]) != normalize_attrs(row["attrs"]):
            problems.append("mis-attributed: %s has attributes %s in the tables, %s in the text" %
                            (label, tp["attrs"], row["attrs"]))
        if row["length"] != "" and row["role"] == "DATA" and tp["length"] != row["length"]:
            problems.append("mis-attributed: %s has length %s in the tables, %s in the text" %
                            (label, tp["length"], row["length"]))
        if row["role"] == "DATA" and row["length"] != "" and tp["name"]:
            want = "[Symbol.%s]" % row["key"][2:] if row["key"].startswith("@@") else row["key"]
            if tp["name"] != want and row["key"] not in ALIASES and (row["owner"], row["key"]) not in ALIASES_OF:
                problems.append("mis-attributed: %s has the name %r in the tables, %r in the text" % (label, tp["name"], want))
        if tp["group"] != row["group"]:
            problems.append("mis-attributed: %s is in group %s in the tables, group %s by its clause" %
                            (label, tp["group"], row["group"]))
    index = {(r["owner_id"], r["key"]): r for r in inventory}
    for slot, tp in sorted(props.items(), key=lambda kv: kv[1]["line"]):
        if slot in seen:
            continue
        owner, key, role = slot
        if role == "SETTER" and (owner, key, "GETTER") in props:
            continue
        if (owner, key) in extensions:
            continue
        # A function row of GLOBAL whose key is a constructor the text lists in 19.3 is in the inventory already.
        problems.append("extra: tables line %d: %s.%s is no property of the 17th edition and no extension names it" %
                        (tp["line"], owner, key))
    for row in inventory:
        # The heading of an accessor is listed beside its getter and setter, which are what the tables hold.
        heading = (row["owner_id"], row["key"], "GETTER") in props
        if row["group"] != "?" and groups[row["group"]]["status"] == "done" and row["status"] != "built" and \
                not heading and row["key"] not in later_properties(groups[row["group"]]):
            problems.append("missing: %s.%s (clause %s) of group %s, which the catalog marks done" %
                            (row["owner"], row["key"], row["clause"], row["group"]))
    return problems


def render(inventory):
    out = [HEADER]
    for r in inventory:
        out.append("\t".join((r["clause"], r["owner"], r["key"], r["role"], r["attrs"], r["length"] or "-", r["group"],
                              r["status"])) + "\n")
    return "".join(out)


def read_committed(root):
    path = os.path.join(root, INVENTORY)
    if not os.path.exists(path):
        return None
    return open(path, encoding="utf-8").read()


def check_tags(root, inventory, problems):
    path = os.path.join(root, "tests", "data-test262-tags.tsv")
    ids = {}
    for r in inventory:
        ids.setdefault(r["clause"], []).append(r)
    cl = None
    for line in open(path, encoding="utf-8"):
        if not line.strip() or line.startswith("#"):
            continue
        feature, state, section, title = line.rstrip("\n").split("\t")[:4]
        if state != "in" or not re.match(r"^[A-Z][\w]*(\.[\w]+)+$", feature):
            continue
        m = re.search(r"\(17th ([A-F0-9.]+)\)", title)
        if not m or not re.match(r"^(19|2[0-8])\.|^B\.2\.", m.group(1)):
            continue
        if not any(r["clause"] == m.group(1) for r in inventory):
            problems.append("feature tag %s is `in` and cites clause %s, which defines no property in the inventory" %
                            (feature, m.group(1)))


def report(inventory, groups):
    per = defaultdict(Counter)
    for r in inventory:
        per[r["group"]][r["status"]] += 1
    print("17th edition, clauses 19 to 28 and B.2: %d properties of intrinsics" % len(inventory))
    print("  %-4s %-34s %7s %7s %8s  %s" % ("id", "group", "defined", "built", "pending", "story"))
    for gid in sorted(per, key=lambda g: (groups[g]["story_number"] if g in groups else 99, g)):
        c = per[gid]
        g = groups.get(gid)
        print("  %-4s %-34s %7d %7d %8d  %s" % (gid, (g["group"] if g else "?")[:34], c["built"] + c["pending"], c["built"],
                                            c["pending"], g["story"] if g else "?"))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--root", default=ROOT)
    ap.add_argument("--spec")
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--report", action="store_true")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    if args.selftest:
        selftest()
        return
    spec = args.spec or os.path.join(args.root, "third_party", "ecma262", EDITION17, "spec.html")
    if not os.path.exists(spec):
        fail("%s is missing: run `make fetch-ecma262`" % spec)
    spec_rows, _ = extract(spec)
    catalog = read_catalog(args.root)
    for g in catalog:
        g["story_number"] = int(re.match(r"\d+", g["story"]).group(0))
    inventory, props, seen, problems, groups = build_inventory(args.root, spec_rows, catalog)
    problems += compare(inventory, props, seen, groups, extension_rows(args.root))
    check_tags(args.root, inventory, problems)
    text = render(inventory)
    if args.report:
        report(inventory, groups)
    if args.write:
        with open(os.path.join(args.root, INVENTORY), "w", encoding="utf-8", newline="\n") as handle:
            handle.write(text)
        print("check-edition-properties: wrote %s (%d properties)" % (INVENTORY, len(inventory)))
    else:
        committed = read_committed(args.root)
        if committed is None:
            problems.append("%s is missing: run with --write" % INVENTORY)
        elif committed != text:
            old, new = committed.splitlines(), text.splitlines()
            diff = [("-" if a else "+") + (a or b) for a, b in
                    ((x, None) for x in old if x not in set(new))] if False else []
            only_old = [x for x in old if x not in set(new)]
            only_new = [x for x in new if x not in set(old)]
            problems.append("%s is not what the text and the tables give (%d row(s) only in the file, %d only in the "
                            "text and tables), for example: %s" %
                            (INVENTORY, len(only_old), len(only_new), (only_old[:2] + [">>"] + only_new[:2])))
    if problems:
        for p in problems[:40]:
            print("check-edition-properties: %s" % p, file=sys.stderr)
        if len(problems) > 40:
            print("check-edition-properties: ... and %d more" % (len(problems) - 40), file=sys.stderr)
        raise SystemExit(1)
    if not args.report and not args.write:
        built = sum(1 for r in inventory if r["status"] == "built")
        print("check-edition-properties: ok (%d properties defined by the 17th edition, %d built, %d pending)" %
              (len(inventory), built, len(inventory) - built))


def selftest():
    """The heading and attribute rules on made-up headings."""
    cases = [
        ("Array.prototype.at ( _index_ )", ("DATA", "Array.prototype", "at", "_index_")),
        ("get Array [ %Symbol.species% ]", ("GETTER", "Array", "@@species", None)),
        ("Array.prototype [ %Symbol.iterator% ] ( )", ("DATA", "Array.prototype", "@@iterator", "")),
        ("%TypedArray%.prototype.at ( _index_ )", ("DATA", "%TypedArray%.prototype", "at", "_index_")),
        ("%ArrayIteratorPrototype%.next ( )", ("DATA", "%ArrayIteratorPrototype%", "next", "")),
        ("Math.PI", ("DATA", "Math", "PI", None)),
        ("set Object.prototype.__proto__", ("SETTER", "Object.prototype", "__proto__", None)),
    ]
    for title, want in cases:
        got = split_title(title)
        if got != want:
            fail("selftest: %r gave %r, wanted %r" % (title, got, want))
    for params, want in (("_x_", 1), ("", 0), ("[ _depth_ ]", 0), ("_start_, _end_", 2), ("_a_, _b_, ..._items_", 2),
                         ("_items_ [ , _mapper_ [ , _thisArg_ ] ]", 1), ("..._values_", 0)):
        if length_of(params) != want:
            fail("selftest: length of (%s) is %d, wanted %d" % (params, length_of(params), want))
    for text, default, want in (
            ("{ [[Writable]]: *false*, [[Enumerable]]: *false*, [[Configurable]]: *false* }", "WC", "NONE"),
            ("{ [[Writable]]: *false*, [[Enumerable]]: *false*, [[Configurable]]: *true* }", "WC", "C"),
            ("{ [[Enumerable]]: *false*, [[Configurable]]: *true* }", "C", "C"), ("nothing", "WC", "WC")):
        if attrs_of(text, default) != want:
            fail("selftest: attributes of %r are %r, wanted %r" % (text, attrs_of(text, default), want))
    for name, want in (("Array.prototype", "ARRAY_PROTOTYPE"), ("%ArrayIteratorPrototype%", "ARRAY_ITERATOR_PROTOTYPE"),
                       ("BigInt", "BIG_INT"), ("URIError", "URI_ERROR"), ("Float64Array.prototype", "FLOAT_64_ARRAY_PROTOTYPE"),
                       ("%TypedArray%.prototype", "TYPED_ARRAY_PROTOTYPE"), ("Global", "GLOBAL")):
        if owner_id(name) != want:
            fail("selftest: owner %s gave %s, wanted %s" % (name, owner_id(name), want))
    print("check-edition-properties: selftest ok")


main()
