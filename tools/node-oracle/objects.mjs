/**
 * Node as the oracle of the object model (tools/check-node-objects.py).
 *
 * Reads the directory named by the first argument, runs every NNNN.js in it in
 * a fresh context (the program prints its trace with console.log, one line per
 * operation) and writes, for each, a line `NNNN<TAB>JSON` to standard output:
 * the JSON is the array of the trace's lines, or {"error": "..."} for a program
 * that threw. The version line, the first line written to standard error,
 * names the oracle as tools/node-oracle/syntax.mjs does.
 *
 * Copyright 2026 by Corey Pennycuff
 */
import { readdirSync, readFileSync } from "node:fs";
import vm from "node:vm";

process.stderr.write(
  `node ${process.version}, V8 ${process.versions.v8}, Unicode ${process.versions.unicode ?? "?"}, ` +
  `flags ${JSON.stringify(process.execArgv)}\n`);

const dir = process.argv[2];
for (const name of readdirSync(dir).filter((n) => n.endsWith(".js")).sort()) {
  let printed = "";
  const sandbox = { console: { log: (s) => { printed += s + "\n"; } } };
  let answer;
  try {
    vm.runInNewContext(readFileSync(`${dir}/${name}`, "utf8"), sandbox, { filename: name });
    answer = printed.replace(/\n$/, "").split("\n");
  } catch (e) {
    answer = { error: String(e) };
  }
  process.stdout.write(`${name.slice(0, -3)}\t${JSON.stringify(answer)}\n`);
}
