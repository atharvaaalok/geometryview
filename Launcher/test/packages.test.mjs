// Packages, the programs the launcher starts, and the login item (ADR 0023, decision 7): manifests
// checked, packages added safely, programs started with tokens of their own and known by their
// package, extensions inside sent to the one viewer that runs them, and the service's files. The
// viewer here is a fake one, as in clients.test.mjs; page.test.mjs and app.test.mjs drive the real
// ones.
import { spawn } from "node:child_process";
import { chmodSync, mkdirSync, mkdtempSync, readFileSync, realpathSync, rmSync, statSync, symlinkSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import assert from "node:assert/strict";
import { connect } from "../client/index.mjs";
import { command } from "../src/commands.mjs";
import { Packages, readKept } from "../src/packages.mjs";
import { Runner } from "../src/runner.mjs";
import { launchAgent, serviceOff, serviceOn, serviceStatus, systemdUnit } from "../src/service.mjs";
import { shared } from "../src/shared.mjs";
import { kVersion, startViewer } from "../src/web.mjs";
import { tools } from "../src/tools.mjs";
import { validate } from "./json-schema.mjs";

const { checkManifest, satisfies } = await import(shared("api/manifest.js"));
const manifestSchema = JSON.parse(readFileSync(new URL("../../Docs/api/manifest-1.schema.json", import.meta.url)));
const client = new URL("../client/index.mjs", import.meta.url).href;

const until = async (check, ms = 5000) => {
  for (const end = Date.now() + ms; Date.now() < end;) {
    if (await check()) return true;
    await new Promise((done) => setTimeout(done, 10));
  }
  return check();
};

// A viewer as the bridge sees one, as clients.test.mjs's: it answers each request, and keeps what
// it was asked or told.
function fakePage() {
  const asked = [];
  const connection = {
    send(text) {
      const { id, method, params } = JSON.parse(text);
      asked.push({ method, params });
      if (id !== undefined) setImmediate(() => connection.onmessage(JSON.stringify({ id, result: {} })));
    },
    close() {},
  };
  const told = () => asked.filter((a) => a.method === "extensions.run").map((a) => a.params);
  return { connection, asked, runs: () => told().map((p) => p.packages),
           styles: () => told().map((p) => p.styles.map((s) => s.key)) };
}

// A package's folder, written from `files`, its manifest from `manifest`.
function writePackage(folder, manifest, files = {}) {
  mkdirSync(folder, { recursive: true });
  writeFileSync(join(folder, "geometryview-extension.json"), JSON.stringify(manifest, null, 2));
  for (const [path, text] of Object.entries(files)) {
    mkdirSync(join(folder, path, ".."), { recursive: true });
    writeFileSync(join(folder, path), text);
  }
  return folder;
}

const base = (id, more = {}) => ({ schema: "geometryview.extension/1", id, name: `Name of ${id}`, publisher: "Tests",
                                   version: "1.0.0", engines: { geometryview: `>=${kVersion}`, api: [2] }, ...more });

test("a manifest is checked as its schema says, and a range as npm reads one", () => {
  const good = base("com.example.linter", {
    description: "Checks a design.",
    inside: { module: "inside.mjs" },
    outside: { any: { command: "node", args: ["linter.mjs"], start: "model" } },
    permissions: { network: ["https://api.example.com", "http://localhost:8080"], files: ["open"] },
    contributes: { hooks: ["hover"], panels: [{ id: "controls", title: "Controls", page: "panel.html" }],
                   commands: [{ id: "next", title: "Next finding", key: "n", toolbar: "alert", when: { files: ["step"] } }],
                   styles: ["styles/night.json"], settings: [{ id: "strict", label: "Strict", type: "toggle", default: false }] },
  });
  const { manifest, problems } = checkManifest(good, { version: kVersion });
  assert.deepEqual(problems, []);
  assert.deepEqual(validate(manifestSchema, good), [], "the schema takes what the check takes");
  assert.equal(manifest.outside.any.start, "model");
  assert.deepEqual(manifest.contributes.panels, [{ id: "controls", title: "Controls", page: "panel.html", where: "side" }]);
  assert.deepEqual(manifest.contributes.commands[0].when, { files: ["step"] });
  assert.deepEqual(manifest.permissions.files, ["open"]);
  assert.equal(checkManifest(base("com.example.plain", { inside: { module: "m.mjs" } })).manifest.permissions.files, undefined,
               "no files, unless asked for");

  const said = (json) => checkManifest(json, { version: "0.10.1" }).problems.join(" | ");
  assert.match(said({ ...good, id: "Linter" }), /reverse-DNS/);
  assert.match(said({ ...good, inside: { module: "../escape.mjs" } }), /inside\.module is a path inside the package/);
  assert.match(said({ ...good, outside: { any: { command: "/bin/sh" } } }), /no absolute path/);
  assert.match(said({ ...good, permissions: { network: ["http://example.com"] } }), /not an origin/);
  assert.match(said({ ...good, permissions: { clipboard: true } }), /permissions has clipboard/);
  for (const files of [["all"], "open", ["open", "open"], [3]]) {
    assert.ok(said({ ...good, permissions: { files } }).length > 0, JSON.stringify(files));
    assert.ok(validate(manifestSchema, { ...good, permissions: { files } }).length > 0, JSON.stringify(files));
  }
  assert.match(said({ ...good, engines: { geometryview: ">=99.0.0" } }), /It needs GeometryView >=99\.0\.0; this is 0\.10\.1/);
  assert.match(said(base("com.example.nothing")), /It adds nothing/);
  assert.deepEqual(checkManifest(base("com.example.look", { contributes: { styles: ["night.json"] } })).problems, [],
                   "a package of styles alone runs nothing, and needs nothing to");
  assert.match(said({ ...good, contributes: { hooks: ["paint"] } }), /the points are hover, click, card/);
  for (const when of [{ files: ["iges"] }, { files: [] }, { kinds: ["step"] }, "step"]) {
    assert.match(said({ ...good, contributes: { commands: [{ id: "run", when }] } }), /when is \{ files \}: the kinds of file it is for, of step and stl/,
                 JSON.stringify(when));
  }
  assert.equal(checkManifest(null).problems.length, 1);

  for (const [version, range, holds] of [["0.11.0", ">=0.11.0", true], ["0.11.0-dev", ">=0.11.0", false],
                                         ["0.12.3", "^0.12.0", true], ["0.13.0", "^0.12.0", false],
                                         ["1.4.0", "^1.2", true], ["2.0.0", "^1.2", false], ["1.2.9", "~1.2.3", true],
                                         ["1.3.0", "~1.2.3", false], ["1.2.7", "1.2.x", true], ["0.9.0", "0.10 || 0.9", true],
                                         ["0.11.0", ">=0.10.0 <0.11.0", false], ["3.0.0", "*", true], ["1.0.0", "nonsense", false]]) {
    assert.equal(satisfies(version, range), holds, `${version} in ${range}`);
  }
});

test("a package is added as a copy, or linked; links, gaps and other packages' paths are refused", () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-packages-"));
  const packages = new Packages(home, { version: kVersion });
  const folder = writePackage(join(home, "source"), base("com.example.tool", { inside: { module: "main.mjs" } }),
                              { "main.mjs": "export function activate() {}", "data/table.bin": "1234" });
  const added = packages.add(folder);
  assert.equal(added.id, "com.example.tool");
  assert.equal(added.folder, join(home, "extensions/com.example.tool/1.0.0"));
  assert.equal(readFileSync(join(added.folder, "data/table.bin"), "utf8"), "1234");
  assert.deepEqual(readKept(home).installed, { "com.example.tool": { version: "1.0.0", enabled: true } });
  assert.equal(statSync(join(home, "extensions.json")).mode & 0o777, 0o600);
  assert.equal(packages.read("com.example.tool", "data/table.bin").toString(), "1234");
  assert.throws(() => packages.read("com.example.tool", "../../extensions.json"), /relative/);
  assert.throws(() => packages.read("com.example.tool", "missing.bin"), /ENOENT/);

  // A new version replaces the old, whose copy goes.
  writePackage(folder, base("com.example.tool", { version: "1.1.0", inside: { module: "main.mjs" } }));
  packages.add(folder);
  assert.equal(statSync(join(home, "extensions/com.example.tool/1.0.0"), { throwIfNoEntry: false }), undefined);
  assert.equal(packages.get("com.example.tool").version, "1.1.0");

  // Linked: used where it is, so an edit shows at its next start.
  const linked = packages.add(writePackage(join(home, "dev"), base("dev.me.tool", { inside: { module: "main.mjs" } }),
                                           { "main.mjs": "export function activate() {}" }), { link: true });
  assert.equal(linked.linked, true);
  assert.equal(linked.folder, realpathSync(join(home, "dev")));

  const refused = (folderOrFile, pattern) => assert.throws(() => packages.add(folderOrFile), pattern);
  const linkedOut = writePackage(join(home, "linked-out"), base("com.example.out", { inside: { module: "main.mjs" } }),
                                 { "main.mjs": "" });
  symlinkSync("/etc/hosts", join(linkedOut, "hosts"));
  refused(linkedOut, /hosts is a link/);
  refused(writePackage(join(home, "gap"), base("com.example.gap", { inside: { module: "main.mjs" } })), /names main\.mjs, which it doesn't have/);
  refused(writePackage(join(home, "bad"), base("com.example.bad", { inside: { module: "main.mjs" }, version: "one" }),
                       { "main.mjs": "" }), /version is a semantic version/);
  // Its program is a file it holds, marked runnable, copied or linked: else it is refused now, not
  // only as it starts.
  const program = writePackage(join(home, "program"), base("com.example.program", { outside: { any: { command: "bin/tool" } } }),
                               { "bin/other": "#!/bin/sh\n" });
  refused(program, /runs bin\/tool, which it doesn't have/);
  assert.throws(() => packages.add(program, { link: true }), /runs bin\/tool, which it doesn't have/);
  writeFileSync(join(program, "bin/tool"), "#!/bin/sh\n");
  chmodSync(join(program, "bin/tool"), 0o644);
  refused(program, /bin\/tool isn't marked as a program: chmod \+x it/);
  assert.throws(() => packages.add(program, { link: true }), /bin\/tool isn't marked as a program: chmod \+x it/);
  assert.equal(packages.list().length, 2, "nothing refused was added");

  assert.equal(packages.enable("dev.me.tool", false), true);
  assert.equal(packages.get("dev.me.tool").enabled, false);
  assert.equal(packages.remove("com.example.tool"), true);
  assert.equal(statSync(join(home, "extensions/com.example.tool"), { throwIfNoEntry: false }), undefined);
  assert.equal(packages.remove("dev.me.tool"), true);
  assert.equal(statSync(join(home, "dev/main.mjs")).isFile(), true, "a linked package's own folder stays");
  rmSync(home, { recursive: true, force: true });
});

test("the CLI adds, lists, disables and removes; a program's description is linked where it is", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-cli-"));
  const run = async (...args) => {
    let out = "";
    let err = "";
    const code = await command(args[0], args.slice(1), { home, out: { write: (t) => { out += t; } },
                                                          err: { write: (t) => { err += t; } } });
    return { code, out, err };
  };
  const folder = writePackage(join(home, "viewer-tool"), base("com.example.viewer", {
    description: "Shows things.", inside: { module: "main.mjs" }, permissions: { network: ["https://api.example.com"] },
    contributes: { hooks: ["hover"] } }), { "main.mjs": "" });
  let said = await run("extensions", "add", folder);
  assert.equal(said.code, 0, said.err);
  assert.match(said.out, /Added Name of com\.example\.viewer 1\.0\.0 \(com\.example\.viewer\), by Tests/);
  // What its code sees is said as it is: the models opened, and, where it may reach an address,
  // that it may send them there.
  assert.match(said.out, /Runs inside the viewer, sandboxed: it sees the models you open, their shapes, names and pictures, and none of your other files/);
  assert.match(said.out, /may send what it sees to https:\/\/api\.example\.com, and load more code from there/);
  const { sheetLines } = await import(shared("api/install.js"));
  assert.deepEqual(sheetLines({ runs: { inside: true }, permissions: { network: [], files: ["open"] } }), [
    "Runs inside the viewer, sandboxed: it sees the models you open, their shapes, names and pictures, and reads " +
    "their files; none of your other files",
    "Its code in the viewer reaches nothing on the network"]);
  assert.match(said.out, /May answer, in place of the viewer: hover/);
  assert.match(said.out, /It runs once GeometryView's launcher does/);

  writeFileSync(join(home, "linter.json"), JSON.stringify(base("com.example.linter", {
    outside: { any: { command: "node", args: ["linter.mjs"], start: "asked" } } })));
  writeFileSync(join(home, "linter.mjs"), "");
  said = await run("programs", "add", join(home, "linter.json"));
  assert.equal(said.code, 0, said.err);
  assert.match(said.out, /linked from .*Runs a program on this computer: node linter\.mjs\n.*It starts when you start it/s);
  said = await run("programs", "add", folder);
  assert.equal(said.code, 1);
  assert.match(said.err, /runs inside the viewer too: add it with geometryview extensions add/);

  said = await run("extensions", "list");
  assert.match(said.out, /com\.example\.viewer {2}1\.0\.0 {2}enabled {2}inside/);
  assert.match(said.out, /com\.example\.linter {2}1\.0\.0 {2}enabled {2}program {2}linked from/);
  said = await run("programs", "list");
  assert.doesNotMatch(said.out, /com\.example\.viewer/, "programs are those with one");
  assert.match(said.out, /No launcher is running/);
  said = await run("programs", "start", "com.example.linter");
  assert.equal(said.code, 1);
  assert.match(said.err, /No launcher is running/);

  assert.equal((await run("extensions", "disable", "com.example.viewer")).code, 0);
  assert.match((await run("extensions", "list")).out, /com\.example\.viewer {2}1\.0\.0 {2}disabled/);
  assert.equal((await run("extensions", "remove", "com.example.viewer")).code, 0);
  assert.equal((await run("extensions", "remove", "com.example.viewer")).code, 1);
  assert.match((await run("extensions", "bogus")).err, /^usage: geometryview extensions/);
  rmSync(home, { recursive: true, force: true });
});

test("the launcher starts a package's program with a token of its own; the hub knows it by its package", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-runner-"));
  const folder = writePackage(join(home, "source"), base("com.example.both", {
    inside: { module: "inside.mjs" },
    outside: { any: { command: "node", args: ["program.mjs", "an argument"] } },
    contributes: { hooks: ["hover"], panels: [{ id: "controls", title: "Its controls", page: "panel.html", where: "sheet" }] },
  }), {
    "inside.mjs": "export function activate() {}",
    "panel.html": "<p>From the package</p>",
    "data/numbers.txt": "1 2 3",
    "program.mjs": `
      import { connect } from ${JSON.stringify(client)};
      const viewer = await connect({ protocols: [2] });
      const results = { package: viewer.welcome.package, argument: process.argv[2], program: process.env.GEOMETRYVIEW_PROGRAM,
                        methods: viewer.welcome.methods.filter((m) => /^(storage|package|programs|files)/.test(m)),
                        groups: viewer.welcome.groups, open: viewer.welcome.methods.includes("open") };
      const attempt = async (name, f) => { try { results[name] = await f(); } catch (e) { results[name] = { error: e.message }; } };
      await attempt("shown", () => viewer.request("html.show", { id: "controls" }));
      await attempt("unlisted", () => viewer.request("html.show", { id: "other" }));
      await attempt("hooks", () => viewer.request("hooks.set", { points: ["hover", "click"] }));
      await attempt("read", async () => Buffer.from((await viewer.request("package.read", { path: "data/numbers.txt" })).bytes, "base64").toString());
      await attempt("escape", () => viewer.request("package.read", { path: "../x" }));
      await attempt("programs", () => viewer.request("programs.list"));
      await viewer.request("storage.set", { values: { results, count: 1 } });
      await viewer.request("storage.set", { values: { count: null, more: [1, 2] } });
      setInterval(() => {}, 1000);
    `,
  });
  const packages = new Packages(home, { version: kVersion });
  packages.add(folder);
  const viewer = await startViewer({ home, runFile: true });
  try {
    const page = fakePage();
    viewer.bridge.attach(page.connection);
    const stored = join(home, "storage/com.example.both.json");
    // It sets its storage twice: what it found, then a key taken away. The second is waited for.
    const read = () => {
      try {
        return JSON.parse(readFileSync(stored, "utf8"));
      } catch {
        return null; // not there yet, or being written
      }
    };
    assert.ok(await until(() => read()?.more), "it started, and kept what it found");
    const kept = read();
    assert.equal(kept.count, undefined, "null takes a key away");
    assert.deepEqual(kept.more, [1, 2]);
    const { results } = kept;
    assert.deepEqual(results.package, { id: "com.example.both", version: "1.0.0" });
    assert.equal(results.argument, "an argument");
    assert.equal(results.program, "com.example.both");
    assert.deepEqual(results.methods, ["storage.get", "storage.set", "package.read"], "programs.* are the person's alone");
    assert.ok(results.groups.includes("storage"), "its storage, by its id, is offered");
    assert.equal(results.open, true, "a program outside opens files by path");
    assert.deepEqual(results.shown, { shown: true });
    assert.match(results.unlisted.error, /unless its manifest lists one by that id/);
    assert.match(results.hooks.error, /Its manifest doesn't contribute click/);
    assert.equal(results.read, "1 2 3");
    assert.match(results.escape.error, /relative/);
    assert.match(results.programs.error, /offers no programs\.list/);
    const shown = page.asked.find((a) => a.method === "html.show").params;
    assert.deepEqual([shown.html, shown.title, shown.where, shown.program], ["<p>From the package</p>", "Its controls", "sheet",
                                                                           "Name of com.example.both"]);
    assert.ok(viewer.clients.sessions.some((s) => s.name === "Name of com.example.both" && s.version === "1.0.0"));

    // The person's programs see it running, and may stop it and start it again.
    const person = await connect({ home, protocols: [2] });
    let [listed] = (await person.request("programs.list")).programs;
    assert.equal(listed.state, "running");
    assert.ok(Number.isInteger(listed.pid));
    [listed] = (await person.request("programs.stop", { id: "com.example.both" })).programs;
    assert.ok(await until(async () => (await person.request("programs.list")).programs[0].state === "stopped"));
    await person.request("programs.start", { id: "com.example.both" });
    assert.equal((await person.request("programs.list")).programs[0].state, "running");
    await assert.rejects(person.request("programs.start", { id: "com.example.none" }), /no package com\.example\.none/);
    person.close();
    assert.match(readFileSync(join(home, "logs/com.example.both.log"), "utf8"), /Name of com\.example\.both 1\.0\.0: node program\.mjs/);

    // Disabled, with the CLI as the person does: it stops, and the viewer stops its extension.
    let out = "";
    await command("extensions", ["disable", "com.example.both"], { home, out: { write: (t) => { out += t; } } });
    assert.ok(await until(() => viewer.runner.list()[0]?.state === "disabled"), JSON.stringify(viewer.runner.list()));
    assert.ok(await until(() => page.runs().at(-1)?.length === 0));
  } finally {
    await viewer.close();
    rmSync(home, { recursive: true, force: true });
  }
});

// A viewer as the bridge sees one, which answers as `handlers` say (an error thrown is one the
// viewer gives) and sends events as the person's doings would.
function answeringPage(handlers = {}) {
  const asked = [];
  const replies = new Map();
  let calls = 0;
  const connection = {
    send(text) {
      const { id, method, params, reply, result, error } = JSON.parse(text);
      if (reply !== undefined) {
        replies.get(reply)?.(error ? Promise.reject(new Error(error)) : result);
        return;
      }
      asked.push({ method, params });
      if (id === undefined) return;
      setImmediate(async () => {
        try {
          connection.onmessage(JSON.stringify({ id, result: (await handlers[method]?.(params)) ?? {} }));
        } catch (error) {
          connection.onmessage(JSON.stringify({ id, error: error.message, code: -32004 }));
        }
      });
    },
    close() {},
  };
  return { connection, asked, emit: (event, params) => connection.onmessage(JSON.stringify({ event, params })),
           // A call on the launcher, as the Extensions page makes.
           call: (method, params) => new Promise((resolve) => {
             const call = ++calls;
             replies.set(call, resolve);
             connection.onmessage(JSON.stringify({ call, method, params }));
           }) };
}

test("a package's commands show before its program runs; pressed, it starts, and the command reaches it", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-press-"));
  const packages = new Packages(home, { version: kVersion });
  const commands = [{ id: "run", title: "Run the linter", toolbar: "alert", when: { files: ["step"] } }, { id: "about", title: "About" }];
  packages.add(writePackage(join(home, "lint"), base("com.example.lint", {
    outside: { any: { command: "node", args: ["lint.mjs"], start: "asked" } }, contributes: { commands },
    permissions: { files: ["open"] },
  }), {
    "lint.mjs": `
      import { connect } from ${JSON.stringify(client)};
      const viewer = await connect({ protocols: [2] });
      // Its command reads the file open, as its manifest lets it.
      viewer.on("command", async ({ command }) => {
        const read = await viewer.request("files.read", { document: 0, offset: 2, length: 4 }).catch((e) => ({ error: e.message }));
        const bad = await viewer.request("files.read", { document: 0, length: 0 }).catch((e) => e.message);
        await viewer.request("storage.set", { values: { heard: command, read, bad, offered: viewer.welcome.methods.includes("files.read") } });
      });
      await viewer.request("commands.set", { commands: [{ id: "run", title: "Run the linter" }, { id: "about", title: "About" }] });
      setInterval(() => {}, 1000);
    `,
  }));
  // Its program, there as it was added, and gone since.
  const broken = writePackage(join(home, "broken"), base("com.example.broken", {
    outside: { any: { command: "./bin/missing", start: "asked" } }, contributes: { commands: [{ id: "go", title: "Go" }] },
  }), { "bin/missing": "#!/bin/sh\n" });
  chmodSync(join(broken, "bin/missing"), 0o755);
  rmSync(join(packages.add(broken).folder, "bin/missing"));
  const viewer = await startViewer({ home, runFile: true });
  let open = [];
  const page = answeringPage({ "api.describe": () => {
    if (open.length === 0) throw new Error("No model is open.");
    return { files: open };
  }, "files.read": ({ offset, length }) => ({ size: 12, bytes: Buffer.from("ISO-10303-21".slice(offset, offset + length)).toString("base64") }) });
  // What the viewer was last told the programs are, and their commands, by name.
  const shown = () => {
    const told = page.asked.filter((a) => a.method === "programs").at(-1)?.params.programs ?? [];
    return Object.fromEntries(told.map((p) => {
      const rows = p.panels.find((panel) => panel.id === "geometryview.program")?.rows ?? [];
      return [p.name, { client: p.client, commands: p.commands.map((c) => c.id),
                        state: rows.find((r) => r.kind === "value")?.value, button: rows.find((r) => r.kind === "button")?.id,
                        why: rows.find((r) => r.kind === "text")?.text }];
    }));
  };
  const notices = () => page.asked.filter((a) => a.method === "notice").map((a) => a.params.text);
  try {
    viewer.bridge.attach(page.connection);
    // Nothing open: only the command that isn't for a kind of file, under a client no session has.
    assert.ok(await until(() => shown()["Name of com.example.lint"]?.commands.join() === "about"), JSON.stringify(shown()));
    const waiting = shown()["Name of com.example.lint"].client;
    assert.ok(waiting >= 900_000_000);
    assert.deepEqual(shown()["Name of com.example.broken"].commands, ["go"]);
    assert.equal(viewer.runner.list().find((p) => p.id === "com.example.lint").state, "stopped");
    // Each package's program has its state in the Programs view, and Start.
    assert.deepEqual([shown()["Name of com.example.lint"].state, shown()["Name of com.example.lint"].button], ["Stopped", "start"]);

    // A STEP file opens: its Run shows too, before anything runs.
    open = [{ document: 0, name: "bracket.step" }];
    page.emit("model", { files: open });
    assert.ok(await until(() => shown()["Name of com.example.lint"]?.commands.join() === "run,about"), JSON.stringify(shown()));

    // Pressed: the program starts, declares its commands, and is given the one pressed.
    page.emit("command", { client: waiting, command: "run" });
    const stored = join(home, "storage/com.example.lint.json");
    const heard = () => {
      try {
        return JSON.parse(readFileSync(stored, "utf8")).heard;
      } catch {
        return null;
      }
    };
    assert.ok(await until(() => heard() === "run", 10_000), "the command reached the program it started");
    const kept = JSON.parse(readFileSync(stored, "utf8"));
    assert.equal(kept.offered, true);
    assert.deepEqual(kept.read, { document: 0, offset: 2, size: 12, bytes: Buffer.from("O-10").toString("base64") });
    assert.match(kept.bad, /length 1 to 4194304/);
    assert.match(notices()[0], /^Starting Name of com\.example\.lint/);
    // Its own commands now, under its session's client.
    const running = shown()["Name of com.example.lint"];
    assert.ok(running.client < 900_000_000);
    assert.deepEqual(running.commands, ["run", "about"]);
    assert.deepEqual([running.state, running.button], ["Running", "stop"]);
    // Closed, the program's Run goes with the STEP file, as its manifest says.
    open = [];
    page.emit("model", { files: [] });
    assert.ok(await until(() => shown()["Name of com.example.lint"]?.commands.join() === "about"), JSON.stringify(shown()));

    // Stop, in its panel: it ends, and its manifest's commands and Start show again.
    page.emit("command", { client: running.client, command: "stop", panel: "geometryview.program" });
    assert.ok(await until(() => shown()["Name of com.example.lint"]?.state === "Stopped"), JSON.stringify(shown()));
    assert.ok(shown()["Name of com.example.lint"].client >= 900_000_000);
    // Start there, then Stop from the Extensions page, which answers once it has.
    page.emit("command", { client: shown()["Name of com.example.lint"].client, command: "start", panel: "geometryview.program" });
    assert.ok(await until(() => shown()["Name of com.example.lint"]?.state === "Running"), JSON.stringify(shown()));
    const { installed } = await page.call("extensions.stop", { id: "com.example.lint" });
    assert.equal(installed.program.state, "stopped");
    assert.equal((await page.call("extensions.start", { id: "com.example.lint" })).installed.program.state, "running");

    // One whose program can't start says why, at once, and its panel says so.
    page.emit("command", { client: shown()["Name of com.example.broken"].client, command: "go" });
    assert.ok(await until(() => notices().some((t) => /Name of com\.example\.broken didn't start: .*not a file in the package/.test(t))),
              JSON.stringify(notices()));
    assert.ok(await until(() => shown()["Name of com.example.broken"]?.state === "Failed"));
    assert.match(shown()["Name of com.example.broken"].why, /not a file in the package/);
    assert.equal(shown()["Name of com.example.broken"].button, "start");
    // A program's own panel can't take the viewer's id. The person's own programs read files.
    const person = await connect({ home, protocols: [2] });
    assert.ok(person.welcome.methods.includes("files.read"));
    await assert.rejects(person.request("panels.set", { id: "geometryview.program", title: "Mine", rows: [] }), /viewer's own/);
    person.close();
  } finally {
    await viewer.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("a program that sends more than a message holds is disconnected, and the person, its log and it hear why", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-large-"));
  const packages = new Packages(home, { version: kVersion });
  packages.add(writePackage(join(home, "big"), base("com.example.big", {
    outside: { any: { command: "node", args: ["big.mjs"], start: "asked" } },
  }), {
    // A layer of 17 MB, in one message, as a check with many large meshes might send: over the
    // 16 MB a message holds (protocol-1.md). What it hears back goes to its log.
    "big.mjs": `
      import { connect } from ${JSON.stringify(client)};
      const viewer = await connect({ protocols: [2] });
      const meshes = "1,".repeat((17 << 19) - 4096);
      await viewer.request("layers.set", { id: "findings", items: [], meshes }).then(
        () => console.log("taken"),
        (error) => console.log("refused:", viewer.closeCode, error.message));
    `,
  }));
  const viewer = await startViewer({ home, runFile: true });
  const page = answeringPage();
  const notices = () => page.asked.filter((a) => a.method === "notice").map((a) => a.params);
  const log = () => {
    try {
      return readFileSync(join(home, "logs/com.example.big.log"), "utf8");
    } catch {
      return "";
    }
  };
  try {
    viewer.bridge.attach(page.connection);
    await viewer.runner.start("com.example.big");
    const said = "it sent 17 MB at once, and a message can be 16 MB at most";
    assert.ok(await until(() => notices().length > 0, 20_000), "the person is told");
    assert.equal(notices()[0].text, `Name of com.example.big was disconnected: ${said}.`);
    assert.equal(notices()[0].seconds, 30);
    // The program heard the close's code and why; its log says what the person was told.
    assert.ok(await until(() => /ended: code 0/.test(log()), 20_000), log());
    assert.match(log(), new RegExp(`refused: 1009 The connection to the viewer closed: ${said}`));
    assert.match(log(), new RegExp(`GeometryView: Name of com\\.example\\.big was disconnected: ${said}\\.`));
    // Its program's why, in the Programs view and the CLI, says so too.
    const program = viewer.runner.list().find((p) => p.id === "com.example.big");
    assert.equal(program.state, "exited");
    assert.match(program.why, /was disconnected: it sent 17 MB at once/);
  } finally {
    await viewer.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("an AI app runs a package's command before its program runs: the person agrees to start it first", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-run-"));
  const packages = new Packages(home, { version: kVersion });
  packages.add(writePackage(join(home, "tool"), base("com.example.tool", {
    outside: { any: { command: "node", args: ["tool.mjs"], start: "asked" } },
    contributes: { commands: [{ id: "run", title: "Run the tool", key: "t" }] },
  }), {
    "tool.mjs": `
      import { connect } from ${JSON.stringify(client)};
      const viewer = await connect({ protocols: [2] });
      viewer.on("command", ({ command }) => viewer.request("storage.set", { values: { heard: command } }));
      await viewer.request("commands.set", { commands: [{ id: "run", title: "Run the tool", key: "t" }] });
      setInterval(() => {}, 1000);
    `,
  }));
  packages.add(writePackage(join(home, "always"), base("com.example.always", {
    outside: { any: { command: "node", args: ["idle.mjs"] } },
  }), { "idle.mjs": "setInterval(() => {}, 1000);" }));
  // One that starts by itself, and offers its command only a while after.
  packages.add(writePackage(join(home, "late"), base("com.example.late", {
    outside: { any: { command: "node", args: ["late.mjs"] } },
    contributes: { commands: [{ id: "go", title: "Go" }] },
  }), {
    "late.mjs": `
      import { connect } from ${JSON.stringify(client)};
      const viewer = await connect({ protocols: [2] });
      setTimeout(() => viewer.request("commands.set", { commands: [{ id: "go", title: "Go" }] }), 4000);
      setInterval(() => {}, 1000);
    `,
  }));
  const viewer = await startViewer({ home, runFile: true });
  let agree = false;
  const page = answeringPage({ "programs.propose": () => ({ started: agree }) });
  const proposed = () => page.asked.filter((a) => a.method === "programs.propose").map((a) => a.params.name);
  const tool = (name) => tools.find((t) => t.name === name);
  const homeBefore = process.env.GEOMETRYVIEW_HOME;
  process.env.GEOMETRYVIEW_HOME = home;
  const agent = await connect({ home, protocols: [2] });
  try {
    viewer.bridge.attach(page.connection);
    const stateOf = (id) => viewer.runner.list().find((p) => p.id === id).state;
    assert.ok(await until(() => stateOf("com.example.always") === "running"));
    // Listed, marked as starting its program.
    assert.ok(await until(async () => /: run \(Run the tool, starts its program\)/.test((await tool("run_command").call({}))[0].text)),
              (await tool("run_command").call({}))[0].text);
    const listed = (await agent.request("commands.list")).commands.find((c) => c.id === "run");
    assert.deepEqual(listed.starts, { id: "com.example.tool", state: "stopped" });
    // Run by another program, it isn't started: only the person may start it.
    await assert.rejects(agent.request("commands.run", { client: listed.client.id, command: "run" }),
                         (error) => error.code === -32005 && /isn't running/.test(error.message));
    assert.equal(stateOf("com.example.tool"), "stopped");

    // One running that hasn't offered its command yet isn't started again, nor said to be: the
    // command waits for it.
    assert.ok(await until(() => stateOf("com.example.late") === "running"));
    assert.equal((await agent.request("commands.list")).commands.find((c) => c.id === "go").starts?.state, "running");
    assert.doesNotMatch((await tool("run_command").call({}))[0].text, /: go \(Go, starts its program\)/);
    assert.equal((await tool("run_command").call({ command: "go" }))[0].text, "Ran Name of com.example.late's go (Go).");
    assert.deepEqual(proposed(), []);

    // The person says no: nothing runs.
    assert.match((await tool("run_command").call({ command: "run" }))[0].text, /The user chose not to start Name of com\.example\.tool/);
    assert.deepEqual(proposed(), ["Name of com.example.tool"]);
    assert.equal(stateOf("com.example.tool"), "stopped");
    // They agree: it starts, and the command reaches it once it has declared it.
    agree = true;
    assert.equal((await tool("run_command").call({ command: "Run the tool" }))[0].text,
                 "Started Name of com.example.tool, and ran its run (Run the tool).");
    const stored = join(home, "storage/com.example.tool.json");
    assert.ok(await until(() => {
      try {
        return JSON.parse(readFileSync(stored, "utf8")).heard === "run";
      } catch {
        return false;
      }
    }));

    // A program that starts by itself isn't asked about; once the person stopped it, it is.
    agree = false;
    assert.match((await tool("start_program").call({ id: "com.example.always" }))[0].text, /is running/);
    assert.equal(proposed().length, 2);
    await viewer.runner.stop("com.example.always");
    assert.match((await tool("start_program").call({ id: "com.example.always" }))[0].text, /The user chose not to start/);
    assert.deepEqual(proposed().slice(2), ["Name of com.example.always"]);
    assert.equal(stateOf("com.example.always"), "stopped");
  } finally {
    agent.close();
    if (homeBefore === undefined) delete process.env.GEOMETRYVIEW_HOME;
    else process.env.GEOMETRYVIEW_HOME = homeBefore;
    await viewer.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("extensions inside run in one viewer, the newest; it is told as packages change", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-inside-"));
  const packages = new Packages(home, { version: kVersion });
  const module = "export function activate(viewer) { viewer.request('describe'); }";
  packages.add(writePackage(join(home, "one"), base("com.example.one", { inside: { module: "main.mjs" },
                                                                        permissions: { network: ["https://one.example"] } }),
                            { "main.mjs": module }));
  const style = { schema: "geometryview.style/1", name: "Dusk", base: "clay", sheet: { colour: "#202428" } };
  packages.add(writePackage(join(home, "look"), base("com.example.look", { contributes: { styles: ["dusk.json"] } }),
                            { "dusk.json": JSON.stringify(style) }));
  const viewer = await startViewer({ home, runFile: true });
  try {
    const first = fakePage();
    viewer.bridge.attach(first.connection);
    // Added by the person from a folder of their own, not from a catalogue: it may reach an address
    // on this computer or its network.
    assert.deepEqual(first.runs(), [[{ id: "com.example.one", name: "Name of com.example.one", version: "1.0.0", module,
                                      permissions: { network: ["https://one.example"] }, own: true }]]);
    // Added while it runs: told again, with both.
    packages.add(writePackage(join(home, "two"), base("com.example.two", { inside: { module: "main.mjs" } }),
                              { "main.mjs": "export function activate() {}" }));
    assert.ok(await until(() => first.runs().at(-1)?.length === 2));
    // A second viewer: it runs them, and the first stops them. Styles, data, both list.
    const second = fakePage();
    viewer.bridge.attach(second.connection);
    assert.equal(second.runs().at(-1).length, 2);
    assert.deepEqual(first.runs().at(-1), []);
    assert.deepEqual(first.styles().at(-1), ["com.example.look/dusk.json"]);
    assert.deepEqual(second.styles().at(-1), ["com.example.look/dusk.json"]);
    // Its package disabled, neither does.
    packages.enable("com.example.look", false);
    assert.ok(await until(() => first.styles().at(-1)?.length === 0 && second.styles().at(-1)?.length === 0));
    // It goes: the first runs them again.
    second.connection.onclose();
    assert.equal(first.runs().at(-1).length, 2);
  } finally {
    await viewer.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("a program that keeps crashing is started again twice, then left stopped; one that ends well is left", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-crash-"));
  const packages = new Packages(home, { version: kVersion });
  packages.add(writePackage(join(home, "crash"), base("com.example.crash", { outside: { any: { command: "node", args: ["crash.mjs"] } } }),
                            { "crash.mjs": "console.error('falling over'); process.exit(3);" }));
  packages.add(writePackage(join(home, "done"), base("com.example.done", { outside: { any: { command: "node", args: ["done.mjs"] } } }),
                            { "done.mjs": "console.log('nothing to do');" }));
  // Its program, there as it was added, and gone since.
  const missing = writePackage(join(home, "missing"), base("com.example.missing", { outside: { any: { command: "./bin/tool" } } }),
                               { "bin/tool": "#!/bin/sh\n" });
  chmodSync(join(missing, "bin/tool"), 0o755);
  rmSync(join(packages.add(missing).folder, "bin/tool"));
  let starts = 0;
  const runner = new Runner({ packages, home, port: 1, restartMs: 20,
                              spawn: (...args) => { starts += 1; return spawn(...args); } });
  try {
    runner.reconcile();
    const state = (id) => runner.list().find((p) => p.id === id);
    assert.ok(await until(() => state("com.example.crash").state === "failed"), JSON.stringify(runner.list()));
    assert.match(state("com.example.crash").why, /ended with code 3\. It stopped 3 times in 5 minutes/);
    assert.ok(await until(() => state("com.example.done").state === "exited"));
    assert.equal(state("com.example.missing").state, "failed");
    assert.match(state("com.example.missing").why, /not a file in the package/);
    assert.equal(starts, 4, "three times the one that crashes, once the one that ends");
    assert.match(readFileSync(join(home, "logs/com.example.crash.log"), "utf8"), /falling over[\s\S]*ended: code 3/);
  } finally {
    runner.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("a program that can't be run, or can't start, fails once, saying why; one from a catalogue sees no secrets", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-start-"));
  // The person's PATH as they add packages, which the launcher's lacks.
  const tools = join(home, "tools");
  mkdirSync(tools);
  for (const name of ["geometryview-test-tool", "geometryview-test-gone"]) {
    writeFileSync(join(tools, name), "#!/bin/sh\necho ran from the PATH\n");
    chmodSync(join(tools, name), 0o755);
  }
  // Its relative folders are wherever a program starts: never looked in.
  const packages = new Packages(home, { version: kVersion, path: `.:relative:${tools}:/no/such/folder` });
  const program = (id, outside, files, options) => packages.add(writePackage(join(home, id), base(`com.example.${id}`, {
    outside: { any: { start: "asked", ...outside } } }), files), options);
  // A program marked runnable as it was added, and not since.
  const plain = writePackage(join(home, "plain"), base("com.example.plain", { outside: { any: { start: "asked", command: "bin/tool" } } }),
                             { "bin/tool": "#!/bin/sh\necho hi\n" });
  chmodSync(join(plain, "bin/tool"), 0o755);
  chmodSync(join(packages.add(plain).folder, "bin/tool"), 0o600);
  // A command named alone is looked for on the PATH as it is added, once, and run from there.
  assert.throws(() => program("absent", { command: "geometryview-no-such-command-anywhere" }, {}),
                /runs geometryview-no-such-command-anywhere, which isn't on your PATH/);
  assert.equal(packages.get("com.example.absent"), null, "nothing is added");
  program("named", { command: "geometryview-test-tool" }, {});
  assert.deepEqual(packages.get("com.example.named").paths, { "geometryview-test-tool": join(tools, "geometryview-test-tool") });
  program("gone", { command: "geometryview-test-gone" }, {});
  rmSync(join(tools, "geometryview-test-gone"));
  // One from a catalogue runs what it holds: never a name on the PATH.
  assert.throws(() => program("listed", { command: "geometryview-test-tool" }, {}, { from: { catalogue: "https://example.com/c.json" } }),
                /runs geometryview-test-tool from the PATH: only a package you add from a folder of your own may/);
  // One that can't start: its interpreter isn't there.
  const nowhere = writePackage(join(home, "nowhere"), base("com.example.nowhere", { outside: { any: { start: "asked", command: "bin/tool" } } }),
                               { "bin/tool": "#!/no/such/interpreter\n" });
  chmodSync(join(nowhere, "bin/tool"), 0o755);
  packages.add(nowhere);
  // Kept before 0.12, named alone, and not found then: looked for on the PATH as it first starts,
  // as it is added now, and kept where it was found; or not found, and not run.
  const kept = readKept(home);
  kept.installed["com.example.absent"] = { version: "1.0.0", enabled: true, folder: writePackage(join(home, "absent2"),
    base("com.example.absent", { outside: { any: { start: "asked", command: "geometryview-no-such-command-anywhere" } } })) };
  const old = writePackage(join(home, "old"), base("com.example.old", { outside: { any: { start: "asked", command: "geometryview-test-tool" } } }),
                           { "geometryview-test-tool": "#!/bin/sh\necho ran from its folder\n" });
  chmodSync(join(old, "geometryview-test-tool"), 0o755);
  kept.installed["com.example.old"] = { version: "1.0.0", enabled: true, folder: old };
  kept.installed["com.example.oldlisted"] = { version: "1.0.0", enabled: true, catalogue: "https://example.com/c.json",
    folder: writePackage(join(home, "oldlisted"), base("com.example.oldlisted", { outside: { any: { start: "asked", command: "ls" } } })) };
  writeFileSync(join(home, "extensions.json"), JSON.stringify(kept));
  program("env", { command: "node", args: ["env.mjs"] }, { "env.mjs": "console.log(Object.keys(process.env).sort().join(' '))" });
  const runnable = join(home, "linked");
  writePackage(runnable, base("com.example.linked", { outside: { any: { command: "node", args: ["env.mjs"], start: "asked" } } }),
               { "env.mjs": "console.log(Object.keys(process.env).sort().join(' '))" });
  packages.add(runnable, { link: true });
  let starts = 0;
  const runner = new Runner({ packages, home, port: 1, restartMs: 20, env: { ...process.env, PATH: `.:${process.env.PATH}`,
                                                                          GEOMETRYVIEW_TEST_SECRET_TOKEN: "x", AWS_SECRET_ACCESS_KEY: "y" },
                              spawn: (...args) => { starts += 1; return spawn(...args); } });
  const state = (id) => runner.list().find((p) => p.id === `com.example.${id}`);
  try {
    // A file its zip didn't mark runnable is never spawned.
    await assert.rejects(runner.start("com.example.plain"), /bin\/tool, can't be run: its package doesn't mark it as a program/);
    assert.equal(state("plain").state, "failed");
    assert.equal(starts, 0);
    // A command found on the person's PATH runs from there, whatever the launcher's PATH; one gone
    // since, or a name a catalogue's package gives, isn't run.
    await runner.start("com.example.named");
    assert.ok(await until(() => state("named").state === "exited"));
    assert.match(readFileSync(join(home, "logs/com.example.named.log"), "utf8"), /ran from the PATH/);
    await assert.rejects(runner.start("com.example.gone"), /geometryview-test-gone, is gone: add it again to look for/);
    await assert.rejects(runner.start("com.example.oldlisted"), /a name on the PATH, which a package from a catalogue may not run/);
    assert.equal(starts, 1);
    // Kept before 0.12: found on the PATH, never in its own folder, and kept; or not found, and
    // not run.
    await runner.start("com.example.old");
    assert.ok(await until(() => state("old").state === "exited"));
    assert.match(readFileSync(join(home, "logs/com.example.old.log"), "utf8"), /ran from the PATH/);
    assert.deepEqual(packages.get("com.example.old").paths, { "geometryview-test-tool": join(tools, "geometryview-test-tool") });
    await assert.rejects(runner.start("com.example.absent"), /geometryview-no-such-command-anywhere, isn't on your PATH/);
    assert.equal(state("absent").state, "failed");
    assert.equal(starts, 2);
    // One that can't start is left failed, not started again and again.
    await assert.rejects(runner.start("com.example.nowhere"), /could not start: .*ENOENT/);
    await new Promise((resolve) => setTimeout(resolve, 100));
    assert.equal(state("nowhere").state, "failed");
    assert.equal(starts, 3);
    // A program from a catalogue or a copy gets what programs need; one linked from the person's folder, all.
    await runner.start("com.example.env");
    await runner.start("com.example.linked");
    assert.ok(await until(() => state("env").state === "exited" && state("linked").state === "exited"));
    const seen = (id) => readFileSync(join(home, `logs/com.example.${id}.log`), "utf8");
    assert.match(seen("env"), /\bPATH\b/);
    assert.match(seen("env"), /\bGEOMETRYVIEW_TOKEN\b/);
    assert.doesNotMatch(seen("env"), /AWS_SECRET_ACCESS_KEY/);
    assert.match(seen("linked"), /AWS_SECRET_ACCESS_KEY/);
  } finally {
    runner.close();
    rmSync(home, { recursive: true, force: true });
  }
});

test("the login item: a LaunchAgent on the Mac, a systemd unit on Linux, written and taken away", async () => {
  const home = mkdtempSync(join(tmpdir(), "geometryview-service-"));
  const calls = [];
  const exec = async (tool, args) => {
    calls.push([tool, ...args]);
    if (args[0] === "print") return { code: 0, stdout: "state = running\n", stderr: "" };
    if (args[1] === "is-active") return { code: 0, stdout: "active\n", stderr: "" };
    return { code: 0, stdout: "", stderr: "" };
  };
  const { serviceHost } = await import("../src/service.mjs");
  const mac = serviceHost({ platform: "darwin", home, uid: 501, exec });
  const command = ["/opt/node/bin/node", "/opt/geometryview/bin/geometryview.mjs", "--service"];
  assert.match(await serviceOn({ host: mac, command, launcherHome: join(home, ".gv"), path: "/opt/node/bin:/usr/bin" }),
               /now runs from when you log in/);
  const plist = readFileSync(mac.agent, "utf8");
  assert.match(plist, /<string>com\.aalok\.geometryview\.launcher<\/string>/);
  assert.match(plist, /<string>\/opt\/node\/bin\/node<\/string>\s*<string>\/opt\/geometryview\/bin\/geometryview\.mjs<\/string>\s*<string>--service<\/string>/);
  assert.match(plist, /<key>PATH<\/key>\s*<string>\/opt\/node\/bin:\/usr\/bin<\/string>/);
  assert.match(plist, /<key>GEOMETRYVIEW_HOME<\/key>/);
  assert.deepEqual(calls.map((c) => c.slice(0, 2)), [["launchctl", "bootout"], ["launchctl", "bootstrap"]]);
  assert.deepEqual(await serviceStatus({ host: mac }), { on: true, running: true, where: mac.agent });
  assert.match(await serviceOff({ host: mac }), /no longer runs/);
  assert.equal(statSync(mac.agent, { throwIfNoEntry: false }), undefined);
  assert.deepEqual(await serviceStatus({ host: mac }), { on: false, running: false, where: mac.agent });
  await assert.rejects(serviceOn({ host: mac, command: ["/usr/bin/node", "/Users/me/.npm/_npx/abc/node_modules/geometryview/bin/geometryview.mjs"] }),
                       /npx's cache/);

  calls.length = 0;
  const linux = serviceHost({ platform: "linux", home, exec });
  await serviceOn({ host: linux, command, path: "/usr/bin" });
  assert.match(readFileSync(linux.unit, "utf8"), /ExecStart="\/opt\/node\/bin\/node" "\/opt\/geometryview\/bin\/geometryview\.mjs" "--service"/);
  assert.deepEqual(calls, [["systemctl", "--user", "daemon-reload"], ["systemctl", "--user", "enable", "--now", "geometryview.service"]]);
  assert.equal((await serviceStatus({ host: linux })).running, true);
  await serviceOff({ host: linux });
  assert.equal(statSync(linux.unit, { throwIfNoEntry: false }), undefined);
  await assert.rejects(serviceOn({ host: serviceHost({ platform: "win32", home, exec }), command }), /macOS and Linux/);
  assert.match(launchAgent({ command: ["a&b"], environment: {}, log: "/l" }), /a&amp;b/);
  assert.match(systemdUnit({ command: ['a"b'], environment: {} }), /"a\\"b"/);
  rmSync(home, { recursive: true, force: true });
});
