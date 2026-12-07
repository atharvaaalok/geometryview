// The command line: what it takes, its version and help, and an argument it doesn't take refused
// before anything starts.

import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import assert from "node:assert/strict";
import { parseArguments } from "../src/cli.mjs";

const bin = new URL("../bin/geometryview.mjs", import.meta.url).pathname;
const version = JSON.parse(readFileSync(new URL("../package.json", import.meta.url), "utf8")).version;

test("the arguments say what is asked, and one it doesn't take is an error", () => {
  const folder = mkdtempSync(join(tmpdir(), "geometryview-cli-"));
  const model = join(folder, "part.stl");
  writeFileSync(model, "solid empty\nendsolid empty\n");
  try {
    assert.deepEqual(parseArguments([]), { mode: "viewer", file: null, open: true, port: null });
    assert.deepEqual(parseArguments(["--no-open", model, "--port", "8000"]),
                     { mode: "viewer", file: model, open: false, port: "8000" });
    assert.deepEqual(parseArguments(["--mcp"]), { mode: "mcp", port: null });
    assert.deepEqual(parseArguments(["--service"]), { mode: "service", port: null });
    assert.deepEqual(parseArguments(["-v"]), { mode: "version" });
    assert.deepEqual(parseArguments(["help"]), { mode: "help" });
    assert.deepEqual(parseArguments(["annotate-check", "a.json", "b.step", "--approve"]),
                     { mode: "annotate-check", args: ["a.json", "b.step", "--approve"], port: null });
    assert.deepEqual(parseArguments(["extensions", "install", "com.example.x", "--catalogue", "https://e.com/c.json", "--yes"]),
                     { mode: "group", group: "extensions", port: null,
                       args: ["install", "com.example.x", "--catalogue", "https://e.com/c.json", "--yes"] });
    assert.deepEqual(parseArguments(["programs", "--help"]), { mode: "group-help", group: "programs", asked: true });
    assert.deepEqual(parseArguments(["service", "on", "-h"]), { mode: "group-help", group: "service", asked: true });
    assert.deepEqual(parseArguments(["service"]), { mode: "group-help", group: "service", asked: false });

    assert.match(parseArguments(["--open"]).error, /takes no --open/);
    assert.match(parseArguments(["--port"]).error, /--port takes a port's number/);
    assert.match(parseArguments(["--port", "99999"]).error, /--port takes a port's number/);
    assert.match(parseArguments(["extention", "list"]).error, /no file extention, and no command of that name/);
    assert.match(parseArguments([model, model]).error, /one file at a time/);
    assert.match(parseArguments(["extensions", "list", "--all"]).error, /extensions takes no --all/);
    assert.match(parseArguments(["extensions", "install", "x", "--catalogue"]).error, /--catalogue takes a value/);
    assert.match(parseArguments(["service", "on", "--yes"]).error, /service takes no --yes/);
  } finally {
    rmSync(folder, { recursive: true, force: true });
  }
});

test("geometryview says its version and help, and refuses what it doesn't take, starting nothing", () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-cli-home-"));
  // Each answers at once: one that started a viewer would still be running when this gives up.
  const run = (...args) => spawnSync(process.execPath, [bin, ...args], {
    encoding: "utf8", timeout: 15_000, env: { ...process.env, GEOMETRYVIEW_HOME: home, GEOMETRYVIEW_PORT: "0" },
  });
  try {
    const shown = run("--version");
    assert.equal(shown.status, 0);
    assert.equal(shown.stdout, `geometryview ${version}\n`);

    const help = run("--help");
    assert.equal(help.status, 0);
    assert.match(help.stdout, /^usage: geometryview /);
    const groupHelp = run("extensions", "--help");
    assert.equal(groupHelp.status, 0);
    assert.match(groupHelp.stdout, /^usage: geometryview extensions add/);
    assert.equal(run("programs").status, 1, "a group with nothing asked of it is an error");

    for (const args of [["--bogus"], ["no-such-file.step"], ["extensions", "list", "--bogus"], ["--port", "x"]]) {
      const refused = run(...args);
      assert.equal(refused.signal, null, `${args.join(" ")} started something`);
      assert.equal(refused.status, 2, `${args.join(" ")}: ${refused.stderr}`);
      assert.equal(refused.stdout, "");
      assert.match(refused.stderr, /takes|no file/);
    }
  } finally {
    rmSync(home, { recursive: true, force: true });
  }
});
