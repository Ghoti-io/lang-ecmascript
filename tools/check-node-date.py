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
"""The differential of Date.

The program tools/node-oracle/date.js draws fields, setter calls and strings and writes what a Date answers. The pinned
Node (tools/node-oracle/PIN) runs it with TZ set to each zone, this library's test host runs it in the same zone, and
every line must be equal. Where the two are expected to differ, the program says so and why.

Both must read the same release of the time zone database; a different one is printed and fails, and nothing is skipped.

Usage: check-node-date.py --driver T262_EXEC [--engine podman|docker] [--count N] [--seed S]
"""
import argparse
import importlib.util
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

# Half-hour and quarter-hour offsets, a half-hour summer, a winter marked as daylight saving, a day skipped whole, a
# month behind the standard time, and both hemispheres.
ZONES = ["UTC", "America/New_York", "Europe/London", "Europe/Dublin", "Asia/Kolkata", "Asia/Kathmandu",
         "Australia/Lord_Howe", "Pacific/Apia", "Africa/Casablanca", "America/Sao_Paulo", "America/St_Johns", "Asia/Tokyo"]


# Zones that CLDR gives no present name: toString writes the offset here, where the browsers keep the name they had.
NAMELESS = {"Africa/Casablanca"}


def load(name):
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), os.path.join(HERE, name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


nb = load("check-node-behavior")


def fail(message):
    print("check-node-date: %s" % message, file=sys.stderr)
    raise SystemExit(1)


def node_lines(engine, pin, scratch, zone):
    done = subprocess.run([engine, "run", "--rm", "--init", "--network=none", "--timeout=600", "--memory=1g",
                           "--memory-swap=1g"] + (["--cgroup-parent=/ghoti"] if os.path.isdir("/sys/fs/cgroup/ghoti") else [])
                          + ["-v", "%s:/w:ro,z" % scratch, "-e", "TZ=" + zone, pin["image"], "node", "/w/node.js", "0" if zone in NAMELESS else "1"],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    if done.returncode != 0:
        fail("Node ended with %d in %s: %s" % (done.returncode, zone, done.stderr.decode("utf-8", "replace")[:2000]))
    return json.loads(done.stdout.decode("utf-8"))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--driver", required=True)
    parser.add_argument("--engine", default="podman")
    parser.add_argument("--count", type=int, default=2000)
    parser.add_argument("--seed", type=int, default=12)
    args = parser.parse_args()
    pin = nb.read_pin()
    with open(os.path.join(HERE, "node-oracle", "date.js"), encoding="utf-8") as handle:
        program = handle.read()
    scratch = tempfile.mkdtemp(prefix="glecma-date.")
    with open(os.path.join(scratch, "node.js"), "w", encoding="utf-8") as handle:
        handle.write(program + "process.stdout.write(JSON.stringify({node: process.version, tz: process.versions.tz, "
                     "lines: dateLines(%d, %d, process.argv[2] === '1')}));\n" % (args.seed, args.count))
    ours = subprocess.run([args.driver, "--tzdata-version"], stdout=subprocess.PIPE, check=True).stdout.decode().strip()
    problems, compared = [], 0
    for zone in ZONES:
        node = node_lines(args.engine, pin, scratch, zone)
        if node["node"] != pin["node"]:
            fail("the oracle is %s, not the pinned %s" % (node["node"], pin["node"]))
        if node["tz"] != ours:
            fail("Node reads time zone database %s and this library %s" % (node["tz"], ours))
        path = os.path.join(scratch, "ours.js")
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(program + "var want = %s;\nvar got = dateLines(%d, %d, %s), bad = [];\n"
                         "if (%s && new Date(0).toString().indexOf(\" (GMT\") < 0) bad.push(\"a name: \" + new Date(0).toString());\n"
                         "for (var i = 0; i < want.length; i++) {\n"
                         "  var a = got[i].line, b = want[i].line, at = 0;\n"
                         "  while (at < a.length && a[at] === b[at]) at++;\n"
                         "  if (a !== b) bad.push(i + \" at \" + at + \" [\" + a.slice(Math.max(0, at - 25), at + 25) + \"] node [\" + b.slice(Math.max(0, at - 25), at + 25) + \"]\");\n"
                         "}\n"
                         "if (bad.length) throw new Error(\"TRACE|\" + bad.length + \" differ: \" + bad.slice(0, 1).join(\" ;; \"));\n"
                         % (json.dumps(node["lines"]), args.seed, args.count, "false" if zone in NAMELESS else "true",
                            "true" if zone in NAMELESS else "false"))
        done = subprocess.run([args.driver, "--time-zone", zone], input=("sloppy\t%s\t\traw\tnone\n" % path).encode(),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
        verdict = done.stdout.decode("utf-8", "replace").strip()
        compared += len(node["lines"])
        if verdict != "PASS":
            problems.append("%s: %s" % (zone, verdict[:3000] or "no answer (the driver ended)"))
    for p in problems:
        print("check-node-date: " + p, file=sys.stderr)
    if problems:
        raise SystemExit(1)
    print("check-node-date: %d draws in %d zones agree with Node %s, time zone database %s"
          % (compared, len(ZONES), pin["node"], ours))


main()
