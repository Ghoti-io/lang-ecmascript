// The behavior oracle (tools/check-node-behavior.py): reads one program path per line on standard input, runs each in a
// fresh context after the shared prelude, and answers `path<TAB>JSON of the trace` per line. A program that throws out of
// its blocks answers `UNCAUGHT:<name>`. The first line on standard error says which node and V8 ran, and the flags.
import fs from "node:fs";
import vm from "node:vm";
import readline from "node:readline";

const prelude = 'var __t = ""; function __log(v) { __t = __t + typeof v + ":" + v + "|"; }\n';
process.stderr.write(`node ${process.version}, V8 ${process.versions.v8}, Unicode ${process.versions.unicode ?? "?"}, flags ${JSON.stringify(process.execArgv)}\n`);
const rl = readline.createInterface({ input: process.stdin });
for await (const line of rl) {
  if (line === "") continue;
  const text = fs.readFileSync(line, "utf8");
  let answer;
  try {
    // A program that ends with a promise (the built-ins differential) answers what it resolves to, after its jobs ran;
    // one marked `__throws` ends with an exception, whose message its jobs write after the exception reached the host;
    // any other answers the trace.
    const builtins = text.includes("__jobs");
    if (text.includes("/*__throws*/")) {
      let thrown;
      try {
        vm.runInNewContext(prelude + text, {}, { timeout: 20000 });
      } catch (e) {
        thrown = e;
      }
      const before = thrown.message;
      await new Promise((done) => setImmediate(done)); // the next task: the jobs have run by then
      process.stdout.write(line + "\t" + JSON.stringify(before === thrown.before ? thrown.message : "JOBS FIRST:" + before) + "\n");
      continue;
    }
    answer = vm.runInNewContext(prelude + text + (builtins ? "" : "\n__t"), {}, { timeout: 20000 });
    if (builtins) answer = await answer;
  } catch (e) {
    answer = "UNCAUGHT:" + (e && e.name);
  }
  process.stdout.write(line + "\t" + JSON.stringify(answer) + "\n");
}
